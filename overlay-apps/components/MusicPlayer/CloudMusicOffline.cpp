// SPDX-License-Identifier: Apache-2.0
#include "CloudMusicOffline.hpp"
#include "CloudMusicClient.hpp"
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cinttypes>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <mutex>
#include <new>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/idf_additions.h"
#include "hosino_jpegdec.h"
#include "hosino_chat_display.h"
#include "hosino_network_policy.h"
#include "mbedtls/sha256.h"
#include "storage_service.h"

namespace esp_brookesia::apps::ncm::offline {
namespace {
constexpr char Root[]=STORAGE_SERVICE_MOUNT_POINT "/NcmOffline";
constexpr char Pending[]=STORAGE_SERVICE_MOUNT_POINT "/NcmOffline/pending";
constexpr char Music[]=STORAGE_SERVICE_MOUNT_POINT "/Music";
constexpr char Formats[][5]={"mp3","flac","m4a","aac","wav"};
constexpr uint32_t MaxAudio=256U*1024*1024, MinAudio=12;
constexpr size_t Block=8192;
constexpr size_t CoverBytes=SongDetails::CoverSize*SongDetails::CoverSize*2;
constexpr unsigned MaxLines=400, MaxLineBytes=LyricLine::MaxBytes, MaxLyricsBytes=96*1024;
constexpr size_t UrlCapacity=2048;
constexpr size_t MaxCreditBytes=2048;
constexpr char AuthorUrl[]="https://incompetech.com/music/royalty-free/mp3-royaltyfree/Monkeys%20Spinning%20Monkeys.mp3";

constexpr char Unmodified[]="Audio file saved without modification.";
constexpr uint8_t AuthorSha[32]={
    0xa5,0xbb,0x34,0x5c,0x23,0x84,0x9a,0xd0,0x78,0x6a,0xa0,0xbc,0x51,0x57,0xa9,0xf2,
    0xd4,0x03,0x96,0x60,0xfe,0x00,0x28,0x2e,0x55,0x75,0x4d,0x47,0x5f,0x36,0xdc,0x14
};

std::mutex stateMutex, stagingMutex;
Status state;
std::atomic_bool stopping{false};

struct Lease {
    storage_service_lease_t token{};
    ~Lease() { storage_service_release(&token); }
};

// The published directory is immutable. Readers never inspect "pending".
// Explicit little-endian ESP32 disk layout, independent of the Item struct.
struct __attribute__((packed)) Record {
    char magic[4]={'N','C','M','1'};
    uint64_t id=0;
    uint32_t bytes=0, duration=0, bitrate=0;
    char format[5]{}, name[128]{}, by[80]{};
};
static_assert(sizeof(Record)==237);

struct TransferStats {
    int64_t openUs=0,readUs=0,writeUs=0,hashUs=0,syncUs=0;
    uint64_t netBytes=0;
    unsigned attempts=0;
    bool cached=false;
};

struct TimedPhase {
    int64_t &sum;
    int64_t start=esp_timer_get_time();
    ~TimedPhase() { sum+=esp_timer_get_time()-start; }
};

struct Job {
    TransferStats stats;
    Record record{};
    char url[UrlCapacity]{};
    char credit[MaxCreditBytes+1]{};
    bool author=false;
    uint32_t expected=0;
    std::shared_ptr<const SongDetails> details;
};

struct File {
    FILE *fp;
    explicit File(const char *path,const char *mode):fp(fopen(path,mode)) {}
    ~File() { if(fp) fclose(fp); }
    bool syncClose() {
        const bool ok=fflush(fp)==0 && fsync(fileno(fp))==0;
        const int closed=fclose(fp);
        fp=nullptr;
        return ok && closed==0;
    }
};

const char *audioFormat(const char *name)
{
    if(name && strnlen(name,5)<5) {
        for(const auto &format:Formats) if(!strcasecmp(format,name)) return format;
    }
    return nullptr;
}

struct Bundle {
    char folder[96]{}, record[112]{}, details[112]{}, credit[112]{};
    explicit Bundle(uint64_t id) {
        if(id) snprintf(folder,sizeof(folder),"%s/%" PRIu64,Root,id);
        else snprintf(folder,sizeof(folder),"%s",Pending);
        snprintf(record,sizeof(record),"%s/song.bin",folder);
        snprintf(details,sizeof(details),"%s/extras.bin",folder);
        snprintf(credit,sizeof(credit),"%s/CREDIT.txt",folder);
    }
    void audio(const char *format,char (&path)[112]) const {
        snprintf(path,sizeof(path),"%s/audio.%.4s",folder,format);
    }
};

bool removeFile(const char *path)
{
    return unlink(path)==0 || errno==ENOENT;
}

// Only remove files in the private staging directory with our known names.
// A card removed mid-transfer is recovered on next browse or download.
bool clearStaging()
{
    struct stat st{};
    if(stat(Pending,&st)!=0) return errno==ENOENT;
    if(!S_ISDIR(st.st_mode)) return false;
    Bundle stage(0);
    if(!removeFile(stage.record) || !removeFile(stage.details) || !removeFile(stage.credit)) return false;
    for(const auto &format:Formats) {
        char path[112];
        stage.audio(format,path);
        if(!removeFile(path)) return false;
    }
    return rmdir(Pending)==0 || errno==ENOENT;
}

bool recordFor(const Bundle &bundle,uint64_t id,Record &record)
{
    File file(bundle.record,"rb");
    if(!file.fp || fread(&record,1,sizeof(record),file.fp)!=sizeof(record) ||
       fgetc(file.fp)!=EOF || ferror(file.fp)) return false;
    if(memcmp(record.magic,"NCM1",4) || !id || record.id!=id ||
       record.bytes<MinAudio || record.bytes>MaxAudio ||
       !record.name[0] || !memchr(record.name,0,sizeof(record.name)) ||
       !memchr(record.by,0,sizeof(record.by)) || !audioFormat(record.format)) return false;
    char path[112];
    bundle.audio(audioFormat(record.format),path);
    struct stat st{};
    return stat(path,&st)==0 && S_ISREG(st.st_mode) && st.st_size==record.bytes;
}

Item asItem(const Record &record)
{
    Item out{};
    out.id=record.id;
    out.duration=record.duration;
    static_assert(sizeof(out.name)==sizeof(record.name) && sizeof(out.by)==sizeof(record.by));
    memcpy(out.name,record.name,sizeof(out.name));
    memcpy(out.by,record.by,sizeof(out.by));
    return out;
}

uint64_t directoryId(const char *s)
{
    uint64_t id=0;
    if(*s=='0') return 0;
    while(*s) {
        if(*s<'0' || *s>'9') return 0;
        const unsigned digit=*s++-'0';
        if(id>(UINT64_MAX-digit)/10) return 0;
        id=id*10+digit;
    }
    return id;
}

uint64_t localId(const char *path)
{
    uint64_t hash=14695981039346656037ULL;
    for(const unsigned char *p=reinterpret_cast<const unsigned char *>(path+sizeof(Music));*p;++p) {
        const unsigned char c=(*p>='A' && *p<='Z')?*p+32:*p;
        hash=(hash^c)*1099511628211ULL;
    }
    return hash|(UINT64_C(1)<<63);
}

struct LocalScan {
    Item *out=nullptr;
    unsigned offset=0,capacity=0,count=0;
    uint64_t target=0;
    char found[HOSINO_MEDIA_PATH_MAX]{};
    bool more=false;
    bool finished() const { return more || found[0]; }
};

// FAT supplies DT_REG/DT_DIR, regardless of filename encoding. Only directory
// entries from this card can contribute path segments. Keep stack and open
// directory handles bounded while allowing artist/album subfolders.
esp_err_t scanLocal(const char *folder,unsigned depth,LocalScan &scan)
{
    DIR *dir=opendir(folder);
    if(!dir) return errno==ENOENT?ESP_OK:ESP_FAIL;
    esp_err_t err=ESP_OK;
    while(!scan.finished()) {
        errno=0;
        const auto *entry=readdir(dir);
        if(!entry) { if(errno) err=ESP_FAIL; break; }
        const char *name=entry->d_name;
        if(name[0]=='.' || strpbrk(name,"/\\:?#")) continue;
        const char *dot=strrchr(name,'.');
        const bool isFolder=entry->d_type==DT_DIR;
        if(isFolder?depth>=3:entry->d_type!=DT_REG || !dot || !audioFormat(dot+1)) continue;
        char path[HOSINO_MEDIA_PATH_MAX];
        if(snprintf(path,sizeof(path),"%s/%s",folder,name)>=static_cast<int>(sizeof(path))) continue;
        if(isFolder) {
            err=scanLocal(path,depth+1,scan);
            if(err!=ESP_OK) break;
            continue;
        }
        const uint64_t id=localId(path);
        if(scan.target && scan.target!=id) continue;
        if(scan.offset) { --scan.offset; continue; }
        if(scan.count==scan.capacity) { scan.more=true; break; }
        auto &song=scan.out[scan.count++];
        song={};
        song.id=id;
        char title[sizeof(entry->d_name)]{};
        memcpy(title,name,static_cast<size_t>(dot-name));
        hosino_chat_format_display(song.name,sizeof(song.name),title);
        if(depth) hosino_chat_format_display(song.by,sizeof(song.by),strrchr(folder,'/')+1);
        if(scan.target) strcpy(scan.found,path);
    }
    return closedir(dir)==0?err:ESP_FAIL;
}

esp_err_t findLocal(uint64_t id,Item &song,char *out,size_t capacity)
{
    LocalScan scan{&song,0,1,0,id};
    const auto err=scanLocal(Music,0,scan);
    if(err!=ESP_OK) return err;
    if(!scan.found[0]) return ESP_ERR_NOT_FOUND;
    if(strlen(scan.found)>=capacity) return ESP_ERR_INVALID_SIZE;
    strcpy(out,scan.found);
    return ESP_OK;
}

bool timestamp(const char *start,const char *end,uint32_t &ms)
{
    unsigned minutes=0,seconds=0,fraction=0;
    if(start==end || *start<'0' || *start>'9') return false;
    while(start<end && *start>='0' && *start<='9') {
        minutes=minutes*10+(*start++-'0');
        if(minutes>=1440) return false;
    }
    if(end-start<3 || *start++!=':') return false;
    for(unsigned i=0;i<2;++i) {
        if(*start<'0' || *start>'9') return false;
        seconds=seconds*10+(*start++-'0');
    }
    if(seconds>=60) return false;
    if(start!=end) {
        if(*start++!='.' || start==end || end-start>3) return false;
        unsigned scale=100;
        while(start<end) {
            if(*start<'0' || *start>'9') return false;
            fraction+=(*start++-'0')*scale;
            scale/=10;
        }
    }
    ms=(minutes*60+seconds)*1000+fraction;
    return true;
}

void readLrc(const char *path,SongDetails &song)
{
    struct stat st{};
    if(stat(path,&st) || !S_ISREG(st.st_mode) || st.st_size<=0 || st.st_size>MaxLyricsBytes) return;
    File file(path,"rb");
    if(!file.fp) return;
    // Read once with an explicit cap. Covers CRLF, UTF-8 BOM, no final LF and
    // several timestamps sharing one lyric, without retaining the source file.
    std::string body(static_cast<size_t>(st.st_size),'\0');
    if(fread(body.data(),1,body.size(),file.fp)!=body.size() || body.find('\0')!=std::string::npos) return;
    char *line=body.data();
    if(!strncmp(line,"\xEF\xBB\xBF",3)) line+=3;
    size_t lyricBytes=0;
    while(*line && song.lyrics.size()<MaxLines) {
        char *next=line+strcspn(line,"\r\n");
        if(*next) { *next++=0; while(*next=='\r' || *next=='\n') ++next; }
        const char *text=line;
        while(*text=='[') {
            const char *close=strchr(text,']');
            uint32_t ms;
            if(!close || !timestamp(text+1,close,ms)) break;
            text=close+1;
        }
        const size_t bytes=strlen(text);
        if(bytes && bytes<=MaxLineBytes) {
            const char *tag=line;
            while(tag<text && song.lyrics.size()<MaxLines && lyricBytes+bytes<=MaxLyricsBytes) {
                const char *close=strchr(tag,']');
                uint32_t ms=0;
                timestamp(tag+1,close,ms);
                song.lyrics.push_back({ms,text});
                lyricBytes+=bytes;
                tag=close+1;
            }
        }
        line=next;
    }
    std::stable_sort(song.lyrics.begin(),song.lyrics.end(),[](const LyricLine &a,const LyricLine &b){return a.ms<b.ms;});
}

// The existing JPEGDEC backend accepts baseline images up to 480x480.
// Limit compressed input before asking the decoder to probe its dimensions.
std::unique_ptr<uint8_t[]> readCover(const char *path)
{
    struct stat st{};
    if(stat(path,&st) || !S_ISREG(st.st_mode) || st.st_size<16 || st.st_size>256*1024) return {};
    File file(path,"rb");
    if(!file.fp) return {};
    auto jpeg=std::unique_ptr<uint8_t[]>(new(std::nothrow) uint8_t[st.st_size]);
    if(!jpeg || fread(jpeg.get(),1,st.st_size,file.fp)!=static_cast<size_t>(st.st_size)) return {};
    const auto *ops=hosino_jpegdec_get_ops();
    esp_video_dec_cfg_t cfg{};
    cfg.codec_type=ESP_VIDEO_CODEC_TYPE_MJPEG;
    cfg.out_fmt=ESP_VIDEO_CODEC_PIXEL_FMT_RGB565_LE;
    esp_video_dec_handle_t decoder=nullptr;
    if(!ops || ops->open(&cfg,&decoder)!=ESP_VC_ERR_OK) return {};
    esp_video_dec_in_frame_t in{};
    in.data=jpeg.get(); in.size=st.st_size;
    esp_video_dec_out_frame_t out{};
    esp_video_codec_frame_info_t info{};
    std::unique_ptr<uint8_t[]> cover;
    if(ops->decode(decoder,&in,&out)==ESP_VC_ERR_BUF_NOT_ENOUGH &&
       ops->get_frame_info(decoder,&info)==ESP_VC_ERR_OK) {
        const unsigned w=info.res.width,h=info.res.height;
        if(w && h && w<=480 && h<=480) {
            const size_t bytes=w*h*2;
            auto *decoded=static_cast<uint8_t *>(heap_caps_aligned_alloc(16,bytes,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
            if(decoded) {
                out.data=decoded;
                out.size=bytes;
                if(ops->decode(decoder,&in,&out)==ESP_VC_ERR_OK && out.decoded_size==bytes)
                    cover.reset(new(std::nothrow) uint8_t[CoverBytes]);
                if(cover) {
                    const unsigned side=std::min(w,h), edge=SongDetails::CoverSize;
                    for(unsigned y=0;y<edge;++y) for(unsigned x=0;x<edge;++x) {
                        const unsigned src=((h-side)/2+y*side/edge)*w+(w-side)/2+x*side/edge;
                        memcpy(cover.get()+2*(y*edge+x),decoded+2*src,2);
                    }
                }
                heap_caps_free(decoded);
            }
        }
    }
    ops->close(decoder);
    return cover;
}

std::shared_ptr<SongDetails> localDetails(uint64_t id)
{
    Item song;
    char path[HOSINO_MEDIA_PATH_MAX];
    if(findLocal(id,song,path,sizeof(path))!=ESP_OK) return {};
    auto details=std::make_shared<SongDetails>();
    details->id=id;
    const std::string stem(path,static_cast<size_t>(strrchr(path,'.')-path));
    readLrc((stem+".lrc").c_str(),*details);
    details->cover=readCover((stem+".jpg").c_str());
    if(!details->cover) {
        const std::string folder(path,static_cast<size_t>(strrchr(path,'/')-path));
        details->cover=readCover((folder+"/cover.jpg").c_str());
    }
    return details;
}

struct __attribute__((packed)) ExtraHeader {
    char magic[4]={'N','C','X','1'};
    uint64_t id=0;
    uint16_t count=0, cover=0;
};
struct __attribute__((packed)) LineHeader {
    uint32_t ms;
    uint16_t bytes;
};

bool writeDetails(const Bundle &stage,const SongDetails &details)
{
    if(details.lyrics.size()>MaxLines) return false;
    ExtraHeader header{};
    header.id=details.id;
    header.count=details.lyrics.size();
    header.cover=details.cover?1:0;
    File file(stage.details,"wb");
    if(!file.fp || fwrite(&header,sizeof(header),1,file.fp)!=1) return false;
    if(header.cover && fwrite(details.cover.get(),1,CoverBytes,file.fp)!=CoverBytes) return false;
    size_t total=0;
    uint32_t last=0;
    for(const auto &line:details.lyrics) {
        const size_t bytes=line.text.size();
        if(bytes>MaxLineBytes || (total+=bytes)>MaxLyricsBytes || line.ms<last ||
           line.text.find('\0')!=std::string::npos) return false;
        LineHeader entry{line.ms,static_cast<uint16_t>(bytes)};
        if(fwrite(&entry,sizeof(entry),1,file.fp)!=1 || fwrite(line.text.data(),1,bytes,file.fp)!=bytes)
            return false;
        last=line.ms;
    }
    return file.syncClose();
}

struct Digest {
    mbedtls_sha256_context ctx;
    Digest() { mbedtls_sha256_init(&ctx); }
    ~Digest() { mbedtls_sha256_free(&ctx); }
};

bool loadCredit(const Bundle &bundle,std::string &out)
{
    File file(bundle.credit,"rb");
    if(!file.fp) return false;
    char text[MaxCreditBytes+1]{};
    const size_t n=fread(text,1,sizeof(text),file.fp);
    if(!n || n>MaxCreditBytes || !feof(file.fp) || ferror(file.fp) || memchr(text,0,n)) return false;
    out.assign(text,n);
    return true;
}

bool matchesAudio(const char *format,const uint8_t *p)
{
    if(!strcmp(format,"mp3")) return !memcmp(p,"ID3",3) ||
        (p[0]==0xff && (p[1]&0xe0)==0xe0 && (p[1]&6)==2);
    if(!strcmp(format,"flac")) return !memcmp(p,"fLaC",4) || !memcmp(p,"ID3",3);
    if(!strcmp(format,"m4a")) return !memcmp(p+4,"ftyp",4);
    if(!strcmp(format,"aac")) return p[0]==0xff && (p[1]&0xf6)==0xf0;
    return !memcmp(p,"RIFF",4) && !memcmp(p+8,"WAVE",4);
}

void progress(uint32_t received,uint32_t total)
{
    std::lock_guard<std::mutex> lock(stateMutex);
    state.received=received;
    state.total=total;
}

struct Http {
    esp_http_client_handle_t handle;
    ~Http() { if(handle) esp_http_client_cleanup(handle); }
};

struct Attempt {
    esp_err_t error;
    bool retry=false;
};

Attempt receive(Job &job,const char *path,uint64_t available,char *buffer,int64_t deadline)
{
    progress(0,job.expected);
    auto &stats=job.stats;
    esp_http_client_config_t cfg{};
    cfg.url=job.url;
    cfg.timeout_ms=4000;
    cfg.buffer_size=Block;
    cfg.buffer_size_tx=3072;
    cfg.crt_bundle_attach=esp_crt_bundle_attach;
    cfg.disable_auto_redirect=true;
    Http http{esp_http_client_init(&cfg)};
    if(!http.handle) return {ESP_ERR_NO_MEM};
    if(esp_http_client_set_header(http.handle,"Accept-Encoding","identity")!=ESP_OK) return {ESP_FAIL};
    if(stopping.load()) return {ESP_ERR_INVALID_STATE};
    int64_t declared;
    {
        TimedPhase clock{stats.openUs};
        if(esp_http_client_open(http.handle,0)!=ESP_OK) return {ESP_FAIL,true};
        declared=esp_http_client_fetch_headers(http.handle);
    }
    const int code=esp_http_client_get_status_code(http.handle);
    if(declared<0 || code<0) return {ESP_FAIL,true};
    if(code!=200) return {ESP_ERR_INVALID_RESPONSE,code==408 || code==429 || (code>=500 && code<=599)};
    // Require an independent length from the authorization response or HTTP.
    // A clean socket close alone cannot establish a complete media file.
    if(declared>MaxAudio || (declared && job.expected && declared!=job.expected))
        return {ESP_ERR_INVALID_SIZE};
    const uint32_t total=job.expected?job.expected:static_cast<uint32_t>(declared);
    if(total<MinAudio) return {ESP_ERR_INVALID_SIZE};
    if(total>available) return {ESP_ERR_NO_MEM};
    progress(0,total);
    File file(path,"wb");
    if(!file.fp) return {ESP_FAIL};
    Digest digest;
    if(job.author) {
        TimedPhase clock{stats.hashUs};
        if(mbedtls_sha256_starts(&digest.ctx,0)) return {ESP_FAIL};
    }
    uint32_t written=0;
    uint8_t prefix[MinAudio]{};
    int64_t last=esp_timer_get_time();
    for(;;) {
        if(stopping.load()) return {ESP_ERR_INVALID_STATE};
        const int64_t now=esp_timer_get_time();
        if(now>=deadline || now-last>=16000000) return {ESP_ERR_TIMEOUT,true};
        const int n=esp_http_client_read(http.handle,buffer,Block);
        stats.readUs+=esp_timer_get_time()-now;
        if(n==-ESP_ERR_HTTP_EAGAIN) continue;
        if(n<0) return {ESP_FAIL,true};
        if(n==0) break;
        stats.netBytes+=static_cast<unsigned>(n);
        if(static_cast<unsigned>(n)>total-written) return {ESP_ERR_INVALID_SIZE};
        if(written<MinAudio) {
            memcpy(prefix+written,buffer,std::min<unsigned>(MinAudio-written,n));
            if(written+n>=MinAudio && !matchesAudio(job.record.format,prefix)) return {ESP_ERR_INVALID_RESPONSE};
        }
        {
            TimedPhase clock{stats.writeUs};
            if(fwrite(buffer,1,n,file.fp)!=static_cast<size_t>(n)) return {ESP_FAIL};
        }
        if(job.author) {
            TimedPhase clock{stats.hashUs};
            if(mbedtls_sha256_update(&digest.ctx,reinterpret_cast<const uint8_t *>(buffer),n)) return {ESP_FAIL};
        }
        written+=n;
        progress(written,total);
        last=esp_timer_get_time();
    }
    if(written!=total || !esp_http_client_is_complete_data_received(http.handle))
        return {ESP_ERR_INVALID_RESPONSE,true};
    if(job.author) {
        TimedPhase clock{stats.hashUs};
        uint8_t hash[32]{};
        if(mbedtls_sha256_finish(&digest.ctx,hash) || memcmp(hash,AuthorSha,sizeof(hash))) return {ESP_ERR_INVALID_CRC};
    }
    {
        TimedPhase clock{stats.syncUs};
        if(!file.syncClose()) return {ESP_FAIL};
    }
    job.record.bytes=written;
    return {ESP_OK};
}

esp_err_t download(Job &job)
{
    Lease lease;
    auto err=storage_service_acquire(&lease.token);
    if(err!=ESP_OK) return err;
    // No other writer can touch staging. List readers can still scan saved tracks.
    std::lock_guard<std::mutex> writer(stagingMutex);
    if(mkdir(Root,0775) && errno!=EEXIST) return ESP_FAIL;
    if(!clearStaging()) return ESP_FAIL;
    Bundle final(job.record.id), stage(0);
    struct stat st{};
    if(stat(final.folder,&st)==0) {
        Record existing;
        if(!recordFor(final,job.record.id,existing)) return ESP_ERR_INVALID_STATE;
        if(existing.bitrate!=job.record.bitrate || strcmp(existing.format,job.record.format) ||
           (job.expected && existing.bytes!=job.expected))
            return ESP_ERR_INVALID_STATE;
        if(job.author) {
            File credit(final.credit,"rb");
            if(!credit.fp) return ESP_ERR_INVALID_STATE;
            for(const char *s=job.credit;*s;++s)
                if(fgetc(credit.fp)!=static_cast<unsigned char>(*s)) return ESP_ERR_INVALID_STATE;
            if(fgetc(credit.fp)!=EOF || ferror(credit.fp)) return ESP_ERR_INVALID_STATE;
        }
        progress(existing.bytes,existing.bytes);
        job.stats.cached=true;
        return ESP_OK;
    }
    if(errno!=ENOENT) return ESP_FAIL;
    storage_service_info_t storage{};
    err=storage_service_get_info(&storage);
    if(err!=ESP_OK) return err;
    // Reserve sidecar bytes, FAT allocation units and directory entries.
    const uint64_t reserve=CoverBytes+MaxLyricsBytes+128U*1024U;
    if(storage.free_bytes<reserve+std::max(MinAudio,job.expected)) return ESP_ERR_NO_MEM;
    if(mkdir(Pending,0775)!=0) return ESP_FAIL;
    char path[112];
    stage.audio(job.record.format,path);
    auto *buffer=static_cast<char *>(heap_caps_malloc(Block,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
    err=ESP_ERR_NO_MEM;
    if(buffer) {
        const int64_t deadline=esp_timer_get_time()+15LL*60*1000000;
        for(unsigned i=0;i<3;++i) {
            ++job.stats.attempts;
            const auto result=receive(job,path,storage.free_bytes-reserve,buffer,deadline);
            err=result.error;
            if(!result.retry || stopping.load() || esp_timer_get_time()>=deadline || i==2) break;
            vTaskDelay(pdMS_TO_TICKS(300*(i+1)));
        }
        heap_caps_free(buffer);
    }
    if(err==ESP_OK && job.details && !writeDetails(stage,*job.details)) err=ESP_FAIL;
    if(err==ESP_OK && job.credit[0]) {
        File credit(stage.credit,"wb");
        if(!credit.fp || fputs(job.credit,credit.fp)==EOF || !credit.syncClose()) err=ESP_FAIL;
    }
    if(err==ESP_OK) {
        File meta(stage.record,"wb");
        if(!meta.fp || fwrite(&job.record,sizeof(job.record),1,meta.fp)!=1 || !meta.syncClose()) err=ESP_FAIL;
    }
    if(err==ESP_OK && stopping.load()) err=ESP_ERR_INVALID_STATE;
    if(err==ESP_OK && rename(Pending,final.folder)!=0) err=ESP_FAIL;
    if(err!=ESP_OK && !clearStaging()) return ESP_FAIL;
    return err;
}

void worker(void *arg)
{
    {
        std::unique_ptr<Job> job(static_cast<Job *>(arg));
        const int64_t start=esp_timer_get_time();
        const auto err=download(*job);
        const auto &s=job->stats;
        ESP_LOGI("ncm_download","NCM_DL attempts=%u result=%d cached=%u net_bytes=%" PRIu64
                 " saved_bytes=%" PRIu32 " elapsed_ms=%" PRIi64 " open_ms=%" PRIi64 " read_ms=%" PRIi64
                 " write_ms=%" PRIi64 " hash_ms=%" PRIi64 " sync_ms=%" PRIi64,
                 s.attempts,int(err),unsigned(s.cached),s.netBytes,err==ESP_OK?job->record.bytes:0U,
                 (esp_timer_get_time()-start)/1000,s.openUs/1000,s.readUs/1000,s.writeUs/1000,s.hashUs/1000,s.syncUs/1000);
        std::lock_guard<std::mutex> lock(stateMutex);
        state.error=err;
        state.stage=err==ESP_OK?Stage::Ready:(stopping.load()?Stage::Cancelled:Stage::Failed);
    }
    vTaskDeleteWithCaps(nullptr);
}
}

esp_err_t start(const Item &song,const char *url,const char *format,uint32_t expected,
                std::shared_ptr<const SongDetails> details,unsigned bitrate,const char *attribution)
{
    const char *ext=audioFormat(format);
    if(!ext) return ESP_ERR_NOT_SUPPORTED;
    const size_t creditBytes=attribution?strnlen(attribution,MaxCreditBytes+1):0;
    const bool author=url && (strcmp(url,AuthorUrl)==0) && song.id==403711640 && expected==5005207 &&
        bitrate==320000 && ext && !strcmp(ext,"mp3") && creditBytes>0;
    if(!song.id || isLocalFile(song.id) || !song.name[0] || !memchr(song.name,0,sizeof(song.name)) ||
       !memchr(song.by,0,sizeof(song.by)) || !url || strnlen(url,UrlCapacity)==UrlCapacity ||
       (!author && !hosino_ncm_audio_url(url)) || creditBytes>MaxCreditBytes ||
       (expected && (expected<MinAudio || expected>MaxAudio)) ||
       (details && details->id!=song.id)) return ESP_ERR_INVALID_ARG;
    auto job=std::unique_ptr<Job>(new(std::nothrow) Job);
    if(!job) return ESP_ERR_NO_MEM;
    strcpy(job->record.name,song.name);
    strcpy(job->record.by,song.by);
    strcpy(job->record.format,ext);
    strcpy(job->url,url);
    if(creditBytes) memcpy(job->credit,attribution,creditBytes);
    if(author && !strstr(job->credit,Unmodified)) {
        if(creditBytes+sizeof(Unmodified)>MaxCreditBytes) return ESP_ERR_INVALID_SIZE;
        job->credit[creditBytes]='\n';
        memcpy(job->credit+creditBytes+1,Unmodified,sizeof(Unmodified));
    }
    job->author=author;
    job->record.id=song.id;
    job->record.duration=song.duration;
    job->record.bitrate=bitrate;
    job->expected=expected;
    job->details=std::move(details);
    std::lock_guard<std::mutex> lock(stateMutex);
    if(state.stage==Stage::Downloading) return ESP_ERR_INVALID_STATE;
    stopping.store(false);
    state={Stage::Downloading,song.id,0,expected,ESP_OK};
    Job *owned=job.release();
    if(xTaskCreateWithCaps(worker,"ncm_download",8192,owned,3,nullptr,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT)!=pdPASS) {
        delete owned;
        state.stage=Stage::Failed;
        state.error=ESP_ERR_NO_MEM;
        return state.error;
    }
    return ESP_OK;
}

void cancel()
{
    std::lock_guard<std::mutex> lock(stateMutex);
    if(state.stage==Stage::Downloading) stopping.store(true);
}

Status status()
{
    std::lock_guard<std::mutex> lock(stateMutex);
    return state;
}

esp_err_t list(unsigned offset,Item *out,unsigned capacity,unsigned &count,bool &more)
{
    count=0;
    more=false;
    if(!out || !capacity) return ESP_ERR_INVALID_ARG;
    Lease lease;
    const auto err=storage_service_acquire(&lease.token);
    if(err!=ESP_OK) return err;
    {
        std::unique_lock<std::mutex> lock(stagingMutex,std::try_to_lock);
        if(lock.owns_lock() && !clearStaging()) return ESP_FAIL;
    }
    DIR *folder=opendir(Root);
    if(!folder && errno!=ENOENT) return ESP_FAIL;
    int endError=0;
    while(folder) {
        errno=0;
        const dirent *entry=readdir(folder);
        if(!entry) { endError=errno; break; }
        const auto id=directoryId(entry->d_name);
        if(!id || isLocalFile(id)) continue;
        Record record;
        if(!recordFor(Bundle(id),id,record)) continue;
        if(offset) { --offset; continue; }
        if(count==capacity) { more=true; break; }
        out[count++]=asItem(record);
    }
    if((folder && closedir(folder)!=0) || endError) return ESP_FAIL;
    if(more) return ESP_OK;
    LocalScan scan{out,offset,capacity,count};
    const auto localErr=scanLocal(Music,0,scan);
    count=scan.count;
    more=scan.more;
    return localErr;
}

esp_err_t resolve(uint64_t id,char *path,size_t capacity,Item *song,unsigned *bitrate)
{
    if(!id || !path || !capacity) return ESP_ERR_INVALID_ARG;
    path[0]=0;
    Lease lease;
    const auto err=storage_service_acquire(&lease.token);
    if(err!=ESP_OK) return err;
    if(isLocalFile(id)) {
        Item local;
        const auto result=findLocal(id,local,path,capacity);
        if(result!=ESP_OK) return result;
        if(song) *song=local;
        if(bitrate) *bitrate=0;
        return ESP_OK;
    }
    Bundle bundle(id);
    Record record;
    if(!recordFor(bundle,id,record)) return ESP_ERR_NOT_FOUND;
    char audio[112];
    bundle.audio(audioFormat(record.format),audio);
    if(strlen(audio)>=capacity) return ESP_ERR_INVALID_SIZE;
    strcpy(path,audio);
    if(song) *song=asItem(record);
    if(bitrate) *bitrate=record.bitrate;
    return ESP_OK;
}

std::shared_ptr<SongDetails> readDetails(uint64_t id)
{
    Lease lease;
    if(!id || storage_service_acquire(&lease.token)!=ESP_OK) return {};
    if(isLocalFile(id)) {
        try { return localDetails(id); }
        catch(const std::bad_alloc &) { return {}; }
    }
    Bundle bundle(id);
    Record record;
    if(!recordFor(bundle,id,record)) return {};
    File file(bundle.details,"rb");
    ExtraHeader header{};
    try {
        auto details=std::make_shared<SongDetails>();
        details->id=id;
        loadCredit(bundle,details->credit);
        if(!file.fp || fread(&header,sizeof(header),1,file.fp)!=1 || memcmp(header.magic,"NCX1",4) ||
           header.id!=id || header.cover>1 || header.count>MaxLines)
            return details->credit.empty()?nullptr:details;
        if(header.cover) {
            details->cover.reset(new(std::nothrow) uint8_t[CoverBytes]);
            if(!details->cover || fread(details->cover.get(),1,CoverBytes,file.fp)!=CoverBytes) return {};
        }
        details->lyrics.reserve(header.count);
        size_t total=0;
        uint32_t last=0;
        for(unsigned i=0;i<header.count;++i) {
            LineHeader line{};
            if(fread(&line,sizeof(line),1,file.fp)!=1 || line.bytes>MaxLineBytes ||
               (total+=line.bytes)>MaxLyricsBytes || line.ms<last) return {};
            LyricLine entry{line.ms,std::string(line.bytes,'\0')};
            if(fread(entry.text.data(),1,line.bytes,file.fp)!=line.bytes || entry.text.find('\0')!=std::string::npos)
                return {};
            details->lyrics.push_back(std::move(entry));
            last=line.ms;
        }
        if(fgetc(file.fp)!=EOF || ferror(file.fp)) return {};
        return details;
    } catch(const std::bad_alloc &) { return {}; }
}
}
