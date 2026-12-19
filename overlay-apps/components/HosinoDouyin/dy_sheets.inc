// SPDX-License-Identifier: Apache-2.0
// Each sheet owns its controls. Only the existing UI timer animates the entry.
    void dismiss(bool restore=true){
        saveSearchScroll();
        drawerPane=quickPane=nullptr;drawerHeld=drawerSwiped=false;slideAt=0;
        if(kind==Sheet::Account){
            if(accountList)accountScroll=std::max(0,int(lv_obj_get_scroll_y(accountList)));
            accountList=accountSpinner=accountTabs=accountCompact=nullptr;
            if(accountBusy&&!drawingAccount)cancelAccount();
        }
        if(commentWait)dy::cancelComments();
        if(kind==Sheet::Comments)resetPanel();
        if(kbd){lv_obj_delete(kbd);kbd=nullptr;}
        if(sheet){lv_obj_delete(sheet);sheet=nullptr;}
        kind=Sheet::None;commentList=commentSwitch=nullptr;commentWait=false;revealAt=0;
        if(restore&&pausedForSheet&&playing){paused=false;dy::pause(false);}
        pausedForSheet=false;
        visible(pauseSign,playing&&paused);
    }
    void hold(){
        if(playing&&!paused){pausedForSheet=true;paused=true;dy::pause(true);}
    }
    void goBack(){
        const auto was=kind;
        if(kbd||searchWait){searchPage();return;}
        if(was==Sheet::List&&tab==Tab::Search&&activeShelf<0&&!fromAccount){searchPage();return;}
        if(was==Sheet::SearchBox){closeSearchPage();return;}
        if(was==Sheet::Quick){returnTo(quickOrigin);return;}
        if(was==Sheet::Hub){returnTo(drawerOrigin);return;}
        if(was==Sheet::Mine){returnTo(recordsOrigin);return;}
        if(was==Sheet::Account){returnTo(accountOrigin);return;}
        if(was==Sheet::Info){returnTo(settingsOrigin);return;}
        if(was==Sheet::Work){returnTo(workOrigin);return;}
        if(was==Sheet::Confirm){
            if(confirmWhat==4)searchPage();
            else if(confirmWhat==3)listing();
            else libraryPage(openShelf);
            return;
        }
        if(was==Sheet::Library){mine();return;}
        if(was==Sheet::Timer){if(timerOrigin==Sheet::Info)options();else quick();return;}
        if(was==Sheet::Bio){accountHome(true);return;}
        if(was==Sheet::Comments){closePanel();return;}
        if(was==Sheet::Share||was==Sheet::List){
            if(parentSheet==Sheet::Info){options();return;}
            if(parentSheet==Sheet::Quick){quick();return;}
            if(parentSheet==Sheet::Hub){hub();return;}
            if(parentSheet==Sheet::Work){workPage();return;}
            if(parentSheet==Sheet::Mine){mine();return;}
            if(parentSheet==Sheet::Account){accountHome(true);return;}
        }
        dismiss();
        if(parked)return;
        if(!playing&&!waiting){
            if(was==Sheet::List){if(tab==Tab::Saved||tab==Tab::History)mine();else hub();}
            else if(count){if(showList)listing();else play(index);}
            else hub();
        }
    }
    void open(Sheet type,const char *title){
        finishBlend();resetMotion();visible(meter,false);visible(toast,false);visible(burst,false);
        down=pendingTap=false;
        const bool held=pausedForSheet;
        const auto old=kind;
        if(old!=type&&old!=Sheet::Confirm&&old!=Sheet::Timer&&!kbd&&type!=Sheet::Timer)parentSheet=old;
        dismiss(false);pausedForSheet=held;hold();
        kind=type;visible(pauseSign,false);
        sheet=box(root,0,0,width,height,Ink);lv_obj_add_flag(sheet,LV_OBJ_FLAG_CLICKABLE);
        if(old==Sheet::None){revealAt=lv_tick_get();lv_obj_set_y(sheet,18);}
        auto *back=flat(sheet,14,5,55,50,CloseSheet);lv_obj_center(glyph(back,dy_icon_back,White));
        text(sheet,title,76,17,width-218,White,&hosino_font_20);
        box(sheet,24,59,width-48,1,0x2b2b34);
    }
    lv_obj_t *scrollArea(int y,int h){
        auto *l=box(sheet,0,y,width,h,Ink);
        lv_obj_add_flag(l,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_scroll_dir(l,LV_DIR_VER);lv_obj_set_scrollbar_mode(l,LV_SCROLLBAR_MODE_OFF);
        return l;
    }
    lv_obj_t *headAction(const char *title,int action,uint32_t bg=Panel){
        auto *b=button(sheet,width-138,7,114,44,title,action,bg);
        lv_obj_set_style_radius(b,22,0);return b;
    }
    void chip(lv_obj_t *p,int x,int y,int w,const lv_image_dsc_t &im,const char *label,int code,uint32_t tint=White){
        auto *b=button(p,x,y,w,52,"",code,0x23232a);
        pic(b,im,12,12,tint,23);
        text(b,label,49,15,w-51,White);
    }
    void itemCard(lv_obj_t *p,int x,int y,int w,const lv_image_dsc_t &im,const char *label,
                  const char *sub,int code,uint32_t tint,bool selected=false){
        auto *b=button(p,x,y,w,72,"",code,selected?0x40222f:0x212129);
        lv_obj_set_style_radius(b,18,0);
        auto *round=box(b,12,14,44,44,0x32323e,22);
        lv_obj_center(glyph(round,im,tint));
        text(b,label,67,11,w-77,White,&hosino_font_18);
        text(b,sub,67,39,w-76,Muted,&hosino_font_14);
        if(selected)pic(b,dy_icon_check,w-41,9,Pink,17);
    }
    void thumb(lv_obj_t *p,const Item &v,int row,int x=0,int y=0){
        auto *t=findThumb(v.id);
        auto *cover=box(p,x,y,52,66,0x383545,9);
        if(t){
            auto *im=lv_image_create(cover);lv_image_set_src(im,&t->dsc);lv_obj_remove_flag(im,LV_OBJ_FLAG_CLICKABLE);
            lv_obj_set_size(im,52,66);lv_image_set_inner_align(im,LV_IMAGE_ALIGN_COVER);
            lv_obj_set_style_clip_corner(cover,true,0);
        }else{
            constexpr uint32_t swatch[]={0x474066,0x304952,0x653949,0x3b4968,0x514430};
            gradient(cover,swatch[row%5],0x22212e);
            auto *rank=middle(cover,"",0,0,52,0xf1edf7,&lv_font_montserrat_20);
            lv_label_set_text_fmt(rank,"%02d",row+1);lv_obj_center(rank);
        }
    }
#include "dy_navigation.inc"
#include "dy_search.inc"
    void timerPage(){
        open(Sheet::Timer,"定时关闭");
        uint32_t elapsed=lv_tick_elaps(sleepAt);
        auto *hint=middle(sheet,"到时间后暂停播放",16,80,width-32,Muted);
        if(sleepDuration>elapsed)lv_label_set_text_fmt(hint,"约 %u 分钟后暂停播放",unsigned((sleepDuration-elapsed+59999)/60000));
        for(int i=0;i<6;i++){
            bool active=sleepDuration==minutes[i]*60000u;
            auto *b=button(sheet,23+(i%2)*221,128+(i/2)*83,210,71,"",TimerChoice+i,active?0x41202b:Panel);
            auto *l=middle(b,"关闭定时",0,23,210,active?0xff6385:White,&hosino_font_18);
            if(minutes[i])lv_label_set_text_fmt(l,"%d 分钟",minutes[i]);
            if(active)pic(b,dy_icon_check,166,21,Pink,19);
        }
    }
    void options(){
        if(kind!=Sheet::Timer&&kind!=Sheet::Info&&kind!=Sheet::Share)settingsOrigin=kind;
        open(Sheet::Info,"播放设置");
        if(playing)headAction("手机打开",Share);
        text(sheet,"画质",25,73,100,White,&hosino_font_18);
        auto *hint=text(sheet,"帧率  /  视频码率",202,75,252,Muted,&hosino_font_14);
        lv_obj_set_style_text_align(hint,LV_TEXT_ALIGN_RIGHT,0);
        const char *rates[]={"20  /  800k","15  /  550k","24  /  1100k"};
        const int order[]={1,0,2};
        for(int k=0;k<3;k++){
            int i=order[k];bool on=int(quality)==i;
            auto *b=button(sheet,22+148*k,105,140,68,"",Quality+i,on?0x46202e:Panel);
            text(b,modes[i],15,9,78,on?0xff718f:White,&hosino_font_20);
            if(on)pic(b,dy_icon_check,99,8,Pink,20);
            text(b,rates[i],15,38,115,Muted,&hosino_font_14);
        }
        for(int i=0;i<2;i++){
            bool on=i?showResume:autoNext;
            auto *b=button(sheet,22,185+i*59,436,53,"",i?ResumePref:Auto,Panel);
            text(b,i?"记住进度":"自动连播",15,15,140);
            text(b,i?"从上次位置继续":(on?"播完看下一条":"单条循环"),153,17,202,Muted,&hosino_font_14);
            auto *sw=box(b,364,12,54,29,on?Pink:0x54535d,15);
            box(sw,on?28:3,3,23,23,White,12);
        }
        chip(sheet,22,308,214,dy_icon_clock,"定时关闭",Sleep,Gold);
        chip(sheet,244,308,214,dy_icon_clear,clean?"显示按钮":"清屏观看",Hide,Cyan);
        middle(sheet,"单击暂停   双击喜欢   长按打开快捷操作",14,379,452,Muted,&hosino_font_14);
    }
    void workPage(){
        if(!count){notify("请先选择作品");return;}
        if(kind!=Sheet::Share&&kind!=Sheet::Work)workOrigin=kind;
        open(Sheet::Work,"作品详情");
        headAction("手机打开",Share);
        const auto &v=clips[index];auto *b=button(sheet,22,74,436,83,"",Author,Panel);
        thumb(b,v,index,10,8);
        text(b,*v.author?v.author:"抖音",78,14,290,White,&hosino_chat_font_16);
        text(b,"查看作者作品",78,44,255,Cyan,&hosino_font_14);pic(b,dy_icon_chevron,389,27,Muted,21);
        auto *body=scrollArea(172,109);
        auto *l=text(body,*v.title?v.title:"短视频",26,1,428,White,&hosino_chat_font_16);
        lv_label_set_long_mode(l,LV_LABEL_LONG_WRAP);lv_obj_set_height(l,LV_SIZE_CONTENT);
        lv_obj_set_style_text_line_space(l,5,0);
        char len[18],likes[26];clockText(len,sizeof(len),v.ms);compactNumber(likes,sizeof(likes),v.likes);
        auto *detail=middle(sheet,"",18,289,444,Muted,&hosino_font_14);
        if(firstFrame)lv_label_set_text_fmt(detail,"%s    %d × %d    %s    %s 赞",len,pictureW,pictureH,modes[int(quality)],likes);
        else lv_label_set_text_fmt(detail,"%s    %s 赞",len,likes);
        chip(sheet,22,331,214,dy_icon_clock,inShelf(Shelf::Later)?"移出待看":"稍后看",Later,Gold);
        chip(sheet,244,331,214,dy_icon_comment,"查看评论",Comments,Cyan);
    }
