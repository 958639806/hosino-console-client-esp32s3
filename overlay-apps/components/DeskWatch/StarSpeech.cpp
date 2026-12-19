// SPDX-License-Identifier: Apache-2.0
#include "../HosinoConsole/StarSpeech.hpp"
#include "DeskPair.hpp"
#include <cstdio>
#include <cstring>
#include <strings.h>
#include <new>
#include "esp_http_client.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "bsp_board_extra.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

namespace star_speech {
namespace {
constexpr int MaxCharacters=240, Chunk=42, MaxAudio=960000;
constexpr auto Ext=MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT;
struct Guard {
    static SemaphoreHandle_t mutex(){
        static StaticSemaphore_t storage;
        static auto m=xSemaphoreCreateMutexStatic(&storage);
        return m;
    }
    Guard(){xSemaphoreTake(mutex(),portMAX_DELAY);}
    ~Guard(){xSemaphoreGive(mutex());}
};
struct Job {
    uint32_t id=0;
    bool cancelled=false,format=false;
    char text[MaxCharacters*4+1]{};
    // Sections use at least 12 characters unless this is the last one.
    uint16_t end[MaxCharacters/12+2]{};
    int parts=0;
    bool clipped=false;
    desk::Pair pair{};
    alignas(4) char scratch[4097]{};
    int16_t *audio=nullptr;
    int capacity=0;
    bool split(const char *input);
    const char *run();
    const char *receive(int part);
    bool live();
    void notify(State state,int part);
};
Job *active=nullptr;
uint32_t latest=0;
Status progress{};

void erase(void *buffer,size_t n){
    auto *p=static_cast<volatile unsigned char *>(buffer);
    while(n--)*p++=0;
}

bool Job::split(const char *input){
    if(!input)return false;
    const auto *p=reinterpret_cast<const unsigned char *>(input);
    size_t pos=0;
    int count=0,span=0;
    while(*p&&count<MaxCharacters){
        const int first=*p;
        const int width=first<128?1:first>=194&&first<=223?2:first>=224&&first<=239?3:
                        first>=240&&first<=244?4:0;
        if(!width)return false;
        for(int i=1;i<width;i++)if((p[i]&0xc0)!=0x80)return false;
        if((first==224&&p[1]<160)||(first==237&&p[1]>=160)||
           (first==240&&p[1]<144)||(first==244&&p[1]>=144))return false;
        ++count;
        const bool space=first<=32;
        const bool stop=strchr(".!?;,\n",first)!=nullptr ||
            (width==3&&(!memcmp(p,"。",3)||!memcmp(p,"！",3)||!memcmp(p,"？",3)||!memcmp(p,"，",3)));
        if(space){
            if(!span||text[pos-1]==' '){p+=width;continue;}
            text[pos++]=' ';
        }else{
            memcpy(text+pos,p,width);pos+=width;
        }
        p+=width;
        ++span;
        if(span>=Chunk||(span>=12&&stop)||(span>=31&&space)){
            end[++parts]=uint16_t(pos);
            span=0;
        }
    }
    if(span)end[++parts]=uint16_t(pos);
    text[pos]=0;
    clipped=*p;
    return parts>0;
}

bool Job::live(){
    Guard lock;
    return active==this&&!cancelled;
}
void Job::notify(State state,int part){
    Guard lock;
    if(active!=this||cancelled)return;
    progress.state=state;
    progress.part=part;
    progress.total=parts;
    progress.truncated=clipped;
    snprintf(progress.message,sizeof(progress.message),"%s",state==State::Playing?"正在朗读":"电脑正在合成语音");
}

esp_err_t onHeader(esp_http_client_event_t *e){
    if(e->event_id==HTTP_EVENT_ON_HEADER&&e->header_key&&e->header_value&&
       !strcasecmp(e->header_key,"X-PCM-Format")){
        auto *job=static_cast<Job *>(e->user_data);
        job->format=!strcmp(e->header_value,"s16le;rate=16000;channels=1");
    }
    return ESP_OK;
}

struct Connection {
    esp_http_client_handle_t http=nullptr;
    ~Connection(){if(http)esp_http_client_cleanup(http);}
};
struct Speaker {
    bool held=false;
    ~Speaker(){
        if(held){
            bsp_extra_codec_dev_stop();
            bsp_extra_audio_session_release(BSP_EXTRA_AUDIO_OWNER_CONSOLE);
        }
    }
    const char *begin(){
        if(bsp_extra_audio_session_acquire(BSP_EXTRA_AUDIO_OWNER_CONSOLE)!=ESP_OK)
            return "音频使用中，请先停止其他播放";
        held=true;
        if(bsp_extra_codec_init()!=ESP_OK||
           bsp_extra_codec_set_fs(16000,16,I2S_SLOT_MODE_STEREO)!=ESP_OK)
            return "扬声器初始化失败";
        return nullptr;
    }
    bool output(int16_t *stereo,int count){
        const size_t bytes=count*4;
        size_t wrote=0;
        return bsp_extra_i2s_write(stereo,bytes,&wrote,800)==ESP_OK&&wrote==bytes;
    }
};

const char *Job::receive(int part){
    notify(State::Preparing,part+1);
    format=false;
    esp_http_client_config_t c{};
    c.url=pair.endpoint;c.cert_pem=pair.ca;
    c.method=HTTP_METHOD_POST;c.timeout_ms=10000;
    c.disable_auto_redirect=true;c.max_authorization_retries=-1;
    c.buffer_size=4096;c.buffer_size_tx=768;c.event_handler=onHeader;c.user_data=this;
    Connection connection;
    auto http=connection.http=esp_http_client_init(&c);
    const int bytes=end[part+1]-end[part];
    if(!http||esp_http_client_set_header(http,"Authorization",pair.auth)!=ESP_OK||
       esp_http_client_set_header(http,"Content-Type","text/plain; charset=utf-8")!=ESP_OK||
       !live()||esp_http_client_open(http,bytes)!=ESP_OK)
        return "请检查电脑共享和网络连接";
    if(!live()||esp_http_client_write(http,text+end[part],bytes)!=bytes)
        return "无法发送朗读请求";
    const auto size=esp_http_client_fetch_headers(http);
    const int code=esp_http_client_get_status_code(http);
    if(code==401)return "请在星野投屏中重新配对";
    if(code==403)return "请在电脑端允许本机合成朗读";
    if(code==404)return "请更新电脑端星野投屏";
    if(code==503)return "电脑语音不可用，请检查中文语音";
    if(code!=200||!format||size<2||size>MaxAudio||(size&1)||esp_http_client_is_chunked_response(http))
        return "电脑没有返回有效语音";
    if(!live())return nullptr;
    // Read a complete short phrase whenever possible. Under memory pressure a
    // 32 KiB block is enough for one second of PCM. No files or audio cache.
    int block=int(size);
    if(block>capacity){
        if(audio){erase(audio,capacity);heap_caps_free(audio);audio=nullptr;capacity=0;}
        if(block>32768){
            audio=static_cast<int16_t *>(heap_caps_malloc(block,Ext));
            if(!audio)block=32768;
        }
        if(!audio)audio=static_cast<int16_t *>(heap_caps_malloc(block,Ext));
        if(!audio)return "音频内存不足";
        capacity=block;
    }
    Speaker speaker;
    auto *stereo=reinterpret_cast<int16_t *>(scratch);
    int remaining=int(size);
    while(remaining>0){
        int n=remaining<block?remaining:block;
        int pos=0;
        while(pos<n){
            if(!live())return nullptr;
            int take=n-pos;
            if(take>4096)take=4096;
            int received=esp_http_client_read(http,reinterpret_cast<char *>(audio)+pos,take);
            if(received<=0||received>take)return "语音传输中断";
            pos+=received;
        }
        remaining-=n;
        if(!remaining&&!esp_http_client_is_complete_data_received(http))return "语音数据不完整";
        if(!live())return nullptr;
        if(!speaker.held){
            if(n>=4&&!memcmp(audio,"RIFF",4))return "语音格式不匹配";
            if(const char *err=speaker.begin())return err;
            notify(State::Playing,part+1);
        }
        for(int i=0;i<n/2;){
            if(!live())return nullptr;
            int frames=n/2-i;
            if(frames>256)frames=256;
            for(int j=0;j<frames;++j)stereo[2*j]=stereo[2*j+1]=audio[i+j];
            if(!speaker.output(stereo,frames))return "语音播放失败";
            i+=frames;
        }
    }
    // Drain the fixed-size DMA tail so the final syllable is audible.
    memset(stereo,0,1024);
    for(int i=0;i<8&&live();++i)
        if(!speaker.output(stereo,256))return "语音播放失败";
    return nullptr;
}

const char *Job::run(){
    if(!live())return nullptr;
    if(desk::loadPair(pair,scratch,sizeof(scratch))||!pair.host[0])return "请先在星野投屏中导入电脑配对";
    snprintf(pair.endpoint,sizeof(pair.endpoint),"https://%s:8756/v1/speak",pair.host);
    for(int i=0;i<parts&&live();++i){
        if(bsp_extra_audio_session_get_owner()!=BSP_EXTRA_AUDIO_OWNER_NONE)
            return "音频使用中，请先停止其他播放";
        if(const char *error=receive(i))return error;
    }
    return nullptr;
}

void speak(void *p){
    auto *job=static_cast<Job *>(p);
    const char *error=job->run();
    if(job->audio){erase(job->audio,job->capacity);heap_caps_free(job->audio);}
    {
        Guard lock;
        if(job==active){
            if(!job->cancelled){
                progress.state=error?State::Error:State::Done;
                snprintf(progress.message,sizeof(progress.message),"%s",error?error:
                        job->clipped?"已朗读前 240 字":"朗读完成");
            }
            active=nullptr;
        }
    }
    job->~Job();
    erase(job,sizeof(*job));
    heap_caps_free(job);
    vTaskDeleteWithCaps(nullptr);
}
} // namespace

uint32_t start(const char *reply){
    Guard lock;
    if(active||!reply||!*reply)return 0;
    auto *raw=heap_caps_malloc(sizeof(Job),Ext);
    if(!raw)return 0;
    auto *job=new(raw) Job;
    if(job->split(reply)){
        if(!++latest)++latest;
        job->id=latest;
        progress={};
        progress.truncated=job->clipped;
        progress.total=job->parts;
        progress.part=1;
        active=job;
        TaskHandle_t handle=nullptr;
        if(xTaskCreateWithCaps(speak,"star_read",9216,job,3,&handle,
                               MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT)==pdPASS)return latest;
        active=nullptr;
    }
    job->~Job();
    erase(job,sizeof(*job));
    heap_caps_free(job);
    return 0;
}
Status status(uint32_t id){
    Guard lock;
    if(id&&id==latest)return progress;
    Status s{};s.state=State::Stopped;return s;
}
void cancel(uint32_t id){
    Guard lock;
    if(active&&active->id==id){
        active->cancelled=true;
        progress.state=State::Stopped;
        snprintf(progress.message,sizeof(progress.message),"已停止朗读");
    }
}
} // namespace star_speech
