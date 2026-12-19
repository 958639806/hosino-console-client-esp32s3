// SPDX-License-Identifier: Apache-2.0
#include "DeskTransport.hpp"
#include "DeskPair.hpp"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <new>
#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_jpeg_dec.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "mbedtls/x509_crt.h"
#include "nvs.h"
#include "storage_service.h"

namespace desk {
namespace {
constexpr int Width = 480, Height = 272, PixelBytes = Width * Height * 2;
constexpr int MaxPacket = 96 * 1024, Header = 12;
constexpr size_t FileLimit = 4096;
constexpr char File[] = STORAGE_SERVICE_MOUNT_POINT "/desk-watch.json";
constexpr char Space[] = "desk_watch", Key[] = "pair_v1";
constexpr auto External = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;

void wipe(void *mem, size_t n)
{
    auto *s = static_cast<volatile unsigned char *>(mem);
    while (n--) *s++ = 0;
}

// No DNS, proxy paths, userinfo, suffixes or alternate numeric spellings.
bool privateOrigin(const char *url, char (&host)[16])
{
    if (!url || strncmp(url, "https://", 8)) return false;
    const char *s = url + 8;
    unsigned octet[4]{};
    for (int i = 0; i < 4; i++) {
        const char *begin = s;
        while (*s >= '0' && *s <= '9') {
            if (s - begin == 3) return false;
            octet[i] = octet[i] * 10 + (*s++ - '0');
        }
        if (s == begin || octet[i] > 255 || (s - begin > 1 && *begin == '0')) return false;
        if (i != 3 && *s++ != '.') return false;
    }
    const bool lan = octet[0] == 10 || (octet[0] == 172 && octet[1] >= 16 && octet[1] <= 31) ||
                     (octet[0] == 192 && octet[1] == 168);
    if (!lan || strcmp(s, ":8756")) return false;
    const unsigned hostBits = octet[0] == 10 ? octet[1] : octet[0] == 172 ? octet[1] & 15 : 0;
    const unsigned last = octet[0] == 10 ? 255 : octet[0] == 172 ? 15 : 0;
    if ((!hostBits && !octet[2] && !octet[3]) ||
        (hostBits == last && octet[2] == 255 && octet[3] == 255)) return false;
    const size_t n = s - (url + 8);
    memcpy(host, url + 8, n);
    host[n] = 0;
    return true;
}

// Reject nested input before cJSON can recurse on the small MCU worker stack.
bool flatJson(const char *s, size_t length)
{
    bool quoted = false, escaped = false;
    int depth = 0;
    for (size_t i = 0; i < length; ++i) {
        const char ch = s[i];
        if (!ch) return false;
        if (quoted) {
            if (escaped) {
                if (ch == 'u' && length - i >= 5 && !memcmp(s + i, "u0000", 5)) return false;
                escaped = false;
            } else if (ch == '\\') escaped = true;
            else if (ch == '"') quoted = false;
        } else if (ch == '"') quoted = true;
        else if (ch == '[' || ch == ']') return false;
        else if (ch == '{' && ++depth > 1) return false;
        else if (ch == '}' && --depth < 0) return false;
    }
    return depth == 0 && !quoted;
}

bool parsePair(char *data, size_t length, Pair &p)
{
    if (!length || length > FileLimit || !flatJson(data, length)) return false;
    data[length] = 0;
    cJSON *doc = cJSON_ParseWithLengthOpts(data, length + 1, nullptr, true);
    if (!doc) return false;
    const char *url = nullptr, *pem = nullptr;
    char *token = nullptr;
    bool ok = cJSON_IsObject(doc);
    for (auto *node = doc->child; node && ok; node = node->next) {
        if (!node->string) { ok = false; break; }
        auto *v = cJSON_GetStringValue(node);
        if (!strcmp(node->string, "url")) { ok = v && !url; url = v; }
        else if (!strcmp(node->string, "caPem")) { ok = v && !pem; pem = v; }
        else if (!strcmp(node->string, "token")) { ok = v && !token; token = v; }
    }
    ok = ok && privateOrigin(url, p.host) && token && strlen(token) == 64 &&
         strspn(token, "0123456789abcdefABCDEF") == 64 && pem &&
         strlen(pem) < sizeof(p.ca) && !strncmp(pem, "-----BEGIN CERTIFICATE-----", 27);
    constexpr char footer[] = "-----END CERTIFICATE-----";
    const char *end = ok ? strstr(pem, footer) : nullptr;
    if (end) end += sizeof(footer) - 1;
    ok = end && !end[strspn(end, "\r\n")];
    if (ok) {
        mbedtls_x509_crt crt;
        mbedtls_x509_crt_init(&crt);
        ok = mbedtls_x509_crt_parse(&crt, reinterpret_cast<const unsigned char *>(pem), strlen(pem)+1) == 0 &&
             !crt.next;
        mbedtls_x509_crt_free(&crt);
    }
    if (ok) {
        snprintf(p.endpoint, sizeof(p.endpoint), "%s/v1/frame", url);
        snprintf(p.auth, sizeof(p.auth), "Bearer %s", token);
        memcpy(p.ca, pem, strlen(pem)+1);
    }
    for (auto *node = doc->child; node; node = node->next) {
        char *v = cJSON_GetStringValue(node);
        if (v) wipe(v, strlen(v));
    }
    cJSON_Delete(doc);
    if (!ok) wipe(&p, sizeof(p));
    return ok;
}

enum class Op { Idle, Load, Import, Forget, Stream };
struct View { int z = 100, cx = 5000, cy = 5000, fps = 15; };
struct Click { uint32_t seq = 0; int x = 0, y = 0; bool right = false; };
struct Frame { uint8_t *data = nullptr; uint32_t seq = 0; bool control = false; };
struct Shared {
    TaskHandle_t task = nullptr;
    bool active = false, inFlight = false;
    uint32_t generation = 0, revision = 0;
    Info status{};
    Op op = Op::Idle;
    View view{};
    Click click{};
    Frame pending{}, shown{};
    uint8_t *spare = nullptr;
} state;

// Never hold the mutex over TLS, decoding, SD or flash I/O. Only the GUI
// releases a borrowed frame, even after a timeout or application shutdown.
struct Lock {
    static SemaphoreHandle_t mutex()
    {
        static StaticSemaphore_t storage;
        static SemaphoreHandle_t handle = xSemaphoreCreateMutexStatic(&storage);
        return handle;
    }
    Lock() { xSemaphoreTake(mutex(), portMAX_DELAY); }
    ~Lock() { xSemaphoreGive(mutex()); }
};

bool current(uint32_t generation)
{
    Lock lock;
    return state.active && generation == state.generation;
}

void clearDisplay()
{
    heap_caps_free(state.pending.data);
    heap_caps_free(state.spare);
    state.pending = state.shown = {};
    state.spare = nullptr;
    state.click = {};
    state.inFlight = state.status.control = false;
    state.status.fps = state.status.latency = 0;
}

void setStatus(State value, const char *message)
{
    state.status.state = value;
    snprintf(state.status.message, sizeof(state.status.message), "%s", message);
}

void issue(Op op, State phase, const char *message)
{
    ++state.generation;
    state.op = op;
    clearDisplay();
    setStatus(phase, message);
    if (state.task) xTaskNotifyGive(state.task);
}

// The worker runs on an internal stack. The temporary flash source is also
// internal, as the flash driver can disable access to external RAM.
struct Credentials {
    Pair pair{}, candidate{};
    char file[FileLimit + 1]{};

