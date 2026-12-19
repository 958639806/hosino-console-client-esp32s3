// SPDX-License-Identifier: Apache-2.0
// The catalogue supplies the actual poster and the episode list supplies
// playback rights. Never turn a web-only item into a player request.
    bool feedEnded=false;
    int trackWidth=450;
    lv_obj_t *headNav{};
    static constexpr Tab channels[]={Tab::New,Tab::Comic,Tab::Real,Tab::Hot,Tab::Ai};
    static constexpr const char *channelNames[]={"新剧","漫剧","真人剧","推荐","AI剧"};
    lv_obj_t *glass(lv_obj_t *parent,int x,int y,int w,int h,int id,uint32_t shade=Night,int opacity=0){
        auto *k=key(parent,x,y,w,h,id,"",shade,Paper,10);
        lv_obj_set_style_bg_opa(k,opacity,0);
        lv_obj_set_style_bg_color(k,lv_color_hex(0x45434a),LV_STATE_PRESSED);
        lv_obj_set_style_bg_opa(k,LV_OPA_50,LV_STATE_PRESSED);
        return k;
    }
    void openHome(int channel=3,int offset=0){
        hub=HomeFeed;
        feedChannel=std::clamp(channel,0,4);launchSlot=0;
        shelf(channels[feedChannel],offset);
    }
    void topNav(){
        auto *head=headNav=box(root,0,0,W,44,Night);
        shelfSymbol(glass(head,5,0,47,44,Options),dy_icon_menu,Paper,23);
        shelfSymbol(glass(head,429,0,47,44,Search),dy_icon_search,Paper,25);
        for(int i=0;i<5;i++){
            bool on=feedChannel==i;
            auto *k=glass(head,52+i*75,0,75,44,Channel+i);
            lv_obj_center(label(k,channelNames[i],0,0,74,on?Paper:0xb4b4bb,on?&hosino_font_20:&hosino_font_16,true));
            if(on)box(k,27,39,21,3,Paper,2);
        }
    }
    void requestMissing(int slot){
        if(!count||slot<0||slot>=count)return;
        uint32_t next=++tickets;
        if(dy::requestPosters(next,cards,count,slot))ticket=next;
    }
    void showLikes(){
        if(mode==Player)remember();
        stop();mode=Shelf;clear();freePosters();pageOffset=0;tab=Tab::History;
        inFeed=resolving=awaitCover=expandOnReady=accountPolling=refilling=dirty=more=error=waiting=false;
        selected=0;localWait=!hgJournalReady();count=localWait?0:hgLikes(cards,6);drawShelf();
        if(localWait)toast("正在读取本机记录");else if(count)requestMissing(0);
    }
    // A catalogue row and a playable row can have different media cache IDs.
    // The request serial and series ID are checked before accepting the page.
    struct EpisodeTarget {
        uint16_t number=0;
        uint32_t seek=0;
        bool play=false;
        char vid[sizeof(Item::vid)]{};
        bool matches(const Item &ep)const{
            return number==ep.number&&(!*vid||!strcmp(vid,ep.vid));
        }
    } episodeTarget;
    static constexpr const char *protectedHint="本集暂不支持手表播放，进度已保留";
    static constexpr const char *restrictedHint="红果暂未开放本集，进度已保留";
    bool protectedEpisode(int i)const{
        return i>=0&&i<ecount&&episodes[i].availability==Availability::Protected;
    }
    bool fullEpisode(int i)const{
        if(i<0||i>=ecount)return false;
        const auto &ep=episodes[i];
        return ep.playable&&!ep.preview&&ep.origin!=EpisodeOrigin::Catalogue&&
               (ep.availability==Availability::Full||
                (ep.availability==Availability::Unknown&&ep.origin!=EpisodeOrigin::Mobile));
    }
    bool canCheck(int i)const{
        if(i<0||i>=ecount||series.local||protectedEpisode(i)||fullEpisode(i))return false;
        const auto &ep=episodes[i];
        return ep.availability==Availability::Listed||ep.retryable;
    }
    // A second source can offer the full episode behind a website sample.
    // This permits one catalogue lookup, never playback of the sample.
    bool canCheckAdjacent(int i)const{
        return canCheck(i)||(offersChoice(i)&&episodes[i].canCheckFull&&episodes[i].preview);
    }
    bool offersChoice(int i)const{
        if(i<0||i>=ecount||series.local)return false;
        const auto &ep=episodes[i];
        return protectedEpisode(i)||ep.availability==Availability::Restricted||
               (ep.canCheckFull&&ep.playable&&ep.preview);
    }
    static void requireRecheck(Item &ep){
        ep.playable=ep.preview=ep.canCheckFull=false;
        ep.availability=Availability::Retry;ep.retryable=true;
    }
    int episodeIndex(uint16_t number)const{
        for(int i=0;i<ecount;i++)if(episodes[i].number==number)return i;
        return -1;
    }
    // The website can return just the opening episodes when the full
    // catalogue is unavailable. A total is a hint, never a playback grant.
    bool partialCatalogue()const{
        return !series.local&&!epMore&&series.total&&
               (ecount==0||episodes[ecount-1].number<series.total);
    }
    struct EpisodeCounts {int full=0,sample=0,retry=0,listed=0;};
    EpisodeCounts episodeCounts()const{
        EpisodeCounts counts{};
        for(int i=0;i<ecount;i++){
            if(fullEpisode(i))++counts.full;
            else{
                // A sample may remain available while the full episode needs a retry.
                if(episodes[i].playable&&episodes[i].preview)++counts.sample;
                if(episodes[i].retryable)++counts.retry;
                if(episodes[i].availability==Availability::Listed)++counts.listed;
            }
        }
        return counts;
    }
    int playableIndex()const{
        // A sparse page may start at #2 or omit the bookmark. Only an
        // explicit choice from the grid can change episodes or start a sample.
        const int i=episodeIndex(resumeEpisode?resumeEpisode:1);
        return fullEpisode(i)?i:-1;
    }
    void playResume(int i){
        play(i,episodes[i].number==resumeEpisode&&!episodes[i].preview?resumeMs:0);
    }
    void resumeHome(){
        if(count<=0||selected<0||selected>=count){openHome(feedChannel,pageOffset);return;}
        error=waiting=refilling=false;mode=Shelf;homeCards();if(!pixels[selected])requestMissing(selected);
    }
    void homeCards(){
        if(!count){drawHome();return;}
        selected=std::clamp(launchSlot<0?count-1:selected,0,count-1);launchSlot=0;
        prepareSeries(cards[selected],selected);awaitCover=true;coverAt=lv_tick_get();drawHome();
    }
    void resolveFeed(){
        if(selected<0||selected>=count||!series.id[0])return;
        awaitCover=false;resolving=true;inFeed=true;
        Command c{};c.op=Op::Feed;c.tab=Tab::Episodes;c.requestId=resumeEpisode;
        copyTo(c.query,sizeof(c.query),series.id);
        if(!post(c)){resolving=false;drawHome();return;}
        if(status)lv_label_set_text(status,"正在读取剧集");
    }
    void finishFeed(bool matched){
        resolving=false;awaitCover=false;
        const int pick=matched?playableIndex():-1;
        if(expandOnReady){expandOnReady=false;inFeed=false;drawDetail();return;}
        if(pick<0){inFeed=false;drawHome();if(!pixels[selected])requestMissing(selected);return;}
        inFeed=true;backToFeed=false;playResume(pick);
    }
    void moveFeed(int dir){
        if(markPending||!count||keyboard||panel!=NoPanel)return;
        int next=selected+dir;
        if(next<0&&!pageOffset){toast("已经是第一部");return;}
        if(next>=count&&!more){toast("已到最后一部");return;}
        if(mode==Player)remember();
        stop();awaitCover=resolving=error=expandOnReady=backToFeed=false;
        if(next<0||next>=count){
            openHome(feedChannel,dir>0?pageOffset+count:std::max(0,pageOffset-6));
            launchSlot=dir<0?-1:0;return;
        }
        selected=next;mode=Shelf;homeCards();
        if(!pixels[selected])requestMissing(selected);
    }
    void fillPreview(lv_obj_t *p,int i,int height){
        if(i<0||i>=count)return;
        auto *bg=box(p,0,0,W,height,0x443636);
        gradient(bg,i%2?0x201d30:0x1a202a);
        int h=std::min(height-18,205),w=h*128/168;
        auto *cover=box(bg,(W-w)/2,7,w,h,Night,10);
        skeleton(cover,i,w,h);
        if(mode==Shelf&&i==selected)poster[i]=cover;
        drawPoster(cover,i);
    }
    void drawHome(){
        mode=Shelf;clear();lv_obj_set_style_bg_color(root,lv_color_hex(Night),0);
        topNav();navigation();
        list=stack=box(root,0,44,W,330,Night);
        if(!count||error){
            auto *logoBox=box(list,208,66,64,64,0x38261c,20);
            auto *im=lv_image_create(logoBox);lv_image_set_src(im,logo());lv_obj_center(im);
            status=label(list,error?failure:waiting?"正在加载推荐":"这个频道暂时没有短剧",18,153,444,Light,&hosino_chat_font_16,true);
            if(waiting)busyDot=box(list,211,193,15,4,Red,2);
            else key(list,155,205,170,44,RetryFeed,"刷新推荐",Red,Paper,22);
            return;
        }
        fillPreview(stack,selected,224);
        const bool busy=resolving||awaitCover||waiting;
        auto *tag=box(stack,12,174,151,36,0x171618,14);lv_obj_set_style_bg_opa(tag,202,0);
        const auto counts=episodeCounts();
        const char *hint=busy?"正在加载短剧":counts.full?"请选择分集":counts.retry||counts.listed?"正片待确认":
                         counts.sample?"本组仅可试看":(epMore||epOffset)?"请选择分集":"暂无可播片源";
        status=label(tag,hint,0,0,148,Paper,&hosino_font_16,true);
        lv_obj_center(status);
        if(busy)busyDot=box(stack,211,219,15,3,Red,2);
        label(stack,series.title,15,230,438,Paper,&hosino_chat_font_16);
        label(stack,*series.author?series.author:"红果短剧",15,257,367,Light,&hosino_chat_font_16);
        auto *b=glass(stack,13,284,454,42,StartShow,0x2c2d31,255);
        icon(b,bili_glyph_film,Paper,13,8);
        char line[72];snprintf(line,sizeof(line),series.total?"查看选集   ·   全 %u 集":"查看选集",unsigned(series.total));
        label(b,line,49,10,340,Paper,&hosino_font_16);icon(b,dy_icon_chevron,Paper,412,7);
        if(!busy){
            auto *btn=glass(stack,404,227,64,53,Like);
            heartIcon=icon(btn,dy_icon_heart,Paper,17,11);syncHeart();
        }
    }
    void syncHeart(){
        if(heartIcon)lv_obj_set_style_image_recolor(heartIcon,lv_color_hex(hgLiked(series.id)?0xff4c5a:Paper),0);
        if(saveIcon)lv_obj_set_style_image_recolor(saveIcon,lv_color_hex(series.saved?0xffb331:Paper),0);
        if(saveText)lv_label_set_text(saveText,series.saved?"已追剧":"追剧");
    }
    void actionRail(lv_obj_t *p){
        const int ids[]={Follow,Notes,Like,Episodes};
        const lv_image_dsc_t *icons[]={&dy_icon_star,&dy_icon_comment,&dy_icon_heart,&dy_icon_queue};
        const char *names[]={"追剧","随手记","喜欢","选集"};
        for(int i=0;i<4;i++){
            auto *k=glass(p,413,(inFeed?0:11)+i*(inFeed?56:62),64,inFeed?56:61,ids[i],0x101114,84);
            auto *g=icon(k,*icons[i],Paper,18,3);
            auto *t=label(k,names[i],0,33,64,Paper,&hosino_font_14,true);
            if(i==0){saveIcon=g;saveText=t;}
            if(i==2)heartIcon=g;
        }
        syncHeart();
    }
    bool isPortrait()const{return pictureW>0&&pictureH*10>=pictureW*14;}
    void portraitChrome(){
        const auto &ep=episodes[current];int h=inFeed?330:H;
        int left=inFeed?135:113;
        int top=inFeed?17:62;
        auto *tag=box(controls,12,top,left-20,30,0x3e2b21,9);
        lv_obj_center(label(tag,ep.preview?"官方试看":series.local?"本地片库":"红果短剧",0,0,left-22,0xffb174,&hosino_font_14,true));
        auto *title=glass(controls,8,top+40,left-12,112,ReadIntro);
        auto *t=label(title,series.title,6,0,left-24,Paper,&hosino_chat_font_16);
        lv_obj_set_height(t,99);lv_obj_set_style_text_line_space(t,5,0);
        char num[54];snprintf(num,sizeof(num),"第 %u 集",unsigned(ep.number));
        label(controls,num,14,h-129,left-15,0xff974e,&hosino_font_16);
        timerText=label(controls,"",0,h-97,left,Light,&lv_font_montserrat_12,true);
        auto *entry=glass(controls,10,h-63,left-17,45,inFeed?StartShow:Episodes,0x333337,255);
        lv_obj_center(label(entry,inFeed?"进入剧集":"选集",0,0,left-18,Paper,&hosino_font_16,true));
        trackWidth=left-22;auto *track=box(controls,12,h-74,trackWidth,3,0x43434c,2);
        bar=box(track,0,0,1,3,Red,2);
        shelfSymbol(glass(controls,393,h-68,65,47,Options),dy_icon_more,Paper,28);
        lastDraw=~0u;layoutVideo();if(pauseMark)lv_obj_move_foreground(pauseMark);
    }
    void refreshChrome(){
        if(!stack||!picture)return;
        if(controls)lv_obj_delete(controls);
        if(navLayer)lv_obj_delete(navLayer);
        if(headNav)lv_obj_delete(headNav);
        headNav=navLayer=saveText=saveIcon=heartIcon=nullptr;
        const int y=inFeed?44:0,h=inFeed?330:H,ph=inFeed?224:270;
        lv_obj_set_pos(stack,0,y);lv_obj_set_size(stack,W,h);
        controls=box(stack,0,0,W,h,Night);lv_obj_set_style_bg_opa(controls,LV_OPA_TRANSP,0);
        if(inFeed){topNav();navigation();}
        else shelfSymbol(glass(controls,9,6,46,46,Return,Night,116),dy_icon_back,Paper,24);
        actionRail(controls);
        if(isPortrait()){portraitChrome();return;}
        const auto &ep=episodes[current];
        char chip[64];
        if(ep.preview)copyTo(chip,sizeof(chip),"官方试看");
        else if(series.local)copyTo(chip,sizeof(chip),"本地片库");
        else if(*series.likes)snprintf(chip,sizeof(chip),"%s热度",series.likes);
        else copyTo(chip,sizeof(chip),"剧集简介");
        auto *badge=glass(controls,13,ph-43,136,34,ReadIntro,Night,171);
        lv_obj_center(label(badge,chip,0,0,132,Paper,&hosino_chat_font_16,true));
        auto *title=glass(controls,10,ph+1,397,32,ReadIntro);
        label(title,series.title,4,4,388,Paper,&hosino_font_18);
        char desc[166];snprintf(desc,sizeof(desc),"第 %u 集   ·   %s",unsigned(ep.number),*series.author?series.author:"红果短剧");
        label(controls,desc,15,ph+35,281,Light,&hosino_chat_font_16);
        shelfSymbol(glass(controls,419,ph+18,54,41,Options),dy_icon_more,Paper,26);
        timerText=label(controls,"",285,ph+37,135,Light,&lv_font_montserrat_14,true);
        const int by=inFeed?285:363;
        auto *entry=glass(controls,13,by,454,inFeed?41:51,inFeed?StartShow:Episodes,0x292a2d,255);
        icon(entry,bili_glyph_play,Paper,12,inFeed?8:13);
        char line[82];snprintf(line,sizeof(line),"%s   ·   全 %u 集",inFeed?"进入剧集":"选集",unsigned(series.total));
        if(!series.total)copyTo(line,sizeof(line),inFeed?"进入剧集":"选集");
        label(entry,line,48,inFeed?9:14,319,Paper,&hosino_font_16);
        icon(entry,inFeed?dy_icon_chevron:dy_icon_up,Paper,410,inFeed?6:11);
        trackWidth=452;
        auto *track=box(controls,14,inFeed?324:348,trackWidth,inFeed?2:4,0x505154,2);
        bar=box(track,0,0,1,inFeed?2:4,Red,2);
        lastDraw=~0u;layoutVideo();
        if(pauseMark)lv_obj_move_foreground(pauseMark);
    }
    void layoutVideo(){
        if(!picture||!canvas)return;
        const bool surface=panel!=NoPanel;
        int ph=surface?std::max(1,H-panelHeight):clean?H:isPortrait()?(inFeed?330:H):inFeed?224:270;
        lv_obj_set_pos(stack,0,(inFeed&&!surface&&!clean)?44:0);
        lv_obj_set_height(stack,inFeed&&!surface&&!clean?330:H);
        lv_obj_set_size(picture,W,ph);
        if(pauseMark)lv_obj_set_pos(pauseMark,209,(ph-62)/2);
        if(!first||!pictureW||!pictureH)return;
        int scale=std::min(256,std::min(W*256/pictureW,ph*256/pictureH));
        lv_image_set_pivot(canvas,pictureW/2,pictureH/2);
        lv_image_set_scale(canvas,std::max(1,scale));
        lv_obj_center(canvas);lv_obj_invalidate(canvas);
    }
    void drawPlayer(){
        mode=Player;clear();feedEnded=false;headNav=nullptr;
        stack=box(root,0,0,W,H,Night);
        picture=box(stack,0,0,W,inFeed?224:270,0x0c0c0e);
        if(selected>=0&&selected<count&&pixels[selected]){
            loadingCover=box(picture,0,0,W,225,Night);fillPreview(loadingCover,selected,222);
        }
        canvas=lv_canvas_create(picture);
        lv_obj_remove_flag(canvas,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_SCROLLABLE);show(canvas,false);
        refreshChrome();
        pauseMark=box(stack,209,(inFeed?81:104),62,62,0x211c20,31);lv_obj_set_style_bg_opa(pauseMark,170,0);
        lv_obj_center(icon(pauseMark,bili_glyph_play,Paper,0,0));show(pauseMark,false);
        status=label(stack,episodes[current].preview?"正在加载试看":"正在准备播放",94,inFeed?91:115,292,Paper,&hosino_font_16,true);
        busyDot=box(stack,211,inFeed?136:155,15,3,Red,2);
    }
    void setClean(bool enabled){
        if(mode!=Player)return;
        clean=enabled;show(controls,!enabled);show(navLayer,!enabled);show(headNav,!enabled);
        layoutVideo();
    }
    bool feedAction(int action){
        if(action>=Channel&&action<Channel+5){openHome(action-Channel);return true;}
        if(action>=QualityPick&&action<QualityPick+3){
            auto next=static_cast<Profile>(action-QualityPick);
            if(next==profile)return true;
            profile=next;closePanel();
            if(mode==Player&&!feedEnded){bool hold=paused;play(current,position);restored=hold;}
            return true;
        }
        if(action>=NotePick&&action<NotePick+12){seekNote(action-NotePick);return true;}
        if(action>=NoteRemove&&action<NoteRemove+12){removeNote=action-NoteRemove;paintPanel();return true;}
        switch(action){
        case Blank:return true;
        case PanelSize:resizePanel(!compactPanel);return true;
        case PanelClose:closePanel();return true;
        case Options:openPanel(OptionsPanel,true);return true;
        case GoFeed:openHome(feedChannel);return true;
        case GoMine:openHub(MineHub);return true;
        case RetryFeed:openHome(feedChannel,pageOffset);return true;
        case StartShow:
            if(mode==Player){inFeed=false;backToFeed=true;refreshChrome();if(feedEnded)act(Episodes);}
            else if(resolving||awaitCover)expandOnReady=true;
            else if(!error&&count){inFeed=false;drawDetail();}
            return true;
        case Like:
            if(!hgJournalReady()){toast("本机记录正在读取");return true;}
            if(!hgToggleLike(series)){toast("本机喜欢最多六部，请先移除一部");return true;}
            syncHeart();toast(hgLiked(series.id)?"已加入本机喜欢":"已取消喜欢");
            if(heartIcon)popHeart();
            return true;
        case Notes:openPanel(NotesPanel,true);return true;
        case Clean:closePanel();setClean(true);toast("轻点画面退出清屏");return true;
        case AutoNext:autoNext=!autoNext;paintPanel();return true;
        case WriteNote:writeNote();return true;
        case CancelDelete:removeNote=-1;paintPanel();return true;
        case ConfirmDelete:
            if(removeNote>=0&&removeNote<notesCount&&!hgRemoveNote(notes[removeNote]))toast("删除失败，请稍后重试");
            removeNote=-1;paintPanel();return true;
        default:return false;
        }
    }
    void popHeart(){
        lv_anim_t a;lv_anim_init(&a);lv_anim_set_var(&a,heartIcon);
        lv_anim_set_values(&a,320,256);lv_anim_set_duration(&a,155);
        lv_anim_set_exec_cb(&a,[](void *o,int32_t s){lv_image_set_scale(static_cast<lv_obj_t *>(o),s);});
        lv_anim_set_path_cb(&a,lv_anim_path_ease_out);lv_anim_start(&a);
    }
