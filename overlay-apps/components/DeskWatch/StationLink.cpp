// SPDX-License-Identifier: Apache-2.0
#include "StationLink.hpp"
#include "DeskPair.hpp"
#include <cstdio>
#include <cstring>
#include <new>
#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "mbedtls/sha256.h"
#include "nvs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

namespace station {
namespace {
constexpr int MaxReply = 4096;
constexpr int64_t FreshUs = 5000000;
constexpr int64_t TapLifeUs = 1100000;
constexpr int64_t Second = 1000000;
constexpr auto Ram = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;

struct Guard {
    static SemaphoreHandle_t mutex() {
        static StaticSemaphore_t storage;
        static SemaphoreHandle_t handle = xSemaphoreCreateMutexStatic(&storage);
        return handle;
    }
    Guard() { xSemaphoreTake(mutex(), portMAX_DELAY); }
    ~Guard() { xSemaphoreGive(mutex()); }
};

struct Tap {
    uint32_t rev = 0;
    int page = 0, slot = 0;
    int64_t created = 0;
};

// Save only opaque key identities. Bind to the pairing, not to the PC's
// ephemeral session revision, so restarting Windows never grants permission.
struct SavedStars {
    uint32_t format = 0x53540101;
    uint8_t pairing[16]{};
    Favorites list{};
};
static_assert(sizeof(SavedStars)==92);

bool validStars(const Favorites &list) {
    uint32_t used=0;
    for (const auto &entry:list.items) {
        if (entry.slot==-1 && !entry.signature) continue;
        if (entry.slot<0 || entry.slot>=27 || !entry.signature) return false;
        const uint32_t bit=1u<<entry.slot;
        if (used&bit) return false;
        used|=bit;
    }
    return true;
}

// The ESP flash driver may briefly disable external RAM. Keep the buffer on
// the worker's internal stack for all NVS calls and do no I/O in a GUI event.
bool readStars(SavedStars &out) {
    nvs_handle_t h;
    auto err=nvs_open("desk_watch",NVS_READONLY,&h);
    if (err==ESP_ERR_NVS_NOT_FOUND) return true;
    if (err!=ESP_OK) return false;
    size_t n=sizeof(SavedStars);
    SavedStars old{};
    err=nvs_get_blob(h,"stars_v1",&old,&n);
    nvs_close(h);
    if (err==ESP_ERR_NVS_NOT_FOUND) return true;
    if (err!=ESP_OK || n!=sizeof(old) || old.format!=out.format || !validStars(old.list)) return false;
    if (!memcmp(out.pairing,old.pairing,sizeof(old.pairing))) out.list=old.list;
    return true;
}

bool writeStars(SavedStars &value) {
    nvs_handle_t h;
    auto err=nvs_open("desk_watch",NVS_READWRITE,&h);
    if (err!=ESP_OK) return false;
    err=nvs_set_blob(h,"stars_v1",&value,sizeof(value));
    if (err==ESP_OK) err=nvs_commit(h);
    nvs_close(h);
    return err==ESP_OK;
}

struct Shared {
    uint32_t lease = 0;
    Mode mode = Mode::Monitor;
    Snapshot view{};
    int64_t seen = 0;
    Tap tap{};
    bool reload = false;
    bool paired=false, dirty=false;
    uint32_t writeLease=0;
    SavedStars stars{};
    void bump() { if (!++view.change) ++view.change; }
    void action(Result result) {
        view.result = result;
        ++view.event;
        bump();
    }
};

// One foreground owner. A delayed response never belongs to a newly opened app.
Shared *shared = nullptr;
TaskHandle_t task = nullptr;
uint32_t serial = 0;
bool owns(uint32_t id) { return id && shared && shared->lease == id; }

bool current(uint32_t id) {
    Guard lock;
    return owns(id);
}

void clearSecret(void *ptr, size_t n) {
    auto *p = static_cast<volatile unsigned char *>(ptr);
    while (n--) *p++ = 0;
}

// Bound recursion before parsing a response on the worker's small internal stack.
bool sane(const char *buf, int n) {
    int depth = 0;
    bool quote = false, escape = false;
    for (int i = 0; i < n; ++i) {
        const char c = buf[i];
        if (!c) return false;
        if (quote) {
            if (escape) {
                if (c == 'u' && n - i >= 5 && !memcmp(buf+i, "u0000", 5)) return false;
                escape = false;
            } else if (c == '\\') escape = true;
            else if (c == '"') quote = false;
        } else if (c == '"') quote = true;
        else if (c == '{' || c == '[') { if (++depth > 3) return false; }
        else if ((c == '}' || c == ']') && --depth < 0) return false;
    }
    return !quote && depth == 0;
}

const cJSON *field(const cJSON *obj, const char *name) {
    const cJSON *v = nullptr;
    for (auto *node = obj->child; node; node = node->next) {
        if (!node->string || strcmp(node->string, name)) continue;
        if (v) return nullptr;
        v = node;
    }
    return v;
}

bool number(const cJSON *d, const char *key, int &out, int hi) {
    auto *p = field(d, key);
    if (!cJSON_IsNumber(p) || p->valuedouble < -1 || p->valuedouble > hi ||
        p->valuedouble != p->valueint) return false;
    out = p->valueint;
    return true;
}

bool metrics(const cJSON *doc, Stats &s) {
    return number(doc,"cpu",s.cpu,100) && number(doc,"ram",s.ram,100) &&
           number(doc,"gpu",s.gpu,100) && number(doc,"temp",s.temp,250) &&
           number(doc,"down",s.down,1000000000) && number(doc,"up",s.up,1000000000) &&
           number(doc,"used",s.used,1000000000) && number(doc,"total",s.total,1000000000) &&
           (s.total < 0 || s.used <= s.total) && number(doc,"freq",s.freq,100000) &&
           number(doc,"watts",s.watts,100000) && number(doc,"fps",s.fps,100000);
}

bool caption(const char *name) {
    // Same short label alphabet as the PC editor. Do not pass control characters
    // or invalid byte sequences through to LVGL.
    if (!name) return false;
    int count = 0;
    auto *p = reinterpret_cast<const unsigned char *>(name);
    while (*p) {
        if (++count > 6) return false;
        const unsigned c = *p++;
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '+' || c == '-' || c == '_' || c == ' ') continue;
        if (c < 0xe3 || c > 0xe9 || (p[0]&0xc0) != 0x80 || (p[1]&0xc0) != 0x80) return false;
        const int u = ((c&15)<<12) | ((p[0]&63)<<6) | (p[1]&63);
        if (u < 0x3400 || u > 0x9fff) return false;
        p += 2;
    }
    return true;
}

bool layout(const cJSON *doc, Snapshot &out) {
    const auto *keys = field(doc,"keys");
    const auto *enabled = field(doc,"enabled");
    int rev = 0;
    if (!number(doc,"rev",rev,2147483647) || rev <= 0 || !cJSON_IsBool(enabled) ||
        !cJSON_IsArray(keys) || cJSON_GetArraySize(keys) != 27) return false;
    out.enabled = cJSON_IsTrue(enabled);
    out.rev = static_cast<uint32_t>(rev);
    unsigned i = 0;
    for (auto *item=keys->child; item; item=item->next) {
        if (!cJSON_IsObject(item)) return false;
        const char *name=cJSON_GetStringValue(field(item,"name"));
        const char *icon=cJSON_GetStringValue(field(item,"icon"));
        Key &key = out.keys[i++];
        int tag=0;
        if (cJSON_GetObjectItemCaseSensitive(item,"tag") &&
            (!number(item,"tag",tag,2147483647)||tag<=0)) return false;
        key.tag=uint32_t(tag);
        if (!caption(name) || !icon || !icon[0] || strlen(icon) >= sizeof(key.icon) ||
            strspn(icon,"abcdefghijklmnopqrstuvwxyz") != strlen(icon) ||
            (!*name != !strcmp(icon,"empty"))) return false;
        snprintf(key.name,sizeof(key.name),"%s",name);
        snprintf(key.icon,sizeof(key.icon),"%s",icon);
    }
    return true;
}

struct Worker {
    desk::Pair pair{};
    char data[MaxReply+1]{};
    Snapshot parsed{};
    esp_http_client_handle_t http = nullptr;
    uint32_t owner = 0;
    int64_t due = 0;