    const char *load()
    {
        return loadPair(pair, file, sizeof(file));
    }

    const char *readCard()
    {
        storage_service_lease_t lease{};
        if (storage_service_acquire(&lease) != ESP_OK) return "请先插入存储卡";
        FILE *src = fopen(File, "rb");
        size_t n = src ? fread(file, 1, sizeof(file), src) : 0;
        const bool read = src && !ferror(src);
        if (src) fclose(src);
        storage_service_release(&lease);
        if (!read) return "未找到 desk-watch.json";
        if (!parsePair(file, n, candidate)) return "配对文件或证书无效";
        auto *buf = heap_caps_malloc(n, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        if (!buf) return "内存不足，请先关闭其他应用";
        memcpy(buf, file, n);
        nvs_handle_t h;
        auto err = nvs_open(Space, NVS_READWRITE, &h);
        if (err == ESP_OK) {
            err = nvs_set_blob(h, Key, buf, n);
            if (err == ESP_OK) err = nvs_commit(h);
            nvs_close(h);
        }
        wipe(buf, n);
        heap_caps_free(buf);
        if (err != ESP_OK) return "无法保存配对，原配对未替换";
        pair = candidate;
        return nullptr;
    }

    const char *forget()
    {
        nvs_handle_t h;
        auto err = nvs_open(Space, NVS_READWRITE, &h);
        if (err == ESP_OK) {
            err = nvs_erase_key(h, Key);
            if (err == ESP_OK) err = nvs_commit(h);
            nvs_close(h);
        }
        if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND) return "无法移除配对，请重试";
        wipe(&pair, sizeof(pair));
        return nullptr;
    }
};

uint32_t be32(const uint8_t *s)
{
    return (uint32_t(s[0]) << 24) | (uint32_t(s[1]) << 16) | (uint32_t(s[2]) << 8) | s[3];
}

int command(char *body, size_t capacity, const View &v, const Click &click)
{
    return snprintf(body, capacity,
        "{\"z\":%d,\"cx\":%d,\"cy\":%d,\"fps\":%d,\"action\":\"%s\",\"x\":%d,\"y\":%d,\"frame\":%lu}",
        v.z, v.cx, v.cy, v.fps, click.seq ? (click.right ? "right" : "left") : "none",
        click.x, click.y, (unsigned long)click.seq);
}

struct Stream {
    esp_http_client_handle_t http = nullptr;
    jpeg_dec_handle_t jpeg = nullptr;
    uint8_t *wire = nullptr, *pixels = nullptr;
    uint32_t seq = 0;
    int64_t lastWarning = -2000000;

