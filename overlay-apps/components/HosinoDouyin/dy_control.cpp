// SPDX-License-Identifier: Apache-2.0
#include "dy_control.hpp"
#include "dy_media.h"
#include "hosino_bili_config_store.h"
#include "hosino_chat_display.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "cJSON.h"
#include <algorithm>
#include <atomic>
#include <memory>
#include <cstring>
#include <cstdio>
#include <new>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

namespace dy {
namespace {
constexpr const char *profiles[]={"standard","lite","clear"};
constexpr const char *tabs[]={"recommend","following","picks","search","saved","history","author","comments","hot",
                              "new","real","comic","ai","prestige","local","episodes","account",
                              "me","my_posts","my_likes","my_favorites","my_history",
                              "cloud_history","cloud_favorites","cloud_likes"};
static_assert(sizeof(tabs)/sizeof(tabs[0])==static_cast<unsigned>(Tab::CloudLikes)+1);
bool personal(Tab tab){return tab>=Tab::Me&&tab<=Tab::MyHistory;}
bool cloudTab(Tab tab){return tab>=Tab::CloudHistory&&tab<=Tab::CloudLikes;}
constexpr size_t cap=16*1024;
// Only public, unfiltered first pages may bypass a request. No profiles,
// histories, searches, comments, media credentials or stream URLs are cached.
struct FeedPage {
    int64_t expires=0;
    Item rows[16]{};
    int count=0;
    bool more=false;
};
struct PosterBatch {
    char ids[PosterSlots][20]{};
    int count=0,first=0;
};
struct State {
    SemaphoreHandle_t lock;
    std::atomic<bool> on{false},running{false},wantPause{false};
    std::atomic<int> level{-1};
    std::atomic<uint32_t> desired{0};
    std::atomic<uint32_t> readingComments{0};
    std::atomic<uint32_t> generation{0};
    Command request{}, extra{};
    int64_t requestAt=0,extraAt=0;
    FeedPage hot{},picks{};
    bool pending=false, auxiliary=false;
    Model published{}, work{};
    bili_provision_config_t config{};
    char body[cap+1]{};
    char base[280]{};
    uint8_t *posters[PosterSlots]{};
    PosterBatch batch{};
    uint32_t posterSerial=0;
    uint8_t loginQr[LoginQrBytes]{};
    uint32_t loginQrSerial=0;
    int64_t loginQrExpires=0;
    // Caller holds lock. Never retain a code across distinct requests.
    void clearLoginQr(){
        if(loginQrSerial)bili_provision_clear(loginQr,sizeof(loginQr));
        loginQrSerial=0;loginQrExpires=0;
    }
    void clearPosters(){
        for(auto &p:posters){heap_caps_free(p);p=nullptr;}
        posterSerial=0;
    }
    bool current(uint32_t n) const { return on.load() && desired.load()==n; }
    void publish() {
        xSemaphoreTake(lock,portMAX_DELAY);
        if(current(work.serial)) {
            work.revision=published.revision+1;
            published.readFrom(work);
        }
        xSemaphoreGive(lock);
    }
};
State *worker;
using Json=std::unique_ptr<cJSON,decltype(&cJSON_Delete)>;
const char *str(const cJSON *j,const char *key){
    auto *v=cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(j,key));return v?v:"";
}
uint32_t number(const cJSON *j,const char *k){
    const auto *v=cJSON_GetObjectItemCaseSensitive(j,k);
    return cJSON_IsNumber(v)&&v->valuedouble>0&&v->valuedouble<1e8?static_cast<uint32_t>(v->valuedouble):0;
}
bool valid(const char *id){return strlen(id)==19&&strspn(id,"0123456789")==19;}
void item(Item &out,const cJSON *v){
    strlcpy(out.id,str(v,"id"),sizeof(out.id));
    hosino_chat_format_display(out.title,sizeof(out.title),str(v,"title"));
    hosino_chat_format_display(out.author,sizeof(out.author),str(v,"author"));
    strlcpy(out.likes,str(v,"likes"),sizeof(out.likes));out.ms=number(v,"ms");
    out.number=std::min<uint32_t>(65535,number(v,"number"));out.total=std::min<uint32_t>(65535,number(v,"total"));
    out.playable=!cJSON_IsFalse(cJSON_GetObjectItem(v,"playable"));
    out.saved=cJSON_IsTrue(cJSON_GetObjectItem(v,"saved"));out.preview=cJSON_IsTrue(cJSON_GetObjectItem(v,"preview"));
    out.local=cJSON_IsTrue(cJSON_GetObjectItem(v,"local"));
    out.web=cJSON_IsTrue(cJSON_GetObjectItem(v,"web"));
    out.licensed=cJSON_IsTrue(cJSON_GetObjectItem(v,"licensed"));
    out.retryable=cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(v,"retryable"));
    out.origin=EpisodeOrigin::Unknown;out.availability=Availability::Unknown;out.canCheckFull=false;
    const char *vid=str(v,"vid");
    if(strlen(vid)<sizeof(out.vid)&&strspn(vid,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-")==strlen(vid))
        strlcpy(out.vid,vid,sizeof(out.vid));
    else out.vid[0]=0;
}
template<class T,size_t N>
bool episodeEnum(const cJSON *j,const char *key,T &out,const char *const (&names)[N]){
    const auto *v=cJSON_GetObjectItemCaseSensitive(j,key);
    if(!v){out=T::Unknown;return true;}
    if(!cJSON_IsString(v))return false;
    for(size_t i=0;i<N;i++)if(!strcmp(v->valuestring,names[i])){
        out=static_cast<T>(i+1);return true;
    }
    return false;
}
bool episodeInfo(Item &ep,const cJSON *row){
    static constexpr const char *origins[]={"mobile","web","local","licensed","catalogue"};
    static constexpr const char *states[]={"full","preview","retry","listed","restricted","unavailable","protected"};
    const auto *vid=cJSON_GetObjectItemCaseSensitive(row,"vid");
    const char *const flags[]={"playable","preview","retryable","licensed","web","can_check_full"};
    for(auto key:flags){
        const auto *v=cJSON_GetObjectItemCaseSensitive(row,key);
        if(v&&!cJSON_IsBool(v))return false;
    }
    item(ep,row);
    // An invalid known ID must not silently turn into an anonymous listing.
    if((vid&&(!cJSON_IsString(vid)||strcmp(ep.vid,vid->valuestring)))||
       !episodeEnum(row,"origin",ep.origin,origins)||
       !episodeEnum(row,"availability",ep.availability,states))return false;
    ep.playable=cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(row,"playable"));
    ep.canCheckFull=cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(row,"can_check_full"));
    if(ep.canCheckFull&&(!ep.playable||!ep.preview||ep.local))return false;
    if(ep.origin==EpisodeOrigin::Catalogue&&ep.playable)return false;
    if(ep.origin==EpisodeOrigin::Licensed)ep.licensed=true;
    switch(ep.availability){
    // Old bridges did not identify an origin. A mobile listing alone cannot
    // confirm that the corresponding device stream has been checked.
    case Availability::Unknown:return !ep.playable||ep.origin!=EpisodeOrigin::Mobile;
    case Availability::Full:return ep.playable&&!ep.preview&&!ep.retryable;
    case Availability::Preview:return ep.playable&&ep.preview;
    case Availability::Retry:
        if(cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(row,"retryable")))return false;
        ep.retryable=true;
        return !ep.playable&&!ep.preview;
    default:return !ep.playable&&!ep.preview&&!ep.retryable;
    }
}
PlayIssue dramaPlayIssue(const char *why){
    if(!strcmp(why,"account_required")||!strcmp(why,"verification_required"))return PlayIssue::Account;
    if(!strcmp(why,"expired")||!strcmp(why,"official_only")||!strcmp(why,"not_found")||
       !strcmp(why,"license_invalid"))return PlayIssue::Refresh;
    return PlayIssue::None;
}
const char *dramaLimitMessage(const char *why){
    if(!strcmp(why,"too_long"))return "本集时长超过播放上限";
    if(!strcmp(why,"too_many_pixels"))return "本集分辨率超过播放上限";
    if(!strcmp(why,"encoded_too_large"))return "转码文件过大，请切换流畅画质";
    if(!strcmp(why,"source_too_large"))return "本集源文件过大，暂时无法播放";
    return nullptr;
}
void streamPath(char *url,size_t capacity,const char *base,const char *id,const char *profile,uint32_t seek){
    if(seek)snprintf(url,capacity,"%s/v1/streams/%s-%s-%lu.flv",base,id,profile,(unsigned long)seek);
    else snprintf(url,capacity,"%s/v1/streams/%s-%s.flv",base,id,profile);
}
// The bridge pages by *row*, not episode number. A resume lookup for #37
// might therefore return offset 15, even when cmd.offset was 30. Keep that
// half, fetch offset 0 without the locator, then publish the group atomically.
// Neither the JSON tree nor a second Model is retained between requests.
struct EpisodeGroup {
    static constexpr int Half=15, Limit=4096;
    static_assert(EpisodePageSize==2*Half);
    enum Result { Invalid, Continue, Complete };
    int offset;
    uint32_t locate;
    int received=0;
    bool tailFirst=false;
    explicit EpisodeGroup(const Command &cmd):
        offset(cmd.offset/EpisodePageSize*EpisodePageSize),locate(cmd.requestId){}

