// SPDX-License-Identifier: Apache-2.0
// The immersive feed keeps its bottom navigation clear of the fitted frame.
// Clean mode hides all chrome for native, unobstructed presentation.
    using Shelf=dy::library::Shelf;
    static constexpr uint32_t Muted=0xa5a5b1, Gold=0xffca51, Ink=0x121217;
    lv_obj_t *rail[8]{}, *channel{}, *positionText{}, *tabLabel{}, *avatar{}, *avatarLetter{};
    lv_obj_t *likeGlyph{}, *likeText{}, *topTabs[4]{}, *burst{}, *story{}, *tabLine{};
    lv_obj_t *leftWash{}, *rightWash{}, *commentSwitch{}, *loadingBrand{};
    lv_obj_t *modeLabel{};
    bool pendingTap=false, longHeld=false, prefsLoaded=false;
    bool showResume=true, heatSort=false;
    uint32_t tapAt=0, heartAt=0, lastRemember=~0u, sleepAt=0, sleepDuration=0, revealAt=0;
    int tapX=0,tapY=0,heartX=0,heartY=0,activeShelf=-1,openShelf=-1,shelfCount=0,confirmWhat=0;
    int searchCount=0,thumbNext=0;
    char terms[8][104]{};
    Item shelfRows[16]{};
    enum class Sheet { None, Hub, Mine, List, Library, Info, Comments, Confirm, Share, Quick, SearchBox, Timer, Work, Account, Bio } kind=Sheet::None;
    Sheet parentSheet=Sheet::None;
    static const char *shelfName(int i){
        return i==0?"我的喜欢":i==1?"稍后看":"最近观看";
    }
    const char *sourceName() const{return activeShelf>=0?shelfName(activeShelf):names[int(tab)];}
    const char *currentId()const{return count?clips[index].id:"";}
    bool inShelf(Shelf shelf)const{return count&&library::contains(shelf,currentId());}
    struct Thumb{
        char id[20]{};
        uint16_t *pixels{};
        lv_image_dsc_t dsc{};
    } thumbs[12]{};
    // Large enough for a grid cell without allocating full-resolution frames.
    static constexpr int TW=104,TH=132;
    Thumb *findThumb(const char *id){
        for(auto &t:thumbs)if(t.pixels&&id[0]&&!strcmp(id,t.id))return &t;
        return nullptr;
    }
    void releaseThumbs(){
        for(auto &t:thumbs)if(t.pixels){lv_image_cache_drop(&t.dsc);heap_caps_free(t.pixels);t.pixels=nullptr;}
    }
    static void gradient(lv_obj_t *o,uint32_t top,uint32_t bottom){
        lv_obj_set_style_bg_color(o,lv_color_hex(top),0);
        lv_obj_set_style_bg_grad_color(o,lv_color_hex(bottom),0);
        lv_obj_set_style_bg_grad_dir(o,LV_GRAD_DIR_VER,0);
    }
    void sampleFrame(const lv_draw_buf_t *buf){
        if(!count||!buf||!buf->data||buf->header.cf!=LV_COLOR_FORMAT_RGB565)return;
        int w=buf->header.w,h=buf->header.h,step=buf->header.stride;
        if(w<16||h<16||step<2*w||!currentId()[0])return;
        auto pixel=[&](int x,int y){return reinterpret_cast<const uint16_t *>(buf->data+y*step)[x];};
        sampleWash(buf);
        if(findThumb(currentId()))return;
        auto &t=thumbs[thumbNext++%12];
        if(t.pixels)lv_image_cache_drop(&t.dsc);
        else t.pixels=static_cast<uint16_t*>(heap_caps_malloc(TW*TH*2,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
        if(!t.pixels)return;
        copy(t.id,sizeof(t.id),currentId());
        int cw=std::min(w,h*TW/TH),ch=std::min(h,w*TH/TW);
        for(int y=0;y<TH;y++)for(int x=0;x<TW;x++)
            t.pixels[y*TW+x]=pixel((w-cw)/2+x*cw/TW,(h-ch)/2+y*ch/TH);
        t.dsc.header.magic=LV_IMAGE_HEADER_MAGIC;t.dsc.header.cf=LV_COLOR_FORMAT_RGB565;
        t.dsc.header.w=TW;t.dsc.header.h=TH;t.dsc.header.stride=TW*2;
        t.dsc.data_size=TW*TH*2;t.dsc.data=reinterpret_cast<const uint8_t*>(t.pixels);
    }
    static uint64_t score(const char *s){
        uint64_t val=0;uint64_t div=0;
        for(;*s&&val<1000000000000ULL;s++){
            if(*s=='.'){div=1;continue;}
            if(*s>='0'&&*s<='9'){val=val*10+(*s-'0');if(div&&div<1000000000000ULL)div*=10;}
            else if(!strncmp(s,"万",3)){val*=10000;break;}
            else if(!strncmp(s,"亿",3)){val*=100000000;break;}
            else if(*s!=',')break;
        }
        return val/(div?div:1);
    }
    static void compactNumber(char *dst,int size,const char *value){
        const auto v=score(value);
        if(v>=100000000)snprintf(dst,size,"%u.%u亿",unsigned(v/100000000),unsigned(v/10000000%10));
        else if(v>=10000)snprintf(dst,size,"%u.%u万",unsigned(v/10000),unsigned(v/1000%10));
        else snprintf(dst,size,"%u",unsigned(v));
    }
    lv_obj_t *flat(lv_obj_t *p,int x,int y,int w,int h,int action){
        auto *o=button(p,x,y,w,h,"",action,0x26252e);
        lv_obj_set_style_bg_opa(o,LV_OPA_TRANSP,0);
        lv_obj_set_style_bg_opa(o,LV_OPA_50,LV_STATE_PRESSED);
        return o;
    }
    lv_obj_t *pic(lv_obj_t *p,const lv_image_dsc_t &im,int x,int y,uint32_t color=White,int size=28){
        auto *v=glyph(p,im,color);lv_obj_set_pos(v,x,y);
        if(size!=28)lv_image_set_scale(v,size*256/28);
        return v;
    }
    lv_obj_t *middle(lv_obj_t *p,const char *s,int x,int y,int w,uint32_t color=White,const lv_font_t *f=&hosino_font_16){
        auto *l=text(p,s,x,y,w,color,f);centerText(l);return l;
    }
#include "dy_feed.inc"
    void liked(){
        bool on=inShelf(Shelf::Likes);
        lv_obj_set_style_image_recolor(likeGlyph,lv_color_hex(on?Pink:White),0);
        char n[24]{};if(count)compactNumber(n,sizeof(n),clips[index].likes);
        lv_label_set_text(likeText,*n&&strcmp(n,"0")?n:(on?"已喜欢":"喜欢"));
    }
    void saved(bool value){
        lv_obj_set_style_image_recolor(saveIcon,lv_color_hex(value?Gold:White),0);
        lv_label_set_text(saveText,value?"已收藏":"收藏");
    }
    void metadata(){
        if(!count)return;
        layout(layoutWide);controls(true);
        const auto &x=clips[index];
        const auto *name=*x.author?x.author:"抖音";
        if(*name=='@')++name;
        char shortName[8]{};
        const unsigned char lead=static_cast<unsigned char>(*name);
        int n=lead<128?1:lead<224?2:lead<240?3:4;
        if(n<=int(strlen(name))&&n<4)memcpy(shortName,name,n);
        lv_label_set_text(avatarLetter,*shortName?shortName:"@");
        lv_label_set_text_fmt(author,"@%s",name);
        lv_label_set_text(caption,*x.title?x.title:"短视频");
        lv_label_set_text_fmt(positionText,"%d / %d",index+1,count);
        lv_label_set_text(tabLabel,fromAccount?"我的":activeShelf>=0?(activeShelf==0?"喜欢":activeShelf==1?"待看":"最近"):tab==Tab::Author?"作者":names[int(tab)]);
        uint32_t tint=lead+static_cast<uint8_t>(name[0]?name[1]:0);
        constexpr uint32_t hues[]={0x775e9c,0x13777b,0x9a4754,0x4a699b,0x956443};
        gradient(avatar,hues[tint%5],0x2c2837);
        lv_image_set_src(avatarArt,&dyArt[artSeed(name)%8]);
        liked();saved(x.saved);
    }
    void remember(bool done=false){
        if(!playing||!firstFrame||!count||strcmp(model.current.id,currentId()))return;
        auto ms=done?clips[index].ms:model.position;
        if(!done&&model.position<1000&&library::position(currentId())>2000)return;
        library::remember(clips[index],ms);
    }
    uint32_t resumeAt(int which){
        if(!showResume||which<0||which>=count)return 0;
        auto pos=library::position(clips[which].id);
        return pos>=2500&&(!clips[which].ms||pos+1400<clips[which].ms)?pos:0;
    }
    void like(bool force,int x=240,int y=210){
        if(!count||!playing)return;
        bool was=inShelf(Shelf::Likes);
        bool add=force||!was;
        if(!library::set(Shelf::Likes,clips[index],add)){notify("无法更新喜欢");return;}
        liked();
        if(add){
            heartAt=lv_tick_get();heartX=std::clamp(x,44,width-44);heartY=std::clamp(y,48,height-42);
            lv_obj_set_pos(burst,heartX-14,heartY-14);lv_image_set_scale(burst,300);lv_obj_set_style_image_opa(burst,255,0);
            lv_obj_move_foreground(burst);visible(burst,true);
        }
        if(!force)notify(add?"已加入手表喜欢":"已取消喜欢");
    }
    void feedback(){
        if(pendingTap&&lv_tick_elaps(tapAt)>235&&!down){
            pendingTap=false;if(!sheet&&!kbd&&!moving&&playing)act(Toggle);
        }
        if(!lv_obj_has_flag(burst,LV_OBJ_FLAG_HIDDEN)){
            int elapsed=int(lv_tick_elaps(heartAt));
            if(elapsed>=475||sheet||kbd||moving)visible(burst,false);
            else{
                int scale=elapsed<160?eased(300,775,elapsed,160):eased(775,540,elapsed-160,315);
                lv_image_set_scale(burst,scale);lv_obj_set_y(burst,heartY-14-elapsed/17);
                lv_obj_set_style_image_opa(burst,elapsed<300?255:255-(elapsed-300)*255/175,0);
            }
        }
        navTick();searchTick();
        if(sheet&&revealAt){
            int e=int(lv_tick_elaps(revealAt));
            lv_obj_set_y(sheet,eased(18,0,e,136));
            if(e>=136)revealAt=0;
        }
        if(sleepDuration&&lv_tick_elaps(sleepAt)>=sleepDuration){
            sleepDuration=0;
            pausedForSheet=false;
            if(playing){paused=true;dy::pause(true);visible(pauseSign,!sheet&&!kbd);}
            else if(waiting)pauseOnReady=true;
            if(kind==Sheet::Timer)timerPage();
            notify("定时结束，已暂停");
        }
    }
