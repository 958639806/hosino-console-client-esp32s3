// SPDX-License-Identifier: Apache-2.0
#include "CodexWatchTransport.hpp"

#include <cctype>
#include <cstdio>
#include <cstring>
#include <new>
#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "nvs.h"
#include "storage_service.h"

namespace codex_watch {
namespace {
constexpr char kNamespace[] = "codex_watch";
constexpr char kPairKey[] = "pair";
constexpr char kPairPath[] = STORAGE_SERVICE_MOUNT_POINT "/codex-watch.json";
constexpr uint32_t kSubmit = 1;
constexpr uint32_t kStop = 2;

void wipe(void *data, size_t size)
{
    auto *p = static_cast<volatile unsigned char *>(data);
    while (size--) *p++ = 0;
}

const char *jsonText(const cJSON *json, const char *field)
{
    return cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(json, field));
}
} // namespace

Transport *Transport::create()
{
    void *memory = heap_caps_malloc(sizeof(Transport), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!memory) return nullptr;
    auto *self = new (memory) Transport;
    if (xTaskCreate(taskMain, "codex_watch", 8192, self, 4, &self->_task) != pdPASS) {
        self->~Transport();
        heap_caps_free(self);
        return nullptr;
    }
    return self;
}

void Transport::release()
{
    xTaskNotify(_task, kStop, eSetBits);
}

bool Transport::idle() const
{
    return _state.load(std::memory_order_acquire) == State::Idle;
}

bool Transport::submit(Op op, const char *json)
{
    if (!idle()) return false;
    if (json && strlcpy(_body, json, sizeof(_body)) >= sizeof(_body)) return false;
    if (!json) _body[0] = 0;
    _reply.op = op;
    _state.store(State::Running, std::memory_order_release);
    xTaskNotify(_task, kSubmit, eSetBits);
    return true;
}

const Transport::Reply *Transport::reply() const
{
    return _state.load(std::memory_order_acquire) == State::Ready ? &_reply : nullptr;
}

void Transport::consume()
{
    _state.store(State::Idle, std::memory_order_release);
}

void Transport::taskMain(void *arg)
{
    auto *self = static_cast<Transport *>(arg);
    self->run();
    self->~Transport();
    wipe(self, sizeof(Transport));
    heap_caps_free(self);
    vTaskDelete(nullptr);
}

void Transport::run()
{
    loadPairing();
    uint32_t flags = 0;
    while (xTaskNotifyWait(0, UINT32_MAX, &flags, portMAX_DELAY) == pdTRUE) {
        if (flags & kStop) break;
        if (!(flags & kSubmit) || _state.load(std::memory_order_acquire) != State::Running) continue;
        _reply.status = 0;
        _reply.local = LocalResult::None;
        _reply.length = 0;
        _reply.body[0] = 0;
        if (_reply.op == Op::Import) importPairing();
        else if (_reply.op == Op::Forget) forgetPairing();
        else perform();
        wipe(_body, sizeof(_body));
        _state.store(State::Ready, std::memory_order_release);
    }
    closeHttp();
}

bool Transport::parsePairing(const char *json, size_t size)
{
    cJSON *root = cJSON_ParseWithLengthOpts(json, size + 1, nullptr, true);
    if (!root) return false;
    const char *url = jsonText(root, "url");
    const char *token = jsonText(root, "token");
    const char *pem = jsonText(root, "caPem");
    bool valid = url && strncmp(url, "https://", 8) == 0 &&
                 token && strlen(token) == 64 &&
                 pem && strncmp(pem, "-----BEGIN CERTIFICATE-----", 27) == 0 &&
                 strlen(pem) < sizeof(_candidate.caPem);
    if (valid) {
        size_t urlLength = strlen(url);
        if (urlLength > 8 && url[urlLength - 1] == '/') --urlLength;
        valid = urlLength > 8 && urlLength + sizeof("/v1") <= sizeof(_candidate.endpoint);
        for (size_t i = 8; valid && i < urlLength; ++i) {
            const auto c = static_cast<unsigned char>(url[i]);
            valid = std::isalnum(c) || c == '.' || c == '-' || c == ':' || c == '[' || c == ']';
        }
        for (size_t i = 0; valid && i < 64; ++i) {
            valid = std::isxdigit(static_cast<unsigned char>(token[i]));
        }
        if (valid) {
            snprintf(_candidate.endpoint, sizeof(_candidate.endpoint), "%.*s/v1", static_cast<int>(urlLength), url);
            snprintf(_candidate.auth, sizeof(_candidate.auth), "Bearer %s", token);
            strlcpy(_candidate.caPem, pem, sizeof(_candidate.caPem));
        }
    }
    if (token) wipe(const_cast<char *>(token), strlen(token));
    cJSON_Delete(root);
    return valid;
}

