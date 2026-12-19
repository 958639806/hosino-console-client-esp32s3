// SPDX-License-Identifier: Apache-2.0
// Included by HosinoHongguo::View. Keep the six transport slots stable even
// when a shelf is filtered or its two columns have different heights.
    enum ShelfKey {
        HgFilters=200,HgResume,HgCharts,HgFind,HgReload,HgHistory,
        HgTheatre=210,HgRank=220,HgMine=230,HgSeen=240,HgContinue=250,HgCloud=260,
    };
    static constexpr int theatreOrder[]={0,2,3,1,4,6};
    static constexpr int rankOrder[]={0,1,5,2,3,4};
    static constexpr uint32_t HgFog=0xf7f7f8,HgMuted=0x77777f,HgOrange=0xe66012;
    // The account and watch retain independent last-selected tabs. An
    // ordinary horizontal swipe cannot accidentally switch data sources.
    static constexpr Tab mineTabs[]={Tab::CloudHistory,Tab::CloudFavorites,Tab::CloudLikes,
                                     Tab::History,Tab::Saved,Tab::History,Tab::Local};
    int shelfFilter=0,shelfDir=0,mineTab=0,lastAccountTab=0,lastWatchTab=3;
    bool isLocalLikes()const{return hub==MineHub&&mineTab==5;}
    bool isCloudShelf()const{return hub==MineHub&&mineTab>=0&&mineTab<3;}
    struct ShelfPlace {
        Hub hub=TheatreHub;
        Tab tab=Tab::Hot;
        int category=0,offset=0,y=0,filter=0,mine=0,selection=0;
    } chartOrigin{},queryOrigin{};
    Item recentShow{};
    uint16_t recentNumber=0;
    // Small independent thumbnail survives recycling the shelf's RGB565 slots.
    alignas(16) uint16_t recentCover[48*64]{};
    bool recentHasCover=false;
    void rememberCover(int slot){
        if(slot<0||slot>=count||!pixels[slot]||strcmp(recentShow.id,cards[slot].id))return;
        auto *src=reinterpret_cast<const uint16_t *>(pixels[slot]);
        for(int y=0;y<64;y++)for(int x=0;x<48;x++)
            recentCover[y*48+x]=src[(y*168/64)*128+x*128/48];
        recentHasCover=true;
    }
    void captureResume(){
        if(!series.id[0]||!resumeEpisode)return;
        if(strcmp(recentShow.id,series.id))recentHasCover=false;
        recentShow=series;recentNumber=resumeEpisode;
        if(!recentHasCover)rememberCover(selected);
    }
    ShelfPlace shelfPlace()const{
        return {hub,tab,category,pageOffset,mode==Shelf&&list?int(lv_obj_get_scroll_y(list)):scroll,
                shelfFilter,mineTab,selected};
    }
    bool backHub(){
        if(hub!=RankHub&&hub!=SearchHub)return false;
        const auto origin=hub==RankHub?chartOrigin:queryOrigin;
        if(origin.hub==HomeFeed){openHome(feedChannel,origin.offset);selected=origin.selection;return true;}
        hub=origin.hub;category=origin.category;shelfFilter=origin.filter;shelfDir=-1;
        mineTab=origin.mine;
        if(isLocalLikes()){scroll=std::max(0,origin.y);showLikes();return true;}
        shelf(origin.tab,origin.offset);scroll=std::max(0,origin.y);return true;
    }
    int hubColumn()const{
        if(hub==MineHub)return mineTab;
        if(hub==FollowHub)return shelfFilter;
        auto order=hub==RankHub?rankOrder:theatreOrder;
        for(int i=0;i<6;i++)if(category==order[i])return i;
        return 0;
    }
    void openHub(Hub target,int sub=0){
        if(target==HomeFeed){openHome();return;}
        const auto prior=shelfPlace();
        const int before=hubColumn();
        if(target==RankHub&&hub!=RankHub)chartOrigin=prior;
        if(target==SearchHub&&hub!=SearchHub)queryOrigin=prior;
        shelfFilter=0;hub=target;
        Tab targetTab=Tab::Hot;
        if(hub==SearchHub)targetTab=Tab::Search;
        else if(hub==FollowHub)targetTab=Tab::Saved;
        else if(hub==MineHub){
            mineTab=std::clamp(sub,0,6);
            targetTab=mineTabs[mineTab];
            if(isCloudShelf())lastAccountTab=mineTab;else lastWatchTab=mineTab;
        }
        else{
            category=std::clamp(sub,0,hub==RankHub?5:6);
            targetTab=genres[category];
        }
        shelfDir=(prior.hub==hub)?(hubColumn()>before?1:hubColumn()<before?-1:0):1;
        if(isLocalLikes()){scroll=0;showLikes();return;}
        shelf(targetTab,0,prior.hub==hub&&prior.tab==targetTab&&prior.offset==0);
    }
    void swipeHub(int dir){
        if(!dir||pop||keyboard)return;
        int i=hubColumn()+(dir>0?1:-1);
        if(hub==SearchHub){if(dir<0)backHub();return;}
        if(hub==RankHub&&i<0){backHub();return;}
        if(i<0)return;
        if(hub==FollowHub&&i<3)shelfAction(HgSeen+i);
        else if(hub==MineHub&&(isCloudShelf()?i<3:i>=3&&i<7))openHub(MineHub,i);
        else if(hub==RankHub&&i<6)openHub(RankHub,rankOrder[i]);
        else if(hub==TheatreHub&&i<6)openHub(TheatreHub,theatreOrder[i]);
    }
    void shelfReveal(){
        if(!shelfDir||!list)return;
        lv_anim_t anim;lv_anim_init(&anim);lv_anim_set_var(&anim,list);
        lv_anim_set_exec_cb(&anim,[](void *o,int32_t x){lv_obj_set_style_translate_x(static_cast<lv_obj_t *>(o),x,0);});
        lv_anim_set_values(&anim,shelfDir*48,0);
        lv_anim_set_path_cb(&anim,lv_anim_path_ease_out);lv_anim_set_duration(&anim,155);
        if(!lv_anim_start(&anim))lv_obj_set_style_translate_x(list,0,0);
        shelfDir=0;
    }
    lv_obj_t *shelfFlat(lv_obj_t *parent,int x,int y,int w,int h,int action){
        auto *o=key(parent,x,y,w,h,action);
        lv_obj_set_style_bg_opa(o,LV_OPA_TRANSP,0);
        lv_obj_set_style_bg_opa(o,LV_OPA_40,LV_STATE_PRESSED);
        return o;
    }
    void shelfSymbol(lv_obj_t *parent,const lv_image_dsc_t &symbol,uint32_t color,int size){
        auto *im=icon(parent,symbol,color,0,0);
        lv_image_set_scale(im,size*256/symbol.header.w);lv_obj_center(im);
    }
    void shelfFilterPanel(){
        pop=key(root,0,0,W,H,Return,"",0x15141c,Ink,0);
        lv_obj_set_style_bg_opa(pop,118,0);
        auto *panel=box(pop,0,148,W,308,Paper,24);
        box(panel,220,10,40,4,0xd9d9dc,2);
        label(panel,"找剧分类",20,27,340,Ink,&hosino_font_20);
        shelfSymbol(shelfFlat(panel,412,14,52,48,Return),dy_icon_close,Gray,21);
        const char *names[]={"热播推荐","新剧上线","真人剧","漫剧","AI剧","口碑榜","本地片库"};
        for(int i=0;i<7;i++){
            bool on=category==i;
            key(panel,16+151*(i%3),69+59*(i/3),144,49,i==5?HgRank+i:HgTheatre+i,
                names[i],on?Tint:Fog,on?HgOrange:Ink,14);
        }
        key(panel,167,187,144,49,HgHistory,"观看历史",Fog,Ink,14);
        key(panel,318,187,144,49,Saved,"我的追剧",Fog,Ink,14);
    }
    bool shelfAction(int action){
        if(action<200||action>=300)return false;
        if(action>=HgCloud&&action<HgCloud+6){
            int i=action-HgCloud;
            if(isCloudShelf()&&!waiting&&!error&&i<count)openCloud(i);
        }else if(action>=HgContinue&&action<HgContinue+6){
            int i=action-HgContinue;if(i<count)continueShow(i);
        }else if(action>=HgSeen&&action<HgSeen+3){
            int next=action-HgSeen;
            if(next!=shelfFilter&&!waiting&&!error){
                shelfDir=next>shelfFilter?1:-1;shelfFilter=next;scroll=0;drawShelf();
            }
        }else if(action>=HgMine&&action<HgMine+7)openHub(MineHub,action-HgMine);
        else if(action>=HgRank&&action<HgRank+6)openHub(RankHub,action-HgRank);
        else if(action>=HgTheatre&&action<HgTheatre+7)openHub(TheatreHub,action-HgTheatre);
        else switch(action){
            case HgFilters:shelfFilterPanel();break;
            case HgResume:
                if(!recentShow.id[0]){openHub(MineHub,3);break;}
                for(int i=0;i<count;i++)if(!strcmp(cards[i].id,recentShow.id)){continueShow(i);return true;}
                continueItem(recentShow);break;
            case HgCharts:openHub(RankHub);break;
            case HgHistory:openHub(MineHub,3);break;
            case HgFind:openHub(TheatreHub);break;
            case HgReload:shelf(tab,pageOffset,true);break;
            default:return false;
        }
        return true;
    }
    void drawPoster(lv_obj_t *p,int slot,bool small=false){
        if(!p||slot<0||slot>=6||!pixels[slot])return;
        auto *c=lv_canvas_create(p);
        lv_obj_remove_flag(c,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_SCROLLABLE);
        lv_canvas_set_buffer(c,pixels[slot],128,168,LV_COLOR_FORMAT_RGB565);
        int w=lv_obj_get_style_width(p,LV_PART_MAIN),h=lv_obj_get_style_height(p,LV_PART_MAIN);
        if(w<1||w>W)w=small?100:128;
        if(h<1||h>H)h=small?131:168;
        int scale=std::max((256*w+127)/128,(256*h+167)/168);
        lv_image_set_pivot(c,0,0);lv_image_set_scale(c,scale);
        // The wider theatre tiles crop the lower credits before the faces.
        lv_obj_set_pos(c,(w-128*scale/256)/2,(h-168*scale/256)/4);
        lv_obj_move_to_index(c,lv_obj_get_child_count(p)>1?1:0);
        if(!recentHasCover&&mode==Shelf&&hub!=HomeFeed&&!isCloudShelf())rememberCover(slot);
    }
    void skeleton(lv_obj_t *p,int slot,int w,int h){
        static constexpr uint32_t bg[]={0x986c6b,0x738897,0x796e91,0x427f7b,0x766962,0xb37d63};
        lv_obj_set_style_bg_color(p,lv_color_hex(bg[slot%6]),0);
        gradient(p,0x382e3c);lv_obj_set_style_clip_corner(p,true,0);
        auto *name=label(p,cards[slot].title,6,std::max(4,h/2-22),w-12,Paper,&hosino_chat_font_16,true);
        lv_obj_set_height(name,std::min(47,h-8));
    }
    lv_obj_t *shelfArt(lv_obj_t *parent,int i,int x,int y,int w,int h){
        auto *p=poster[i]=box(parent,x,y,w,h,Fog,11);
        skeleton(p,i,w,h);drawPoster(p,i);return p;
    }
    void shelfSearch(int x,int y,int w){
        const bool result=hub==SearchHub;
        auto *input=key(root,x,y,w,40,Search,"",result?Fog:Paper,Ink,21);
        lv_obj_set_style_border_width(input,1,0);lv_obj_set_style_border_color(input,lv_color_hex(0xececee),0);
        auto *glass=icon(input,bili_glyph_search,0x909096,0,0);
        lv_obj_align(glass,LV_ALIGN_LEFT_MID,11,0);
        auto *hint=label(input,result?query:"搜索剧名或题材",0,0,w-56,result?Ink:Gray,&hosino_chat_font_16);
        lv_obj_align(hint,LV_ALIGN_LEFT_MID,43,0);
    }
    void theatreHead(){
        lv_obj_set_style_bg_color(root,lv_color_hex(HgFog),0);
        shelfSearch(14,5,396);
        shelfSymbol(shelfFlat(root,415,2,54,46,HgHistory),bili_glyph_history,Ink,24);
        const char *names[]={"找剧","真人剧","漫剧","新剧","AI剧","片库"};
        for(int i=0;i<6;i++){
            bool on=category==theatreOrder[i];
            auto *b=shelfFlat(root,7+i*78,48,78,41,HgTheatre+theatreOrder[i]);
            lv_obj_center(label(b,names[i],0,0,77,on?Ink:HgMuted,on?&hosino_font_20:&hosino_font_16,true));
            if(on)box(b,28,37,22,4,Red,2);
        }
    }
    void theatreTools(){
        const int actions[]={HgFilters,HgCharts,HgTheatre+1,HgRank+5};
        const char *names[]={"筛选","排行榜","新剧","口碑"};
        const lv_image_dsc_t *sym[]={&bili_glyph_sliders,&dy_icon_fire,&bili_glyph_film,&dy_icon_star};
        const uint32_t colors[]={0x9778fa,0xff822a,0x13bcaf,0xffad30};
        for(int i=0;i<4;i++){
            auto *k=key(list,12+116*i,5,108,40,actions[i],"",Paper,Ink,11);
            int off=i==1?10:17;
            shelfSymbol(box(k,off,8,24,24,colors[i],7),*sym[i],Paper,17);
            label(k,names[i],off+30,9,108-off-32,Ink,&hosino_font_16);
        }
    }
    void shelfResumeCard(){
        bool known=recentShow.id[0];
        auto *r=key(list,245,54,222,124,HgResume,"",0xffeee2,Ink,13);
        gradient(r,0xfce5d8);
        auto *cover=box(r,10,10,48,64,0xffcea8,8);
        lv_obj_set_style_clip_corner(cover,true,0);
        if(known&&recentHasCover){
            auto *c=lv_canvas_create(cover);lv_obj_remove_flag(c,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_SCROLLABLE);
            lv_canvas_set_buffer(c,recentCover,48,64,LV_COLOR_FORMAT_RGB565);lv_obj_set_pos(c,0,0);
        }else shelfSymbol(cover,bili_glyph_history,0xb75a20,26);
        label(r,known?recentShow.title:"最近观看",67,14,147,Ink,&hosino_chat_font_16);
        char progress[56]="从历史记录中查找";
        if(known&&recentNumber&&recentShow.total)
            snprintf(progress,sizeof(progress),"已看 %u/%u 集",unsigned(recentNumber),unsigned(recentShow.total));
        else if(known&&recentNumber)snprintf(progress,sizeof(progress),"看到第 %u 集",unsigned(recentNumber));
        else if(known)copyTo(progress,sizeof(progress),"上次观看");
        label(r,progress,67,43,148,0x935e43,&hosino_font_14);
        auto *pill=box(r,10,82,202,33,Paper,9);
        auto *im=icon(pill,known?dy_icon_play:dy_icon_history,HgOrange,0,0);
        lv_image_set_scale(im,155);lv_obj_align(im,LV_ALIGN_LEFT_MID,43,0);
        label(pill,known?"继续播放":"查看历史",73,6,107,HgOrange,&hosino_font_16);
    }
    void shelfTheatreTile(int i,int y){
        const auto &c=cards[i];
        auto *tile=key(list,i%2?245:13,y,222,234,Card+i,"",Paper,Ink,12);
        auto *p=shelfArt(tile,i,0,0,222,176);
        char line[60]{};
        if(*c.likes&&strcmp(c.likes,"0"))copyTo(line,sizeof(line),c.likes);
        else if(c.total)snprintf(line,sizeof(line),"全%u集",unsigned(c.total));
        if(*line){
            auto *chip=box(p,8,140,107,28,0x141114,10);lv_obj_set_style_bg_opa(chip,159,0);
            auto *g=icon(chip,*c.likes?dy_icon_fire:dy_icon_film,*c.likes?0xffb473:Paper,0,0);
            lv_image_set_scale(g,150);label(chip,line,27,4,77,Paper,&hosino_chat_font_16);
        }
        if(c.saved)shelfSymbol(box(p,182,9,31,31,Red,16),dy_icon_star,Paper,19);
        label(tile,c.title,9,181,204,Ink,&hosino_chat_font_16);
        label(tile,*c.author?c.author:c.local?"本地片库":"短剧",9,206,204,HgMuted,&hosino_chat_font_16);
    }
    void rankHead(){
        auto *panel=box(root,0,0,W,100,0x9fecc9);
        lv_obj_set_style_bg_grad_dir(panel,LV_GRAD_DIR_HOR,0);
        lv_obj_set_style_bg_grad_color(panel,lv_color_hex(0x0f8b70),0);
        auto *halo=box(panel,307,-5,171,171,0x7bd6a0,86);
        lv_obj_set_style_bg_opa(halo,125,0);
        lv_obj_set_style_border_width(halo,10,0);
        lv_obj_set_style_border_color(halo,lv_color_hex(0x94df9e),0);
        auto *star=icon(panel,dy_icon_star,0xe4f9a9,379,23);
        lv_image_set_scale(star,515);
        shelfSymbol(shelfFlat(panel,4,13,48,53,Return),dy_icon_back,0x134739,22);
        const char *heads[]={"红果热播榜","红果新剧榜","真人剧热播榜","漫剧热播榜","AI剧热播榜","红果口碑榜"};
        label(panel,heads[std::clamp(category,0,5)],52,12,259,0x114336,&hosino_font_20);
        label(panel,"红果短剧  ·  官方榜单",53,46,245,0x28644f,&hosino_font_14);
        auto *bg=box(root,0,78,W,72,Paper,20);
        const char *names[]={"热播","新剧","口碑","真人剧","漫剧","AI剧"};
        for(int i=0;i<6;i++){
            bool on=category==rankOrder[i];
            key(bg,10+i*77,11,73,38,HgRank+rankOrder[i],names[i],on?Tint:Fog,on?HgOrange:HgMuted,11);
        }
    }
    void shelfRankRow(int i){
        const auto &c=cards[i];
        int n=pageOffset+i+1;
        auto *row=key(list,14,4+i*113,451,111,Card+i);
        auto *art=shelfArt(row,i,0,4,77,101);
        auto *badge=box(art,0,0,n>=100?37:27,24,n==1?Red:n==2?0x15b899:n==3?0x4094d5:0x58525c,6);
        auto *no=label(badge,"",0,0,36,Paper,&lv_font_montserrat_14,true);
        lv_label_set_text_fmt(no,"%d",n);lv_obj_center(no);
        bool heat=*c.likes&&strcmp(c.likes,"0");
        label(row,c.title,91,10,heat?239:350,Ink,&hosino_chat_font_16);
        if(heat){
            auto *g=icon(row,dy_icon_fire,Red,333,7);lv_image_set_scale(g,158);
            label(row,c.likes,360,10,89,HgOrange,&hosino_chat_font_16);
        }
        label(row,*c.author?c.author:"短剧",91,41,350,Gray,&hosino_chat_font_16);
        char summary[40];
        if(c.total)snprintf(summary,sizeof(summary),"全 %u 集",unsigned(c.total));
        else copyTo(summary,sizeof(summary),"查看剧集");
        lv_obj_center(label(box(row,91,71,100,27,0xfff3e7,7),summary,0,0,98,0xba6728,&hosino_font_14,true));
        if(c.saved)lv_obj_center(label(box(row,197,71,71,27,Tint,7),"已追剧",0,0,69,HgOrange,&hosino_font_14,true));
        box(row,91,110,358,1,0xf1f1f2);
    }
    lv_obj_t *shelfLoginLabel{},*shelfOnline{};
    const char *shelfAccountHint()const{
        if(!strcmp(login,"signed_in"))return "账号已登录";
        if(!strcmp(login,"expired"))return "登录已过期";
        if(!strcmp(login,"guest")||!strcmp(login,"unconfigured"))return "未登录  ·  点此登录";
        return "查看账号";
    }
    void shelfLoginState(){
        if(hub!=MineHub||!shelfLoginLabel)return;
        lv_label_set_text(shelfLoginLabel,shelfAccountHint());
        show(shelfOnline,logged());
    }
    void shelfProfileHead(){
        const bool mine=hub==MineHub;
        auto *head=box(root,0,0,W,93,0xffefd9);
        lv_obj_set_style_bg_grad_color(head,lv_color_hex(0xd7f3ed),0);
        lv_obj_set_style_bg_grad_dir(head,LV_GRAD_DIR_HOR,0);
        if(mine){
            auto *profileKey=shelfFlat(head,10,2,241,68,AccountHome);
            auto *avatar=box(profileKey,7,7,54,54,Paper,27);
            shelfSymbol(avatar,bili_glyph_person,HgOrange,30);
            shelfOnline=box(profileKey,47,48,13,13,0x26b881,7);
            label(profileKey,"我的红果",73,8,158,Ink,&hosino_font_20);
            shelfLoginLabel=label(profileKey,"",73,38,164,0x716b68,&hosino_font_14);
            shelfLoginState();
            auto *scope=box(head,255,14,162,44,0xe4ebe7,22);
            for(int i=0;i<2;i++){
                const bool on=i?!isCloudShelf():isCloudShelf();
                int dest=i?lastWatchTab:lastAccountTab;
                auto *k=key(scope,3+78*i,3,78,38,HgMine+dest,i?"手表":"官网",
                            on?Paper:0xe4ebe7,on?HgOrange:0x50645e,19);
                if(!on)lv_obj_set_style_bg_opa(k,LV_OPA_TRANSP,0);
            }
            shelfSymbol(shelfFlat(head,421,9,49,53,AccountHome),bili_glyph_settings,Ink,23);
        }else{
            label(head,"我的追更",20,8,282,Ink,&hosino_font_20);
            label(head,"手表收藏的短剧",20,39,279,0x766d67,&hosino_font_14);
            shelfSymbol(shelfFlat(head,362,8,49,53,HgReload),bili_glyph_refresh,Ink,22);
            shelfSymbol(shelfFlat(head,414,8,49,53,Search),bili_glyph_search,Ink,23);
        }
        auto *top=box(root,0,71,W,mine?110:75,Paper,20);
        if(mine){
            const char *names[]={"历史","收藏","喜欢","历史","追剧","喜欢","片库"};
            const int n=isCloudShelf()?3:4,width=412/n;
            for(int i=0;i<n;i++){
                int dest=i+(isCloudShelf()?0:3);
                bool on=mineTab==dest;
                auto *b=shelfFlat(top,8+width*i,1,width,44,HgMine+dest);
                lv_obj_center(label(b,names[dest],0,0,width-3,on?Ink:HgMuted,on?&hosino_font_20:&hosino_font_18,true));
                if(on)box(b,(width-22)/2,39,22,4,Red,2);
            }
            shelfSymbol(shelfFlat(top,422,1,46,43,Search),bili_glyph_search,HgMuted,21);
            if(isCloudShelf())return;
        }
        const int y=mine?49:9;
        const char *filters[]={"全部","有进度","无进度"};
        for(int i=0;i<3;i++){
            const bool on=shelfFilter==i;
            key(top,15+82*i,y,74,36,HgSeen+i,filters[i],on?Tint:Fog,on?HgOrange:HgMuted,11);
        }
        auto *hint=label(top,isLocalLikes()?"本机喜欢":"筛选本页",260,y+8,198,Gray,&hosino_font_14);
        lv_obj_set_style_text_align(hint,LV_TEXT_ALIGN_RIGHT,0);
    }
    void shelfGridTile(int i,int order,uint16_t seen){
        const auto &c=cards[i];
        const bool cloud=isCloudShelf();
        const int artH=cloud?182:165;
        const int x=15+153*(order%3),y=3+(artH+38)*(order/3);
        auto *tile=key(list,x,y,144,artH+33,cloud?HgCloud+i:seen?HgContinue+i:Card+i);
        auto *art=shelfArt(tile,i,0,0,144,artH);
        if(seen||c.total||*c.likes){
            auto *wash=box(art,0,artH-42,144,42,0x17141d);
            lv_obj_set_style_bg_opa(wash,158,0);
            char info[44];
            if(seen&&cloud&&c.ms&&seen<1000){
                char at[16];duration(at,sizeof(at),c.ms);
                snprintf(info,sizeof(info),"第%u集 %s",unsigned(seen),at);
            }else if(seen)snprintf(info,sizeof(info),"第 %u 集",unsigned(seen));
            else if(*c.likes)copyTo(info,sizeof(info),c.likes);
            else snprintf(info,sizeof(info),"全 %u 集",unsigned(c.total));
            auto *mark=icon(wash,seen?dy_icon_play:*c.likes?dy_icon_fire:dy_icon_film,Paper,0,6);
            lv_image_set_scale(mark,143);
            label(wash,info,26,10,115,Paper,cloud&&seen&&c.ms?&hosino_font_14:&hosino_chat_font_16);
            if(seen&&c.total)box(wash,0,39,std::clamp(144*int(seen)/int(c.total),3,144),3,Red,1);
        }
        if(!cloud&&c.saved&&tab!=Tab::Saved)shelfSymbol(box(art,106,8,30,30,Red,15),dy_icon_star,Paper,18);
        label(tile,c.title,1,artH+7,142,Ink,&hosino_chat_font_16);
    }
    void shelfPager(int y){
        if(pageOffset)key(list,17,y,more?214:446,45,PrevPage,"上一页",Fog,Ink,14);
        if(more)key(list,pageOffset?247:17,y,pageOffset?216:446,45,NextPage,"下一页",Tint,HgOrange,14);
        const int gap=hub==SearchHub||hub==RankHub?20:10;
        box(list,0,y+gap+((more||pageOffset)?46:0),1,1,hub==TheatreHub?HgFog:Paper);
    }
    void shelfEmpty(int y){
        bool filtered=shelfFilter&&count;
        const char *text=filtered?"本页没有符合条件的短剧":
            isLocalLikes()?"还没有在手表上喜欢过短剧":
            tab==Tab::CloudHistory?"红果账号暂无观看记录":
            tab==Tab::CloudFavorites?"红果账号暂无收藏":
            tab==Tab::CloudLikes?"红果账号暂无喜欢的短剧":
            tab==Tab::Saved?"还没有收藏的短剧":tab==Tab::History?"还没有观看记录":
            tab==Tab::Local?"本地片库暂时为空":tab==Tab::Search?"没有找到相关短剧":"暂时没有短剧";
        auto *bg=box(list,214,y+9,52,52,Tint,26);
        shelfSymbol(bg,tab==Tab::Search?bili_glyph_search:tab==Tab::CloudLikes||isLocalLikes()?bili_glyph_heart:
                    tab==Tab::History||tab==Tab::CloudHistory?bili_glyph_history:
                    tab==Tab::Saved||tab==Tab::CloudFavorites?bili_glyph_bookmark:bili_glyph_film,Red,25);
        label(list,text,12,y+72,456,Ink,&hosino_chat_font_16,true);
        key(list,145,y+110,190,46,filtered?int(HgSeen):tab==Tab::Search?int(Search):int(HgFind),
            filtered?"查看全部":tab==Tab::Search?"重新搜索":"去剧场看看",Red,Paper,23);
    }
    void shelfFailure(){
        if(!list)return;
        lv_obj_clean(list);status=busyDot=nullptr;
        for(auto &p:poster)p=nullptr;
        if(!isCloudShelf()){failureBox(list);return;}
        const bool auth=strstr(failure,"登录")!=nullptr;
        if(auth){
            copyTo(login,sizeof(login),"guest");
            shelfLoginState();
        }
        auto *disc=box(list,212,19,56,56,Tint,28);
        shelfSymbol(disc,auth?bili_glyph_person:bili_glyph_refresh,Red,26);
        label(list,auth?"登录后查看红果账号记录":failure,12,90,456,Ink,&hosino_chat_font_16,true);
        key(list,44,138,188,47,auth?int(AccountHome):int(HgReload),
            auth?"登录红果":"重新加载",Red,Paper,23);
        key(list,248,138,188,47,HgMine+lastWatchTab,"查看手表记录",Fog,Ink,23);
    }
    void drawCards(){
        if(hub==HomeFeed){homeCards();return;}
        if(!list)return;
        lv_obj_clean(list);status=busyDot=nullptr;
        for(auto &o:poster)o=nullptr;
        shelfLoginState();
        uint16_t seen[6]{};
        for(int i=0;i<count&&i<6;i++){
            // Cloud progress belongs to the official account. Do not replace
            // even a missing episode or time with a device checkpoint.
            if(isCloudShelf()){seen[i]=cards[i].number;continue;}
            uint32_t pos=0;loadProgress(cards[i].id,seen[i],pos);
            if(!recentShow.id[0]&&seen[i]){
                recentShow=cards[i];recentNumber=seen[i];rememberCover(i);
            }
        }
        int end=0;
        if(hub==TheatreHub){
            theatreTools();
            if(!count){shelfEmpty(63);end=230;}
            else{
                shelfResumeCard();
                int col[2]={54,188};
                for(int i=0;i<count;i++){shelfTheatreTile(i,col[i%2]);col[i%2]+=244;}
                end=std::max(col[0],col[1]);
            }
        }else if(hub==RankHub&&count){
            for(int i=0;i<count;i++)shelfRankRow(i);
            end=9+113*count;
        }else{
            int shown=0;
            for(int i=0;i<count;i++){
                if(((hub==MineHub&&!isCloudShelf())||hub==FollowHub)&&
                   ((shelfFilter==1&&!seen[i])||(shelfFilter==2&&seen[i])))continue;
                shelfGridTile(i,shown++,seen[i]);
            }
            end=4+((shown+2)/3)*(isCloudShelf()?220:203);
            if(!shown){shelfEmpty(8);end=179;}
        }
        shelfPager(end);
        lv_obj_update_layout(list);
        lv_obj_scroll_to_y(list,std::max(0,scroll),LV_ANIM_OFF);
    }
    void drawShelf(){
        shelfLoginLabel=shelfOnline=nullptr;
        if(hub==HomeFeed){drawHome();return;}
        mode=Shelf;clear();
        int top=0,bottom=374;
        if(hub==TheatreHub){theatreHead();top=91;}
        else if(hub==RankHub){rankHead();top=136;bottom=H-12;}
        else if(hub==SearchHub){
            backKey();shelfSearch(68,7,342);
            shelfSymbol(shelfFlat(root,416,4,48,46,HgReload),bili_glyph_refresh,Gray,22);
            top=55;bottom=H-12;
        }else{shelfProfileHead();top=hub==MineHub&&!isCloudShelf()?162:123;}
        list=box(root,0,top,W,bottom-top,hub==TheatreHub?HgFog:Paper);
        lv_obj_add_flag(list,LV_OBJ_FLAG_SCROLLABLE|LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(list,LV_OBJ_FLAG_SCROLL_ELASTIC);
        lv_obj_set_scroll_dir(list,LV_DIR_VER);lv_obj_set_scrollbar_mode(list,LV_SCROLLBAR_MODE_OFF);
        bindGesture(list);
        if(hub!=RankHub&&hub!=SearchHub)navigation();
        if(waiting){
            if(hub==TheatreHub)theatreTools();
            const int columns=hub==TheatreHub?2:hub==RankHub?1:3;
            const int start=hub==TheatreHub?54:4;
            const int rowH=bottom-top-start-64;
            for(int i=0;i<columns;i++){
                int width=(W-30+9)/columns;
                auto *tile=box(list,15+i*width,start,width-9,rowH,hub==TheatreHub?0xededef:Fog,12);
                shelfSymbol(tile,bili_glyph_film,0xd7d6db,27);
            }
            status=label(list,isCloudShelf()?"正在读取红果账号记录":hub==SearchHub?"正在查找短剧":hub==RankHub?"正在加载榜单":"正在加载短剧",
                         8,start+rowH+9,464,Gray,&hosino_font_14,true);
            busyDot=box(list,211,start+rowH+37,15,3,Red,2);
        }else if(error)shelfFailure();
        else drawCards();
        shelfReveal();
    }
