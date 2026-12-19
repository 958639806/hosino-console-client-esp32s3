// SPDX-License-Identifier: Apache-2.0
#include "BiliClient.hpp"
#include "BiliDns.h"
#include "hosino_utf8.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_tls_errors.h"
#include "esp_timer.h"
#include "esp_random.h"
#include "freertos/task.h"
#include "lwip/tcpip.h"
#include "nvs.h"
#include "hosino_bili_config_store.h"
#include "hosino_mjpeg_metadata.h"
#include "hosino_network_policy.h"

namespace esp_brookesia::apps::bili {
namespace {
constexpr size_t ResponseLimit=48*1024;
constexpr size_t DanmakuResponseLimit=7*1024;
constexpr const char *RequestTag="bili_request";
const char *requestRoute(const char *path) {
    struct Route { const char *path; const char *name; };
    static constexpr Route routes[]={
        {"/v1/dm/sessions","dm_sessions"},{"/v1/dm/messages","dm_messages"},
        {"/v1/dm/send","dm_send"},{"/v1/dm/read","dm_read"},
        {"/v1/dm/recall","dm_recall"},{"/v1/dm/settings","dm_settings"},
        {"/v1/feed","feed"},{"/v1/search","search"},{"/v1/video","detail"},
        {"/v1/me","me"},{"/v1/folders","folders"},{"/v1/favorites","favorites"},
        {"/v1/favorite","favorite_write"},{"/v1/auth/qr","qr"},
        {"/v1/auth/logout","logout"},{"/v1/playbacks","playback"},{"/v1/danmaku","danmaku"},
        {"/v1/popular","popular"},{"/v1/dynamics","dynamics"},{"/v1/history","history"},
        {"/v1/ranking","ranking"},
        {"/v1/watch-later","watch_later"},{"/v1/comments","comments"},{"/v1/related","related"},
        {"/v1/comment-replies","comment_replies"},
        {"/v1/author","author"},{"/v1/author-videos","author_videos"},
        {"/v1/hot-search","hot_search"},{"/v1/anime-schedule","anime_schedule"},
        {"/v1/health","health"},{"/v1/offline","offline_create"}
    };
    for(const auto &route:routes) {
        const size_t n=strlen(route.path);
        if(!strncmp(path,route.path,n)&&(!path[n]||path[n]=='?')) return route.name;
    }
    if(!strncmp(path,"/v1/offline/",sizeof("/v1/offline/")-1)) return "offline_job";
    return "other";
}
// HOST_HTTP_BOUNDARY_BEGIN: exercised verbatim with a deterministic HTTP client.
typedef struct RequestIo {
    int status;
    esp_err_t result;
    int64_t declared;
    size_t used;
    bool complete;
    const char *phase;
    unsigned header_waits,body_waits;
} RequestIo;
static bool requestBudget(RequestIo *io,bool (*active)(void *),void *context,int64_t deadline) {
    if(!active(context)) { io->result=ESP_ERR_INVALID_STATE; return false; }
    if(esp_timer_get_time()>=deadline) { io->result=ESP_ERR_TIMEOUT; return false; }
    return true;
}
static void transferResponse(esp_http_client_handle_t http,const char *body,size_t length,
        char *buffer,size_t capacity,int64_t deadline,bool (*active)(void *),void *context,RequestIo *io) {
    size_t sent=0;
    io->phase="open";
    if(!requestBudget(io,active,context,deadline)) return;
    io->result=esp_http_client_open(http,(int)length);
    if(io->result!=ESP_OK) return;
    while(sent<length) {
        io->phase="write";
        if(!requestBudget(io,active,context,deadline)) return;
        const int n=esp_http_client_write(http,body+sent,(int)(length-sent));
        if(n<=0 || (size_t)n>length-sent) { io->result=ESP_FAIL; return; }
        sent+=(size_t)n;
    }
    io->phase="headers";
    for(;;) {
        if(!requestBudget(io,active,context,deadline)) return;
        io->declared=esp_http_client_fetch_headers(http);
        if(io->declared==-ESP_ERR_HTTP_EAGAIN) { ++io->header_waits; continue; }
        if(io->declared<0) { io->result=ESP_FAIL; return; }
        io->status=esp_http_client_get_status_code(http);
        if(io->declared>(int64_t)capacity) { io->result=ESP_ERR_INVALID_SIZE; return; }
        if(io->status<200 || io->status>=600 || (io->status>=300 && io->status<400)) {
            io->result=ESP_FAIL; return;
        }
        break;
    }
    io->phase="body";
    for(;;) {
        if(!requestBudget(io,active,context,deadline)) return;
        if(io->used==capacity) { io->result=ESP_ERR_INVALID_SIZE; return; }
        const size_t left=capacity-io->used;
        const int wanted=(int)(left<2048?left:2048);
        const int n=esp_http_client_read(http,buffer+io->used,wanted);
        if(n==-ESP_ERR_HTTP_EAGAIN) { ++io->body_waits; continue; }
        if(n<0 || n>wanted) { io->result=ESP_FAIL; return; }
        io->used+=(size_t)n;
        /* Do not require another read that can time out after the final bytes.
         * Fetch-headers may cache body bytes: therefore this check belongs AFTER
         * the first body read, never before it. Production capacity/read size
         * cover the HTTP client's <=2048-byte header/body cache. */
        io->complete=esp_http_client_is_complete_data_received(http);
        if(io->complete) {
            if(requestBudget(io,active,context,deadline)) io->result=ESP_OK;
            return;
        }
        if(n==0) { io->result=ESP_FAIL; io->phase="body_truncated"; return; }
    }
}
// HOST_HTTP_BOUNDARY_END
struct RequestTrace : RequestIo {
    const Worker &worker;
    const char *route;
    esp_http_client_method_t method;
    bool cleanup;
    bool json=false,api_ok=false,reused=false;
    unsigned dns_ms=0,http_ms=0;
    int64_t started=esp_timer_get_time(),deadline_us=0;
    RequestTrace(const Worker &w,const char *path,esp_http_client_method_t m,bool c):
        worker(w),route(requestRoute(path)),method(m),cleanup(c) {
        status=0;result=ESP_FAIL;declared=-1;used=0;complete=false;phase="initial";header_waits=body_waits=0;
    }
    ~RequestTrace() {
        const int64_t now=esp_timer_get_time();
        const char *verb=method==HTTP_METHOD_GET?"GET":method==HTTP_METHOD_POST?"POST":method==HTTP_METHOD_DELETE?"DELETE":"OTHER";
        const bool cancelled=!cleanup&&(worker.stop.load()||!worker.foreground.load());
        ESP_LOGI(RequestTag,"API route=%s method=%s phase=%s status=%d result=0x%x declared=%lld used=%u complete=%d json=%d api_ok=%d elapsed_ms=%lld deadline=%d cancel=%d cleanup=%d header_waits=%u body_waits=%u reused=%d dns_ms=%u http_ms=%u",
            route,verb,phase,status,static_cast<unsigned>(result),static_cast<long long>(declared),static_cast<unsigned>(used),
            complete,json,api_ok,static_cast<long long>((now-started)/1000),deadline_us&&now>=deadline_us,cancelled,cleanup,header_waits,body_waits,reused,dns_ms,http_ms);
    }
};
void text(char *to, size_t cap, const char *from) { hs_utf8_copy(to,cap,from?from:"",from?strlen(from):0); }
const char *str(cJSON *object,const char *key) { auto *v=cJSON_GetObjectItemCaseSensitive(object,key); return cJSON_IsString(v)?v->valuestring:""; }
double number(cJSON *object,const char *key) { auto *v=cJSON_GetObjectItemCaseSensitive(object,key); return cJSON_IsNumber(v)&&std::isfinite(v->valuedouble)?v->valuedouble:0; }
bool flag(const cJSON *object,const char *key) { return cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(object,key)); }
void clearQr(Model &m) {
    m.login_id[0]=m.qr_url[0]=m.qr_status[0]=0;
    m.qr_deadline_us=0;
}
void clearAccount(Model &m,AccountState state) {
    m.account=state;
    m.mid=0; m.level=0; m.coins=0;
    m.name[0]=m.vip[0]=m.avatar[0]=0;
    clearQr(m);
}
void readAccount(Model &m,cJSON *data) {
    const auto *logged=cJSON_GetObjectItemCaseSensitive(data,"logged_in");
    if(!cJSON_IsBool(logged)) {
        clearAccount(m,AccountState::Unknown);
        text(m.error,sizeof(m.error),"未能确认登录状态，请刷新");
        return;
    }
    if(cJSON_IsFalse(logged)) {
        clearAccount(m,AccountState::SignedOut);
        return;
    }
    clearQr(m);
    m.account=AccountState::SignedIn;
    m.mid=static_cast<uint64_t>(number(data,"mid"));
    m.level=static_cast<int>(number(data,"level")); m.coins=number(data,"coins");
    text(m.name,sizeof(m.name),str(data,"name")); text(m.vip,sizeof(m.vip),str(data,"vip_label"));
    const auto *avatar=str(data,"avatar");
    text(m.avatar,sizeof(m.avatar),strlen(avatar)<sizeof(m.avatar)?avatar:"");
}
enum class AuthError { Other, CredentialsInvalid, QrMissing, Storage };
AuthError authError(const char *code) {
    if(!strcmp(code,"account_credentials_invalid")) return AuthError::CredentialsInvalid;
    if(!strcmp(code,"qr_not_found")) return AuthError::QrMissing;
    if(!strcmp(code,"account_storage")) return AuthError::Storage;
    return AuthError::Other;
}
// HOST_ERROR_BOUNDARY_BEGIN: actual backend error formatting and safe log codes.
static const char *bridgeErrorField(const cJSON *object,const char *name) {
    const cJSON *item=cJSON_GetObjectItemCaseSensitive(object,name);
    return cJSON_IsString(item)&&item->valuestring?item->valuestring:"";
}
static void formatBridgeError(char *output,size_t capacity,const cJSON *error,const char *fallback) {
    const char *code=bridgeErrorField(error,"code"),*message=bridgeErrorField(error,"message");
    if(cJSON_IsString(error)&&error->valuestring&&error->valuestring[0]) snprintf(output,capacity,"%s",error->valuestring);
    else if(code[0]&&message[0]) snprintf(output,capacity,"%s: %s",code,message);
    else if(message[0]) snprintf(output,capacity,"%s",message);
    else if(code[0]) snprintf(output,capacity,"%s",code);
    else snprintf(output,capacity,"%s",fallback);
}
static const char *bridgeLogCode(const cJSON *error) {
    const char *code=bridgeErrorField(error,"code");
    static const char *known[]={"invalid_request","unauthorized","login_required","playback_busy",
        "playback_stopped","playback_not_found","playback_prepare","cid_mismatch","source_transfer",
        "source_codec_unavailable","source_host_rejected","source_missing","source_drain_timeout",
        "previous_source_drain_timeout","sample_failed","sample_timeout","sample_output_limit",
        "sample_media_errors","sample_incomplete","sample_timestamps","sample_duration",
        "prepare_timeout","bitrate_unattainable","upstream_network","upstream_cooldown","upstream_json",
        "upstream_too_large","transcode_failed","curl_impersonation","wbi_key_invalid",
        "offline_not_found","offline_busy","offline_not_ready","offline_encode"};
    for(size_t i=0;i<sizeof(known)/sizeof(known[0]);++i) if(!strcmp(code,known[i])) return known[i];
    /* Families are fixed literals too: never log an arbitrary server string. */
    if(!strncmp(code,"upstream_http_",14)) return "upstream_http";
    if(!strncmp(code,"upstream_code_",14)) return "upstream_code";
    return "server_error";
}
static int preparationOutcome(const char *status,bool expired) {
    if(!strcmp(status,"ready")) return 1;
    if(!strcmp(status,"error")||!strcmp(status,"failed")) return 2;
    return expired?3:0;
}
static void preparationErrorText(char *output,size_t capacity,const cJSON *error,int outcome) {
    if(outcome==3) snprintf(output,capacity,"等待服务器准备超过75秒，请重试");
    else formatBridgeError(output,capacity,error,"服务器播放准备失败，请重试");
}
// HOST_ERROR_BOUNDARY_END
void networkSnapshot(void *) {
    // Run in the tcpip task: public esp_netif getters then execute directly,
    // without a synchronous IPC wait in either the GUI or control worker.
    auto *netif=esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if(!netif) { ESP_LOGW(RequestTag,"NETDIAG sta_missing=1"); return; }
    esp_netif_ip_info_t ip{};
    esp_netif_dhcp_status_t dhcp=ESP_NETIF_DHCP_STATUS_MAX;
    const esp_err_t ipResult=esp_netif_get_ip_info(netif,&ip);
    const esp_err_t dhcpResult=esp_netif_dhcpc_get_status(netif,&dhcp);
    ESP_LOGW(RequestTag,"NETDIAG sta_up=%d ip_rc=0x%x ip=" IPSTR " gateway=" IPSTR " dhcp_rc=0x%x dhcp=%d",
        esp_netif_is_netif_up(netif),static_cast<unsigned>(ipResult),IP2STR(&ip.ip),IP2STR(&ip.gw),
        static_cast<unsigned>(dhcpResult),static_cast<int>(dhcp));
    const esp_netif_dns_type_t types[]={ESP_NETIF_DNS_MAIN,ESP_NETIF_DNS_BACKUP,ESP_NETIF_DNS_FALLBACK};
    const char *names[]={"main","backup","fallback"};
    for(unsigned i=0;i<3;++i) {
        esp_netif_dns_info_t dns{};
        const esp_err_t result=esp_netif_get_dns_info(netif,types[i],&dns);
        char address[48]="unavailable";
        if(result==ESP_OK) {
            if(dns.ip.type==ESP_IPADDR_TYPE_V4) snprintf(address,sizeof(address),IPSTR,IP2STR(&dns.ip.u_addr.ip4));
            else if(dns.ip.type==ESP_IPADDR_TYPE_V6) snprintf(address,sizeof(address),IPV6STR,IPV62STR(dns.ip.u_addr.ip6));
        }
        ESP_LOGW(RequestTag,"NETDIAG dns_%s rc=0x%x address=%s",names[i],static_cast<unsigned>(result),address);
    }
}
void reportNetworkFailure(esp_err_t tlsError,int tlsCode,int tlsFlags,int status) {
    // Only scalar errors and local interface state enter this diagnostic.
    // Do not pass a request URL, credentials, QR data or Worker lifetime here.
    ESP_LOGW(RequestTag,"request_failed http=%d tls=0x%x tls_code=%d tls_flags=0x%x",
        status,static_cast<unsigned>(tlsError),tlsCode,static_cast<unsigned>(tlsFlags));
    if(tcpip_try_callback(networkSnapshot,nullptr)!=ERR_OK)
        ESP_LOGW(RequestTag,"NETDIAG skipped=queue_unavailable");
}
bool validBase(const char *base) {
    if(!base||strlen(base)>240) return false;
    char normalized[256],probe[320]; text(normalized,sizeof(normalized),base);
    while(strlen(normalized)>8&&normalized[strlen(normalized)-1]=='/') normalized[strlen(normalized)-1]=0;
    snprintf(probe,sizeof(probe),"%s/v1/streams/probe",normalized);
    return hosino_network_url_allowed(probe,normalized);
}
void commit(Worker &w,Model &m) {
    if(xSemaphoreTake(w.mutex,portMAX_DELAY)==pdTRUE) { ++m.revision; w.model=m; xSemaphoreGive(w.mutex); }
}
int64_t statCount(cJSON *item,const char *key) {
    const auto *field=cJSON_GetObjectItemCaseSensitive(item,key);
    if(!cJSON_IsNumber(field))return -1;
    const double n=field->valuedouble;
    return n>=0&&n<=9007199254740991.0&&n==std::floor(n)?static_cast<int64_t>(n):-1;
}
template<size_t N>
void readPicture(char (&dest)[N],cJSON *item,const char *key="avatar") {
    const char *value=str(item,key);
    text(dest,N,strlen(value)<N?value:"");
}
void readVideo(Video &v,cJSON *data) {
    v.views=statCount(data,"view_count"); v.danmaku=statCount(data,"danmaku_count");
    text(v.bvid,sizeof(v.bvid),str(data,"bvid")); text(v.title,sizeof(v.title),str(data,"title"));
    const char *cover=str(data,"cover");
    // Never turn a truncated remote URL into a different resource. Invalid or
    // absent covers remain placeholders without rejecting the actual video.
    text(v.cover,sizeof(v.cover),strlen(cover)<sizeof(v.cover)?cover:"");
    text(v.author,sizeof(v.author),str(data,"author")); v.cid=static_cast<uint64_t>(number(data,"cid")); v.duration=number(data,"duration");
    v.author_mid=static_cast<uint64_t>(number(data,"author_mid"));
    v.resume_seconds=std::clamp(number(data,"resume_seconds"),0.0,86400.0);
}
bool validCommentId(const char *id) {
    const size_t length=strnlen(id,21);
    return length>0&&length<21&&id[0]!='0'&&strspn(id,"0123456789")==length;
}
const char *interactionName(Interaction action) {
    switch(action) {
        case Interaction::Like: case Interaction::Unlike: return "like";
        case Interaction::Coin: return "coin";
        case Interaction::Triple: return "triple";
        case Interaction::Follow: case Interaction::Unfollow: return "follow";
        case Interaction::DynamicLike: case Interaction::DynamicUnlike: return "dynamic_like";
        case Interaction::DynamicPost: return "dynamic_post";
        case Interaction::DynamicRepost: return "dynamic_repost";
        default: return "";
    }
}
// Versioned key: commit all four values together. The board stores the six
// fixed-width bytes in native little-endian order.
constexpr char VodNamespace[]="bili_watch", VodKey[]="vod_v1";
struct VodStoreRequest {
    VodSettings settings;
    bool save, success;
    SemaphoreHandle_t done;
};
void vodStoreTask(void *argument) {
    auto &request=*static_cast<VodStoreRequest *>(argument);
    // Copy from the waiting control task before entering NVS. The flash
    // operation and its complete input/output blob use this internal stack.
    VodSettings record=request.settings;
    const bool save=request.save;
    nvs_handle_t handle;
    auto result=nvs_open(VodNamespace,save?NVS_READWRITE:NVS_READONLY,&handle);
    if(result==ESP_OK) {
        if(save) {
            result=nvs_set_blob(handle,VodKey,&record,sizeof(record));
            if(result==ESP_OK) result=nvs_commit(handle);
        } else {
            size_t size=sizeof(record);
            result=nvs_get_blob(handle,VodKey,&record,&size);
            if(result==ESP_OK&&(size!=sizeof(record)||!record.valid())) result=ESP_ERR_INVALID_RESPONSE;
        }
        nvs_close(handle);
    }
    if(!save&&result==ESP_OK) request.settings=record;
    request.success=result==ESP_OK;
    const auto done=request.done;
    xSemaphoreGive(done);
    vTaskDeleteWithCaps(nullptr); // The caller now owns the request and its semaphore.
}
bool accessVodStore(bool save,VodSettings &settings) {
    VodStoreRequest request{settings,save,false,xSemaphoreCreateBinary()};
    if(!request.done) return false;
    if(xTaskCreateWithCaps(vodStoreTask,"bili_vod_nvs",4096,&request,2,nullptr,MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT)==pdPASS) {
        xSemaphoreTake(request.done,portMAX_DELAY);
        if(request.success&&!save) settings=request.settings;
    }
    vSemaphoreDelete(request.done);
    return request.success;
}
void loadVodSettings(Model &m) { (void)accessVodStore(false,m.vod); }
bool saveVodSettings(VodSettings settings) { return accessVodStore(true,settings); }
void loadConfig(Worker &w,Model &m) {
    loadVodSettings(m);
    bili_provision_config_t config{};
    if(hosino_bili_config_load(&config)==ESP_OK) { text(m.base,sizeof(m.base),config.base);text(w.token,sizeof(w.token),config.token); }
    bili_provision_clear(&config,sizeof(config));
    m.token_present=w.token[0]; m.configured=validBase(m.base)&&hosino_network_token_valid(w.token); m.ready=true;
}
bool saveConfig(Worker &w,Model &m,const Command &cmd) {
    if(!validBase(cmd.text)) { text(m.error,sizeof(m.error),"地址须为HTTPS，不能包含用户信息、查询串或重定向地址"); return false; }
    const char *token=cmd.token[0]?cmd.token:w.token;
    if(strlen(token)<24||strlen(token)>192) { text(m.error,sizeof(m.error),"设备令牌须为24至192字符；不是B站密码"); return false; }
    for(const unsigned char *p=reinterpret_cast<const unsigned char *>(token);*p;++p)
        if(*p<33||*p>126) { text(m.error,sizeof(m.error),"设备令牌须为无空格的ASCII字符"); return false; }
    char base[256]; text(base,sizeof(base),cmd.text);
    while(strlen(base)>8&&base[strlen(base)-1]=='/') base[strlen(base)-1]=0;
    bili_provision_config_t config{};text(config.base,sizeof(config.base),base);text(config.token,sizeof(config.token),token);
    const esp_err_t result=hosino_bili_config_save(&config);bili_provision_clear(&config,sizeof(config));
    if(result!=ESP_OK) { text(m.error,sizeof(m.error),"保存连接设置失败，请重试"); return false; }
    if(strcmp(m.base,base)||strcmp(w.token,token)) clearAccount(m,AccountState::Unknown);
    text(m.base,sizeof(m.base),base);
    if(cmd.token[0]) text(w.token,sizeof(w.token),cmd.token);
    m.token_present=true; m.configured=true;
    return true;
}
void encode(const char *input,char *output,size_t cap) {
    static const char hex[]="0123456789ABCDEF"; size_t n=0;
    for(const unsigned char *p=reinterpret_cast<const unsigned char *>(input);*p&&n+4<cap;++p) {
        if((*p>='a'&&*p<='z')||(*p>='A'&&*p<='Z')||(*p>='0'&&*p<='9')||strchr("-._~",*p)) output[n++]=*p;
        else { output[n++]='%'; output[n++]=hex[*p>>4]; output[n++]=hex[*p&15]; }
    }
    output[n]=0;
}
struct RequestActivity { const Worker *worker; bool cleanup; };
bool requestActive(void *context) {
    const auto &activity=*static_cast<RequestActivity *>(context);
    return activity.cleanup||(!activity.worker->stop.load()&&activity.worker->foreground.load());
}
cJSON *request(Worker &w,Model &m,const char *path,esp_http_client_method_t method=HTTP_METHOD_GET,
        const char *body=nullptr,bool cleanup=false,size_t capacity=ResponseLimit,int timeoutSeconds=12,
        int *httpStatus=nullptr,bool *retryable=nullptr,AuthError *accountError=nullptr) {
    if(accountError) *accountError=AuthError::Other;
    if(retryable) *retryable=false;
    RequestTrace trace(w,path,method,cleanup);
    RequestActivity activity{&w,cleanup};
    const auto active=[&](){return requestActive(&activity);};
    if(!active()) return nullptr;
    if(!m.configured) { trace.result=ESP_ERR_INVALID_STATE; text(m.error,sizeof(m.error),"请先配置HTTPS桥接地址和设备令牌"); return nullptr; }
    char url[1400],auth[288];
    if(snprintf(url,sizeof(url),"%s%s",m.base,path)>=static_cast<int>(sizeof(url))) { trace.result=ESP_ERR_INVALID_SIZE; text(m.error,sizeof(m.error),"请求路径过长"); return nullptr; }
    snprintf(auth,sizeof(auth),"Bearer %s",w.token);
    esp_http_client_config_t cfg{};
    cfg.url=url; cfg.method=method; cfg.timeout_ms=1800; cfg.buffer_size=2048; cfg.buffer_size_tx=1024;
    cfg.crt_bundle_attach=esp_crt_bundle_attach; cfg.disable_auto_redirect=true;
    const bool keep=method==HTTP_METHOD_GET&&!body&&!cleanup&&!w.media_active&&!w.offline_active.load();
    // Start a VOD on the just-used, authenticated same-origin GET socket.
    // It is consumed exactly once, never pooled for a future GET or media.
    const bool create=method==HTTP_METHOD_POST&&body&&*body&&!cleanup&&!w.media_active&&
        (!strcmp(path,"/v1/playbacks")||!strcmp(path,"/v1/playbacks?wait_ready=1"));
    if((!keep&&!create)||esp_timer_get_time()>=w.browse_http_until) w.closeBrowseHttp();
    auto *buffer=static_cast<char *>(heap_caps_malloc(capacity+1,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
    if(!buffer) { trace.result=ESP_ERR_NO_MEM; text(m.error,sizeof(m.error),"响应缓冲区不足"); return nullptr; }
    const int64_t deadline=esp_timer_get_time()+(cleanup?4:timeoutSeconds)*1000000LL;
    trace.deadline_us=deadline;
    const size_t length=body?strlen(body):0;
    bool attemptedHttp=false;
    // Once a session create is sent, collect its ID even if the app closes.
    // The worker can then DELETE that exact session during teardown.
    int tlsCode=0,tlsFlags=0;
    esp_err_t tlsError=ESP_OK;
    for(;;) {
        auto http=w.browse_http;
        const bool reused=http!=nullptr;
        if(reused) {
            if(esp_http_client_set_url(http,url)!=ESP_OK) { w.closeBrowseHttp();continue; }
            if(create&&(esp_http_client_set_method(http,method)!=ESP_OK||
                       esp_http_client_set_header(http,"Content-Type","application/json")!=ESP_OK)) {
                w.closeBrowseHttp();continue;
            }
            trace.reused=true;
        } else {
            trace.phase="dns";
            const auto lookup=esp_timer_get_time();
            trace.result=bili_dns_prepare(m.base,deadline,requestActive,&activity);
            trace.dns_ms+=(esp_timer_get_time()-lookup)/1000;
            if(trace.result!=ESP_OK){tlsError=trace.result;break;}
            http=esp_http_client_init(&cfg);
            if(!http){trace.result=ESP_ERR_NO_MEM;break;}
            if(esp_http_client_set_header(http,"Authorization",auth)!=ESP_OK ||
               esp_http_client_set_header(http,"Accept","application/json")!=ESP_OK ||
               esp_http_client_set_header(http,"Accept-Encoding","identity")!=ESP_OK ||
               (body && esp_http_client_set_header(http,"Content-Type","application/json")!=ESP_OK)) {
                esp_http_client_cleanup(http);trace.result=ESP_ERR_NO_MEM;break;
            }
        }
        if(create&&active()) activity.cleanup=true;
        attemptedHttp=true;
        const auto start=esp_timer_get_time();
        transferResponse(http,body,length,buffer,capacity,deadline,requestActive,&activity,&trace);
        trace.http_ms+=(esp_timer_get_time()-start)/1000;
        tlsError=esp_http_client_get_and_clear_last_tls_error(http,&tlsCode,&tlsFlags);
        if(keep&&trace.result==ESP_OK&&trace.complete&&trace.status>=200&&trace.status<300&&active()) {
            w.browse_http=http;w.browse_http_until=esp_timer_get_time()+15000000;
            break;
        }
        esp_http_client_cleanup(http);w.browse_http=nullptr;w.browse_http_until=0;
        // No VOD body was sent if opening the socket itself failed. After
        // even one write attempt, never replay a create, including on timeout.
        const bool canRetry=keep||(create&&!strcmp(trace.phase,"open")&&trace.result!=ESP_OK&&
                                  w.foreground.load()&&!w.stop.load());
        if(!canRetry||!reused||trace.status||trace.used||tlsFlags||!active()||esp_timer_get_time()>=deadline) break;
        activity.cleanup=cleanup;
        trace.declared=-1;trace.complete=false;attemptedHttp=false;
    }
    const size_t used=trace.used;
    const int status=trace.status;
    if(httpStatus) *httpStatus=status;
    if(retryable) *retryable=status==408||status==429||(status>=500&&status<600);
    memset(auth,0,sizeof(auth)); buffer[used]=0;
    cJSON *root=nullptr;
    if(trace.result==ESP_OK&&trace.complete&&active()) { trace.phase="json"; root=cJSON_ParseWithLength(buffer,used); }
    trace.json=root!=nullptr;
    heap_caps_free(buffer);
    if(!root) {
        if(retryable&&(status==0||(status>=200&&status<300))&&trace.result!=ESP_ERR_INVALID_SIZE&&!tlsFlags)
            *retryable=active();
        if(!w.stop.load()&&w.foreground.load()) {
            if(trace.result==ESP_ERR_NO_MEM)
                text(m.error,sizeof(m.error),"网络内存不足，请先关闭其他应用");
            else if(tlsError==ESP_ERR_ESP_TLS_CANNOT_RESOLVE_HOSTNAME)
                text(m.error,sizeof(m.error),"域名解析失败，请检查网络或稍后重试");
            else if(!attemptedHttp&&trace.result==ESP_ERR_INVALID_STATE)
                text(m.error,sizeof(m.error),"网络尚未就绪或DNS解析仍在进行，请稍后刷新");
            else if(!attemptedHttp&&trace.result==ESP_ERR_TIMEOUT)
                text(m.error,sizeof(m.error),"域名解析等待超时，请稍后重试");
            else snprintf(m.error,sizeof(m.error),"网络请求失败 HTTP %d（检查Wi-Fi、证书、令牌和服务端）",status);
            if(!cleanup) reportNetworkFailure(tlsError,tlsCode,tlsFlags,status);
        }
        return nullptr;
    }
    trace.api_ok=flag(root,"ok");
    if(!trace.api_ok) {
        trace.phase="api_error";
        auto *error=cJSON_GetObjectItemCaseSensitive(root,"error");
        if(status==401||status==403||authError(bridgeErrorField(error,"code"))==AuthError::CredentialsInvalid) w.browse.clear();
        if(accountError) *accountError=authError(bridgeErrorField(error,"code"));
        formatBridgeError(m.error,sizeof(m.error),error,"服务端拒绝请求");
        ESP_LOGW(RequestTag,"API_ERROR route=%s code=%s",trace.route,bridgeLogCode(error));
        cJSON_Delete(root); return nullptr;
    }
    if(status<200||status>=300) { snprintf(m.error,sizeof(m.error),"服务端返回HTTP %d",status); cJSON_Delete(root); return nullptr; }
    trace.phase="done";
    return root;
}
void fetchAccount(Worker &w,Model &m) {
    AuthError error=AuthError::Other;
    cJSON *root=request(w,m,"/v1/me",HTTP_METHOD_GET,nullptr,false,8192,12,nullptr,nullptr,&error);
    if(root) {
        readAccount(m,cJSON_GetObjectItemCaseSensitive(root,"data"));
        cJSON_Delete(root);
    } else clearAccount(m,error==AuthError::CredentialsInvalid?AccountState::Reauthorize:AccountState::Unknown);
    const char *state="unknown";
    if(m.account==AccountState::SignedIn) state="signed_in";
    if(m.account==AccountState::SignedOut) state="signed_out";
    if(m.account==AccountState::Reauthorize) state="reauthorize";
    ESP_LOGI(RequestTag,"PROFILE state=%s",state);
}
void checkExpiredQr(Worker &w,Model &m) {
    // The successful poll response may have been lost after the phone confirmed.
    m.error[0]=0;
    fetchAccount(w,m);
    if(m.account!=AccountState::SignedIn) text(m.qr_status,sizeof(m.qr_status),"expired");
}
bool bridgeSupportsNativeAspect(Worker &w,Model &m) {
    if(w.native_aspect_known) return w.native_aspect_supported;
    char savedError[sizeof(m.error)];
    text(savedError,sizeof(savedError),m.error);
    cJSON *root=request(w,m,"/v1/health",HTTP_METHOD_GET,nullptr,false,4096,5);
    text(m.error,sizeof(m.error),savedError);
    if(root) {
        const cJSON *data=cJSON_GetObjectItemCaseSensitive(root,"data");
        const cJSON *capabilities=cJSON_GetObjectItemCaseSensitive(data,"capabilities");
        w.native_aspect_supported=cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(capabilities,"native_video_aspect"));
        w.vod_fast_control=flag(capabilities,"vod_fast_control");
        m.vod_support=cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(capabilities,"vod_stream_options"))?
            VodSupport::Available:VodSupport::Legacy;
        m.offline_support=cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(capabilities,"offline_stream_options"))?
            VodSupport::Available:VodSupport::Legacy;
        m.comment_publish=cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(capabilities,"comment_publish"));
        m.dm_recall=flag(capabilities,"dm_recall");
        m.dm_settings=flag(capabilities,"dm_settings");
        m.watch_extras=cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(capabilities,"watch_extras"));
        m.live_playback=cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(capabilities,"live_playback"));
        const auto *supported=cJSON_GetObjectItemCaseSensitive(capabilities,"video_interactions");
        m.interactions=0;
        if(cJSON_IsArray(supported)) for(unsigned action=0;action<static_cast<unsigned>(Interaction::Count);++action) {
            const cJSON *item;
            cJSON_ArrayForEach(item,supported) {
                if(cJSON_IsString(item)&&!strcmp(item->valuestring,interactionName(static_cast<Interaction>(action))))
                    m.interactions|=interactionBit(static_cast<Interaction>(action));
            }
        }
        w.native_aspect_known=true;
        cJSON_Delete(root);
    }
    return w.native_aspect_supported;
}
void stopMedia(Worker &w,Model &m,bool deleteSession=true) {
    w.vod_pause_until=0;
    w.frames.store(false);
    if(w.media_active&&w.hooks.stop) {
        const esp_err_t e=w.hooks.stop(w.hooks.context);
        if(e!=ESP_OK) { text(m.error,sizeof(m.error),"播放器尚未完成停止，请等待后重试"); return; }
    }
    w.media_active=false; m.playing=false; m.paused=false;
    if(deleteSession&&m.session_id[0]) {
        char path[192]; snprintf(path,sizeof(path),"/v1/%s?session_id=%s",
            m.media_source==MediaSource::Live?"live-playbacks":"playbacks",m.session_id);
        cJSON *root=request(w,m,path,HTTP_METHOD_DELETE,nullptr,true); cJSON_Delete(root);
    }
    if(deleteSession) m.session_id[0]=0;
    m.media_state=HOSINO_MEDIA_STOPPED;
}
void releasePausedVod(Worker &w,Model &m) {
    stopMedia(w,m);
    m.playing=false; m.paused=!w.media_active;
    m.media_state=w.media_active?HOSINO_MEDIA_ERROR:HOSINO_MEDIA_PAUSED;
}
constexpr uint32_t MaxDanmakuTimeMs=24U*60U*60U*1000U;
bool uintField(const cJSON *object,const char *key,uint32_t &value,uint32_t limit) {
    const cJSON *field=cJSON_GetObjectItemCaseSensitive(object,key);
    if(!cJSON_IsNumber(field)) return false;
    const double n=field->valuedouble;
    if(!std::isfinite(n)||n<0||n>limit||std::floor(n)!=n) return false;
    value=static_cast<uint32_t>(n);
    return true;
}
bool readDanmaku(const cJSON *root,DanmakuBatch &batch) {
    const cJSON *data=cJSON_GetObjectItemCaseSensitive(root,"data");
    const cJSON *items=cJSON_GetObjectItemCaseSensitive(data,"items");
    if(!cJSON_IsArray(items)||cJSON_GetArraySize(items)>static_cast<int>(MaxDanmakuItems)||
       !uintField(data,"start_ms",batch.start_ms,0)||
       !uintField(data,"end_ms",batch.end_ms,MaxDanmakuTimeMs+1)) return false;
    const cJSON *item;
    cJSON_ArrayForEach(item,items) {
        uint32_t at=0;
        const cJSON *entry=cJSON_GetObjectItemCaseSensitive(item,"text");
        if(!cJSON_IsString(entry)||!entry->valuestring||!entry->valuestring[0]||
           strlen(entry->valuestring)>MaxDanmakuTextBytes||
           !uintField(item,"time_ms",at,MaxDanmakuTimeMs)||at>=batch.end_ms||
           (batch.count&&at<batch.items[batch.count-1].time_ms)) return false;
        auto &target=batch.items[batch.count++];
        target.time_ms=at;
        text(target.text,sizeof(target.text),entry->valuestring);
    }
    return true;
}
void publishDanmaku(Worker &w,std::shared_ptr<const DanmakuBatch> batch) {
    if(xSemaphoreTake(w.mutex,portMAX_DELAY)==pdTRUE) {
        w.danmaku.swap(batch);
        xSemaphoreGive(w.mutex);
    }
}
bool useCachedDanmaku(Worker &w,Model &m) {
    // The worker is the sole writer. GUI copies take the same mutex as publication.
    if(!w.danmaku||w.danmaku->cid!=m.selected.cid) return false;
    m.danmaku_status=w.danmaku->count?DanmakuStatus::Ready:DanmakuStatus::Empty;
    return true;
}
void loadDanmaku(Worker &w,Model &m,bool retry=false) {
    if(!m.danmaku_enabled||w.media_active||useCachedDanmaku(w,m)) return;
    if(!m.selected.cid||(!retry&&w.danmaku_attempted_cid==m.selected.cid)) {
        m.danmaku_status=DanmakuStatus::Unavailable;
        return;
    }
    w.danmaku_attempted_cid=m.selected.cid;
    publishDanmaku(w,{});
    m.danmaku_status=DanmakuStatus::Loading;
    commit(w,m);
    char path[96],savedError[sizeof(m.error)];
    text(savedError,sizeof(savedError),m.error);
    snprintf(path,sizeof(path),"/v1/danmaku?cid=%llu",static_cast<unsigned long long>(m.selected.cid));
    cJSON *root=request(w,m,path,HTTP_METHOD_GET,nullptr,false,DanmakuResponseLimit,5);
    text(m.error,sizeof(m.error),savedError);
    m.danmaku_status=DanmakuStatus::Unavailable;
    if(root) {
        void *memory=heap_caps_malloc(sizeof(DanmakuBatch),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
        if(memory) {
            auto batch=std::shared_ptr<DanmakuBatch>(new(memory) DanmakuBatch,[](DanmakuBatch *p){heap_caps_free(p);});
            batch->cid=m.selected.cid;
            if(readDanmaku(root,*batch)) {
                m.danmaku_status=batch->count?DanmakuStatus::Ready:DanmakuStatus::Empty;
                publishDanmaku(w,std::move(batch));
            }
        }
        cJSON_Delete(root);
    }
    ESP_LOGI(RequestTag,"DANMAKU status=%s count=%u",
        m.danmaku_status==DanmakuStatus::Ready?"ready":m.danmaku_status==DanmakuStatus::Empty?"empty":"unavailable",
        w.danmaku?w.danmaku->count:0U);
}
// HOST_PREPARE_DIAGNOSTICS_BEGIN
static int prepareNumber(const cJSON *object,const char *key) {
    const cJSON *item=cJSON_GetObjectItemCaseSensitive(object,key);
    return cJSON_IsNumber(item)&&item->valuedouble>=0&&item->valuedouble<=1000000 ? (int)item->valuedouble:-1;
}
static bool playbackIdentityMatches(const char *requested,const char *selected) {
    return requested&&selected&&requested[0]&&!strcmp(requested,selected);
}
static void logPreparation(const cJSON *data,const char *status,int profile,int requested) {
    const cJSON *diagnostics=cJSON_GetObjectItemCaseSensitive(data,"diagnostics");
    const cJSON *attempts=cJSON_GetObjectItemCaseSensitive(diagnostics,"sample_attempts");
    const int count=cJSON_IsArray(attempts)?cJSON_GetArraySize(attempts):0;
    const cJSON *last=count>0&&count<=8?cJSON_GetArrayItem(attempts,count-1):nullptr;
    ESP_LOGI(RequestTag,"PREPARE_PROFILE status=%s profile=%s requested_kbps=%d target_kbps=%d sample_kbps=%d quality=%d attempts=%d last_quality=%d",
        status,profile?"clear":"standard",requested,prepareNumber(data,"target_video_kbps"),prepareNumber(data,"sample_video_kbps"),
        prepareNumber(data,"selected_quality"),count<=8?count:-1,prepareNumber(last,"quality"));
}
// HOST_PREPARE_DIAGNOSTICS_END
enum class LocalSeekStage { Idle, Waiting, Running };
struct LocalSeek {
    LocalSeekStage stage=LocalSeekStage::Idle;
    double position=0;
    uint32_t serial=0;
    int64_t deadline=0;
};
struct Pending {
    char stream_path[512]{}, offline_bvid[16]{};
    bool active=false, native_aspect=false, vod_options=false;
    VodSettings vod{};
    int64_t next=0,deadline=0;
    LocalSeek local;
};
void playbackError(Worker &w,Model &m) {
    char reason[sizeof(m.error)];
    text(reason,sizeof(reason),m.error[0]?m.error:"播放失败，请重试");
    stopMedia(w,m);
    text(m.error,sizeof(m.error),reason);
    m.playing=false; m.paused=false; m.media_state=HOSINO_MEDIA_ERROR;
}
void startMedia(Worker &w,Model &m,Pending &pending,const cJSON *ready) {
    if(!w.hooks.open||!w.hooks.stop||!w.hooks.snapshot) { text(m.error,sizeof(m.error),"播放器适配器尚未安装"); playbackError(w,m); return; }
    if(pending.stream_path[0]!='/'||pending.stream_path[1]=='/'||strpbrk(pending.stream_path,"?#\\\r\n")||strstr(pending.stream_path,"..")) {
        text(m.error,sizeof(m.error),"服务端返回了不安全的播放路径"); playbackError(w,m); return;
    }
    char url[800];
    if(snprintf(url,sizeof(url),"%s%s",m.base,pending.stream_path)>=static_cast<int>(sizeof(url))) {
        text(m.error,sizeof(m.error),"播放地址过长"); playbackError(w,m); return;
    }
    const bool vod=m.media_source==MediaSource::Video;
    const bool clear=vod&&pending.vod.profile;
    uint32_t fps=clear?15:20, audioRate=22050;
    if(vod&&pending.vod_options) {
        uint32_t audioKbps=0;
        if(!uintField(ready,"effective_video_fps",fps,30)||fps!=pending.vod.frame_rate||
           !uintField(ready,"audio_kbps",audioKbps,706)||audioKbps!=pending.vod.audio_kbps||
           !uintField(ready,"audio_sample_rate",audioRate,44100)||audioRate!=pending.vod.audioSampleRate()) {
            text(m.error,sizeof(m.error),"服务端返回的帧率或音频参数与点播设置不符");
            playbackError(w,m); return;
        }
    }
    uint16_t width=clear?480:320, height=clear?270:180;
    if(pending.native_aspect) {
        uint32_t w32=0,h32=0;
        if(!uintField(ready,"video_width",w32,width)||!uintField(ready,"video_height",h32,width)||
           std::min(w32,h32)>height||
           !hosino_mjpeg_profile_valid(static_cast<uint16_t>(w32),static_cast<uint16_t>(h32),fps)) {
            text(m.error,sizeof(m.error),"服务端返回了无效的视频尺寸");
            playbackError(w,m); return;
        }
        width=static_cast<uint16_t>(w32);
        height=static_cast<uint16_t>(h32);
    }
    ESP_LOGI(RequestTag,"STREAM_GEOMETRY native=%d width=%u height=%u fps=%u audio_hz=%u",pending.native_aspect,width,height,(unsigned)fps,(unsigned)audioRate);
    BiliPlaybackRequest r{url,m.base,w.token,m.session_id,m.source_start,m.duration,width,height,static_cast<uint16_t>(fps),audioRate,vod};
    w.closeBrowseHttp();
    w.frames.store(true); w.media_active=true;
    const esp_err_t error=w.hooks.open(w.hooks.context,r,Worker::frame,&w);
    if(error!=ESP_OK) {
        snprintf(m.error,sizeof(m.error),"打开媒体失败：%s",esp_err_to_name(error)); playbackError(w,m); return;
    }
    if(w.hooks.volume) (void)w.hooks.volume(w.hooks.context,m.volume);
    w.media_active=true; m.playing=true; m.paused=false; m.media_state=HOSINO_MEDIA_PLAYING;
}
void beginPlayback(Worker &w,Model &m,Pending &pending,double position) {
    // The bridge can replace this exact VOD session in the create request.
    // Keep its ID until the server acknowledges the new one so failure or exit
    // can still clean up the old session.
    const bool replace=w.vod_fast_control&&m.media_source==MediaSource::Video&&strlen(m.session_id)==24&&
        strspn(m.session_id,"0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ-_")==24;
    pending.active=false; pending.local={}; stopMedia(w,m,!replace);
    if(w.stop.load()||!w.foreground.load()) return;
    if(w.media_active) { m.media_state=HOSINO_MEDIA_ERROR; return; }
    m.media_source=MediaSource::Video; m.live_room=0;
    m.position=m.source_start=position;
    m.media_state=HOSINO_MEDIA_OPENING; m.error[0]=0;
    if(!m.selected.bvid[0]||!m.selected.cid) { text(m.error,sizeof(m.error),"请先选择一个视频及分P"); playbackError(w,m); return; }
    commit(w,m);
    pending.native_aspect=bridgeSupportsNativeAspect(w,m);
    if(w.stop.load()||!w.foreground.load()) return;
    pending.vod=m.vod;
    pending.vod_options=m.vod_support==VodSupport::Available;
    char body[416],streamOptions[64]{},replacement[64]{};
    if(replace) snprintf(replacement,sizeof(replacement),",\"replace_session\":\"%.24s\"",m.session_id);
    if(pending.vod_options)
        snprintf(streamOptions,sizeof(streamOptions),",\"frame_rate\":%d,\"audio_kbps\":%d",m.vod.frame_rate,m.vod.audio_kbps);
    snprintf(body,sizeof(body),"{\"bvid\":\"%s\",\"cid\":%llu,\"profile\":\"%s\",\"video_kbps\":%d,\"position_seconds\":%.3f%s%s%s}",
        m.selected.bvid,static_cast<unsigned long long>(m.selected.cid),m.vod.profile?"clear":"standard",m.vod.video_kbps,std::max(0.0,position),
        pending.native_aspect?",\"native_aspect\":true":"",streamOptions,replacement);
    const bool fetchDanmaku=m.danmaku_enabled&&(!w.danmaku||w.danmaku->cid!=m.selected.cid)&&w.danmaku_attempted_cid!=m.selected.cid;
    cJSON *root=request(w,m,w.vod_fast_control&&!fetchDanmaku?"/v1/playbacks?wait_ready=1":"/v1/playbacks",HTTP_METHOD_POST,body);
    if(!root) { playbackError(w,m); return; }
    auto *data=cJSON_GetObjectItemCaseSensitive(root,"data");
    text(m.session_id,sizeof(m.session_id),str(data,"session_id"));
    text(pending.stream_path,sizeof(pending.stream_path),str(data,"stream_path"));
    const auto *start=cJSON_GetObjectItemCaseSensitive(data,"position_seconds");
    if(cJSON_IsNumber(start)&&std::isfinite(start->valuedouble)&&start->valuedouble>=0) m.position=m.source_start=start->valuedouble;
    const double duration=number(data,"duration");
    if(std::isfinite(duration)&&duration>0) m.duration=duration;
    const int outcome=preparationOutcome(str(data,"status"),false);
    if(m.session_id[0]&&pending.stream_path[0]&&outcome!=2) loadDanmaku(w,m);
    if(w.stop.load()||!w.foreground.load()) { cJSON_Delete(root); return; }
    if(!m.session_id[0]||!pending.stream_path[0]) { text(m.error,sizeof(m.error),"播放会话响应不完整"); playbackError(w,m); }
    else if(outcome==1) {logPreparation(data,"ready",m.vod.profile,m.vod.video_kbps);startMedia(w,m,pending,data);}
    else if(outcome==2) {
        logPreparation(data,"error",m.vod.profile,m.vod.video_kbps);
        auto *error=cJSON_GetObjectItemCaseSensitive(data,"error");
        preparationErrorText(m.error,sizeof(m.error),error,2); playbackError(w,m);
        ESP_LOGW(RequestTag,"PREPARE status=error code=%s",bridgeLogCode(error));
    }
    else { pending.active=true; pending.next=esp_timer_get_time()+(w.vod_fast_control?0:500000); pending.deadline=esp_timer_get_time()+75*1000000LL; m.media_state=HOSINO_MEDIA_OPENING; }
    cJSON_Delete(root);
}
void pollPlayback(Worker &w,Model &m,Pending &pending) {
    constexpr int64_t Second=1000000;
    const auto now=esp_timer_get_time();
    if(now>=pending.deadline) {
        pending.active=false;
        preparationErrorText(m.error,sizeof(m.error),nullptr,3);
        playbackError(w,m);
        return;
    }
    const int budget=static_cast<int>((pending.deadline-now)/Second);
    if(!budget) { pending.next=pending.deadline; return; }
    pending.next=now+Second;
    char path[192]; snprintf(path,sizeof(path),"/v1/playbacks?session_id=%s%s",m.session_id,w.vod_fast_control?"&wait_ready=1":"");
    bool retryable=false;
    AuthError auth=AuthError::Other;
    cJSON *root=request(w,m,path,HTTP_METHOD_GET,nullptr,false,ResponseLimit,std::min(12,budget),nullptr,&retryable,&auth);
    if(!root) {
        if(w.stop.load()||!w.foreground.load()) { pending.active=false; return; }
        if(retryable && auth!=AuthError::CredentialsInvalid) {
            // The session already exists. Only retry its read-only status check.
            m.error[0]=0;
            pending.next=std::min<int64_t>(pending.deadline,esp_timer_get_time()+Second);
            return;
        }
        pending.active=false;
        playbackError(w,m);
        return;
    }
    auto *data=cJSON_GetObjectItemCaseSensitive(root,"data");
    const char *status=str(data,"status");
    const int outcome=preparationOutcome(status,esp_timer_get_time()>=pending.deadline);
    if(outcome==1) { pending.active=false;logPreparation(data,"ready",m.vod.profile,m.vod.video_kbps);startMedia(w,m,pending,data); }
    else if(outcome==2||outcome==3) {
        logPreparation(data,outcome==3?"client_deadline":"error",m.vod.profile,m.vod.video_kbps);
        pending.active=false;
        auto *error=cJSON_GetObjectItemCaseSensitive(data,"error");
        preparationErrorText(m.error,sizeof(m.error),error,outcome);
        ESP_LOGW(RequestTag,"PREPARE status=%s code=%s",outcome==3?"client_deadline":!strcmp(status,"failed")?"failed":"error",
            outcome==3?"client_prepare_deadline":bridgeLogCode(error));
        playbackError(w,m);
    }
    cJSON_Delete(root);
}
void beginLive(Worker &w,Model &m,Pending &pending,const char *reference) {
    if(!m.live_playback||!validCommentId(reference)||m.extra_kind!=ExtraKind::LiveRoom||
       strcmp(reference,m.extra_ref)||!m.extra_count||!m.extra_items[0].active) {
        text(m.error,sizeof(m.error),"请刷新直播间后重试"); m.media_state=HOSINO_MEDIA_ERROR; return;
    }
    pending.active=false; pending.local={}; stopMedia(w,m);
    if(w.media_active||w.stop.load()||!w.foreground.load()) return;
    publishDanmaku(w,{}); m.danmaku_status=DanmakuStatus::Off;
    m.source_start=m.position=m.duration=0;
    m.media_source=MediaSource::Live; m.media_state=HOSINO_MEDIA_OPENING;
    m.live_room=strtoull(reference,nullptr,10);
    commit(w,m);
    char body[80]; snprintf(body,sizeof(body),"{\"room_id\":%s}",reference);
    cJSON *root=request(w,m,"/v1/live-playbacks",HTTP_METHOD_POST,body,false,8192);
    auto *data=cJSON_GetObjectItemCaseSensitive(root,"data");
    text(m.session_id,sizeof(m.session_id),str(data,"session_id"));
    text(pending.stream_path,sizeof(pending.stream_path),str(data,"stream_path"));
    char expected[128]; snprintf(expected,sizeof(expected),"/v1/streams/%s",m.session_id);
    uint32_t fps=0;
    pending.native_aspect=true;
    if(root&&m.session_id[0]&&!strcmp(pending.stream_path,expected)&&flag(data,"live")&&
       !strcmp(str(data,"status"),"ready")&&uintField(data,"video_fps",fps,20)&&fps==20&&
       number(data,"room_id")==static_cast<double>(m.live_room)&&w.foreground.load()&&!w.stop.load()) {
        startMedia(w,m,pending,data);
    } else {
        if(!m.error[0]) text(m.error,sizeof(m.error),"直播媒体信息无效，请稍后再试");
        playbackError(w,m);
    }
    cJSON_Delete(root);
}
void publishComment(Worker &w,Model &m,const Command &cmd) {
    m.comment_serial=cmd.serial;
    m.comment_result=CommentResult::Rejected;
    if(!m.comment_publish||w.media_active||!playbackIdentityMatches(cmd.bvid,m.selected.bvid)) {
        text(m.error,sizeof(m.error),"当前页面无法发送评论"); return;
    }
    if(!cmd.text[0]||(cmd.root_id[0]&&(!validCommentId(cmd.root_id)||!validCommentId(cmd.parent_id)))) {
        text(m.error,sizeof(m.error),"评论内容或回复目标无效"); return;
    }
    cJSON *body=cJSON_CreateObject();
    const bool fields=body&&cJSON_AddStringToObject(body,"bvid",cmd.bvid)&&cJSON_AddStringToObject(body,"message",cmd.text)&&
        (!cmd.root_id[0]||(cJSON_AddStringToObject(body,"root",cmd.root_id)&&cJSON_AddStringToObject(body,"parent",cmd.parent_id)));
    char *payload=fields?cJSON_PrintUnformatted(body):nullptr;
    cJSON_Delete(body);
    if(!payload) { text(m.error,sizeof(m.error),"评论输入暂时无法编码"); return; }
    int status=0;
    cJSON *root=request(w,m,"/v1/comments",HTTP_METHOD_POST,payload,false,8192,12,&status);
    cJSON_free(payload);
    auto *result=cJSON_GetObjectItemCaseSensitive(root,"data");
    if(root&&flag(result,"created")) {
        m.comment_result=CommentResult::Published;
        text(m.error,sizeof(m.error),"评论已发布");
    } else if(status<400||status>=500||status==408) {
        m.comment_result=CommentResult::Unverified;
        text(m.error,sizeof(m.error),"发布结果待核对，请返回评论刷新");
    }
    cJSON_Delete(root);
}
uint64_t safeId(double value) {
    return value>0&&value<=9007199254740991.0&&value==std::floor(value)?static_cast<uint64_t>(value):0;
}
void copyExtraId(char *dest,size_t size,cJSON *source,const char *key) {
    const auto *item=cJSON_GetObjectItemCaseSensitive(source,key);
    if(cJSON_IsString(item)&&validCommentId(item->valuestring)) text(dest,size,item->valuestring);
    else if(const auto id=safeId(number(source,key)))
        snprintf(dest,size,"%llu",static_cast<unsigned long long>(id));
}
void readImages(char (&images)[4][384],cJSON *source) {
    const auto *array=cJSON_GetObjectItemCaseSensitive(source,"images");
    unsigned index=0;
    cJSON *image;
    cJSON_ArrayForEach(image,array) {
        if(index==4) break;
        if(cJSON_IsString(image)&&image->valuestring[0]&&strlen(image->valuestring)<sizeof(images[index]))
            text(images[index++],sizeof(images[0]),image->valuestring);
    }
}
void readExtra(ExtraItem &out,cJSON *item,ExtraKind kind) {
    out={};
    readPicture(out.avatar,item);
    text(out.kind,sizeof(out.kind),str(item,"kind"));
    text(out.title,sizeof(out.title),str(item,"title"));
    if(!out.title[0]) text(out.title,sizeof(out.title),str(item,"name"));
    text(out.text,sizeof(out.text),str(item,"text"));
    if(!out.text[0]) text(out.text,sizeof(out.text),str(item,"description"));
    text(out.author,sizeof(out.author),str(item,"author"));
    text(out.bvid,sizeof(out.bvid),str(item,"bvid"));
    const char *cover=str(item,"cover");
    if(!cover[0]) cover=str(item,"avatar");
    auto *images=cJSON_GetObjectItemCaseSensitive(item,"images");
    auto *first=cJSON_GetArrayItem(images,0);
    if(!cover[0]&&cJSON_IsString(first)) cover=first->valuestring;
    if(strlen(cover)<sizeof(out.cover)) text(out.cover,sizeof(out.cover),cover);
    out.mid=safeId(number(item,"mid"));
    if(!out.mid) out.mid=safeId(number(item,"author_mid"));
    out.cid=safeId(number(item,"cid"));
    out.article_id=safeId(number(item,"article_id"));
    out.active=flag(item,"is_live")||flag(item,"liked");
    const char *idKey="id";
    if(kind==ExtraKind::LiveRecommended||kind==ExtraKind::LiveFollowing||kind==ExtraKind::LiveRoom) idKey="room_id";
    if(kind==ExtraKind::Series) idKey="season_id";
    if(kind==ExtraKind::Creators||kind==ExtraKind::Following||kind==ExtraKind::Followers) idKey="mid";
    copyExtraId(out.id,sizeof(out.id),item,idKey);
    if(!out.title[0]) text(out.title,sizeof(out.title),out.author);
    if(!out.title[0]) text(out.title,sizeof(out.title),str(item,"label"));
    if(!out.text[0]) text(out.text,sizeof(out.text),str(item,"keyword"));
}
bool extraPath(const Command &cmd,char *path,size_t capacity) {
    char encoded[780]{};
    const char *variant=nullptr;
    switch(cmd.extra_kind) {
        case ExtraKind::Weekly: variant="weekly"; break;
        case ExtraKind::MustWatch: variant="must"; break;
        case ExtraKind::CategoryRanking: variant="category"; break;
        case ExtraKind::NotificationReply: variant="reply"; break;
        case ExtraKind::NotificationMention: variant="mention"; break;
        case ExtraKind::NotificationLike: variant="like"; break;
        case ExtraKind::NotificationSystem: variant="system"; break;
        default: break;
    }
    switch(cmd.extra_kind) {
        case ExtraKind::Weekly: case ExtraKind::MustWatch: case ExtraKind::CategoryRanking:
            if(cmd.extra_kind==ExtraKind::CategoryRanking)
                snprintf(path,capacity,"/v1/discovery?kind=%s&page=%d&category=%d",variant,cmd.page,cmd.value);
            else snprintf(path,capacity,"/v1/discovery?kind=%s&page=%d",variant,cmd.page);
            break;
        case ExtraKind::Creators: case ExtraKind::Series:
            encode(cmd.text,encoded,sizeof(encoded));
            snprintf(path,capacity,"/v1/search-extended?q=%s&kind=%s&page=%d",encoded,cmd.extra_kind==ExtraKind::Creators?"creator":"pgc",cmd.page);
            break;
        case ExtraKind::Suggestions:
            encode(cmd.text,encoded,sizeof(encoded));
            snprintf(path,capacity,"/v1/suggestions?q=%s",encoded); break;
        case ExtraKind::SeriesDetail: snprintf(path,capacity,"/v1/pgc?season_id=%s",cmd.extra_ref); break;
        case ExtraKind::NotificationReply: case ExtraKind::NotificationMention: case ExtraKind::NotificationLike: case ExtraKind::NotificationSystem:
            snprintf(path,capacity,"/v1/notifications?kind=%s&page=%d",variant,cmd.page); break;
        case ExtraKind::Following: case ExtraKind::Followers:
            snprintf(path,capacity,"/v1/social?mid=%s&kind=%s&page=%d",cmd.extra_ref,cmd.extra_kind==ExtraKind::Following?"following":"followers",cmd.page);
            break;
        case ExtraKind::Dynamics: snprintf(path,capacity,"/v1/dynamic-feed?page=%d",cmd.page); break;
        case ExtraKind::DynamicDetail: snprintf(path,capacity,"/v1/dynamic?id=%s",cmd.extra_ref); break;
        case ExtraKind::Article: snprintf(path,capacity,"/v1/article?id=%s",cmd.extra_ref); break;
        case ExtraKind::LiveRecommended: case ExtraKind::LiveFollowing:
            snprintf(path,capacity,"/v1/live-list?scope=%s&page=%d",cmd.extra_kind==ExtraKind::LiveFollowing?"following":"recommended",cmd.page);
            break;
        case ExtraKind::LiveRoom: snprintf(path,capacity,"/v1/live-room?room_id=%s",cmd.extra_ref); break;
        default: return false;
    }
    return true;
}
void fetchExtra(Worker &w,Model &m,const Command &cmd) {
    if(w.media_active) { text(m.error,sizeof(m.error),"请先退出播放再打开此页面"); return; }
    if(!w.native_aspect_known) (void)bridgeSupportsNativeAspect(w,m);
    if(cmd.extra_ref[0]&&!validCommentId(cmd.extra_ref)) { text(m.error,sizeof(m.error),"页面编号无效"); return; }
    char path[1100]{};
    if(!extraPath(cmd,path,sizeof(path))) return;
    cJSON *root=request(w,m,path,HTTP_METHOD_GET,nullptr,false,24*1024);
    if(!root) return;
    auto *data=cJSON_GetObjectItemCaseSensitive(root,"data");
    const auto kind=cmd.extra_kind;
    const bool detail=kind==ExtraKind::DynamicDetail||kind==ExtraKind::Article||kind==ExtraKind::LiveRoom||kind==ExtraKind::SeriesDetail;
    const auto *rows=cJSON_GetObjectItemCaseSensitive(data,kind==ExtraKind::SeriesDetail?"episodes":"items");
    if(cJSON_IsObject(data)&&(detail||cJSON_IsArray(rows))) {
        m.extra_kind=kind; m.extra_page=cmd.page; m.page=cmd.page; m.more=!detail&&flag(data,"has_more");
        m.extra_variant=static_cast<unsigned>(cmd.value);
        text(m.extra_ref,sizeof(m.extra_ref),cmd.extra_ref);
        text(m.extra_query,sizeof(m.extra_query),cmd.text);
        if(detail) {
            readExtra(m.extra_items[m.extra_count++],data,kind);
            const char *document=str(data,"text");
            if(!document[0]) document=str(data,"description");
            text(m.extra_document,sizeof(m.extra_document),document);
            readImages(m.extra_images,data);
            copyExtraId(m.extra_original,sizeof(m.extra_original),cJSON_GetObjectItemCaseSensitive(data,"original"),"id");
        }
        cJSON *item;
        cJSON_ArrayForEach(item,rows) {
            if(m.extra_count==PageSize) break;
            if(cJSON_IsObject(item)) readExtra(m.extra_items[m.extra_count++],item,kind);
        }
    } else text(m.error,sizeof(m.error),"发现页数据格式不正确");
    cJSON_Delete(root);
}
void submitInteraction(Worker &w,Model &m,const Command &cmd) {
    m.interaction_serial=cmd.serial; m.interaction_result=CommentResult::Rejected;
    if(cmd.value<0||cmd.value>=static_cast<int>(Interaction::Count)||w.media_active) return;
    const auto action=static_cast<Interaction>(cmd.value);
    if(!(m.interactions&interactionBit(action))) { text(m.error,sizeof(m.error),"桥接服务没有开放此操作"); return; }
    cJSON *body=cJSON_CreateObject();
    const char *name=interactionName(action);
    bool ok=body&&cJSON_AddStringToObject(body,"action",name)&&cJSON_AddTrueToObject(body,"confirmed");
    if(ok&&cmd.bvid[0]) ok=cJSON_AddStringToObject(body,"bvid",cmd.bvid)!=nullptr;
    if(ok&&cmd.author_mid) ok=cJSON_AddNumberToObject(body,"mid",static_cast<double>(cmd.author_mid))!=nullptr;
    if(ok&&cmd.extra_ref[0]) ok=cJSON_AddStringToObject(body,"id",cmd.extra_ref)!=nullptr;
    if(ok) switch(action) {
        case Interaction::Like: case Interaction::Follow: case Interaction::DynamicLike:
            ok=cJSON_AddTrueToObject(body,"value")!=nullptr; break;
        case Interaction::Unlike: case Interaction::Unfollow: case Interaction::DynamicUnlike:
            ok=cJSON_AddFalseToObject(body,"value")!=nullptr; break;
        case Interaction::Coin: ok=cJSON_AddNumberToObject(body,"value",1)!=nullptr; break;
        case Interaction::DynamicPost: case Interaction::DynamicRepost:
            ok=cJSON_AddStringToObject(body,"value",cmd.text)!=nullptr; break;
        default: break;
    }
    char *payload=ok?cJSON_PrintUnformatted(body):nullptr;
    cJSON_Delete(body);
    if(!payload) { text(m.error,sizeof(m.error),"操作内容暂时无法编码"); return; }
    int status=0;
    cJSON *root=request(w,m,"/v1/interaction",HTTP_METHOD_POST,payload,false,8192,12,&status);
    cJSON_free(payload);
    auto *data=cJSON_GetObjectItemCaseSensitive(root,"data");
    if(root&&flag(data,"confirmed")) {
        m.interaction_result=CommentResult::Published;
        const auto *complete=cJSON_GetObjectItemCaseSensitive(data,"complete");
        text(m.error,sizeof(m.error),cJSON_IsFalse(complete)?"部分操作成功，请在手机核对":"操作已确认");
    } else if(status<400||status>=500||status==408) {
        m.interaction_result=CommentResult::Unverified;
        text(m.error,sizeof(m.error),"操作结果待确认，请在手机核对");
    }
    cJSON_Delete(root);
}
void listOffline(Model &m,int page) {
    size_t count=0;
    bool more=false;
    m.offline_count=0; m.offline_page=0;
    const auto result=BiliOfflineStore::list(m.offline_items,PageSize,static_cast<size_t>(page-1)*PageSize,count,more);
    if(result!=ESP_OK) { text(m.error,sizeof(m.error),"无法访问 TF 卡，请检查存储卡"); return; }
    m.offline_count=static_cast<unsigned>(count); m.offline_page=page; m.page=page; m.more=more;
}
struct OfflineTransfer { Worker &worker; Model &model; int64_t published=0; };
bool offlineCancelled(void *opaque) {
    const auto &w=static_cast<OfflineTransfer *>(opaque)->worker;
    return w.stop.load()||!w.foreground.load()||w.offline_cancel.load();
}
void offlineProgress(void *opaque,uint32_t written,uint32_t total) {
    auto &transfer=*static_cast<OfflineTransfer *>(opaque);
    auto &m=transfer.model;
    m.offline_written=written; m.offline_total=total;
    const auto now=esp_timer_get_time();
    if(written==total||now-transfer.published>=500000) { commit(transfer.worker,m); transfer.published=now; }
}
bool validOfflineId(const char *id) {
    return strlen(id)==24&&strspn(id,"0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ-_")==24;
}
void cacheOfflineExtras(Worker &w,Model &m,const BiliOfflineItem &entry,const char *cover,OfflineTransfer &transfer) {
    if(offlineCancelled(&transfer)) return;
    if(cover[0]&&strlen(cover)<CoverStore::UrlCapacity)
        (void)BiliOfflineStore::cacheCover(entry.bvid,entry.cid,cover,{&transfer,offlineCancelled,nullptr});
    if(offlineCancelled(&transfer)) return;
    if(w.danmaku&&w.danmaku->cid==entry.cid) {
        (void)BiliOfflineStore::saveDanmaku(entry.bvid,entry.cid,*w.danmaku);
        return;
    }
    char path[96],savedError[sizeof(m.error)];
    snprintf(path,sizeof(path),"/v1/danmaku?cid=%llu",static_cast<unsigned long long>(entry.cid));
    text(savedError,sizeof(savedError),m.error);
    cJSON *root=request(w,m,path,HTTP_METHOD_GET,nullptr,false,DanmakuResponseLimit,5);
    text(m.error,sizeof(m.error),savedError);
    if(root&&!offlineCancelled(&transfer)) {
        void *memory=heap_caps_malloc(sizeof(DanmakuBatch),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
        if(memory) {
            auto *batch=new(memory) DanmakuBatch;
            batch->cid=entry.cid;
            if(readDanmaku(root,*batch)) (void)BiliOfflineStore::saveDanmaku(entry.bvid,entry.cid,*batch);
            heap_caps_free(batch);
        }
    }
    cJSON_Delete(root);
}
void downloadOffline(Worker &w,Model &m,const Command &cmd) {
    m.offline_state=OfflineState::Preparing;
    m.offline_written=m.offline_total=m.offline_progress_seconds=m.offline_duration_seconds=0;
    commit(w,m);
    OfflineTransfer transfer{w,m};
    if(w.media_active||!playbackIdentityMatches(cmd.bvid,m.selected.bvid)||!cmd.cid) {
        m.offline_state=OfflineState::Failed;
        text(m.error,sizeof(m.error),"请先选择视频分P并退出播放"); return;
    }
    if(offlineCancelled(&transfer)) { m.offline_state=OfflineState::Cancelled; return; }
    char savedPath[112];
    const esp_err_t lookup=BiliOfflineStore::localPath(cmd.bvid,cmd.cid,savedPath,sizeof(savedPath));
    if(lookup!=ESP_ERR_NOT_FOUND) {
        m.offline_state=OfflineState::Failed;
        text(m.error,sizeof(m.error),lookup==ESP_OK?BiliOfflineStore::AlreadySaved:"无法读取 TF 卡，请检查存储卡后重试");
        return;
    }
    if(!cmd.vod.valid() || (m.offline_support!=VodSupport::Available &&
                            (cmd.vod.frame_rate!=15 || cmd.vod.audio_kbps!=353))) {
        m.offline_state=OfflineState::Failed;
        text(m.error,sizeof(m.error),"请重新选择下载设置"); return;
    }
    char body[180], options[52]{};
    if(m.offline_support==VodSupport::Available)
        snprintf(options,sizeof(options),",\"frame_rate\":%u,\"audio_kbps\":%u",cmd.vod.frame_rate,cmd.vod.audio_kbps);
    snprintf(body,sizeof(body),"{\"bvid\":\"%s\",\"cid\":%llu,\"profile\":\"%s\",\"video_kbps\":%u%s}",
        cmd.bvid,static_cast<unsigned long long>(cmd.cid),cmd.vod.profile?"clear":"standard",cmd.vod.video_kbps,options);
    cJSON *root=request(w,m,"/v1/offline",HTTP_METHOD_POST,body,false,8192);
    auto *data=cJSON_GetObjectItemCaseSensitive(root,"data");
    char id[25]{};
    const auto *remoteId=str(data,"id");
    if(validOfflineId(remoteId)) text(id,sizeof(id),remoteId);
    char job[72]{};
    if(id[0]) snprintf(job,sizeof(job),"/v1/offline/%s",id);
    m.offline_state=OfflineState::Failed;
    const int64_t deadline=esp_timer_get_time()+26*60*1000000LL;
    while(root&&id[0]&&!offlineCancelled(&transfer)) {
        const char *status=str(data,"status");
        if(!strcmp(status,"ready")) {
            if(m.offline_support==VodSupport::Available &&
               (strcmp(str(data,"profile"),cmd.vod.profile?"clear":"standard") ||
                !cJSON_IsNumber(cJSON_GetObjectItemCaseSensitive(data,"video_kbps")) ||
                number(data,"video_kbps")!=cmd.vod.video_kbps || number(data,"frame_rate")!=cmd.vod.frame_rate ||
                number(data,"audio_kbps")!=cmd.vod.audio_kbps)) {
                text(m.error,sizeof(m.error),"离线文件与所选下载设置不一致"); break;
            }
            char expected[88]; snprintf(expected,sizeof(expected),"%s/file",job);
            const char *filePath=str(data,"file_path");
            const char *checksum=str(data,"sha256");
            BiliOfflineItem entry{};
            text(entry.bvid,sizeof(entry.bvid),cmd.bvid);
            text(entry.title,sizeof(entry.title),str(data,"title"));
            if(!entry.title[0]) text(entry.title,sizeof(entry.title),m.selected.title);
            entry.cid=cmd.cid;
            const double secs=number(data,"duration_seconds");
            if(secs<=0||secs>86400||strcmp(expected,filePath)||
               !uintField(data,"file_bytes",entry.file_bytes,BiliOfflineStore::MaxFileBytes)||!entry.file_bytes||
               strlen(checksum)!=64||strspn(checksum,"0123456789abcdef")!=64) {
                text(m.error,sizeof(m.error),"离线文件信息不正确"); break;
            }
            entry.duration_seconds=static_cast<uint32_t>(std::ceil(secs));
            m.offline_state=OfflineState::Transferring;
            m.offline_total=entry.file_bytes; m.offline_duration_seconds=entry.duration_seconds;
            commit(w,m);
            const char *failure=nullptr;
            const auto result=BiliOfflineStore::download(entry,m.base,w.token,filePath,checksum,
                                                         {&transfer,offlineCancelled,offlineProgress},&failure);
            if(result==ESP_OK) {
                m.offline_state=OfflineState::Saved;
                text(m.error,sizeof(m.error),"已保存到 TF 卡，可离线播放");
                commit(w,m);
                const char *cover=str(data,"cover_url");
                cacheOfflineExtras(w,m,entry,cover[0]?cover:m.selected.cover,transfer);
            } else {
                m.offline_state=offlineCancelled(&transfer)?OfflineState::Cancelled:OfflineState::Failed;
                if(m.offline_state==OfflineState::Failed) {
                    if(failure&&failure[0]) text(m.error,sizeof(m.error),failure);
                    else snprintf(m.error,sizeof(m.error),"保存失败：%s",esp_err_to_name(result));
                }
            }
            break;
        }
        if(!strcmp(status,"failed")) {
            formatBridgeError(m.error,sizeof(m.error),cJSON_GetObjectItemCaseSensitive(data,"error"),"离线转码失败"); break;
        }
        if(strcmp(status,"preparing")||esp_timer_get_time()>=deadline) {
            text(m.error,sizeof(m.error),"离线转码状态无效或等待超时"); break;
        }
        m.offline_state=OfflineState::Preparing;
        m.offline_progress_seconds=static_cast<uint32_t>(std::clamp(number(data,"progress_seconds"),0.0,86400.0));
        m.offline_duration_seconds=static_cast<uint32_t>(std::clamp(number(data,"duration_seconds"),0.0,86400.0));
        commit(w,m);
        cJSON_Delete(root); root=nullptr;
        // The task already exists. Retry only the idempotent progress request.
        static constexpr int PollAttempts=3;
        for(int attempt=0;attempt<PollAttempts;++attempt) {
            vTaskDelay(pdMS_TO_TICKS(attempt==0?750:1000*attempt));
            if(offlineCancelled(&transfer)) break;
            const int remainingSeconds=static_cast<int>((deadline-esp_timer_get_time())/1000000);
            if(remainingSeconds<=0) {
                text(m.error,sizeof(m.error),"等待离线转码超时");
                break;
            }
            bool retryable=false;
            root=request(w,m,job,HTTP_METHOD_GET,nullptr,false,8192,std::min(6,remainingSeconds),nullptr,&retryable);
            if(root||!retryable) break;
            if(attempt+1<PollAttempts) ESP_LOGW(RequestTag,"OFFLINE_POLL_RETRY attempt=%d",attempt+1);
        }
        if(!root) break;
        data=cJSON_GetObjectItemCaseSensitive(root,"data");
        if(strcmp(id,str(data,"id"))) { text(m.error,sizeof(m.error),"离线任务编号不匹配"); break; }
        m.error[0]=0;
    }
    cJSON_Delete(root);
    if(m.offline_state!=OfflineState::Saved&&offlineCancelled(&transfer)) {
        m.offline_state=OfflineState::Cancelled;
        text(m.error,sizeof(m.error),"已取消下载");
    } else if(m.offline_state==OfflineState::Preparing||m.offline_state==OfflineState::Failed) {
        m.offline_state=OfflineState::Failed;
        if(!m.error[0]) text(m.error,sizeof(m.error),"没有获得有效的离线任务");
    }
    if(job[0]) {
        char saved[sizeof(m.error)]; text(saved,sizeof(saved),m.error);
        root=request(w,m,job,HTTP_METHOD_DELETE,nullptr,true,2048,4);
        cJSON_Delete(root); text(m.error,sizeof(m.error),saved);
    }
}
LocalSeek waitingSeek(double position,uint32_t serial) {
    return {LocalSeekStage::Waiting,position,serial,esp_timer_get_time()+20000000};
}
void playOffline(Worker &w,Model &m,Pending &pending,uint64_t cid,double duration,double target,uint32_t serial=0) {
    pending.active=false; pending.local={}; stopMedia(w,m);
    if(w.stop.load()||!w.foreground.load()) return;
    if(w.media_active) { m.seek_serial=serial; m.media_state=HOSINO_MEDIA_ERROR; return; }
    m.media_source=MediaSource::Offline; m.live_room=0; m.offline_media_cid=cid;
    m.source_start=0; m.position=target; m.duration=duration;
    m.media_state=HOSINO_MEDIA_OPENING; m.error[0]=0;
    commit(w,m);
    char path[160];
    if(!w.hooks.openLocal||!w.hooks.stop||!w.hooks.snapshot||
       BiliOfflineStore::localPath(pending.offline_bvid,cid,path,sizeof(path))!=ESP_OK) {
        text(m.error,sizeof(m.error),"无法打开离线视频，请检查 TF 卡"); m.seek_serial=serial; playbackError(w,m); return;
    }
    text(m.offline_media_path,sizeof(m.offline_media_path),path);
    auto danmaku=BiliOfflineStore::loadDanmaku(pending.offline_bvid,cid);
    m.danmaku_status=!m.danmaku_enabled?DanmakuStatus::Off:
        !danmaku?DanmakuStatus::Unavailable:danmaku->count?DanmakuStatus::Ready:DanmakuStatus::Empty;
    publishDanmaku(w,std::move(danmaku));
    if(w.stop.load()||!w.foreground.load()) return;
    w.media_active=true; w.frames.store(true);
    const esp_err_t result=w.hooks.openLocal(w.hooks.context,path,Worker::frame,&w);
    if(result!=ESP_OK) {
        snprintf(m.error,sizeof(m.error),"无法打开离线视频：%s",esp_err_to_name(result));
        m.seek_serial=serial; playbackError(w,m); return;
    }
    if(w.hooks.volume) (void)w.hooks.volume(w.hooks.context,m.volume);
    m.playing=true; m.paused=false; m.media_state=HOSINO_MEDIA_OPENING;
    if(target>0) pending.local=waitingSeek(target,serial);
    else if(serial) m.seek_serial=serial;
}
void updateLocalSeek(Worker &w,Model &m,Pending &pending,const BiliMediaSnapshot &snapshot) {
    auto &seek=pending.local;
    if(seek.stage==LocalSeekStage::Idle) return;
    m.position=seek.position;
    if(snapshot.seeking) return;  // The media driver's poll enforces the decoder's seek timeout.
    if(seek.stage==LocalSeekStage::Running&&snapshot.state!=HOSINO_MEDIA_FINISHED) {
        m.seek_serial=seek.serial; seek={};
        return;
    }
    esp_err_t result=ESP_ERR_INVALID_STATE;
    if(snapshot.state==HOSINO_MEDIA_PLAYING||snapshot.state==HOSINO_MEDIA_PAUSED) {
        result=w.hooks.seekLocal?w.hooks.seekLocal(w.hooks.context,static_cast<uint64_t>(seek.position*1000)):ESP_ERR_NOT_SUPPORTED;
    }
    if(result==ESP_OK) { seek.stage=LocalSeekStage::Running; return; }
    // PLAYED/SEEK_DONE may be delivered just before the native control state has settled.
    if(result==ESP_ERR_INVALID_STATE&&snapshot.state!=HOSINO_MEDIA_FINISHED&&esp_timer_get_time()<seek.deadline) return;
    snprintf(m.error,sizeof(m.error),"离线跳转失败：%s",esp_err_to_name(result));
    m.seek_serial=seek.serial; seek={}; playbackError(w,m);
}
void retryPlayback(Worker &w,Model &m,Pending &pending,double target,uint32_t serial=0) {
    if(m.media_source==MediaSource::Offline) {
        playOffline(w,m,pending,m.offline_media_cid,m.duration,target,serial);
    } else if(m.media_source==MediaSource::Live) {
        char ref[25]; snprintf(ref,sizeof(ref),"%llu",static_cast<unsigned long long>(m.live_room));
        beginLive(w,m,pending,ref);
    } else beginPlayback(w,m,pending,target);
}
#include "BiliDirectClient.inc"
void execute(Worker &w,Model &m,Pending &pending,const Command &cmd) {
    if((cmd.op==Op::Seek||cmd.op==Op::Retry)&&(!cmd.playback_serial||cmd.playback_serial!=m.playback_serial)) return;
    if(cmd.op==Op::Pause&&cmd.playback_serial&&cmd.playback_serial!=m.playback_serial) return;
    if(cmd.op==Op::Play||cmd.op==Op::OfflinePlay||cmd.op==Op::PlayLive) {
        m.playback_serial=cmd.serial; m.seek_serial=0; pending.local={};
        m.offline_media_path[0]=0;
    }
    if(cmd.op==Op::Danmaku) {
        if(m.media_source==MediaSource::Live) return;
        if(m.media_source==MediaSource::Offline) {
            m.danmaku_enabled=cmd.value!=0;
            m.danmaku_status=!m.danmaku_enabled?DanmakuStatus::Off:
                !w.danmaku||w.danmaku->cid!=m.offline_media_cid?DanmakuStatus::Unavailable:
                w.danmaku->count?DanmakuStatus::Ready:DanmakuStatus::Empty;
            return;
        }
        m.danmaku_enabled=cmd.value!=0;
        if(!m.danmaku_enabled) { m.danmaku_status=DanmakuStatus::Off; return; }
        if(useCachedDanmaku(w,m)) return;
        if(w.vod_pause_until) {
            releasePausedVod(w,m);
            if(!w.media_active) loadDanmaku(w,m,true);
            return;
        }
        if(w.media_active) {
            w.danmaku_attempted_cid=0;
            const double target=m.duration>0?std::min(m.position,std::max(0.0,m.duration-0.1)):m.position;
            beginPlayback(w,m,pending,target);
        } else loadDanmaku(w,m,true);
        return;
    }
    m.error[0]=0;
    if(cmd.op==Op::Configure) { w.closeBrowseHttp();w.browse.clear(); }
    else if(cmd.op==Op::Logout||cmd.op==Op::Qr||cmd.op==Op::PollQr||cmd.op==Op::Favorite||cmd.op==Op::Interaction||
            cmd.op==Op::WatchLaterWrite)
        w.browse.clear(true);
    if(cmd.op==Op::Configure||cmd.op==Op::Logout||cmd.op==Op::Qr||cmd.op==Op::PollQr||cmd.op==Op::Me)
        m.direct.reset();
    if(m.configured&&w.browse.restore(cmd,m,esp_timer_get_time())) return;
    if(cmd.op>=Op::DirectList&&cmd.op<=Op::DirectSetting) {
        directRequest(w,m,cmd);return;
    }
    if(cmd.op==Op::CheckCapabilities) {
        if(m.configured&&!w.media_active&&!pending.active) (void)bridgeSupportsNativeAspect(w,m);
        return;
    }
    if(cmd.op==Op::Extra) { fetchExtra(w,m,cmd); return; }
    if(cmd.op==Op::PlayLive) { beginLive(w,m,pending,cmd.extra_ref); return; }
    if(cmd.op==Op::Interaction) { submitInteraction(w,m,cmd); return; }
    if(cmd.op==Op::OfflineList) { listOffline(m,cmd.page); return; }
    if(cmd.op==Op::OfflinePreview) {
        auto cover=BiliOfflineStore::loadCover(cmd.bvid,cmd.cid);
        if(xSemaphoreTake(w.mutex,portMAX_DELAY)==pdTRUE) {
            w.offline_cover=std::move(cover); w.offline_cover_cid=cmd.cid;
            text(w.offline_cover_bvid,sizeof(w.offline_cover_bvid),cmd.bvid);
            xSemaphoreGive(w.mutex);
        }
        return;
    }
    if(cmd.op==Op::OfflineDownload) { downloadOffline(w,m,cmd); return; }
    if(cmd.op==Op::OfflinePlay) {
        text(pending.offline_bvid,sizeof(pending.offline_bvid),cmd.bvid);
        playOffline(w,m,pending,cmd.cid,cmd.position,0); return;
    }
    if(cmd.op==Op::OfflineRemove) {
        if(BiliOfflineStore::remove(cmd.bvid,cmd.cid)==ESP_OK) text(m.error,sizeof(m.error),"已删除离线视频");
        else text(m.error,sizeof(m.error),"删除失败，请检查 TF 卡");
        listOffline(m,cmd.page); return;
    }
    if(cmd.op==Op::Detail&&!w.media_active&&!w.native_aspect_known) (void)bridgeSupportsNativeAspect(w,m);
    if(cmd.op==Op::CommentWrite) { publishComment(w,m,cmd); return; }
    if(cmd.op==Op::Comments||cmd.op==Op::CommentReplies) {
        if(w.media_active) { text(m.error,sizeof(m.error),"播放器正在退出，请稍后刷新评论"); return; }
        if(!w.native_aspect_known) (void)bridgeSupportsNativeAspect(w,m);
    }
    if(cmd.op==Op::Configure) {
        pending.active=false; pending.local={}; m.playback_serial=0;
        stopMedia(w,m);
        if(saveConfig(w,m,cmd)) {
            w.native_aspect_known=false;
            w.native_aspect_supported=false;
            w.vod_fast_control=false;
            m.vod_support=VodSupport::Unknown;
            m.offline_support=VodSupport::Unknown;
            m.comment_publish=false;
            m.watch_extras=false; m.live_playback=false; m.interactions=0;
            w.danmaku_attempted_cid=0;
            publishDanmaku(w,{});
            m.danmaku_status=m.danmaku_enabled?DanmakuStatus::Unavailable:DanmakuStatus::Off;
            text(m.error,sizeof(m.error),"设置已保存，返回后刷新首页");
        }
        return;
    }
    if(cmd.op==Op::Stop) {
        pending.active=false; pending.local={}; m.playback_serial=0; stopMedia(w,m); return;
    }
    if(cmd.op==Op::Retry) {
        if(m.media_state==HOSINO_MEDIA_ERROR||m.media_state==HOSINO_MEDIA_FINISHED) {
            const double position=m.media_state==HOSINO_MEDIA_FINISHED?0:m.position;
            const double target=m.duration>0?std::clamp(position,0.0,std::max(0.0,m.duration-0.1)):std::max(0.0,position);
            retryPlayback(w,m,pending,target);
        }
        return;
    }
    if(cmd.op==Op::Pause) {
        if(m.media_source==MediaSource::Live) {
            if(m.paused) {
                char ref[25]; snprintf(ref,sizeof(ref),"%llu",static_cast<unsigned long long>(m.live_room));
                beginLive(w,m,pending,ref);
            } else if(w.media_active) {
                stopMedia(w,m);
                if(!w.media_active) { m.paused=true; m.media_state=HOSINO_MEDIA_PAUSED; }
            }
            return;
        }
        if(m.media_source==MediaSource::Offline) {
            if(w.media_active&&w.hooks.pause&&w.hooks.pause(w.hooks.context,!m.paused)==ESP_OK) m.paused=!m.paused;
            return;
        }
        if(m.paused) {
            if(w.media_active&&w.vod_pause_until>esp_timer_get_time()&&m.position==w.vod_pause_position&&
               pending.vod==m.vod&&w.hooks.pause&&w.hooks.pause(w.hooks.context,false)==ESP_OK) {
                w.vod_pause_until=0;
                m.paused=false; m.playing=true; m.media_state=HOSINO_MEDIA_PLAYING;
                return;
            }
            const double target=m.duration>0?std::min(m.position,std::max(0.0,m.duration-0.1)):m.position;
            beginPlayback(w,m,pending,target);
        } else if(w.media_active||pending.active) {
            if(w.media_active&&!pending.active&&m.media_state==HOSINO_MEDIA_PLAYING&&w.hooks.pause&&
               w.hooks.pause(w.hooks.context,true)==ESP_OK) {
                w.vod_pause_position=m.position;
                w.vod_pause_until=esp_timer_get_time()+5000000;
                m.playing=false; m.paused=true; m.media_state=HOSINO_MEDIA_PAUSED;
            } else {
                pending.active=false; releasePausedVod(w,m);
            }
        }
        return;
    }
    if(cmd.op==Op::Volume) { m.volume=std::max(0,std::min(100,cmd.value)); if(w.media_active&&w.hooks.volume&&w.hooks.volume(w.hooks.context,m.volume)!=ESP_OK) text(m.error,sizeof(m.error),"音量调节失败"); return; }
    if(cmd.op==Op::ApplyVod) {
        if(!cmd.vod.valid()) { text(m.error,sizeof(m.error),"点播参数无效"); return; }
        if(cmd.vod==m.vod) return;
        if(!saveVodSettings(cmd.vod)) { text(m.error,sizeof(m.error),"保存点播设置失败，请重试"); return; }
        const bool changesStream=m.vod_support==VodSupport::Available||m.vod.profile!=cmd.vod.profile||
                                 m.vod.video_kbps!=cmd.vod.video_kbps;
        m.vod=cmd.vod;
        if(changesStream&&cmd.playback_serial&&cmd.playback_serial==m.playback_serial&&m.media_source==MediaSource::Video&&
           !m.paused&&(pending.active||(w.media_active&&m.playing))) {
            const double target=m.duration>0?std::clamp(m.position,0.0,std::max(0.0,m.duration-0.1)):std::max(0.0,m.position);
            beginPlayback(w,m,pending,target);
        }
        return;
    }
    if(cmd.op==Op::Seek) {
        if(m.media_source==MediaSource::Live||!std::isfinite(cmd.position)||!(m.duration>0)) { m.seek_serial=cmd.serial; return; }
        const double target=std::clamp(cmd.position,0.0,std::max(0.0,m.duration-0.1));
        if(m.media_source==MediaSource::Offline) {
            if(m.media_state==HOSINO_MEDIA_FINISHED) retryPlayback(w,m,pending,target,cmd.serial);
            else if(w.media_active&&m.media_state!=HOSINO_MEDIA_ERROR) pending.local=waitingSeek(target,cmd.serial);
            else m.seek_serial=cmd.serial;
        } else {
            if(m.paused) m.position=target;
            else if(m.media_state!=HOSINO_MEDIA_ERROR) beginPlayback(w,m,pending,target);
            m.seek_serial=cmd.serial;
        }
        return;
    }
    if(cmd.op==Op::Play) {
        if(!playbackIdentityMatches(cmd.bvid,m.selected.bvid)) {
            text(m.error,sizeof(m.error),"页面内容已更新，请返回后重新选择"); playbackError(w,m); return;
        }
        if(cmd.cid) m.selected.cid=cmd.cid;
        m.duration=m.selected.duration;
        for(unsigned i=0;i<m.part_count;++i) if(m.parts[i].cid==m.selected.cid&&m.parts[i].duration>0) { m.duration=m.parts[i].duration; break; }
        beginPlayback(w,m,pending,std::isfinite(cmd.position)?std::max(0.0,cmd.position):0); return;
    }
    char path[1100]{}, encoded[780]{};
    cJSON *root=nullptr;
    switch(cmd.op) {
    case Op::Feed: snprintf(path,sizeof(path),"/v1/feed?page=%d",std::max(1,cmd.page)); break;
    case Op::Popular: snprintf(path,sizeof(path),"/v1/popular?page=%d",cmd.page); break;
    case Op::Ranking: snprintf(path,sizeof(path),"/v1/ranking?page=%d",cmd.page); break;
    case Op::HotSearch: text(path,sizeof(path),"/v1/hot-search"); break;
    case Op::AnimeSchedule: text(path,sizeof(path),"/v1/anime-schedule"); break;
    case Op::Dynamics: snprintf(path,sizeof(path),"/v1/dynamics?page=%d",cmd.page); break;
    case Op::History: snprintf(path,sizeof(path),"/v1/history?page=%d",cmd.page); break;
    case Op::WatchLater: snprintf(path,sizeof(path),"/v1/watch-later?page=%d",cmd.page); break;
    case Op::Related: snprintf(path,sizeof(path),"/v1/related?bvid=%s&page=%d",cmd.bvid,cmd.page); break;
    case Op::Comments:
        snprintf(path,sizeof(path),cmd.value?"/v1/comments?bvid=%s&page=%d&sort=new":"/v1/comments?bvid=%s&page=%d",cmd.bvid,cmd.page); break;
    case Op::CommentReplies:
        if(validCommentId(cmd.root_id)) snprintf(path,sizeof(path),"/v1/comment-replies?bvid=%s&root=%s&page=%d",cmd.bvid,cmd.root_id,cmd.page);
        else text(m.error,sizeof(m.error),"回复主题无效");
        break;
    case Op::Author: snprintf(path,sizeof(path),"/v1/author?mid=%llu",static_cast<unsigned long long>(cmd.author_mid)); break;
    case Op::AuthorVideos: snprintf(path,sizeof(path),"/v1/author-videos?mid=%llu&page=%d",static_cast<unsigned long long>(cmd.author_mid),cmd.page); break;
    case Op::Search: encode(cmd.text,encoded,sizeof(encoded)); snprintf(path,sizeof(path),"/v1/search?q=%s&page=%d",encoded,std::max(1,cmd.page)); break;
    case Op::Detail: snprintf(path,sizeof(path),"/v1/video?bvid=%s",cmd.bvid); break;
    case Op::Me: {
        const auto previous=m.account;
        const uint64_t mid=m.mid;
        fetchAccount(w,m);
        if(m.account!=previous||m.mid!=mid) w.browse.clear(true);
        w.browse.remember(cmd,m,esp_timer_get_time());
        return;
    }
    case Op::Folders: snprintf(path,sizeof(path),"/v1/folders?page=%d",std::max(1,cmd.page)); break;
    case Op::Favorites: snprintf(path,sizeof(path),"/v1/favorites?folder_id=%llu&page=%d",static_cast<unsigned long long>(cmd.folder),std::max(1,cmd.page)); break;
    case Op::PollQr: {
        if(!m.login_id[0]||!canRequestQr(m.account)) return;
        if(m.qr_deadline_us&&esp_timer_get_time()>=m.qr_deadline_us) { checkExpiredQr(w,m); return; }
        AuthError error=AuthError::Other;
        snprintf(path,sizeof(path),"/v1/auth/qr?login_id=%s",m.login_id);
        root=request(w,m,path,HTTP_METHOD_GET,nullptr,false,8192,12,nullptr,nullptr,&error);
        if(!root&&error==AuthError::QrMissing) checkExpiredQr(w,m);
        if(!root&&error==AuthError::Storage) text(m.error,sizeof(m.error),"服务器暂时无法保存登录，正在重试");
        path[0]=0;
        break;
    }
    case Op::Qr:
        if(!canRequestQr(m.account)) return;
        clearQr(m);
        root=request(w,m,"/v1/auth/qr",HTTP_METHOD_POST,"{}"); break;
    case Op::Logout:
        if(m.account!=AccountState::SignedIn) return;
        root=request(w,m,"/v1/auth/logout",HTTP_METHOD_POST,"{}"); break;
    case Op::Favorite: {
        char body[160]; snprintf(body,sizeof(body),"{\"bvid\":\"%s\",\"folder_id\":%llu,\"action\":\"%s\"}",cmd.bvid,static_cast<unsigned long long>(cmd.folder),cmd.value?"remove":"add");
        root=request(w,m,"/v1/favorite",HTTP_METHOD_POST,body); break;
    }
    case Op::WatchLaterWrite: {
        char body[80]; snprintf(body,sizeof(body),"{\"bvid\":\"%s\",\"action\":\"%s\"}",cmd.bvid,cmd.value?"remove":"add");
        root=request(w,m,"/v1/watch-later",HTTP_METHOD_POST,body); break;
    }
    default: break;
    }
    if(path[0]) root=request(w,m,path);
    if(!root) {
        if(cmd.op==Op::Logout) clearAccount(m,AccountState::Unknown);
        return;
    }
    auto *data=cJSON_GetObjectItemCaseSensitive(root,"data");
    if(isVideoPage(cmd.op)||cmd.op==Op::Folders) {
        m.count=0; m.page=std::max(1,static_cast<int>(number(data,"page"))); m.more=flag(data,"has_more");
        auto *items=cJSON_GetObjectItemCaseSensitive(data,"items");
        cJSON *item;
        cJSON_ArrayForEach(item,items) {
            if(m.count==PageSize) break;
            auto &row=m.rows[m.count++]; row={};
            if(cmd.op==Op::Folders) { row.folder=static_cast<uint64_t>(number(item,"id")); row.count=static_cast<unsigned>(number(item,"count")); text(row.video.title,sizeof(row.video.title),str(item,"title")); }
            else readVideo(row.video,item);
        }
        if(cJSON_IsArray(items)&&m.page==cmd.page) w.browse.remember(cmd,m,esp_timer_get_time());
    } else if(cmd.op==Op::Comments||cmd.op==Op::CommentReplies) {
        if(cmd.op==Op::CommentReplies&&strcmp(cmd.root_id,str(data,"root"))) {
            text(m.error,sizeof(m.error),"回复主题与请求不符"); cJSON_Delete(root); return;
        }
        m.comment_count=0; m.page=std::max(1,static_cast<int>(number(data,"page"))); m.more=flag(data,"has_more");
        m.comment_sort=cmd.value;
        text(m.comments_bvid,sizeof(m.comments_bvid),cmd.bvid);
        text(m.comments_root,sizeof(m.comments_root),cmd.root_id);
        m.comments_page=m.page;
        const auto *items=cJSON_GetObjectItemCaseSensitive(data,"items");
        cJSON *item;
        cJSON_ArrayForEach(item,items) {
            if(m.comment_count==PageSize) break;
            auto &comment=m.comments[m.comment_count++]; comment={};
            const char *id=str(item,"id"); if(validCommentId(id)) text(comment.id,sizeof(comment.id),id);
            text(comment.author,sizeof(comment.author),str(item,"author"));
            readPicture(comment.avatar,item);
            text(comment.message,sizeof(comment.message),str(item,"text"));
            readImages(comment.images,item);
            comment.author_mid=static_cast<uint64_t>(number(item,"author_mid"));
            comment.likes=static_cast<unsigned>(number(item,"likes"));
            comment.replies=static_cast<unsigned>(number(item,"replies"));
        }
    } else if(cmd.op==Op::HotSearch||cmd.op==Op::AnimeSchedule) {
        m.catalog_count=0;
        const auto *items=cJSON_GetObjectItemCaseSensitive(data,"items");
        cJSON *item;
        cJSON_ArrayForEach(item,items) {
            if(m.catalog_count==CatalogSize) break;
            auto &record=m.catalog[m.catalog_count]; record={};
            if(cmd.op==Op::HotSearch) {
                text(record.title,sizeof(record.title),str(item,"label"));
                text(record.detail,sizeof(record.detail),str(item,"keyword"));
                if(!record.detail[0]) continue;
                if(!record.title[0]) text(record.title,sizeof(record.title),record.detail);
            } else {
                text(record.title,sizeof(record.title),str(item,"title"));
                text(record.detail,sizeof(record.detail),str(item,"episode"));
                text(record.airdate,sizeof(record.airdate),str(item,"date"));
                text(record.airtime,sizeof(record.airtime),str(item,"time"));
                record.season=static_cast<uint64_t>(number(item,"season_id")); record.published=flag(item,"published");
                if(!record.title[0]||!record.season) continue;
            }
            ++m.catalog_count;
        }
    } else if(cmd.op==Op::Author) {
        m.author_mid=static_cast<uint64_t>(number(data,"mid"));
        text(m.author_name,sizeof(m.author_name),str(data,"name"));
        readPicture(m.author_avatar,data);
        text(m.author_description,sizeof(m.author_description),str(data,"description"));
    } else if(cmd.op==Op::Detail) {
        readVideo(m.selected,data); m.part_count=0;
        text(m.selected_description,sizeof(m.selected_description),str(data,"description"));
        m.selected_views=m.selected.views<0?0:static_cast<uint64_t>(m.selected.views);
        readPicture(m.selected_avatar,data,"author_avatar");
        m.selected_likes=statCount(data,"like_count");m.selected_coins=statCount(data,"coin_count");
        m.selected_favorites=statCount(data,"favorite_count");m.selected_shares=statCount(data,"share_count");
        m.selected_replies=statCount(data,"reply_count");m.selected_danmaku=m.selected.danmaku;
        auto *parts=cJSON_GetObjectItemCaseSensitive(data,"pages"); cJSON *item;
        cJSON_ArrayForEach(item,parts) {
            if(m.part_count==PartCount) break;
            auto &part=m.parts[m.part_count++]; part={}; part.cid=static_cast<uint64_t>(number(item,"cid")); part.duration=number(item,"duration"); text(part.title,sizeof(part.title),str(item,"title"));
        }
    } else if(cmd.op==Op::Qr) {
        const char *id=str(data,"login_id"), *url=str(data,"qr_url");
        if(id[0]&&strlen(id)<sizeof(m.login_id)&&url[0]&&strlen(url)<sizeof(m.qr_url)) {
            text(m.login_id,sizeof(m.login_id),id); text(m.qr_url,sizeof(m.qr_url),url); text(m.qr_status,sizeof(m.qr_status),"waiting");
            const double ttl=number(data,"expires_in");
            m.qr_deadline_us=esp_timer_get_time()+static_cast<int64_t>(ttl>0&&ttl<=180?ttl:180)*1000000;
        } else text(m.error,sizeof(m.error),"未取得登录二维码，请重试");
    } else if(cmd.op==Op::PollQr) {
        const char *status=str(data,"status");
        if(!strcmp(status,"confirmed")) clearAccount(m,AccountState::SignedIn);
        else if(!strcmp(status,"expired")) checkExpiredQr(w,m);
        else if(!strcmp(status,"waiting")||!strcmp(status,"scanned")) text(m.qr_status,sizeof(m.qr_status),status);
        else text(m.error,sizeof(m.error),"暂未收到有效扫码状态，正在重试");
    } else if(cmd.op==Op::Logout) {
        if(cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(data,"logged_in"))) {
            clearAccount(m,AccountState::SignedOut); text(m.error,sizeof(m.error),"已退出B站登录");
        } else {
            clearAccount(m,AccountState::Unknown); text(m.error,sizeof(m.error),"未能确认退出结果，请刷新");
        }
    }
    else if(cmd.op==Op::Favorite) text(m.error,sizeof(m.error),cmd.value?"已从收藏夹移除":"已添加到收藏夹");
    else if(cmd.op==Op::WatchLaterWrite) text(m.error,sizeof(m.error),cmd.value?"已从稍后再看移除":"已加入稍后再看");
    cJSON_Delete(root);
}
} // namespace