void Transport::loadPairing()
{
    nvs_handle_t nvs;
    if (nvs_open(kNamespace, NVS_READONLY, &nvs) != ESP_OK) return;
    size_t size = kPairFileSize;
    if (nvs_get_blob(nvs, kPairKey, _pairFile, &size) == ESP_OK && size <= kPairFileSize) {
        _pairFile[size] = 0;
        if (parsePairing(_pairFile, size)) _pair = _candidate;
    }
    nvs_close(nvs);
    wipe(_pairFile, sizeof(_pairFile));
    wipe(&_candidate, sizeof(_candidate));
}

void Transport::importPairing()
{
    _reply.local = LocalResult::MissingFile;
    storage_service_lease_t lease = {};
    if (storage_service_acquire(&lease) != ESP_OK) return;
    FILE *file = fopen(kPairPath, "rb");
    size_t size = file ? fread(_pairFile, 1, sizeof(_pairFile), file) : 0;
    const bool readOk = file && !ferror(file);
    if (file) fclose(file);
    storage_service_release(&lease);
    if (file) {
        const bool fits = readOk && size > 0 && size <= kPairFileSize;
        if (fits) _pairFile[size] = 0;
        _reply.local = LocalResult::BadPairing;
        if (fits && parsePairing(_pairFile, size)) {
            _reply.local = LocalResult::StorageError;
            nvs_handle_t nvs;
            if (nvs_open(kNamespace, NVS_READWRITE, &nvs) == ESP_OK) {
                esp_err_t status = nvs_set_blob(nvs, kPairKey, _pairFile, size);
                if (status == ESP_OK) status = nvs_commit(nvs);
                nvs_close(nvs);
                if (status == ESP_OK) {
                    closeHttp();
                    _pair = _candidate;
                    _reply.local = LocalResult::Saved;
                }
            }
        }
    }
    wipe(_pairFile, sizeof(_pairFile));
    wipe(&_candidate, sizeof(_candidate));
}

void Transport::forgetPairing()
{
    _reply.local = LocalResult::StorageError;
    nvs_handle_t nvs;
    if (nvs_open(kNamespace, NVS_READWRITE, &nvs) != ESP_OK) return;
    esp_err_t status = nvs_erase_key(nvs, kPairKey);
    if (status == ESP_OK) status = nvs_commit(nvs);
    nvs_close(nvs);
    if (status == ESP_OK || status == ESP_ERR_NVS_NOT_FOUND) {
        closeHttp();
        wipe(&_pair, sizeof(_pair));
        _reply.local = LocalResult::Forgotten;
    }
}

esp_err_t Transport::httpEvent(esp_http_client_event_t *event)
{
    auto *self = static_cast<Transport *>(event->user_data);
    if (event->event_id == HTTP_EVENT_ON_HEADER) self->_sawHeader = true;
    if (event->event_id != HTTP_EVENT_ON_DATA || event->data_len <= 0) return ESP_OK;
    auto &reply = self->_reply;
    const size_t length = static_cast<size_t>(event->data_len);
    if (length >= sizeof(reply.body) - reply.length) {
        self->_overflow = true;
        return ESP_FAIL;
    }
    memcpy(reply.body + reply.length, event->data, length);
    reply.length += length;
    reply.body[reply.length] = 0;
    return ESP_OK;
}

void Transport::perform()
{
    if (!_pair.endpoint[0]) {
        _reply.local = LocalResult::Unpaired;
        return;
    }
    _overflow = false;
    _sawHeader = false;
    if (!_http) {
        esp_http_client_config_t config = {};
        config.url = _pair.endpoint;
        config.cert_pem = _pair.caPem;
        config.method = HTTP_METHOD_POST;
        config.timeout_ms = 4800;
        config.disable_auto_redirect = true;
        config.max_authorization_retries = -1;
        config.user_data = this;
        config.event_handler = httpEvent;
        _http = esp_http_client_init(&config);
    }
    if (_http && esp_http_client_set_header(_http, "Content-Type", "application/json") == ESP_OK &&
        esp_http_client_set_header(_http, "Authorization", _pair.auth) == ESP_OK &&
        esp_http_client_set_post_field(_http, _body, static_cast<int>(strlen(_body))) == ESP_OK) {
        const esp_err_t result = esp_http_client_perform(_http);
        if (result == ESP_OK && !_overflow) {
            _reply.status = esp_http_client_get_status_code(_http);
            return;
        }
        // IDF returns ESP_FAIL for a 401 with authentication retries disabled.
        if (_sawHeader && esp_http_client_get_status_code(_http) == 401) {
            _reply.status = 401;
            _reply.length = 0;
            _reply.body[0] = 0;
            closeHttp();
            return;
        }
        ESP_LOGW("codex_watch", "HTTPS request failed: %s (%s)", esp_err_to_name(result),
                 _overflow ? "reply too large" : "transport");
    }
    closeHttp();
    _reply.local = LocalResult::NetworkError;
}

void Transport::closeHttp()
{
    if (_http) esp_http_client_cleanup(_http);
    _http = nullptr;
}

} // namespace codex_watch
