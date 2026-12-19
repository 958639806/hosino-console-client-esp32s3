// SPDX-License-Identifier: Apache-2.0
    void listRows(lv_obj_t *list,Item *rows,int n,bool local){
        for(int i=0;i<n;i++){
            const auto &v=rows[i];bool active=playing&&!strcmp(v.id,currentId());
            int y=i*87;
            auto *b=button(list,20,y,440,82,"",(local?PickLocal:Select)+i,active?0x33212e:Ink);
            thumb(b,v,i,8,8);
            text(b,*v.title?v.title:"短视频",73,11,local?279:350,White,&hosino_chat_font_16);
            auto *by=text(b,*v.author?v.author:"抖音",73,40,local?174:226,active?Cyan:Muted,&hosino_chat_font_16);
            if(active)lv_obj_set_style_text_color(by,lv_color_hex(Cyan),0);
            const int end=local?357:420;
            uint32_t pos=library::position(v.id);
            if(v.ms){
                char ms[18];clockText(ms,sizeof(ms),v.ms);
                auto *t=text(b,ms,end-76,43,76,Muted,&lv_font_montserrat_14);
                lv_obj_set_style_text_align(t,LV_TEXT_ALIGN_RIGHT,0);
                if(pos>0){
                    auto *tr=box(b,73,67,end-73,3,0x41414c,2);
                    box(tr,0,0,std::clamp(int((uint64_t)pos*(end-73)/v.ms),1,end-73),3,Pink,2);
                }
            }
            if(local){
                auto *del=flat(list,386,y+10,63,60,DeleteRow+i);
                lv_obj_center(glyph(del,dy_icon_close,Muted));
            }
            if(!active)box(list,93,y+83,351,1,0x25252d);
        }
        if(!n){
            pic(list,dy_icon_film,width/2-14,84,0x727284,47);
            middle(list,"这里还没有作品",24,142,width-48,White,&hosino_font_18);
            middle(list,local?"在播放页添加，随时回来继续看":"去其他频道看一看",16,180,width-32,Muted);
        }
    }
    void libraryPage(int n){
        openShelf=n;
        open(Sheet::Library,shelfName(n));
        shelfCount=library::list(Shelf(n),shelfRows,16);
        if(shelfCount)headAction("清空",Clear);
        auto *list=scrollArea(68,height-86);
        listRows(list,shelfRows,shelfCount,true);
    }
    void playShelf(int which){
        if(which<0||which>=shelfCount)return;
        fromAccount=false;
        remember();
        for(int i=0;i<shelfCount;i++)clips[i]=shelfRows[i];
        count=shelfCount;activeShelf=openShelf;more=showList=false;offset=0;
        failures=0;tab=Tab::History;query[0]=0;loadingFeed=false;playing=false;
        play(which,resumeAt(which));
    }
    void listing(){
        if(fromAccount){accountHome(true);return;}
        if(tab==Tab::Search&&activeShelf<0){searchResults();return;}
        open(Sheet::List,sourceName());
        if(activeShelf>=0)headAction("管理",Library+activeShelf);
        else if(tab==Tab::History)headAction("清空历史",Clear);
        else if(count)headAction("换一批",Reload);
        auto *list=scrollArea(66,height-83);
        listRows(list,clips,count,false);
        if(offset>0)button(list,22,count*87,211,47,"上一页",Earlier);
        if(more)button(list,244,count*87,211,47,"下一页",More);
        if(playing&&index>2){lv_obj_update_layout(list);lv_obj_scroll_to_y(list,87*(index-1),LV_ANIM_OFF);}
    }