    void close() {
        if (http) esp_http_client_cleanup(http);
        http = nullptr;
    }

    bool init() {
        if (http) return true;
        esp_http_client_config_t c{};
        c.url=pair.endpoint;
        c.method=HTTP_METHOD_POST;
        c.cert_pem=pair.ca;
        c.timeout_ms=2600;
        c.buffer_size=2048;
        c.buffer_size_tx=768;
        c.disable_auto_redirect=true;
        c.max_authorization_retries=-1;
        c.keep_alive_enable=true;
        http=esp_http_client_init(&c);
        return http && esp_http_client_set_header(http,"Authorization",pair.auth)==ESP_OK &&
               esp_http_client_set_header(http,"Content-Type","application/json")==ESP_OK;
    }

    // Return HTTP status or a local error. Never retry a press, even on a lost
    // TLS connection. A press is discarded if the tab or layout has changed.
    int exchange(Mode mode, const Tap &tap, bool &sent) {
        char request[139];
        int n;
        if (tap.rev) {
            n=snprintf(request,sizeof(request),
                "{\"op\":\"press\",\"page\":%d,\"slot\":%d,\"rev\":%lu,\"id\":\"%08lx%08lx\"}",
                tap.page,tap.slot,(unsigned long)tap.rev,(unsigned long)esp_random(),(unsigned long)esp_random());
        } else {
            n=snprintf(request,sizeof(request),"{\"op\":\"%s\"}",mode==Mode::Monitor?"stats":"layout");
        }
        if (n<=0 || n>=int(sizeof(request)) || !current(owner) || !init()) return -1;
        if (esp_http_client_open(http,n)!=ESP_OK) return -1;
        {
            Guard lock;
            if (!owns(owner)) return -1;
            if (tap.rev && (tap.rev!=shared->view.rev || !shared->view.enabled ||
                esp_timer_get_time()-tap.created > TapLifeUs ||
                esp_timer_get_time()-shared->seen > FreshUs)) return -3;
        }
        sent=true;
        if (esp_http_client_write(http,request,n)!=n) return -1;
        const int64_t length=esp_http_client_fetch_headers(http);
        const int status=esp_http_client_get_status_code(http);
        if (status!=200) return status>0?status:-1;
        if (length<2 || length>MaxReply || esp_http_client_is_chunked_response(http)) return -2;
        int got=0;
        while (got<length) {
            if (!current(owner)) return -1;
            int count=esp_http_client_read(http,data+got,int(length)-got);
            if (count<=0) return -1;
            got+=count;
        }
        if (!esp_http_client_is_complete_data_received(http) || !sane(data,got)) return -2;
        data[got]=0;
        cJSON *doc=cJSON_ParseWithLengthOpts(data,got+1,nullptr,true);
        bool valid=cJSON_IsObject(doc);
        if (valid) {
            if (tap.rev) valid=cJSON_IsTrue(field(doc,"ok"));
            else if (mode==Mode::Monitor) valid=metrics(doc,parsed.stats);
            else valid=layout(doc,parsed);
        }
        cJSON_Delete(doc);
        return valid?200:-2;
    }

