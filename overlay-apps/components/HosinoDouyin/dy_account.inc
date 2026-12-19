// SPDX-License-Identifier: Apache-2.0
// Account data belongs to the logged-in web profile. The watch library and
// the bridge's device history stay separate, even while a clip is playing.
    static constexpr const char *sections[]={"作品","喜欢","收藏","历史"};
    ProfileInfo accountInfo{};
    Item accountRows[ProfilePageSize]{};
    Tab accountTab=Tab::MyPosts, requestedTab=Tab::MyPosts;
    lv_obj_t *accountList{},*accountSpinner{};
    int accountOffset=0,accountCount=0,accountScroll=0;
    bool accountBusy=false,accountMore=false,accountReady=false,drawingAccount=false;
    bool fromAccount=false,restoreClip=false,restorePaused=false;
    bool triedAccountInfo=false;
    // Playing an account item temporarily borrows the main playback queue.
    // The old queue is kept with the view in PSRAM, never on the GUI stack.
    struct PreviousFeed {
        Item rows[16]{};
        int count=0,index=0,shelf=-1,offset=0;
        bool more=false,showList=false,resume=false,paused=false;
        uint32_t position=0;
        Tab tab=Tab::Hot;
        char query[104]{};
    } previous;
    uint32_t accountAt=0;
    char accountError[112]{};

    void cancelAccount(){
        accountBusy=false;accountReady=false;
        Command stop{};stop.op=Op::Stop;stop.serial=serial=++serialCounter;dy::send(stop);
    }
    void saveFeed(){
        previous.count=count;previous.index=index;previous.shelf=activeShelf;previous.offset=offset;
        previous.more=more;previous.showList=showList;previous.tab=tab;
        previous.resume=restoreClip;previous.position=priorPos;previous.paused=restorePaused;
        copy(previous.query,sizeof(previous.query),query);
        std::copy_n(clips,count,previous.rows);
    }
    void leaveAccountFeed(){
        if(!fromAccount)return;
        remember();resetVideo();waiting=loadingFeed=pausedForSheet=false;
        Command stop{};stop.op=Op::Stop;stop.serial=serial=++serialCounter;dy::send(stop);
        fromAccount=false;count=previous.count;index=previous.index;
        activeShelf=previous.shelf;offset=previous.offset;tab=previous.tab;
        more=previous.more;showList=previous.showList;restoreClip=previous.resume;
        priorPos=previous.position;restorePaused=previous.paused;
        copy(query,sizeof(query),previous.query);
        std::copy_n(previous.rows,count,clips);
        if(count)metadata();
    }
    int accountSlideFrom=-1;
    uint32_t accountSlideAt=0;
    void accountTick(){
        if(accountSlideFrom>=0&&kind==Sheet::Account&&accountTabs){
            const int to=(int(accountTab)-int(Tab::MyPosts))*120+41;
            int t=int(lv_tick_elaps(accountSlideAt));
            auto *marker=lv_obj_get_child(accountTabs,-1);
            if(marker)lv_obj_set_x(marker,eased(accountSlideFrom,to,t,155));
            if(t>=155)accountSlideFrom=-1;
        }
        if(accountSpinner&&accountBusy){
            // Only the short moving accent is invalidated while waiting for web data.
            int t=int(lv_tick_elaps(accountAt)%1600);
            lv_obj_set_x(accountSpinner,(t<800?t:1600-t)*378/800);
        }
    }
    // The list owns both floating headers. A single scroll offset restores
    // the selected grid row and the collapsed state after playback.
    enum AccountAction { ExpandAccount=220, OpenLater, OpenLikes };
    static constexpr int AccountFold=205, AccountGridY=305;
    static constexpr uint32_t AccountInk=0x161722, AccountGray=0x777982, PaperWhite=0xffffff;
    lv_obj_t *accountCompact{},*accountTabs{};

