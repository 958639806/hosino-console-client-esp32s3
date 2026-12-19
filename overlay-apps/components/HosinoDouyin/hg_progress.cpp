// SPDX-License-Identifier: Apache-2.0
#include "dy_control.hpp"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include <string.h>

namespace dy {
namespace {
constexpr unsigned Limit=16;
constexpr uint32_t MaxPosition=24*60*60*1000u;
constexpr char Space[]="hg_watch", Key[]="resume_v1";
struct Record {
    uint64_t id;
    uint32_t ms;
    uint16_t episode, reserved;
};
struct Book {
    uint32_t version, count;
    Record rows[Limit];
};
static_assert(sizeof(Record)==16 && sizeof(Book)==264);
portMUX_TYPE mux=portMUX_INITIALIZER_UNLOCKED;
Book cache{};
bool loaded=false, dirty=false, running=false;

// IDs arrive as exactly 19 decimal digits. Never round them through a double.
uint64_t series(const char *s){
    if(!s)return 0;
    uint64_t id=0;
    for(int i=0;i<19;i++){
        if(s[i]<'0'||s[i]>'9')return 0;
        id=id*10+unsigned(s[i]-'0');
    }
    return s[19]?0:id;
}
unsigned locate(const Book &book,uint64_t id){
    unsigned i=0;
    while(i<book.count&&book.rows[i].id!=id)++i;
    return i;
}
bool valid(const Book &book){
    if(book.version!=1||book.count>Limit)return false;
    for(unsigned i=0;i<book.count;i++){
        const Record &row=book.rows[i];
        if(!row.id||row.id>9999999999999999999ULL||!row.episode||row.ms>MaxPosition||
           row.reserved||locate(book,row.id)!=i)return false;
    }
    return true;
}
esp_err_t restore(Book &book){
    nvs_handle_t h;
    esp_err_t err=nvs_open(Space,NVS_READONLY,&h);
    size_t len=sizeof(book);
    if(err==ESP_OK){
        err=nvs_get_blob(h,Key,&book,&len);
        nvs_close(h);
    }
    if(err==ESP_ERR_NVS_NOT_FOUND||err==ESP_ERR_NVS_INVALID_LENGTH||
       (err==ESP_OK&&(len!=sizeof(book)||!valid(book)))){
        book={};return ESP_OK;
    }
    return err;
}
esp_err_t persist(const Book &book){
    nvs_handle_t h;
    esp_err_t err=nvs_open(Space,NVS_READWRITE,&h);
    if(err!=ESP_OK)return err;
    err=nvs_set_blob(h,Key,&book,sizeof(book));
    if(err==ESP_OK)err=nvs_commit(h);
    nvs_close(h);
    return err;
}

// No LVGL, screen or player pointer escapes the caller. A short-lived task
// owns all NVS access and gives its internal stack back when the batch ends.
void worker(void *){
    Book local{};
    unsigned fails=0;
    for(;;){
        portENTER_CRITICAL(&mux);
        bool read=!loaded;
        bool save=loaded&&dirty;
        if(save){local=cache;dirty=false;}
        if(!read&&!save)running=false;
        portEXIT_CRITICAL(&mux);
        if(!read&&!save)break;
        esp_err_t err=read?restore(local):persist(local);
        portENTER_CRITICAL(&mux);
        if(err==ESP_OK&&read){
            // A save can arrive while NVS is read. Keep newer RAM records in
            // front, then append the older persisted entries not yet present.
            for(unsigned i=0;i<local.count&&cache.count<Limit;i++){
                if(locate(cache,local.rows[i].id)==cache.count)cache.rows[cache.count++]=local.rows[i];
            }
            cache.version=1;loaded=true;
        }
        if(err!=ESP_OK&&save)dirty=true;
        fails=err==ESP_OK?0:fails+1;
        if(fails>=3)running=false;
        portEXIT_CRITICAL(&mux);
        if(fails>=3){
            ESP_LOGW("hg_progress","NVS unavailable (%d), retaining progress in memory",int(err));
            break;
        }
        if(fails)vTaskDelay(pdMS_TO_TICKS(80*fails));
    }
    vTaskDeleteWithCaps(nullptr);
}
void schedule(){
    portENTER_CRITICAL(&mux);
    const bool launch=!running&&(!loaded||dirty);
    if(launch)running=true;
    portEXIT_CRITICAL(&mux);
    if(launch&&xTaskCreateWithCaps(worker,"hg_resume",4096,nullptr,2,nullptr,
                                   MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT)!=pdPASS){
        portENTER_CRITICAL(&mux);running=false;portEXIT_CRITICAL(&mux);
        ESP_LOGW("hg_progress","No internal stack, retrying at next checkpoint");
    }
}
}

void saveProgress(const char *sid,uint16_t number,uint32_t ms){
    const uint64_t id=series(sid);
    if(!id||!number||ms>MaxPosition)return;
    portENTER_CRITICAL(&mux);
    const unsigned old=locate(cache,id);
    if(old||!cache.count||cache.rows[0].episode!=number||cache.rows[0].ms!=ms){
        const unsigned shift=old<Limit?old:Limit-1;
        if(shift)memmove(cache.rows+1,cache.rows,shift*sizeof(Record));
        if(old==cache.count&&cache.count<Limit)++cache.count;
        cache.version=1;cache.rows[0]={id,ms,number,0};dirty=true;
    }
    portEXIT_CRITICAL(&mux);
    schedule();
}

void loadProgress(const char *sid,uint16_t &number,uint32_t &ms){
    number=0;ms=0;
    const uint64_t id=series(sid);
    if(!id)return;
    schedule();
    for(unsigned attempt=0;;attempt++){
        portENTER_CRITICAL(&mux);
        const unsigned slot=locate(cache,id);
        const bool hit=slot<cache.count;
        if(hit){number=cache.rows[slot].episode;ms=cache.rows[slot].ms;}
        const bool wait=!hit&&!loaded&&running;
        portEXIT_CRITICAL(&mux);
        if(!wait||attempt>=6)return;
        vTaskDelay(1);
    }
}
}
