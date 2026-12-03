/*
 * SPDX-FileCopyrightText: 2025 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */

#include <stdbool.h>
#include <errno.h>
#include <inttypes.h>
#include <stdatomic.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_timer.h"
#include "esp_idf_version.h"
#include "esp_log.h"
#include "esp_http_client.h"
#include "esp_heap_caps.h"
#ifdef CONFIG_MBEDTLS_CERTIFICATE_BUNDLE
#include "esp_crt_bundle.h"
#endif  /* CONFIG_MBEDTLS_CERTIFICATE_BUNDLE */
#include "gzip_miniz.h"

#include "esp_gmf_new_databus.h"
#include "esp_gmf_io_http.h"
#include "hosino_network_policy.h"
#include "esp_gmf_oal_mem.h"

#define HTTP_MAX_CONNECT_TIMES  (5)
#define CDN_READ_POLL_MS        1000
#define CDN_READ_IDLE_MS        32000
#define FLAC_REWIND_BYTES       (64U * 1024U)
#define MANAGED_HTTP_HEADER_POLL_MS  2000
#define MANAGED_HTTP_HEADER_WAIT_MS  15000
#define MANAGED_HTTP_IO_TIMEOUT_MS   8000

/**
 * @brief  Http io context in GMF
 */
typedef struct http_io {
    esp_gmf_io_t              base;                 /*!< The GMF http io handle */
    bool                      is_open;              /*!< The flag of whether opened */
    esp_http_client_handle_t  client;               /*!< The http client handle */
    int                       _errno;               /*!< Errno code for http */
    int                       connect_times;        /*!< Max reconnect times */
    bool                      gzip_encoding;        /*!< Content is encoded */
    gzip_miniz_handle_t       gzip;                 /*!< GZIP instance */
    bool                      range_not_supported;  /*!< Server ignored Range and returns 200 with the full body */
    uint64_t                  skip_bytes;           /*!< Bytes still to drop before the body reaches the seek position */
    const char               *relay_mime;           /*!< Static MIME string for an exact NCM ticket URL */
    uint64_t                  source_size;          /*!< Known length of a direct CDN or ticketed relay file, or zero */
    uint64_t                  source_next;          /*!< Source cursor, including bytes already prefetched into GMF */
    char                      content_range[72];
    atomic_bool               direct_cdn;
    atomic_bool               interrupt_read;
    atomic_uintptr_t          seek_caller;
    /* Consumer-side window of bytes already returned to the FLAC extractor.
     * The producer's network cursor and GMF prefetch ring remain untouched. */
    uint8_t                  *rewind_bytes;
    uint64_t                  rewind_begin, rewind_end, read_cursor;
    bool                      relay_has_type;
    bool                      relay_bad_header;
} http_stream_t;

static const char *TAG = "ESP_GMF_HTTP";

static esp_gmf_err_t _http_destroy(esp_gmf_io_handle_t self);

static int _gzip_read_data(uint8_t *data, int size, void *ctx)
{
    http_stream_t *http = (http_stream_t *)ctx;
    return esp_http_client_read(http->client, (char *)data, size);
}

static esp_gmf_err_t _http_event_handle(esp_http_client_event_t *evt)
{
    http_stream_t *http = (http_stream_t *)evt->user_data;
    if (evt->event_id != HTTP_EVENT_ON_HEADER) {
        return ESP_GMF_ERR_OK;
    }
    if (http->direct_cdn && !strcasecmp(evt->header_key, "Content-Encoding")) {
        if (strcasecmp(evt->header_value, "identity")) http->relay_bad_header = true;
        return ESP_GMF_ERR_OK;
    }
    if (http->relay_mime || http->direct_cdn) {
        if (!strcasecmp(evt->header_key, "Content-Range")) {
            if (http->content_range[0] || !evt->header_value[0] ||
                strlcpy(http->content_range, evt->header_value, sizeof(http->content_range)) >= sizeof(http->content_range))
                http->relay_bad_header = true;
            return ESP_GMF_ERR_OK;
        }
        if (http->direct_cdn) return ESP_GMF_ERR_OK;
        if (!strcasecmp(evt->header_key, "Content-Type")) {
            if (http->relay_has_type || strcasecmp(evt->header_value, http->relay_mime)) http->relay_bad_header = true;
            http->relay_has_type = true;
        } else if (!strcasecmp(evt->header_key, "Transfer-Encoding") ||
                   (!strcasecmp(evt->header_key, "Content-Encoding") && strcasecmp(evt->header_value, "identity"))) {
            http->relay_bad_header = true;
        }
        return ESP_GMF_ERR_OK;
    }
    if (strcasecmp(evt->header_key, "Content-Encoding") == 0) {
        http->gzip_encoding = true;
        if (strcasecmp(evt->header_value, "gzip") == 0) {
            gzip_miniz_cfg_t cfg = {
                .chunk_size = 1024,
                .ctx = http,
                .read_cb = _gzip_read_data,
            };
            http->gzip = gzip_miniz_init(&cfg);
        }
        if (http->gzip == NULL) {
            ESP_LOGE(TAG, "Content-Encoding %s not supported", evt->header_value);
            return ESP_GMF_ERR_FAIL;
        }
    }
    return ESP_GMF_ERR_OK;
}

