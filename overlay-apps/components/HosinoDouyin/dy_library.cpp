// SPDX-License-Identifier: Apache-2.0
#include "dy_library.hpp"
#include <string.h>

#ifdef ESP_PLATFORM
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "storage_service.h"
#include <errno.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>
#elif !defined(EXT_RAM_BSS_ATTR)
#define EXT_RAM_BSS_ATTR
#endif

namespace dy::library {
namespace {
constexpr int Limit=16, Terms=8;
constexpr unsigned SearchMask=8;
constexpr uint32_t MaxMs=24u*60u*60u*1000u;

// Do not persist raw Item structs, pointers, access tokens or stream URLs.
struct Row {
    char id[20], title[264], author[112], likes[16];
    uint32_t ms, position;
};
struct Book {
    uint32_t magic, sequence;
    uint8_t quality, autoNext, resume, nterms, count[3], reserved;
    char terms[Terms][104];
    Row rows[3][Limit];
    uint32_t crc;
};
static_assert(sizeof(Row)==420 && sizeof(Book)==21012);
EXT_RAM_BSS_ATTR Book book;
bool initialized=false, loaded=false, online=false;
bool dirty=false, urgent=false, scrub=false, changedPrefs=false;
unsigned cleared=0;

#ifdef ESP_PLATFORM
bool active=false, running=false;
// Removal before the first asynchronous card read completes must also win
// over an older on-disk copy. Keep these IDs only while merging is possible.
EXT_RAM_BSS_ATTR char removed[3][Limit][20];
bool merged=false;
StaticSemaphore_t mutexStorage;
SemaphoreHandle_t mutex=nullptr;
struct Guard {
    Guard(){if(mutex)xSemaphoreTake(mutex,portMAX_DELAY);}
    ~Guard(){if(mutex)xSemaphoreGive(mutex);}
};
#else
struct Guard { Guard(){} ~Guard(){} };
#endif
bool validId(const char *s){
    if(!s)return false;
    for(int i=0;i<19;++i)if(s[i]<'0'||s[i]>'9')return false;
    return !s[19];
}
bool validShelf(int n){return n>=0 && n<3;}
int locate(int shelf,const char *id){
    for(int i=0;i<book.count[shelf];++i)if(!strcmp(id,book.rows[shelf][i].id))return i;
    return -1;
}
void changed(bool prompt=true,bool erase=false){
    dirty=true;
    urgent|=prompt;
    scrub|=erase;
}
void store(int shelf,const Item &item,uint32_t pos){
    Row *rows=book.rows[shelf];
    auto &n=book.count[shelf];
    const int old=locate(shelf,item.id);
    if(old==0 && shelf==int(Shelf::Recent) && rows[0].ms==item.ms){
        if(rows[0].position!=pos){rows[0].position=pos;changed(false);}
        return;
    }
    const int shift=old>=0?old:(n<Limit?n:Limit-1);
    if(shift)memmove(rows+1,rows,shift*sizeof(Row));
    if(old<0 && n<Limit)++n;
    Row &r=rows[0];
    memset(&r,0,sizeof(r));
    memcpy(r.id,item.id,sizeof(r.id));
    memcpy(r.title,item.title,strnlen(item.title,sizeof(r.title)-1));
    memcpy(r.author,item.author,strnlen(item.author,sizeof(r.author)-1));
    memcpy(r.likes,item.likes,strnlen(item.likes,sizeof(r.likes)-1));
    r.ms=item.ms<=MaxMs?item.ms:0;
    r.position=pos;
    changed(shelf!=int(Shelf::Recent));
}
int findTerm(const char *term){
    for(int i=0;i<book.nterms;++i)if(!strcmp(book.terms[i],term))return i;
    return -1;
}

#ifdef ESP_PLATFORM
bool wasRemoved(int s,const char *id){
    for(int i=0;i<Limit;++i)if(!strcmp(removed[s][i],id))return true;
    return false;
}
void excludeOnMerge(int s,const char *id){
    if(merged||wasRemoved(s,id))return;
    memmove(removed[s]+1,removed[s],(Limit-1)*sizeof(removed[s][0]));
    memcpy(removed[s][0],id,20);
    changed(true,true);
}
// Two complete snapshots: a cancelled write never destroys the last good
// generation. All TF file handles are closed before returning the lease.
constexpr uint32_t Magic=0x314c5944; // DYL1, little-endian
constexpr const char *Files[]={STORAGE_SERVICE_MOUNT_POINT "/Waveshare/Douyin/DYL1A.DAT",
                               STORAGE_SERVICE_MOUNT_POINT "/Waveshare/Douyin/DYL1B.DAT"};
uint32_t boundGeneration=0;
uint32_t checksum(const Book &b){
    uint32_t crc=~0u;
    const auto *p=reinterpret_cast<const uint8_t *>(&b);
    for(unsigned i=0;i<sizeof(Book)-4;++i){
        crc^=p[i];
        for(int bit=0;bit<8;++bit)crc=(crc>>1)^((crc&1)?0xedb88320u:0);
    }
    return ~crc;
}
bool validBook(const Book &b){
    if(b.magic!=Magic||b.quality>2||b.autoNext>1||b.resume>1||b.nterms>Terms||
       b.reserved||b.crc!=checksum(b))return false;
    for(int i=0;i<b.nterms;++i)
        if(!b.terms[i][0]||b.terms[i][103])return false;
    for(int s=0;s<3;++s){
        if(b.count[s]>Limit)return false;
        for(int i=0;i<b.count[s];++i){
            auto &r=b.rows[s][i];
            if(!validId(r.id)||r.title[263]||r.author[111]||r.likes[15]||
               r.ms>MaxMs||r.position>r.ms)return false;
        }
    }
    return true;
}
bool directory(const char *p){return mkdir(p,0700)==0||errno==EEXIST;}
enum class Read { Good, Missing, Damaged, Error };
Read readSlot(int n,Book &b){
    FILE *f=fopen(Files[n],"rb");
    if(!f)return errno==ENOENT?Read::Missing:Read::Error;
    size_t len=fread(&b,1,sizeof(b),f);
    const bool trailing=fgetc(f)!=EOF;
    const bool failed=ferror(f)!=0;
    if(fclose(f)!=0||failed||trailing)return Read::Error;
    if(len>=4&&b.magic!=Magic)return Read::Error; // foreign file, do not truncate
    if(len!=sizeof(b)||!validBook(b))return Read::Damaged;
    return Read::Good;
}
bool writeSlot(int n,Book &b){
    b.crc=checksum(b);
    FILE *f=fopen(Files[n],"wb");
    if(!f)return false;
    bool ok=fwrite(&b,1,sizeof(b),f)==sizeof(b)&&fflush(f)==0&&fsync(fileno(f))==0;
    return fclose(f)==0&&ok;
}
void merge(const Book &disk){
    // UI edits that happened during the first card read are newer. Clearing
    // a shelf while loading must not resurrect its old contents.
    if(!changedPrefs){
        book.quality=disk.quality;book.autoNext=disk.autoNext;book.resume=disk.resume;
    }
    if(!(cleared&SearchMask)){
        for(int i=0;i<disk.nterms&&book.nterms<Terms;++i)
            if(findTerm(disk.terms[i])<0)memcpy(book.terms[book.nterms++],disk.terms[i],104);
    }
    for(int s=0;s<3;++s)if(!(cleared&(1u<<s))){
        for(int i=0;i<disk.count[s]&&book.count[s]<Limit;++i){
            const auto &row=disk.rows[s][i];
            if(locate(s,row.id)<0&&!wasRemoved(s,row.id))book.rows[s][book.count[s]++]=row;
        }
    }
}
bool restore(Book &temp,int &slot,uint32_t &sequence,uint32_t generation){
    // Never send one card's private data to a replacement card, including
    // when a user safely ejected it and inserted another card mid-session.
    if(boundGeneration&&boundGeneration!=generation)return false;
    if(!directory(STORAGE_SERVICE_MOUNT_POINT "/Waveshare")||
       !directory(STORAGE_SERVICE_MOUNT_POINT "/Waveshare/Douyin"))return false;
    const Read a=readSlot(0,temp);
    uint32_t first=a==Read::Good?temp.sequence:0;
    const Read b=readSlot(1,temp);
    slot=-1;
    if(b==Read::Good&&(a!=Read::Good||int32_t(temp.sequence-first)>0))slot=1;
    else if(a==Read::Good){
        if(readSlot(0,temp)!=Read::Good)return false;
        slot=0;
    }
    const bool usable=a!=Read::Error&&b!=Read::Error;
    if(slot>=0)sequence=temp.sequence;
    if(slot>=0||usable){
        Guard g;
        if(slot>=0&&!merged)merge(temp);
        merged=true;
        boundGeneration=generation;
        memset(removed,0,sizeof(removed));
    }
    return usable;
}
void worker(void *){
    Book *work=static_cast<Book *>(heap_caps_malloc(sizeof(Book),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
    int slot=-1;
    uint32_t seq=0;
    bool available=false;
    storage_service_lease_t lease{};
    if(work&&storage_service_acquire(&lease)==ESP_OK){
        available=restore(*work,slot,seq,lease.generation);
        storage_service_release(&lease);
    }
    {
        Guard g;
        loaded=true;online=available;
    }
    int64_t last=esp_timer_get_time();
    for(;;){
        bool save=false,wipe=false,exit=false;
        {
            Guard g;
            if(available&&dirty&&(!active||urgent||esp_timer_get_time()-last>=15000000)){
                *work=book;wipe=scrub;save=true;dirty=urgent=scrub=false;
            }else if(!active||!available){
                running=false;exit=true;
            }
        }
        if(exit)break;
        if(!save){
            vTaskDelay(pdMS_TO_TICKS(200));
            continue;
        }
        bool ok=false;
        if(storage_service_acquire(&lease)==ESP_OK){
            if(lease.generation==boundGeneration){
                work->magic=Magic;work->sequence=++seq;
                const int next=slot==0?1:0;
                ok=writeSlot(next,*work);
                if(ok){
                    // Explicit removal also retires the stale backup.
                    if(wipe&&slot>=0)ok=writeSlot(slot,*work);
                    slot=next;
                }
            }
            storage_service_release(&lease);
        }
        last=esp_timer_get_time();
        if(!ok){
            Guard g;
            changed(true,wipe);available=online=false;
        }
    }
    heap_caps_free(work);
    vTaskDeleteWithCaps(nullptr);
}
#endif
} // namespace

void init(){
#ifdef ESP_PLATFORM
    if(!mutex)mutex=xSemaphoreCreateMutexStatic(&mutexStorage);
#endif
    Guard g;
    if(!initialized){
        book.autoNext=book.resume=1;
        initialized=true;
    }
#ifdef ESP_PLATFORM
    active=true;
    if(running)return;
    online=loaded=false;
    running=true;
    if(!mutex||xTaskCreateWithCaps(worker,"dy_save",7168,nullptr,2,nullptr,
                                  MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT)!=pdPASS){
        running=false;loaded=true;
    }
#else
    loaded=true;
#endif
}
bool ready(){Guard g;return loaded;}
bool persistent(){Guard g;return online;}
void flush(){Guard g;if(dirty)urgent=true;}
void shutdown(){
    Guard g;
    if(dirty)urgent=true;
#ifdef ESP_PLATFORM
    active=false;
#endif
}
bool contains(Shelf shelf,const char *id){
    Guard g;
    return validShelf(int(shelf))&&validId(id)&&locate(int(shelf),id)>=0;
}
bool set(Shelf shelf,const Item &clip,bool enabled){
    const int s=int(shelf);
    if(!validShelf(s)||!validId(clip.id))return false;
    Guard g;
    const int old=locate(s,clip.id);
#ifdef ESP_PLATFORM
    if(!enabled)excludeOnMerge(s,clip.id);
#endif
    if(enabled){
        if(old<0)store(s,clip,0);
    }else if(old>=0){
        auto &n=book.count[s];
        --n;
        Row *r=book.rows[s];
        if(n>old)memmove(r+old,r+old+1,(n-old)*sizeof(Row));
        memset(r+n,0,sizeof(Row));
        changed(true,true);
    }
    return true;
}
int list(Shelf shelf,Item *out,int limit){
    int s=int(shelf);
    if(!validShelf(s)||!out||limit<=0)return 0;
    Guard g;
    int n=book.count[s]<limit?book.count[s]:limit;
    for(int i=0;i<n;++i){
        auto &r=book.rows[s][i];
        out[i]=Item{};
        memcpy(out[i].id,r.id,sizeof(r.id));memcpy(out[i].title,r.title,sizeof(r.title));
        memcpy(out[i].author,r.author,sizeof(r.author));memcpy(out[i].likes,r.likes,sizeof(r.likes));
        out[i].ms=r.ms;
    }
    return n;
}
void clear(Shelf shelf){
    const int s=int(shelf);
    if(!validShelf(s))return;
    Guard g;
    cleared|=1u<<s;
    memset(book.rows[s],0,sizeof(book.rows[s]));book.count[s]=0;
    changed(true,true);
}
void remember(const Item &clip,uint32_t ms){
    if(!validId(clip.id)||clip.ms>MaxMs)return;
    Guard g;
    store(int(Shelf::Recent),clip,ms>=clip.ms||clip.ms-ms<=1200?0:ms);
}
uint32_t position(const char *id){
    if(!validId(id))return 0;
    Guard g;
    int i=locate(int(Shelf::Recent),id);
    return i<0?0:book.rows[int(Shelf::Recent)][i].position;
}
void search(const char *term){
    if(!term)return;
    while(*term==' '||*term=='\t')++term;
    size_t len=strnlen(term,104);
    if(!len||len==104)return;
    while(len&&(term[len-1]==' '||term[len-1]=='\t'))--len;
    if(!len)return;
    char value[104]{};memcpy(value,term,len);
    Guard g;
    const int old=findTerm(value);
    if(old==0)return;
    int shift=old>=0?old:book.nterms<Terms?book.nterms:Terms-1;
    if(shift)memmove(book.terms+1,book.terms,shift*104);
    if(old<0 && book.nterms<Terms)++book.nterms;
    memcpy(book.terms[0],value,104);
    changed();
}
int searches(char out[][104],int limit){
    if(!out||limit<=0)return 0;
    Guard g;
    int n=book.nterms<limit?book.nterms:limit;
    memcpy(out,book.terms,n*104);
    return n;
}
void clearSearches(){
    Guard g;
    cleared|=SearchMask;book.nterms=0;memset(book.terms,0,sizeof(book.terms));
    changed(true,true);
}
Prefs prefs(){
    Guard g;
    if(!initialized)return {};
    return {Profile(book.quality),book.autoNext!=0,book.resume!=0};
}
void savePrefs(Prefs value){
    if(unsigned(value.quality)>2)return;
    Guard g;
    changedPrefs=true;
    if(book.quality!=uint8_t(value.quality)||book.autoNext!=value.autoNext||book.resume!=value.resume||!loaded){
        book.quality=uint8_t(value.quality);book.autoNext=value.autoNext;book.resume=value.resume;
        changed();
    }
}
} // namespace dy::library