    ~Stream()
    {
        if (http) esp_http_client_cleanup(http);
        if (jpeg) jpeg_dec_close(jpeg);
        heap_caps_free(wire);
        heap_caps_free(pixels);
    }

    const char *open(const Pair &pair)
    {
        if (!pair.host[0]) return "请先导入电脑配对";
        wire = static_cast<uint8_t *>(heap_caps_aligned_alloc(16, MaxPacket, External));
        jpeg_dec_config_t config = DEFAULT_JPEG_DEC_CONFIG();
        config.output_type = JPEG_PIXEL_FORMAT_RGB565_LE;
        if (!wire || jpeg_dec_open(&config, &jpeg) != JPEG_ERR_OK) return "图像内存不足";
        esp_http_client_config_t cfg{};
        cfg.url = pair.endpoint;
        cfg.cert_pem = pair.ca;
        cfg.method = HTTP_METHOD_POST;
        cfg.timeout_ms = 3500;
        cfg.buffer_size = 8192;
        cfg.buffer_size_tx = 768;
        cfg.disable_auto_redirect = true;
        cfg.max_authorization_retries = -1;
        cfg.keep_alive_enable = true;
        http = esp_http_client_init(&cfg);
        if (!http || esp_http_client_set_header(http, "Authorization", pair.auth) != ESP_OK ||
            esp_http_client_set_header(http, "Content-Type", "application/json") != ESP_OK)
            return "无法初始化安全连接";
        return nullptr;
    }

    const char *request(uint32_t generation, uint32_t revision, const View &v, const Click &click,
                        uint32_t &flags)
    {
        char body[144];
        int n = command(body, sizeof(body), v, click);
        if (n < 1 || n >= int(sizeof(body))) return "请求参数有误";
        if (!current(generation)) return "已断开";
        // Use the low-level fixed-length API: perform() may retry certain HTTP
        // requests, while pointer input must be submitted at most once.
        if (esp_http_client_open(http, n) != ESP_OK) return "连接失败，请检查电脑端和证书";
        {
            Lock lock;
            if (!state.active || generation != state.generation) return "已断开";
            if (click.seq && revision != state.revision) {
                // A gesture changed the viewport while the header was in flight.
                // Keep Content-Length, cancel only the click, and drain the reply.
                int used = command(body, sizeof(body), v, {});
                if (used <= 0 || used > n) return "已取消点击";
                memset(body + used, ' ', n - used);
            }
        }
        if (esp_http_client_write(http, body, n) != n) return "连接中断，请重新连接";
        const auto length = esp_http_client_fetch_headers(http);
        const int status = esp_http_client_get_status_code(http);
        if (status == 401) return "配对已失效，请重新导入";
        if (status == 403) return "电脑未允许共享，请检查电脑端";
        if (status == 409) return "共享已结束或已被占用";
        if (status == 503) return "电脑画面不可用，请检查主屏幕";
        if (status != 200 || length < Header + 4 || length > MaxPacket ||
            esp_http_client_is_chunked_response(http)) return "无法获取画面，请检查电脑端";
        int got = 0;
        while (got < length) {
            if (!current(generation)) return "已断开";
            int count = esp_http_client_read(http, reinterpret_cast<char *>(wire + got),
                                             std::min(8192, static_cast<int>(length) - got));
            if (count <= 0) return "连接中断，请重新连接";
            got += count;
        }
        if (!esp_http_client_is_complete_data_received(http) || memcmp(wire, "DSK1", 4))
            return "画面数据不完整";
        const uint32_t next = be32(wire + 4);
        flags = be32(wire + 8);
        if (!next || next <= seq || (flags & ~3U)) return "电脑端协议不匹配";
        seq = next;
        if (!current(generation)) return "已断开";
        if (wire[Header] != 0xff || wire[Header+1] != 0xd8 ||
            wire[got-2] != 0xff || wire[got-1] != 0xd9) return "画面数据不完整";
        jpeg_dec_io_t io{};
        io.inbuf = wire + Header;
        io.inbuf_len = got - Header;
        jpeg_dec_header_info_t info{};
        int size = 0;
        if (jpeg_dec_parse_header(jpeg, &io, &info) != JPEG_ERR_OK ||
            info.width != Width || info.height != Height ||
            jpeg_dec_get_outbuf_len(jpeg, &size) != JPEG_ERR_OK || size != PixelBytes)
            return "画面尺寸或格式不匹配";
        if (!pixels) {
            Lock lock;
            std::swap(pixels, state.spare);
        }
        if (!pixels) pixels = static_cast<uint8_t *>(heap_caps_aligned_alloc(64, PixelBytes, External));
        if (!pixels) return "画面内存不足，请关闭其他应用";
        io.outbuf = pixels;
        // Some esp_new_jpeg variants only populate out_size in block mode.
        // Geometry and the exact required byte count were checked above.
        if (jpeg_dec_process(jpeg, &io) != JPEG_ERR_OK || (io.out_size && io.out_size != PixelBytes))
            return "画面解码失败，请重新连接";
        return nullptr;
    }