#include "dy_backdrops.inc"
    // The bitmap Chinese fonts contain one weight. A low-opacity second
    // impression on selected headings adds contrast without a separate font,
    // a framebuffer-sized transform or a duplicate label in the control tree.
    static void dyHeading(lv_obj_t *label){
        lv_obj_add_event_cb(label,[](lv_event_t *e){
            auto *obj=static_cast<lv_obj_t *>(lv_event_get_current_target(e));
            auto *layer=lv_event_get_layer(e);
            lv_area_t area;lv_obj_get_content_coords(obj,&area);
            lv_draw_label_dsc_t d;lv_draw_label_dsc_init(&d);
            d.base.layer=layer;d.text=lv_label_get_text(obj);
            lv_obj_init_draw_label_dsc(obj,LV_PART_MAIN,&d);
            d.ofs_x=1;d.opa=LV_OPA_50;
            lv_draw_label(layer,&d,&area);
        },LV_EVENT_DRAW_MAIN_END,nullptr);
    }
    static lv_obj_t *dyPrint(lv_obj_t *p,const lv_image_dsc_t &art,int w,int h){
        auto *im=lv_image_create(p);
        lv_obj_remove_flag(im,LV_OBJ_FLAG_CLICKABLE);
        lv_image_set_src(im,&art);lv_obj_set_size(im,w,h);
        lv_image_set_inner_align(im,LV_IMAGE_ALIGN_COVER);
        return im;
    }
    static unsigned artSeed(const char *name){
        unsigned hash=0;
        if(name)for(;*name;++name)hash=hash*31+static_cast<unsigned char>(*name);
        return hash;
    }
    static int artFor(const Item &v,int seed){
        // A theme is decorative and never presented as the video's own cover.
        // Prefer explicit words over a random scene for music and food topics.
        const char *s=v.title;
        if(strstr(s,"咖啡")||strstr(s,"美食")||strstr(s,"早餐"))return 5;
        if(strstr(s,"歌")||strstr(s,"音乐")||strstr(s,"吉他"))return 3;
        if(strstr(s,"小城")||strstr(s,"下雪"))return 4;
        if(strstr(s,"云朵")||strstr(s,"飞机")||strstr(s,"棉花糖"))return 7;
        if(strstr(s,"城市")||strstr(s,"夜景"))return 2;
        if(strstr(s,"日落")||strstr(s,"橘子海"))return 1;
        if(strstr(s,"海边")||strstr(s,"帆船"))return 6;
        if(strstr(s,"湖边")||strstr(s,"山间"))return 0;
        return int((*v.id?artSeed(v.id):unsigned(seed))%8);
    }
    int priorArt=-1,secondArt=-1;
    bool accountCover(lv_obj_t *parent,const Item &v,int w,int h,int seed){
        if(auto *t=findThumb(v.id)){
            secondArt=priorArt;priorArt=-1;
            dyPrint(parent,t->dsc,w,h);
            return true;
        }
        int next=artFor(v,seed);
        // Repeated titles are common for multipart videos. Keep adjacent
        // placeholders visually distinct even when their topic is identical.
        if(next==priorArt||next==secondArt){
            next=(next+1+int(artSeed(v.id)%7))%8;
            while(next==priorArt||next==secondArt)next=(next+1)%8;
        }
        secondArt=priorArt;priorArt=next;
        dyPrint(parent,dyArt[next],w,h);
        return false;
    }
    static bool dyInitial(char (&letter)[5],const char *name){
        if(!name||!*name)return false;
        if(*name=='@')++name;
        const auto c=static_cast<unsigned char>(*name);
        const int n=c<128?1:c<224?2:c<240?3:4;
        if(c<=32||n==4||int(strlen(name))<n)return false;
        memcpy(letter,name,n);letter[n]=0;
        return true;
    }
    void authorBadge(lv_obj_t *badge,const char *author,int size,int fallback){
        constexpr uint32_t paper[]={0xe2edff,0xffe8d9,0xdff4f0,0xf0e7fb,0xfce3ef,0xe3f0f4};
        constexpr uint32_t ink[]={0x466da5,0xa65a39,0x24776b,0x7d5da4,0xab4c7b,0x326d82};
        char initial[5]{};
        const bool known=dyInitial(initial,author);
        const int i=known?int(artSeed(author)%6):fallback%6;
        lv_obj_set_style_bg_color(badge,lv_color_hex(paper[i]),0);
        if(known){
            auto *l=middle(badge,initial,0,0,size,ink[i],size<30?&hosino_font_14:&hosino_font_18);
            lv_obj_center(l);
        }else{
            auto *g=glyph(badge,dy_icon_user,ink[i]);
            lv_image_set_scale(g,size<30?141:190);lv_obj_center(g);
        }
    }
    static void accountShade(lv_obj_t *p,int w,int h){
        auto *shade=box(p,0,h-79,w,79,0x091021);
        gradient(shade,0x091021,0x091021);
        lv_obj_set_style_bg_main_opa(shade,LV_OPA_TRANSP,0);
        lv_obj_set_style_bg_grad_opa(shade,LV_OPA_80,0);
    }
    void accountGridItem(int i){
        const auto &v=accountRows[i];
        const int x=161*(i%3),w=i%3==2?158:159,h=179;
        auto *cell=button(accountList,x,AccountGridY+181*(i/3),w,h,"",AccountPick+i,0x232a43);
        lv_obj_set_style_radius(cell,0,0);
        const bool sampled=accountCover(cell,v,w,h,i);
        if(!sampled){
            // Before scrolling, only the first 64 pixels of the grid are
            // visible. Put the two-line title inside this first glimpse.
            auto *wash=box(cell,0,0,w,89,0x121a2e);
            gradient(wash,0x121a2e,0x121a2e);
            lv_obj_set_style_bg_main_opa(wash,LV_OPA_80,0);
            lv_obj_set_style_bg_grad_opa(wash,LV_OPA_TRANSP,0);
            auto *name=text(cell,*v.title?v.title:"抖音作品",10,10,w-20,White,&hosino_chat_font_16);
            lv_obj_set_style_text_line_space(name,3,0);lv_obj_set_height(name,45);
            accountShade(cell,w,h);
            if(*v.author&&accountTab!=Tab::MyPosts){
                auto *by=text(cell,"",11,123,w-22,White,&hosino_font_14);
                lv_label_set_text_fmt(by,"%s%s",*v.author=='@'?"":"@",v.author);
            }
        }else accountShade(cell,w,h);
        if(*v.likes){
            char number[24]{};compactNumber(number,sizeof(number),v.likes);
            pic(cell,dy_icon_heart_outline,4,h-33,White,18);
            text(cell,number,31,h-28,w-90,White,&hosino_font_14);
        }else if(!*v.author&&!v.ms){
            text(cell,"短视频",11,h-28,w-21,White,&hosino_font_14);
        }
        if(!v.playable){
            auto *tag=box(cell,8,sampled?8:69,82,25,0x141721,6);
            lv_obj_set_style_bg_opa(tag,LV_OPA_70,0);
            middle(tag,"手机查看",0,4,82,White,&hosino_font_14);
        }else if(v.ms){
            char duration[18];clockText(duration,sizeof(duration),v.ms);
            auto *len=text(cell,duration,w-60,h-28,52,White,&lv_font_montserrat_14);
            lv_obj_set_style_text_align(len,LV_TEXT_ALIGN_RIGHT,0);
        }
        if(fromAccount&&*v.id&&!strcmp(currentId(),v.id)){
            auto *mark=box(cell,8,sampled?8:69,73,25,Pink,6);
            middle(mark,"正在看",0,4,73,White,&hosino_font_14);
        }
    }
    void accountHeroButton(int x,const lv_image_dsc_t &im,int code){
        auto *b=flat(accountList,x-23,4,46,47,code);
        auto *circle=box(b,4,5,38,38,0x10304d,19);
        lv_obj_set_style_bg_opa(circle,LV_OPA_40,0);
        pic(circle,im,5,5,White,22);
    }
    void accountMenuBars(lv_obj_t *p,int x,int y,uint32_t color){
        for(int i=0;i<3;i++)box(p,x,y+i*7,19,2,color,1);
    }
    void accountHeader(){
        // Native RGB565 strip. It scrolls as a plain image instead of sampling
        // a large transformed layer above the page on every frame.
        auto *hero=lv_image_create(accountList);lv_image_set_src(hero,&dyArt[8]);
        lv_obj_remove_flag(hero,LV_OBJ_FLAG_CLICKABLE);
        auto *back=flat(accountList,9,0,53,44,CloseSheet);
        pic(back,dy_icon_back,12,9,White,22);
        accountHeroButton(343,dy_icon_refresh,AccountReload);
        accountHeroButton(394,dy_icon_search,Search);
        auto *menu=flat(accountList,422,4,46,47,NavDiscover);
        auto *circle=box(menu,4,5,38,38,0x10304d,19);
        lv_obj_set_style_bg_opa(circle,LV_OPA_40,0);accountMenuBars(circle,10,11,White);
        const bool known=*accountInfo.nickname;
        auto *card=flat(accountList,14,47,452,86,known?AccountDetail:AccountReload);
        auto *ring=box(card,9,2,78,78,PaperWhite,39);
        auto *badge=box(ring,2,2,74,74,0x224468,37);
        lv_obj_set_style_clip_corner(badge,true,0);
        dyPrint(badge,dyArt[artSeed(accountInfo.nickname)%8],74,74);
        auto *scrim=box(badge,0,0,74,74,0x0f1931,37);
        lv_obj_set_style_bg_opa(scrim,LV_OPA_40,0);
        char initial[5]{};
        if(known&&dyInitial(initial,accountInfo.nickname)){
            auto *letter=middle(badge,initial,0,0,62,White,&hosino_font_20);
            lv_obj_center(letter);dyHeading(letter);
        }else lv_obj_center(glyph(badge,dy_icon_user,White));
        auto *name=text(card,known?accountInfo.nickname:"抖音账号",104,9,304,White,&hosino_font_20);
        lv_obj_set_style_text_letter_space(name,1,0);
        dyHeading(name);
        if(known){
            lv_point_t size{};
            lv_text_get_size(&size,accountInfo.nickname,&hosino_font_20,1,0,LV_COORD_MAX,LV_TEXT_FLAG_NONE);
            pic(card,dy_icon_chevron,104+std::min(307,int(size.x)+3),7,White,17);
        }
        text(card,*accountInfo.signature?accountInfo.signature:known?"查看个人资料":accountBusy?"正在加载个人资料":"刷新重试",
             104,46,334,0xeef8ff,&hosino_chat_font_16);
        box(accountList,0,138,width,57,PaperWhite,17);
        box(accountList,0,162,width,43,PaperWhite);
        const char *stats[]={accountInfo.liked,accountInfo.following,accountInfo.followers,accountInfo.works};
        const char *titles[]={"获赞","关注","粉丝","作品"};
        for(int i=0;i<4;i++){
            const int x=4+86*i;
            dyHeading(middle(accountList,*stats[i]?stats[i]:"--",x,148,86,AccountInk,&hosino_font_18));
            middle(accountList,titles[i],x,174,86,AccountGray,&hosino_font_14);
        }
        auto *bio=button(accountList,355,149,107,42,"",known?AccountDetail:AccountReload,0xf2f3f5);
        lv_obj_set_style_radius(bio,8,0);
        dyHeading(middle(bio,known?"个人资料":"刷新",0,11,107,AccountInk));
        const lv_image_dsc_t *imgs[]={&dy_icon_history,&dy_icon_clock,&dy_icon_heart_outline,&dy_icon_sliders,&dy_icon_menu};
        const char *titles2[]={"手表记录","稍后看","本地喜欢","播放设置","更多"};
        const int codes[]={NavRecords,OpenLater,OpenLikes,Details,NavDiscover};
        for(int i=0;i<5;i++){
            auto *b=flat(accountList,7+93*i,196,93,61,codes[i]);
            pic(b,*imgs[i],32,3,AccountInk,23);
            middle(b,titles2[i],0,35,93,AccountInk,&hosino_font_14);
        }
    }
    void accountBio(){
        if(!*accountInfo.nickname)return;
        open(Sheet::Bio,"个人资料");
        lv_obj_clean(sheet);lv_obj_set_style_bg_color(sheet,lv_color_hex(PaperWhite),0);
        auto *back=flat(sheet,10,3,53,50,CloseSheet);
        lv_obj_center(glyph(back,dy_icon_back,AccountInk));
        dyHeading(middle(sheet,"个人资料",80,16,320,AccountInk,&hosino_font_20));
        box(sheet,0,57,width,1,0xececf0);
        auto *body=scrollArea(66,height-94);
        lv_obj_set_style_bg_color(body,lv_color_hex(PaperWhite),0);
        auto *name=text(body,accountInfo.nickname,24,8,432,AccountInk,&hosino_font_20);
        lv_label_set_long_mode(name,LV_LABEL_LONG_WRAP);lv_obj_set_height(name,LV_SIZE_CONTENT);
        lv_obj_update_layout(name);
        int y=lv_obj_get_height(name)+30;
        auto *intro=text(body,*accountInfo.signature?accountInfo.signature:"暂无签名",24,y,432,0x41434b,&hosino_chat_font_16);
        lv_label_set_long_mode(intro,LV_LABEL_LONG_WRAP);lv_obj_set_height(intro,LV_SIZE_CONTENT);
        lv_obj_set_style_text_line_space(intro,6,0);
        lv_obj_update_layout(intro);y+=lv_obj_get_height(intro)+22;
        box(body,24,y,432,1,0xececf0);
        auto *notice=text(body,"这里展示登录账号的内容。手表上的喜欢和收藏单独保存在手表记录中。",24,y+16,432,AccountGray,&hosino_chat_font_16);
        lv_label_set_long_mode(notice,LV_LABEL_LONG_WRAP);lv_obj_set_height(notice,LV_SIZE_CONTENT);
    }
    void accountPinned(){
        accountTabs=box(accountList,0,258,width,47,PaperWhite);
        lv_obj_add_flag(accountTabs,LV_OBJ_FLAG_FLOATING|LV_OBJ_FLAG_CLICKABLE);
        box(accountTabs,0,46,width,1,0xececf0);
        for(int i=0;i<4;i++){
            const bool on=int(accountTab)==int(Tab::MyPosts)+i;
            auto *b=flat(accountTabs,120*i,0,120,46,AccountTab+i);
            auto *title=middle(b,sections[i],0,on?10:12,120,on?AccountInk:AccountGray,on?&hosino_font_20:&hosino_font_18);
            if(on)dyHeading(title);
        }
        // Keep the underline transition across fast responses that rebuild the
        // grid. A page switch cannot leave a pointer into the old tab strip.
        const int to=(int(accountTab)-int(Tab::MyPosts))*120+41;
        int start=accountSlideFrom<0?to:eased(accountSlideFrom,to,int(lv_tick_elaps(accountSlideAt)),155);
        box(accountTabs,start,43,38,3,AccountInk,2);
        accountCompact=box(accountList,0,0,width,53,PaperWhite);
        lv_obj_add_flag(accountCompact,LV_OBJ_FLAG_FLOATING|LV_OBJ_FLAG_CLICKABLE);
        auto *title=flat(accountCompact,9,3,220,47,ExpandAccount);
        dyHeading(text(title,*accountInfo.nickname?accountInfo.nickname:"抖音账号",12,12,167,AccountInk,&hosino_font_18));
        pic(title,dy_icon_down,181,9,AccountInk,17);
        auto *search=button(accountCompact,233,8,136,37,"",Search,0xf4f5f7);
        lv_obj_set_style_radius(search,19,0);pic(search,dy_icon_search,8,4,AccountGray,17);
        text(search,"搜索作品",42,9,82,AccountGray);
        auto *refresh=flat(accountCompact,373,3,46,47,AccountReload);
        pic(refresh,dy_icon_refresh,9,10,AccountInk,21);
        auto *menu=flat(accountCompact,422,3,46,47,NavDiscover);
        accountMenuBars(menu,13,16,AccountInk);
        visible(accountCompact,false);
    }
    void syncAccountHeader(){
        const int pos=std::max(0,int(lv_obj_get_scroll_y(accountList)));
        const int reveal=std::clamp(pos-(AccountFold-53),0,53);
        // Floating children don't move with the grid. The strip follows the
        // content up to the compact title, then stays at a stable y position.
        lv_obj_set_y(accountTabs,258-std::min(pos,AccountFold));
        // Reveal the small header under the finger, ending exactly as the
        // tab bar docks. Scroll reversal needs neither a timer nor a snapshot.
        if(reveal)lv_obj_set_y(accountCompact,reveal-53);
        if(lv_obj_has_flag(accountCompact,LV_OBJ_FLAG_HIDDEN)==(reveal>0))
            visible(accountCompact,reveal>0);
    }
    void accountGrid(){
        if(accountBusy){
            auto *track=box(accountList,20,305,440,3,0xf2f3f5);
            accountSpinner=box(track,0,0,62,3,Cyan,2);
            box(accountSpinner,41,0,21,3,Pink,2);
            middle(accountList,"正在加载",20,326,440,AccountGray);
            return;
        }
        if(*accountError){
            auto *msg=text(accountList,accountError,20,317,314,AccountInk,&hosino_chat_font_16);
            lv_label_set_long_mode(msg,LV_LABEL_LONG_WRAP);lv_obj_set_height(msg,49);
            button(accountList,345,313,115,45,"重试",AccountReload,0xe72c55);
            if(accountOffset>0)button(accountList,20,370,135,44,"上一页",AccountBack,AccountInk);
            return;
        }
        if(!accountCount){
            const char *empty[]={"还没有发布作品","还没有喜欢的作品","还没有收藏的作品","还没有观看记录"};
            middle(accountList,empty[int(accountTab)-int(Tab::MyPosts)],12,326,456,AccountGray,&hosino_chat_font_16);
            if(accountOffset>0)button(accountList,20,369,135,44,"上一页",AccountBack,AccountInk);
            return;
        }
        priorArt=secondArt=-1;
        for(int i=0;i<accountCount;i++)accountGridItem(i);
        const int y=AccountGridY+(accountCount+2)/3*181+4;
        if(accountOffset>0){
            auto *past=button(accountList,17,y,130,44,"",AccountBack,0xf1f3f6);
            middle(past,"上一页",0,12,130,AccountInk);
        }
        if(accountMore&&accountOffset<ProfileMaxOffset){
            auto *next=button(accountList,333,y,130,44,"",AccountNext,0xf1f3f6);
            middle(next,"下一页",0,12,130,AccountInk);
        }
        auto *page=middle(accountList,"",153,y+12,174,AccountGray,&hosino_chat_font_16);
        if(accountOffset>=ProfileMaxOffset&&accountCount==ProfilePageSize)lv_label_set_text(page,"已到浏览上限");
        else lv_label_set_text_fmt(page,"第 %d 页",accountOffset/ProfilePageSize+1);
        box(accountList,0,y+49,width,1,PaperWhite);
    }
    void drawAccount(){
        const int scroll=accountScroll;
        drawingAccount=true;open(Sheet::Account,"");drawingAccount=false;
        accountScroll=scroll;
        lv_obj_clean(sheet);lv_obj_set_style_bg_color(sheet,lv_color_hex(PaperWhite),0);
        accountList=scrollArea(0,height-63);
        lv_obj_set_style_bg_color(accountList,lv_color_hex(PaperWhite),0);
        lv_obj_remove_flag(accountList,LV_OBJ_FLAG_SCROLL_ELASTIC);
        accountHeader();
        // Even a short list can collapse the masthead. Keep error/retry and
        // loading feedback directly below the pinned tabs in both states.
        box(accountList,0,height-63+AccountFold-1,1,1,PaperWhite);
        accountGrid();accountPinned();bottomNav(sheet,true,3);
        lv_obj_add_event_cb(accountList,[](lv_event_t *e){
            auto *ui=static_cast<View *>(lv_event_get_user_data(e));
            if(ui->kind==Sheet::Account&&ui->accountList==lv_event_get_current_target(e))
                ui->syncAccountHeader();
        },LV_EVENT_SCROLL,this);
        lv_obj_update_layout(accountList);
        if(scroll>0)lv_obj_scroll_to_y(accountList,scroll,LV_ANIM_OFF);
        syncAccountHeader();
    }
    void accountInterruptPlayback(){
        if(playing||waiting){
            remember();
            if(count){
                restoreClip=true;restorePaused=paused&&!pausedForSheet;
                priorPos=playing?model.position:startPosition;
            }
            resetVideo();waiting=loadingFeed=false;pausedForSheet=false;
        }
    }
    void sendAccount(Tab t,bool fresh){
        if(t==Tab::Me)triedAccountInfo=true;
        requestedTab=t;accountAt=lv_tick_get();accountBusy=true;
        Command c{};c.serial=serial=++serialCounter;c.op=Op::Feed;c.tab=t;
        c.offset=t==Tab::Me?0:accountOffset;c.refresh=fresh;
        if(!dy::send(c)){
            accountBusy=false;copy(accountError,sizeof(accountError),"服务未启动，请重试");
        }
        drawAccount();
    }
    void accountLoad(Tab t,int page,bool fresh){
        if(t<Tab::MyPosts||t>Tab::MyHistory||page<0||page>ProfileMaxOffset||page%ProfilePageSize)return;
        accountInterruptPlayback();
        if(fresh||kind!=Sheet::Account){
            // Never carry an identity over a fresh account entry, a manual
            // reload, or return from a suspended device session.
            accountInfo={};triedAccountInfo=false;
        }
        if(accountList&&!accountBusy)accountScroll=std::max(0,int(lv_obj_get_scroll_y(accountList)));
        if(page!=accountOffset)accountScroll=0;
        else if(t!=accountTab)accountScroll=std::min(accountScroll,AccountFold);
        accountTab=t;accountOffset=page;accountCount=0;accountMore=accountReady=false;accountError[0]=0;
        sendAccount(t,fresh);
    }
    void accountHome(bool restore=false){
        if((restore||kind==Sheet::Mine)&&accountReady){drawAccount();return;}
        accountLoad(accountTab,accountOffset,false);
    }
    void accountResult(){
        if(model.tab!=requestedTab||kind!=Sheet::Account)return;
        if(model.state!=dy::Status::Listed&&model.state!=dy::Status::Error)return;
        accountBusy=false;
        const bool failed=model.state==dy::Status::Error;
        const bool header=requestedTab==Tab::Me;
        if(failed){
            const auto *s=model.message;
            if(strstr(s,"登录")||strstr(s,"验证")||strstr(s,"切换")||strstr(s,"失效")||strstr(s,"个人资料")){
                accountInfo={};accountScroll=accountOffset=accountCount=0;accountMore=triedAccountInfo=false;
                leaveAccountFeed();
                for(auto &row:accountRows)row=Item{};
            }
            if(!header||!*accountError)copy(accountError,sizeof(accountError),*s?s:"加载失败，请重试");
            if(!header&&!triedAccountInfo&&!*accountInfo.nickname&&strstr(s,"未提供此列表")){sendAccount(Tab::Me,false);return;}
        }else{
            const auto &p=model.profile;
            const bool hadIdentity=*accountInfo.nickname;
            if(*p.nickname)accountInfo=p;
            else{
                accountInfo={};
                if(hadIdentity&&!header)triedAccountInfo=false;
            }
            if(!header){
                accountCount=std::clamp(model.count,0,ProfilePageSize);
                std::copy_n(model.rows,accountCount,accountRows);accountMore=model.more;
                if(!triedAccountInfo&&!*accountInfo.nickname){sendAccount(Tab::Me,false);return;}
            }
        }
        accountReady=true;drawAccount();
    }
    void accountPlay(int i){
        if(i<0||i>=accountCount||accountBusy)return;
        if(!accountRows[i].playable){notify("此作品请在手机抖音查看");return;}
        if(!fromAccount)saveFeed();
        remember();dismiss(false);resetVideo();activeShelf=-1;clean=false;visible(side,true);
        fromAccount=true;tab=Tab::History;more=showList=loadingFeed=false;offset=failures=count=0;query[0]=0;
        int selected=0;
        // Never pass image posts or restricted works to autoplay or prefetch.
        for(int k=0;k<accountCount;k++)if(accountRows[k].playable){
            if(k==i)selected=count;
            clips[count++]=accountRows[k];
        }
        play(selected,resumeAt(selected));
    }
    void accountAction(int action){
        if(kind!=Sheet::Account)return;
        if(action==WatchRecords)navToRecords();
        else if(action==OpenLater||action==OpenLikes)navToLibrary(action==OpenLater?1:0);
        else if(action==ExpandAccount&&accountList)lv_obj_scroll_to_y(accountList,0,LV_ANIM_ON);
        else if(action==AccountReload){if(!accountBusy)accountLoad(accountTab,accountOffset,true);}
        else if(action==AccountBack)accountLoad(accountTab,accountOffset-ProfilePageSize,false);
        else if(action==AccountNext&&accountMore)accountLoad(accountTab,accountOffset+ProfilePageSize,false);
        else if(action==AccountDetail&&!accountBusy)accountBio();
        else if(action>=AccountTab&&action<AccountTab+4){
            auto t=Tab(int(Tab::MyPosts)+action-AccountTab);
            if(t!=accountTab){
                accountSlideFrom=lv_obj_get_x(lv_obj_get_child(accountTabs,-1));
                accountSlideAt=lv_tick_get();accountLoad(t,0,false);
            }
        }else if(action>=AccountPick&&action<AccountPick+ProfilePageSize)accountPlay(action-AccountPick);
    }