static int dispatch_hook(esp_gmf_io_handle_t self, http_stream_event_id_t type, void *buffer, int buffer_len)
{
    http_stream_t *http_stream = (http_stream_t *)self;
    http_io_cfg_t *http_io_cfg = (http_io_cfg_t *)OBJ_GET_CFG(http_stream);
    http_stream_event_msg_t msg;
    msg.event_id = type;
    msg.http_client = http_stream->client;
    msg.user_data = http_io_cfg->user_data;
    msg.buffer = buffer;
    msg.buffer_len = buffer_len;
    if (http_io_cfg->event_handle) {
        return http_io_cfg->event_handle(&msg);
    }
    return ESP_GMF_ERR_OK;
}

static bool _cdn_read_interrupted(http_stream_t *http)
{
    return atomic_load(&http->interrupt_read) || http->base._is_abort ||
           http->base._is_done || http->base.seek_pos != UINT64_MAX;
}

static int _http_read_data(http_stream_t *http, char *buffer, int len)
{
    if (http->direct_cdn) {
        // ESP-IDF returns -ESP_ERR_HTTP_EAGAIN only when the socket timed out
        // before delivering *any* bytes. A positive partial read is final here.
        const int64_t deadline = esp_timer_get_time() + (int64_t)CDN_READ_IDLE_MS * 1000;
        int read = -ESP_ERR_HTTP_EAGAIN;
        while (!_cdn_read_interrupted(http)) {
            const int64_t remaining_ms = (deadline - esp_timer_get_time() + 999) / 1000;
            if (remaining_ms <= 0) break;
            esp_http_client_set_timeout_ms(http->client, remaining_ms < CDN_READ_POLL_MS ? (int)remaining_ms : CDN_READ_POLL_MS);
            read = esp_http_client_read(http->client, buffer, len);
            if (read != -ESP_ERR_HTTP_EAGAIN) break;
            vTaskDelay(1);
        }
        esp_http_client_set_timeout_ms(http->client, 8000);
        return read;
    }
    if (http->gzip_encoding == false) {
        return esp_http_client_read(http->client, buffer, len);
    }
    // use gzip to uncompress data
    return gzip_miniz_read(http->gzip, (uint8_t *)buffer, len);
}

static esp_gmf_err_io_t _http_skip_bytes(http_stream_t *http, char *buffer, uint32_t buffer_size)
{
    while (http->skip_bytes > 0) {
        if (http->base.seek_pos != UINT64_MAX) {
            return ESP_GMF_IO_ABORT;
        }
        uint32_t want = (http->skip_bytes > buffer_size) ? buffer_size : (uint32_t)http->skip_bytes;
        int rlen = _http_read_data(http, buffer, (int)want);
        if (rlen <= 0) {
            if (http->direct_cdn && _cdn_read_interrupted(http)) return ESP_GMF_IO_ABORT;
            ESP_LOGE(TAG, "Failed to skip HTTP body to the seek position, ret: %d", rlen);
            return ESP_GMF_IO_FAIL;
        }
        http->skip_bytes -= (uint64_t)rlen;
    }
    return ESP_GMF_IO_OK;
}

static esp_gmf_err_t _http_new(void *cfg, esp_gmf_obj_handle_t *io)
{
    return esp_gmf_io_http_init(cfg, io);
}

static esp_gmf_err_t _http_get_score(esp_gmf_io_handle_t handle, const char *url, int *score)
{
    *score = ESP_GMF_IO_SCORE_NONE;
    if (strncasecmp(url, "http://", 7) == 0 || strncasecmp(url, "https://", 8) == 0) {
        *score = ESP_GMF_IO_SCORE_STANDARD;
    }
    return ESP_GMF_ERR_OK;
}

static int64_t _managed_fetch_headers(http_stream_t *http)
{
    const int64_t deadline = esp_timer_get_time() + (int64_t)MANAGED_HTTP_HEADER_WAIT_MS * 1000;
    int64_t length = ESP_FAIL;
    while (!atomic_load(&http->interrupt_read) && !http->base._is_abort && !http->base._is_done) {
        const int64_t left_us = deadline - esp_timer_get_time();
        if (left_us <= 0) break;
        const int remaining_ms = (int)((left_us + 999) / 1000);
        const int poll_ms = remaining_ms < MANAGED_HTTP_HEADER_POLL_MS ? remaining_ms : MANAGED_HTTP_HEADER_POLL_MS;
        if (esp_http_client_set_timeout_ms(http->client, poll_ms) != ESP_OK) break;
        // IDF retains the partially parsed headers on EAGAIN. Keep reading
        // this response; issuing another GET would claim the same stream twice.
        length = esp_http_client_fetch_headers(http->client);
        if (length != -ESP_ERR_HTTP_EAGAIN) break;
    }
    if (esp_http_client_set_timeout_ms(http->client, MANAGED_HTTP_IO_TIMEOUT_MS) != ESP_OK ||
        atomic_load(&http->interrupt_read) || http->base._is_abort || http->base._is_done ||
        esp_timer_get_time() > deadline) return ESP_FAIL;
    return length;
}

