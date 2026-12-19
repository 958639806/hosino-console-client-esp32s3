// SPDX-License-Identifier: Apache-2.0
// The sheet is composited above the existing canvas. Expanding a sheet
// never starts another stream, and no frame is retained by a child widget.
    int foldedHeight()const{return panel==SelectPanel?298:panel==NotesPanel?256:309;}
    void panelHeading(const char *name,bool resize){
        box(pane,219,7,42,4,0xd7d7da,2);
        label(pane,name,65,22,350,Ink,&hosino_font_18,true);
        shelfSymbol(key(pane,11,11,52,46,PanelClose),dy_icon_down,Ink,21);
        if(resize)shelfSymbol(key(pane,417,11,49,46,PanelSize),compactPanel?bili_glyph_expand:dy_icon_down,Ink,22);
    }
    void drawSettings(){
        panelHeading("播放设置",false);
        icon(pane,dy_icon_sliders,Ink,19,62);
        label(pane,"画质选择",56,65,178,Ink,&hosino_font_16);
        int order[]={1,0,2};
        for(int i=0;i<3;++i){
            int n=order[i];bool on=n==int(profile);
            key(pane,16+151*i,100,143,42,QualityPick+n,quality[n],on?Tint:Fog,on?0xda5d13:Gray,12);
        }
        auto *autoplay=key(pane,10,149,460,53,AutoNext);
        icon(autoplay,dy_icon_repeat,Ink,11,12);label(autoplay,"自动连播下一集",52,15,305,Ink);
        auto *sw=box(autoplay,387,12,53,29,autoNext?Red:0xceced2,15);
        box(sw,autoNext?27:3,3,23,23,Paper,12);
        box(pane,21,203,437,1,0xeeeeef);
        auto *clearKey=key(pane,10,208,460,54,mode==Player?int(Clean):int(HgFind));
        icon(clearKey,mode==Player?dy_icon_clear:dy_icon_film,Ink,11,13);
        label(clearKey,mode==Player?"清屏播放":"去剧场找剧",52,16,275,Ink);
        icon(clearKey,dy_icon_chevron,Gray,408,12);
        label(pane,mode==Player?"左右拖动调进度，屏幕两侧调亮度和音量":"画质在下次播放时生效",10,269,460,Gray,&hosino_font_14,true);
    }
    void drawNotes(){
        panelHeading("随手记  ·  仅本机",true);
        notesCount=hgNotes(series.id,notes,12);
        int h=panelHeight;
        if(removeNote>=0&&removeNote<notesCount){
            label(pane,"确定删除这条随手记？",16,77,448,Ink,&hosino_font_18,true);
            label(pane,notes[removeNote].text,25,113,430,Gray,&hosino_chat_font_16,true);
            key(pane,36,168,192,47,CancelDelete,"取消",Fog,Ink,22);
            key(pane,250,168,192,47,ConfirmDelete,"删除",Red,Paper,22);
            return;
        }
        auto *rows=key(pane,0,59,W,h-125,Blank,"",Paper,Ink,0);
        lv_obj_set_style_bg_color(rows,lv_color_hex(Paper),LV_STATE_PRESSED);
        if(!compactPanel){
            lv_obj_add_flag(rows,LV_OBJ_FLAG_SCROLLABLE);lv_obj_set_scroll_dir(rows,LV_DIR_VER);
            lv_obj_set_scrollbar_mode(rows,LV_SCROLLBAR_MODE_OFF);
            lv_obj_remove_flag(rows,LV_OBJ_FLAG_SCROLL_ELASTIC);
        }
        if(!notesCount){
            shelfSymbol(box(rows,218,14,44,44,Tint,22),dy_icon_comment,Red,22);
            label(rows,journalReady?"给这一刻留条笔记":"正在读取本机记录",16,66,448,Ink,&hosino_font_18,true);
            label(rows,"轻点笔记，回到记录时的集数和进度",16,98,448,Gray,&hosino_font_14,true);
        }
        for(int i=0;i<notesCount;i++){
            auto &r=notes[i];int y=i*75;
            auto *k=key(rows,15,y,387,72,NotePick+i);
            char time[16],line[58];duration(time,sizeof(time),r.ms);
            snprintf(line,sizeof(line),"第 %u 集   ·   %s",unsigned(r.episode),time);
            label(k,line,7,6,341,0xcd641f,&hosino_font_14);
            label(k,r.text,7,35,375,Ink,&hosino_chat_font_16);
            shelfSymbol(key(rows,406,y+10,58,52,NoteRemove+i),dy_icon_trash,Gray,19);
            box(rows,20,y+73,438,1,0xeeeeef);
        }
        auto *edit=key(pane,19,h-61,442,45,WriteNote,"",Fog,Gray,23);
        label(edit,"写下此刻的想法",20,11,339,Gray,&hosino_font_16);
        icon(edit,dy_icon_next,Red,397,8);
    }
    void endNote(const char *text){
        if(!writingNote)return;
        if(text)copyTo(draft.text,sizeof(draft.text),text);
        writingNote=false;
        if(keyboard){lv_obj_delete(keyboard);keyboard=nullptr;}
        if(*draft.text){
            bool ok=hgAddNote(draft);
            paintPanel();
            toast(ok?"已加入本机随手记":"记录重复、已满或存储暂不可用");
        }
        if(restorePlay&&paused&&!feedEnded){restorePlay=false;toggle();show(pauseMark,false);}
    }
    void writeNote(){
        if(keyboard||!first||!playing||!hgJournalReady()){toast("请在播放时添加笔记");return;}
        draft={};copyTo(draft.sid,sizeof(draft.sid),series.id);
        draft.ms=position;draft.episode=episodes[current].number;
        restorePlay=!paused;if(restorePlay)toggle();show(pauseMark,false);
        writingNote=true;
        keyboard=dy_keyboard_create_note(root,[](void *ctx,const char *text){static_cast<View *>(ctx)->endNote(text);},this);
        if(!keyboard){endNote(nullptr);toast("暂时无法打开键盘");}
    }
    void seekNote(int i){
        if(i<0||i>=notesCount)return;
        auto &n=notes[i];
        for(int k=0;k<ecount;++k)if(episodes[k].number==n.episode){
            if(canCheck(k)){lookupEpisode(n.episode,n.ms,&episodes[k]);return;}
            if(!fullEpisode(k)){toast(protectedEpisode(k)?protectedHint:"该集正片暂不可用，请刷新");return;}
            play(k,n.ms);return;
        }
        lookupEpisode(n.episode,n.ms);
    }
    void paintPanel(){
        if(!sheet)return;
        resetEpisodePanel();lv_obj_clean(sheet);
        panelHeight=compactPanel?foldedHeight():H;
        lv_obj_set_y(sheet,H-panelHeight);
        pane=box(sheet,0,0,W,panelHeight,Paper,20);
        lv_obj_set_style_bg_opa(pane,LV_OPA_TRANSP,0);
        if(panel==SelectPanel)episodePanel(pane,panelHeight,compactPanel);
        else if(panel==NotesPanel)drawNotes();
        else drawSettings();
        layoutVideo();
    }
    void openPanel(Sheet target,bool compact){
        if(panel!=NoPanel||keyboard||pop)return;
        if(target!=OptionsPanel&&mode!=Player)return;
        panel=target;removeNote=-1;compactPanel=compact;
        show(controls,false);show(navLayer,false);show(headNav,false);show(pauseMark,false);
        show(note,false);show(hud,false);
        sheet=key(root,0,0,W,H+23,Blank,"",Paper,Ink,22);
        lv_obj_set_style_bg_color(sheet,lv_color_hex(Paper),LV_STATE_PRESSED);
        paintPanel();
        lv_anim_t a;lv_anim_init(&a);lv_anim_set_var(&a,sheet);
        lv_anim_set_values(&a,panelHeight,0);lv_anim_set_duration(&a,185);
        lv_anim_set_exec_cb(&a,[](void *o,int32_t y){lv_obj_set_style_translate_y(static_cast<lv_obj_t *>(o),y,0);});
        lv_anim_set_path_cb(&a,lv_anim_path_ease_out);lv_anim_start(&a);
    }
    void resizePanel(bool compact){
        if(!sheet)return;
        int from=lv_obj_get_y(sheet);
        compactPanel=compact;paintPanel();int delta=from-(H-panelHeight);
        if(delta){
            lv_anim_t a;lv_anim_init(&a);lv_anim_set_var(&a,sheet);
            lv_anim_set_values(&a,delta,0);lv_anim_set_duration(&a,143);
            lv_anim_set_exec_cb(&a,[](void *o,int32_t y){lv_obj_set_style_translate_y(static_cast<lv_obj_t *>(o),y,0);});
            lv_anim_set_path_cb(&a,lv_anim_path_ease_out);lv_anim_start(&a);
        }
    }
    void closePanel(){
        if(!sheet)return;
        resetEpisodePanel();lv_obj_delete(sheet);sheet=pane=nullptr;panel=NoPanel;
        show(controls,!clean);show(headNav,!clean);show(navLayer,!clean);
        show(pauseMark,paused&&first);layoutVideo();
    }