namespace {
constexpr int64_t BrowseLifetimeUs=120LL*1000000;
bool cacheableList(Op op) {
    // History changes during playback. Always fetch it when the user opens it.
    return op==Op::Folders||(isVideoPage(op)&&op!=Op::History);
}
uint64_t listOwner(const Command &cmd) {
    return cmd.op==Op::Favorites?cmd.folder:cmd.op==Op::AuthorVideos?cmd.author_mid:0;
}
const char *listKey(const Command &cmd) {
    return cmd.op==Op::Search?cmd.text:cmd.op==Op::Related?cmd.bvid:"";
}
}
BrowseCache::~BrowseCache() { clear(); }
void BrowseCache::clear(bool keepPublicFeed) {
    profile_expires=0;
    for(auto &p:pages) {
        if(!p||(keepPublicFeed&&p->op==Op::Feed)) continue;
        heap_caps_free(p); p=nullptr;
    }
}
bool BrowseCache::restore(const Command &cmd,Model &m,int64_t now) {
    if(cmd.op==Op::Me) {
        if(cmd.force_refresh) profile_expires=0;
        return now<profile_expires&&(m.account==AccountState::SignedIn||m.account==AccountState::SignedOut);
    }
    if(!cacheableList(cmd.op)) return false;
    const uint64_t owner=listOwner(cmd);
    const char *key=listKey(cmd);
    for(auto p:pages) {
        if(!p||p->op!=cmd.op||p->page!=cmd.page||p->owner!=owner||strcmp(p->key,key)) continue;
        if(cmd.force_refresh) p->expires=0;
        if(now>=p->expires) return false;
        std::copy_n(p->rows,p->count,m.rows);
        m.count=p->count; m.more=p->more; m.page=p->page;
        p->last_used=now;
        return true;
    }
    return false;
}
void BrowseCache::remember(const Command &cmd,const Model &m,int64_t now) {
    if(m.error[0]) return;
    if(cmd.op==Op::Me) {
        if(m.account==AccountState::SignedIn||m.account==AccountState::SignedOut) profile_expires=now+BrowseLifetimeUs;
        return;
    }
    if(!cacheableList(cmd.op)||m.count>PageSize) return;
    const uint64_t owner=listOwner(cmd);
    const char *key=listKey(cmd);
    Page **slot=&pages[0];
    for(auto &p:pages) {
        if(p&&p->op==cmd.op&&p->page==cmd.page&&p->owner==owner&&!strcmp(p->key,key)) { slot=&p; break; }
        if(!p||(*slot&&p->last_used<(*slot)->last_used)) slot=&p;
    }
    if(!*slot) {
        auto *memory=heap_caps_malloc(sizeof(Page),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
        if(!memory) return;
        *slot=new(memory) Page{};
    }
    auto &p=**slot;
    p.op=cmd.op; p.page=cmd.page; p.owner=owner; text(p.key,sizeof(p.key),key); p.count=m.count; p.more=m.more;
    p.expires=now+BrowseLifetimeUs; p.last_used=now;
    std::copy_n(m.rows,m.count,p.rows);
}

Worker::~Worker() {
    closeBrowseHttp();
    if(queue) vQueueDelete(queue);
    if(mutex) vSemaphoreDelete(mutex);
    for(auto *p:pixels) heap_caps_free(p);
    volatile char *p=token; for(size_t i=0;i<sizeof(token);++i) p[i]=0;
}
void Worker::closeBrowseHttp() {
    if(browse_http) esp_http_client_cleanup(browse_http);
    browse_http=nullptr;browse_http_until=0;
}
std::shared_ptr<Worker> Worker::create(const BiliMediaHooks &hooks) {
    void *raw=heap_caps_calloc(1,sizeof(Worker),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    if(!raw) return {};
    auto state=std::shared_ptr<Worker>(new(raw) Worker,[](Worker *w){w->~Worker();heap_caps_free(w);});
    state->hooks=hooks; state->mutex=xSemaphoreCreateMutex(); state->queue=xQueueCreate(2,sizeof(Command));
    if(!state->mutex||!state->queue) return {};
    state->covers=CoverStore::create(); // Optional: list actions work without covers.
    void *holder=heap_caps_malloc(sizeof(std::shared_ptr<Worker>),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    if(!holder) return {};
    new(holder) std::shared_ptr<Worker>(state);
    if(xTaskCreateWithCaps(task,"bili_control",12288,holder,3,nullptr,MALLOC_CAP_SPIRAM)!=pdPASS) {
        static_cast<std::shared_ptr<Worker> *>(holder)->~shared_ptr(); heap_caps_free(holder); return {};
    }
    return state;
}
bool Worker::submit(const Command &cmd) {
    if(stop.load()||!queue) return false;
    const bool download=cmd.op==Op::OfflineDownload;
    if(download) {
        if(offline_active.exchange(true)) return false;
        offline_cancel.store(false);
    }
    if(xQueueSend(queue,&cmd,0)==pdTRUE) return true;
    if(download) offline_active.store(false);
    return false;
}
bool Worker::copy(Model &out) {
    if(xSemaphoreTake(mutex,0)!=pdTRUE) return false;
    if(out.revision!=model.revision) out=model;
    xSemaphoreGive(mutex);
    return true;
}
bool Worker::copyDanmaku(std::shared_ptr<const DanmakuBatch> &out) {
    if(xSemaphoreTake(mutex,0)!=pdTRUE) return false;
    auto batch=danmaku;
    xSemaphoreGive(mutex);
    out=std::move(batch);
    return true;
}
CoverPtr Worker::copyOfflineCover(const char *bvid,uint64_t cid) {
    if(xSemaphoreTake(mutex,0)!=pdTRUE) return {};
    CoverPtr result=cid==offline_cover_cid&&!strcmp(bvid,offline_cover_bvid)?offline_cover:nullptr;
    xSemaphoreGive(mutex);
    return result;
}
esp_err_t Worker::frame(const hosino_media_video_frame_t *frame,void *context) {
    auto &w=*static_cast<Worker *>(context);
    if(!frame||!w.frames.load()||w.stop.load()||!w.foreground.load()) return ESP_OK;
    if(!frame->data) return ESP_ERR_INVALID_ARG;
    if(frame->width>480||frame->height>480||!frame->width||!frame->height||frame->stride_bytes!=frame->width*2U||frame->bytes<frame->width*frame->height*2U) return ESP_ERR_INVALID_SIZE;
    if(xSemaphoreTake(w.mutex,pdMS_TO_TICKS(10))!=pdTRUE) return ESP_OK;
    const int target=w.displayed==0?1:0;
    const size_t bytes=frame->width*frame->height*2U;
    // Only the non-displayed slot may return to the decoder. Keep the swap and
    // publication under the same lock as GUI adoption, including on seek/exit.
    const bool exchanged=hosino_media_exchange_video_frame(frame->owner,frame->data,bytes,
                                                           &w.pixels[target],&w.capacity[target]);
    if(!exchanged) {
        if(w.capacity[target]<bytes) {
            auto *replacement=static_cast<uint8_t *>(heap_caps_aligned_alloc(64,bytes,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
            if(!replacement) { xSemaphoreGive(w.mutex); return ESP_ERR_NO_MEM; }
            heap_caps_free(w.pixels[target]); w.pixels[target]=replacement; w.capacity[target]=bytes;
        }
        memcpy(w.pixels[target],frame->data,bytes);
    }
    w.width[target]=frame->width; w.height[target]=frame->height; w.pending=target;
    xSemaphoreGive(w.mutex); return ESP_OK;
}
void Worker::task(void *argument) {
    auto *holder=static_cast<std::shared_ptr<Worker> *>(argument);
    std::shared_ptr<Worker> state=*holder; holder->~shared_ptr(); heap_caps_free(holder);
    auto &w=*state;
    auto *m=static_cast<Model *>(heap_caps_calloc(1,sizeof(Model),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
    if(!m) { w.done.store(true); state.reset(); vTaskDeleteWithCaps(nullptr); return; }
    new(m) Model; loadConfig(w,*m); commit(w,*m);
    Pending pending; Command cmd; int64_t lastPoll=0;
    bool moreCovers=false,profileRequested=false;
    while(!w.stop.load()) {
        if(!w.foreground.load()) {
            w.closeBrowseHttp();
            if(w.covers) {w.covers->disable();w.covers->closeHttp();}
            moreCovers=false;
            xQueueReset(w.queue);
            w.offline_active.store(false);
            pending.active=false; pending.local={};
            if(w.media_active||m->session_id[0]||m->playback_serial) {
                m->playback_serial=0;
                stopMedia(w,*m); commit(w,*m);
            }
            if(!w.media_active&&xSemaphoreTake(w.mutex,pdMS_TO_TICKS(10))==pdTRUE) {
                if(w.displayed<0) for(unsigned i=0;i<2;++i) { heap_caps_free(w.pixels[i]);w.pixels[i]=nullptr;w.capacity[i]=0; }
                xSemaphoreGive(w.mutex);
            }
            vTaskDelay(pdMS_TO_TICKS(100)); continue;
        }
        if(w.browse_http&&esp_timer_get_time()>=w.browse_http_until) w.closeBrowseHttp();
        if(xQueueReceive(w.queue,&cmd,moreCovers?0:pdMS_TO_TICKS(80))==pdTRUE) {
            if(w.covers) w.covers->closeHttp();
            if(cmd.op==Op::DirectHistory&&cmd.value==-99) {
                const auto old=m->direct;
                if(!old||old->page!=1||old->peer!=cmd.author_mid||old->account!=cmd.folder||
                   m->mid!=cmd.folder||w.media_active||pending.active)continue;
                m->error[0]=0;
                directRequest(w,*m,cmd);
                if(m->mid!=cmd.folder) {commit(w,*m);continue;}
                const auto now=m->direct;
                if(!now||m->error[0]){m->direct=old;m->error[0]=0;continue;}
                bool changed=old->count!=now->count||strcmp(now->latest,old->latest)||
                    old->pinned!=now->pinned||old->muted!=now->muted;
                for(unsigned i=0;!changed&&i<now->count;i++){
                    const auto &a=now->rows[i];const auto &b=old->rows[i];
                    changed=strcmp(a.id,b.id)||strcmp(a.kind,b.kind)||strcmp(a.text,b.text)||a.can_recall!=b.can_recall;
                }
                if(!changed)m->direct=old;
                else {m->completed_serial=cmd.serial;commit(w,*m);}
                continue;
            }
            if(isVideoPage(cmd.op)||cmd.op==Op::Folders) { m->count=0; m->more=false; m->page=cmd.page; }
            if(cmd.op==Op::Comments||cmd.op==Op::CommentReplies) {
                m->comment_count=0; m->more=false; m->page=cmd.page; m->comments_page=0;
                m->comments_bvid[0]=m->comments_root[0]=0;
            }
            if(cmd.op==Op::HotSearch||cmd.op==Op::AnimeSchedule) m->catalog_count=0;
            if(cmd.op==Op::Extra) {
                m->extra_kind=ExtraKind::None; m->extra_count=0; m->more=false;
                m->extra_document[0]=0;
                m->extra_original[0]=0;
                for(auto &image:m->extra_images) image[0]=0;
            }
            m->busy=true; commit(w,*m); execute(w,*m,pending,cmd); memset(cmd.token,0,sizeof(cmd.token));
            if(cmd.op==Op::DirectSend)memset(cmd.text,0,sizeof(cmd.text));
            if(cmd.op==Op::Configure)profileRequested=false;
            if(cmd.op==Op::OfflineDownload) w.offline_active.store(false);
            m->completed_serial=cmd.serial; m->busy=false; commit(w,*m);
            // Publish the feed before the profile lookup. Never turn a profile
            // failure into a feed error, and leave foreground commands first.
            if(!profileRequested&&cmd.op==Op::Feed&&m->configured&&m->count&&!m->error[0]&&
               m->account==AccountState::Unknown&&w.foreground.load()&&!w.stop.load()&&
               !pending.active&&!w.media_active&&uxQueueMessagesWaiting(w.queue)==0) {
                profileRequested=true;
                fetchAccount(w,*m);
                m->error[0]=0;
                if(m->account==AccountState::SignedIn||m->account==AccountState::SignedOut) {
                    Command profile;profile.op=Op::Me;
                    w.browse.remember(profile,*m,esp_timer_get_time());
                    commit(w,*m);
                }
            }
        }
        if(pending.active&&esp_timer_get_time()>=pending.next) { pollPlayback(w,*m,pending); commit(w,*m); }
        if(w.vod_pause_until&&esp_timer_get_time()>=w.vod_pause_until) {
            releasePausedVod(w,*m); commit(w,*m);
        }
        if(w.media_active&&!w.vod_pause_until&&m->media_state!=HOSINO_MEDIA_ERROR&&esp_timer_get_time()-lastPoll>=200000&&w.hooks.snapshot) {
            BiliMediaSnapshot snapshot;
            esp_err_t error=w.hooks.snapshot(w.hooks.context,snapshot);
            if(error==ESP_OK) error=snapshot.error;
            if(error!=ESP_OK||snapshot.state==HOSINO_MEDIA_ERROR) {
                if(pending.local.stage!=LocalSeekStage::Idle) {
                    m->position=pending.local.position;
                    m->seek_serial=pending.local.serial;
                    pending.local={};
                }
                snprintf(m->error,sizeof(m->error),"播放错误：%s",esp_err_to_name(error==ESP_OK?ESP_FAIL:error));
                playbackError(w,*m);
            } else {
                m->media_state=snapshot.state; m->position=m->source_start+snapshot.position_ms/1000.0;
                m->paused=snapshot.state==HOSINO_MEDIA_PAUSED;
                m->playing=snapshot.state==HOSINO_MEDIA_PLAYING||snapshot.state==HOSINO_MEDIA_OPENING;
                if(m->media_source==MediaSource::Offline) {
                    if(snapshot.duration_ms) m->duration=snapshot.duration_ms/1000.0;
                    updateLocalSeek(w,*m,pending,snapshot);
                }
            }
            commit(w,*m);
            lastPoll=esp_timer_get_time();
        }
        // Same worker owns both API/media control and cover HTTP. Commands
        // always win; a cover cannot overlap a playback's TLS connection.
        moreCovers=false;
        if(w.covers&&!pending.active&&!w.media_active&&!m->busy&&uxQueueMessagesWaiting(w.queue)==0) {
            moreCovers=w.covers->service([](void *context) {
                auto &worker=*static_cast<Worker *>(context);
                return !worker.stop.load()&&worker.foreground.load()&&
                    !worker.media_active&&uxQueueMessagesWaiting(worker.queue)==0;
            },&w,[](void *context){static_cast<Worker *>(context)->closeBrowseHttp();});
        }
    }
    pending.active=false;
    if(w.covers) w.covers->disable();
    do { stopMedia(w,*m); if(w.media_active) vTaskDelay(pdMS_TO_TICKS(100)); } while(w.media_active);
    if(xSemaphoreTake(w.mutex,portMAX_DELAY)==pdTRUE) {
        if(w.displayed<0) for(unsigned i=0;i<2;++i) { heap_caps_free(w.pixels[i]);w.pixels[i]=nullptr;w.capacity[i]=0; }
        xSemaphoreGive(w.mutex);
    }
    m->~Model(); heap_caps_free(m);
    w.done.store(true); state.reset(); vTaskDeleteWithCaps(nullptr);
}
} // namespace esp_brookesia::apps::bili
