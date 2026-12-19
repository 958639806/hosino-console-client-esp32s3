// SPDX-License-Identifier: Apache-2.0
// Shared by the stand-alone detail page and the player's two-height sheet.
// A row offset in the catalogue is not necessarily an episode number.
    enum EpisodeTool {
        EpAbout=300, EpChoose, EpSeasons, EpSearch, EpLocate, EpOlder, EpNewer,
        EpRelated=310, EpFirst=320, EpCheckFull, EpSample, EpVerify, EpBody=399
    };
    int episodeTab=1,episodeStep=Page,episodeHeight=0;
    bool episodeCompact=false;
    int choiceRow=-1;
    bool resumeChoice=false;
    lv_obj_t *episodeHost{},*episodeBody{},*episodeStar{};

    void resetEpisodePanel(){
        episodeHost=episodeBody=episodeStar=followBtn=followText=nullptr;
        episodeHeight=0;episodeCompact=false;
    }
    // Only a deliberate tap on the positive action can issue this lookup.
    // Returning to a paused player or closing the dialog sends no command.
    void dismissEpisodeChoice(bool restore){
        if(choiceRow<0)return;
        choiceRow=-1;
        if(pop){lv_obj_delete(pop);pop=nullptr;}
        if(restore&&resumeChoice&&mode==Player)dy::pause(false);
        resumeChoice=false;
    }
    void showEpisodeChoice(int i){
        if(pop||!offersChoice(i))return;
        choiceRow=i;
        const auto &ep=episodes[i];
        resumeChoice=mode==Player&&!paused&&!feedEnded&&(playing||waiting);
        if(resumeChoice)dy::pause(true);
        show(note,false);
        pop=key(root,0,0,W,H,Return,"",0x15141c,Ink,0);
        lv_obj_set_style_bg_opa(pop,134,0);
        auto *panel=box(pop,26,102,428,228,Paper,22);
        auto *heading=label(panel,"",23,22,345,Ink,&hosino_font_20);
        lv_label_set_text_fmt(heading,"第%u集",unsigned(ep.number));
        lv_obj_center(icon(key(panel,368,8,50,48,Return),dy_icon_close,Gray,0,0));
        const bool sample=ep.playable&&ep.preview;
        const char *title=sample?"本集提供试看":protectedEpisode(i)?"手表暂时无法播放本集":"红果暂未开放本集";
        label(panel,title,23,66,384,Ink,&hosino_font_18);
        const char *help=sample?"仅播放试看不会改变正片进度。":
                                "可在手表上重试这一集，原有进度会保留。";
        label(panel,help,23,101,384,Gray,&hosino_chat_font_16);
        key(panel,20,151,177,53,sample?int(EpSample):int(Return),sample?"播放试看":"返回选集",Fog,Ink,24);
        key(panel,207,151,201,53,EpCheckFull,sample?"核对正片":"重试本集",Red,Paper,24);
    }
    void chooseEpisodeAction(int action){
        const int i=choiceRow;
        if(!pop||!offersChoice(i))return;
        const auto &ep=episodes[i];
        if(action==EpSample&&(!ep.playable||!ep.preview))return;
        dismissEpisodeChoice(false);
        if(inFeed){backToFeed=true;inFeed=false;}
        if(action==EpSample)play(i);
        else if(pendingEpisode()&&episodeTarget.number==ep.number)checkOnWatch();
        else lookupEpisode(ep.number,ep.number==resumeEpisode?resumeMs:0,&ep);
    }
    void followState(){
        if(!followBtn||!followText)return;
        const auto fg=series.saved?Red:Paper;
        lv_obj_set_style_bg_color(followBtn,lv_color_hex(series.saved?Tint:Red),0);
        lv_label_set_text(followText,markPending?"请稍候":series.saved?"已追剧":"收藏追剧");
        lv_obj_set_style_text_color(followText,lv_color_hex(fg),0);
        if(episodeStar){
            lv_image_set_src(episodeStar,series.saved?&dy_icon_check:&dy_icon_star_outline);
            lv_obj_set_style_image_recolor(episodeStar,lv_color_hex(fg),0);
        }
    }
    // A thumbnail borrows the source pixels, never the shelf's async slots.
    // Resume cards can be outside the current list and have no local cover.
    void episodeThumb(lv_obj_t *p,int slot,int x,int y){
        auto *frame=box(p,x,y,48,63,Tint,8);
        lv_obj_set_style_clip_corner(frame,true,0);
        if(slot>=0&&slot<count&&slot<6&&pixels[slot]){
            auto *img=lv_canvas_create(frame);
            lv_obj_remove_flag(img,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_SCROLLABLE);
            lv_canvas_set_buffer(img,pixels[slot],128,168,LV_COLOR_FORMAT_RGB565);
            lv_image_set_pivot(img,0,0);lv_image_set_scale(img,96);lv_obj_set_pos(img,0,0);
        }else{
            gradient(frame,0xffcda3);lv_obj_center(icon(frame,bili_glyph_film,Red,0,0));
        }
    }
    void episodeHeader(lv_obj_t *p){
        const bool sheet=mode==Player;
        const bool online=!series.local;
        if(sheet)box(p,219,6,42,4,0xdcdce0,2);
        int slot=selected>=0&&selected<count&&selected<6&&!strcmp(cards[selected].id,series.id)?selected:-1;
        episodeThumb(p,slot,16,16);
        auto *title=label(p,series.title,75,21,291,Ink,&hosino_font_18);
        lv_label_set_long_mode(title,LV_LABEL_LONG_DOT);
        char line[166]{},total[32]{};
        if(series.total)snprintf(total,sizeof(total),"全%u集",unsigned(series.total));
        else copyTo(total,sizeof(total),online?"红果短剧":"本地片库");
        if(sheet||(!waiting&&!error)){
            const auto counts=episodeCounts();
            if(partialCatalogue()&&ecount&&epOffset==0&&episodes[ecount-1].number==ecount)
                snprintf(line,sizeof(line),"%s · 当前仅列出前%d集",total,ecount);
            else if(partialCatalogue())
                snprintf(line,sizeof(line),"%s · 选集目录暂不完整",total);
            else if(mobileCount>0&&mobileCount==series.total&&counts.listed)
                snprintf(line,sizeof(line),"%s · 点选集号核对正片",total);
            else if(mobileCount>=0)
                snprintf(line,sizeof(line),"%s · 红果目录%d · 本组正片%d",total,mobileCount,counts.full);
            else snprintf(line,sizeof(line),"%s · 本组正片%d  试看%d  可重试%d",total,counts.full,counts.sample,counts.retry);
            label(p,line,75,51,289,Gray,&hosino_font_14);
            if(sheet&&current>=0&&current<ecount){
                snprintf(line,sizeof(line),"第%u集%s",unsigned(episodes[current].number),episodes[current].preview?"试看":"");
                label(p,line,208,94,94,Red,&hosino_font_14,true);
            }else if(!sheet&&pendingEpisode()){
                if(episodeTarget.seek){
                    char mark[18];duration(mark,sizeof(mark),episodeTarget.seek);
                    snprintf(line,sizeof(line),"保留进度 %s",mark);
                }else snprintf(line,sizeof(line),"第%u集待重试",unsigned(episodeTarget.number));
                label(p,line,209,94,143,Red,&hosino_font_14,true);
            }else if(!sheet&&resumeEpisode){
                snprintf(line,sizeof(line),"看到第%u集",unsigned(resumeEpisode));
                label(p,line,210,94,146,Gray,&hosino_font_14,true);
            }
        }else label(p,total,75,51,289,Gray,&hosino_chat_font_16);
        if(sheet||online){
            auto *ctrl=key(p,368,20,44,49,sheet?PanelSize:AccountHome);
            lv_obj_center(icon(ctrl,sheet?(episodeCompact?bili_glyph_expand:dy_icon_down):bili_glyph_person,Ink,0,0));
            if(!sheet&&logged())box(ctrl,31,10,7,7,0x19ad79,4);
        }
        auto *close=key(p,418,20,48,49,sheet?PanelClose:Return);
        lv_obj_center(icon(close,sheet?dy_icon_close:dy_icon_down,Ink,0,0));
    }
    void episodeFooter(lv_obj_t *p){
        const int y=episodeHeight-62;
        box(p,0,y,W,1,0xf0eff1);
        if(mode!=Player){
            const int pick=episodeIndex(resumeEpisode?resumeEpisode:1);
            char text[64]{};
            const bool canPlay=fullEpisode(pick);
            const bool check=canCheck(pick)&&episodes[pick].availability==Availability::Listed;
            const bool web=!series.local;
            if(pendingEpisode())snprintf(text,sizeof(text),"重试第%u集",unsigned(episodeTarget.number));
            else if(check)snprintf(text,sizeof(text),"核对第%u集正片",unsigned(episodes[pick].number));
            else if(!canPlay)copyTo(text,sizeof(text),web?"刷新选集":ecount?"请点击分集播放":"暂无可播分集");
            else{
                const Item &r=episodes[pick];
                snprintf(text,sizeof(text),resumeEpisode==r.number&&resumeMs?
                         "继续看第%u集":"播放第%u集",unsigned(r.number));
            }
            auto *playKey=key(p,15,y+7,252,45,pendingEpisode()?int(EpVerify):canPlay||check?int(MainPlay):
                               (web?int(Retry):int(EpBody)),text,canPlay||web?Red:Fog,canPlay||web?Paper:Gray,22);
            if(!canPlay&&!web)lv_obj_remove_flag(playKey,LV_OBJ_FLAG_CLICKABLE);
        }
        const int width=mode==Player?238:188;
        followBtn=key(p,mode==Player?(W-width)/2:277,y+7,width,45,Follow,"",Red,Paper,22);
        episodeStar=icon(followBtn,dy_icon_star_outline,Paper,0,0);
        lv_image_set_scale(episodeStar,188);lv_obj_align(episodeStar,LV_ALIGN_CENTER,-38,0);
        followText=label(followBtn,"",0,0,92,Paper,&hosino_font_16,true);
        lv_obj_align(followText,LV_ALIGN_CENTER,12,0);followState();
    }
    // Strip a season suffix, not an arbitrary number inside a title. Keep a
    // valid UTF-8 prefix within the bridge's 48-character query limit.
    static void seasonTerm(char *dst,size_t capacity,const char *title){
        const char *cut=title+strlen(title);
        const char *last=nullptr;
        for(const char *q=strstr(title,"第");q;q=strstr(q+3,"第"))last=q;
        if(last&&last!=title&&cut-last>=7&&cut-last<=22&&
           (!strcmp(cut-3,"季")||!strcmp(cut-3,"部")||!strcmp(cut-3,"篇")))cut=last;
        else{
            const char *n=cut;
            while(n>title&&n[-1]>='0'&&n[-1]<='9')--n;
            if(n-title>=6&&cut-n<=2)cut=n;
        }
        while(cut>title&&(cut[-1]==' '||cut[-1]=='-'||cut[-1]==':'))--cut;
        if(cut==title)cut=title+strlen(title);
        size_t len=0;
        for(int chars=0;title+len<cut&&chars<48;chars++){
            unsigned c=static_cast<unsigned char>(title[len]);
            size_t step=c<128?1:c<224?2:c<240?3:4;
            if(len+step>=capacity||step>size_t(cut-title)-len)break;
            len+=step;
        }
        memcpy(dst,title,len);dst[len]=0;
    }
    void seasonList(lv_obj_t *p){
        char term[104],other[104];seasonTerm(term,sizeof(term),series.title);
        int y=1;
        for(int i=0;i<count&&i<6;i++){
            if(!*cards[i].id||!strcmp(cards[i].id,series.id))continue;
            seasonTerm(other,sizeof(other),cards[i].title);
            if(!*term||strcmp(term,other))continue;
            auto *r=key(p,15,y,450,78,EpRelated+i,"",Fog,Ink,14);
            episodeThumb(r,i,9,7);
            label(r,cards[i].title,68,12,292,Ink,&hosino_chat_font_16);
            char secondary[68];
            if(cards[i].total)snprintf(secondary,sizeof(secondary),"同名作品  ·  全%u集",unsigned(cards[i].total));
            else copyTo(secondary,sizeof(secondary),"同名作品");
            label(r,secondary,68,43,278,Gray,&hosino_font_14);
            auto *pill=box(r,366,19,74,40,Paper,20);
            lv_obj_center(label(pill,"查看",0,0,66,Red,&hosino_font_16,true));
            y+=86;
        }
        if(*term){
            auto *lookup=key(p,15,y,450,50,EpSearch,"",Tint,Red,16);
            icon(lookup,bili_glyph_search,Red,13,12);
            label(lookup,"搜索同名剧",48,13,92,Red,&hosino_font_16);
            label(lookup,term,143,13,282,Ink,&hosino_chat_font_16);
            if(y==1)label(p,"在剧场查找其他季和同名作品",20,65,440,Gray,&hosino_font_14,true);
        }else if(y==1)label(p,"暂无关联剧集",0,24,W,Gray,&hosino_font_16,true);
    }
    void episodeIntro(lv_obj_t *p){
        const bool web=!series.local;
        auto *tag=box(p,15,4,86,29,Tint,8);
        const char *source=!web?"本地片库":catalogue==Catalogue::Merged?"合并目录":
                           catalogue==Catalogue::Mobile?"红果目录":catalogue==Catalogue::Web?"官网目录":"红果短剧";
        lv_obj_center(label(tag,source,0,0,82,Red,&hosino_font_14,true));
        int y=43;
        if(web&&mobileCount>=0){
            auto *info=label(p,"",112,8,350,Gray,&hosino_font_14);
            if(webCount>=0)lv_label_set_text_fmt(info,"红果目录 %d 集  ·  官网列出 %d 集",mobileCount,webCount);
            else lv_label_set_text_fmt(info,"红果目录 %d 集  ·  点待查集号核对正片",mobileCount);
            const auto counts=episodeCounts();
            auto *summary=label(p,"",18,y,444,Gray,&hosino_font_14);
            lv_label_set_text_fmt(summary,"本组正片%d  试看%d  待查%d  可重试%d",counts.full,counts.sample,counts.listed,counts.retry);
            y+=27;
        }else if(web&&webCount>=0){
            auto *webInfo=label(p,"",112,8,350,Gray,&hosino_font_14);
            lv_label_set_text_fmt(webInfo,"官网列出 %d 集，手表可播情况见选集",webCount);
        }else if(web){
            label(p,logged()?"官网已登录":"可在账号页检查登录状态",112,8,342,Gray,&hosino_font_14);
        }
        if(*series.author){label(p,series.author,18,y,444,Gray,&hosino_chat_font_16);y+=28;}
        auto *body=label(p,*intro?intro:"暂无剧情简介",18,y,444,Ink,&hosino_chat_font_16);
        lv_label_set_long_mode(body,LV_LABEL_LONG_WRAP);
        lv_obj_set_height(body,LV_SIZE_CONTENT);lv_obj_set_style_text_line_space(body,5,0);
    }
    void episodeGrid(lv_obj_t *p){
        const bool web=!series.local;
        if(!ecount){
            label(p,"暂无手表可播分集",12,8,456,Gray,&hosino_font_16,true);
            if(web)label(p,"可以刷新选集，或尝试其他短剧",20,48,440,Gray,&hosino_font_16,true);
            return;
        }
        const int start=episodes[0].number,end=episodes[ecount-1].number;
        const bool dense=start==epOffset+1&&end==epOffset+ecount;
        char range[36];
        if(start==end)snprintf(range,sizeof(range),"第%d集",start);
        else snprintf(range,sizeof(range),"%d - %d",start,end);
        // The catalogue may be sparse or limited to public previews, even
        // if the complete series advertises hundreds of episodes.
        int x=15;
        if(epOffset>episodeStep){
            key(p,x,1,72,35,EpFirst,"首组",Fog,Gray,10,&hosino_font_14);x+=78;
        }
        if(epOffset){
            key(p,x,1,86,35,EpOlder,"上一组",Fog,Gray,10,&hosino_font_14);x+=92;
        }
        const int chipWidth=std::max(start,end)>999?118:100;
        auto *chip=box(p,x,1,chipWidth,35,Tint,10);
        lv_obj_center(label(chip,range,0,0,chipWidth-4,Red,start==end?&hosino_font_14:&lv_font_montserrat_14,true));
        x+=chipWidth+6;
        if(epMore){
            key(p,x,1,86,35,EpNewer,"下一组",Fog,Gray,10,&hosino_font_14);x+=92;
        }
        const int seen=mode==Player&&current>=0&&current<ecount?int(episodes[current].number):
                       pendingEpisode()?int(episodeTarget.number):int(resumeEpisode);
        int selectedRow=-1;
        for(int i=0;i<ecount;i++){
            if(episodes[i].number==seen)selectedRow=i;
        }
        if(seen&&selectedRow<0&&x<=383)
            key(p,x,1,80,35,EpLocate,"定位",Tint,Red,10,&hosino_font_14);
        else if(web&&!epMore&&series.total>end&&x<=295){
            auto *hint=label(p,"",x+5,8,460-x,Gray,&hosino_font_14);
            lv_label_set_text_fmt(hint,"当前列至第%d集",end);
        }
        else if(x<278){
            label(p,episodeCounts().listed?"点待查集号核对正片":!dense?"按集号排列":episodeCompact?"上拉展开选集":"点击集数播放",
                  x+5,8,196,Gray,&hosino_font_14);
        }
        int firstRow=0;
        if(episodeCompact&&selectedRow>=6)firstRow=(selectedRow/6)*6;
        for(int i=firstRow;i<ecount;i++){
            const auto &r=episodes[i];
            int y=43+((i-firstRow)/6)*40;
            if(episodeCompact&&y>=episodeHeight-189)break;
            const bool on=i==selectedRow;
            const bool listed=r.availability==Availability::Listed;
            const char *kind=protectedEpisode(i)?"受限":fullEpisode(i)?"正片":r.playable?"试看":listed?"待查":
                             r.retryable?"重试":r.availability==Availability::Restricted?"受限":r.web?"网页":"暂无";
            char title[36];snprintf(title,sizeof(title),"%u%s%s",unsigned(r.number),r.number>=1000?"":" ",kind);
            auto *cell=key(p,15+i%6*76,y,70,35,Episode+i,title,on?Tint:Fog,
                           on?Red:r.playable?Ink:listed?0xa34b12:Gray,9,&hosino_font_14);
            if(on)box(cell,24,31,22,2,Red,1);
        }
    }
    void episodePanel(lv_obj_t *parent,int height,bool compact){
        resetEpisodePanel();episodeCompact=compact;episodeHeight=height;
        episodeHost=box(parent,0,0,W,height,Paper);
        lv_obj_set_style_bg_opa(episodeHost,LV_OPA_TRANSP,0);
        episodeHeader(episodeHost);
        if(mode==Detail&&(waiting||error)){
            if(error)failureBox(episodeHost);
            else{
                status=label(episodeHost,"正在加载选集",15,185,450,Gray,&hosino_font_16,true);
                const auto number=episodeTarget.number;
                if(number&&episodeRechecked)lv_label_set_text_fmt(status,"正在核对第%u集正片",unsigned(number));
                busyDot=box(episodeHost,211,224,15,3,Red,2);
            }
            return;
        }
        if(epMore&&ecount>0)episodeStep=std::min(ecount,Page);
        else if(epOffset==0)episodeStep=Page;
        static const char *const names[]={"简介","选集","系列剧"};
        episodeTab=std::clamp(episodeTab,0,2);
        for(int i=0;i<3;i++){
            bool on=i==episodeTab;
            int w=i==2?82:58;
            auto *tabKey=key(episodeHost,6+59*i,82,w,42,EpAbout+i,names[i],Paper,on?Ink:Gray,10,
                             on?&hosino_font_18:&hosino_font_16);
            if(on)box(tabKey,(w-20)/2,38,20,3,Red,2);
        }
        if(!series.local){
            if(mode==Player){
                auto *account=key(episodeHost,303,82,50,42,AccountHome);
                lv_obj_center(icon(account,bili_glyph_person,logged()?0x16a776:Gray,0,0));
            }
            const char *title=mode==Player||pendingEpisode()?"核对本集":"刷新选集";
            auto *verify=key(episodeHost,355,82,114,42,EpVerify,"",Tint,Red,20);
            auto *refresh=icon(verify,dy_icon_refresh,Red,0,0);
            lv_image_set_scale(refresh,168);lv_obj_align(refresh,LV_ALIGN_LEFT_MID,5,0);
            auto *text=label(verify,title,0,0,74,Red,&hosino_font_16,true);
            lv_obj_align(text,LV_ALIGN_RIGHT_MID,-8,0);
        }
        episodeBody=key(episodeHost,0,127,W,height-189,EpBody,"",Paper,Ink,0);
        lv_obj_set_style_bg_color(episodeBody,lv_color_hex(Paper),LV_STATE_PRESSED);
        if(!compact){
            lv_obj_add_flag(episodeBody,LV_OBJ_FLAG_SCROLLABLE);
            lv_obj_remove_flag(episodeBody,LV_OBJ_FLAG_SCROLL_ELASTIC);
            lv_obj_set_scroll_dir(episodeBody,LV_DIR_VER);
            lv_obj_set_scrollbar_mode(episodeBody,LV_SCROLLBAR_MODE_OFF);
        }
        if(episodeTab==0)episodeIntro(episodeBody);
        else if(episodeTab==1)episodeGrid(episodeBody);
        else seasonList(episodeBody);
        episodeFooter(episodeHost);
    }
    void drawDetail(){
        mode=Detail;clear();episodePanel(root,H,false);
    }
    void swipeEpisodes(int dir){
        if(!episodeHost||!episodeBody||!dir)return;
        const int target=std::clamp(episodeTab+dir,0,2);
        if(target==episodeTab)return;
        auto *parent=lv_obj_get_parent(episodeHost);
        const bool compact=episodeCompact;
        const int height=episodeHeight,from=episodeTab;
        episodeTab=target;
        lv_obj_delete(episodeHost);
        episodePanel(parent,height,compact);
        if(!episodeBody)return;
        lv_anim_t a;lv_anim_init(&a);lv_anim_set_var(&a,episodeBody);
        lv_anim_set_exec_cb(&a,[](void *obj,int32_t x){
            lv_obj_set_style_translate_x(static_cast<lv_obj_t *>(obj),x,0);
        });
        lv_anim_set_values(&a,target>from?72:-72,0);
        lv_anim_set_duration(&a,144);lv_anim_set_path_cb(&a,lv_anim_path_ease_out);
        lv_anim_start(&a);
    }
    bool episodeAction(int action){
        if(action<300||action>=400)return false;
        if(action==EpCheckFull||action==EpSample){chooseEpisodeAction(action);return true;}
        if(!episodeHost||!episodeBody||action==EpBody)return true;
        if(action==EpVerify)checkOnWatch();
        else if(action>=EpAbout&&action<=EpSeasons)swipeEpisodes(action-EpAbout-episodeTab);
        else if(action==EpSearch){
            char term[104];seasonTerm(term,sizeof(term),series.title);
            if(*term)episodeSearch(term);
        }else if(action>=EpRelated&&action<EpRelated+6){
            int i=action-EpRelated;
            if(i<count&&strcmp(cards[i].id,series.id))switchSeries(i);
        }else if(action==EpFirst)detail(0);
        else if(action==EpOlder&&epOffset)detail(std::max(0,epOffset-episodeStep));
        else if(action==EpNewer&&epMore&&ecount)detail(epOffset+ecount);
        else if(action==EpLocate&&resumeEpisode)detail(0,-1,true);
        return true;
    }