    static bool bounded(const cJSON *v,int low){
        return cJSON_IsNumber(v)&&v->valueint>=low&&v->valueint<=Limit&&v->valuedouble==v->valueint;
    }
    Result accept(Model &m,const Command &cmd,const cJSON *j){
        const auto *data=cJSON_GetObjectItemCaseSensitive(j,"series");
        const auto *totalField=cJSON_GetObjectItemCaseSensitive(data,"total");
        const auto *mobile=cJSON_GetObjectItemCaseSensitive(j,"mobile_count");
        const auto *web=cJSON_GetObjectItemCaseSensitive(j,"web_count");
        static constexpr const char *catalogues[]={"mobile","web","local","merged"};
        Catalogue catalogue{};
        const auto *array=cJSON_GetObjectItemCaseSensitive(j,"items");
        const auto *start=cJSON_GetObjectItemCaseSensitive(j,"offset");
        const auto *next=cJSON_GetObjectItemCaseSensitive(j,"more");
        const int n=cJSON_GetArraySize(array);
        if(strcmp(str(j,"tab"),"episodes")||strcmp(str(data,"id"),cmd.query)||
           !cJSON_IsNumber(start)||!cJSON_IsArray(array)||!cJSON_IsBool(next)||
           n>EpisodePageSize||(totalField&&!bounded(totalField,0))||
           (mobile&&!bounded(mobile,-1))||(web&&!bounded(web,-1))||
           !episodeEnum(j,"catalogue",catalogue,catalogues))return Invalid;
        const int mobileCount=mobile?mobile->valueint:-1, webCount=web?web->valueint:-1;
        if(totalField&&totalField->valueint&&mobileCount>totalField->valueint)return Invalid;
        const int at=start->valueint;
        const bool more=cJSON_IsTrue(next);
        if(start->valuedouble!=at||at<0||at>=Limit||at%Half||at+n>Limit||
           (more&&(at+n>=Limit||(n!=Half&&n!=EpisodePageSize)))||
           (!n&&at)||(received&&(!n||n>Half||at!=offset)))return Invalid;

        const int base=at/EpisodePageSize*EpisodePageSize;
        const int slot=at-base;
        if(slot+n>EpisodePageSize)return Invalid;
        if(!received){
            // The server deliberately falls back to offset zero if a saved
            // location disappeared. Any other unexpected offset is stale.
            if(!locate&&at!=offset&&at!=0)return Invalid;
            m.offset=base;
            item(m.current,data);
            m.mobileCount=mobileCount;m.webCount=webCount;m.catalogue=catalogue;
            m.saved=m.current.saved;
            strlcpy(m.account,str(j,"account"),sizeof(m.account));
            hosino_chat_format_display(m.intro,sizeof(m.intro),str(j,"intro"));
            tailFirst=slot!=0;
        }else if(m.offset!=base||strcmp(m.account,str(j,"account"))||
                 m.current.total!=number(data,"total")||
                 m.mobileCount!=mobileCount||m.catalogue!=catalogue||
                 m.current.local!=bool(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(data,"local")))||
                 (tailFirst&&(n!=Half||!more)))return Invalid;
        // The signed-in website may have been unavailable for one half.
        if(webCount>=0)m.webCount=webCount;

