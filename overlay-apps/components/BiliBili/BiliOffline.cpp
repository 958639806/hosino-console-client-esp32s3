// SPDX-License-Identifier: Apache-2.0
#include "BiliOffline.hpp"
#include <algorithm>
#include <cerrno>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <new>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>
#include "BiliDns.h"
#include "BiliClient.hpp"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "hosino_chat_display.h"
#include "BiliWifiPolicy.h"
#include "hosino_network_policy.h"
#include "mbedtls/sha256.h"
#include "storage_service.h"

namespace esp_brookesia::apps::bili {
namespace {
constexpr char Directory[]=STORAGE_SERVICE_MOUNT_POINT "/BiliOffline";
constexpr size_t FilePathBytes=112;
constexpr uint32_t MaxDurationSeconds=86400;
constexpr size_t ChunkBytes=16*1024;
constexpr int64_t OpenTimeoutUs=12*1000000LL, IdleTimeoutUs=12*1000000LL;
constexpr int64_t TransferTimeoutUs=20*60*1000000LL, ProgressIntervalUs=250000;
constexpr unsigned MaxAttempts=4;
constexpr const char *DownloadTag="bili_offline";

struct Lease {
    storage_service_lease_t value{};
    ~Lease() { storage_service_release(&value); }
};

struct Paths {
    char video[FilePathBytes], meta[FilePathBytes];
    char partVideo[FilePathBytes], partMeta[FilePathBytes];
};

struct MetaRecord {
    char signature[4]={'B','O','F','1'};
    char bvid[13]{};
    uint8_t cid[8]{}, duration_seconds[4]{}, file_bytes[4]{};
    char title[97]{};
};
static_assert(sizeof(MetaRecord)==130);

struct DanmakuRecord {
    char signature[4]={'B','D','M','1'};
    uint8_t cid[8]{}, end[4]{}, count=0;
};
struct DanmakuLine {
    uint8_t time[4]{};
    char text[MaxDanmakuTextBytes+1]{};
};
static_assert(sizeof(DanmakuRecord)==17&&sizeof(DanmakuLine)==101);
constexpr char CoverMagic[4]={'B','C','V','1'};

bool alphaNumeric(char c)
{
    return (c>='0'&&c<='9')||(c>='A'&&c<='Z')||(c>='a'&&c<='z');
}

bool validBvid(const char *bvid)
{
    if(!bvid||strnlen(bvid,13)!=12||strncmp(bvid,"BV",2)) return false;
    for(size_t i=2;i<12;++i) if(!alphaNumeric(bvid[i])) return false;
    return true;
}

bool makePaths(const char *bvid,uint64_t cid,Paths &paths)
{
    if(!validBvid(bvid)||!cid) return false;
    snprintf(paths.video,sizeof(paths.video),"%s/%s-%" PRIu64 ".avi",Directory,bvid,cid);
    snprintf(paths.meta,sizeof(paths.meta),"%s/%s-%" PRIu64 ".meta",Directory,bvid,cid);
    snprintf(paths.partVideo,sizeof(paths.partVideo),"%s/%s-%" PRIu64 ".avi.part",Directory,bvid,cid);
    snprintf(paths.partMeta,sizeof(paths.partMeta),"%s/%s-%" PRIu64 ".meta.part",Directory,bvid,cid);
    return true;
}

bool validItem(const BiliOfflineItem &item)
{
    return validBvid(item.bvid)&&item.cid&&item.duration_seconds&&item.duration_seconds<=MaxDurationSeconds&&
           item.file_bytes>=12&&item.file_bytes<=BiliOfflineStore::MaxFileBytes;
}

bool riffAvi(const char header[12])
{
    return !memcmp(header,"RIFF",4)&&!memcmp(header+8,"AVI ",4);
}

bool parseMetaName(const char *filename,char bvid[13],uint64_t &cid)
{
    const size_t length=strnlen(filename,39);
    if(length<19||length>38||filename[12]!='-'||strcmp(filename+length-5,".meta")) return false;
    memcpy(bvid,filename,12);
    bvid[12]=0;
    if(!validBvid(bvid)||filename[13]=='0') return false;
    cid=0;
    for(size_t i=13;i<length-5;++i) {
        if(filename[i]<'0'||filename[i]>'9') return false;
        const unsigned digit=filename[i]-'0';
        if(cid>(UINT64_MAX-digit)/10U) return false;
        cid=cid*10U+digit;
    }
    return cid!=0;
}

bool readBundle(const Paths &paths,const char *bvid,uint64_t cid,BiliOfflineItem &item)
{
    FILE *meta=fopen(paths.meta,"rb");
    if(!meta) return false;
    MetaRecord record;
    const bool complete=fread(&record,1,sizeof(record),meta)==sizeof(record)&&fgetc(meta)==EOF&&!ferror(meta);
    if(fclose(meta)||!complete||memcmp(record.signature,"BOF1",4)||!validBvid(record.bvid)||strcmp(record.bvid,bvid)||
            strnlen(record.title,sizeof(record.title))==sizeof(record.title)) return false;

    BiliOfflineItem value;
    memcpy(value.bvid,record.bvid,sizeof(value.bvid));
    memcpy(&value.cid,record.cid,sizeof(record.cid));
    memcpy(&value.duration_seconds,record.duration_seconds,sizeof(record.duration_seconds));
    memcpy(&value.file_bytes,record.file_bytes,sizeof(record.file_bytes));
    if(value.cid!=cid||!validItem(value)) return false;
    hosino_chat_format_display(value.title,sizeof(value.title),record.title);

    struct stat status{};
    if(stat(paths.video,&status)||!S_ISREG(status.st_mode)||static_cast<uint64_t>(status.st_size)!=value.file_bytes) return false;
    item=value;
    return true;
}

bool openBundle(const char *bvid,uint64_t cid,Lease &lease,Paths &paths)
{
    if(!makePaths(bvid,cid,paths)||storage_service_acquire(&lease.value)!=ESP_OK) return false;
    BiliOfflineItem item;
    return readBundle(paths,bvid,cid,item);
}

bool flushClose(FILE *file,bool flush)
{
    const bool durable=!flush||(fflush(file)==0&&fsync(fileno(file))==0);
    return fclose(file)==0&&durable;
}

bool writeMeta(const char *path,const BiliOfflineItem &item)
{
    MetaRecord record;
    memcpy(record.bvid,item.bvid,sizeof(record.bvid));
    memcpy(record.cid,&item.cid,sizeof(record.cid));
    memcpy(record.duration_seconds,&item.duration_seconds,sizeof(record.duration_seconds));
    memcpy(record.file_bytes,&item.file_bytes,sizeof(record.file_bytes));
    if(strnlen(item.title,sizeof(item.title))<sizeof(item.title))
        hosino_chat_format_display(record.title,sizeof(record.title),item.title);
    FILE *file=fopen(path,"wb");
    if(!file) return false;
    const bool written=fwrite(&record,1,sizeof(record),file)==sizeof(record);
    return flushClose(file,written)&&written;
}

bool removeFile(const char *path) { return unlink(path)==0||errno==ENOENT; }

void assetPath(const Paths &paths,char (&path)[FilePathBytes],const char *suffix)
{
    snprintf(path,sizeof(path),"%.*s%s",static_cast<int>(strlen(paths.video)-4),paths.video,suffix);
}

bool finishAsset(FILE *file,bool written,const char *part,const char *final)
{
    if(flushClose(file,written)&&written&&removeFile(final)&&rename(part,final)==0) return true;
    removeFile(part);
    return false;
}

bool validDanmaku(const DanmakuBatch &batch)
{
    if(batch.start_ms||batch.end_ms>MaxDurationSeconds*1000+1||batch.count>MaxDanmakuItems) return false;
    for(unsigned i=0;i<batch.count;++i) {
        const auto &item=batch.items[i];
        const size_t size=strnlen(item.text,sizeof(item.text));
        if(!size||size==sizeof(item.text)||item.time_ms>=batch.end_ms||
                (i&&item.time_ms<batch.items[i-1].time_ms)) return false;
    }
    return true;
}

bool active(void *context)
{
    const auto &callbacks=*static_cast<const BiliOfflineCallbacks *>(context);
    return !callbacks.cancelled||!callbacks.cancelled(callbacks.context);
}

bool validFileRoute(const char *path)
{
    constexpr char prefix[]="/v1/offline/", suffix[]="/file";
    if(!path||strncmp(path,prefix,sizeof(prefix)-1)) return false;
    const char *id=path+sizeof(prefix)-1;
    size_t len=0;
    while(len<65&&(alphaNumeric(id[len])||id[len]=='_'||id[len]=='-')) ++len;
    return len>0&&len<=64&&!strcmp(id+len,suffix);
}

int hex(char c)
{
    if(c>='0'&&c<='9') return c-'0';
    return c>='a'&&c<='f'?c-'a'+10:-1;
}

bool decodeHash(const char *text,uint8_t hash[32])
{
    if(!text||strnlen(text,65)!=64) return false;
    for(size_t i=0;i<32;++i) {
        const int hi=hex(text[i*2]),lo=hex(text[i*2+1]);
        if(hi<0||lo<0) return false;
        hash[i]=(hi<<4)|lo;
    }
    return true;
}

struct Http {
    esp_http_client_handle_t handle=nullptr;
    ~Http() { if(handle) esp_http_client_cleanup(handle); }
};

struct DownloadTrace {
    const char **failure;
    int64_t start=esp_timer_get_time(), readUs=0, writeUs=0;
    uint32_t total, written=0;
    unsigned attempts=0, waits=0;
    int httpStatus=0, socketError=0, tlsError=0, tlsFlags=0;
    esp_err_t result=ESP_FAIL;
    const char *stage="arguments", *message="离线文件信息不正确";

