// SPDX-License-Identifier: Apache-2.0
// Each root destination remembers only the page that opened it. Rebuilding a
// sheet (including an async account response) must not push the same page.
    static constexpr uint32_t Paper=0xffffff, Charcoal=0x171822, Secondary=0x70727d, Fog=0xf4f5f7;
    static constexpr Tab feedTabs[4]={Tab::Following,Tab::Picks,Tab::Recommend,Tab::Hot};
    Sheet accountOrigin=Sheet::None,recordsOrigin=Sheet::None,drawerOrigin=Sheet::None;
    Sheet quickOrigin=Sheet::None,settingsOrigin=Sheet::None,workOrigin=Sheet::None;
    lv_obj_t *drawerPane{},*quickPane{};
    uint32_t slideAt=0;
    int drawerX=0,drawerDown=0,drawerFrom=0,drawerTo=0;
    bool drawerHeld=false,drawerSwiped=false;

    // Remove the older occurrence of a destination before following a new
    // link to it. The three root pages can then never form a return cycle.
    void unlinkRoot(Sheet target){
        if(accountOrigin==target)accountOrigin=Sheet::None;
        if(recordsOrigin==target)recordsOrigin=Sheet::None;
        if(drawerOrigin==target)drawerOrigin=Sheet::None;
    }
    void returnHome(){
        if(tab==Tab::Search&&!fromAccount)restoreBeforeSearch();
        leaveAccountFeed();
        if(tab==Tab::Search&&!fromAccount)restoreBeforeSearch();
        dismiss();
        if(playing||waiting||parked)return;
        if(count){
            const bool holdPause=restoreClip&&restorePaused;
            play(index,restoreClip?priorPos:0);
            pauseOnReady=holdPause;
        }else choose(Tab::Hot);
    }
    void navToRecords(){
        if(kind==Sheet::Mine)return;
        unlinkRoot(Sheet::Mine);
        recordsOrigin=kind==Sheet::Account||kind==Sheet::Hub?kind:Sheet::None;
        mine();
    }
    void navToLibrary(int n){
        navToRecords();libraryPage(n);
    }
    void navToAccount(){
        if(kind==Sheet::Account)return;
        unlinkRoot(Sheet::Account);
        accountOrigin=kind==Sheet::Hub?Sheet::Hub:Sheet::None;
        accountHome();
    }
    void navToDrawer(){
        if(kind==Sheet::Account&&accountOrigin==Sheet::Hub){drawerOrigin=Sheet::None;}
        else if(kind==Sheet::Mine&&recordsOrigin==Sheet::Hub){drawerOrigin=Sheet::None;}
        else drawerOrigin=kind==Sheet::Mine||kind==Sheet::Account?kind:Sheet::None;
        unlinkRoot(Sheet::Hub);
        hub();
    }
    void finishQuick(Sheet origin){
        if(origin==Sheet::Work)origin=workOrigin;
        if(origin==Sheet::Info)origin=settingsOrigin;
        if(origin==Sheet::Quick)origin=quickOrigin;
        if(origin==Sheet::Account||origin==Sheet::Mine||origin==Sheet::Hub)returnTo(origin);
        else if(!playing&&!waiting&&!parked)returnHome();
        else dismiss();
    }
    void returnTo(Sheet origin){
        if(origin==Sheet::Account)accountHome(true);
        else if(origin==Sheet::Hub)hub();
        else if(origin==Sheet::Mine)mine();
        else if(origin==Sheet::Quick)quick();
        else if(origin==Sheet::Work)workPage();
        else if(origin==Sheet::Info)options();
        else returnHome();
    }
    void bottomNav(lv_obj_t *p,bool light,int active){
        const int top=height-63;
        box(p,0,top,width,63,light?Paper:0x0e0f12);
        if(light)box(p,0,top,width,1,0xededf0);
        constexpr int actions[]={NavHome,NavDiscover,NavQuick,NavRecords,NavProfile};
        constexpr int slots[]={0,1,2,4,3};
        constexpr const char *labels[]={"首页","发现","","记录","我"};
        for(int i=0;i<5;i++){
            auto *b=flat(p,7+i*93,top+1,93,44,actions[i]);
            if(i!=2){
                auto *l=middle(b,labels[i],0,0,91,slots[i]==active?(light?Charcoal:White):(light?Secondary:0xb2b2b9),&hosino_font_18);
                lv_obj_center(l);
                if(slots[i]==active)dyHeading(l);
                continue;
            }
            box(b,21,8,39,28,0x21e6e1,8);box(b,33,8,39,28,0xfe2c55,8);
            auto *body=box(b,25,8,43,28,Paper,8);
            if(light){lv_obj_set_style_border_width(body,2,0);lv_obj_set_style_border_color(body,lv_color_hex(Charcoal),0);}
            lv_obj_center(box(body,0,0,17,3,Charcoal,2));lv_obj_center(box(body,0,0,3,17,Charcoal,2));
        }
    }
    void paperSheet(Sheet type,uint32_t color){
        open(type,"");lv_obj_clean(sheet);
        lv_obj_set_style_bg_color(sheet,lv_color_hex(color),0);
    }
    void toolTile(lv_obj_t *p,int x,int y,int w,const lv_image_dsc_t &ico,const char *s,int cmd,uint32_t ink=Charcoal){
        auto *b=flat(p,x,y,w,70,cmd);
        auto *g=pic(b,ico,(w-28)/2,6,ink,26);
        lv_obj_set_style_image_recolor_opa(g,LV_OPA_COVER,0);
        middle(b,s,0,40,w,ink);
    }
    static void drawerGesture(lv_event_t *e){
        auto &v=*static_cast<View *>(lv_event_get_user_data(e));
        if(v.kind!=Sheet::Hub||!v.drawerPane||!lv_indev_active())return;
        lv_point_t p{};lv_indev_get_point(lv_indev_active(),&p);
        auto code=lv_event_get_code(e);
        if(code==LV_EVENT_PRESSED){
            v.drawerHeld=true;v.drawerSwiped=false;
            v.drawerDown=p.x;v.slideAt=0;v.drawerX=0;
            lv_obj_set_x(v.drawerPane,0);return;
        }
        if(!v.drawerHeld)return;
        int dx=p.x-v.drawerDown;
        if(dx< -12)v.drawerSwiped=true;
        if(v.drawerSwiped&&code==LV_EVENT_PRESSING){
            v.drawerX=std::clamp(dx,-385,0);lv_obj_set_x(v.drawerPane,v.drawerX);
        }
        if(code==LV_EVENT_RELEASED||code==LV_EVENT_PRESS_LOST){
            v.drawerHeld=false;
            if(v.drawerSwiped){
                v.drawerFrom=v.drawerX;v.drawerTo=code==LV_EVENT_RELEASED&&dx< -67?-385:0;
                v.slideAt=lv_tick_get();
            }
        }
    }
    void bindDrawer(lv_obj_t *node){
        if(lv_obj_has_flag(node,LV_OBJ_FLAG_CLICKABLE)){
            lv_obj_add_flag(node,LV_OBJ_FLAG_PRESS_LOCK);
            for(auto code:{LV_EVENT_PRESSED,LV_EVENT_PRESSING,LV_EVENT_RELEASED,LV_EVENT_PRESS_LOST})
                lv_obj_add_event_cb(node,drawerGesture,code,this);
        }
        for(uint32_t i=0;i<lv_obj_get_child_count(node);i++)bindDrawer(lv_obj_get_child(node,i));
    }
    void navTick(){
        if(!slideAt)return;
        int t=int(lv_tick_elaps(slideAt));
        if(drawerPane){
            drawerX=eased(drawerFrom,drawerTo,t,182);
            lv_obj_set_x(drawerPane,drawerX);
            if(t>=182){
                slideAt=0;
                if(drawerTo<0){goBack();return;}
            }
        }else if(quickPane){
            lv_obj_set_y(quickPane,eased(height,height-298,t,170));
            if(t>=170)slideAt=0;
        }
    }
    void hub(){
        leaveAccountFeed();
        paperSheet(Sheet::Hub,0x05060a);
        lv_obj_set_style_bg_opa(sheet,LV_OPA_50,0);
        revealAt=0;lv_obj_set_y(sheet,0);
        flat(sheet,385,0,width-385,height,CloseSheet);
        auto *pane=drawerPane=box(sheet,0,0,385,height,Fog);
        lv_obj_add_flag(pane,LV_OBJ_FLAG_CLICKABLE);
        auto *wash=box(pane,0,0,385,166,0xd3e6ff);gradient(wash,0xd3e6ff,Fog);
        auto *me=flat(pane,10,6,57,52,Mine);
        auto *ring=box(me,7,5,42,42,0x293b57,21);lv_obj_set_style_clip_corner(ring,true,0);
        lv_obj_set_style_image_opa(dyPrint(ring,dyArt[6],42,42),LV_OPA_60,0);
        lv_obj_center(glyph(ring,dy_icon_user,White));
        dyHeading(text(pane,"发现",77,17,120,Charcoal,&hosino_font_20));
        auto *settings=flat(pane,242,5,134,52,Details);
        pic(settings,dy_icon_sliders,11,12,Charcoal,22);text(settings,"播放设置",49,15,82,Charcoal);
        toolTile(pane,16,61,116,dy_icon_history,"手表记录",NavRecords);
        toolTile(pane,133,61,116,dy_icon_clock,"稍后看",NavLater);
        toolTile(pane,250,61,116,dy_icon_search,"搜作品",Search);
        box(pane,15,145,355,124,Paper,17);
        text(pane,"视频频道",30,158,142,Charcoal,&hosino_font_18);
        auto *moreBtn=flat(pane,253,147,112,42,Reload);
        pic(moreBtn,dy_icon_refresh,9,6,Secondary,18);text(moreBtn,"换一批",44,11,66,Secondary,&hosino_font_14);
        const lv_image_dsc_t *icons[]={&dy_icon_following,&dy_icon_film,&dy_icon_compass,&dy_icon_fire};
        for(int i=0;i<4;i++){
            auto t=feedTabs[i];toolTile(pane,21+86*i,190,85,*icons[i],names[int(t)],Channel+int(t),activeShelf<0&&tab==t?Pink:Charcoal);
        }
        if(count){
            auto *b=button(pane,15,282,355,98,"",More,Paper);
            thumb(b,clips[index],index,13,16);
            text(b,"正在看",79,13,100,Secondary,&hosino_font_14);
            text(b,*clips[index].title?clips[index].title:"本批列表",79,38,220,Charcoal,&hosino_chat_font_16);
            char t[22];clockText(t,sizeof(t),playing?model.position:priorPos);
            text(b,t,79,65,202,Secondary,&lv_font_montserrat_14);
            pic(b,dy_icon_queue,309,35,Charcoal,24);
        }else{
            auto *b=button(pane,15,282,355,82,"",NavProfile,Paper);
            pic(b,dy_icon_user,14,27,Charcoal,24);
            text(b,"我的",61,28,198,Charcoal,&hosino_font_18);pic(b,dy_icon_chevron,310,27,Secondary,20);
        }
        bindDrawer(pane);
        drawerFrom=-385;drawerTo=0;drawerX=drawerFrom;
        lv_obj_set_x(pane,drawerFrom);slideAt=lv_tick_get();
    }
    void mine(){
        paperSheet(Sheet::Mine,Fog);
        auto *back=flat(sheet,7,2,50,54,CloseSheet);
        lv_obj_center(glyph(back,dy_icon_back,Charcoal));
        dyHeading(text(sheet,"手表记录",60,15,170,Charcoal,&hosino_font_20));
        auto *opts=flat(sheet,330,3,137,50,Details);
        pic(opts,dy_icon_sliders,6,10,Charcoal,21);text(opts,"播放设置",43,13,90,Charcoal);
        box(sheet,16,60,448,100,Paper,16);
        const lv_image_dsc_t *icons[]={&dy_icon_heart_outline,&dy_icon_clock,&dy_icon_history};
        const char *labels[]={"本地喜欢","稍后看","最近观看"};
        for(int i=0;i<3;i++){
            auto *b=flat(sheet,18+i*148,63,147,93,Library+i);
            auto *bg=box(b,51,5,45,45,0xffeef2,23);
            lv_obj_center(glyph(bg,*icons[i],Pink));middle(b,labels[i],0,60,147,Charcoal);
        }
        text(sheet,"最近观看",21,174,166,Charcoal,&hosino_font_18);
        auto *all=flat(sheet,356,161,108,48,Library+2);
        text(all,"全部",31,14,49,Secondary);pic(all,dy_icon_chevron,70,10,Secondary,16);
        int n=library::list(Shelf::Recent,shelfRows,16);
        if(n){
            auto &v=shelfRows[0];auto *b=button(sheet,16,206,448,86,"",ContinueLast,Paper);
            thumb(b,v,0,14,10);
            auto *top=text(b,"上次观看",80,14,270,Secondary,&hosino_font_14);
            auto ms=library::position(v.id);
            if(ms>=2500&&showResume){char t[20];clockText(t,sizeof(t),ms);lv_label_set_text_fmt(top,"继续观看   %s",t);}
            text(b,*v.title?v.title:"短视频",80,43,310,Charcoal,&hosino_chat_font_16);
            pic(b,dy_icon_play,399,29,Charcoal,24);
        }else middle(sheet,"看过的视频会出现在这里",21,230,438,Secondary);
        for(int i=0;i<2;i++){
            auto *b=flat(sheet,16+i*226,297,221,46,Channel+int(i?Tab::History:Tab::Saved));
            pic(b,i?dy_icon_history:dy_icon_star_outline,i?93:3,9,Charcoal,21);
            text(b,i?"观看历史":"手表收藏",i?133:43,12,86,Charcoal);
        }
        if(!library::persistent())middle(sheet,library::ready()?"未使用内存卡，本次开机有效":"正在读取记录",15,344,450,Secondary,&hosino_font_14);
        bottomNav(sheet,true,4);
    }
    void quick(){
        if(kind==Sheet::None||kind==Sheet::Account||kind==Sheet::Mine)quickOrigin=kind;
        if(!count){options();return;}
        paperSheet(Sheet::Quick,0x07080b);lv_obj_set_style_bg_opa(sheet,LV_OPA_50,0);
        revealAt=0;lv_obj_set_y(sheet,0);
        flat(sheet,0,0,width,height-298,CloseSheet);
        auto *pane=quickPane=box(sheet,0,height,width,320,Fog,22);
        lv_obj_add_flag(pane,LV_OBJ_FLAG_CLICKABLE);
        box(pane,219,7,42,4,0xdfe0e5,2);
        auto *back=flat(pane,10,7,48,47,CloseSheet);lv_obj_center(glyph(back,dy_icon_back,Charcoal));
        dyHeading(text(pane,"快捷操作",62,16,204,Charcoal,&hosino_font_18));
        auto *prefsBtn=flat(pane,322,5,145,49,Details);
        pic(prefsBtn,dy_icon_sliders,11,10,Charcoal,21);text(prefsBtn,"播放设置",49,13,87,Charcoal);
        const bool later=inShelf(Shelf::Later);
        const lv_image_dsc_t *icons[]={&dy_icon_clock,&dy_icon_clear,&dy_icon_replay,&dy_icon_share,
            &dy_icon_queue,&dy_icon_user,&dy_icon_repeat,&dy_icon_clock};
        const char *labels[]={later?"移出待看":"稍后看",clean?"显示按钮":"清屏观看","从头重播","手机打开",
            "本批列表","作者作品",autoNext?"自动连播":"单条循环","定时关闭"};
        const int acts[]={Later,Hide,Replay,Share,More,Author,Auto,Sleep};
        for(int i=0;i<8;i++){
            auto *b=flat(pane,19+i%4*111,54+i/4*78,109,77,acts[i]);
            auto *bg=box(b,31,0,47,42,Paper,14);
            auto *g=glyph(bg,*icons[i],i==0&&later?Pink:i==7&&sleepDuration?Pink:Charcoal);
            lv_obj_center(g);
            middle(b,labels[i],0,47,109,Charcoal);
        }
        auto *v=button(pane,20,215,440,56,"",Work,Paper);
        text(v,"作品详情",14,16,84,Charcoal);text(v,clips[index].title,101,16,292,Secondary,&hosino_chat_font_16);
        pic(v,dy_icon_chevron,398,14,Secondary,18);
        slideAt=lv_tick_get();
    }

