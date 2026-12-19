// SPDX-License-Identifier: Apache-2.0
// The system owns the bottom edge. Choose an axis once per press so a
// diagonal drag cannot both press a control and navigate to a different show.
    bool isHome()const{return (mode==Shelf&&hub==HomeFeed)||(mode==Player&&inFeed);}
    static bool within(lv_obj_t *obj,lv_obj_t *parent){
        if(!parent)return false;
        while(obj){if(obj==parent)return true;obj=lv_obj_get_parent(obj);}
        return false;
    }
    void cancelMove(){
        if(stack)lv_obj_set_style_translate_y(stack,0,0);
        if(incoming){lv_obj_delete(incoming);incoming=nullptr;}
        if(dragPage&&lv_obj_is_valid(dragPage))lv_obj_set_style_translate_x(dragPage,0,0);
        dragPage=nullptr;moveX=moveY=swipeDir=motionType=0;
    }
    int trackHeight()const{return isHome()&&!clean?330:H;}
    void moveStack(int y){
        if(!stack)return;
        int dir=y<0?1:-1,h=trackHeight(),slot=selected+dir;
        bool edge=isHome()?((slot<0&&!pageOffset)||(slot>=count&&!more)):
                  ((current+dir<0&&!epOffset)||(current+dir>=ecount&&!epMore));
        if(dir!=swipeDir){
            if(incoming){lv_obj_delete(incoming);incoming=nullptr;}
            swipeDir=dir;
            if(!edge){
                incoming=box(root,0,0,W,h,Night);
                if(isHome()&&slot>=0&&slot<count){
                    fillPreview(incoming,slot,224);
                    label(incoming,cards[slot].title,15,236,448,Paper,&hosino_chat_font_16);
                    label(incoming,cards[slot].author,15,268,448,Light,&hosino_chat_font_16);
                }else{
                    auto *tag=box(incoming,204,h/2-69,72,72,0x322620,36);
                    shelfSymbol(tag,dy_icon_film,Red,31);
                    char line[60];int j=current+dir;
                    if(!isHome()&&j>=0&&j<ecount)snprintf(line,sizeof(line),"第 %u 集",unsigned(episodes[j].number));
                    else copyTo(line,sizeof(line),isHome()?"正在切换短剧":dir>0?"下一集":"上一集");
                    label(incoming,line,20,h/2+20,440,Paper,&hosino_font_20,true);
                }
                if(navLayer)lv_obj_move_foreground(navLayer);
                if(headNav)lv_obj_move_foreground(headNav);
            }
        }
        moveY=std::clamp(edge?y/5:y,-h,h);
        lv_obj_set_style_translate_y(stack,moveY,0);
        if(incoming)lv_obj_set_y(incoming,(isHome()&&!clean?44:0)+moveY+dir*h);
    }
    void tickMotion(){
        if(!motionType)return;
        int elapsed=std::min<int>(135,lv_tick_elaps(motionAt)),q=135-elapsed;
        int y=motionTo+int(int64_t(motionFrom-motionTo)*q*q*q/(135*135*135));
        if(elapsed<135){
            if(y)moveStack(y);
            return;
        }
        int dir=motionAction;
        cancelMove();
        if(!dir)return;
        if(isHome())moveFeed(dir);
        else if(mode==Player)change(dir);
    }
    void swipeDone(bool commit){
        motionFrom=moveY;motionTo=commit?-swipeDir*trackHeight():0;
        motionAction=commit?swipeDir:0;motionType=1;motionAt=lv_tick_get();
    }
    void gestureEvent(lv_event_t *e){
        if(!active||!lv_indev_active()||keyboard||pop)return;
        auto code=lv_event_get_code(e);
        auto *target=static_cast<lv_obj_t *>(lv_event_get_current_target(e));
        if(code==LV_EVENT_PRESS_LOST){
            if(down){down=false;suppress=true;cancelMove();if(dragPanel&&sheet)lv_obj_set_y(sheet,sheetStart);}
            return;
        }
        lv_point_t point{};lv_area_t r;lv_obj_get_coords(root,&r);lv_indev_get_point(lv_indev_active(),&point);
        int x=point.x-r.x1,y=point.y-r.y1;
        if(code==LV_EVENT_PRESSED){
            suppress=false;
            if(motionType){suppress=true;return;}
            dx0=x;dy0=y;startPos=position;gesture=0;down=y<H-15;
            dragPanel=sheet&&within(target,sheet);
            insideBody=within(target,episodeBody);
            sheetStart=H-panelHeight;
            initial=x<W/2?bsp_display_brightness_get():volume;
            if(!down)suppress=true;
            return;
        }
        if(!down)return;
        const int dx=x-dx0,dy=y-dy0,ax=std::abs(dx),ay=std::abs(dy);
        bool up=code==LV_EVENT_RELEASED;
        if(up)down=false;
        if(!gesture&&std::max(ax,ay)>13){
            const bool horizontal=ax*10>ay*11;
            if(panel!=NoPanel){
                if(horizontal&&panel==SelectPanel&&dragPanel)gesture=5;
                else if(!horizontal&&dragPanel&&(compactPanel||dy0<73||(!insideBody&&panel==SelectPanel&&dy0<125)))gesture=6;
                else gesture=7;
            }else if(mode==Detail&&horizontal&&episodeBody)gesture=5;
            else if(mode==Shelf&&hub!=HomeFeed&&horizontal)gesture=5;
            else if(mode==Player||isHome()){
                if(dy0>=H-34)gesture=7;
                else if(horizontal){
                    if(isHome()&&(!clean&&(dy0<50||mode!=Player)))gesture=5;
                    else gesture=mode==Player?2:7;
                }else if(isHome()&&(dy0>372&&!clean))gesture=7;
                else if(mode==Player&&(dx0<86||dx0>394))gesture=dx0<86?3:4;
                else gesture=1;
            }else gesture=7;
            if(gesture==5)dragPage=episodeBody?episodeBody:isHome()?stack:list;
            suppress=true;
        }
        if(!gesture){
            if(up&&target==root){
                if(panel!=NoPanel)closePanel();
                else if(clean)setClean(false);
                else if(mode==Player)toggle();
                else if(isHome()&&count&&!waiting&&!error)act(StartShow);
            }
            return;
        }
        if(gesture==1&&stack&&!markPending){
            if(!up)moveStack(dy);
            else swipeDone(incoming&&ay>=48&&dy*swipeDir<0);
        }else if(gesture==2&&playing&&ms&&first){
            int seek=std::clamp(int(startPos)+dx*std::min<int>(ms,90000)/W,0,std::max<int>(0,int(ms)-600));
            char a[16],b[16],s[36];duration(a,sizeof(a),seek);duration(b,sizeof(b),ms);
            snprintf(s,sizeof(s),"%s / %s",a,b);meter("进度",seek,ms,s);
            if(up&&ax>29&&!markPending){bool hold=paused;play(current,seek);restored=hold;}
        }else if(gesture==3||gesture==4){
            bool right=gesture==4;
            int val=std::clamp(initial-dy*100/265,right?0:5,100);
            if(right){volume=val;dy::volume(val);}else bsp_display_brightness_set(val);
            char s[16];snprintf(s,sizeof(s),"%d%%",val);meter(right?"音量":"亮度",val,100,s);
        }else if(gesture==5){
            if(!up&&dragPage){
                moveX=std::clamp(dx/2,-155,155);
                lv_obj_set_style_translate_x(dragPage,moveX,0);
            }
            if(up){
                cancelMove();
                int dir=dx<0?1:-1;
                if(ax<46||markPending)return;
                if(panel==SelectPanel||mode==Detail)swipeEpisodes(dir);
                else if(isHome())openHome(std::clamp(feedChannel+dir,0,4));
                else if(mode==Shelf)swipeHub(dir);
            }
        }else if(gesture==6&&sheet){
            if(!up)lv_obj_set_y(sheet,std::clamp(sheetStart+dy,0,H));
            else if(dy>=46&&(compactPanel||dy>235))closePanel();
            else if(panel!=OptionsPanel&&ay>=42)resizePanel(dy>0);
            else lv_obj_set_y(sheet,sheetStart);
        }
    }
    static void touch(lv_event_t *e){
        auto *self=static_cast<View *>(lv_event_get_user_data(e));
        if(self)self->gestureEvent(e);
    }
