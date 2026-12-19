// SPDX-License-Identifier: Apache-2.0
// Keep the source geometry intact for comments and clean playback. Only the
// scrolling viewport and the incoming card use the fitted dimensions.
    int feedHeight()const{return clean?height:height-66;}
    int frameWidth=240,frameHeight=426;
    bool fittedFeed=false,compactStory=false;
    lv_obj_t *topFade{},*bottomFade{};
    static int feedTabCenter(int i,bool fitted){
        constexpr int centres[]={67,114,366,413};
        return fitted?centres[i]:116+i*82;
    }
    // Keep the complete 200 x 356 video rectangle clear. Even a translucent
    // gradient crossing it would force every frame through the UI compositor.
    void dockChrome(bool dock){
        // A native square leaves only 55 px above and below the picture.
        // Keep the two text lines entirely inside those margins as well.
        const bool compact=!dock&&!clean&&firstFrame&&frameHeight>218&&frameHeight<=256;
        if(fittedFeed==dock&&compactStory==compact)return;
        fittedFeed=dock;compactStory=compact;channelAtX=-1;changingTab=false;
        visible(topFade,!dock);visible(bottomFade,!dock);
        lv_obj_set_height(topFade,compact?55:59);
        lv_obj_set_y(bottomFade,compact?311:292);
        lv_obj_set_height(bottomFade,height-63-(compact?311:292));
        lv_obj_set_x(channel,dock?0:6);lv_obj_set_width(channel,dock?44:58);
        for(int i=0;i<3;i++)lv_obj_set_x(lv_obj_get_child(channel,i),dock?10:17);
        lv_obj_set_x(rail[0],dock?width-44:width-65);lv_obj_set_width(rail[0],dock?44:58);
        for(int i=0;i<4;i++){
            const int w=dock?46:80;
            lv_obj_set_x(topTabs[i],feedTabCenter(i,dock)-w/2);
            lv_obj_set_width(topTabs[i],w);lv_obj_set_width(lv_obj_get_child(topTabs[i],0),w);
        }
        lv_obj_set_x(rail[1],dock?44:68);lv_obj_set_width(rail[1],dock?94:340);
        lv_obj_set_width(tabLabel,dock?94:340);lv_obj_set_x(tabLine,dock?33:156);
        lv_obj_set_pos(positionText,dock?0:237,dock?31:16);
        lv_obj_set_width(positionText,dock?94:100);
        lv_obj_set_style_text_align(positionText,dock?LV_TEXT_ALIGN_CENTER:LV_TEXT_ALIGN_LEFT,0);
        lv_obj_set_y(tabLabel,dock?2:12);visible(tabLine,!dock);
        lv_obj_set_pos(story,dock?8:13,dock?250:compact?311:292);
        lv_obj_set_size(story,dock?130:width-92,dock?112:compact?54:69);
        lv_obj_set_width(author,dock?120:264);lv_obj_set_y(author,compact?1:5);
        lv_obj_set_pos(caption,6,dock?32:compact?27:35);
        lv_obj_set_size(caption,dock?120:319,(dock?2:1)*hosino_chat_font_16.line_height+3);
        lv_obj_set_pos(modeLabel,dock?89:334,dock?85:compact?29:38);
        lv_obj_set_width(modeLabel,dock?40:49);
        lv_obj_set_pos(time,dock?6:271,dock?85:compact?2:6);
        lv_obj_set_width(time,dock?82:111);
        lv_obj_set_style_text_align(time,dock?LV_TEXT_ALIGN_LEFT:LV_TEXT_ALIGN_RIGHT,0);
        layout(layoutWide);
    }
    void restoreVideoBounds(){
        int h=feedHeight();
        const int scale=std::min(256,std::min(width*256/std::max(1,pictureW),h*256/std::max(1,pictureH)));
        const bool fast=dy_media_set_feed_fit(canvas,firstFrame&&!clean&&width==480&&h>=DY_FEED_H&&
                                              pictureW==240&&pictureH==426);
        frameWidth=fast?int(DY_FEED_W):std::min(width,((pictureW*scale+511)/512)*2);
        frameHeight=fast?int(DY_FEED_H):std::min(h,((pictureH*scale+511)/512)*2);
        dockChrome(fast);
        visible(washImage,haveWash&&!fast);
        int shift=clean?0:-std::min(24,std::max(0,(frameWidth-336)/2));
        shift=std::max(shift,(frameWidth-width)/2);
        lv_obj_set_size(viewport,frameWidth,frameHeight);
        const int y=(h-frameHeight)/2;
        lv_obj_align(viewport,LV_ALIGN_TOP_MID,shift,fast?(y&~1):y);
        lv_image_set_pivot(canvas,(fast?frameWidth:pictureW)/2,(fast?frameHeight:pictureH)/2);
        lv_image_set_scale(canvas,fast?LV_SCALE_NONE:scale);lv_obj_center(canvas);
        lv_obj_set_size(incoming,frameWidth,frameHeight);
        lv_obj_set_pos(pauseSign,width/2+shift-31,h/2-31);
        // Letterboxes behind short landscape and square videos use the same tints.
        lv_obj_set_pos(leftWash,0,0);lv_obj_set_size(leftWash,width/2,h);
        lv_obj_set_pos(rightWash,width/2,0);lv_obj_set_size(rightWash,width-width/2,h);
    }
    void cleanMode(bool value){
        finishBlend();clean=value;visible(side,!clean);
        if(firstFrame){restoreVideoBounds();lv_obj_invalidate(canvas);}
    }
    void fadeEdge(int y,int h,bool top){
        auto *fade=box(side,0,y,width,h,0x05070a);
        (top?topFade:bottomFade)=fade;
        gradient(fade,0x05070a,0x05070a);
        lv_obj_set_style_bg_main_opa(fade,top?145:0,0);
        lv_obj_set_style_bg_grad_opa(fade,top?0:175,0);
    }
    void makeChrome(){
        fadeEdge(0,59,true);fadeEdge(292,height-63-292,false);
        channel=flat(side,6,2,58,52,Menu);
        for(int i=0;i<3;i++)box(channel,17,16+i*8,23,2,White,1);
        auto *back=glyph(channel,dy_icon_back,White);lv_obj_center(back);visible(back,false);
        for(int i=0;i<4;i++){
            auto t=feedTabs[i];
            auto *b=topTabs[i]=flat(side,76+82*i,1,80,55,Channel+int(t));
            middle(b,names[int(t)],0,14,80,White,&hosino_font_18);

        }
        channelMark=box(side,103,48,26,3,White,2);
        rail[0]=flat(side,width-65,2,58,52,Search);
        lv_obj_center(glyph(rail[0],dy_icon_search,White));
        rail[1]=flat(side,68,2,340,52,More);
        tabLabel=middle(rail[1],"",0,12,340,White,&hosino_font_20);
        tabLine=box(rail[1],156,46,28,3,White,2);
        positionText=text(rail[1],"",237,16,100,0xdddddf,&hosino_font_14);
        rail[7]=flat(side,width-74,54,66,59,Author);
        avatar=box(rail[7],11,1,44,44,0x49788d,22);
        lv_obj_set_style_border_width(avatar,2,0);lv_obj_set_style_border_color(avatar,lv_color_hex(0xffffff),0);
        lv_obj_set_style_clip_corner(avatar,true,0);
        avatarArt=dyPrint(avatar,dyArt[2],40,40);
        lv_obj_set_style_image_opa(avatarArt,LV_OPA_50,0);
        avatarLetter=middle(avatar,"@",0,0,36,White,&hosino_chat_font_16);lv_obj_center(avatarLetter);
        dyHeading(avatarLetter);
        auto *tag=box(rail[7],23,36,20,20,Pink,10);
        auto *chev=glyph(tag,dy_icon_chevron,White);lv_image_set_scale(chev,134);lv_obj_center(chev);
        const lv_image_dsc_t *icons[]={&dy_icon_feed_heart,&dy_icon_feed_comment,&dy_icon_feed_star,&dy_icon_feed_share};
        const int actions[]={Like,Comments,Star,Share};
        const char *titles[]={"喜欢","评论","收藏","分享"};
        for(int i=0;i<4;i++){
            auto *b=rail[2+i]=flat(side,width-72,113+61*i,64,61,actions[i]);
            auto *ico=glyph(b,*icons[i],White);lv_obj_set_pos(ico,15,1);
            auto *label=middle(b,titles[i],0,37,64,White,&hosino_font_14);
            if(i==0){likeGlyph=ico;likeText=label;}
            if(i==2){saveIcon=ico;saveText=label;}
        }
        story=flat(side,13,292,width-92,69,Work);
        author=text(story,"",6,5,264,White,&hosino_chat_font_16);
        dyHeading(author);
        caption=text(story,"",6,35,319,White,&hosino_chat_font_16);
        modeLabel=text(story,"展开",334,38,49,0xdcdce1,&hosino_font_14);
        time=text(story,"--:--",271,6,111,0xe9ecf3,&hosino_font_14);
        lv_obj_set_style_text_align(time,LV_TEXT_ALIGN_RIGHT,0);
        track=box(side,15,height-67,width-30,3,0xffffff,2);
        lv_obj_set_style_bg_opa(track,90,0);
        progress=box(track,0,0,1,3,White,2);
        bottomNav(side,false,0);
        burst=glyph(root,dy_icon_heart,Pink);visible(burst,false);
        layout(false);
    }
    void layout(bool wide){
        layoutWide=wide;
        bool mainFeed=false;
        for(int i=0;i<4;i++){
            const bool active=activeShelf<0&&!fromAccount&&tab==feedTabs[i];
            mainFeed|=active;
            auto *label=lv_obj_get_child(topTabs[i],0);
            if(active)setChannel(i);
            lv_obj_set_style_text_color(label,lv_color_hex(active?White:0xc7cbd3),0);
            lv_obj_set_style_text_font(label,active?&hosino_font_20:&hosino_font_18,0);
            lv_obj_set_y(label,active?12:14);
        }
        for(auto *o:topTabs)visible(o,mainFeed);
        visible(channelMark,mainFeed);visible(rail[1],!mainFeed);
        const bool arrow=fromAccount||tab==Tab::Search;
        for(int i=0;i<4;i++)visible(lv_obj_get_child(channel,i),i==3?arrow:!arrow);
        lastTime=~0u;
    }
    void controls(bool show){
        for(int i=2;i<8;i++)if(rail[i])visible(rail[i],show);
        visible(story,show);visible(track,show);
    }