    bool load(Mode mode) {
        close();
        const char *err=desk::loadPair(pair,data,sizeof(data));
        if (!err && pair.host[0]) {
            snprintf(pair.endpoint,sizeof(pair.endpoint),"https://%s:8756/v1/panel",pair.host);
        }
        SavedStars stored{};
        bool canSave=false,readOk=true;
        if (!err && pair.host[0] && mode==Mode::Deck) {
            unsigned char digest[32]{};
            canSave=mbedtls_sha256(reinterpret_cast<const unsigned char *>(pair.auth),
                                  strlen(pair.auth),digest,0)==0;
            memcpy(stored.pairing,digest,sizeof(stored.pairing));
            clearSecret(digest,sizeof(digest));
            readOk=canSave && readStars(stored);
        }
        Guard lock;
        if (!owns(owner)) return false;
        auto &v=shared->view;
        shared->paired=canSave;
        shared->stars=stored;
        v.favorites=stored.list;
        v.favorites_error=!readOk;
        snprintf(v.host,sizeof(v.host),"%s",pair.host);
        if (err || !pair.host[0]) {
            v.state=State::Unpaired;
            snprintf(v.message,sizeof(v.message),"%s",err?err:"请在星野投屏中导入配对");
            due=0;
        }
        shared->bump();
        return !err && pair.host[0];
    }

