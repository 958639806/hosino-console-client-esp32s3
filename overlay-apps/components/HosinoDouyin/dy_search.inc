// SPDX-License-Identifier: Apache-2.0
// The result order is a view of the current batch. Never reorder clips[]:
// autoplay, adjacent prefetch and the server offsets use the original indices.
    enum SearchAction {
        SearchDefault=240, SearchPopular, SearchShort, SearchLayout, SearchEdit,
        SearchReturn, SearchRetry, SearchRepeat, SearchClear
    };
    static constexpr uint32_t SearchInk=0x161722, SearchGray=0x71747e;
    static constexpr uint32_t SearchSoft=0xf4f5f7, SearchPaper=0xffffff;
    lv_obj_t *searchList{}, *searchWait{}, *searchDots[2]{};
    uint32_t searchTickAt=0;
    int searchSort=0,searchScroll=0,searchOffset=-1;
    bool searchCompact=false,searchSaved=false,searchFromAccount=false;
    Sheet searchOrigin=Sheet::None;
    PreviousFeed beforeSearch{};

    void saveSearchScroll(){
        if(searchList){
            searchScroll=std::max(0,int(lv_obj_get_scroll_y(searchList)));
            searchList=nullptr;
        }
        if(searchWait){
            lv_obj_delete(searchWait);
            searchWait=searchDots[0]=searchDots[1]=nullptr;
        }
    }
    void resetSearch(){
        // The first query borrows the playback queue. Further keywords in the
        // same session must still go back to the original video. Keep the
        // account's own PreviousFeed intact when entering from a profile.
        if(tab!=Tab::Search||!searchSaved){
            auto &o=beforeSearch;
            o.count=count;o.index=index;o.shelf=activeShelf;o.offset=offset;
            o.more=more;o.showList=showList;o.tab=tab;
            o.resume=count&&(playing||restoreClip||parked||(waiting&&!loadingFeed));
            o.position=playing?model.position:waiting&&!loadingFeed?startPosition:priorPos;
            o.paused=playing?(paused&&!pausedForSheet):parked||(restoreClip&&restorePaused);
            copy(o.query,sizeof(o.query),query);
            std::copy_n(clips,count,o.rows);
            searchFromAccount=fromAccount;
            searchSaved=true;
        }
        searchSort=searchScroll=0;searchOffset=-1;
    }
    void restoreBeforeSearch(){
        if(!searchSaved||tab!=Tab::Search||fromAccount)return;
        remember();dismiss(false);resetVideo();
        waiting=loadingFeed=pausedForSheet=false;
        Command stop{};stop.op=Op::Stop;stop.serial=serial=++serialCounter;dy::send(stop);
        const auto &o=beforeSearch;
        count=o.count;index=o.index;activeShelf=o.shelf;offset=o.offset;
        more=o.more;showList=o.showList;tab=o.tab;
        restoreClip=o.resume;priorPos=o.position;restorePaused=o.paused;
        copy(query,sizeof(query),o.query);
        std::copy_n(o.rows,count,clips);
        fromAccount=searchFromAccount;searchSaved=false;
        if(count)metadata();
    }
    void closeSearchPage(){
        const auto origin=searchOrigin;
        restoreBeforeSearch();
        if(origin==Sheet::Hub){hub();return;}
        if(origin==Sheet::Mine){mine();return;}
        if(origin==Sheet::Account){accountHome(true);return;}
        if(origin==Sheet::Quick&&count){quick();return;}
        if(origin==Sheet::List&&count&&tab!=Tab::Search){listing();return;}
        if(playing||waiting||parked){dismiss();return;}
        if(count&&restoreClip){
            const bool keepPaused=restorePaused;
            play(index,priorPos);pauseOnReady=keepPaused;
        }else if(count&&showList)listing();
        else returnHome();
    }
    lv_obj_t *searchButton(lv_obj_t *p,int x,int y,int w,int h,int action){
        auto *b=flat(p,x,y,w,h,action);
        lv_obj_set_style_bg_color(b,lv_color_hex(0xc9cbd2),LV_STATE_PRESSED);
        lv_obj_set_style_bg_opa(b,LV_OPA_30,LV_STATE_PRESSED);
        return b;
    }
    void searchBar(lv_obj_t *p,bool hasQuery){
        auto *back=searchButton(p,7,6,50,50,hasQuery?int(SearchReturn):int(CloseSheet));
        lv_obj_center(glyph(back,dy_icon_back,SearchInk));
        auto *bar=box(p,59,10,width-78,46,SearchSoft,11);
        int w=width-78;
        auto *field=searchButton(bar,0,0,w-(hasQuery?118:76),46,hasQuery?int(SearchEdit):int(Input));
        pic(field,dy_icon_search,8,9,hasQuery?SearchInk:SearchGray,21);
        text(field,hasQuery?query:"输入关键词或作品编号",42,12,w-(hasQuery?165:122),
             hasQuery?SearchInk:SearchGray,&hosino_chat_font_16);
        if(hasQuery){
            auto *clear=searchButton(bar,w-118,0,43,46,SearchClear);
            auto *bg=box(clear,12,13,20,20,0xd7d9df,10);
            auto *x=glyph(bg,dy_icon_close,SearchPaper);lv_image_set_scale(x,120);lv_obj_center(x);
        }
        box(bar,w-76,13,1,20,0xd9dbe0);
        auto *submit=searchButton(bar,w-75,0,75,46,hasQuery?int(SearchRepeat):int(Input));
        dyHeading(middle(submit,hasQuery?"搜索":"输入",0,11,75,SearchInk,&hosino_font_18));
    }
    void searchPage(){
        // Keyboard cancel, history confirmation and coming back from the
        // results are all internal transitions, not new page origins.
        if(!kbd&&!searchWait&&kind!=Sheet::SearchBox&&kind!=Sheet::Confirm&&
           !(kind==Sheet::List&&tab==Tab::Search)&&!(kind==Sheet::None&&tab==Tab::Search&&searchSaved))
            searchOrigin=kind;
        if(searchWait){
            Command stop{};stop.op=Op::Stop;stop.serial=serial=++serialCounter;dy::send(stop);
            waiting=loadingFeed=false;
        }
        open(Sheet::SearchBox,"");
        lv_obj_clean(sheet);lv_obj_set_style_bg_color(sheet,lv_color_hex(SearchPaper),0);
        searchBar(sheet,false);
        searchCount=library::searches(terms,8);
        auto *body=scrollArea(67,height-86);
        lv_obj_set_style_bg_color(body,lv_color_hex(SearchPaper),0);
        int y=0;
        if(searchCount){
            dyHeading(text(body,"搜索历史",23,12,230,SearchInk,&hosino_font_18));
            auto *erase=searchButton(body,width-125,0,108,45,EraseTerms);
            pic(erase,dy_icon_trash,11,8,SearchGray,19);
            text(erase,"清空",46,12,54,SearchGray);
            for(int i=0;i<searchCount;i++){
                auto *b=button(body,21+223*(i%2),50+51*(i/2),215,43,"",PastTerm+i,SearchSoft);
                lv_obj_set_style_radius(b,22,0);
                lv_obj_set_style_bg_color(b,lv_color_hex(0xe1e3e8),LV_STATE_PRESSED);
                text(b,terms[i],16,10,184,SearchInk,&hosino_chat_font_16);
            }
            y=48+51*((searchCount+1)/2);
        }
        dyHeading(text(body,"探索话题",23,y+12,329,SearchInk,&hosino_font_18));
        for(int i=0;i<6;i++){
            auto *b=searchButton(body,19+222*(i%2),y+46+47*(i/2),215,46,Topic+i);
            auto *icon=box(b,5,5,37,37,SearchSoft,19);
            lv_obj_set_style_clip_corner(icon,true,0);
            constexpr int art[]={7,5,3,4,2,0};
            dyPrint(icon,dyArt[art[i]],37,37);
            text(b,topics[i],57,13,148,SearchInk,&hosino_font_18);
        }
        box(body,0,y+189,1,1,SearchPaper);
    }
    // A lightweight waiting overlay does not count as a sheet: the regular
    // asynchronous result() path can open the grid as soon as rows arrive.
    void searchPending(const char *error){
        saveSearchScroll();
        visible(loading,false);
        searchWait=box(root,0,0,width,height,SearchPaper);
        lv_obj_add_flag(searchWait,LV_OBJ_FLAG_CLICKABLE);
        searchBar(searchWait,true);
        if(error){
            auto *msg=middle(searchWait,*error?error:"搜索失败",30,160,width-60,SearchInk,&hosino_chat_font_16);
            lv_obj_set_height(msg,52);
            button(searchWait,(width-154)/2,229,154,46,"重新加载",SearchRetry,0xe92850);
            return;
        }
        searchTickAt=lv_tick_get();
        for(int i=0;i<2;i++)searchDots[i]=box(searchWait,width/2-19+23*i,height/2-8,15,15,i?0xfe2c55:0x1dd7d5,8);
    }
    void searchTick(){
        if(!searchWait||!searchDots[0])return;
        // Invalidate only the two small circles during a slow network request.
        int t=int(lv_tick_elaps(searchTickAt)%760);
        const int phase=t<380?t:760-t;
        const int d=phase*phase*(1140-2*phase)*24/(380*380*380);
        lv_obj_set_x(searchDots[0],width/2-20+d);
        lv_obj_set_x(searchDots[1],width/2+4-d);
    }
    void searchAction(int action){
        if(action==SearchReturn||action==SearchClear){searchPage();return;}
        if(action==SearchEdit){searchPage();keyboard();return;}
        if(action==SearchRetry||action==SearchRepeat){
            if(action==SearchRepeat)resetSearch();
            if(*query)choose(Tab::Search,true,query,action==SearchRetry?offset:0);
            else searchPage();
            return;
        }
        if(kind!=Sheet::List||tab!=Tab::Search)return;
        if(action==SearchLayout)searchCompact=!searchCompact;
        else if(action>=SearchDefault&&action<=SearchShort){
            if(searchSort==action-SearchDefault)return;
            searchSort=action-SearchDefault;
        }else return;
        searchOffset=-1;
        searchResults();
    }
    int searchCard(int i,int x,int y,int w,int h){
        const auto &v=clips[i];
        const bool current=playing&&i==index;
        const int coverW=searchCompact?85:w, coverH=searchCompact?104:h;
        const int titleX=searchCompact?108:10,titleY=searchCompact?16:h+8;
        const int titleWidth=w-titleX-9;
        auto *card=button(searchList,x,y,w,searchCompact?120:h+88,"",Select+i,SearchPaper);
        lv_obj_set_style_radius(card,9,0);
        lv_obj_set_style_bg_color(card,lv_color_hex(0xe8eaf0),LV_STATE_PRESSED);
        auto *cover=box(card,searchCompact?8:0,searchCompact?8:0,coverW,coverH,0x465365,7);
        lv_obj_set_style_clip_corner(cover,true,0);
        const bool real=accountCover(cover,v,coverW,coverH,i);
        if(!real&&!searchCompact){
            auto *badge=box(cover,coverW-42,10,32,32,0x101520,16);
            lv_obj_set_style_bg_opa(badge,LV_OPA_30,0);
            auto *playMark=glyph(badge,dy_icon_play,White);lv_image_set_scale(playMark,139);lv_obj_center(playMark);
        }
        if(v.ms){
            char duration[18];clockText(duration,sizeof(duration),v.ms);
            auto *pill=box(cover,coverW-65,coverH-30,58,23,0x12131a,6);
            lv_obj_set_style_bg_opa(pill,LV_OPA_60,0);
            middle(pill,duration,0,3,58,White,&lv_font_montserrat_14);
        }
        if(current&&!searchCompact){
            auto *badge=box(cover,10,coverH-31,68,24,0xe92850,6);
            middle(badge,"正在看",0,3,68,White,&hosino_font_14);
        }
        const char *captionText=*v.title?v.title:"抖音作品";
        auto *title=text(card,captionText,titleX,titleY,titleWidth,current?0xe92850:SearchInk,&hosino_chat_font_16);
        lv_obj_set_style_text_line_space(title,2,0);lv_obj_set_height(title,46);
        lv_point_t size{};
        lv_text_get_size(&size,captionText,&hosino_chat_font_16,0,0,LV_COORD_MAX,LV_TEXT_FLAG_NONE);
        const bool one=size.x<=titleWidth&&size.y<=hosino_chat_font_16.line_height;
        // Avoid placing a single trailing Han glyph on its own second line.
        if(!one&&size.x>titleWidth&&size.x<=titleWidth+28)lv_obj_set_width(title,titleWidth-25);
        int meta=searchCompact?79:titleY+(one?28:50);
        if(!searchCompact)lv_obj_set_height(card,meta+34);
        auto *avatarBg=box(card,titleX,meta,24,24,0xe8ecf3,12);
        authorBadge(avatarBg,v.author,24,i);
        const int infoW=titleWidth-31-(*v.likes?79:0);
        text(card,*v.author?v.author:"抖音",titleX+30,meta+1,infoW,SearchGray,&hosino_chat_font_16);
        if(*v.likes){
            char likesText[24];compactNumber(likesText,sizeof(likesText),v.likes);
            pic(card,dy_icon_heart_outline,w-87,meta-1,SearchGray,16);
            auto *num=text(card,likesText,w-60,meta+3,55,SearchGray,&hosino_font_14);
            lv_obj_set_style_text_align(num,LV_TEXT_ALIGN_LEFT,0);
        }
        return searchCompact?120:meta+34;
    }
    void searchResults(){
        open(Sheet::List,"");
        lv_obj_clean(sheet);
        lv_obj_set_style_bg_color(sheet,lv_color_hex(SearchPaper),0);
        searchBar(sheet,true);
        const char *labels[]={"综合","最多点赞","短视频"};
        constexpr int pos[]={9,83,199,298};
        for(int i=0;i<3;i++){
            int w=pos[i+1]-pos[i];
            auto *buttonTab=searchButton(sheet,pos[i],60,w,44,SearchDefault+i);
            bool selected=searchSort==i;
            auto *title=middle(buttonTab,labels[i],0,9,w,selected?SearchInk:SearchGray,&hosino_font_18);
            if(selected)dyHeading(title);
            if(selected)box(buttonTab,(w-24)/2,40,24,3,SearchInk,2);
        }
        auto *mode=searchButton(sheet,width-70,58,57,46,SearchLayout);
        if(searchCompact){
            for(int i=0;i<4;i++){
                auto *cell=box(mode,18+i%2*12,12+i/2*12,9,9,SearchPaper,2);
                lv_obj_set_style_border_width(cell,2,0);lv_obj_set_style_border_color(cell,lv_color_hex(SearchGray),0);
            }
        }else{
            for(int i=0;i<3;i++){
                box(mode,18,14+i*7,3,3,SearchGray,1);
                box(mode,24,14+i*7,16,2,SearchGray,1);
            }
        }
        auto *list=searchList=scrollArea(105,height-105);
        lv_obj_set_style_bg_color(list,lv_color_hex(SearchSoft),0);
        int order[16],n=0;
        for(int i=0;i<count;i++){
            if(searchSort==2&&(!clips[i].ms||clips[i].ms>60000))continue;
            int j=n++;
            if(searchSort==1)while(j&&score(clips[order[j-1]].likes)<score(clips[i].likes)){
                order[j]=order[j-1];--j;
            }
            order[j]=i;
        }
        priorArt=secondArt=-1;
        int bottom[2]={5,5};
        for(int j=0;j<n;j++){
            const int col=!searchCompact&&bottom[1]<bottom[0]?1:0;
            const int w=searchCompact?width-12:(width-17)/2;
            const int h=(j%4==1||j%4==2)?195:161;
            bottom[col]+=searchCard(order[j],6+col*(w+5),bottom[col],w,h)+5;
        }
        int y=std::max(bottom[0],bottom[1])+7;
        if(!n){
            pic(list,dy_icon_film,width/2-14,61,0x8b91a0,40);
            middle(list,searchSort==2?"本页没有一分钟内的作品":"没有找到相关作品",20,119,width-40,SearchGray,&hosino_chat_font_16);
            auto *again=button(list,(width-164)/2,166,164,45,"",searchSort==2?SearchDefault:SearchReturn,SearchPaper);
            middle(again,searchSort==2?"查看全部":"重新搜索",0,12,164,0xe92850);
            y=234;
        }
        if(offset>0||more){
            if(offset>0)button(list,19,y,214,46,"上一页",Earlier,0x474b56);
            if(more)button(list,width-233,y,214,46,"下一页",More,0x474b56);
            y+=53;
        }
        if(n&&searchSort)middle(list,searchSort==1?"本页按点赞数排序":"本页只看一分钟内的作品",13,y,width-26,SearchGray,&hosino_chat_font_16);
        box(list,0,y+(searchSort&&n?48:26),1,1,SearchSoft);
        if(offset!=searchOffset)searchScroll=0;
        searchOffset=offset;
        if(searchScroll){
            lv_obj_update_layout(list);
            lv_obj_scroll_to_y(list,searchScroll,LV_ANIM_OFF);
        }
    }