    void phase(const char *name,const char *hint) { stage=name; message=hint; }
    esp_err_t finish(esp_err_t value) { result=value; return value; }
    ~DownloadTrace() {
        if(failure) *failure=result==ESP_OK?nullptr:message;
        const int64_t ms=(esp_timer_get_time()-start)/1000;
        ESP_LOGI(DownloadTag,"DOWNLOAD stage=%s result=%s http=%d bytes=%" PRIu32 "/%" PRIu32
            " attempts=%u waits=%u elapsed_ms=%" PRId64 " read_ms=%" PRId64 " write_ms=%" PRId64
            " socket_errno=%d tls=%d tls_flags=%d",stage,esp_err_to_name(result),httpStatus,written,total,attempts,waits,
            ms,readUs/1000,writeUs/1000,socketError,tlsError,tlsFlags);
    }
};

struct RangeHeader {
    char expected[80]{};
    bool seen=false, valid=false;
};

esp_err_t readHeader(esp_http_client_event_t *event)
{
    if(event->event_id==HTTP_EVENT_ON_HEADER&&event->header_key&&
            !strcasecmp(event->header_key,"Content-Range")) {
        auto &range=*static_cast<RangeHeader *>(event->user_data);
        range.valid=!range.seen&&event->header_value&&!strcmp(range.expected,event->header_value);
        range.seen=true;
    }
    return ESP_OK;
}

struct DownloadBody {
    FILE *file;
    char *buffer;
    mbedtls_sha256_context &sha;
    char header[12]{};
    int64_t nextProgress=esp_timer_get_time();
};

struct Attempt { esp_err_t error; bool retry=false; };

Attempt receiveAttempt(DownloadBody &body,DownloadTrace &trace,const char *base,const char *url,const char *token,
                       const BiliOfflineCallbacks &callbacks,int64_t deadline)
{
    auto *context=const_cast<BiliOfflineCallbacks *>(&callbacks);
    const uint32_t offset=trace.written;
    const int64_t openDeadline=std::min(deadline,esp_timer_get_time()+OpenTimeoutUs);
    trace.phase("dns","暂时无法连接下载服务器");
    if(const auto error=bili_dns_prepare(base,openDeadline,active,context);error!=ESP_OK)
        return {error,error!=ESP_ERR_INVALID_STATE};

    RangeHeader range;
    if(offset) snprintf(range.expected,sizeof(range.expected),"bytes %" PRIu32 "-%" PRIu32 "/%" PRIu32,
                        offset,trace.total-1,trace.total);
    Http http;
    esp_http_client_config_t cfg{};
    cfg.url=url; cfg.method=HTTP_METHOD_GET; cfg.timeout_ms=2000;
    cfg.buffer_size=8192; cfg.buffer_size_tx=1024;
    cfg.crt_bundle_attach=esp_crt_bundle_attach; cfg.disable_auto_redirect=true;
    cfg.event_handler=readHeader; cfg.user_data=&range;
    trace.phase("open","连接下载服务器失败");
    http.handle=esp_http_client_init(&cfg);
    if(!http.handle) return {ESP_ERR_NO_MEM};
    char auth[200];
    snprintf(auth,sizeof(auth),"Bearer %s",token);
    const esp_err_t authStatus=esp_http_client_set_header(http.handle,"Authorization",auth);
    memset(auth,0,sizeof(auth));
    if(authStatus!=ESP_OK||esp_http_client_set_header(http.handle,"Accept-Encoding","identity")!=ESP_OK) return {ESP_FAIL};
    if(offset) {
        char value[32];
        snprintf(value,sizeof(value),"bytes=%" PRIu32 "-",offset);
        if(esp_http_client_set_header(http.handle,"Range",value)!=ESP_OK) return {ESP_FAIL};
    }
    auto networkFailure=[&](esp_err_t error) -> Attempt {
        trace.socketError=esp_http_client_get_errno(http.handle);
        esp_http_client_get_and_clear_last_tls_error(http.handle,&trace.tlsError,&trace.tlsFlags);
        return {error,trace.tlsFlags==0};
    };
    if(!active(context)) return {ESP_ERR_INVALID_STATE};
    if(const auto error=esp_http_client_open(http.handle,0);error!=ESP_OK) return networkFailure(error);

    trace.phase("headers","下载服务器未返回文件");
    int64_t declared;
    do {
        if(!active(context)) return {ESP_ERR_INVALID_STATE};
        if(esp_timer_get_time()>=openDeadline) return networkFailure(ESP_ERR_TIMEOUT);
        declared=esp_http_client_fetch_headers(http.handle);
    } while(declared==-ESP_ERR_HTTP_EAGAIN);
    trace.httpStatus=esp_http_client_get_status_code(http.handle);
    if(declared<0||!trace.httpStatus) return networkFailure(ESP_ERR_INVALID_RESPONSE);
    if(trace.httpStatus==409||trace.httpStatus==502||trace.httpStatus==503||trace.httpStatus==504)
        return {ESP_ERR_INVALID_RESPONSE,true};
    if(trace.httpStatus==404||trace.httpStatus==410) {
        trace.phase("expired","服务器下载任务已过期，请重新下载");
        return {ESP_ERR_NOT_FOUND};
    }
    if(trace.httpStatus!=(offset?206:200)||declared!=trace.total-offset||
            esp_http_client_is_chunked_response(http.handle)||(offset?(!range.seen||!range.valid):range.seen)) {
        trace.phase("headers_mismatch","下载响应或续传位置不正确");
        return {ESP_ERR_INVALID_RESPONSE};
    }

    trace.phase("receive","下载连接中断，重试后仍未完成");
    int64_t lastData=esp_timer_get_time();
    while(trace.written<trace.total) {
        if(!active(context)) return {ESP_ERR_INVALID_STATE};
        const auto beforeRead=esp_timer_get_time();
        if(beforeRead>=deadline||beforeRead-lastData>=IdleTimeoutUs) return networkFailure(ESP_ERR_TIMEOUT);
        const auto amount=std::min<size_t>(ChunkBytes,trace.total-trace.written);
        const int n=esp_http_client_read(http.handle,body.buffer,amount);
        trace.readUs+=esp_timer_get_time()-beforeRead;
        if(n==-ESP_ERR_HTTP_EAGAIN) { ++trace.waits; continue; }
        if(n<=0) return networkFailure(ESP_ERR_INVALID_RESPONSE);
        if(static_cast<size_t>(n)>amount) return {ESP_ERR_INVALID_RESPONSE};
        if(trace.written<sizeof(body.header)) {
            const size_t headerBytes=std::min<size_t>(n,sizeof(body.header)-trace.written);
            memcpy(body.header+trace.written,body.buffer,headerBytes);
            if(trace.written+headerBytes==sizeof(body.header)&&!riffAvi(body.header)) {
                trace.phase("avi_header","下载的数据不是可播放的 AVI 文件");
                return {ESP_ERR_INVALID_RESPONSE};
            }
        }
        const auto beforeWrite=esp_timer_get_time();
        if(fwrite(body.buffer,1,n,body.file)!=static_cast<size_t>(n)) {
            trace.phase("write","TF 卡写入失败，请检查卡及剩余空间");
            ESP_LOGW(DownloadTag,"SD_WRITE errno=%d",errno);
            return {ESP_FAIL};
        }
        trace.writeUs+=esp_timer_get_time()-beforeWrite;
        if(mbedtls_sha256_update(&body.sha,reinterpret_cast<const unsigned char *>(body.buffer),n)!=0) {
            trace.phase("sha_update","无法计算离线文件校验值");
            return {ESP_FAIL};
        }
        trace.written+=n;
        lastData=esp_timer_get_time();
        if(callbacks.progress&&(lastData>=body.nextProgress||trace.written==trace.total)) {
            callbacks.progress(callbacks.context,trace.written,trace.total);
            body.nextProgress=lastData+ProgressIntervalUs;
        }
    }
    return {esp_http_client_is_complete_data_received(http.handle)?ESP_OK:ESP_ERR_INVALID_RESPONSE};
}

esp_err_t receiveAvi(const char *path,const char *base,const char *url,const char *token,const uint8_t expected[32],
                     const BiliOfflineCallbacks &callbacks,DownloadTrace &trace)
{
    trace.phase("open_write","无法在 TF 卡上创建下载文件");
    FILE *file=fopen(path,"wb");
    if(!file) { ESP_LOGW(DownloadTag,"SD_OPEN errno=%d",errno); return ESP_FAIL; }
    auto *buffer=static_cast<char *>(heap_caps_malloc(ChunkBytes,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
    if(!buffer) { fclose(file); trace.phase("memory","下载内存不足，请关闭其他应用后再试"); return ESP_ERR_NO_MEM; }

    mbedtls_sha256_context sha;
    mbedtls_sha256_init(&sha);
    trace.phase("sha_init","无法初始化离线文件校验");
    esp_err_t result=mbedtls_sha256_starts(&sha,0)==0?ESP_OK:ESP_FAIL;
    DownloadBody body{file,buffer,sha};
    auto *context=const_cast<BiliOfflineCallbacks *>(&callbacks);
    const int64_t deadline=esp_timer_get_time()+TransferTimeoutUs;
    if(callbacks.progress) callbacks.progress(callbacks.context,0,trace.total);
    if(result==ESP_OK) {
        for(unsigned attempt=1;attempt<=MaxAttempts;++attempt) {
            if(!active(context)) { result=ESP_ERR_INVALID_STATE; break; }
            if(esp_timer_get_time()>=deadline) { result=ESP_ERR_TIMEOUT; break; }
            trace.attempts=attempt;
            trace.httpStatus=trace.socketError=trace.tlsError=trace.tlsFlags=0;
            const Attempt transfer=receiveAttempt(body,trace,base,url,token,callbacks,deadline);
            result=transfer.error;
            if(result==ESP_OK||!transfer.retry||attempt==MaxAttempts||trace.written==trace.total||!active(context)) break;
            ESP_LOGW(DownloadTag,"DOWNLOAD_RETRY attempt=%u stage=%s offset=%" PRIu32 " http=%d result=%s errno=%d tls=%d",
                attempt,trace.stage,trace.written,trace.httpStatus,esp_err_to_name(result),trace.socketError,trace.tlsError);
            vTaskDelay(pdMS_TO_TICKS(350U*attempt));
        }
    }
    uint8_t digest[32]{};
    if(result==ESP_OK) {
        trace.phase("checksum","离线文件校验失败，请重新下载");
        if(trace.written!=trace.total||mbedtls_sha256_finish(&sha,digest)!=0||memcmp(digest,expected,sizeof(digest)))
            result=ESP_ERR_INVALID_CRC;
    }
    mbedtls_sha256_free(&sha);
    heap_caps_free(buffer);
    if(result==ESP_OK) trace.phase("sync","TF 卡保存时写入失败");
    if(!flushClose(file,result==ESP_OK)&&result==ESP_OK) {
        ESP_LOGW(DownloadTag,"SD_SYNC errno=%d",errno);
        result=ESP_FAIL;
    }
    return result;
}
}

esp_err_t BiliOfflineStore::download(const BiliOfflineItem &item,const char *base,const char *token,
                                    const char *filePath,const char *sha256,const BiliOfflineCallbacks &callbacks,
                                    const char **failure)
{
    DownloadTrace trace{.failure=failure,.total=item.file_bytes};
    auto *context=const_cast<BiliOfflineCallbacks *>(&callbacks);
    char url[512];
    uint8_t expected[32];
    if(!validItem(item)||!base||strnlen(base,256)>=256||!validFileRoute(filePath)||!decodeHash(sha256,expected)||
            !hosino_network_token_valid(token)) return trace.finish(ESP_ERR_INVALID_ARG);
    const int length=snprintf(url,sizeof(url),"%s%s",base,filePath);
    if(length<0||length>=static_cast<int>(sizeof(url))||!hosino_network_url_allowed(url,base))
        return trace.finish(ESP_ERR_INVALID_ARG);
    if(!active(context)) return trace.finish(ESP_ERR_INVALID_STATE);

    trace.phase("card","无法访问 TF 卡，请确认卡已插好");
    Lease lease;
    if(const esp_err_t error=storage_service_acquire(&lease.value);error!=ESP_OK) return trace.finish(error);
    if(mkdir(Directory,0775)!=0&&errno!=EEXIST) return trace.finish(ESP_FAIL);
    Paths paths;
    makePaths(item.bvid,item.cid,paths);
    BiliOfflineItem existing;
    if(readBundle(paths,item.bvid,item.cid,existing)) {
        trace.phase("already_saved",AlreadySaved);
        return trace.finish(ESP_ERR_INVALID_STATE);
    }

    // Refuse to overwrite unrelated or unrecognized data. An absent AVI with
    // a sidecar is an interrupted publish; a retry may replace that sidecar.
    struct stat status{};
    trace.phase("card_path","离线目录里已有同名文件，请检查 TF 卡");
    if(stat(paths.video,&status)==0||errno!=ENOENT) return trace.finish(ESP_ERR_INVALID_STATE);
    trace.phase("card_info","无法读取 TF 卡容量");
    storage_service_info_t storage{};
    if(const esp_err_t error=storage_service_get_info(&storage);error!=ESP_OK) return trace.finish(error);
    if(storage.free_bytes<static_cast<uint64_t>(item.file_bytes)+4096) {
        trace.phase("no_space","TF 卡剩余空间不足");
        return trace.finish(ESP_ERR_NO_MEM);
    }
    trace.phase("cleanup","无法清理 TF 卡上的旧临时文件");
    if(!removeFile(paths.partVideo)||!removeFile(paths.partMeta)) return trace.finish(ESP_FAIL);

    hosino_bili_wifi_policy_t wifi{};
    (void)hosino_bili_wifi_enter(&wifi);
    esp_err_t result=receiveAvi(paths.partVideo,base,url,token,expected,callbacks,trace);
    if(hosino_bili_wifi_leave(&wifi)!=ESP_OK) {
        vTaskDelay(pdMS_TO_TICKS(50));
        (void)hosino_bili_wifi_leave(&wifi);
    }
    if(result==ESP_OK&&!active(context)) result=ESP_ERR_INVALID_STATE;
    if(result==ESP_OK) {
        trace.phase("publish","无法把下载文件保存到离线列表");
        if(!writeMeta(paths.partMeta,item)||!removeFile(paths.meta)||rename(paths.partMeta,paths.meta)) result=ESP_FAIL;
        else if(rename(paths.partVideo,paths.video)!=0) { removeFile(paths.meta); result=ESP_FAIL; }
        else trace.phase("saved",nullptr);
        if(result!=ESP_OK) ESP_LOGW(DownloadTag,"SD_PUBLISH errno=%d",errno);
    }
    if(result!=ESP_OK) { removeFile(paths.partVideo); removeFile(paths.partMeta); }
    return trace.finish(result);
}

esp_err_t BiliOfflineStore::list(BiliOfflineItem *items,size_t capacity,size_t offset,size_t &count,bool &more)
{
    count=0;
    more=false;
    if(!items||!capacity) return ESP_ERR_INVALID_ARG;
    Lease lease;
    if(const esp_err_t error=storage_service_acquire(&lease.value);error!=ESP_OK) return error;
    DIR *folder=opendir(Directory);
    if(!folder) return errno==ENOENT?ESP_OK:ESP_FAIL;
    int endError=0;
    for(;;) {
        errno=0;
        const auto *entry=readdir(folder);
        if(!entry) { endError=errno; break; }
        uint64_t cid;
        char bvid[13];
        if(!parseMetaName(entry->d_name,bvid,cid)) continue;
        Paths paths;
        makePaths(bvid,cid,paths);
        BiliOfflineItem item;
        if(!readBundle(paths,bvid,cid,item)) continue;
        if(offset) { --offset; continue; }
        if(count==capacity) { more=true; break; }
        items[count++]=item;
    }
    return closedir(folder)==0&&!endError?ESP_OK:ESP_FAIL;
}

esp_err_t BiliOfflineStore::localPath(const char *bvid,uint64_t cid,char *path,size_t capacity)
{
    if(!path||!capacity) return ESP_ERR_INVALID_ARG;
    path[0]=0;
    Paths paths;
    if(!makePaths(bvid,cid,paths)) return ESP_ERR_INVALID_ARG;
    Lease lease;
    if(const esp_err_t error=storage_service_acquire(&lease.value);error!=ESP_OK) return error;
    BiliOfflineItem item;
    if(!readBundle(paths,bvid,cid,item)) return ESP_ERR_NOT_FOUND;
    FILE *file=fopen(paths.video,"rb");
    if(!file) return ESP_ERR_NOT_FOUND;
    char header[12];
    const bool valid=fread(header,1,sizeof(header),file)==sizeof(header)&&riffAvi(header);
    if(fclose(file)||!valid) return ESP_ERR_INVALID_RESPONSE;
    const size_t length=strlen(paths.video)+1;
    if(length>capacity) return ESP_ERR_INVALID_SIZE;
    memcpy(path,paths.video,length);
    return ESP_OK;
}

esp_err_t BiliOfflineStore::remove(const char *bvid,uint64_t cid)
{
    Paths paths;
    if(!makePaths(bvid,cid,paths)) return ESP_ERR_INVALID_ARG;
    Lease lease;
    if(const esp_err_t error=storage_service_acquire(&lease.value);error!=ESP_OK) return error;
    BiliOfflineItem item;
    if(!readBundle(paths,bvid,cid,item)) return ESP_ERR_NOT_FOUND;
    if(!removeFile(paths.video)||!removeFile(paths.meta)) return ESP_FAIL;
    char asset[FilePathBytes];
    for(const char *suffix:{".cover",".danmaku",".cover.part",".danmaku.part"}) {
        assetPath(paths,asset,suffix);
        removeFile(asset);
    }
    return ESP_OK;
}

bool BiliOfflineStore::cacheCover(const char *bvid,uint64_t cid,const char *coverUrl,const BiliOfflineCallbacks &callbacks)
{
    if(!coverUrl||!coverUrl[0]) return false;
    Lease lease;
    Paths paths;
    if(!openBundle(bvid,cid,lease,paths)) return false;
    // The regular list cover cache may be disabled by the progress page.
    // Use a private one-shot instance of the same CDN and JPEG validation.
    auto store=CoverStore::create();
    if(!store||!store->desired(&coverUrl,1)||!store->service(active,const_cast<BiliOfflineCallbacks *>(&callbacks))) return false;
    const auto cover=store->copy(coverUrl);
    if(!cover||!active(const_cast<BiliOfflineCallbacks *>(&callbacks))) return false;
    char path[FilePathBytes],part[FilePathBytes];
    assetPath(paths,path,".cover"); assetPath(paths,part,".cover.part");
    FILE *file=fopen(part,"wb");
    if(!file) return false;
    const bool written=fwrite(CoverMagic,1,sizeof(CoverMagic),file)==sizeof(CoverMagic)&&
            fwrite(cover->pixels,1,CoverImage::Bytes,file)==CoverImage::Bytes;
    return finishAsset(file,written,part,path);
}

std::shared_ptr<const CoverImage> BiliOfflineStore::loadCover(const char *bvid,uint64_t cid)
{
    Lease lease;
    Paths paths;
    if(!openBundle(bvid,cid,lease,paths)) return {};
    char path[FilePathBytes];
    assetPath(paths,path,".cover");
    FILE *file=fopen(path,"rb");
    if(!file) return {};
    char signature[sizeof(CoverMagic)];
    const bool header=fread(signature,1,sizeof(signature),file)==sizeof(signature)&&!memcmp(signature,CoverMagic,sizeof(signature));
    if(!header) { fclose(file); return {}; }
    void *object=heap_caps_calloc(1,sizeof(CoverImage),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    void *pixels=heap_caps_aligned_alloc(16,CoverImage::Bytes,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    const bool complete=object&&pixels&&fread(pixels,1,CoverImage::Bytes,file)==CoverImage::Bytes&&fgetc(file)==EOF&&!ferror(file);
    if(fclose(file)||!complete) { heap_caps_free(object); heap_caps_free(pixels); return {}; }
    auto *image=new(object) CoverImage;
    image->pixels=static_cast<const uint8_t *>(pixels);
    return CoverPtr(image);
}

bool BiliOfflineStore::saveDanmaku(const char *bvid,uint64_t cid,const DanmakuBatch &batch)
{
    if(batch.cid!=cid||!validDanmaku(batch)) return false;
    Lease lease;
    Paths paths;
    if(!openBundle(bvid,cid,lease,paths)) return false;
    char path[FilePathBytes],part[FilePathBytes];
    assetPath(paths,path,".danmaku"); assetPath(paths,part,".danmaku.part");
    FILE *file=fopen(part,"wb");
    if(!file) return false;
    DanmakuRecord record;
    memcpy(record.cid,&cid,sizeof(record.cid));
    memcpy(record.end,&batch.end_ms,sizeof(record.end));
    record.count=batch.count;
    bool written=fwrite(&record,1,sizeof(record),file)==sizeof(record);
    for(unsigned i=0;written&&i<batch.count;++i) {
        DanmakuLine line;
        memcpy(line.time,&batch.items[i].time_ms,sizeof(line.time));
        hosino_chat_format_display(line.text,sizeof(line.text),batch.items[i].text);
        written=line.text[0]&&fwrite(&line,1,sizeof(line),file)==sizeof(line);
    }
    return finishAsset(file,written,part,path);
}

std::shared_ptr<const DanmakuBatch> BiliOfflineStore::loadDanmaku(const char *bvid,uint64_t cid)
{
    Lease lease;
    Paths paths;
    if(!openBundle(bvid,cid,lease,paths)) return {};
    char path[FilePathBytes];
    assetPath(paths,path,".danmaku");
    FILE *file=fopen(path,"rb");
    if(!file) return {};
    DanmakuRecord record;
    uint64_t storedCid=0;
    const bool header=fread(&record,1,sizeof(record),file)==sizeof(record)&&!memcmp(record.signature,"BDM1",4);
    memcpy(&storedCid,record.cid,sizeof(storedCid));
    if(!header||storedCid!=cid||record.count>MaxDanmakuItems) { fclose(file); return {}; }
    void *memory=heap_caps_malloc(sizeof(DanmakuBatch),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    if(!memory) { fclose(file); return {}; }
    auto batch=std::shared_ptr<DanmakuBatch>(new(memory) DanmakuBatch,[](DanmakuBatch *p){heap_caps_free(p);});
    batch->cid=storedCid;
    memcpy(&batch->end_ms,record.end,sizeof(record.end));
    batch->count=record.count;
    bool complete=true;
    for(unsigned i=0;complete&&i<batch->count;++i) {
        DanmakuLine line;
        complete=fread(&line,1,sizeof(line),file)==sizeof(line)&&strnlen(line.text,sizeof(line.text))<sizeof(line.text);
        if(!complete) break;
        auto &item=batch->items[i];
        memcpy(&item.time_ms,line.time,sizeof(line.time));
        hosino_chat_format_display(item.text,sizeof(item.text),line.text);
    }
    complete=complete&&fgetc(file)==EOF&&!ferror(file)&&validDanmaku(*batch);
    if(fclose(file)||!complete) return {};
    return batch;
}

} // namespace esp_brookesia::apps::bili