    void publish(Mode mode, const Tap &tap, int code, bool sent) {
        if (code!=200) close();
        Guard lock;
        if (!owns(owner)) return;
        auto &v=shared->view;
        const auto now=esp_timer_get_time();
        if (tap.rev) {
            Result result=Result::Failed;
            if (code==200) result=Result::Ok;
            else if (code==409 || code==-3) result=Result::Changed;
            else if (code==429) result=Result::Busy;
            else if (code==403 || code==401) result=Result::Denied;
            else if (sent && (code<0 || code>=500)) result=Result::Unknown;
            shared->action(result);
            if (code==200 || code==429) return;
            v.enabled=false;
            // Let the UI show the outcome. The next operation can only read.
            due=now+300000;
            return;
        }
        if (code==200) {
            v.state=State::Ready;
            v.message[0]=0;
            shared->seen=now;
            if (mode==Mode::Monitor) {
                v.stats=parsed.stats;
                ++v.sample;
            } else {
                v.rev=parsed.rev;
                v.enabled=parsed.enabled;
                memcpy(v.keys,parsed.keys,sizeof(v.keys));
            }
            due=now+(mode==Mode::Monitor?Second:3*Second);
        } else {
            v.enabled=false;
            const char *why;
            if (code==401) {
                v.state=State::Unpaired;
                why="配对已失效，请重新导入";
            } else if (code==403) {
                v.state=State::Denied;
                why=mode==Mode::Monitor?"请在电脑端开启性能监控":"请在电脑端开启快捷面板";
            } else if (code==404 || code==405) {
                v.state=State::Version;
                why="请更新电脑端星野投屏";
            } else if (code==-2) {
                v.state=State::Error;
                why="电脑数据格式有误，请检查版本";
            } else {
                v.state=State::Offline;
                why="请在电脑端开始共享，并检查网络";
            }
            snprintf(v.message,sizeof(v.message),"%s",why);
            due=(code==401 || code==404 || code==405)?0:now+4*Second;
        }
        if (shared->tap.rev && (v.state!=State::Ready || !v.enabled || shared->tap.rev!=v.rev)) {
            shared->tap={};
            shared->action(v.state==State::Denied?Result::Denied:Result::Changed);
        }
        shared->bump();
    }

