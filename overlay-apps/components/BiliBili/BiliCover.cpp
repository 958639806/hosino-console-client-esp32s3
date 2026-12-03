// SPDX-License-Identifier: Apache-2.0
#include "BiliCover.hpp"
#include "BiliDns.h"
#include "hosino_jpegdec.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <new>
#include <strings.h>

namespace esp_brookesia::apps::bili {
namespace {
constexpr int64_t RequestBudgetUs=2000000, FailureCooldownUs=30000000;
// HOST_COVER_URL_BEGIN
static bool coverUrl(const char *source,char *out,size_t capacity) {
    if(!source||!out||strnlen(source,CoverStore::UrlCapacity)>=CoverStore::UrlCapacity) return false;
    static constexpr const char *hosts[]={"https://i0.hdslb.com/","https://i1.hdslb.com/","https://i2.hdslb.com/"};
    const char *path=nullptr;size_t prefix=0;
    for(const char *host:hosts) {const size_t n=strlen(host);if(!strncmp(source,host,n)){path=source+n-1;prefix=n-1;break;}}
    if(!path||strncmp(path,"/bfs/",5)) return false;
    size_t length=0;
    for(const unsigned char *p=reinterpret_cast<const unsigned char *>(path);*p;++p) {
        if(!((*p>='a'&&*p<='z')||(*p>='A'&&*p<='Z')||(*p>='0'&&*p<='9')||strchr("/._-",*p))) return false;
        ++length;
    }
    if(strstr(path,"//")||strstr(path,"/../")||strstr(path,"/./")||!length||path[length-1]=='/') return false;
    const char *extension=strrchr(path,'.');
    if(!extension||(strcmp(extension,".jpg")&&strcmp(extension,".jpeg")&&strcmp(extension,".png"))) return false;
    static constexpr char suffix[]="@128w_72h_1c.jpg";
    const size_t n=prefix+length;
    if(n+sizeof(suffix)>capacity) return false;
    memcpy(out,source,n);memcpy(out+n,suffix,sizeof(suffix));return true;
}
// HOST_COVER_URL_END
struct Activity {
    const std::atomic<uint32_t> *epoch;
    const std::atomic<bool> *disabled;
    uint32_t expected;
    bool (*caller)(void *);
    void *context;
    int64_t deadline;
};
struct ResponseHeaders {bool seen=false,jpeg=false,bad=false,received=false;};
// IDF get_header() queries REQUEST headers. Capture response Content-Type only
// from the documented synchronous event; reject duplicate/oversized values.
static esp_err_t responseEvent(esp_http_client_event_t *event) {
    if(!event||event->event_id!=HTTP_EVENT_ON_HEADER||!event->user_data||!event->header_key||
       strcasecmp(event->header_key,"Content-Type")) return ESP_OK;
    auto &headers=*static_cast<ResponseHeaders *>(event->user_data);
    if(headers.seen||!event->header_value||strnlen(event->header_value,64)>=64) {headers.bad=true;return ESP_OK;}
    headers.seen=true;
    char type[64];strlcpy(type,event->header_value,sizeof(type));
    char *begin=type;while(*begin==' '||*begin=='\t')++begin;
    size_t n=strlen(begin);while(n&&(begin[n-1]==' '||begin[n-1]=='\t'))begin[--n]=0;
    headers.jpeg=!strcasecmp(begin,"image/jpeg")||!strcasecmp(begin,"image/jpeg; charset=binary");
    if(!headers.jpeg) headers.bad=true;
    return ESP_OK;
}
static bool eligible(Activity &a) {
    return !a.disabled->load()&&a.epoch->load()==a.expected&&a.caller&&a.caller(a.context);
}
static bool current(void *opaque) {
    const auto &a=*static_cast<Activity *>(opaque);
    return !a.disabled->load()&&a.epoch->load()==a.expected&&a.caller&&a.caller(a.context)&&esp_timer_get_time()<a.deadline;
}
static bool ioBudget(esp_http_client_handle_t http,Activity &a) {
    if(!current(&a)) return false;
    const int64_t remaining=a.deadline-esp_timer_get_time();
    const int ms=static_cast<int>(std::min<int64_t>(400,(remaining+999)/1000));
    return ms>0&&esp_http_client_set_timeout_ms(http,ms)==ESP_OK;
}
// HOST_COVER_TRANSFER_BEGIN
static bool receive(esp_http_client_handle_t http,Activity &a,ResponseHeaders &headers,uint8_t *data,size_t capacity,size_t &used) {
    used=0;
    if(!ioBudget(http,a)||esp_http_client_open(http,0)!=ESP_OK) return false;
    int64_t declared;
    for(;;) {
        if(!ioBudget(http,a)) return false;
        declared=esp_http_client_fetch_headers(http);
        if(declared==-ESP_ERR_HTTP_EAGAIN) continue;
        headers.received=declared>=0;
        if(declared<0||declared>static_cast<int64_t>(capacity)||esp_http_client_get_status_code(http)!=200) return false;
        break;
    }
    if(!headers.seen||!headers.jpeg||headers.bad) return false;
    for(;;) {
        if(!ioBudget(http,a)||used==capacity) return false;
        const int wanted=static_cast<int>(std::min<size_t>(2048,capacity-used));
        const int n=esp_http_client_read(http,reinterpret_cast<char *>(data)+used,wanted);
        if(n==-ESP_ERR_HTTP_EAGAIN) continue;
        if(n<0||n>wanted) return false;
        used+=static_cast<size_t>(n);
        if(esp_http_client_is_complete_data_received(http))
            return used>0&&(declared==0||used==static_cast<size_t>(declared))&&current(&a);
        if(n==0) return false;
    }
}
// HOST_COVER_TRANSFER_END
static CoverPtr fetch(const char *raw,Activity &activity,size_t &receivedBytes,
                      esp_http_client_handle_t &http,char (&origin)[24]) {
    receivedBytes=0;
    char url[CoverStore::UrlCapacity+32];
    if(!coverUrl(raw,url,sizeof(url))||!current(&activity)) return {};
    const size_t originLength=strchr(url+8,'/')-url; // coverUrl has validated the full URL.
    if(originLength>=sizeof(origin))return {};
    if(http&&(strlen(origin)!=originLength||strncmp(url,origin,originLength))) {
        esp_http_client_cleanup(http);http=nullptr;
    }
    auto *compressed=static_cast<uint8_t *>(heap_caps_malloc(CoverStore::CompressedLimit,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
    if(!compressed) return {};
    ResponseHeaders headers;
    esp_http_client_config_t config{};
    config.url=url;config.timeout_ms=400;config.buffer_size=2048;config.buffer_size_tx=512;
    config.crt_bundle_attach=esp_crt_bundle_attach;config.disable_auto_redirect=true;config.addr_type=HTTP_ADDR_TYPE_INET;
    config.event_handler=responseEvent;config.user_data=&headers;
    bool received=false;size_t size=0;
    do {
        const bool reused=http!=nullptr;
        if(!reused) {
            if(bili_dns_prepare(url,activity.deadline,current,&activity)!=ESP_OK||!current(&activity)) break;
            http=esp_http_client_init(&config);
            if(!http)break;
            memcpy(origin,url,originLength);origin[originLength]=0;
            esp_http_client_set_header(http,"Accept","image/jpeg");
            esp_http_client_set_header(http,"Accept-Encoding","identity");
        }
        // The CDN handle never carries the bridge's Authorization header.
        headers={};
        if(!reused||(esp_http_client_set_url(http,url)==ESP_OK&&esp_http_client_set_user_data(http,&headers)==ESP_OK))
            received=receive(http,activity,headers,compressed,CoverStore::CompressedLimit,size);
        receivedBytes=size;
        if(received&&esp_http_client_set_user_data(http,nullptr)==ESP_OK)break;
        esp_http_client_cleanup(http);http=nullptr;
        if(received||!reused||headers.received||headers.seen||size||!current(&activity))break;
    }while(true);
    CoverPtr image;
    if(received&&current(&activity)) {
        const auto *ops=hosino_jpegdec_get_ops();esp_video_dec_handle_t decoder=nullptr;
        esp_video_dec_cfg_t cfg{};cfg.codec_type=ESP_VIDEO_CODEC_TYPE_MJPEG;cfg.out_fmt=ESP_VIDEO_CODEC_PIXEL_FMT_RGB565_LE;
        if(ops&&ops->open(&cfg,&decoder)==ESP_VC_ERR_OK) {
            esp_video_dec_in_frame_t input{};input.data=compressed;input.size=size;
            esp_video_dec_out_frame_t output{};
            // Header-only probe allocates no full-frame output. Existing JDEC
            // rejects non-baseline, malformed sampling and >480 dimensions.
            const auto probe=ops->decode(decoder,&input,&output);
            esp_video_codec_frame_info_t info{};
            if(probe==ESP_VC_ERR_BUF_NOT_ENOUGH&&ops->get_frame_info(decoder,&info)==ESP_VC_ERR_OK&&
               info.res.width==CoverImage::Width&&info.res.height==CoverImage::Height&&current(&activity)) {
                auto *object=static_cast<CoverImage *>(heap_caps_calloc(1,sizeof(CoverImage),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
                auto *pixels=static_cast<uint8_t *>(heap_caps_aligned_alloc(16,CoverImage::Bytes,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
                if(object&&pixels) {
                    ::new(object) CoverImage;object->pixels=pixels;
                    output.data=pixels;output.size=CoverImage::Bytes;
                    const auto result=ops->decode(decoder,&input,&output);
                    if(result==ESP_VC_ERR_OK&&output.decoded_size==CoverImage::Bytes&&input.consumed==size&&current(&activity)) image=CoverPtr(object);
                    else delete object;
                } else {heap_caps_free(object);heap_caps_free(pixels);}
            }
            ops->close(decoder);
        }
    }
    heap_caps_free(compressed);return image;
}
} // namespace

CoverImage::~CoverImage() {heap_caps_free(const_cast<uint8_t *>(pixels));}
void CoverImage::operator delete(void *p) noexcept {heap_caps_free(p);}
void CoverStore::operator delete(void *p) noexcept {heap_caps_free(p);}
std::unique_ptr<CoverStore> CoverStore::create() {
    void *raw=heap_caps_calloc(1,sizeof(CoverStore),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    if(!raw) return {};
    std::unique_ptr<CoverStore> store(::new(raw) CoverStore);
    store->_mutex=xSemaphoreCreateMutex();if(!store->_mutex) return {};
    return store;
}
CoverStore::~CoverStore() {closeHttp();if(_mutex)vSemaphoreDelete(_mutex);}
void CoverStore::closeHttp() {
    if(_http)esp_http_client_cleanup(_http);
    _http=nullptr;
}
bool CoverStore::desired(const char *const *urls,size_t count) {
    if((count&&!urls)||count>VisibleLimit||xSemaphoreTake(_mutex,0)!=pdTRUE) return false;
    char wanted[VisibleLimit][UrlCapacity]{};size_t n=0;
    for(size_t i=0;i<count;++i) {
        char target[UrlCapacity+32];if(!coverUrl(urls[i],target,sizeof(target))) continue;
        bool duplicate=false;for(size_t j=0;j<n;++j) if(!strcmp(wanted[j],urls[i])) duplicate=true;
        if(!duplicate) {strlcpy(wanted[n++],urls[i],UrlCapacity);}
    }
    bool changed=_disabled.load()||n!=_wantedCount;
    for(size_t i=0;i<n&&!changed;++i) changed=strcmp(wanted[i],_wanted[i])!=0;
    if(changed) {
        bool keep=false;
        if(_loadingSlot>=0) for(size_t i=0;i<n;++i)
            if(!strcmp(wanted[i],_entries[_loadingSlot].url)){keep=true;break;}
        // Adjacent scroll positions usually share several covers. Let an
        // in-flight image finish while its own row is still wanted.
        if(!keep) _epoch.fetch_add(1);
        memcpy(_wanted,wanted,sizeof(wanted));_wantedCount=n;
    }
    _disabled.store(false);xSemaphoreGive(_mutex);return true;
}
CoverPtr CoverStore::copy(const char *url) {
    if(!url||strnlen(url,UrlCapacity)>=UrlCapacity||xSemaphoreTake(_mutex,0)!=pdTRUE) return {};
    CoverPtr result;
    for(auto &entry:_entries) if(entry.image&&!strcmp(entry.url,url)) {entry.touched=++_clock;result=entry.image;break;}
    xSemaphoreGive(_mutex);return result;
}
void CoverStore::disable() {_disabled.store(true);_epoch.fetch_add(1);}
bool CoverStore::service(bool (*active)(void *),void *context,void (*beforeFetch)(void *)) {
    if(xSemaphoreTake(_mutex,0)!=pdTRUE) return false;
    if(_disabled.load()) {
        _wantedCount=0;
        xSemaphoreGive(_mutex);closeHttp();return false;
    }
    if(!active||!active(context)) {xSemaphoreGive(_mutex);return false;}
    const int64_t now=esp_timer_get_time();int chosen=-1;char url[UrlCapacity]{};
    for(size_t i=0;i<_wantedCount&&!url[0];++i) {
        bool ready=false;int existing=-1;
        for(size_t j=0;j<Slots;++j) if(!strcmp(_entries[j].url,_wanted[i])) {
            existing=static_cast<int>(j);ready=_entries[j].image||now<_entries[j].retry_after;break;
        }
        if(ready) continue;
        if(existing>=0) chosen=existing;
        else for(size_t j=0;j<Slots;++j) {
            if(_entries[j].image&&_entries[j].image.use_count()!=1) continue;
            const auto rank=[&](size_t slot) {
                if(!_entries[slot].url[0]) return 0;
                for(size_t k=0;k<_wantedCount;++k) if(!strcmp(_entries[slot].url,_wanted[k])) return 2;
                return 1;
            };
            if(chosen<0||rank(j)<rank(chosen)||(rank(j)==rank(chosen)&&_entries[j].touched<_entries[chosen].touched)) chosen=static_cast<int>(j);
            if(!_entries[j].url[0]) break;
        }
        if(chosen>=0) strlcpy(url,_wanted[i],sizeof(url));
    }
    if(chosen<0||!url[0]) {xSemaphoreGive(_mutex);closeHttp();return false;}
    // Reserve/evict BEFORE allocating: pinned images are never overwritten and
    // the fixed slot count bounds retained RGB565 memory across page changes.
    _entries[chosen]=Entry{};strlcpy(_entries[chosen].url,url,UrlCapacity);
    _entries[chosen].touched=++_clock;
    _loadingSlot=chosen;
    const uint32_t epoch=_epoch.load();xSemaphoreGive(_mutex);
    Activity activity{&_epoch,&_disabled,epoch,active,context,esp_timer_get_time()+RequestBudgetUs};
    size_t receivedBytes=0;
    if(beforeFetch) beforeFetch(context);
    CoverPtr image=fetch(url,activity,receivedBytes,_http,_origin);
    // Never publish stale work after disable/page change/queued playback.
    const bool publish=eligible(activity);
    ESP_LOGI("bili_cover","COVER status=%s bytes=%u elapsed_ms=%lld",
        image?"ready":publish?"failed":"cancelled",static_cast<unsigned>(receivedBytes),
        static_cast<long long>((esp_timer_get_time()-(activity.deadline-RequestBudgetUs))/1000));
    if(xSemaphoreTake(_mutex,pdMS_TO_TICKS(10))!=pdTRUE) return false;
    _loadingSlot=-1;
    if(publish&&_epoch.load()==epoch&&!_disabled.load()&&!strcmp(_entries[chosen].url,url)) {
        _entries[chosen].image=std::move(image);
        _entries[chosen].retry_after=_entries[chosen].image?0:esp_timer_get_time()+FailureCooldownUs;
    } else if(!strcmp(_entries[chosen].url,url)) _entries[chosen]=Entry{};
    const bool result=static_cast<bool>(_entries[chosen].image);
    xSemaphoreGive(_mutex);return result;
}
} // namespace esp_brookesia::apps::bili
