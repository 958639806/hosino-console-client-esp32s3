// SPDX-License-Identifier: Apache-2.0
// Motion lives on the app's existing timer. No extra full-screen buffers or
// independent callbacks survive a cancelled swipe, a modal or app shutdown.
    lv_obj_t *washImage{},*previewVeil{},*channelMark{},*avatarArt{};
    lv_image_dsc_t washDesc{};
    bool haveWash=false;
    static constexpr int WashW=48,WashH=40;
    alignas(16) uint16_t washPixels[WashW*WashH]{};
    int channelAtX=-1,channelFrom=0,channelTo=0;
    uint32_t slideMarkAt=0,firstBlend=0,requestAt=0,listAt=0,waitAt=0;
    bool awaitingList=false,blending=false,changingTab=false;
    static int smoothStep(int from,int to,int t,int duration){
        if(t>=duration)return to;
        const int k=std::clamp(t,0,duration)*256/duration;
        int cubic=(k*k*(768-2*k)+32768)>>16;
        return from+((to-from)*cubic)/256;
    }
    void setChannel(int i){
        const int to=feedTabCenter(i,fittedFeed)-13;
        if(to==channelAtX&&!changingTab)return;
        if(channelAtX<0||sheet||!foreground){
            channelAtX=to;changingTab=false;lv_obj_set_x(channelMark,to);return;
        }
        if(changingTab&&to==channelTo)return;
        slideMarkAt=lv_tick_get();channelFrom=channelAtX;channelTo=to;changingTab=true;
    }
    void finishBlend(){
        if(!blending)return;
        blending=false;visible(incoming,false);
        lv_obj_set_style_image_opa(peekGlyph,LV_OPA_COVER,0);
        lv_obj_set_style_bg_opa(incoming,LV_OPA_COVER,0);
    }
    void startBlend(){
        if(!cardWaiting||moving||clean||sheet||kbd){visible(incoming,false);cardWaiting=false;return;}
        firstBlend=lv_tick_get();blending=true;cardWaiting=false;
        visible(peekTag,false);visible(previewVeil,false);
        lv_obj_set_size(peekGlyph,frameWidth,frameHeight);
        lv_obj_set_style_image_opa(peekGlyph,209,0);
        lv_obj_set_style_bg_opa(incoming,LV_OPA_TRANSP,0);
        lv_obj_set_y(incoming,0);visible(incoming,true);
    }
    void tickVisuals(){
        if(blending){
            int elapsed=int(lv_tick_elaps(firstBlend));
            if(elapsed>=108||sheet||kbd||moving||!firstFrame)finishBlend();
            else lv_obj_set_style_image_opa(peekGlyph,209-(elapsed*209/108),0);
        }
        if(changingTab){
            int elapsed=int(lv_tick_elaps(slideMarkAt));
            channelAtX=smoothStep(channelFrom,channelTo,elapsed,151);
            lv_obj_set_x(channelMark,channelAtX);
            if(elapsed>=151)changingTab=false;
        }
        if(sheet||kbd||searchWait||firstFrame||(!playing&&!waiting))return;
        int t=int(lv_tick_elaps(waitAt));
        if(cardWaiting&&t>=6500&&!slowNotice){
            slowNotice=true;lv_label_set_text(peekTag,"正在缓冲");
        }
        if(!cardWaiting&&lv_obj_has_flag(loading,LV_OBJ_FLAG_HIDDEN))return;
        // The pair crosses in a small 43 x 14 region. Avoid repainting the
        // card, illustration or text on every timer tick.
        const int phase=t%742;
        const int offset=smoothStep(-11,11,phase<371?phase:742-phase,371);
        if(lastDot==offset)return;
        lastDot=offset;
        auto **dots=cardWaiting?peekDots:loaderDots;
        const int center=cardWaiting?frameWidth/2:133;
        lv_obj_set_x(dots[0],center-6+offset);lv_obj_set_x(dots[1],center-6-offset);
    }
    // Build a tiny soft-focus colour field from this clip's first frame.
    // The RGB565 table is owned by the view, independent of decoder leases.
    void sampleWash(const lv_draw_buf_t *buf){
        const int w=buf->header.w,h=buf->header.h,step=buf->header.stride;
        if(w<16||h<16||!buf->data||step<2*w)return;
        const auto fetch=[&](int x,int y){
            return reinterpret_cast<const uint16_t *>(buf->data+std::clamp(y,0,h-1)*step)[std::clamp(x,0,w-1)];
        };
        // Low-pass before expansion. Separable taps suppress tiny moving
        // details without filtering the video itself or allocating a copy.
        constexpr int nx=8,ny=10;
        struct RGB {int r,g,b;};
        RGB grid[ny][nx]{};
        for(int y=0;y<ny;++y)for(int x=0;x<nx;++x){
            auto &s=grid[y][x];
            for(int j=-2;j<=2;j++)for(int i=-2;i<=2;i++){
                uint16_t v=fetch((4*x+i+2)*w/(nx*4),(4*y+j+2)*h/(ny*4));
                s.r+=v>>11;s.g+=(v>>5)&63;s.b+=v&31;
            }
        }
        lv_image_cache_drop(&washDesc);
        for(int y=0;y<WashH;y++)for(int x=0;x<WashW;x++){
            int u=x*(nx-1)*16/(WashW-1),v=y*(ny-1)*16/(WashH-1);
            int a=std::min(u/16,nx-2),b=std::min(v/16,ny-2);u-=a*16;v-=b*16;
            const int light=std::min(150,95+std::min(y,WashH-1-y)*5);
            auto mix=[&](int RGB::*f){
                int m=(grid[b][a].*f*(16-u)+grid[b][a+1].*f*u)*(16-v)
                      +(grid[b+1][a].*f*(16-u)+grid[b+1][a+1].*f*u)*v;
                return (m*light+819200)/1638400;
            };
            washPixels[y*WashW+x]=uint16_t(((mix(&RGB::r)+1)<<11)|((mix(&RGB::g)+2)<<5)|(mix(&RGB::b)+2));
        }
        // Portrait playback uses static colour stops in the side gutters.
        // Sampling once avoids a 48 x 40 to full-screen image transform for
        // every change to a pressed state, counter or playback position.
        const auto tint=[&](int x,int y)->uint32_t{
            unsigned c=washPixels[y*WashW+x];
            return ((c>>11)<<19)|(((c>>5)&63)<<10)|((c&31)<<3);
        };
        gradient(leftWash,tint(6,7),tint(8,36));
        gradient(rightWash,tint(41,7),tint(39,36));
        haveWash=true;
        lv_obj_invalidate(washImage);visible(washImage,!fittedFeed);
    }
    void makeWash(){
        washDesc.header.magic=LV_IMAGE_HEADER_MAGIC;washDesc.header.cf=LV_COLOR_FORMAT_RGB565;
        washDesc.header.w=WashW;washDesc.header.h=WashH;washDesc.header.stride=WashW*2;
        washDesc.data_size=sizeof(washPixels);washDesc.data=reinterpret_cast<const uint8_t *>(washPixels);
        washImage=lv_image_create(root);lv_obj_remove_flag(washImage,LV_OBJ_FLAG_CLICKABLE);
        lv_image_set_src(washImage,&washDesc);lv_obj_set_size(washImage,width,height);
        lv_image_set_inner_align(washImage,LV_IMAGE_ALIGN_STRETCH);visible(washImage,false);
    }
    void makeIncoming(){
        incoming=box(viewport,0,0,width,height,0x15161e);
        peekGlyph=dyPrint(incoming,dyArt[0],frameWidth,frameHeight);
        previewVeil=box(incoming,0,0,frameWidth,frameHeight,0x07111a);
        lv_obj_set_style_bg_opa(previewVeil,LV_OPA_40,0);
        peekTag=middle(incoming,"",0,0,frameWidth,White,&hosino_font_16);
        for(int i=0;i<2;i++)peekDots[i]=box(incoming,0,0,12,12,i?Pink:Cyan,6);
        visible(incoming,false);
    }
    void prepareArt(int target,bool batch,bool pending){
        const Item &clip=clips[target];
        auto *cover=batch?nullptr:findThumb(clip.id);
        lv_image_set_src(peekGlyph,cover?&cover->dsc:&dyArt[batch?7:artFor(clip,target)]);
        lv_obj_set_size(peekGlyph,frameWidth,frameHeight);
        lv_obj_set_size(incoming,frameWidth,frameHeight);
        lv_obj_set_size(previewVeil,frameWidth,frameHeight);
        lv_obj_set_style_bg_opa(previewVeil,cover?LV_OPA_30:LV_OPA_40,0);
        visible(previewVeil,true);
        lv_label_set_text(peekTag,batch?"换一批":pending?"加载中":"");
        lv_obj_set_width(peekTag,frameWidth);
        lv_obj_set_pos(peekTag,0,batch?frameHeight/3:frameHeight/2+13);
        visible(peekTag,pending||batch);
        for(int i=0;i<2;i++){
            lv_obj_set_pos(peekDots[i],frameWidth/2-6+(i?10:-10),frameHeight/2-12);
            visible(peekDots[i],pending);
        }
    }
    void waitForClip(int target){
        if(!lv_obj_has_flag(viewport,LV_OBJ_FLAG_HIDDEN)){
            lv_obj_set_y(incoming,0);
            prepareArt(target,false,true);
            visible(incoming,true);visible(loading,false);
            cardWaiting=true;waitAt=lv_tick_get();lastDot=-99;
        }
    }
    void hideWait(){
        for(int i=0;i<2;i++)visible(peekDots[i],false);
        visible(loading,false);
    }