    const char *run(const Pair &pair, uint32_t generation)
    {
        if (const char *why = open(pair)) return why;
        int frames = 0;
        int64_t epoch = esp_timer_get_time();
        for (;;) {
            View view;
            Click click;
            uint32_t revision;
            {
                Lock lock;
                if (!state.active || generation != state.generation) return nullptr;
                view = state.view;
                revision = state.revision;
                click = state.click;
                state.click = {};
                state.inFlight = click.seq != 0;
            }
            const int64_t begin = esp_timer_get_time();
            uint32_t flags = 0;
            if (const char *why = request(generation, revision, view, click, flags)) return why;
            const int64_t now = esp_timer_get_time();
            {
                Lock lock;
                if (!state.active || generation != state.generation) return nullptr;
                state.inFlight = false;
                state.status.control = (flags & 1) != 0;
                if (!state.status.control) {
                    state.click = {};
                    state.shown.control = false;
                }
                if (revision != state.revision) continue;
                // Replace an unconsumed frame, never the one LVGL still displays.
                std::swap(state.pending.data, pixels);
                state.pending.seq = seq;
                state.pending.control = flags & 1;
                state.status.latency = int((now - begin + 500) / 1000);
                ++frames;
                if (now - epoch >= 1000000) {
                    state.status.fps = int((frames * 1000000LL + (now-epoch)/2) / (now-epoch));
                    frames = 0;
                    epoch = now;
                }
                if (flags & 2) lastWarning = now;
                setStatus(State::Streaming, now - lastWarning < 1350000 ? "画面已变化或点到黑边，点击已忽略" : "");
            }
            const auto left = 1000000 / view.fps - (esp_timer_get_time() - begin);
            if (left > 1000) ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(unsigned(left / 1000)));
        }
    }
};

void worker(void *arg)
{
    auto &creds = *static_cast<Credentials *>(arg);
    for (;;) {
        uint32_t generation;
        Op op;
        {
            Lock lock;
            if (!state.active) {
                state.task = nullptr;
                break;
            }
            op = state.op;
            state.op = Op::Idle;
            generation = state.generation;
        }
        if (op == Op::Idle) {
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            continue;
        }
        const char *why = nullptr;
        if (op == Op::Load) {
            wipe(&creds.pair, sizeof(creds.pair));
            why = creds.load();
        } else if (op == Op::Import) why = creds.readCard();
        else if (op == Op::Forget) why = creds.forget();
        else if (op == Op::Stream) {
            Stream stream;
            why = stream.run(creds.pair, generation);
        }
        wipe(creds.file, sizeof(creds.file));
        wipe(&creds.candidate, sizeof(creds.candidate));
        Lock lock;
        if (!state.active || generation != state.generation) continue;
        clearDisplay();
        snprintf(state.status.host, sizeof(state.status.host), "%s", creds.pair.host);
        if (why) setStatus(State::Error, why);
        else if (!creds.pair.host[0]) setStatus(State::Unpaired, op == Op::Forget ? "已移除配对" : "请先导入电脑配对");
        else setStatus(State::Ready, op == Op::Import ? "配对已保存" : "已配对");
    }
    creds.~Credentials();
    wipe(&creds, sizeof(creds));
    heap_caps_free(&creds);
    vTaskDeleteWithCaps(nullptr);
}
} // namespace