static esp_gmf_err_t _http_open_at(esp_gmf_io_handle_t self, bool resume)
{
    http_stream_t *http = (http_stream_t *)self;
    esp_gmf_err_t err;
    if (http->is_open) {
        ESP_LOGW(TAG, "The HTTP already opened, %p", http);
        return ESP_GMF_ERR_OK;
    }
    http->_errno = 0;
    http->skip_bytes = 0;
    esp_gmf_info_file_t info = {0};
    esp_gmf_io_get_info((esp_gmf_io_handle_t)http, &info);
    char *uri = (char *)info.uri;
    if (uri == NULL) {
        ESP_LOGE(TAG, "Error open connection, uri = NULL");
        return ESP_GMF_ERR_FAIL;
    }

    http_io_cfg_t *http_io_cfg = (http_io_cfg_t *)OBJ_GET_CFG(http);
    const bool music_cdn = hosino_ncm_audio_url(uri);
    http->direct_cdn = music_cdn && !http_io_cfg->hosino_managed_live && !http_io_cfg->event_handle &&
                       !http_io_cfg->hosino_authorization && http_io_cfg->dir == ESP_GMF_IO_DIR_READER;
    http->relay_mime = hosino_ncm_relay_mime(uri);
    if (http->relay_mime) {
        if (http_io_cfg->hosino_managed_live || http_io_cfg->hosino_authorization ||
            http_io_cfg->event_handle || http_io_cfg->dir != ESP_GMF_IO_DIR_READER) return ESP_GMF_ERR_FAIL;
        http->relay_has_type = false;
    }
    if (http->relay_mime || http->direct_cdn) {
        http->content_range[0] = 0;
        http->relay_bad_header = false;
    }
    const uint64_t requested = resume && (http->relay_mime || http->direct_cdn) ? http->source_next : info.pos;
    if (http->direct_cdn && !resume) {
        http->connect_times = 0;
        if (!requested) http->source_size = 0;
    }
    if (http_io_cfg->hosino_managed_live &&
        (!hosino_network_url_allowed(uri, http_io_cfg->hosino_allowed_base_url) ||
         !http_io_cfg->hosino_authorization ||
         strncmp(http_io_cfg->hosino_authorization, "Bearer ", 7) != 0 ||
         !hosino_network_token_valid(http_io_cfg->hosino_authorization + 7) || info.pos != 0)) {
        ESP_LOGE(TAG, "Managed stream source rejected");
        return ESP_GMF_ERR_FAIL;
    }
    ESP_LOGI(TAG, "HTTP Open (URL redacted), managed=%d", http_io_cfg->hosino_managed_live);
    if (http->client == NULL) {
        esp_http_client_config_t http_cfg = {
            .url = uri,
            .event_handler = _http_event_handle,
            .user_data = self,
            .timeout_ms = http_io_cfg->hosino_managed_live ? MANAGED_HTTP_IO_TIMEOUT_MS :
                          (music_cdn || http->relay_mime ? 8000 : 30 * 1000),
            .disable_auto_redirect = http_io_cfg->hosino_managed_live || music_cdn || http->relay_mime,
            .buffer_size = HTTP_STREAM_BUFFER_SIZE,
            .buffer_size_tx = 1024,
            .cert_pem = http_io_cfg->cert_pem,
        };
#ifdef CONFIG_MBEDTLS_CERTIFICATE_BUNDLE
        http_cfg.crt_bundle_attach = http_io_cfg->crt_bundle_attach;
#ifndef CONFIG_ESP_TLS_SKIP_SERVER_CERT_VERIFY
        if (http_cfg.crt_bundle_attach == NULL) {
            http_cfg.crt_bundle_attach = esp_crt_bundle_attach;
        }
#endif  /* CONFIG_ESP_TLS_SKIP_SERVER_CERT_VERIFY */
#endif  /* CONFIG_MBEDTLS_CERTIFICATE_BUNDLE */
        http->client = esp_http_client_init(&http_cfg);
        ESP_GMF_CHECK(TAG, http->client, return ESP_GMF_ERR_MEMORY_LACK, "Failed to initialize http client");
    } else {
        if (esp_http_client_set_url(http->client, uri) != ESP_OK) return ESP_GMF_ERR_FAIL;
    }
    if (http_io_cfg->hosino_managed_live) {
        if (esp_http_client_set_header(http->client, "Authorization", http_io_cfg->hosino_authorization) != ESP_OK ||
            esp_http_client_set_header(http->client, "Accept-Encoding", "identity") != ESP_OK)
            return ESP_GMF_ERR_FAIL;
    } else if ((http->relay_mime || http->direct_cdn) &&
               esp_http_client_set_header(http->client, "Accept-Encoding", "identity") != ESP_OK) {
        return ESP_GMF_ERR_FAIL;
    }

    if ((http->direct_cdn ? requested : info.pos) == 0) {
        http->range_not_supported = false;
    }
    if (requested && (http->range_not_supported == false)) {
        char rang_header[32];
        snprintf(rang_header, sizeof(rang_header), "bytes=%" PRIu64 "-", requested);
        if (esp_http_client_set_header(http->client, "Range", rang_header) != ESP_OK) return ESP_GMF_ERR_FAIL;
    } else {
        esp_http_client_delete_header(http->client, "Range");
    }

    if (dispatch_hook(self, HTTP_STREAM_PRE_REQUEST, NULL, 0) != ESP_GMF_ERR_OK) {
        ESP_LOGE(TAG, "Failed to process user callback:%d", __LINE__);
        return ESP_GMF_ERR_FAIL;
    }

    if (http_io_cfg->dir == ESP_GMF_IO_DIR_WRITER) {
        err = esp_http_client_open(http->client, -1);
        if (err == ESP_GMF_ERR_OK) {
            http->is_open = true;
        }
        return err;
    }

    char *buffer = NULL;
    int post_len = esp_http_client_get_post_field(http->client, &buffer);
_stream_redirect:
    if (http->gzip_encoding) {
        gzip_miniz_deinit(http->gzip);
        http->gzip = NULL;
        http->gzip_encoding = false;
    }
    if ((err = esp_http_client_open(http->client, post_len)) != ESP_GMF_ERR_OK) {
        ESP_LOGE(TAG, "Failed to open http stream");
        return err;
    }

    int wrlen = dispatch_hook(self, HTTP_STREAM_ON_REQUEST, buffer, post_len);
    if (wrlen < 0) {
        ESP_LOGE(TAG, "Failed to process user callback:%d", __LINE__);
        return ESP_GMF_ERR_FAIL;
    }
    if (post_len && buffer && wrlen == 0) {
        if (esp_http_client_write(http->client, buffer, post_len) <= 0) {
            ESP_LOGE(TAG, "Failed to write data to http stream");
            return ESP_GMF_ERR_FAIL;
        }
        ESP_LOGD(TAG, "len=%d, data=%s", post_len, buffer);
    }

    if (dispatch_hook(self, HTTP_STREAM_POST_REQUEST, NULL, 0) < 0) {
        esp_http_client_close(http->client);
        return ESP_GMF_ERR_FAIL;
    }
    /**
     * Due to the total byte of content has been changed after seek, set info.total_bytes at beginning only.
     */
    int64_t cur_pos = http_io_cfg->hosino_managed_live ? _managed_fetch_headers(http) :
                                                        esp_http_client_fetch_headers(http->client);
    if (http->direct_cdn) {
        const int code = esp_http_client_get_status_code(http->client);
        const uint64_t length = cur_pos > 0 ? (uint64_t)cur_pos : 0;
        uint64_t total = http->source_size;
        bool valid = cur_pos >= 0 && !http->relay_bad_header;
        if (code == 206) {
            // The request is open-ended. Verify both the first byte and the
            // full size before appending anything to an already buffered file.
            if (!total && length && length <= UINT64_MAX - requested) total = requested + length;
            char expected[sizeof(http->content_range)];
            snprintf(expected, sizeof(expected), "bytes %" PRIu64 "-%" PRIu64 "/%" PRIu64, requested, total ? total-1 : 0, total);
            valid = valid && requested < total && (!length || length == total-requested) &&
                    !strcmp(http->content_range, expected);
        } else if (code == 200) {
            valid = valid && !http->content_range[0] && (!total || !length || length == total);
            if (length) total = length;
            if (requested) {
                http->range_not_supported = true;
                http->skip_bytes = requested;
            }
            valid = valid && (!total || requested <= total);
        } else {
            valid = false;
        }
        if (!valid) {
            ESP_LOGW(TAG, "Rejected music CDN response (HTTP %d)", code);
            esp_http_client_close(http->client);
            return ESP_GMF_ERR_FAIL;
        }
        http->source_size = total;
        http->source_next = requested;
        esp_gmf_io_set_size(self, total);
        http->is_open = true;
        return ESP_GMF_ERR_OK;
    }
    if (http->relay_mime) {
        const int code = esp_http_client_get_status_code(http->client);
        const uint64_t total = http->source_size;
        bool valid = cur_pos > 0 && !esp_http_client_is_chunked_response(http->client) &&
                     http->relay_has_type && !http->relay_bad_header;
        if (requested) {
            char expected[sizeof(http->content_range)];
            if (requested >= total) valid = false;
            else {
                snprintf(expected, sizeof(expected), "bytes %" PRIu64 "-%" PRIu64 "/%" PRIu64, requested, total-1, total);
                valid = valid && code == 206 && (uint64_t)cur_pos == total-requested && !strcmp(http->content_range, expected);
            }
        } else {
            valid = valid && code == 200 && !http->content_range[0] && (!total || (uint64_t)cur_pos == total);
        }
        if (!valid) {
            ESP_LOGW(TAG, "Rejected music relay response (HTTP %d)", code);
            esp_http_client_close(http->client);
            return ESP_GMF_ERR_FAIL;
        }
        if (!requested) http->source_size = (uint64_t)cur_pos;
        http->source_next = requested;
        esp_gmf_io_set_size(self, http->source_size);
        http->is_open = true;
        return ESP_GMF_ERR_OK;
    }
    if (http_io_cfg->hosino_managed_live && cur_pos < 0) {
        esp_http_client_close(http->client);
        return ESP_GMF_ERR_FAIL;
    }
    esp_gmf_io_get_info((esp_gmf_io_handle_t)http, &info);
    if (info.pos <= 0) {
        info.size = cur_pos;
    }

    ESP_LOGI(TAG, "The total size is %d bytes", (int)info.size);
    int status_code = esp_http_client_get_status_code(http->client);
    if (http_io_cfg->hosino_managed_live && status_code != 200) {
        esp_http_client_close(http->client);
        return ESP_GMF_ERR_FAIL;
    }
    if (status_code == 301 || status_code == 302) {
        if (music_cdn) { esp_http_client_close(http->client); return ESP_GMF_ERR_FAIL; }
        esp_http_client_set_redirection(http->client);
        goto _stream_redirect;
    }
    if (status_code != 200 && status_code != 206) {
        ESP_LOGE(TAG, "Invalid HTTP stream, status code = %d", status_code);
        return ESP_GMF_ERR_FAIL;
    }
    if (info.pos > 0 && status_code == 200) {
        http->range_not_supported = true;
        http->skip_bytes = info.pos;
        ESP_LOGW(TAG, "Server ignored HTTP Range (status 200), [%p-%s], skip %llu bytes on read",
                 http, OBJ_GET_TAG(http), info.pos);
    }
    esp_gmf_io_set_size(self, info.size);
    http->is_open = true;

    return ESP_GMF_ERR_OK;
}

