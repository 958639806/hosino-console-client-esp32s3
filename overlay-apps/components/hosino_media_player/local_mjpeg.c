// SPDX-License-Identifier: Apache-2.0
#include "local_mjpeg.h"
#include "esp_video_dec_mjpeg.h"
#include "esp_heap_caps.h"
#include <stdlib.h>
#include <string.h>

typedef struct {
    esp_video_dec_handle_t stock;
    uint8_t *packet;
    size_t capacity;
    uint16_t visible_height;
} local_decoder_t;

// The outer call already passes through the playback profiler.
esp_vc_err_t __real_esp_video_dec_process(esp_video_dec_handle_t, esp_video_dec_in_frame_t *,
                                          esp_video_dec_out_frame_t *);

// Return the height field of an interleaved baseline 4:2:0 scan. Its final
// partial MCU has exactly the same entropy coding as a full 16-line MCU.
static size_t height_field(const uint8_t *p, size_t size, uint16_t *width, uint16_t *height)
{
    if (size < 4 || p[0] != 0xff || p[1] != 0xd8) return 0;
    size_t i = 2, field = 0;
    uint8_t ids[3] = {0};
    while (i < size && p[i++] == 0xff) {
        while (i < size && p[i] == 0xff) ++i;
        if (size - i < 3) return 0;
        uint8_t marker = p[i++];
        size_t len = ((size_t)p[i] << 8) | p[i+1];
        if (len < 2 || len > size - i) return 0;
        if (marker == 0xc0) {
            if (field || len != 17 || p[i+2] != 8 || p[i+7] != 3 ||
                p[i+9] != 0x22 || p[i+12] != 0x11 || p[i+15] != 0x11) return 0;
            *height = ((uint16_t)p[i+3] << 8) | p[i+4];
            *width = ((uint16_t)p[i+5] << 8) | p[i+6];
            if (!*width || *width > 480 || (*width & 15) || !*height || *height > 480 || !(*height & 15)) return 0;
            field = i+3;
            ids[0]=p[i+8]; ids[1]=p[i+11]; ids[2]=p[i+14];
        } else if (marker == 0xda) {
            return field && len == 12 && p[i+2] == 3 && p[i+3] == ids[0] &&
                   p[i+5] == ids[1] && p[i+7] == ids[2] && p[i+9] == 0 &&
                   p[i+10] == 63 && p[i+11] == 0 ? field : 0;
        } else if (!(marker == 0xc4 || marker == 0xdb || marker == 0xdd ||
                     marker == 0xfe || (marker >= 0xe0 && marker <= 0xef))) {
            return 0;
        }
        i += len;
    }
    return 0;
}

static esp_vc_err_t caps(esp_video_dec_caps_t *c)
{
    esp_video_codec_query_t q = {.codec_type=ESP_VIDEO_CODEC_TYPE_MJPEG, .codec_cc=ESP_VIDEO_DEC_SW_MJPEG_TAG};
    esp_vc_err_t err = esp_video_dec_query_caps(&q, c);
    if (err == ESP_VC_ERR_OK) {
        static const esp_video_codec_pixel_fmt_t format = ESP_VIDEO_CODEC_PIXEL_FMT_RGB565_LE;
        c->out_fmts = &format;
        c->out_fmt_num = 1;
        c->set_caps = 0;
    }
    return err;
}

static esp_vc_err_t open_local(esp_video_dec_cfg_t *cfg, esp_video_dec_handle_t *out)
{
    if (!cfg || !out || cfg->out_fmt != ESP_VIDEO_CODEC_PIXEL_FMT_RGB565_LE) return ESP_VC_ERR_INVALID_ARG;
    local_decoder_t *d = calloc(1, sizeof(*d));
    if (!d) return ESP_VC_ERR_NO_MEMORY;
    esp_video_dec_cfg_t base = *cfg;
    base.codec_cc = ESP_VIDEO_DEC_SW_MJPEG_TAG;
    esp_vc_err_t err = esp_video_dec_open(&base, &d->stock);
    if (err != ESP_VC_ERR_OK) { free(d); return err; }
    *out = d;
    return ESP_VC_ERR_OK;
}

static esp_vc_err_t decode(esp_video_dec_handle_t handle, esp_video_dec_in_frame_t *in,
                           esp_video_dec_out_frame_t *out)
{
    local_decoder_t *d = handle;
    uint16_t w=0, h=0;
    d->visible_height = 0;
    size_t field = in->data && out->data && in->size <= 256*1024 ? height_field(in->data, in->size, &w, &h) : 0;
    unsigned padded = (h+15u) & ~15u;
    if (field && out->size >= w*padded*2u) {
        if (in->size > d->capacity) {
            uint8_t *buf = heap_caps_realloc(d->packet, in->size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (buf) { d->packet = buf; d->capacity = in->size; }
        }
        if (in->size <= d->capacity) {
            memcpy(d->packet, in->data, in->size);
            d->packet[field] = padded >> 8;
            d->packet[field+1] = padded;
            esp_video_dec_in_frame_t private_in = *in;
            private_in.data = d->packet;
            esp_vc_err_t err = __real_esp_video_dec_process(d->stock, &private_in, out);
            if (err == ESP_VC_ERR_OK && out->decoded_size == w*padded*2u) {
                in->consumed = private_in.consumed;
                out->decoded_size = w*h*2u;
                d->visible_height = h;
                return ESP_VC_ERR_OK;
            }
        }
    }
    return __real_esp_video_dec_process(d->stock, in, out);
}

static esp_vc_err_t info(esp_video_dec_handle_t handle, esp_video_codec_frame_info_t *frame)
{
    local_decoder_t *d = handle;
    esp_vc_err_t err = esp_video_dec_get_frame_info(d->stock, frame);
    if (err == ESP_VC_ERR_OK && d->visible_height) frame->res.height = d->visible_height;
    return err;
}

static esp_vc_err_t close_local(esp_video_dec_handle_t handle)
{
    local_decoder_t *d = handle;
    esp_vc_err_t err = esp_video_dec_close(d->stock);
    heap_caps_free(d->packet);
    free(d);
    return err;
}

static esp_vc_err_t set_local(esp_video_dec_handle_t handle, esp_video_dec_set_type_t type, void *data, uint32_t size)
{
    (void)handle; (void)type; (void)data; (void)size;
    return ESP_VC_ERR_NOT_SUPPORTED;
}

const esp_video_dec_ops_t *hosino_local_mjpeg_ops(void)
{
    static const esp_video_dec_ops_t ops = {.get_caps=caps, .open=open_local, .decode=decode,
                                            .get_frame_info=info, .set=set_local, .close=close_local};
    return &ops;
}
