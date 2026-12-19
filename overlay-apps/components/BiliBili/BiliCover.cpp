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
static bool coverUrl(const char *source,char *out,size_t capacity,bool feed=false) {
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
    const char *suffix=feed?"@224w_126h_1c.jpg":"@128w_72h_1c.jpg";
    const size_t extra=strlen(suffix)+1;
    const size_t n=prefix+length;
    if(n+extra>capacity) return false;
    memcpy(out,source,n);memcpy(out+n,suffix,extra);return true;
}
// HOST_COVER_URL_END
// Portraits arrive as // URLs, http URLs or already-sized CDN thumbnails.
// Canonicalize the cache key, discard only a safe CDN suffix and always
// rebuild a square JPEG request. Never relax the video cover allow-list.
static bool avatarUrl(const char *source,char *out,size_t capacity,bool sized=false) {
    if(!source||!out||strnlen(source,CoverStore::UrlCapacity)>=CoverStore::UrlCapacity) return false;
    const char *relative=source;
    if(!strncmp(relative,"https://",8)) relative+=6;
    else if(!strncmp(relative,"http://",7)) relative+=5;
    const char *host="//i0.hdslb.com";
    if(!strncmp(relative,"//",2)) {
        if(strncmp(relative,"//i",3)||relative[3]<'0'||relative[3]>'2'||strncmp(relative+4,".hdslb.com/",11)) return false;
        host=relative;
        relative+=14;
    }
    if(strncmp(relative,"/bfs/",5)||strstr(relative,"//")||strstr(relative,"..")||strstr(relative,"/./")) return false;
    const char *suffix=strchr(relative,'@');
    const char *end=suffix?suffix:relative+strlen(relative);
    if(suffix&&!suffix[1])return false;
    const char *dot=nullptr;
    for(const char *p=relative;*p;++p) {
        if(p==suffix)continue;
        if(*p=='/'&&p<end){dot=nullptr;continue;}
        if(*p=='.'&&p<end)dot=p;
        if(!((*p>='a'&&*p<='z')||(*p>='A'&&*p<='Z')||(*p>='0'&&*p<='9')||strchr("._-",*p))) return false;
    }
    if(!dot||dot[-1]=='/')return false;
    bool known=false;
    for(const char *ext:{".jpg",".jpeg",".png",".webp",".gif",".avif"}) {
        if(static_cast<size_t>(end-dot)==strlen(ext)&&!strncasecmp(dot,ext,strlen(ext))){known=true;break;}
    }
    if(!known)return false;
    const int n=snprintf(out,capacity,"https:%.14s%.*s%s",host,int(end-relative),relative,sized?"@64w_64h_1c.jpg":"");
    return n>0&&static_cast<size_t>(n)<capacity;
}
// Count live buffers, not cache entries. A UI lease may outlive the store,
// and an offline downloader can own a separate CoverStore at the same time.
std::atomic<unsigned> liveFeed{0};
static uint8_t *reserveFeed() {
    constexpr unsigned caps=MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT;
    if(heap_caps_get_free_size(caps)<1024*1024) return nullptr;
    auto n=liveFeed.load();
    do {
        if(n>=CoverStore::FeedLimit) return nullptr;
    } while(!liveFeed.compare_exchange_weak(n,n+1));
    auto *memory=static_cast<uint8_t *>(heap_caps_aligned_alloc(16,CoverImage::FeedBytes,caps));
    if(!memory) liveFeed.fetch_sub(1);
    return memory;
}
static void freeFeed(const uint8_t *p) {
    if(!p) return;
    heap_caps_free(const_cast<uint8_t *>(p));
    liveFeed.fetch_sub(1);
}
static void makeSmall(uint8_t *dst,const uint8_t *src) {
    static_assert(CoverImage::FeedWidth*4==CoverImage::Width*7 &&
                  CoverImage::FeedHeight*4==CoverImage::Height*7);
    auto *out=reinterpret_cast<uint16_t *>(dst);
    const auto *in=reinterpret_cast<const uint16_t *>(src);
    for(unsigned y=0;y<CoverImage::Height;++y) {
        const auto *row=in+((2*y+1)*7/8)*CoverImage::FeedWidth;
        for(unsigned x=0;x<CoverImage::Width;++x)
            *out++=row[(2*x+1)*7/8];
    }
}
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
                      esp_http_client_handle_t &http,char (&origin)[24],uint8_t *feed=nullptr,bool avatar=false) {
    receivedBytes=0;
    char url[CoverStore::UrlCapacity+32];
    if(!current(&activity)||!(avatar?avatarUrl(raw,url,sizeof(url),true):coverUrl(raw,url,sizeof(url),feed!=nullptr))) return {};
    const unsigned width=avatar?CoverImage::AvatarSize:feed?CoverImage::FeedWidth:CoverImage::Width;
    const unsigned height=avatar?CoverImage::AvatarSize:feed?CoverImage::FeedHeight:CoverImage::Height;
    const unsigned byteCount=avatar?CoverImage::AvatarBytes:CoverImage::Bytes;
    const size_t limit=feed?CoverStore::FeedCompressedLimit:CoverStore::CompressedLimit;
    const size_t originLength=strchr(url+8,'/')-url; // coverUrl has validated the full URL.
    if(originLength>=sizeof(origin))return {};
    if(http&&(strlen(origin)!=originLength||strncmp(url,origin,originLength))) {
        esp_http_client_cleanup(http);http=nullptr;
    }
    auto *compressed=static_cast<uint8_t *>(heap_caps_malloc(limit,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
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
            received=receive(http,activity,headers,compressed,limit,size);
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
               info.res.width==width&&info.res.height==height&&current(&activity)) {
                auto *object=static_cast<CoverImage *>(heap_caps_calloc(1,sizeof(CoverImage),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
                auto *pixels=static_cast<uint8_t *>(heap_caps_aligned_alloc(16,byteCount,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
                if(object&&pixels) {
                    ::new(object) CoverImage;
                    if(avatar)object->avatar=pixels;else object->pixels=pixels;
                    output.data=feed?feed:pixels;
                    output.size=feed?CoverImage::FeedBytes:byteCount;
                    const auto result=ops->decode(decoder,&input,&output);
                    if(result==ESP_VC_ERR_OK&&output.decoded_size==output.size&&input.consumed==size&&current(&activity)) {
                        if(feed) {
                            makeSmall(pixels,feed);
                            object->feed=feed;
                        }
                        image=CoverPtr(object);
                    }
                    else delete object;
                } else {heap_caps_free(object);heap_caps_free(pixels);}
            }
            ops->close(decoder);
        }
    }
    heap_caps_free(compressed);return image;
}
} // namespace

CoverImage::~CoverImage() {
    freeFeed(feed);
    heap_caps_free(const_cast<uint8_t *>(pixels));
    heap_caps_free(const_cast<uint8_t *>(avatar));
}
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
    return desired(urls,count,nullptr,0);
}
bool CoverStore::desired(const char *const *urls,size_t count,const char *const *avatars,size_t avatarCount) {
    if((count&&!urls)||count>VisibleLimit||(avatarCount&&!avatars)||avatarCount>AvatarLimit||
       xSemaphoreTake(_mutex,0)!=pdTRUE) return false;
    // Submit both viewports atomically. Only one short URL scratch buffer is
    // needed on the GUI stack, independent of the number of visible rows.
    bool keep=false;
    const auto assign=[&](const char *const *input,size_t total,bool portrait) {
        size_t n=0;
        auto *rows=_wanted+(portrait?VisibleLimit:0);
        for(size_t i=0;i<total;++i) {
            char target[UrlCapacity+32];
            if(!(portrait?avatarUrl(input[i],target,UrlCapacity):coverUrl(input[i],target,sizeof(target))))continue;
            const char *key=portrait?target:input[i];
            bool duplicate=false;
            for(size_t j=0;j<n;++j)if(!strcmp(rows[j],key)){duplicate=true;break;}
            if(duplicate)continue;
            strlcpy(rows[n++],key,UrlCapacity);
            if(_loadingSlot>=0&&(static_cast<size_t>(_loadingSlot)>=Slots)==portrait&&
               !strcmp(key,_entries[_loadingSlot].url))keep=true;
        }
        return n;
    };
    _wantedCount=assign(urls,count,false);
    _wantedAvatars=assign(avatars,avatarCount,true);
    if(_loadingSlot>=0&&!keep)_epoch.fetch_add(1);
    _disabled.store(false);xSemaphoreGive(_mutex);return true;
}
CoverPtr CoverStore::copy(const char *url) {
    if(!url||strnlen(url,UrlCapacity)>=UrlCapacity||xSemaphoreTake(_mutex,0)!=pdTRUE) return {};
    CoverPtr result;
    for(size_t i=0;i<Slots;++i) {
        auto &entry=_entries[i];
        if(entry.image&&!strcmp(entry.url,url)) {entry.touched=++_clock;result=entry.image;break;}
    }
    xSemaphoreGive(_mutex);return result;
}
CoverPtr CoverStore::copyAvatar(const char *url) {
    char key[UrlCapacity];
    if(!avatarUrl(url,key,sizeof(key))||xSemaphoreTake(_mutex,0)!=pdTRUE)return {};
    CoverPtr result;
    for(size_t i=Slots;i<Slots+AvatarSlots;++i) {
        auto &entry=_entries[i];
        if(entry.image&&!strcmp(entry.url,key)) {entry.touched=++_clock;result=entry.image;break;}
    }
    xSemaphoreGive(_mutex);return result;
}
void CoverStore::disable() {_disabled.store(true);_epoch.fetch_add(1);}
bool CoverStore::service(bool (*active)(void *),void *context,void (*beforeFetch)(void *)) {
    if(xSemaphoreTake(_mutex,0)!=pdTRUE) return false;
    if(_disabled.load()) {
        _wantedCount=_wantedAvatars=0;
        _avatarTurn=false;
        xSemaphoreGive(_mutex);closeHttp();return false;
    }
    if(!active||!active(context)) {xSemaphoreGive(_mutex);return false;}
    const int64_t now=esp_timer_get_time();int chosen=-1;char url[UrlCapacity]{};
    const bool preferFeed=_preferFeed.load();
    const auto wanted=[&](const Entry &e,bool portrait) {
        const auto *rows=_wanted+(portrait?VisibleLimit:0);
        const size_t n=portrait?_wantedAvatars:_wantedCount;
        for(size_t k=0;k<n;++k) if(!strcmp(rows[k],e.url)) return true;
        return false;
    };
    // Portraits cannot evict covers. Share the socket and alternate when
    // both kinds still have work, even when a request failed or was stale.
    for(unsigned pass=0;pass<2&&chosen<0;++pass) {
        const bool portrait=pass?!_avatarTurn:_avatarTurn;
        const size_t first=portrait?Slots:0,end=portrait?Slots+AvatarSlots:Slots;
        const size_t n=portrait?_wantedAvatars:_wantedCount;
        const auto *rows=_wanted+(portrait?VisibleLimit:0);
        for(size_t i=0;i<n&&chosen<0;++i) {
            bool ready=false;
            int victim=-1;
            for(size_t j=first;j<end;++j) {
                const auto &e=_entries[j];
                if(!strcmp(e.url,rows[i])) {
                    ready=(e.image&&(portrait||!preferFeed||e.image->feed||e.feedAttempted))||now<e.retry_after;
                    victim=static_cast<int>(j);
                    break;
                }
                if((e.image&&e.image.use_count()!=1)||wanted(e,portrait))continue;
                if(victim<0||!e.url[0]||e.touched<_entries[victim].touched)victim=static_cast<int>(j);
            }
            if(!ready&&victim>=0) {chosen=victim;strlcpy(url,rows[i],sizeof(url));}
        }
    }
    if(chosen<0||!url[0]) {xSemaphoreGive(_mutex);closeHttp();return false;}
    const bool portrait=static_cast<size_t>(chosen)>=Slots;
    _avatarTurn=!portrait;
    const bool high=preferFeed&&!portrait;
    // Keep the old 128px lease installed until its replacement is ready.
    // No published buffer is ever edited in place.
    const bool upgrading=high&&_entries[chosen].image&&!strcmp(_entries[chosen].url,url);
    if(!upgrading) {
        _entries[chosen]=Entry{};
        strlcpy(_entries[chosen].url,url,UrlCapacity);
    }
    if(high&&liveFeed.load()>=FeedLimit) {
        Entry *victim=nullptr;
        for(auto &e:_entries) {
            if(!e.image||!e.image->feed||e.image.use_count()!=1||wanted(e,false)) continue;
            if(!victim||e.touched<victim->touched) victim=&e;
        }
        if(victim) *victim=Entry{};
    }
    _entries[chosen].touched=++_clock;
    _loadingSlot=chosen;
    const uint32_t epoch=_epoch.load();xSemaphoreGive(_mutex);
    Activity activity{&_epoch,&_disabled,epoch,active,context,esp_timer_get_time()+RequestBudgetUs};
    size_t receivedBytes=0;
    if(beforeFetch) beforeFetch(context);
    CoverPtr image;
    if(high&&current(&activity)) {
        if(auto *feed=reserveFeed()) {
            image=fetch(url,activity,receivedBytes,_http,_origin,feed);
            if(!image) freeFeed(feed);
        }
    }
    // A bad/oversized JPEG, a rejected dimension or PSRAM pressure falls back
    // once, using the same cancellation token and original time budget.
    if(!image&&!upgrading&&current(&activity)) {
        size_t bytes=0;
        image=fetch(url,activity,bytes,_http,_origin,nullptr,portrait);
        receivedBytes+=bytes;
    }
    // Never publish stale work after disable/page change/queued playback.
    const bool publish=eligible(activity);
    ESP_LOGI("bili_cover","COVER status=%s bytes=%u elapsed_ms=%lld width=%u",
        image?"ready":publish?"failed":"cancelled",static_cast<unsigned>(receivedBytes),
        static_cast<long long>((esp_timer_get_time()-(activity.deadline-RequestBudgetUs))/1000),
        image?(portrait?CoverImage::AvatarSize:image->feed?CoverImage::FeedWidth:CoverImage::Width):0u);
    if(xSemaphoreTake(_mutex,pdMS_TO_TICKS(10))!=pdTRUE) return false;
    _loadingSlot=-1;
    const bool valid=publish&&_epoch.load()==epoch&&!_disabled.load()&&!strcmp(_entries[chosen].url,url);
    if(valid) {
        if(image||!upgrading) _entries[chosen].image=std::move(image);
        _entries[chosen].feedAttempted=high;
        _entries[chosen].retry_after=_entries[chosen].image?0:esp_timer_get_time()+FailureCooldownUs;
    } else if(!upgrading&&!strcmp(_entries[chosen].url,url)) _entries[chosen]=Entry{};
    const bool result=valid&&static_cast<bool>(_entries[chosen].image);
    xSemaphoreGive(_mutex);return result;
}
} // namespace esp_brookesia::apps::bili
