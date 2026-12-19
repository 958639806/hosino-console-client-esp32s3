// SPDX-License-Identifier: Apache-2.0
#include "hg_journal.hpp"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"
#include <string.h>

namespace dy {
namespace {
constexpr int LikeCount=6,NoteCount=12;
constexpr uint32_t Magic=0x314a4748; // HGJ1
constexpr char Namespace[]="hg_watch",Key[]="journal_v1";
constexpr int64_t RetryUs=5000000;

// Explicit on-disk layout. No stream identifiers, permissions or login
// state are retained. A fresh detail lookup always checks playability.
struct Liked {
    char sid[20],title[264],author[112];
    uint16_t total;
    uint8_t local,reserved;
};
struct Entry {
    char sid[20];
    uint32_t ms;
    uint16_t episode;
    char text[104];
    uint16_t reserved;
};
struct Book {
    uint32_t magic;
    uint16_t likes,notes;
    Liked shows[LikeCount];
    Entry marks[NoteCount];
};
static_assert(sizeof(Liked)==400&&sizeof(Entry)==132&&sizeof(Book)==3992);
EXT_RAM_BSS_ATTR Book book;
EXT_RAM_BSS_ATTR Book stage;
StaticSemaphore_t mutexSpace;
SemaphoreHandle_t mutex=nullptr;
bool loaded=false,running=false,dirty=false;
int64_t retryAt=0;

struct Guard {
    Guard(){xSemaphoreTake(mutex,portMAX_DELAY);}
    ~Guard(){xSemaphoreGive(mutex);}
};
bool validId(const char *p){
    if(!p||p[0]=='0')return false;
    for(int i=0;i<19;i++)if(p[i]<'0'||p[i]>'9')return false;
    return !p[19];
}
bool validText(const char *p,size_t cap){
    if(!memchr(p,0,cap))return false;
    return p[strspn(p," \t\n\r")]!=0;
}
template<typename T>
bool validNote(const T &note){
    return validId(note.sid)&&note.episode&&note.ms<=86400000u&&validText(note.text,sizeof(note.text));
}
template<typename T>
bool same(const Entry &a,const T &b){
    return a.ms==b.ms&&a.episode==b.episode&&!strcmp(a.sid,b.sid)&&!strcmp(a.text,b.text);
}
bool validBook(const Book &b){
    if(b.magic!=Magic||b.likes>LikeCount||b.notes>NoteCount)return false;
    for(int i=0;i<b.likes;i++){
        const auto &v=b.shows[i];
        if(!validId(v.sid)||!validText(v.title,sizeof(v.title))||!memchr(v.author,0,sizeof(v.author))||
           v.local>1||v.reserved)return false;
        for(int j=0;j<i;j++)if(!strcmp(b.shows[j].sid,v.sid))return false;
    }
    for(int i=0;i<b.notes;i++){
        const auto &e=b.marks[i];
        if(!validNote(e)||e.reserved)return false;
        for(int j=0;j<i;j++)if(same(b.marks[j],e))return false;
    }
    return true;
}
esp_err_t restore(){
    nvs_handle_t handle;
    auto err=nvs_open(Namespace,NVS_READONLY,&handle);
    size_t bytes=sizeof(stage);
    if(err==ESP_OK){
        err=nvs_get_blob(handle,Key,&stage,&bytes);
        nvs_close(handle);
    }
    if(err==ESP_ERR_NVS_NOT_FOUND){
        memset(&stage,0,sizeof(stage));stage.magic=Magic;
        return ESP_OK;
    }
    // Corrupt, unreadable or newer layouts are not empty books.
    if(err!=ESP_OK)return err;
    return bytes==sizeof(stage)&&validBook(stage)?ESP_OK:ESP_ERR_INVALID_STATE;
}
esp_err_t store(){
    nvs_handle_t handle;
    auto err=nvs_open(Namespace,NVS_READWRITE,&handle);
    if(err==ESP_OK){
        err=nvs_set_blob(handle,Key,&stage,sizeof(stage));
        if(err==ESP_OK)err=nvs_commit(handle);
        nvs_close(handle);
    }
    return err;
}
void worker(void *){
    for(;;){
        bool read;
        {
            Guard g;
            read=!loaded;
            if(!read&&!dirty){running=false;break;}
            if(!read){stage=book;dirty=false;}
        }
        // Do not hold the UI lock across flash reads, writes or backoff.
        esp_err_t err=read?restore():store();
        {
            Guard g;
            if(err!=ESP_OK){
                if(!read)dirty=true;
                retryAt=esp_timer_get_time()+RetryUs;
                running=false;
            }else if(read){
                book=stage;loaded=true;
            }
        }
        if(err!=ESP_OK){
            ESP_LOGW("hg_journal","Storage unavailable (%d), retry later",int(err));
            break;
        }
    }
    vTaskDeleteWithCaps(nullptr);
}
// Called with the mutex held. A newly created worker cannot see an edit
// until the complete mutation has been made and dirty has been set.
bool schedule(){
    if(running)return true;
    if(esp_timer_get_time()<retryAt)return false;
    running=true;
    if(xTaskCreateWithCaps(worker,"hg_journal",4096,nullptr,2,nullptr,
                            MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT)==pdPASS)return true;
    running=false;retryAt=esp_timer_get_time()+RetryUs;
    return false;
}
int findLike(const char *sid){
    for(int i=0;i<book.likes;i++)if(!strcmp(book.shows[i].sid,sid))return i;
    return -1;
}
int findNote(const HgNote &n){
    for(int i=0;i<book.notes;i++)if(same(book.marks[i],n))return i;
    return -1;
}
} // namespace

bool hgJournalReady(){
    if(!mutex)mutex=xSemaphoreCreateMutexStatic(&mutexSpace);
    if(!mutex)return false;
    Guard g;
    if(!loaded||dirty)schedule();
    return loaded;
}
bool hgLiked(const char *sid){
    if(!validId(sid)||!hgJournalReady())return false;
    Guard g;return findLike(sid)>=0;
}
bool hgToggleLike(const Item &v){
    if(!validId(v.id)||!hgJournalReady())return false;
    Guard g;
    int i=findLike(v.id);
    if(i<0&&(book.likes==LikeCount||!validText(v.title,sizeof(v.title))||
             !memchr(v.author,0,sizeof(v.author))))return false;
    if(!schedule())return false;
    auto *rows=book.shows;
    if(i>=0){
        --book.likes;
        memmove(rows+i,rows+i+1,(book.likes-i)*sizeof(*rows));rows[book.likes]={};
    }else{
        memmove(rows+1,rows,book.likes*sizeof(*rows));++book.likes;
        auto &row=rows[0];row={};
        strcpy(row.sid,v.id);strcpy(row.title,v.title);strcpy(row.author,v.author);
        row.total=v.total;row.local=v.local;
    }
    dirty=true;return true;
}
int hgLikes(Item *out,int limit){
    if(!out||limit<=0||!hgJournalReady())return 0;
    Guard g;
    int n=0;
    for(;n<book.likes&&n<limit;n++){
        const auto &row=book.shows[n];
        auto &v=out[n];v=Item{};
        strcpy(v.id,row.sid);strcpy(v.title,row.title);strcpy(v.author,row.author);
        v.local=row.local;v.total=row.total;v.playable=false;
    }
    return n;
}
int hgNotes(const char *sid,HgNote *out,int limit){
    if(!out||limit<=0||!validId(sid)||!hgJournalReady())return 0;
    Guard g;
    int n=0;
    for(int i=0;i<book.notes&&n<limit;i++){
        const auto &row=book.marks[i];
        if(strcmp(sid,row.sid))continue;
        auto &v=out[n++];v=HgNote{};
        strcpy(v.sid,row.sid);strcpy(v.text,row.text);v.episode=row.episode;v.ms=row.ms;
    }
    return n;
}
bool hgAddNote(const HgNote &n){
    if(!validNote(n)||!hgJournalReady())return false;
    Guard g;
    if(book.notes==NoteCount||findNote(n)>=0||!schedule())return false;
    auto *rows=book.marks;
    memmove(rows+1,rows,book.notes*sizeof(*rows));++book.notes;
    auto &r=rows[0];r={};
    strcpy(r.sid,n.sid);strcpy(r.text,n.text);r.ms=n.ms;r.episode=n.episode;
    dirty=true;return true;
}
bool hgRemoveNote(const HgNote &n){
    if(!validNote(n)||!hgJournalReady())return false;
    Guard g;
    int i=findNote(n);
    if(i<0||!schedule())return false;
    --book.notes;
    auto *rows=book.marks;
    memmove(rows+i,rows+i+1,(book.notes-i)*sizeof(*rows));rows[book.notes]={};
    dirty=true;return true;
}
} // namespace dy