static esp_gmf_err_t _http_open(esp_gmf_io_handle_t self)
{
    http_stream_t *http = (http_stream_t *)self;
    atomic_store(&http->interrupt_read, false);
    esp_gmf_err_t err = _http_open_at(self, false);
    if (err != ESP_GMF_ERR_OK) return err;
    esp_gmf_info_file_t info = {0};
    esp_gmf_io_get_info(self, &info);
    const size_t length = info.uri ? strcspn(info.uri, "?") : 0;
    if (http->direct_cdn && length >= 5 && !strncasecmp(info.uri + length - 5, ".flac", 5)) {
        if (!http->rewind_bytes)
            http->rewind_bytes = heap_caps_malloc(FLAC_REWIND_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        http->rewind_begin = http->rewind_end = http->read_cursor = info.pos;
    } else if (http->rewind_bytes) {
        heap_caps_free(http->rewind_bytes);
        http->rewind_bytes = NULL;
    }
    return ESP_GMF_ERR_OK;
}

static esp_gmf_err_t _http_prev_close(esp_gmf_io_handle_t self)
{
    http_stream_t *http = (http_stream_t *)self;
    const http_io_cfg_t *cfg = (const http_io_cfg_t *)OBJ_GET_CFG(http);
    if (cfg->hosino_managed_live) atomic_store(&http->interrupt_read, true);
    if (http->direct_cdn) {
        /* GMF uses this callback for both close and seek. Its IO worker may
         * have already opened the new range and cleared seek_pos when the
         * seek caller finally invokes prev_close. Do not turn that wakeup
         * into a stop on the new connection. */
        const uintptr_t caller = atomic_load(&http->seek_caller);
        const bool from_seek = caller ? caller == (uintptr_t)xTaskGetCurrentTaskHandle() :
                                        http->base.seek_pos != UINT64_MAX;
        if (!from_seek) atomic_store(&http->interrupt_read, true);
        return ESP_GMF_ERR_OK;
    }
    if (http->is_open && (http->base.dir == ESP_GMF_IO_DIR_WRITER)) {
        do {
            if (dispatch_hook(self, HTTP_STREAM_POST_REQUEST, NULL, 0) < 0) {
                break;
            }
            if (esp_http_client_fetch_headers(http->client) < 0) {
                break;
            }
            if (dispatch_hook(self, HTTP_STREAM_FINISH_REQUEST, NULL, 0) < 0) {
                break;
            }
        } while (0);
    }
#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 5, 3)
    if (http->client) {
        int fd = esp_http_client_get_socket(http->client);
        if (fd) {
            shutdown(fd, SHUT_RDWR);
        }
    }
#endif  /* ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 5, 3) */
    return ESP_GMF_ERR_OK;
}

static esp_gmf_err_t _http_close(esp_gmf_io_handle_t self)
{
    http_stream_t *http = (http_stream_t *)self;
    ESP_LOGD(TAG, "_http_close, %p", http);
    http->is_open = false;
    if (http->gzip) {
        gzip_miniz_deinit(http->gzip);
        http->gzip = NULL;
    }
    if (http->client) {
        esp_http_client_close(http->client);
        esp_http_client_cleanup(http->client);
        http->client = NULL;
    }
    return ESP_GMF_ERR_OK;
}

static esp_gmf_err_t _http_reconnect(esp_gmf_io_handle_t self, bool resume)
{
    esp_gmf_err_t err = ESP_GMF_ERR_OK;
    ESP_GMF_NULL_CHECK(TAG, self, return ESP_GMF_ERR_FAIL);
    err |= _http_close(self);
    err |= _http_open_at(self, resume);
    return err;
}

static int _http_read(esp_gmf_io_handle_t self, char *buffer, int len, TickType_t ticks_to_wait, void *context)
{
    http_stream_t *http = (http_stream_t *)self;
    int wrlen = dispatch_hook(self, HTTP_STREAM_ON_RESPONSE, buffer, len);
    int rlen = wrlen;
    if (rlen == 0) {
        rlen = _http_read_data(http, buffer, len);
    }
    if (rlen <= 0) {
        http->_errno = esp_http_client_get_errno(http->client);
        ESP_LOGW(TAG, "No more data, errno: %d, rlen = %d", http->_errno, rlen);
        if (http->_errno != 0) {  // Error occuered, reset connection
            ESP_LOGE(TAG, "Got %d errno(%s)", http->_errno, strerror(http->_errno));
        }
    }
    ESP_LOGD(TAG, "req length = %d, read = %d", len, rlen);
    return rlen;
}

static int _http_write(esp_gmf_io_handle_t self, char *buffer, int len, TickType_t ticks_to_wait, void *context)
{
    http_stream_t *http = (http_stream_t *)self;
    int wrlen = dispatch_hook(self, HTTP_STREAM_ON_REQUEST, buffer, len);
    if (wrlen < 0) {
        ESP_LOGE(TAG, "Failed to process user callback:%d", __LINE__);
        return ESP_GMF_ERR_FAIL;
    }
    if (wrlen > 0) {
        return wrlen;
    }
    if ((wrlen = esp_http_client_write(http->client, buffer, len)) <= 0) {
        http->_errno = esp_http_client_get_errno(http->client);
        ESP_LOGE(TAG, "Failed to write data to http stream, wrlen = %d, errno = %d(%s)", wrlen, http->_errno, strerror(http->_errno));
    }
    return wrlen;
}

static esp_gmf_err_t _http_destroy(esp_gmf_io_handle_t self)
{
    http_stream_t *http = (http_stream_t *)self;
    ESP_LOGD(TAG, "%s-%p", __FUNCTION__, http);
    if (http->client) _http_close(self); /* A failed open may never reach the normal close callback. */
    heap_caps_free(http->rewind_bytes);
    void *cfg = OBJ_GET_CFG(self);
    if (cfg) {
        esp_gmf_oal_free(cfg);
    }
    esp_gmf_io_deinit(self);
    esp_gmf_oal_free(http);
    return ESP_GMF_ERR_OK;
}

static esp_gmf_err_t _http_seek(esp_gmf_io_handle_t handle, uint64_t pos)
{
    http_stream_t *http = (http_stream_t *)handle;
    http_io_cfg_t *cfg = (http_io_cfg_t *)OBJ_GET_CFG(http);
    if (cfg->hosino_managed_live) return ESP_GMF_ERR_FAIL;
    ESP_LOGD(TAG, "HTTP Seek to: %lld, %p", pos, http);
    _http_close(handle);
    if ((http->relay_mime || http->direct_cdn) && pos && pos == http->source_size) {
        http->source_next = pos;
        return ESP_GMF_ERR_OK;
    }
    return _http_open_at(handle, false);
}

int hosino_gmf_io_read_cached(esp_gmf_io_handle_t handle, void *buffer, uint32_t size,
                              int (*read_source)(void *,uint32_t,void *), void *ctx)
{
    esp_gmf_io_t *base = (esp_gmf_io_t *)handle;
    if (!base || base->open != _http_open || !((http_stream_t *)handle)->rewind_bytes)
        return read_source(buffer, size, ctx);
    http_stream_t *http = (http_stream_t *)handle;
    if (atomic_load(&http->interrupt_read) || base->_is_abort) return -1;
    uint32_t copied = 0;
    const uint64_t available = http->rewind_end - http->read_cursor;
    const uint32_t cached = available < size ? (uint32_t)available : size;
    uint8_t *out = buffer;
    while (copied < cached) {
        size_t index = http->read_cursor % FLAC_REWIND_BYTES;
        size_t n = FLAC_REWIND_BYTES - index;
        if (n > cached - copied) n = cached - copied;
        memcpy(out + copied, http->rewind_bytes + index, n);
        copied += n;
        http->read_cursor += n;
    }
    if (copied == size) return (int)copied;
    const int received = read_source(out + copied, size - copied, ctx);
    if (received <= 0) return copied ? (int)copied : received;
    uint32_t offset = (unsigned)received > FLAC_REWIND_BYTES ? (unsigned)received - FLAC_REWIND_BYTES : 0;
    const uint64_t end = http->rewind_end + (unsigned)received;
    while (offset < (unsigned)received) {
        size_t index = (http->rewind_end + offset) % FLAC_REWIND_BYTES;
        size_t n = FLAC_REWIND_BYTES - index;
        if (n > (unsigned)received - offset) n = (unsigned)received - offset;
        memcpy(http->rewind_bytes + index, out + copied + offset, n);
        offset += n;
    }
    http->read_cursor = http->rewind_end = end;
    if (end - http->rewind_begin > FLAC_REWIND_BYTES) http->rewind_begin = end - FLAC_REWIND_BYTES;
    return (int)copied + received;
}

esp_gmf_err_t hosino_gmf_io_seek(esp_gmf_io_handle_t handle, uint64_t pos)
{
    esp_gmf_io_t *base = (esp_gmf_io_t *)handle;
    if (!base || base->open != _http_open || !((http_stream_t *)handle)->direct_cdn)
        return esp_gmf_io_seek(handle, pos);
    http_stream_t *http = (http_stream_t *)handle;
    if (atomic_load(&http->interrupt_read) || base->_is_abort) return ESP_GMF_ERR_FAIL;
    if (http->rewind_bytes && pos >= http->rewind_begin && pos <= http->rewind_end) {
        http->read_cursor = pos;
        return ESP_GMF_ERR_OK;
    }
    uintptr_t idle = 0;
    if (!atomic_compare_exchange_strong(&http->seek_caller, &idle, (uintptr_t)xTaskGetCurrentTaskHandle()))
        return ESP_GMF_ERR_FAIL;
    esp_gmf_err_t result = esp_gmf_io_seek(handle, pos);
    atomic_store(&http->seek_caller, 0);
    if (result == ESP_GMF_ERR_OK && http->rewind_bytes)
        http->rewind_begin = http->rewind_end = http->read_cursor = pos;
    return result;
}

static esp_gmf_err_io_t _http_acquire_read(esp_gmf_io_handle_t handle, void *payload, uint32_t wanted_size, int block_ticks)
{
    http_stream_t *http = (http_stream_t *)handle;
    esp_gmf_payload_t *pload = (esp_gmf_payload_t *)payload;
    if ((http->relay_mime || http->direct_cdn) && http->source_size && http->source_next == http->source_size) {
        pload->valid_size = 0;
        pload->is_done = true;
        return ESP_GMF_IO_OK;
    }
    if (http->skip_bytes > 0) {
        esp_gmf_err_io_t skip_ret = _http_skip_bytes(http, (char *)pload->buf, wanted_size);
        if (skip_ret != ESP_GMF_IO_OK) {
            pload->valid_size = 0;
            return skip_ret;
        }
    }
    int rlen = _http_read(handle, (char *)pload->buf, wanted_size, block_ticks, NULL);
    if (http->direct_cdn && _cdn_read_interrupted(http)) {
        pload->valid_size = 0;
        return ESP_GMF_IO_ABORT;
    }
    if (http->direct_cdn && rlen == -ESP_ERR_HTTP_EAGAIN) {
        ESP_LOGW(TAG, "Music CDN idle limit reached (%d ms)", CDN_READ_IDLE_MS);
        pload->valid_size = 0;
        return ESP_GMF_IO_FAIL;
    }
    if (http->relay_mime || http->direct_cdn) {
        // A premature FIN must not be published as EOF. Reconnect at the
        // producer cursor: the extractor may still be behind the GMF ring.
        if (rlen == 0 && (http->source_size || !esp_http_client_is_complete_data_received(http->client))) rlen = -1;
        if (rlen > 0) {
            if (http->source_size && (uint64_t)rlen > http->source_size - http->source_next) return ESP_GMF_IO_FAIL;
            http->source_next += (unsigned)rlen;
        }
    }
    ESP_LOGD(TAG, "Read len: %d-%ld", rlen, wanted_size);
    if (rlen > 0) {
        pload->valid_size = rlen;
        http->connect_times = 0;
    } else if (rlen == 0) {
        pload->valid_size = 0;
        http_io_cfg_t *cfg = (http_io_cfg_t *)OBJ_GET_CFG(http);
        if (cfg->hosino_managed_live && !esp_http_client_is_complete_data_received(http->client)) {
            ESP_LOGE(TAG, "Managed HTTP stream ended before its terminal chunk");
            return ESP_GMF_IO_FAIL;
        }
        pload->is_done = true;
        ESP_LOGI(TAG, "No more data, ret: %d", rlen);
    } else {
        pload->valid_size = 0;
        http_io_cfg_t *cfg = (http_io_cfg_t *)OBJ_GET_CFG(http);
        if (cfg->hosino_managed_live) return ESP_GMF_IO_FAIL;
        if (http->base.seek_pos != UINT64_MAX) {
            return ESP_GMF_IO_ABORT;
        }
        ESP_LOGE(TAG, "The error is happened in reading data, return value: %d, error msg: %s", rlen, strerror(http->_errno));
        if (http->connect_times > HTTP_MAX_CONNECT_TIMES ||
            (http->direct_cdn && http->connect_times == HTTP_MAX_CONNECT_TIMES)) {
            ESP_LOGE(TAG, "Reconnect times more than %d, disconnect http stream", http->connect_times);
            return ESP_GMF_IO_FAIL;
        }
        http->connect_times++;
        esp_gmf_err_t ret = _http_reconnect(handle, true);
        if (ret != ESP_GMF_ERR_OK) {
            ESP_LOGE(TAG, "Failed to reset http connection");
            return ESP_GMF_IO_FAIL;
        } else {
            ESP_LOGW(TAG, "Reconnect to peer successful");
        }
    }
    return ESP_GMF_IO_OK;
}

static esp_gmf_err_io_t _http_release_read(esp_gmf_io_handle_t handle, void *payload, int block_ticks)
{
    return ESP_GMF_IO_OK;
}

static esp_gmf_err_io_t _http_acquire_write(esp_gmf_io_handle_t handle, void *payload, uint32_t wanted_size, int block_ticks)
{
    return ESP_GMF_IO_OK;
}

static esp_gmf_err_io_t _http_release_write(esp_gmf_io_handle_t handle, void *payload, int block_ticks)
{
    http_stream_t *http = (http_stream_t *)handle;
    esp_gmf_payload_t *pload = (esp_gmf_payload_t *)payload;
    size_t wlen_total = _http_write(handle, (char *)pload->buf, pload->valid_size, block_ticks, NULL);
    if (wlen_total <= 0) {
        ESP_LOGE(TAG, "The error is happened in writing data, error msg:%s", strerror(http->_errno));
        return ESP_GMF_IO_FAIL;
    }
    return ESP_GMF_IO_OK;
}

static esp_gmf_err_t _http_reload(esp_gmf_io_handle_t handle, const char *new_uri)
{
    http_stream_t *http = (http_stream_t *)handle;
    // Each ticket gets a new, credential-free HTTP client. Never switch a
    // relay client to a different URI or reuse another client's headers.
    if (http->relay_mime || hosino_ncm_relay_mime(new_uri)) return ESP_GMF_ERR_FAIL;
    esp_gmf_err_t ret = ESP_GMF_ERR_OK;
    http->is_open = false;
    esp_gmf_io_set_uri(handle, new_uri);
    ret = _http_open(handle);
    if (ret != ESP_GMF_ERR_OK) {
        ret = _http_reconnect(handle, false);
    }
    return ret;
}

esp_gmf_err_t esp_gmf_io_http_reset(esp_gmf_io_handle_t handle)
{
    ESP_GMF_NULL_CHECK(TAG, handle, return ESP_GMF_ERR_INVALID_ARG);
    return ESP_GMF_ERR_OK;
}

esp_gmf_err_t esp_gmf_io_http_set_server_cert(esp_gmf_io_handle_t handle, const char *cert)
{
    ESP_GMF_NULL_CHECK(TAG, handle, return ESP_GMF_ERR_INVALID_ARG;);
    ESP_GMF_NULL_CHECK(TAG, cert, return ESP_GMF_ERR_INVALID_ARG);
    http_io_cfg_t *http_io_cfg = (http_io_cfg_t *)OBJ_GET_CFG(handle);
    http_io_cfg->cert_pem = cert;
    return ESP_GMF_ERR_OK;
}

esp_gmf_err_t esp_gmf_io_http_set_event_callback(esp_gmf_io_handle_t handle, http_io_event_handle_t event_callback)
{
    ESP_GMF_NULL_CHECK(TAG, handle, return ESP_GMF_ERR_INVALID_ARG;);
    if (((http_stream_t *)handle)->relay_mime) return ESP_GMF_ERR_INVALID_ARG;
    http_io_cfg_t *http_io_cfg = (http_io_cfg_t *)OBJ_GET_CFG(handle);
    http_io_cfg->event_handle = event_callback;
    return ESP_GMF_ERR_OK;
}

esp_gmf_err_t esp_gmf_io_http_init(http_io_cfg_t *config, esp_gmf_io_handle_t *io)
{
    ESP_GMF_NULL_CHECK(TAG, config, return ESP_GMF_ERR_INVALID_ARG);
    ESP_GMF_NULL_CHECK(TAG, io, return ESP_GMF_ERR_INVALID_ARG);
    *io = NULL;
    esp_gmf_err_t ret = ESP_GMF_ERR_OK;
    http_stream_t *http = esp_gmf_oal_calloc(1, sizeof(http_stream_t));
    ESP_GMF_MEM_VERIFY(TAG, http, return ESP_GMF_ERR_MEMORY_LACK,
                       "http stream", sizeof(http_stream_t));
    atomic_init(&http->direct_cdn, false);
    atomic_init(&http->interrupt_read, false);
    atomic_init(&http->seek_caller, 0);
    esp_gmf_obj_t *obj = (esp_gmf_obj_t *)http;
    obj->new_obj = _http_new;
    obj->del_obj = _http_destroy;
    http_io_cfg_t *cfg = esp_gmf_oal_calloc(1, sizeof(*config));
    ESP_GMF_MEM_VERIFY(TAG, cfg, {ret = ESP_GMF_ERR_MEMORY_LACK; goto _http_init_fail;}, "http stream configuration", sizeof(*config));
    memcpy(cfg, config, sizeof(*config));
    esp_gmf_obj_set_config(obj, cfg, sizeof(*config));
    ret = esp_gmf_obj_set_tag(obj, "io_http");
    ESP_GMF_RET_ON_NOT_OK(TAG, ret, goto _http_init_fail, "Failed to set obj tag");
    http->base.dir = config->dir;
    http->base.type = ESP_GMF_IO_TYPE_BLOCK;
    http->base.get_score = _http_get_score;
    http->base.open = _http_open;
    http->base.seek = _http_seek;
    http->base.prev_close = _http_prev_close;
    http->base.close = _http_close;
    http->base.reset = esp_gmf_io_http_reset;
    http->base.reload = _http_reload;
    if (config->dir == ESP_GMF_IO_DIR_WRITER) {
        http->base.acquire_write = _http_acquire_write;
        http->base.release_write = _http_release_write;
    } else if (config->dir == ESP_GMF_IO_DIR_READER) {
        http->base.acquire_read = _http_acquire_read;
        http->base.release_read = _http_release_read;
    } else {
        ESP_LOGE(TAG, "Does not set read or write function");
        ret = ESP_GMF_ERR_NOT_SUPPORT;
        goto _http_init_fail;
    }
    esp_gmf_io_cfg_t io_cfg = {
        .thread = {
            .stack = config->io_cfg.thread.stack,
            .prio = config->io_cfg.thread.prio,
            .core = config->io_cfg.thread.core,
            .stack_in_ext = config->io_cfg.thread.stack_in_ext,
        },
        .buffer_cfg = {
            .io_size = config->io_cfg.buffer_cfg.io_size,
            .buffer_size = config->io_cfg.buffer_cfg.buffer_size,
        },
        .enable_speed_monitor = config->io_cfg.enable_speed_monitor,
    };
    ret = esp_gmf_io_init(&http->base, &io_cfg);
    if (ret != ESP_GMF_ERR_OK) {
        goto _http_init_fail;
    }
    *io = obj;
    ESP_LOGD(TAG, "Initialization, %s-%p", OBJ_GET_TAG(http), http);
    return ESP_GMF_ERR_OK;
_http_init_fail:
    esp_gmf_obj_delete(obj);
    return ret;
}