const char *loadPair(Pair &pair, char *scratch, size_t capacity)
{
    wipe(&pair, sizeof(pair));
    if (!scratch || capacity <= FileLimit) return "内存不足";
    nvs_handle_t h;
    esp_err_t err = nvs_open(Space, NVS_READONLY, &h);
    size_t n = FileLimit;
    if (err == ESP_OK) {
        err = nvs_get_blob(h, Key, scratch, &n);
        nvs_close(h);
    }
    if (err == ESP_ERR_NVS_NOT_FOUND) return nullptr;
    const bool ok = err == ESP_OK && parsePair(scratch, n, pair);
    wipe(scratch, capacity);
    return ok ? nullptr : "配对记录不可用，请重新导入";
}

bool start()
{
    Lock lock;
    if (state.active) return true;
    state.active = true;
    state.status = {};
    state.view = {};
    issue(Op::Load, State::Importing, "正在读取配对");
    if (state.task) return true;
    auto *memory = heap_caps_malloc(sizeof(Credentials), External);
    auto *creds = memory ? new(memory) Credentials : nullptr;
    if (creds && xTaskCreateWithCaps(worker, "desk_watch", 9216, creds, 4, &state.task,
                                    MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) == pdPASS) return true;
    if (creds) { creds->~Credentials(); heap_caps_free(creds); }
    state.task = nullptr;
    state.active = false;
    setStatus(State::Error, "内存不足，请先关闭其他应用");
    return false;
}

void shutdown()
{
    Lock lock;
    state.active = false;
    state.status = {};
    issue(Op::Idle, State::Unpaired, "");
}

void connect()
{
    Lock lock;
    if (!state.active || state.status.state == State::Importing ||
        state.status.state == State::Streaming || state.status.state == State::Connecting) return;
    if (!state.status.host[0]) { setStatus(State::Unpaired, "请先导入电脑配对"); return; }
    issue(Op::Stream, State::Connecting, "正在连接电脑");
}

void disconnect()
{
    Lock lock;
    if (!state.active || state.status.state == State::Importing) return;
    issue(Op::Idle, state.status.host[0] ? State::Ready : State::Unpaired, "已断开");
}

void importPair()
{
    Lock lock;
    if (state.active && state.status.state != State::Importing)
        issue(Op::Import, State::Importing, "正在导入电脑配对");
}

void forget()
{
    Lock lock;
    if (state.active && state.status.state != State::Importing)
        issue(Op::Forget, State::Importing, "正在移除配对");
}

Info info()
{
    Lock lock;
    return state.status;
}

void view(int zoom, int cx, int cy, int fps)
{
    Lock lock;
    if (!state.active) return;
    View next{std::clamp(zoom, 100, 400),std::clamp(cx, 0, 10000),std::clamp(cy, 0, 10000),
              fps <= 10 ? 10 : fps >= 20 ? 20 : 15};
    if (next.z != state.view.z || next.cx != state.view.cx || next.cy != state.view.cy) {
        ++state.revision;
        state.click = {};
        state.shown = {};
        if (!state.spare) std::swap(state.spare, state.pending.data);
        heap_caps_free(state.pending.data);
        state.pending = {};
    }
    state.view = next;
}

bool click(int x, int y, bool right)
{
    Lock lock;
    if (!state.active || state.status.state != State::Streaming || !state.status.control ||
        !state.shown.seq || !state.shown.control || state.inFlight || state.click.seq ||
        x < 0 || x >= Width || y < 0 || y >= Height) return false;
    state.click = {state.shown.seq, x, y, right};
    state.shown.control = false; // each displayed sequence accepts at most one pointer action
    xTaskNotifyGive(state.task);
    return true;
}

uint8_t *takeFrame()
{
    Lock lock;
    if (state.status.state != State::Streaming || !state.pending.data) return nullptr;
    state.shown = state.pending;
    state.pending = {};
    return state.shown.data;
}

void recycle(uint8_t *pixels)
{
    if (!pixels) return;
    Lock lock;
    if (state.shown.data == pixels) state.shown = {};
    if (state.active && state.status.state == State::Streaming && !state.spare)
        state.spare = pixels;
    else heap_caps_free(pixels);
}
} // namespace desk