        int count=0;
        bool found=false;
        cJSON *row=nullptr;
        cJSON_ArrayForEach(row,array){
            const auto *num=cJSON_GetObjectItemCaseSensitive(row,"number");
            const char *id=str(row,"id");
            if(!valid(id)||*id=='0'||!cJSON_IsNumber(num)||num->valuedouble!=num->valueint||
               num->valueint<1||num->valueint>Limit||
               (m.current.total&&num->valueint>m.current.total))return Invalid;
            Item &ep=m.rows[slot+count++];
            if(!episodeInfo(ep,row))return Invalid;
            if(ep.number==locate)found=true;
        }
        if(locate&&at&&!found)return Invalid;
        if(!received||!tailFirst)m.more=more;
        if(!received&&(tailFirst||(more&&n==Half))){
            received=n;
            offset=base+(tailFirst?0:Half);
            locate=0;
            return Continue;
        }
        const int total=n+received;
        for(int i=0;i<total;++i){
            if(i&&m.rows[i].number<=m.rows[i-1].number)return Invalid;
            for(int k=0;k<i;++k)if(!strcmp(m.rows[i].id,m.rows[k].id))return Invalid;
        }
        m.count=total;
        m.state=Status::Listed;
        return Complete;
    }
};
// Keep account feeds separate from the paired watch's own saved/history
// endpoints, and require the returned page to match the user's selection.
bool profilePage(Model &out,const Command &cmd,const cJSON *j){
    const auto *profile=cJSON_GetObjectItemCaseSensitive(j,"profile");
    const auto *offset=cJSON_GetObjectItemCaseSensitive(j,"offset");
    const auto *array=cJSON_GetObjectItemCaseSensitive(j,"items");
    const auto *more=cJSON_GetObjectItemCaseSensitive(j,"more");
    const bool me=cmd.tab==Tab::Me;
    if(!cJSON_IsObject(profile)||strcmp(str(j,"tab"),tabs[static_cast<unsigned>(cmd.tab)])||
       (offset&&(!cJSON_IsNumber(offset)||offset->valuedouble!=cmd.offset))||
       (!me&&(!offset||!cJSON_IsArray(array)||!cJSON_IsBool(more)))||
       (array&&(!cJSON_IsArray(array)||cJSON_GetArraySize(array)>(me?0:ProfilePageSize))))return false;
    // A malformed row should never be coerced into a streamable work.
    cJSON *entry=nullptr;
    cJSON_ArrayForEach(entry,array){
        const char *id=str(entry,"id");
        if(!valid(id)||id[0]=='0'||!cJSON_IsBool(cJSON_GetObjectItemCaseSensitive(entry,"playable")))return false;
    }
    auto &p=out.profile;
    hosino_chat_format_display(p.nickname,sizeof(p.nickname),str(profile,"nickname"));
    hosino_chat_format_display(p.signature,sizeof(p.signature),str(profile,"signature"));
    hosino_chat_format_display(p.following,sizeof(p.following),str(profile,"following"));
    hosino_chat_format_display(p.followers,sizeof(p.followers),str(profile,"followers"));
    hosino_chat_format_display(p.liked,sizeof(p.liked),str(profile,"liked"));
    hosino_chat_format_display(p.works,sizeof(p.works),str(profile,"works"));
    out.offset=cmd.offset;
    out.count=0;
    cJSON_ArrayForEach(entry,array)item(out.rows[out.count++],entry);
    out.more=!me&&cmd.offset<ProfileMaxOffset&&cJSON_IsTrue(more);
    out.state=Status::Listed;
    return true;
}
// Account lists are private, independent from the watch's own history and
// saved series. The numbers are hints for a later episode lookup, never proof
// that an item may be played. Validate the whole batch before exposing a row.
bool cloudRequest(const Command &cmd){
    return cmd.drama&&cmd.op==Op::Feed&&cloudTab(cmd.tab)&&!*cmd.query&&
           cmd.offset>=0&&cmd.offset<=CloudMaxOffset&&!(cmd.offset%PosterSlots);
}
bool cloudPage(Model &out,const Command &cmd,const cJSON *j){
    if(!cloudRequest(cmd)||strcmp(str(j,"status"),"ready")||
       strcmp(str(j,"tab"),tabs[static_cast<unsigned>(cmd.tab)])||
       strcmp(str(j,"account"),"signed_in")||cJSON_GetObjectItemCaseSensitive(j,"error"))return false;
    const auto *offset=cJSON_GetObjectItemCaseSensitive(j,"offset");
    const auto *array=cJSON_GetObjectItemCaseSensitive(j,"items");
    const auto *more=cJSON_GetObjectItemCaseSensitive(j,"more");
    if(!cJSON_IsNumber(offset)||offset->valuedouble!=cmd.offset||!cJSON_IsArray(array)||
       !cJSON_IsBool(more)||cJSON_GetArraySize(array)>PosterSlots||
       (cJSON_IsTrue(more)&&cJSON_GetArraySize(array)!=PosterSlots))return false;
    auto bounded=[](const cJSON *v,int max){
        return cJSON_IsNumber(v)&&v->valueint>=0&&v->valueint<=max&&v->valuedouble==v->valueint;
    };
    cJSON *row=nullptr;
    cJSON_ArrayForEach(row,array){
        const char *sid=str(row,"id"),*title=str(row,"title");
        const auto *total=cJSON_GetObjectItemCaseSensitive(row,"total");
        const auto *num=cJSON_GetObjectItemCaseSensitive(row,"number");
        const auto *ms=cJSON_GetObjectItemCaseSensitive(row,"ms");
        const auto *vid=cJSON_GetObjectItemCaseSensitive(row,"vid");
        const auto *author=cJSON_GetObjectItemCaseSensitive(row,"author");
        const auto *heat=cJSON_GetObjectItemCaseSensitive(row,"likes");
        const auto *saved=cJSON_GetObjectItemCaseSensitive(row,"saved");
        if(!cJSON_IsObject(row)||!valid(sid)||*sid=='0'||!title[strspn(title," \t\n\r")]||
           !bounded(total,EpisodeGroup::Limit)||(num&&!bounded(num,EpisodeGroup::Limit))||
           (num&&total->valueint&&num->valueint>total->valueint)||
           (ms&&(!bounded(ms,86400000)||(ms->valueint&&(!num||!num->valueint))))||
           (author&&!cJSON_IsString(author))||(heat&&!cJSON_IsString(heat))||
           (saved&&!cJSON_IsBool(saved))||(vid&&!cJSON_IsString(vid)))return false;
        if(vid&&*vid->valuestring){
            const size_t n=strlen(vid->valuestring);
            if(n<6||n>=sizeof(Item::vid)||
               strspn(vid->valuestring,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-")!=n)
                return false;
        }
        const char *const flags[]={"local","preview","licensed","playable","web"};
        for(const char *key:flags){
            const auto *flag=cJSON_GetObjectItemCaseSensitive(row,key);
            if(flag&&!cJSON_IsFalse(flag))return false;
        }
    }
    out.offset=cmd.offset;out.count=0;
    cJSON_ArrayForEach(row,array){
        auto &entry=out.rows[out.count++];
        item(entry,row);entry.playable=false;
    }
    strlcpy(out.account,"signed_in",sizeof(out.account));
    out.more=cmd.offset<CloudMaxOffset&&cJSON_IsTrue(more);
    out.state=Status::Listed;
    return true;
}
const char *cloudError(const char *code){
    if(!strcmp(code,"account_required"))return "请先登录红果账号";
    if(!strcmp(code,"page_unavailable"))return "红果暂未提供此列表，请稍后再试";
    if(!strcmp(code,"source_error"))return "红果账号列表读取失败，请重试";
    if(!strcmp(code,"bad_tab"))return "请更新红果服务后再试";
    if(!strcmp(code,"bad_page"))return "页码无效，请刷新列表";
    return "红果账号数据不匹配，请刷新";
}
void deleteAccountJson(cJSON *j){
    for(auto *v=j?j->child:nullptr;v;v=v->next){
        if(v->string&&!strcmp(v->string,"qr_bits")&&v->valuestring)
            bili_provision_clear(v->valuestring,strlen(v->valuestring));
    }
    cJSON_Delete(j);
}
// Exactly 208x208 mono, no URI prefixes, whitespace, truncated padding or
// variable-size decoder buffers. The 5408-byte payload ends in a single '='.
bool decodeLoginQr(const char *s,uint8_t *out){
    static_assert(LoginQrBytes==5408&&LoginQrBytes%3==2);
    constexpr size_t size=(LoginQrBytes+2)/3*4;
    if(!s||strlen(s)!=size||s[size-1]!='=')return false;
    auto digit=[](unsigned char c)->int{
        if(c>='A'&&c<='Z')return c-'A';
        if(c>='a'&&c<='z')return c-'a'+26;
        if(c>='0'&&c<='9')return c-'0'+52;
        return c=='+'?62:c=='/'?63:-1;
    };
    for(size_t i=0;i<size;i+=4){
        const bool last=i==size-4;
        int a=digit(s[i]),b=digit(s[i+1]),c=digit(s[i+2]),d=last?0:digit(s[i+3]);
        if(a<0||b<0||c<0||d<0||(last&&(c&3)))return false;
        *out++=uint8_t((a<<2)|(b>>4));
        *out++=uint8_t((b<<4)|(c>>2));
        if(!last)*out++=uint8_t((c<<6)|d);
    }
    return true;
}
void accountQr(State &w,const Command &cmd,const cJSON *j){
    if(!cmd.drama||(cmd.op!=Op::Account&&cmd.op!=Op::BeginLogin))return;
    w.work.qrLogin=!strcmp(str(j,"auth_kind"),"qr");
    if(!w.work.qrLogin||!cmd.serial||strcmp(w.work.account,"pending"))return;
    xSemaphoreTake(w.lock,portMAX_DELAY);
    if(w.current(cmd.serial)){
        if(decodeLoginQr(str(j,"qr_bits"),w.loginQr)){
            w.loginQrSerial=cmd.serial;
            // Normally superseded by the next account poll within seconds.
            w.loginQrExpires=esp_timer_get_time()+150000000;
            w.work.qrReady=true;
        }else bili_provision_clear(w.loginQr,sizeof(w.loginQr));
    }
    xSemaphoreGive(w.lock);
}
void fail(State &w,const char *why,bool extra=false){
    if(!extra)w.work.state=Status::Error;
    strlcpy(w.work.message,why,sizeof(w.work.message));w.publish();
}
const char *explain(const char *error){
    if(!strcmp(error,"protected"))return "当前来源受保护，手表暂不支持";
    if(!strcmp(error,"restricted"))return "当前来源暂不可播";
    if(!strcmp(error,"expired"))return "播放凭证已过期，请重新核对";
    if(!strcmp(error,"official_only"))return "当前来源暂不可播，请重新核对";
    if(!strcmp(error,"account_required"))return "请先登录红果，再刷新选集";
    if(!strcmp(error,"license_invalid"))return "授权已变更，请刷新选集";
    if(!strcmp(error,"not_found"))return "暂时找不到这部作品";
    if(!strcmp(error,"source_error"))return "片源暂不可用";
    if(!strcmp(error,"empty"))return "这里暂时没有内容";
    if(!strcmp(error,"no_short_videos"))return "这一批没有短视频";
    if(!strcmp(error,"too_long"))return "视频过长，换一条试试";
    if(!strcmp(error,"verification_required"))return "抖音需要在服务端完成验证";
    if(!strcmp(error,"login_required"))return "请在服务端重新登录抖音";
    if(!strcmp(error,"browser_busy"))return "抖音页面繁忙，请稍后重试";
    if(!strcmp(error,"no_video_links"))return "没有找到可播放的作品";
    if(!strcmp(error,"unpaired"))return "设备配对已失效";
    return "暂时无法加载，点击重试";
}
const char *profileError(const char *code){
    if(!strcmp(code,"profile_unavailable"))return "暂时无法读取抖音个人资料";
    if(!strcmp(code,"section_unavailable"))return "抖音网页暂未提供此列表";
    if(!strcmp(code,"history_disabled"))return "抖音观看历史已关闭";
    if(!strcmp(code,"account_changed"))return "抖音账号已切换，请刷新主页";
    if(!strcmp(code,"browser_timeout"))return "读取抖音主页超时，请重试";
    if(!strcmp(code,"browser_unavailable")||!strcmp(code,"page_unavailable"))return "暂时无法连接抖音主页";
    if(!strcmp(code,"bad_tab"))return "请更新抖音服务后再试";
    if(!strcmp(code,"query"))return "页码无效，请刷新主页";
    if(!strcmp(code,"account_required"))return "请在服务端重新登录抖音";
    if(!strcmp(code,"login_required")||!strcmp(code,"verification_required")||
       !strcmp(code,"browser_busy")||!strcmp(code,"unpaired"))return explain(code);
    return "抖音个人页加载失败，请重试";
}
void encode(const char *s,char *out) {
    const char digits[]="0123456789ABCDEF";
    for(;*s;s++){uint8_t c=*s;*out++='%';*out++=digits[c>>4];*out++=digits[c&15];}
    *out=0;
}
// Durations only. Never log paths, tokens, search text, identifiers or titles.
struct ControlTrace {
    State &w;
    const Command &cmd;
    int64_t begin=esp_timer_get_time(),queued=0,stop=0,connect=0,headers=0,open=0;
    int polls=0,reused=0,errors=0;
    bool cache=false;
    ~ControlTrace(){
        if(cmd.drama||cmd.op==Op::Stop)return;
        ESP_LOGI("dy","ctl serial=%lu op=%u tab=%u total_ms=%ld queue_ms=%ld stop_ms=%ld "
                 "connect_ms=%ld header_ms=%ld open_ms=%ld requests=%d reuse=%d errors=%d cache=%d stale=%d",
                 (unsigned long)cmd.serial,unsigned(cmd.op),unsigned(cmd.tab),
                 (long)((esp_timer_get_time()-begin)/1000),(long)(queued/1000),(long)(stop/1000),
                 (long)(connect/1000),(long)(headers/1000),(long)(open/1000),polls,reused,errors,
                 int(cache),int(!w.current(cmd.serial)));
    }
};
struct Http {
    esp_http_client_handle_t h=nullptr;
    int timeout=3000;
    int64_t expires=0;
    ~Http(){close();}
    void close(){if(h)esp_http_client_cleanup(h);h=nullptr;expires=0;}
    void expire(){if(h&&esp_timer_get_time()>=expires)close();}
    void trim(){
        // mbedTLS uses SPIRAM on this board, but a second socket still takes
        // internal memory. Under pressure release it before audio/video start.
        if(h&&(heap_caps_get_free_size(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT)<32*1024||
               heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT)<12*1024||
               heap_caps_get_free_size(MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT)<512*1024))close();
    }
    int call(State &w,const char *path,bool post,ControlTrace &trace,uint8_t *image=nullptr){
        const auto &cmd=trace.cmd;
        const bool sliced=!post&&(!cmd.drama||cmd.op==Op::Feed||cmd.op==Op::Posters);
        const auto active=[&](){
            return w.current(cmd.serial)&&(cmd.op!=Op::Comments||w.readingComments==cmd.requestId);
        };
        if(!active()){close();return -1;}
        char url[750],auth[208];
        if(snprintf(url,sizeof(url),"%s%s",w.base,path)>=int(sizeof(url)))return -1;
        if(h && esp_http_client_set_url(h,url)!=ESP_OK)close();
        if(h&&sliced&&esp_http_client_set_timeout_ms(h,timeout)!=ESP_OK)close();
        ++trace.polls;
        if(h)++trace.reused;
        if(!h){
            esp_http_client_config_t cfg{};
            cfg.url=url;cfg.timeout_ms=timeout;cfg.buffer_size=2048;cfg.buffer_size_tx=1024;
            cfg.crt_bundle_attach=esp_crt_bundle_attach;cfg.disable_auto_redirect=true;
            h=esp_http_client_init(&cfg);if(!h)return -1;
        }
        snprintf(auth,sizeof(auth),"Bearer %s",w.config.token);
        bool ok=esp_http_client_set_header(h,"Authorization",auth)==ESP_OK;
        bili_provision_clear(auth,sizeof(auth));
        const auto begin=esp_timer_get_time();
        ok=ok&&esp_http_client_set_method(h,post?HTTP_METHOD_POST:HTTP_METHOD_GET)==ESP_OK&&
           esp_http_client_open(h,0)==ESP_OK;
        const auto opened=esp_timer_get_time();
        trace.connect+=opened-begin;
        if(!ok||!active()){close();return -1;}
        // /prepare is a 650 ms long poll. Smaller slices for the other GETs
        // let a newer swipe cancel a slow body without re-sending the GET.
        const auto deadline=opened+int64_t(timeout)*1000;
        if(sliced&&esp_http_client_set_timeout_ms(h,cmd.op==Op::Play?800:300)!=ESP_OK){close();return -1;}
        int64_t len;
        do {
            len=esp_http_client_fetch_headers(h);
        }while(sliced&&len==-ESP_ERR_HTTP_EAGAIN&&active()&&esp_timer_get_time()<deadline);
        trace.headers+=esp_timer_get_time()-opened;
        const int code=esp_http_client_get_status_code(h);
        const int limit=image?128*168*2:int(cap);
        if(len<0 || len>limit || code!=200 || (image&&len!=limit)){close();return code==401?401:code==202?202:-1;}
        char *dst=image?reinterpret_cast<char *>(image):w.body;
        int pos=0;
        while(pos<limit){
            if(!active()||(sliced&&esp_timer_get_time()>=deadline)){close();return -1;}
            int n=esp_http_client_read(h,dst+pos,std::min<int>(2048,limit-pos));
            if(sliced&&n==-ESP_ERR_HTTP_EAGAIN)continue;
            if(n<=0)break;
            pos+=n;
            if(esp_http_client_is_complete_data_received(h) && (len==0||pos>=len))break;
        }
        if(!active()||!esp_http_client_is_complete_data_received(h)||pos==0||(len>0&&pos!=len)){close();return -1;}
        if(!image)w.body[pos]=0;
        if(sliced){
            if(esp_http_client_is_persistent_connection(h))expires=esp_timer_get_time()+45000000;
            else close();
        }
        return 200;
    }
};
// The worker owns both the authenticated HTTP handle and the scratch space.
// The UI can replace a batch or claim a finished row without waiting for I/O.
void fetchPosters(State &w,Http &client,ControlTrace &trace){
    const uint32_t serial=trace.cmd.serial;
    PosterBatch batch{};
    xSemaphoreTake(w.lock,portMAX_DELAY);
    if(!w.current(serial)){xSemaphoreGive(w.lock);return;}
    w.clearPosters();w.posterSerial=serial;
    if(trace.cmd.op==Op::Posters)batch=w.batch;
    else{
        batch.count=std::min(PosterSlots,w.work.count);
        for(int i=0;i<batch.count;i++)memcpy(batch.ids[i],w.work.rows[i].id,sizeof(batch.ids[i]));
    }
    xSemaphoreGive(w.lock);
    for(int k=0;k<batch.count&&w.current(serial);++k){
        const int i=(batch.first+k)%batch.count;
        const auto *id=batch.ids[i];
        if(!valid(id)||*id=='0')continue;
        auto *pixels=static_cast<uint8_t *>(heap_caps_malloc(128*168*2,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
        if(!pixels)break;
        char path[48];
        snprintf(path,sizeof(path),"/v1/posters/%s.rgb",id);
        int result=client.call(w,path,false,trace,pixels);
        if(result==202&&w.current(serial))result=client.call(w,path,false,trace,pixels);
        xSemaphoreTake(w.lock,portMAX_DELAY);
        if(w.current(serial)&&w.posterSerial==serial&&result==200&&!w.posters[i]){
            w.posters[i]=pixels;pixels=nullptr;
        }
        xSemaphoreGive(w.lock);
        heap_caps_free(pixels);
        if(result==401)break;
    }
}
void stopPlayer(){
    while(dy_media_stop()!=ESP_OK)vTaskDelay(pdMS_TO_TICKS(95));
}
struct PlayerClock {
    uint32_t offset=0;
    int64_t nextPoll=0,lastMovement=0,recheckControl=0;
    // The client stays on the sole media worker. Its base and authorization
    // cannot change within one worker session.
    Http control;
    uint32_t generation=0;
    void reset(State &w){
        control.close();
        w.hot.expires=w.picks.expires=0;
        generation=w.generation.load();
    }
};
// The media worker remains the only owner of the player and the HTTP client.
// A comment request can spend seconds waiting for the page reader. Keep
// servicing volume, pause, the media clock and EOF between HTTP attempts.
void pollPlayer(State &w,PlayerClock &clock){
    auto &m=w.work;
    if(w.current(m.serial)&&(m.state==Status::Playing||m.state==Status::Paused)){
        const int vol=w.level.exchange(-1);if(vol>=0)(void)dy_media_volume(vol);
        const auto now=esp_timer_get_time();
        const bool changed=w.wantPause.load()!=(m.state==Status::Paused);
        if(now>=clock.nextPoll||(changed&&now>=clock.recheckControl)){
            clock.nextPoll=now+125000;
            hosino_media_player_snapshot_t s{};
            if(dy_media_poll(&s)!=ESP_OK||s.state==HOSINO_MEDIA_ERROR){
                stopPlayer();fail(w,"播放中断，点击重试");
            } else if(s.state==HOSINO_MEDIA_FINISHED||s.state==HOSINO_MEDIA_STOPPED){
                m.state=Status::Finished;m.position=m.current.ms;w.publish();stopPlayer();
            } else {
                if(!w.current(m.serial))return;
                const bool want=w.wantPause.load();
                if(s.state==HOSINO_MEDIA_PLAYING||s.state==HOSINO_MEDIA_PAUSED){
                    const bool actual=s.state==HOSINO_MEDIA_PAUSED;
                    if(actual==want){
                        if(actual!=(m.state==Status::Paused)){
                            m.state=actual?Status::Paused:Status::Playing;w.publish();
                            clock.lastMovement=now;
                        }
                        clock.recheckControl=0;
                    }else if(now>=clock.recheckControl){
                        // PREPARING rejects pause. Preserve intent until the
                        // backend can accept it, then wait for its state event.
                        clock.recheckControl=now+500000;
                        if(dy_media_pause(want)==ESP_OK){
                            m.state=want?Status::Paused:Status::Playing;w.publish();
                            clock.lastMovement=now;
                        }
                    }
                    if(actual)return;
                }else if(changed){
                    clock.nextPoll=clock.recheckControl=now+40000;
                }
                auto ms=uint32_t(std::min<uint64_t>(m.current.ms,s.position_ms+clock.offset));
                if(ms>m.position){clock.lastMovement=now;m.position=ms;w.publish();}
                else if(now-clock.lastMovement>12000000){stopPlayer();fail(w,"网络等待过久，点击重试");}
            }
        }
    }
}
void execute(State &w,const Command &cmd,bool extra,PlayerClock &clock,int64_t queuedAt=0){
    ControlTrace trace{w,cmd};
    if(queuedAt)trace.queued=trace.begin-queuedAt;
    if(clock.generation!=w.generation.load())clock.reset(w);
    const uint32_t serial=cmd.serial;
    if(!extra){
        stopPlayer();
        trace.stop=esp_timer_get_time()-trace.begin;
        w.work.~Model();new(&w.work) Model;
        w.work.serial=serial;w.work.tab=cmd.tab;
        if(cmd.op!=Op::Posters)w.publish();
    }
    if(!w.current(serial)||cmd.op==Op::Stop)return;
    const bool ownerFeed=cmd.op==Op::Feed&&personal(cmd.tab);
    const bool cloud=cloudTab(cmd.tab);
    const bool episodes=cmd.drama&&cmd.op==Op::Feed&&cmd.tab==Tab::Episodes;
    EpisodeGroup group(cmd);
    if(episodes&&(!valid(cmd.query)||cmd.query[0]=='0'||cmd.offset<0||
                 cmd.offset>EpisodeGroup::Limit||cmd.requestId>EpisodeGroup::Limit)){
        fail(w,"剧集编号无效");return;
    }
    if(cmd.tab>Tab::CloudLikes||cmd.profile>Profile::Clear||(cmd.drama&&personal(cmd.tab))||
       (cloud&&!cloudRequest(cmd))){
        fail(w,"无效请求",extra);return;
    }
    if(ownerFeed&&(cmd.offset<0||cmd.offset>ProfileMaxOffset||cmd.offset%ProfilePageSize||
        (cmd.tab==Tab::Me&&cmd.offset!=0))){
        fail(w,profileError("query"));return;
    }
    const char *b=w.config.base,*path=strlen(b)>8?strchr(b+8,'/'):nullptr;
    w.base[0]=0;
    if(!strncmp(b,"https://",8)&&(!path||!strcmp(path,"/bili"))&&*w.config.token)
        snprintf(w.base,sizeof(w.base),"%.*s/%s",int(path?path-b:strlen(b)),b,cmd.drama?"hongguo":"douyin");
    if(cmd.op==Op::Posters){
        if(!cmd.drama||!*w.base)return;
        clock.control.close();
        Http posters;
        fetchPosters(w,posters,trace);
        return;
    }
    if(!*w.base){fail(w,"请先通过 USB 配对媒体服务",extra);return;}
    const char *profile=profiles[static_cast<int>(cmd.profile)];
    bool comment=cmd.op==Op::Comments,mark=cmd.op==Op::Mark;
    const bool account=cmd.op==Op::Account||cmd.op==Op::BeginLogin||cmd.op==Op::CancelLogin;
    if(account&&!cmd.drama){fail(w,"无效请求");return;}
    bool post=mark||cmd.op==Op::Clear||cmd.op==Op::BeginLogin||cmd.op==Op::CancelLogin;
    auto start=esp_timer_get_time();
    char route[456]{},encoded[316]{};
    if(!ownerFeed&&!cloud)encode(cmd.query,encoded);
    const bool reusable=!cmd.drama&&!post;
    if(!reusable)clock.control.close();
    else clock.control.expire();
    Http local;
    Http &client=reusable?clock.control:local;
    client.timeout=comment?1800:3000;
    FeedPage *page=nullptr;
    if(!cmd.drama&&cmd.op==Op::Feed&&!cmd.offset&&!*cmd.query){
        if(cmd.tab==Tab::Hot)page=&w.hot;
        if(cmd.tab==Tab::Picks)page=&w.picks;
    }
    if(page){
        if(cmd.refresh)page->expires=0;
        if(page->count>0&&start<page->expires){
            w.work.count=page->count;w.work.more=page->more;
            std::copy_n(page->rows,page->count,w.work.rows);
            w.work.state=Status::Listed;trace.cache=true;w.publish();return;
        }
    }
    if(extra)w.work.message[0]=0;
    if(comment){w.work.tab=Tab::Comments;w.work.count=0;}
    // A local queue may outlive the bridge's bounded list of known works.
    // Re-resolve that exact ID once through the authenticated search route.
    bool lookup=false,retried=false,refreshLookup=false;
    int errors=0;
    for(unsigned attempt=0;w.current(serial);attempt++){
        if(episodes&&esp_timer_get_time()-start>42000000){fail(w,"选集加载超时，请重试");return;}
        if(comment&&w.readingComments!=cmd.requestId)return;
        if(account){
            const char *path=cmd.op==Op::BeginLogin?"begin":cmd.op==Op::CancelLogin?"cancel":
                             cmd.refresh?"status?refresh=1":"status";
            snprintf(route,sizeof(route),"/v1/account/%s",path);
        }else if(cmd.op==Op::Play){
            if(!valid(cmd.id)){fail(w,"作品编号无效");return;}
            if(lookup){
                // A lookup is asynchronous too. Forcing every poll to refresh
                // would discard the completed result and enqueue it all over.
                snprintf(route,sizeof(route),"/v1/feed?tab=search&q=%s&fresh=%d",cmd.id,int(refreshLookup));
                refreshLookup=false;
            }
            else snprintf(route,sizeof(route),"/v1/prepare/%s?profile=%s&next=%s",cmd.id,profile,cmd.next);
        } else if(mark) {
            snprintf(route,sizeof(route),"/v1/saved/%s/%s",cmd.id,cmd.saved?"add":"remove");
        } else if(cmd.op==Op::Clear){
            strlcpy(route,"/v1/history/clear",sizeof(route));
        } else if(ownerFeed||cloud){
            snprintf(route,sizeof(route),"/v1/feed?tab=%s&offset=%d&fresh=%d",
                     tabs[static_cast<unsigned>(cmd.tab)],cmd.offset,int(!attempt&&cmd.refresh));
        } else {
            snprintf(route,sizeof(route),"/v1/feed?tab=%s&q=%s&offset=%d&fresh=%d",
                     comment?"comments":tabs[static_cast<int>(cmd.tab)],encoded,episodes?group.offset:cmd.offset,int(!attempt&&cmd.refresh));
            if(!cmd.drama&&cmd.op==Op::Feed&&(cmd.tab==Tab::Hot||cmd.tab==Tab::Recommend)){
                const size_t used=strlen(route);
                snprintf(route+used,sizeof(route)-used,"&profile=%s",profile);
            }
            if(episodes&&group.locate){
                size_t used=strlen(route);
                snprintf(route+used,sizeof(route)-used,"&episode=%lu",(unsigned long)group.locate);
            }
        }
        const bool reused=reusable&&client.h;
        int status=client.call(w,route,post,trace);
        // Wipe the wire image even on a partial read or cancellation. Only
        // the bounded bitmap under State::lock may outlive this response.
        const bool cancelled=!w.current(serial)||(comment&&w.readingComments!=cmd.requestId);
        if((account||cloud)&&(status!=200||cancelled))bili_provision_clear(w.body,sizeof(w.body));
        if(cancelled)return;
        if(episodes&&esp_timer_get_time()-start>42000000){fail(w,"选集加载超时，请重试");return;}
        if(extra){
            pollPlayer(w,clock);
            if(w.work.state==Status::Error)return;
        }
        if(status==401){clock.reset(w);fail(w,explain("unpaired"),extra);return;}
        if(status!=200){
            ++trace.errors;
            if(!post&&++errors<3){
                if(!reused)for(int i=0;i<7&&w.current(serial);i++)vTaskDelay(pdMS_TO_TICKS(20));
                continue;
            }
            fail(w,cmd.drama?"红果服务未连接，点击重试":"连接失败，请检查无线网络",extra);return;
        }
        Json doc(cJSON_Parse(w.body),account?deleteAccountJson:cJSON_Delete);
        if(account||cloud)bili_provision_clear(w.body,sizeof(w.body));
        auto *j=doc.get();const char *state=str(j,"status");
        if(!strcmp(state,"preparing")){
            if(esp_timer_get_time()-start>42000000){fail(w,"准备超时，请重试或切换视频",extra);return;}
            // Slow upstream pages back off after the initial polls. For video
            // preparation the server already waited up to 650 ms per attempt.
            const int intervals=episodes?std::min(12,3+int(attempt)*2):cmd.drama?(cmd.op==Op::Play?4:12):
                cmd.op==Op::Play&&!lookup?2:std::min(24,6+int(attempt)*4);
            for(int i=0;i<intervals&&w.current(serial);++i){
                if(comment){
                    if(w.readingComments!=cmd.requestId)return;
                    pollPlayer(w,clock);
                    if(w.work.state==Status::Error)return;
                }
                vTaskDelay(pdMS_TO_TICKS(cmd.drama?48:20));
            }
            continue;
        }
        if(strcmp(state,"ready")){
            const char *why=str(j,"error");
            if(cmd.drama&&cmd.op==Op::Play){
                if(const char *message=dramaLimitMessage(why)){fail(w,message);return;}
                w.work.playIssue=dramaPlayIssue(why);
                if(!strcmp(why,"protected"))w.work.current.availability=Availability::Protected;
                else if(!strcmp(why,"restricted"))w.work.current.availability=Availability::Restricted;
            }
            if(!cmd.drama&&cmd.op==Op::Play&&!retried&&!strcmp(why,"not_found")){
                retried=lookup=refreshLookup=true;continue;
            }
            if(cloud){
                if(!strcmp(why,"account_required"))strlcpy(w.work.account,"guest",sizeof(w.work.account));
                fail(w,cloudError(why));
            }
            else if(ownerFeed)fail(w,profileError(why));
            else if(cmd.drama&&cmd.op==Op::Play&&w.work.playIssue==PlayIssue::Account)
                fail(w,"请重新核对本集或检查红果登录状态",extra);
            else if(cmd.drama&&!strcmp(why,"page_unavailable"))
                fail(w,"暂未读到红果页面，请重试",extra);
            else if(cmd.drama&&(!strcmp(why,"browser_busy")||!strcmp(why,"verification_required")))
                fail(w,"请在红果窗口中确认当前状态",extra);
            else fail(w,explain(why),extra);
            return;
        }
        if(ownerFeed){
            if(!profilePage(w.work,cmd,j)){fail(w,"抖音个人页数据不匹配，请刷新");return;}
            w.publish();return;
        }
        if(cloud){
            if(!cloudPage(w.work,cmd,j)){
                const auto *state=str(j,"account");
                if(!strcmp(state,"guest")||!strcmp(state,"expired")){
                    strlcpy(w.work.account,state,sizeof(w.work.account));
                    fail(w,cloudError("account_required"));
                }else fail(w,cloudError("invalid"));
                return;
            }
            w.publish();doc.reset();
            if(w.work.count)fetchPosters(w,client,trace);
            return;
        }
        if(lookup){
            cJSON *rows=cJSON_GetObjectItem(j,"items"),*row=nullptr;
            bool match=false;
            cJSON_ArrayForEach(row,rows)if(!strcmp(str(row,"id"),cmd.id)){match=true;break;}
            if(!match){fail(w,explain("not_found"));return;}
            lookup=false;continue;
        }
        if(cmd.drama&&!mark&&!episodes){
            strlcpy(w.work.account,str(j,"account"),sizeof(w.work.account));
            auto *total=cJSON_GetObjectItem(j,"web_count");
            w.work.webCount=cJSON_IsNumber(total)&&total->valuedouble>=0&&total->valuedouble<=4096?
                             static_cast<int>(total->valuedouble):-1;
        }
        if(account){
            if(!w.work.account[0]){fail(w,"请更新红果服务");return;}
            accountQr(w,cmd,j);
            w.work.checking=cJSON_IsTrue(cJSON_GetObjectItem(j,"checking"));
            w.work.state=Status::Listed;w.publish();return;
        }
        if(mark){
            w.work.saved=cJSON_IsTrue(cJSON_GetObjectItem(j,"saved"));
            strlcpy(w.work.message,cmd.drama?(w.work.saved?"已追剧":"已取消追剧"):
                    (w.work.saved?"已存入手表收藏":"已移出手表收藏"),sizeof(w.work.message));
            w.publish();return;
        }
        if(episodes){
            switch(group.accept(w.work,cmd,j)){
            case EpisodeGroup::Continue: errors=0;continue;
            case EpisodeGroup::Invalid: fail(w,"选集已变化，请刷新");return;
            case EpisodeGroup::Complete: w.publish();return;
            }
        }
        if(cmd.op!=Op::Play){
            auto *array=cJSON_GetObjectItem(j,"items");w.work.count=0;
            w.work.more=cJSON_IsTrue(cJSON_GetObjectItem(j,"more"));
            cJSON *entry=nullptr;
            cJSON_ArrayForEach(entry,array){
                if(w.work.count>=(cmd.drama?PosterSlots:16))break;
                if(!comment&&!valid(str(entry,"id")))continue;
                item(w.work.rows[w.work.count++],entry);
            }
            if(!comment)w.work.state=Status::Listed;
            else w.work.tab=Tab::Comments;
            strlcpy(w.work.message,w.work.count?"":(comment?"暂无评论":"这里还没有作品"),sizeof(w.work.message));
            if(page&&w.work.count&&w.current(serial)){
                page->more=w.work.more;page->count=w.work.count;
                std::copy_n(w.work.rows,page->count,page->rows);
                page->expires=esp_timer_get_time()+60000000;
            }
            w.publish();
            if(cmd.drama&&cmd.op==Op::Feed&&cmd.tab!=Tab::Episodes){
                doc.reset();
                fetchPosters(w,client,trace);
            }
            return;
        }
        item(w.work.current,j);
        w.work.saved=cJSON_IsTrue(cJSON_GetObjectItem(j,"saved"));
        unsigned width=number(j,"w"),height=number(j,"h"),fps=number(j,"fps"),hz=number(j,"pcm");
        if(strcmp(w.work.current.id,cmd.id)||width>480||height>480||!height||!width||
           hz!=22050||!fps||fps>30||!w.work.current.ms){fail(w,"播放参数无效");return;}
        doc.reset();if(!reusable)client.close();else client.trim();
        char url[406]{};
        clock.offset=preparedSeek(cmd,w.work.current.ms);
        streamPath(url,sizeof(url),w.base,cmd.id,profile,clock.offset);
        if(!w.current(serial))return;
        const auto opening=esp_timer_get_time();
        auto result=dy_media_open(url,w.base,w.config.token,width,height,fps,hz);
        trace.open=esp_timer_get_time()-opening;
        ESP_LOGI("dy","prepare+open=%ldms %ux%u %ufps result=%s",(long)((esp_timer_get_time()-start)/1000),
                 width,height,fps,esp_err_to_name(result));
        if(!w.current(serial)){stopPlayer();return;}
        if(result!=ESP_OK){stopPlayer();fail(w,"播放失败，点击重试");return;}
        w.work.position=clock.offset;w.work.state=Status::Playing;w.publish();return;
    }
}
void loop(void *ptr){
    auto &w=*static_cast<State *>(ptr);
    if(hosino_bili_config_load(&w.config)!=ESP_OK)bili_provision_clear(&w.config,sizeof(w.config));
    PlayerClock clock;
    while(true){
        Command cmd;bool run=false,extra=false;int64_t queuedAt=0;
        clock.control.expire();
        xSemaphoreTake(w.lock,portMAX_DELAY);
        if(w.loginQrSerial&&esp_timer_get_time()>=w.loginQrExpires)w.clearLoginQr();
        if(!w.on.load()){
            xSemaphoreGive(w.lock);
            clock.reset(w);
            stopPlayer();
            xSemaphoreTake(w.lock,portMAX_DELAY);
            if(!w.on.load()){
                bili_provision_clear(&w.config,sizeof(w.config));*w.base=0;
                w.running.store(false);xSemaphoreGive(w.lock);break;
            }
        }
        if(w.pending){cmd=w.request;queuedAt=w.requestAt;run=true;w.pending=false;}
        else if(w.auxiliary){cmd=w.extra;queuedAt=w.extraAt;extra=run=true;w.auxiliary=false;}
        xSemaphoreGive(w.lock);
        if(run){
            if(!extra){clock.offset=cmd.seek;clock.nextPoll=clock.recheckControl=0;}
            else pollPlayer(w,clock);
            execute(w,cmd,extra,clock,queuedAt);
            if(extra&&w.current(cmd.serial)&&(cmd.op!=Op::Comments||w.readingComments==cmd.requestId)){
                w.work.reply=cmd.requestId;w.publish();
            }
            if(cmd.op!=Op::Comments)clock.lastMovement=esp_timer_get_time();
        }
        pollPlayer(w,clock);
        // Immediately pick up a command queued while the old one was stopping.
        vTaskDelay(pdMS_TO_TICKS(run?1:15));
    }
    vTaskDeleteWithCaps(nullptr);
}
}
bool start(){
    if(!worker){
        auto *mem=heap_caps_calloc(1,sizeof(State),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
        if(!mem)return false;
        worker=new(mem)State;
        worker->lock=xSemaphoreCreateMutex();
        if(!worker->lock){worker->~State();heap_caps_free(worker);worker=nullptr;return false;}
    }
    auto &w=*worker;
    xSemaphoreTake(w.lock,portMAX_DELAY);w.on=true;
    if(!w.running){
        w.running=xTaskCreateWithCaps(loop,"douyin",14336,&w,3,nullptr,MALLOC_CAP_SPIRAM)==pdPASS;
        if(!w.running)w.on=false;
    }
    xSemaphoreGive(w.lock);return w.running.load();
}
void shutdown(){
    if(!worker)return;
    xSemaphoreTake(worker->lock,portMAX_DELAY);
    worker->on=false;worker->pending=worker->auxiliary=false;worker->desired=0;worker->level=-1;
    worker->generation=worker->generation.load()+1;
    worker->clearLoginQr();
    worker->clearPosters();
    xSemaphoreGive(worker->lock);
}
bool send(const Command &cmd){
    if(!worker||!worker->on||cmd.op==Op::Posters)return false;
    State &w=*worker;
    xSemaphoreTake(w.lock,portMAX_DELAY);
    if(cmd.op==Op::Mark||cmd.op==Op::Comments){
        if(cmd.op==Op::Comments)w.readingComments=cmd.requestId;
        w.extra=cmd;w.extraAt=esp_timer_get_time();w.auxiliary=true;
    }else{
        w.clearLoginQr();
        w.clearPosters();
        w.desired=cmd.serial;w.request=cmd;w.requestAt=esp_timer_get_time();w.pending=true;w.auxiliary=false;w.wantPause=false;
    }
    xSemaphoreGive(w.lock);return true;
}
void pause(bool value){if(worker)worker->wantPause=value;}
void cancelComments(){if(worker)worker->readingComments=0;}
void volume(int value){if(worker)worker->level=std::clamp(value,0,100);}
bool copyLoginQr(uint32_t serial,uint8_t *bits,size_t bytes){
    if(!bits||bytes!=LoginQrBytes)return false;
    bool ok=false;
    if(worker&&serial){
        auto &w=*worker;
        xSemaphoreTake(w.lock,portMAX_DELAY);
        if(w.loginQrSerial&&esp_timer_get_time()>=w.loginQrExpires)w.clearLoginQr();
        if(w.current(serial)&&w.loginQrSerial==serial&&w.published.serial==serial&&
           w.published.qrReady&&w.published.qrLogin&&!strcmp(w.published.account,"pending")){
            memcpy(bits,w.loginQr,LoginQrBytes);ok=true;
        }
        xSemaphoreGive(w.lock);
    }
    if(!ok)bili_provision_clear(bits,bytes);
    return ok;
}
bool requestPosters(uint32_t serial,const Item *items,int count,int first){
    if(!worker||!serial||!items||count<1||count>PosterSlots||first<0||first>=count)return false;
    PosterBatch batch{};
    batch.count=count;batch.first=first;
    for(int i=0;i<count;++i){
        const char *id=items[i].id;
        if(id[19]!=0||*id=='0'||!valid(id))return false;
        memcpy(batch.ids[i],id,sizeof(batch.ids[i]));
    }
    auto &w=*worker;
    if(xSemaphoreTake(w.lock,0)!=pdTRUE)return false;
    const auto previous=w.desired.load();
    const auto op=w.request.op;
    const bool idle=!previous||op==Op::Stop||op==Op::Posters||
        (w.request.drama&&op==Op::Feed&&!w.pending&&w.published.serial==previous&&
         w.published.state==Status::Listed);
    const bool accepted=w.on&&w.running&&idle&&!w.auxiliary&&serial!=previous;
    if(accepted){
        // Invalidate any old slots immediately; the worker releases their
        // allocations before downloading. No file, allocator or I/O on GUI.
        w.clearLoginQr();w.posterSerial=0;w.batch=batch;
        w.request=Command{};w.request.drama=true;w.request.op=Op::Posters;
        w.request.serial=serial;w.requestAt=esp_timer_get_time();
        w.desired=serial;w.pending=true;
    }
    xSemaphoreGive(w.lock);
    return accepted;
}
uint8_t *takePoster(uint32_t serial,int &slot){
    if(!worker||xSemaphoreTake(worker->lock,0)!=pdTRUE)return nullptr;
    uint8_t *p=nullptr;
    if(worker->current(serial)&&worker->posterSerial==serial)for(int i=0;i<PosterSlots;i++)if(worker->posters[i]){
        slot=i;p=worker->posters[i];worker->posters[i]=nullptr;break;
    }
    xSemaphoreGive(worker->lock);return p;
}
bool snapshot(Model &out){
    if(!worker||xSemaphoreTake(worker->lock,0)!=pdTRUE)return false;
    bool changed=out.revision!=worker->published.revision;
    if(changed)out.readFrom(worker->published);
    xSemaphoreGive(worker->lock);return changed;
}
}
