// SPDX-License-Identifier: Apache-2.0
#include "CloudMusicClient.hpp"
#include "CloudMusicOffline.hpp"
#include <algorithm>
#include <cctype>
#include <cstring>
#include <cstdio>
#include <climits>
#include <new>
#include <string>
#include "CloudMusicVerification.hpp"
#include "CloudMusicJson.hpp"
#include "CloudMusicWeb.hpp"
#include "hosino_network_policy.h"
#include "hosino_chat_display.h"
#include "freertos/idf_additions.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "nvs.h"
#include "bsp_board_extra.h"
#include "hosino_bili_config_store.h"

namespace esp_brookesia::apps::ncm {
namespace {
bool samePage(const Command &a,const Command &b) {
    return a.op==b.op && a.id==b.id && a.value==b.value && a.personal==b.personal && !strcmp(a.query,b.query);
}
std::string encode(const char *v) {
    static const char hex[]="0123456789ABCDEF";
    std::string out;
    for(const unsigned char *p=reinterpret_cast<const unsigned char *>(v);*p;++p) {
        if(isalnum(*p)||*p=='-'||*p=='_'||*p=='.') out+=char(*p);
        else {out+='%'; out+=hex[*p>>4]; out+=hex[*p&15];}
    }
    return out;
}
struct LoginHeaders {
    std::string session;
    std::string device;
    void capture(const char *value) {
        while(*value==' '||*value=='\t') ++value;
        const size_t n=strcspn(value,";");
        if(n==0||n>=SessionCapacity)return;
        // A Set-Cookie field carries one pair followed by optional attributes.
        for(size_t i=0;i<n;++i) if((unsigned char)value[i]<=32||(unsigned char)value[i]>=127||value[i]==',')return;
        if(n>8&&!strncmp(value,"MUSIC_U=",8)) session.assign(value,n);
        else if(n>6&&n<256&&!strncmp(value,"NMTID=",6)) device.assign(value,n);
    }
};
struct Response {
    std::atomic_bool &stop;
    char *body;
    size_t capacity, used=0;
    LoginHeaders *login;
    bool overflow=false;
};
esp_err_t onHttp(esp_http_client_event_t *e) {
    if(!e->user_data)return ESP_OK;
    auto &r=*static_cast<Response *>(e->user_data);
    if(r.stop.load()) return ESP_FAIL;
    if(e->event_id==HTTP_EVENT_ON_DATA&&e->data_len>0) {
        size_t n=e->data_len;
        if(n>r.capacity-r.used) {r.overflow=true;return ESP_FAIL;}
        memcpy(r.body+r.used,e->data,n);r.used+=n;
    } else if(r.login&&e->event_id==HTTP_EVENT_ON_HEADER&&!strcasecmp(e->header_key,"Set-Cookie")) {
        r.login->capture(e->header_value);
    }
    return ESP_OK;
}
Json get(const std::string &path,const char *cookie,std::atomic_bool &stop,size_t cap=32768,
         LoginHeaders *login=nullptr,const char *form=nullptr,const char *deviceToken=nullptr,
         esp_http_client_handle_t *keep=nullptr,bool readError=false) {
    // Cookie-bearing requests go directly to music.163.com. A relay request
    // uses the separately paired device token and must never inherit a cookie.
    if(deviceToken && (!hosino_music_base() || (cookie && *cookie)))return {};
    Json result(new(std::nothrow) Document);
    if(!result)return {};
    auto *buf=static_cast<char *>(heap_caps_malloc(cap+1,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
    if(!buf) return {};
    result->bytes=buf;
    bool parsed=false;
    Response response{stop,buf,cap,0,login};
    const std::string url=(deviceToken?std::string(hosino_music_base())+"/v1/":"https://music.163.com/api/")+path;
    esp_http_client_config_t cfg{};
    cfg.url=url.c_str();cfg.timeout_ms=deviceToken?18000:6000;cfg.crt_bundle_attach=esp_crt_bundle_attach;
    cfg.disable_auto_redirect=true;cfg.event_handler=onHttp;cfg.user_data=&response;cfg.buffer_size=3072;
    cfg.buffer_size_tx=std::max<size_t>(2048,cookie?strlen(cookie)+384:0);
    // The caller scopes a reusable handle to GETs on one origin and one credential.
    bool reused=keep && *keep;
    for(;;){
        auto *client=reused?*keep:esp_http_client_init(&cfg);
        if(!client)break;
        esp_err_t status=ESP_OK;
        if(reused){
            esp_http_client_set_user_data(client,&response);
            status=esp_http_client_set_url(client,url.c_str());
        }
        esp_http_client_set_header(client,"Accept","application/json");
        esp_http_client_set_header(client,"Accept-Encoding","identity");
        if(deviceToken)esp_http_client_set_header(client,"Authorization",(std::string("Bearer ")+deviceToken).c_str());
        else esp_http_client_set_header(client,"Referer","https://music.163.com/");
        if(form) {
            esp_http_client_set_method(client,HTTP_METHOD_POST);
            esp_http_client_set_header(client,"Content-Type","application/x-www-form-urlencoded");
            esp_http_client_set_header(client,"Cache-Control","no-cache");
            esp_http_client_set_post_field(client,form,strlen(form));
        }
        if(cookie&&*cookie) esp_http_client_set_header(client,"Cookie",cookie);
        if(status==ESP_OK&&!stop.load())status=esp_http_client_perform(client);
        const int http=esp_http_client_get_status_code(client);
        const bool qrError=login && path=="login/qrcode/client/login" && (http==400 || http==403);
        if(status==ESP_OK&&(http==200 || qrError || (readError && http>=400 && http<=599))&&
           !stop.load()&&!response.overflow) {
            buf[response.used]=0;
            parsed=result->parse(response.used);
            if(parsed && qrError){
                const int code=int(number(root(result),"code"));
                parsed=code==8821 || code==8830;
            }
        }
        esp_http_client_set_user_data(client,nullptr);
        if(keep && parsed){
            *keep=client;
        }else{
            esp_http_client_cleanup(client);
            if(keep)*keep=nullptr;
        }
        if(!reused || status==ESP_OK || stop.load() || response.overflow)break;
        // The proxy may have closed an idle socket. Retry the idempotent GET once.
        reused=false;
        response.used=0;
    }
    if(!parsed) result.reset();
    return result;
}
constexpr const char *qualityNames[]={"standard","higher","exhigh","lossless"};
constexpr bool preferAudioRelay(){return false;}
const char *mediaError(const char *name) {
    if(!strcmp(name,"web_download_denied"))return "网易网页未给当前账号开放此曲下载";
    if(!strcmp(name,"web_download_refused"))return "网易下载接口未提供整曲下载文件";
    if(!strcmp(name,"web_download_login_required"))return "请先在我的账号完成网易网页授权";
    if(!strcmp(name,"web_download_login_expired"))return "网易网页登录已过期，请重新授权";
    if(!strcmp(name,"web_download_owner_mismatch"))return "网页账号与当前网易账号不一致";
    if(!strcmp(name,"unsupported_download_format"))return "网易返回的下载格式暂不能离线播放";
    if(!strcmp(name,"download_lookup_failed"))return "暂时无法查询下载权限，请稍后重试";
    if(!strcmp(name,"download_not_authorized"))return "当前下载渠道没有提供此曲";
    if(!strcmp(name,"quality_unavailable"))return "此曲没有所选音质，请换一档";
    if(!strcmp(name,"unsupported_format"))return "此音质的格式暂不支持";
    if(!strcmp(name,"unavailable"))return "当前播放渠道未提供此曲音源";
    return "网易音源请求失败，请稍后重试";
}
struct DetailConnection {
    esp_http_client_handle_t http=nullptr;
    ~DetailConnection(){if(http)esp_http_client_cleanup(http);}
};
struct WebSource {
    std::string url;
    const char *error="网页音源请求失败，请稍后重试";
    web::Access access=web::Access::Unknown;
    unsigned bitrate=0, trialStartMs=0, durationMs=0;
    bool trial=false, flac=false;
};

WebSource pairedWebSource(Node entry) {
    WebSource source;
    if(strcmp(str(entry,"status"),"ready"))return source;
    if(!strcmp(str(entry,"error"),"unavailable")){
        source.access=web::Access::Denied;source.error=mediaError("unavailable");return source;
    }
    const char *url=str(entry,"url"),*format=str(entry,"format");
    const double bitrate=number(entry,"br");
    if(!hosino_ncm_audio_url(url) || strlen(url)>=HOSINO_MEDIA_PATH_MAX ||
       (strcmp(format,"mp3") && strcmp(format,"flac")) || bitrate<=0 || bitrate>20000000)return source;
    source.trial=entry.field("trial").yes();
    source.access=source.trial?web::Access::Preview:web::Access::Full;
    source.trialStartMs=source.trial?unsigned(std::clamp(number(entry,"trialStartMs"),0.,86400000.)):0;
    source.durationMs=web::durationMs(number(entry,"durationMs"));
    source.url=url;source.bitrate=unsigned(bitrate);source.flac=!strcmp(format,"flac");return source;
}

WebSource webSource(uint64_t id,unsigned quality,const char *cookie,std::atomic_bool &stop) {
    WebSource source;
    if(quality>=4)return source;
    DetailConnection connection;
    const auto rate=web::Rates[quality];
    const auto songId=std::to_string(id);
    auto rights=get("v3/song/detail?c=%5B%7B%22id%22%3A"+songId+"%7D%5D",cookie,stop,32768,
                    nullptr,nullptr,nullptr,&connection.http);
    source.access=web::permission(root(rights),id,rate);
    const auto metadata=root(rights).field("songs").at(0);
    if(number(metadata,"id")==id)source.durationMs=web::durationMs(number(metadata,"dt"));
    rights.reset();
    if(source.access==web::Access::Denied) {
        source.error=cookie&&*cookie?"网易网页账号暂无此曲播放权限":"请到我的账号授权网页播放";
        ESP_LOGI("ncm_source","web permissions denied id=%llu signed_in=%d",
                 static_cast<unsigned long long>(id),cookie && *cookie);
        return source;
    }
    if(source.access==web::Access::LowerQuality) {
        source.error=mediaError("quality_unavailable");return source;
    }
    if(stop.load() || source.access==web::Access::Unknown)return source;
    auto res=get("song/enhance/player/url?ids=%5B"+songId+"%5D&br="+std::to_string(rate),cookie,stop,8192,
                 nullptr,nullptr,nullptr,&connection.http);
    const auto reply=root(res), song=reply.field("data").at(0);
    if(number(reply,"code")!=200 || number(song,"code")!=200 || number(song,"id")!=id)return source;
    const auto trial=song.field("freeTrialInfo");
    source.trial=trial.type()==JSMN_OBJECT;
    if(source.access==web::Access::Preview && !source.trial)return source;
    if(!web::supportedQuality(song,quality,qualityNames[quality])) {
        source.error=mediaError("quality_unavailable");return source;
    }
    const auto bitrate=number(song,"br");
    if(bitrate<=0 || bitrate>20000000 || number(song,"size")<=0)return source;
    std::string url=str(song,"url");
    if(url.rfind("http://",0)==0)url.replace(0,4,"https");
    if(url.size()>=HOSINO_MEDIA_PATH_MAX || !hosino_ncm_audio_url(url.c_str()))return source;
    source.bitrate=unsigned(bitrate);
    source.flac=!strcmp(str(song,"type"),"flac");
    if(source.trial){
        source.trialStartMs=unsigned(std::clamp(number(trial,"start"),0.,86400.)*1000);
        source.durationMs=web::previewLength(trial.field("start"),trial.field("end"),1000.);
    }
    source.url=std::move(url);
    ESP_LOGI("ncm_source","web source ready id=%llu br=%u trial=%d",static_cast<unsigned long long>(id),
             source.bitrate,source.trial);
    return source;
}
std::unique_ptr<uint8_t[]> fetchCover(uint64_t id,esp_http_client_handle_t http,std::atomic_bool &stop) {
    constexpr size_t size=SongDetails::CoverSize*SongDetails::CoverSize*2;
    std::unique_ptr<uint8_t[]> pixels(new(std::nothrow) uint8_t[size]);
    if(!http || !pixels || stop.load())return {};
    if(!hosino_music_base())return {};
    const std::string url=std::string(hosino_music_base())+"/v1/cover?id="+std::to_string(id);
    Response response{stop,reinterpret_cast<char *>(pixels.get()),size,0,nullptr};
    // Metadata and artwork are consecutive GETs to the same paired origin.
    if(esp_http_client_set_url(http,url.c_str())!=ESP_OK ||
       esp_http_client_set_timeout_ms(http,10000)!=ESP_OK ||
       esp_http_client_set_header(http,"Accept","application/octet-stream")!=ESP_OK ||
       esp_http_client_set_user_data(http,&response)!=ESP_OK)return {};
    auto status=esp_http_client_perform(http);
    if(status!=ESP_OK && !response.overflow && !stop.load()) {
        esp_http_client_close(http);
        response.used=0;
        status=esp_http_client_perform(http);
    }
    esp_http_client_set_user_data(http,nullptr);
    const bool ok=status==ESP_OK && esp_http_client_get_status_code(http)==200 &&
                  !response.overflow && response.used==size && !stop.load();
    if(!ok)pixels.reset();
    return pixels;
}
std::shared_ptr<SongDetails> songDetails(uint64_t id,const char *token,std::atomic_bool &stop) {
    DetailConnection connection;
    auto j=get("song?id="+std::to_string(id)+"&lyricTracks=3",nullptr,stop,96*1024,nullptr,nullptr,token,&connection.http);
    if(!j || stop.load())return {};
    auto details=std::shared_ptr<SongDetails>(new(std::nothrow) SongDetails);
    if(!details)return {};
    details->id=id;
    auto r=root(j), lines=r.field("lyrics");
    const bool cover=r.field("cover").yes();
    if(lines.type()==JSMN_ARRAY){
        const unsigned count=std::min(400,lines.size());
        details->lyrics.reserve(count);
        Node line{lines.doc,lines.i+1};
        for(unsigned i=0;i<count;++i,line.i=line.end()){
            auto time=line.field("ms");
            const auto ms=time.number();
            const char *text=str(line,"text");
            if(time.type()==JSMN_PRIMITIVE && ms>=0 && ms<=86400000 && *text && strlen(text)<=LyricLine::MaxBytes)
                details->lyrics.push_back({static_cast<uint32_t>(ms),text});
        }
        std::stable_sort(details->lyrics.begin(),details->lyrics.end(),[](const LyricLine &a,const LyricLine &b){return a.ms<b.ms;});
    }
    j.reset();
    if(cover && !stop.load())details->cover=fetchCover(id,connection.http,stop);
    return details;
}
esp_err_t transferSession(char *cookie,bool write,bool web) {
    nvs_handle_t handle;
    auto err=nvs_open("cloud_music",write?NVS_READWRITE:NVS_READONLY,&handle);
    if(err!=ESP_OK) return err;
    // NVS may disable external RAM access. Keep its data and stack in internal RAM.
    auto *value=static_cast<char *>(heap_caps_calloc(1,SessionCapacity,MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT));
    if(!value){nvs_close(handle);return ESP_ERR_NO_MEM;}
    const char *name=web?"web_session":"session";
    if(write) {
        strlcpy(value,cookie,SessionCapacity);
        err=*value?nvs_set_str(handle,name,value):nvs_erase_key(handle,name);
        if(err==ESP_ERR_NVS_NOT_FOUND) err=ESP_OK;
        if(err==ESP_OK) err=nvs_commit(handle);
    } else {
        size_t size=SessionCapacity;
        err=nvs_get_str(handle,name,value,&size);
        if(err==ESP_OK && size>9 && !strncmp(value,"MUSIC_U=",8) && !strpbrk(value,";, \t\r\n"))strlcpy(cookie,value,SessionCapacity);
    }
    bili_provision_clear(value,SessionCapacity);
    heap_caps_free(value);
    nvs_close(handle);
    return err;
}
esp_err_t sessionStore(char *cookie,bool write,bool web=false) {
    struct Request {char *cookie;bool write,web;SemaphoreHandle_t done;esp_err_t err;};
    Request req{cookie,write,web,xSemaphoreCreateBinary(),ESP_ERR_NO_MEM};
    if(!req.done)return req.err;
    auto task=[](void *arg){
        auto &r=*static_cast<Request *>(arg);
        r.err=transferSession(r.cookie,r.write,r.web);
        auto done=r.done;xSemaphoreGive(done);vTaskDelete(nullptr);
    };
    if(xTaskCreate(task,"ncm_session",4096,&req,3,nullptr)==pdPASS)xSemaphoreTake(req.done,portMAX_DELAY);
    vSemaphoreDelete(req.done);return req.err;
}
void readItems(State &s,Node array,bool playlists,int offset=0) {
    s.count=0;
    Node item{array.doc,array.i+1};
    for(int i=0;i<array.size();++i,item.i=item.end()) {
        if(offset>0) {--offset;continue;}
        if(s.count==PageSize) break;
        const double id=number(item,"id");
        if(id<=0||!*str(item,"name")) continue;
        auto &r=s.items[s.count++]; r={};r.id=static_cast<uint64_t>(id);
        hosino_chat_format_display(r.name,sizeof(r.name),str(item,"name"));
        if(playlists) snprintf(r.by,sizeof(r.by),"%u 首",unsigned(number(item,"trackCount")));
        else {
            auto artists=item.field("artists"); if(!artists) artists=item.field("ar");
            hosino_chat_format_display(r.by,sizeof(r.by),str(artists.at(0),"name"));
            r.duration=web::durationMs(number(item,"duration"));
            if(!r.duration)r.duration=web::durationMs(number(item,"dt"));
        }
    }
}
}
std::shared_ptr<Session> Session::start() {
    auto s=std::shared_ptr<Session>(new(std::nothrow) Session);
    if(!s) return {};
    s->pages.reset(new(std::nothrow) CachedPage[CacheSlots]);
    s->commands=xQueueCreate(3,sizeof(Command));s->mutex=xSemaphoreCreateMutex();
    if(!s->commands||!s->mutex) return {};
    auto *ref=new(std::nothrow) std::shared_ptr<Session>(s);
    if(!ref) return {};
    if(xTaskCreateWithCaps(task,"cloud_music",12288,ref,3,nullptr,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT)!=pdPASS){delete ref;return {};}
    return s;
}
struct Session::DetailJob {
    uint64_t id=0;
    char token[193]{};
    std::atomic_bool cancel{false},done{false};
    std::shared_ptr<SongDetails> result;
    ~DetailJob(){bili_provision_clear(token,sizeof(token));}
};
void Session::requestDetails() {
    if(!data.current.id || data.offlinePlayback || !data.official || data.detailsId==data.current.id)return;
    if(detailJob){
        if(detailJob->id!=data.current.id || detailJob->cancel.load()){
            if(detailJob!=downloadJob)detailJob->cancel.store(true);
            wantDetails=true;
        }
        return;
    }
    wantDetails=false;
    detailJob=downloadJob && downloadJob->id==data.current.id && !downloadJob->cancel.load()?
              downloadJob:startDetailJob(data.current.id);
}
std::shared_ptr<Session::DetailJob> Session::startDetailJob(uint64_t id) {
    auto job=std::shared_ptr<DetailJob>(new(std::nothrow) DetailJob);
    if(!job)return {};
    job->id=id;strlcpy(job->token,deviceToken,sizeof(job->token));
    auto *arg=new(std::nothrow) std::shared_ptr<DetailJob>(job);
    if(!arg)return {};
    auto fetch=[](void *p){
        {
            std::unique_ptr<std::shared_ptr<DetailJob>> ref(static_cast<std::shared_ptr<DetailJob> *>(p));
            auto &j=**ref;
            try{j.result=songDetails(j.id,j.token,j.cancel);}
            catch(const std::bad_alloc &){ESP_LOGW("ncm_art","Not enough memory for song details");}
            j.done.store(true);
        }
        vTaskDeleteWithCaps(nullptr);
    };
    if(xTaskCreateWithCaps(fetch,"ncm_art",8192,arg,2,nullptr,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT)!=pdPASS){delete arg;return {};}
    return job;
}
void Session::collectDetails() {
    if(detailJob && detailJob->done.load()){
        if(!detailJob->cancel.load() && detailJob->id==data.current.id && !data.offlinePlayback){
            data.details=detailJob->result;
            data.detailsId=data.details?detailJob->id:0;
            ++data.revision;
        }
        detailJob.reset();
    }
    if(wantDetails && !detailJob){wantDetails=false;requestDetails();}
    if(downloadPending && (!downloadJob || downloadJob->done.load())) {
        if(downloadJob && !downloadJob->cancel.load())pendingDetails=downloadJob->result;
        downloadJob.reset();
        downloadPending=false;
        auto details=std::move(pendingDetails);
        if(details && details->id!=data.downloadSong.id)details.reset();
        beginDownload(details);
    }
}
Session::~Session() {
    bili_provision_clear(webCookie,sizeof(webCookie));
    if(!scannedWebCookie.empty())bili_provision_clear(scannedWebCookie.data(),scannedWebCookie.size());
    if(commands)vQueueDelete(commands);
    if(mutex)vSemaphoreDelete(mutex);
}
bool Session::send(const Command &c) {return !stop.load()&&xQueueSend(commands,&c,0)==pdTRUE;}
bool Session::read(State &out) {
    if(xSemaphoreTake(mutex,0)!=pdTRUE)return false;
    const bool changed=unread;
    if(changed){out=published;unread=false;}
    xSemaphoreGive(mutex);
    return changed;
}
void Session::publish() {
    xSemaphoreTake(mutex,portMAX_DELAY);published=data;unread=true;xSemaphoreGive(mutex);
}
void Session::task(void *arg) {
    auto *ref=static_cast<std::shared_ptr<Session> *>(arg);
    (*ref)->run();(*ref)->done.store(true);delete ref;vTaskDeleteWithCaps(nullptr);
}
bool Session::releasePlayer() {
    if(!player) return true;
    if(hosino_media_player_destroy(player)!=ESP_OK)return false;
    player=nullptr;return true;
}
void Session::closeCatalogConnection() {
    if(catalogHttp){esp_http_client_cleanup(catalogHttp);catalogHttp=nullptr;}
}
void Session::run() {
    bili_provision_config_t config{};
    if(hosino_bili_config_load(&config)==ESP_OK &&
       hosino_music_bind(config.base))
        strlcpy(deviceToken,config.token,sizeof(deviceToken));
    bili_provision_clear(&config,sizeof(config));
    data.official=*deviceToken!=0;
    data.volume=bsp_extra_codec_volume_get();
    preferences(-1,false);
    sortRecent();
    if(data.official){
        // Legacy / unpaired login never establishes consent for paired playback.
        // Fresh authorization at the paired host; never migrate an old login.
        eraseLegacyWebCookie();
        // Recent, local playback and public search don't need an identity check.
        // Personal requests check their owner on demand. A legacy credential
        // still requires the existing owner-verified migration on startup.
        if(*webCookie){publish();refreshWebAuthorization();}
    }else{
        sessionStore(cookie,false);
        data.hasSession=*cookie!=0;
        if(data.hasSession&&!stop.load())profile();
    }
    publish();
    while(!stop.load()) {
        Command c;
        bool changed=false;
        if(xQueueReceive(commands,&c,pdMS_TO_TICKS(150))==pdTRUE&&!stop.load()) {
            data.busy=true;data.notice[0]=0;++data.revision;publish();execute(c);
            data.busy=false;data.completed=c.serial;++data.revision;
            changed=true;
        }
        if(*key&&esp_timer_get_time()>=qrExpiresUs){
            endQr(data.needsVerification?"网易安全验证未完成，二维码已过期，可重新获取":"二维码已过期，可重新获取");
            changed=true;
        }else if(nextAuthUs&&esp_timer_get_time()>=nextAuthUs&&!stop.load()){
            changed=true;
            if(data.webQr && *key)pollLogin();
            else if(data.official)officialAccount(false);
            else if(*key)pollLogin();
            else if(data.hasSession)profile();
            else nextAuthUs=0;
        }
        if(catalogHttp && esp_timer_get_time()-catalogUsedUs>20000000)closeCatalogConnection();
        if(player || detailJob || downloadJob || wantDetails || downloadPending || downloadObserved) {
            pollPlayer();collectDetails();pollDownload();changed=true;
        }
        if(changed)publish();
    }
    if(detailJob)detailJob->cancel.store(true);
    if(downloadJob)downloadJob->cancel.store(true);
    if(downloadObserved)offline::cancel();
    closeCatalogConnection();
    while(!releasePlayer()) vTaskDelay(pdMS_TO_TICKS(160));
}
void Session::pollPlayer() {
    if(!player)return;
    hosino_media_player_poll(player);
    hosino_media_player_snapshot_t snap{};
    hosino_media_player_get_snapshot(player,&snap);
    if(snap.state!=data.playback) ++data.revision;
    data.playback=snap.state;data.position=snap.position_ms;
    // Forward-only MP3 exposes a moving estimate as frames arrive. Online
    // totals come from track or preview metadata, never that estimate.
    if(!data.playDurationMs) {
        if(data.offlinePlayback && snap.state==HOSINO_MEDIA_PLAYING && snap.position_ms &&
           snap.duration_ms>snap.position_ms && snap.duration_ms<=UINT32_MAX)
            data.playDurationMs=static_cast<uint32_t>(snap.duration_ms);
        else if(snap.state==HOSINO_MEDIA_FINISHED && snap.position_ms<=UINT32_MAX)
            data.playDurationMs=static_cast<uint32_t>(snap.position_ms);
    }
    if(!recorded && snap.state==HOSINO_MEDIA_PLAYING && snap.position_ms>0)rememberPlaying();
    if(snap.state==HOSINO_MEDIA_ERROR) {
        strlcpy(data.notice,"音频连接或解码失败，可重新播放",sizeof(data.notice));releasePlayer();
    } else if(snap.state==HOSINO_MEDIA_FINISHED && releasePlayer() && !stop.load() && trackCount) {
        if(data.mode==PlayMode::RepeatOne)play(trackIndex);
        else if(data.mode==PlayMode::Shuffle || trackIndex+1<trackCount)play(nextIndex(1));
    }
}
void Session::profile() {
    auto j=get("w/nuser/account/get?t="+std::to_string(esp_random()),cookie,stop);
    auto r=root(j), p=r.field("profile");
    const int code=int(number(r,"code"));
    uint64_t uid=uint64_t(number(p,"userId"));
    if(!uid)uid=uint64_t(number(r.field("account"),"id"));
    ESP_LOGI("ncm_auth","profile code=%d identity=%d",code,uid!=0);
    nextAuthUs=0;
    if(code==200&&uid) {
        data.user=uid;
        hosino_chat_format_display(data.nickname,sizeof(data.nickname),str(p,"nickname"));
        if(!*data.nickname)strlcpy(data.nickname,"已登录",sizeof(data.nickname));
        strlcpy(data.authStatus,sessionUnsaved?"本次登录未能保存":"",sizeof(data.authStatus));
        profileRetries=0;
    }else {
        if(code==301||code==401||(code==200&&!uid)){data.user=0;data.nickname[0]=0;}
        if(profileRetries<3){
            nextAuthUs=esp_timer_get_time()+(int64_t(3)<<profileRetries++)*1000000;
            strlcpy(data.authStatus,"账号资料尚未返回，正在重试",sizeof(data.authStatus));
        }else{
            strlcpy(data.authStatus,code==200||code==301||code==401?"授权无效，请重新扫码":"账号查询失败，可点刷新账号",sizeof(data.authStatus));
        }
    }
    ++data.revision;
}
void Session::endQr(const char *status) {
    data.qr[0]=key[0]=qrDevice[0]=0;
    data.needsVerification=data.confirmedScan=false;
    nextAuthUs=0;
    if(data.webQr)strlcpy(data.webStatus,status,sizeof(data.webStatus));
    else strlcpy(data.authStatus,status,sizeof(data.authStatus));
}
bool Session::officialAccount(bool start) {
    const bool pending=!data.webQr && *key!=0;
    auto j=get(start?"login":"account",nullptr,stop,4096,nullptr,start?"":nullptr,deviceToken,start?nullptr:&catalogHttp);
    catalogUsedUs=esp_timer_get_time();
    auto r=root(j);
    if(!j || r.field("authenticated").type()!=JSMN_PRIMITIVE){
        strlcpy(data.authStatus,"官方授权服务连接失败，请稍后重试",sizeof(data.authStatus));
        if(!data.webQr)nextAuthUs=pending?esp_timer_get_time()+4000000:0;
        setWebStatus("retry");
        return false;
    }
    accountCheckedUs=esp_timer_get_time();
    if(r.field("authenticated").yes()){
        const double id=number(r,"id");
        if(id<=0){if(pending)nextAuthUs=esp_timer_get_time()+3000000;setWebStatus("retry");return false;}
        const uint64_t user=uint64_t(id);
        if(data.user!=user){
            if(webScanUser && webScanUser!=user)discardWebScan();
            setWebStatus("retry");
        }
        data.user=uint64_t(id);data.hasSession=true;
        hosino_chat_format_display(data.nickname,sizeof(data.nickname),str(r,"nickname"));
        if(pending||start)++data.authorizedScans;
        if(!data.webQr)endQr("");
        else data.authStatus[0]=0;
        ESP_LOGI("ncm_auth","official account ready");
        return true;
    }else{
        if(data.webQr || webScanUser)discardWebScan();
        setWebStatus("retry");
        data.user=0;data.hasSession=false;data.nickname[0]=0;
        if(start){
            const char *url=str(r,"url");
            if((strncmp(url,"https://163cn.tv/",17)&&strncmp(url,"https://music.163.com/",22))||strlen(url)>=sizeof(data.qr)){
                endQr("官方授权码无效，请重试");return false;
            }
            strlcpy(data.qr,url,sizeof(data.qr));strlcpy(key,"official",sizeof(key));
            qrExpiresUs=esp_timer_get_time()+90000000;
        }
        if(*key){
            strlcpy(data.authStatus,"请用手机网易云音乐扫码确认官方授权",sizeof(data.authStatus));
            nextAuthUs=esp_timer_get_time()+3000000;
        }else endQr("");
        return false;
    }
}
void Session::setWebStatus(const char *status) {
    const char *message="暂时无法核对北京服务器授权，请联网重试";
    auto state=WebAuthorization::Retry;
    if(!strcmp(status,"ready")){state=WebAuthorization::Ready;message="北京服务器已保存此账号的网页播放授权";}
    else if(!strcmp(status,"missing")){state=WebAuthorization::Missing;message="此账号尚未授权网页播放";}
    else if(!strcmp(status,"expired")){state=WebAuthorization::Expired;message="此账号的网页授权已过期，请重新扫码";}
    else if(!strcmp(status,"mismatch")){state=WebAuthorization::Mismatch;message="账号不同，请核对当前账号";}
    data.webAuthorization=state;
    strlcpy(data.webStatus,message,sizeof(data.webStatus));
}
void Session::discardWebScan() {
    if(data.webQr){endQr("");data.webQr=false;}
    if(!scannedWebCookie.empty())bili_provision_clear(scannedWebCookie.data(),scannedWebCookie.size());
    scannedWebCookie.clear();webScanUser=0;
}
bool Session::eraseLegacyWebCookie() {
    if(!*webCookie)return true;
    char empty[1]={};
    if(sessionStore(empty,true,true)!=ESP_OK)return false;
    bili_provision_clear(webCookie,sizeof(webCookie));return true;
}
WebAuthorization Session::checkWebOwner(const char *credential) {
    auto j=get("w/nuser/account/get?t="+std::to_string(esp_random()),credential,stop,32768,nullptr,nullptr,nullptr,nullptr,true);
    const auto r=root(j);
    const int code=int(number(r,"code"));
    if(code==301 || code==401)return WebAuthorization::Expired;
    if(!j || code!=200 || stop.load())return WebAuthorization::Retry;
    double id=number(r.field("profile"),"userId");
    if(id<=0)id=number(r.field("account"),"id");
    if(id<=0)return WebAuthorization::Expired;
    return id==double(data.user)?WebAuthorization::Ready:WebAuthorization::Mismatch;
}
void Session::refreshWebAuthorization() {
    if(!data.official || !officialAccount(false))return;
    const bool scanned=!scannedWebCookie.empty();
    if(!scanned){
        auto j=get("web/status",nullptr,stop,4096,nullptr,nullptr,deviceToken,&catalogHttp,true);
        catalogUsedUs=esp_timer_get_time();
        setWebStatus(str(root(j),"status"));
        if(!*webCookie || skippedMigrationUser==data.user || data.webAuthorization==WebAuthorization::Retry ||
           data.webAuthorization==WebAuthorization::Mismatch)return;
    }
    const char *credential=scanned?scannedWebCookie.c_str():webCookie;
    // Legacy values have no stored UID. Verify the owner directly with NetEase before migration.
    const auto owner=checkWebOwner(credential);
    if(owner!=WebAuthorization::Ready){
        if(owner==WebAuthorization::Retry){
            if(scanned || data.webAuthorization!=WebAuthorization::Ready)setWebStatus("retry");
        }else if(scanned){
            discardWebScan();setWebStatus(owner==WebAuthorization::Expired?"expired":"mismatch");
        }else skippedMigrationUser=data.user;
        return;
    }
    if(!scanned && data.webAuthorization==WebAuthorization::Ready){
        eraseLegacyWebCookie();return;
    }
    // Only the fixed, TLS-authenticated pairing origin receives the form. Never put the session in a URL.
    std::string form="session=";
    auto encoded=encode(credential+8); // LoginHeaders and legacy NVS both enforce the MUSIC_U= prefix.
    form+=encoded;bili_provision_clear(encoded.data(),encoded.size());
    auto j=get("web/authorize",nullptr,stop,4096,nullptr,form.c_str(),deviceToken,nullptr,true);
    bili_provision_clear(form.data(),form.size());
    setWebStatus(str(root(j),"status"));
    if(data.webAuthorization==WebAuthorization::Ready){
        if(scanned)discardWebScan();else eraseLegacyWebCookie();
    }else if(data.webAuthorization!=WebAuthorization::Retry){
        if(scanned)discardWebScan();else skippedMigrationUser=data.user;
    }
}
void Session::forgetWebAuthorization(uint64_t owner) {
    if(!owner || !data.official || !officialAccount(false))return;
    if(data.user!=owner){setWebStatus("mismatch");return;}
    if(*webCookie){
        const auto legacy=checkWebOwner(webCookie);
        // A matching legacy copy would otherwise restore the revoked grant on next launch.
        if(legacy==WebAuthorization::Retry || (legacy==WebAuthorization::Ready && !eraseLegacyWebCookie())){
            setWebStatus("retry");return;
        }
    }
    discardWebScan();
    auto j=get("web/forget?owner="+std::to_string(owner),nullptr,stop,4096,nullptr,"",deviceToken,nullptr,true);
    setWebStatus(str(root(j),"status"));
}
void Session::pollLogin() {
    lastCheckUs=esp_timer_get_time();
    LoginHeaders headers;
    const std::string form="type=1&key="+encode(key);
    auto j=get("login/qrcode/client/login",qrDevice,stop,16384,&headers,form.c_str());
    const int code=int(number(root(j),"code"));
    if(!headers.device.empty())strlcpy(qrDevice,headers.device.c_str(),sizeof(qrDevice));
    ESP_LOGI("ncm_auth","poll code=%d credential=%d",code,!headers.session.empty());
    nextAuthUs=esp_timer_get_time()+1800000;
    const char *status="查询扫码状态失败，正在重试";
    if(code==803&&!headers.session.empty()){
        if(data.webQr){
            scannedWebCookie=std::move(headers.session);
            endQr("手机已确认，正在核对账号");data.webQr=false;
            ++data.revision;publish();
            refreshWebAuthorization();
            return;
        }
        strlcpy(cookie,headers.session.c_str(),sizeof(cookie));
        sessionUnsaved=sessionStore(cookie,true)!=ESP_OK;
        ESP_LOGI("ncm_auth","authorized saved=%d",!sessionUnsaved);
        data.hasSession=true;data.user=0;data.nickname[0]=0;
        ++data.authorizedScans;
        endQr("手机已确认，正在读取账号");profileRetries=0;
        ++data.revision;publish();
        nextAuthUs=esp_timer_get_time();
        return;
    }
    if(code==800||code==803||code==8830){
        endQr(code==8830?"网易要求额外安全验证（8830），本次登录已停止":
              code==803?"手机已确认，但未收到登录凭据，请重新获取":"二维码已失效，请重新获取");
        return;
    }else if(code==8821){
        auto r=root(j);
        const char *outer=str(r,"redirectUrl");
        const char *nested=str(r.field("data"),"redirectUrl");
        const char *link=isVerificationPage(outer,sizeof(data.qr))?outer:nested;
        if(isVerificationPage(link,sizeof(data.qr))){
            if(strcmp(data.qr,link)){
                strlcpy(data.qr,link,sizeof(data.qr));
                ++data.qrRevision;
            }
        }else if(!data.needsVerification || *nested || *outer){
            // Hide the initial sign-in QR and any explicitly replaced destination.
            // A later status-only reply can omit the URL for the same active challenge.
            data.qr[0]=0;
        }
        data.needsVerification=true;
        ESP_LOGI("ncm_auth","verification required outer=%d nested=%d usable=%d",
                 bool(*outer),bool(*nested),bool(data.qr[0]));
        status=data.qr[0]?"请扫码完成网易安全验证，板子会自动查询结果。":
            "网易要求安全验证（8821）。这次没有可打开的验证页；手机没有提示时，可以直接返回。";
    }else if(data.needsVerification){
        status=!data.qr[0]?"这次没有可打开的验证页；手机没有提示时，可以直接返回。":
               code==801||code==802?"正在等待网易确认手机验证。":"暂未收到验证结果，稍后自动查询。";
    }else if(code==802){
        data.confirmedScan=true;status="已扫码，请在手机确认";
    }else if(code==801)status="用手机网易云音乐扫码";
    // A mobile challenge can finish after the first 8821 response. Poll the
    // same QR key until its original expiry, including when no URL was supplied.
    if(data.needsVerification)nextAuthUs=esp_timer_get_time()+8000000;
    if(data.webQr)strlcpy(data.webStatus,status,sizeof(data.webStatus));
    else strlcpy(data.authStatus,status,sizeof(data.authStatus));
    ++data.revision;
}
void Session::play(unsigned index) {
    if(index>=trackCount||!releasePlayer()) {strlcpy(data.notice,"播放器正忙",sizeof(data.notice));return;}
    const auto id=queueTracks[index].id;
    char localPath[HOSINO_MEDIA_PATH_MAX]{};
    Item localMetadata{};
    unsigned localBitrate=0;
    const bool requiredLocal=offlineQueue || offline::isLocalFile(id);
    const bool hasFile=(requiredLocal || historyQueue) &&
        offline::resolve(id,localPath,sizeof(localPath),&localMetadata,&localBitrate)==ESP_OK;
    if(id!=data.current.id || hasFile!=data.offlinePlayback){
        data.details.reset();data.detailsId=0;
        if(detailJob && detailJob!=downloadJob)detailJob->cancel.store(true);
        else if(detailJob)detailJob.reset();
    }
    recorded=false;trackIndex=index;data.current=queueTracks[index];data.position=0;data.trial=false;data.playback=HOSINO_MEDIA_OPENING;
    data.offlinePlayback=hasFile||requiredLocal;data.actualBitrate=0;data.format[0]=0;data.trialStartMs=0;
    if(hasFile && localMetadata.duration)data.current.duration=localMetadata.duration;
    data.webLoginNeeded=false;data.playDurationMs=hasFile?data.current.duration:0;
    ++data.revision;publish();
    std::string url;
    bool relay=preferAudioRelay();
    std::string alternate;
    if(data.offlinePlayback){
        if(!hasFile){
            data.playback=HOSINO_MEDIA_ERROR;strlcpy(data.notice,"离线文件未找到，请检查存储卡",sizeof(data.notice));return;
        }
        url=localPath;data.actualBitrate=localBitrate;
        if(const char *ext=strrchr(localPath,'.'))strlcpy(data.format,ext+1,sizeof(data.format));
        data.details=offline::readDetails(id);data.detailsId=id;
    }else{
        WebSource web;
        bool mayScan=false;
        if(data.official){
            if(!scannedWebCookie.empty() || (*webCookie && (!skippedMigrationUser || skippedMigrationUser!=data.user)))refreshWebAuthorization();
            const bool pending=!scannedWebCookie.empty() ||
                (*webCookie && (!skippedMigrationUser || skippedMigrationUser!=data.user) && data.webAuthorization==WebAuthorization::Retry);
            auto j=get("web/source?id="+std::to_string(id)+"&quality="+qualityNames[data.quality],
                       nullptr,stop,8192,nullptr,nullptr,deviceToken,&catalogHttp,true);
            catalogUsedUs=esp_timer_get_time();
            auto entry=root(j);
            setWebStatus(str(entry,"status"));web=pairedWebSource(entry);
            if(data.webAuthorization==WebAuthorization::Missing || data.webAuthorization==WebAuthorization::Expired){
                mayScan=!pending;
                if(pending)setWebStatus("retry");
                if(!stop.load())web=webSource(id,data.quality,nullptr,stop);
            }
        }else web=webSource(id,data.quality,cookie,stop);
        if(!web.url.empty()) {
            relay=false;url=std::move(web.url);
            data.actualBitrate=web.bitrate;data.trial=web.trial;data.trialStartMs=web.trialStartMs;
            if(!data.trial && !data.current.duration)data.current.duration=web.durationMs;
            data.playDurationMs=data.trial?web.durationMs:data.current.duration;
            strlcpy(data.format,web.flac?"flac":"mp3",sizeof(data.format));
        }else if(data.official && !stop.load()){
            // A paired account can independently qualify for the CLI playback route.
            auto j=get("source?id="+std::to_string(id)+"&quality="+qualityNames[data.quality]+"&use=play",
                       nullptr,stop,8192,nullptr,nullptr,deviceToken,&catalogHttp,true);
            catalogUsedUs=esp_timer_get_time();
            auto entry=root(j);
            url=str(entry,"url");
            if(url.empty()){
                const char *error=str(entry,"error");
                const bool denied=!strcmp(error,"unavailable");
                const bool retry=data.webAuthorization==WebAuthorization::Retry || data.webAuthorization==WebAuthorization::Mismatch;
                const char *notice=retry?data.webStatus:denied && web.access!=web::Access::Unknown?web.error:mediaError(error);
                data.webLoginNeeded=denied && mayScan && web.access==web::Access::Denied;
                data.playback=HOSINO_MEDIA_ERROR;strlcpy(data.notice,notice,sizeof(data.notice));
                requestDetails();return;
            }
            alternate=str(entry,"relayUrl");
            relay=relay && !alternate.empty();
            if(relay)url.swap(alternate);
            data.actualBitrate=static_cast<unsigned>(std::clamp(number(entry,"br"),0.,20000000.));
            strlcpy(data.format,str(entry,"format"),sizeof(data.format));
            data.trial=entry.field("trial").yes();
            if(data.trial){
                data.trialStartMs=static_cast<uint32_t>(std::clamp(number(entry,"trialStartMs"),0.,86400000.));
                data.playDurationMs=web::previewLength(entry.field("trialStartMs"),entry.field("trialEndMs"),1.);
            }else{
                if(!data.current.duration)data.current.duration=web::durationMs(number(entry,"durationMs"));
                data.playDurationMs=data.current.duration;
            }
        }else{
            const char *notice=!data.official && !*cookie && web.access==web::Access::Denied?
                               "请到我的账号扫码登录后播放":web.error;
            data.playback=HOSINO_MEDIA_ERROR;strlcpy(data.notice,notice,sizeof(data.notice));return;
        }
    }
    // Publish the resolved quality before ESP Player opens the stream and fills
    // its buffers. This part can take several seconds on Wi-Fi.
    if(!data.offlinePlayback){++data.revision;publish();}
    // Release the metadata TLS buffers before allocating the audio pipeline.
    closeCatalogConnection();
    hosino_media_player_config_t cfg{};cfg.owner=HOSINO_MEDIA_OWNER_MUSIC;
    auto err=hosino_media_player_create(&cfg,&player);
    if(err==ESP_OK&&!stop.load()){
        if(data.offlinePlayback)err=hosino_media_player_open(player,url.c_str());
        else {
            err=relay?hosino_media_player_open_ncm_relay(player,url.c_str()):hosino_media_player_open_ncm(player,url.c_str());
            if(err!=ESP_OK && !alternate.empty() && !stop.load())
                err=relay?hosino_media_player_open_ncm(player,alternate.c_str()):hosino_media_player_open_ncm_relay(player,alternate.c_str());
        }
    }
    if(err==ESP_OK&&!stop.load()) err=hosino_media_player_start(player);
    if(err!=ESP_OK||stop.load()) {
        releasePlayer();data.playback=HOSINO_MEDIA_ERROR;
        strlcpy(data.notice,"音频打开失败，请检查网络或稍后再试",sizeof(data.notice));
    }
    if(!stop.load()&&!data.offlinePlayback)requestDetails();
}
// History is local to this device. Each play updates just one bounded NVS slot.
// NVS can suspend PSRAM access, so stage its input/output on an internal task stack.
esp_err_t Session::preferences(int index,bool write) {
    struct Work { Session *session; int index; bool write; SemaphoreHandle_t done; esp_err_t result; };
    Work work{this,index,write,xSemaphoreCreateBinary(),ESP_ERR_NO_MEM};
    if(!work.done)return work.result;
    auto task=[](void *arg){
        auto &job=*static_cast<Work *>(arg);
        auto &s=*job.session;
        nvs_handle_t handle;
        job.result=nvs_open("ncm_listen",job.write?NVS_READWRITE:NVS_READONLY,&handle);
        if(job.result==ESP_OK){
            uint8_t mode=static_cast<uint8_t>(s.data.mode);
            if(!job.write){
                if(nvs_get_u8(handle,"mode",&mode)==ESP_OK && mode<=static_cast<uint8_t>(PlayMode::Shuffle))
                    s.data.mode=static_cast<PlayMode>(mode);
                uint8_t quality=0;
                if(nvs_get_u8(handle,"quality",&quality)==ESP_OK && quality<=3)s.data.quality=quality;
                for(unsigned i=0;i<PageSize;++i){
                    char key[16];snprintf(key,sizeof(key),"song%u",i);
                    HistoryEntry entry{};
                    size_t size=sizeof(entry);
                    if(nvs_get_blob(handle,key,&entry,&size)==ESP_OK && size==sizeof(entry) &&
                        entry.sequence && entry.song.id && entry.song.name[0] &&
                        memchr(entry.song.name,0,sizeof(entry.song.name)) && memchr(entry.song.by,0,sizeof(entry.song.by)))
                        s.recent[i]=entry;
                }
            }else{
                if(job.index==-2)job.result=nvs_set_u8(handle,"quality",static_cast<uint8_t>(s.data.quality));
                else if(job.index<0)job.result=nvs_set_u8(handle,"mode",mode);
                else{
                    char key[16];snprintf(key,sizeof(key),"song%u",unsigned(job.index));
                    const HistoryEntry entry=s.recent[job.index];
                    job.result=nvs_set_blob(handle,key,&entry,sizeof(entry));
                }
                if(job.result==ESP_OK)job.result=nvs_commit(handle);
            }
            nvs_close(handle);
        }
        const auto done=job.done;
        xSemaphoreGive(done);
        vTaskDeleteWithCaps(nullptr);
    };
    if(xTaskCreateWithCaps(task,"ncm_prefs",4096,&work,3,nullptr,MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT)==pdPASS)
        xSemaphoreTake(work.done,portMAX_DELAY);
    vSemaphoreDelete(work.done);
    return work.result;
}
void Session::sortRecent() {
    recentCount=0;
    for(unsigned i=0;i<PageSize;++i)if(recent[i].sequence)recentOrder[recentCount++]=i;
    std::sort(recentOrder,recentOrder+recentCount,[this](unsigned a,unsigned b){return recent[a].sequence>recent[b].sequence;});
}
void Session::rememberPlaying() {
    recorded=true;
    if(recentCount && recent[recentOrder[0]].song.id==data.current.id)return;
    unsigned slot=0;
    for(;slot<PageSize && recent[slot].song.id!=data.current.id;++slot){}
    if(slot==PageSize){
        slot=0;
        while(slot<PageSize && recent[slot].sequence)++slot;
        if(slot==PageSize)slot=recentOrder[recentCount-1];
    }
    const auto next=recentCount?recent[recentOrder[0]].sequence+1:1;
    recent[slot]={next,queueTracks[trackIndex]};
    sortRecent();
    if(preferences(int(slot),true)!=ESP_OK)ESP_LOGW("ncm_history","Could not persist recent track");
}
unsigned Session::nextIndex(int direction) const {
    if(data.mode==PlayMode::Shuffle && trackCount>1)
        return (trackIndex+1+esp_random()%(trackCount-1))%trackCount;
    return (int(trackIndex)+int(trackCount)+(direction<0?-1:1))%int(trackCount);
}
void Session::beginDownload(const std::shared_ptr<const SongDetails> &details) {
    data.downloading=false;
    const auto pendingDownloadId=data.downloadSong.id;
    if(!pendingDownloadId)return;
    closeCatalogConnection();
    auto j=get("source?id="+std::to_string(pendingDownloadId)+"&quality="+qualityNames[pendingQuality]+"&use=download",
               nullptr,stop,8192,nullptr,"",deviceToken,nullptr,true);
    auto entry=root(j);
    const char *url=str(entry,"url");
    if(!*url || entry.field("trial").yes()){
        strlcpy(data.downloadStatus,entry.field("trial").yes()?"试听片段不支持下载":mediaError(str(entry,"error")),sizeof(data.downloadStatus));
        data.downloadPercent=-1;return;
    }
    auto bytes=number(entry,"bytes"),br=number(entry,"br");
    if(bytes<=0 || bytes>UINT32_MAX || br<0 || br>20000000){
        strlcpy(data.downloadStatus,"下载文件信息不完整",sizeof(data.downloadStatus));return;
    }
    data.downloadCredit=str(entry,"credit");
    for(const char *field:{"originUrl","license","licenseUrl"}){
        const char *value=str(entry,field);
        if(*value && data.downloadCredit.find(value)==std::string::npos){
            if(!data.downloadCredit.empty())data.downloadCredit+='\n';
            data.downloadCredit+=value;
        }
    }
    const auto result=offline::start(data.downloadSong,url,str(entry,"format"),static_cast<uint32_t>(bytes),details,
                                     static_cast<unsigned>(br),data.downloadCredit.c_str());
    if(result!=ESP_OK){
        strlcpy(data.downloadStatus,result==ESP_ERR_NOT_SUPPORTED?"该格式暂不支持离线播放":"无法开始下载，请检查存储卡",sizeof(data.downloadStatus));
        return;
    }
    downloadObserved=true;data.downloading=true;data.downloadPercent=0;
    strlcpy(data.downloadStatus,"正在保存到存储卡",sizeof(data.downloadStatus));
}
void Session::pollDownload() {
    if(!downloadObserved)return;
    const auto s=offline::status();
    if(s.stage==offline::Stage::Downloading){
        data.downloadPercent=s.total?int(std::min<uint64_t>(99,uint64_t(s.received)*100/s.total)):0;
        return;
    }
    data.downloading=false;downloadObserved=false;data.downloadPercent=-1;
    if(s.stage==offline::Stage::Ready){
        data.downloadPercent=100;strlcpy(data.downloadStatus,"已保存到离线音乐",sizeof(data.downloadStatus));
    }else if(s.stage==offline::Stage::Cancelled)strlcpy(data.downloadStatus,"下载已取消",sizeof(data.downloadStatus));
    else strlcpy(data.downloadStatus,"下载失败，请检查网络和存储卡",sizeof(data.downloadStatus));
    ++data.revision;
}
void Session::execute(const Command &c) {
    auto message=[&](const char *v){strlcpy(data.notice,v,sizeof(data.notice));};
    if(c.op==Op::Quality){
        if(c.value>=0 && c.value<=3){
            data.quality=unsigned(c.value);
            if(preferences(-2,true)!=ESP_OK)message("本次设置未能保存");
        }
        return;
    }
    if(c.op==Op::SongDetails){requestDetails();return;}
    if(c.op==Op::Download){
        if(downloadPending || downloadObserved)return;
        data.downloadSong=c.downloadSong.id?c.downloadSong:data.current;
        data.downloadCredit.clear();data.downloadPercent=-1;
        const uint64_t id=data.downloadSong.id;
        if(!id || (c.id && c.id!=id) || offline::isLocalFile(id) || !data.official){
            strlcpy(data.downloadStatus,"请选择在线歌曲",sizeof(data.downloadStatus));return;
        }
        pendingQuality=data.quality;
        if(data.current.id==id && !data.offlinePlayback && data.details && data.detailsId==id)pendingDetails=data.details;
        else if(detailJob && detailJob->id==id && !detailJob->cancel.load())downloadJob=detailJob;
        else downloadJob=startDetailJob(id);
        downloadPending=true;data.downloading=true;data.downloadPercent=0;
        strlcpy(data.downloadStatus,pendingDetails?"正在获取下载授权":"正在读取歌曲资料",sizeof(data.downloadStatus));return;
    }
    if(c.op==Op::CancelDownload){
        if(downloadObserved)offline::cancel();
        if(downloadPending){
            if(downloadJob && downloadJob!=detailJob)downloadJob->cancel.store(true);
            downloadJob.reset();pendingDetails.reset();
            downloadPending=false;data.downloading=false;data.downloadPercent=-1;
            strlcpy(data.downloadStatus,"下载已取消",sizeof(data.downloadStatus));
        }
        return;
    }
    if(c.op==Op::Offline){
        displayedPage=c;data.count=0;data.more=false;
        if(c.value<0 || unsigned(c.value)>UINT_MAX/PageSize ||
           offline::list(unsigned(c.value)*PageSize,data.items,PageSize,data.count,data.more)!=ESP_OK)
            message("无法读取离线歌曲，请检查存储卡");
        return;
    }
    if(c.op==Op::PlayOffline){
        unsigned row=0;
        if(displayedPage.op==Op::Offline)while(row<data.count && data.items[row].id!=c.id)++row;
        if(displayedPage.op==Op::Offline && row<data.count){
            trackCount=data.count;std::copy_n(data.items,trackCount,queueTracks);
        }else{
            char path[HOSINO_MEDIA_PATH_MAX]{};
            Item song{};
            if(offline::resolve(c.id,path,sizeof(path),&song)!=ESP_OK){message("未找到离线歌曲");return;}
            queueTracks[0]=song;trackCount=1;row=0;
        }
        historyQueue=false;offlineQueue=true;play(row);return;
    }
    if(c.op==Op::Queue || c.op==Op::Recent) {
        displayedPage=c;
        data.more=false;
        data.count=c.op==Op::Queue?trackCount:recentCount;
        for(unsigned i=0;i<data.count;++i)data.items[i]=c.op==Op::Queue?queueTracks[i]:recent[recentOrder[i]].song;
        return;
    }
    if(c.op==Op::PlayQueueIndex || c.op==Op::PlayRecentIndex) {
        const bool history=c.op==Op::PlayRecentIndex;
        const unsigned count=history?recentCount:trackCount;
        unsigned index=static_cast<unsigned>(c.value);
        auto itemAt=[&](unsigned i)->const Item &{return history?recent[recentOrder[i]].song:queueTracks[i];};
        if(c.id && (index>=count||itemAt(index).id!=c.id)){
            index=0;while(index<count && itemAt(index).id!=c.id)++index;
        }
        if(index>=count){message("曲目列表已更新，请重新选择");return;}
        if(history){historyQueue=true;offlineQueue=false;trackCount=count;for(unsigned i=0;i<count;++i)queueTracks[i]=itemAt(i);}
        play(index);
        return;
    }
    if(c.op==Op::CycleMode){
        data.mode=data.mode==PlayMode::InOrder?PlayMode::RepeatOne:data.mode==PlayMode::RepeatOne?PlayMode::Shuffle:PlayMode::InOrder;
        if(preferences(-1,true)!=ESP_OK)message("本次设置未能保存");
        return;
    }
    if(c.op==Op::Play) {
        if(c.sourceOp==Op::Search || c.sourceOp==Op::Daily || c.sourceOp==Op::Playlist){
            Command source=c;
            source.op=c.sourceOp;source.id=c.sourceId;
            if(!samePage(source,displayedPage))listPage(source);
        }
        unsigned row=0;while(row<data.count&&data.items[row].id!=c.id)++row;
        if(row==data.count){message("曲目列表已更新，请重新选择");return;}
        historyQueue=false;offlineQueue=false;trackCount=data.count;std::copy_n(data.items,trackCount,queueTracks);play(row);return;
    }
    if(c.op==Op::Skip) {if(trackCount)play(nextIndex(c.value));return;}
    if(c.op==Op::Toggle) {
        if(!player){if(trackCount)play(trackIndex);return;}
        auto err=data.playback==HOSINO_MEDIA_PAUSED?hosino_media_player_resume(player):hosino_media_player_pause(player);
        if(err!=ESP_OK)message("当前无法切换播放状态");
        return;
    }
    if(c.op==Op::Volume) {
        int value=std::clamp(data.volume+c.value,0,100);
        if(player&&hosino_media_player_set_volume(player,value)==ESP_OK)data.volume=value;
        else message("请先播放音乐");
        return;
    }
    if(c.op==Op::WebCancel){
        if(data.webQr)discardWebScan();
        refreshWebAuthorization();
        return;
    }
    if(c.op==Op::WebForget){forgetWebAuthorization(c.id);return;}
    if(c.op==Op::WebCheck){refreshWebAuthorization();return;}
    if(c.op==Op::WebQr){
        if(!data.official)return;
        if(data.webQr && *key && esp_timer_get_time()<qrExpiresUs)return;
        refreshWebAuthorization();
        if(!data.user || (data.webAuthorization!=WebAuthorization::Missing && data.webAuthorization!=WebAuthorization::Expired))return;
        endQr("");data.webQr=true;webScanUser=data.user;
        beginDirectQr();return;
    }
    if(c.op==Op::Account) {
        if(data.official){
            if(!data.user || !accountCheckedUs || esp_timer_get_time()-accountCheckedUs>=60000000)officialAccount(false);
        }else if(*cookie&&!*key){profileRetries=0;profile();}
        return;
    }
    if(c.op==Op::CheckVerification){
        if(data.needsVerification&&*key){
            if(esp_timer_get_time()>=qrExpiresUs)endQr("二维码已过期，可重新获取");
            else if(esp_timer_get_time()-lastCheckUs>=2500000)pollLogin();
            else if(data.webQr)strlcpy(data.webStatus,"请稍候再查询验证结果",sizeof(data.webStatus));
            else strlcpy(data.authStatus,"请稍候再查询验证结果",sizeof(data.authStatus));
        }
        return;
    }
    if(c.op==Op::Forget) {
        char empty[1]={};
        if(data.official){
            auto j=get("logout",nullptr,stop,4096,nullptr,"",deviceToken);
            if(!j||!root(j).field("authenticated")||root(j).field("authenticated").yes()){
                strlcpy(data.authStatus,"退出官方账号失败，请重试",sizeof(data.authStatus));return;
            }
            discardWebScan();setWebStatus("retry");
        }else if(sessionStore(empty,true)!=ESP_OK){message("移除本机登录失败，请重试");return;}
        cookie[0]=key[0]=qrDevice[0]=0;data.user=0;data.nickname[0]=data.qr[0]=data.authStatus[0]=0;
        if(detailJob)detailJob->cancel.store(true);
        if(downloadJob)downloadJob->cancel.store(true);
        downloadJob.reset();pendingDetails.reset();
        if(downloadObserved)offline::cancel();
        data.downloading=false;data.downloadSong={};data.downloadStatus[0]=0;data.downloadCredit.clear();
        wantDetails=downloadPending=false;data.details.reset();data.detailsId=0;
        accountCheckedUs=0;
        displayedPage={};
        if(pages)for(unsigned i=0;i<CacheSlots;++i)pages[i].expiresUs=0;
        data.hasSession=data.needsVerification=data.confirmedScan=sessionUnsaved=false;nextAuthUs=0;
        data.count=trackCount=0;data.current={};data.position=data.playDurationMs=0;data.playback=HOSINO_MEDIA_IDLE;releasePlayer();return;
    }
    if(c.op==Op::Qr) {
        if(data.webQr){endQr("");data.webQr=false;webScanUser=0;}
        if(*key && esp_timer_get_time()<qrExpiresUs)return;
        endQr("");
        if(data.official){officialAccount(true);return;}
        beginDirectQr();
        return;
    }
    listPage(c);
}
void Session::beginDirectQr() {
    LoginHeaders headers;
    auto j=get("login/qrcode/unikey",nullptr,stop,4096,&headers,"type=1");
    const char *k=str(root(j),"unikey");size_t n=strlen(k);
    if(number(root(j),"code")!=200||!n||n>=sizeof(key)||strspn(k,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-")!=n){
        endQr("获取二维码失败，请重试");return;
    }
    strlcpy(qrDevice,headers.device.c_str(),sizeof(qrDevice));
    strlcpy(key,k,sizeof(key));snprintf(data.qr,sizeof(data.qr),"https://music.163.com/login?codekey=%s",key);
    if(data.webQr)strlcpy(data.webStatus,"请用当前账号扫码，在手机确认网页播放授权",sizeof(data.webStatus));
    else strlcpy(data.authStatus,"用手机网易云音乐扫码",sizeof(data.authStatus));
    nextAuthUs=esp_timer_get_time()+1000000;
    qrExpiresUs=esp_timer_get_time()+180000000;
}
void Session::listPage(const Command &c) {
    displayedPage={};
    const bool personal=c.op==Op::Library || c.op==Op::Daily || c.personal;
    if(personal && data.official && (!data.user || esp_timer_get_time()-accountCheckedUs>=60000000)){
        officialAccount(false);
        if(!data.user){
            data.count=0;data.more=false;
            strlcpy(data.notice,*data.authStatus?data.authStatus:"请先扫码登录",sizeof(data.notice));
            return;
        }
    }
    const auto owner=personal?data.user:0;
    const auto now=esp_timer_get_time();
    CachedPage *victim=nullptr;
    if(pages){
        for(unsigned i=0;i<CacheSlots;++i){
            auto &page=pages[i];
            if(page.expiresUs>now && page.user==owner && samePage(page.request,c)){
                data.count=page.count;data.more=page.more;
                std::copy_n(page.items,page.count,data.items);
                displayedPage=c;
                return;
            }
            if(!victim || page.expiresUs<victim->expiresUs)victim=&page;
        }
    }
    if(!fetchPage(c))return;
    displayedPage=c;
    if(victim) {
        victim->request=c;victim->user=owner;victim->count=data.count;victim->more=data.more;
        std::copy_n(data.items,data.count,victim->items);
        victim->expiresUs=esp_timer_get_time()+120000000;
    }
}
bool Session::fetchPage(const Command &c) {
    auto message=[&](const char *v){strlcpy(data.notice,v,sizeof(data.notice));};
    std::string path;const bool library=c.op==Op::Library;
    data.count=0;data.more=false;
    if(data.official&&(library||c.op==Op::Daily||(c.op==Op::Playlist&&c.personal))){
        path=library?"library":c.op==Op::Daily?"daily":"tracks";
        path+="?page="+std::to_string(c.value);
        if(c.personal)path+="&id="+std::to_string(c.id);
        auto j=get(path,nullptr,stop,32768,nullptr,nullptr,deviceToken,&catalogHttp);
        catalogUsedUs=esp_timer_get_time();
        if(!j || root(j).field("items").type()!=JSMN_ARRAY){message("官方曲库读取失败，请返回重试");return false;}
        auto r=root(j);readItems(data,r.field("items"),library);data.more=r.field("more").yes();
        if(!data.count)message("暂无曲目或歌单");
        return true;
    }
    if(c.op==Op::Search) path="search/get?type=1&limit=12&offset="+std::to_string(c.value*PageSize)+"&s="+encode(c.query);
    else if(library&&data.user) path="user/playlist?uid="+std::to_string(data.user)+"&limit=12&offset="+std::to_string(c.value*PageSize);
    else if(c.op==Op::Daily&&data.user) path="v1/discovery/recommend/songs";
    else if(c.op==Op::Playlist) path="v6/playlist/detail?id="+std::to_string(c.id)+"&n=12&s=0";
    else {message("请先扫码登录");return false;}
    auto j=get(path,cookie,stop,192*1024);
    if(!j||number(root(j),"code")!=200){message("曲库读取失败，请返回重试");return false;}
    auto r=root(j).field("result");
    Node items=c.op==Op::Search?r.field("songs"):library?root(j).field("playlist"):
        c.op==Op::Daily?root(j).field("recommend"):root(j).field("playlist").field("tracks");
    const int offset=c.value*PageSize;
    if(c.op==Op::Playlist) {
        auto ids=root(j).field("playlist").field("trackIds");
        data.more=offset+int(PageSize)<ids.size();
        if(offset>0) {
            std::string list;
            for(int i=offset;i<offset+int(PageSize);++i) {
                auto id=uint64_t(number(ids.at(i),"id"));
                if(!id)break;
                if(!list.empty())list+=",";
                list+=std::to_string(id);
            }
            j.reset();
            if(!list.empty()) j=get("song/detail/?ids=%5B"+list+"%5D",cookie,stop,131072);
            items=root(j).field("songs");
        }
    } else if(c.op==Op::Search) data.more=offset+PageSize<number(r,"songCount");
    else if(library) data.more=root(j).field("more").yes()||number(root(j),"more")==1;
    else data.more=offset+int(PageSize)<items.size();
    readItems(data,items,library,c.op==Op::Daily?offset:0);
    if(!data.count)message("暂无曲目或歌单");
    return items.type()==JSMN_ARRAY;
}
}