#include "dy_comments.inc"
    void keyboard(){
        if(sheet){lv_obj_delete(sheet);sheet=nullptr;kind=Sheet::None;commentList=nullptr;}
        hold();
        kbd=dy_keyboard_create(root,[](void *ctx,const char *s){
            auto &v=*static_cast<View *>(ctx);char q[104]{};copy(q,sizeof(q),s);
            if(!q[0])v.searchPage();else v.lookup(q);
        },this);
        if(!kbd){dismiss();notify("内存不足，请稍后再试");}
    }
    void lookup(const char *q){resetSearch();library::search(q);choose(Tab::Search,false,q);}
    void prefs(){library::savePrefs({quality,autoNext,showResume});prefsLoaded=true;}
    void askClear(int what){
        confirmWhat=what;
        open(Sheet::Confirm,"确认清空");
        pic(sheet,dy_icon_trash,width/2-14,105,Pink,43);
        auto *l=middle(sheet,"",20,174,width-40,White,&hosino_font_18);
        lv_label_set_text_fmt(l,"清空%s？",what==4?"搜索历史":what==3?"观看历史":shelfName(what));
        middle(sheet,what==3?"只清除手表配对服务里的观看历史":"仅清除这台手表上的记录",25,215,width-50,Muted);
        button(sheet,29,286,204,58,"取消",CloseSheet);button(sheet,246,286,204,58,"确认清空",Confirm,Pink);
    }
    void playPref(){
        if(!library::ready()||prefsLoaded)return;
        auto p=library::prefs();quality=p.quality;autoNext=p.autoNext;showResume=p.resume;prefsLoaded=true;
        if(kind==Sheet::Mine)mine();
        else if(kind==Sheet::Library)libraryPage(openShelf);
        else if(kind==Sheet::SearchBox)searchPage();
        else if(kind==Sheet::Info)options();
        if(count)liked();
    }
    void act(int action){
        if(moving||closingPanel)return;
        pendingTap=false;
        if(action>=240&&action<260){searchAction(action);return;}
        if(action>=NavHome&&action<=NavLater){
            switch(action){
            case NavHome:if(kind!=Sheet::None||fromAccount||tab==Tab::Search)returnHome();break;
            case NavDiscover:navToDrawer();break;
            case NavRecords:navToRecords();break;
            case NavProfile:navToAccount();break;
            case NavLater:navToLibrary(1);break;
            case NavQuick:quick();break;
            }
            return;
        }
        if(action>=WatchRecords){accountAction(action);return;}
        if(action>=DeleteRow&&action<DeleteRow+16){
            int row=action-DeleteRow;
            if(row<shelfCount&&openShelf>=0&&library::set(Shelf(openShelf),shelfRows[row],false)){
                libraryPage(openShelf);liked();
            }
            return;
        }
        if(action>=PickLocal&&action<PickLocal+16){playShelf(action-PickLocal);return;}
        if(action>=Select&&action<Select+16){
            int i=action-Select;
            if(i<count){
                if(playing&&i==index)dismiss();
                else play(i,resumeAt(i));
            }
            return;
        }
        if(action>=TimerChoice&&action<TimerChoice+6){
            sleepAt=lv_tick_get();sleepDuration=minutes[action-TimerChoice]*60000u;
            pauseOnReady=false;finishQuick(timerOrigin);notify(sleepDuration?"到时间后自动暂停":"已取消定时");return;
        }
        if(action>=Topic&&action<Topic+6){lookup(topics[action-Topic]);return;}
        if(action>=PastTerm&&action<PastTerm+8){if(action-PastTerm<searchCount)lookup(terms[action-PastTerm]);return;}
        if(action>=Library&&action<Library+3){libraryPage(action-Library);return;}
        if(action>=Quality&&action<Quality+3){
            Profile next=static_cast<Profile>(action-Quality);
            if(next==quality){goBack();return;}
            quality=next;prefs();
            if(playing){const bool keepPaused=paused&&!pausedForSheet;play(index,model.position);pauseOnReady=keepPaused;}
            else if(waiting&&!loadingFeed&&count)play(index,startPosition);
            else goBack();
            return;
        }
        if(action>=Channel&&action<Channel+9){
            auto t=static_cast<Tab>(action-Channel);
            if(!fromAccount&&activeShelf<0&&tab==t&&playing){dismiss();return;}
            choose(t);return;
        }
        switch(action){
        case Mine:navToAccount();break;
        case Menu:if(kind==Sheet::None&&(fromAccount||tab==Tab::Search))listing();else navToDrawer();break;
        case Search:searchPage();break;
        case Input:keyboard();break;
        case EraseTerms:askClear(4);break;
        case ContinueLast:openShelf=2;shelfCount=library::list(Shelf::Recent,shelfRows,16);playShelf(0);break;
        case Sort:if(!commentWait){heatSort=!heatSort;drawComments();}break;
        case Work:workPage();break;
        case Quick:quick();break;
        case Like:like(false);break;
        case Later:{
            if(!count){notify("请先选择作品");break;}
            bool add=!inShelf(Shelf::Later);
            if(library::set(Shelf::Later,clips[index],add)){
                finishQuick(kind);notify(add?"已加入稍后看":"已移出稍后看");
            }else notify("保存失败");
            break;}
        case Sleep:timerOrigin=kind;timerPage();break;
        case ResumePref:showResume=!showResume;prefs();options();break;
        case Star:if(playing&&!markWait&&!commentWait){
            Command c{};c.serial=serial;c.op=Op::Mark;c.requestId=++extraId;c.saved=!model.saved;copy(c.id,sizeof(c.id),currentId());
            markWait=dy::send(c);notify(markWait?"正在更新手表收藏":"更新失败，请重试");}break;
        case Comments:showComments();break;
        case Author:if(count)choose(Tab::Author,false,clips[index].id);else notify("请先选择作品");break;
        case Details:options();break;
        case Share:if(count)share();else notify("请先选择作品");break;
        case Auto:autoNext=!autoNext;prefs();if(kind==Sheet::Quick)quick();else options();break;
        case Hide:if(!playing){goBack();break;}cleanMode(!clean);dismiss();if(clean)notify("单击恢复按钮");break;
        case More:if(kind==Sheet::List&&more)choose(tab,false,query,offset+count);else if(count)listing();else hub();break;
        case Earlier:choose(tab,false,query,std::max(0,offset-16));break;
        case Replay:if(count)play(index);else choose(tab,true,query);break;
        case CloseSheet:goBack();break;
        case Next:advance(1);break;
        case Prev:advance(-1);break;
        case Reload:if(activeShelf>=0||fromAccount||(kind==Sheet::Hub&&showList))choose(Tab::Hot,true);else choose(tab,true,query);break;
        case Clear:askClear(kind==Sheet::Library?openShelf:3);break;
        case Confirm:{
            if(confirmWhat==4){library::clearSearches();searchPage();break;}
            if(confirmWhat<3){library::clear(Shelf(confirmWhat));libraryPage(confirmWhat);liked();break;}
            dismiss(false);resetVideo();count=0;Command c{};c.op=Op::Clear;c.serial=serial=++serialCounter;
            loadingFeed=true;showList=true;if(!dy::send(c)){waiting=loadingFeed=false;status("无法清空","点画面返回");}break;}
        case Toggle:
            if(parked){play(index,priorPos);break;}
            if(clean){cleanMode(false);break;}
            if(playing){paused=!paused;dy::pause(paused);visible(pauseSign,paused);if(paused){remember();library::flush();}}
            else if(!waiting){if(count)play(index);else choose(tab,true,query);}
            break;
        }
    }
