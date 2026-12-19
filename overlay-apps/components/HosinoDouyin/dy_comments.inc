// SPDX-License-Identifier: Apache-2.0
// The sheet and the preview share the same frame, including while paused.
// Only this view's existing timer owns the transition and the drag snap-back.
    lv_obj_t *commentTitle{};
    int panelY=0,panelFrom=0,panelTo=0,panelMs=0,dragStartY=0,dragOrigin=0;
    uint32_t panelAt=0,dragAt=0,previewAt=0;
    bool draggingPanel=false,canPull=false,closingPanel=false,finishedBehindPanel=false;
    bool previewPressed=false;
    int previewHeight()const{
        // Interpolate the visible video window, not the 432 px screen. The
        // feed already leaves room for navigation; jumping to full height on
        // the first frame makes a 9:16 clip swell on both entry and exit.
        const int half=height/2;
        return half+(panelY-half)*(feedHeight()-half)/(height-half);
    }
    void previewBounds(){
        if(!firstFrame||!pictureW||!pictureH)return;
        const int h=previewHeight();
        const int shift=clean?0:-std::min(24,std::max(0,(pictureW-336)/2));
        const int dx=std::max((pictureW-width)/2,shift)*(panelY-height/2)/(height-height/2);
        const int scale=std::min(256,h*256/pictureH);
        // Round up to even pixels around the same centre as the full-width
        // parent. The unscaled black bars never need to move with the video.
        const int vw=std::min(width,((pictureW*scale+511)/512)*2);
        const int vh=std::min(h,((pictureH*scale+511)/512)*2);
        lv_obj_set_size(viewport,vw,vh);
        lv_obj_align(viewport,LV_ALIGN_TOP_MID,dx,(h-vh)/2);
        lv_image_set_pivot(canvas,pictureW/2,pictureH/2);
        lv_image_set_scale(canvas,scale);
        lv_obj_center(canvas);
    }
    void positionPanel(int y){
        panelY=std::clamp(y,height/2,height);
        lv_obj_set_y(sheet,panelY);
        previewBounds();
    }
    void panelSlide(int target,int ms){
        panelFrom=panelY;panelTo=target;panelMs=ms;panelAt=lv_tick_get();
    }
    void resetPanel(){
        panelMs=0;canPull=draggingPanel=closingPanel=previewPressed=false;
        commentTitle=nullptr;finishedBehindPanel=false;down=pendingTap=false;
        lv_obj_set_style_bg_opa(viewport,LV_OPA_COVER,0);
        if(firstFrame){restoreVideoBounds();lv_obj_invalidate(canvas);}
        visible(leftWash,true);visible(rightWash,true);visible(side,!clean);
        lv_obj_invalidate(root);
    }
    void closePanel(){
        if(kind!=Sheet::Comments||closingPanel)return;
        closingPanel=true;draggingPanel=canPull=previewPressed=false;
        if(commentWait){dy::cancelComments();commentWait=false;}
        panelSlide(height,136);
    }
    void tickPanel(){
        if(!panelMs||kind!=Sheet::Comments)return;
        int t=int(lv_tick_elaps(panelAt));
        if(t<panelMs){positionPanel(eased(panelFrom,panelTo,t,panelMs));return;}
        panelMs=0;
        if(!closingPanel){positionPanel(panelTo);return;}
        bool atEnd=finishedBehindPanel;
        dismiss(false);
        if(atEnd){
            if(autoNext)advance(1);
            else play(index);
        }
    }
    static void pullPanel(lv_event_t *e){
        auto &v=*static_cast<View *>(lv_event_get_user_data(e));
        if(!v.foreground||v.kind!=Sheet::Comments||v.closingPanel||!lv_indev_active())return;
        lv_point_t p{};lv_indev_get_point(lv_indev_active(),&p);
        const auto code=lv_event_get_code(e);
        const bool body=lv_event_get_current_target(e)==v.commentList;
        if(code==LV_EVENT_PRESSED){
            v.draggingPanel=false;v.dragStartY=p.y;v.dragAt=lv_tick_get();v.dragOrigin=v.panelY;
            v.canPull=!v.panelMs&&(!body||lv_obj_get_scroll_y(v.commentList)<=0);
            return;
        }
        if(!v.canPull)return;
        int delta=p.y-v.dragStartY;
        if(!v.draggingPanel){
            if(delta< -6){v.canPull=false;return;}
            if(delta>7)v.draggingPanel=true;
        }
        if(v.draggingPanel&&code!=LV_EVENT_PRESS_LOST)v.positionPanel(v.dragOrigin+delta);
        if(code==LV_EVENT_RELEASED||code==LV_EVENT_PRESS_LOST){
            v.canPull=false;
            if(!v.draggingPanel)return;
            v.draggingPanel=false;
            if(code==LV_EVENT_RELEASED&&(delta>=48||(delta>=28&&lv_tick_elaps(v.dragAt)<220)))v.closePanel();
            else v.panelSlide(v.height/2,95);
        }
    }
    void bindPull(lv_obj_t *target){
        lv_obj_add_flag(target,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_PRESS_LOCK);
        for(auto ev:{LV_EVENT_PRESSED,LV_EVENT_PRESSING,LV_EVENT_RELEASED,LV_EVENT_PRESS_LOST})
            lv_obj_add_event_cb(target,pullPanel,ev,this);
    }
    void displayComments(){
        finishBlend();resetMotion();down=pendingTap=false;
        visible(meter,false);visible(toast,false);visible(burst,false);visible(pauseSign,false);
        // Work details may have paused playback. Keep a user's own pause intact.
        dismiss(true);
        dy_media_set_feed_fit(canvas,false);
        visible(pauseSign,false);visible(side,false);
        lv_obj_set_style_bg_opa(viewport,LV_OPA_TRANSP,0);
        kind=Sheet::Comments;parentSheet=Sheet::None;previewAt=0;
        const int paneHeight=height-height/2;
        sheet=box(root,0,height,width,paneHeight+22,0xffffff,22);
        lv_obj_add_flag(sheet,LV_OBJ_FLAG_CLICKABLE);
        auto *header=box(sheet,0,0,width,59,0);
        lv_obj_set_style_bg_opa(header,LV_OPA_TRANSP,0);
        bindPull(header);
        box(header,(width-42)/2,7,42,4,0xdedfe4,2);
        commentTitle=text(header,"评论",22,20,180,0x161722,&hosino_font_20);
        dyHeading(commentTitle);box(header,36,55,30,3,0x161722,2);
        commentSwitch=flat(sheet,width-181,9,106,46,Sort);
        middle(commentSwitch,"按热度",27,12,74,0x626571,&hosino_font_16);
        pic(commentSwitch,dy_icon_up,3,4,0x696c77,14);
        pic(commentSwitch,dy_icon_down,3,14,0x696c77,14);
        auto *close=flat(sheet,width-69,7,60,49,CloseSheet);
        auto *x=glyph(close,dy_icon_close,0x161722);lv_image_set_scale(x,218);lv_obj_center(x);
        box(sheet,0,59,width,1,0xeff0f3);
        commentList=scrollArea(60,paneHeight-60);
        lv_obj_set_style_bg_color(commentList,lv_color_hex(0xffffff),0);
        lv_obj_remove_flag(commentList,LV_OBJ_FLAG_SCROLL_ELASTIC);
        bindPull(commentList);
        positionPanel(height);panelSlide(height/2,180);
    }
    void commentMessage(const char *s,bool retry){
        lv_obj_clean(commentList);
        lv_obj_scroll_to_y(commentList,0,LV_ANIM_OFF);
        lv_label_set_text(commentTitle,"评论");visible(commentSwitch,false);
        auto *label=middle(commentList,s,22,retry?17:56,width-44,0x656976,&hosino_chat_font_16);
        lv_obj_set_height(label,43);
        if(retry)button(commentList,(width-144)/2,62,144,44,"重新加载",Comments,0xe92850);
        else{
            box(commentList,width/2-12,30,12,12,0x1dd7d5,6);
            box(commentList,width/2,30,12,12,0xfe2c55,6);
        }
    }
    void drawComments(){
        if(!commentList||kind!=Sheet::Comments||closingPanel)return;
        if(!model.count){commentMessage(*model.message?model.message:"暂无评论",true);return;}
        lv_obj_clean(commentList);lv_obj_scroll_to_y(commentList,0,LV_ANIM_OFF);
        visible(commentSwitch,true);
        lv_label_set_text_fmt(commentTitle,"评论  %d",model.count);
        lv_label_set_text(lv_obj_get_child(commentSwitch,0),heatSort?"原顺序":"按热度");
        int order[16];
        for(int i=0;i<model.count;i++){
            int j=i;
            if(heatSort)while(j&&score(model.rows[order[j-1]].likes)<score(model.rows[i].likes)){order[j]=order[j-1];--j;}
            order[j]=i;
        }
        // A public comment need not carry a profile. Preserve the original
        // ordinal across sorting and never invent an author or profile photo.
        int y=9;
        for(int i=0;i<model.count;i++){
            const auto &v=model.rows[order[i]];
            auto *dot=box(commentList,20,y+2,39,39,0xe3edff,20);
            authorBadge(dot,v.author,39,order[i]);
            auto *who=text(commentList,v.author,71,y,width-151,0x747783,&hosino_chat_font_16);
            if(!*v.author){
                lv_obj_set_style_text_font(who,&hosino_font_14,0);
                lv_label_set_text_fmt(who,"评论 %d",order[i]+1);
            }
            auto *body=text(commentList,v.title,71,y+22,width-148,0x181924,&hosino_chat_font_16);
            lv_label_set_long_mode(body,LV_LABEL_LONG_WRAP);lv_obj_set_height(body,LV_SIZE_CONTENT);
            lv_obj_set_style_text_line_space(body,3,0);
            if(*v.likes){
                char n[24];compactNumber(n,sizeof(n),v.likes);
                pic(commentList,dy_icon_heart_outline,width-52,y+3,0x707480,20);
                middle(commentList,n,width-73,y+30,70,0x707480,&hosino_font_14);
            }
            lv_obj_update_layout(body);
            y+=std::max(74,int(lv_obj_get_height(body))+39);
        }
        middle(commentList,"本次加载的评论已全部显示",15,y+6,width-30,0x80828c,&hosino_font_14);
        box(commentList,0,y+52,1,1,0xffffff);
    }
    void showComments(){
        if(closingPanel)return;
        if(!playing||!firstFrame){notify("视频加载完成后可看评论");return;}
        if(markWait){notify("正更新收藏，请稍候");return;}
        if(kind!=Sheet::Comments)displayComments();
        heatSort=false;commentWait=true;commentMessage("正在加载评论",false);
        Command c{};c.op=Op::Comments;c.serial=serial;c.requestId=++extraId;copy(c.query,sizeof(c.query),currentId());
        if(!dy::send(c)){commentWait=false;commentMessage("评论暂时不可用",true);}
    }