    void run() {
        for (;;) {
            uint32_t next=0;
            Mode mode=Mode::Monitor;
            bool reload=false, saving=false;
            SavedStars copy{};
            Tap tap;
            unsigned wait=portMAX_DELAY;
            {
                Guard lock;
                if (shared->dirty) {
                    // Drain a user edit before ending this worker or replacing
                    // the foreground lease. Multiple quick edits coalesce.
                    saving=true;
                    copy=shared->stars;
                    shared->dirty=false;
                    next=shared->writeLease;
                } else if (!shared->lease) {
                    shared=nullptr;
                    task=nullptr;
                    break;
                } else {
                    next=shared->lease;
                    mode=shared->mode;
                    reload=owner!=next || shared->reload;
                    shared->reload=false;
                    tap=shared->tap;
                    shared->tap={};
                }
            }
            if (saving) {
                const bool ok=writeStars(copy);
                Guard lock;
                if (owns(next) && !shared->dirty && shared->view.favorites_error==ok) {
                    shared->view.favorites_error=!ok;
                    shared->bump();
                }
                continue;
            }
            if (reload) {
                owner=next;
                due=esp_timer_get_time();
                if (!load(mode)) continue;
            } else if (!tap.rev) {
                const auto left=due-esp_timer_get_time();
                if (!due || left>0) {
                    if (due) wait=pdMS_TO_TICKS(unsigned(left/1000)+1);
                    ulTaskNotifyTake(pdTRUE,wait?wait:1);
                    continue;
                }
            }
            bool sent=false;
            const int code=exchange(mode,tap,sent);
            publish(mode,tap,code,sent);
        }
        close();
    }
};

struct Allocation { Shared gui; Worker worker; };

void workerEntry(void *arg) {
    auto *mem=static_cast<Allocation *>(arg);
    mem->worker.run();
    mem->~Allocation();
    clearSecret(mem,sizeof(*mem));
    heap_caps_free(mem);
    vTaskDeleteWithCaps(nullptr);
}
} // namespace

uint32_t start(Mode mode) {
    Guard lock;
    if (!shared) {
        void *raw=heap_caps_malloc(sizeof(Allocation),Ram);
        if (!raw) return 0;
        auto *mem=new(raw) Allocation;
        shared=&mem->gui;
        if (xTaskCreateWithCaps(workerEntry,"station",9216,mem,3,&task,
                                MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT)!=pdPASS) {
            mem->~Allocation();
            heap_caps_free(raw);
            shared=nullptr;
            task=nullptr;
            return 0;
        }
    }
    if (!++serial) ++serial;
    shared->view.~Snapshot();
    new(&shared->view) Snapshot;
    shared->mode=mode;
    shared->paired=false;
    shared->lease=serial;
    shared->tap={};
    shared->seen=0;
    shared->reload=true;
    shared->bump();
    xTaskNotifyGive(task);
    return serial;
}

void stop(uint32_t lease) {
    Guard lock;
    if (!owns(lease)) return;
    shared->lease=0;
    shared->tap={};
    xTaskNotifyGive(task);
}

void refresh(uint32_t lease) {
    Guard lock;
    if (!owns(lease) || shared->view.result==Result::Pending || shared->reload) return;
    shared->view.state=State::Connecting;
    shared->view.enabled=false;
    shared->reload=true;
    shared->bump();
    xTaskNotifyGive(task);
}

bool poll(uint32_t lease, Snapshot &out) {
    Guard lock;
    if (!owns(lease) || shared->view.change==out.change) return false;
    out=shared->view;
    return true;
}

bool press(uint32_t lease, uint32_t rev, int page, int slot) {
    Guard lock;
    if (!owns(lease) || shared->mode!=Mode::Deck || shared->reload ||
        page<0 || page>=3 || slot<0 || slot>=9) return false;
    const auto &v=shared->view;
    const auto now=esp_timer_get_time();
    if (v.state!=State::Ready || v.result==Result::Pending || !v.enabled || !rev ||
        rev!=v.rev || !v.keys[page*9+slot].name[0] || now-shared->seen>FreshUs) return false;
    shared->tap={rev,page,slot,now};
    shared->action(Result::Pending);
    xTaskNotifyGive(task);
    return true;
}
bool saveFavorites(uint32_t lease, uint32_t rev, const Favorites &list) {
    Guard lock;
    if (!owns(lease) || shared->mode!=Mode::Deck || shared->reload || !shared->paired ||
        !rev || shared->view.rev!=rev || shared->view.state!=State::Ready || !validStars(list)) return false;
    for (const auto &item:list.items)
        if (item.slot>=0 && !shared->view.keys[item.slot].name[0]) return false;
    if (!shared->view.favorites_error && !memcmp(&shared->stars.list,&list,sizeof(list))) return true;
    shared->stars.list=list;
    shared->view.favorites=list;
    shared->writeLease=lease;
    shared->dirty=true;
    shared->bump();
    xTaskNotifyGive(task);
    return true;
}
} // namespace station
