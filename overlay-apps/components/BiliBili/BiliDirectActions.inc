// SPDX-License-Identifier: Apache-2.0
bool BiliBili::directLocked() const {
    for(const auto &k:_directLocks) if(k.owner&&k.owner==_dm.owner&&k.peer==_dm.peer)return true;
    return false;
}
bool BiliBili::directLockAvailable() const {
    for(const auto &k:_directLocks) if(!k.owner)return true;
    return false;
}
void BiliBili::markDirectLock(bool lock) {
    _dm.uncertain=lock;
    if(!_dm.owner||!_dm.peer)return;
    for(auto &k:_directLocks){
        if(k.owner==_dm.owner&&k.peer==_dm.peer){if(!lock)k=DirectLock{};return;}
    }
    if(lock)for(auto &k:_directLocks)if(!k.owner){k={_dm.owner,_dm.peer};return;}
}
void BiliBili::directTouch(lv_event_t *e){
    auto code=lv_event_get_code(e);
    if(code!=LV_EVENT_PRESSED&&code!=LV_EVENT_PRESSING&&code!=LV_EVENT_RELEASED&&
       code!=LV_EVENT_PRESS_LOST&&code!=LV_EVENT_CLICKED)return;
    auto *self=static_cast<BiliBili *>(lv_event_get_user_data(e));
    if(!self||lv_event_get_current_target(e)!=lv_event_get_target(e))return;
    if(code==LV_EVENT_CLICKED){
        if(self->_directMoved)lv_event_stop_processing(e);
        return;
    }
    if(code==LV_EVENT_PRESS_LOST){self->_directMoved=true;return;}
    auto *dev=lv_event_get_indev(e);if(!dev)return;
    lv_point_t p{};lv_indev_get_point(dev,&p);
    if(code==LV_EVENT_PRESSED){self->_directPress=p;self->_directMoved=false;return;}
    if(std::abs(p.x-self->_directPress.x)>=12||std::abs(p.y-self->_directPress.y)>=12)
        self->_directMoved=true;
}
void BiliBili::openDirect(uint64_t peer,const char *name) {
    if(!_model->mid||_model->account!=bili::AccountState::SignedIn){showNotice("请先登录哔哩哔哩");return;}
    if(!peer||peer==_model->mid){showNotice("请选择其他用户");return;}
    if(_dm.pending||!open(View::Conversation))return;
    if(_dm.owner!=_model->mid||_dm.peer!=peer)_dm=DirectUI{};
    _dm.owner=_model->mid;_dm.peer=peer;_authorMid=peer;_dm.bottom=true;_dm.uncertain=directLocked();
    if(name&&*name)copyText(_dm.name,sizeof(_dm.name),name);
    else snprintf(_dm.name,sizeof(_dm.name),"UID %llu",static_cast<unsigned long long>(peer));
    refresh();
}
void BiliBili::paintDirectReview(){
    const char *titles[]={"发送私信","撤回消息","取消置顶","置顶对话","关闭免打扰","开启免打扰","标为已读"};
    const int intent=_dm.intent;
    if(intent<0||intent>6||!directCurrent()){showNotice("请重新打开会话");return;}
    auto *dest=panel(_body,3,4,_width-6,70,14,_palette.surface);
    directAvatar(dest,12,11,46,_model->direct->avatar,false);
    feedLine(dest,_dm.name,72,9,_width-100,_palette.text,bodyFont());
    char id[48];snprintf(id,sizeof(id),"UID %llu",static_cast<unsigned long long>(_dm.peer));
    feedLine(dest,id,72,37,_width-100,_palette.muted,&hosino_font_14);
    const char *detail=intent==0?_dm.draft:intent==1?_dm.preview:intent==6?
        "只将这次看过的消息标为已读，不影响其他会话。":"此设置将同步到当前哔哩哔哩账号。";
    auto *head=feedLine(_body,titles[intent],14,91,_width-28,_palette.text,&hosino_font_18);
    lv_obj_set_style_text_color(head,lv_color_hex(_palette.accent),0);
    auto *body=label(_body,detail,14,129,_width-28);
    lv_label_set_long_mode(body,LV_LABEL_LONG_MODE_WRAP);
    lv_obj_update_layout(body);
    int bottom=std::max(214,int(lv_obj_get_height(body))+155);
    if(_dm.pending)feedLine(_body,"正在提交，请稍候…",16,bottom,_width-32,_palette.muted,bodyFont());
    else if(_dm.uncertain)button(_body,"查看会话并核对",10,bottom,_width-20,48,Action::DirectCheck,0,true);
    else {
        button(_body,intent?"取消":"返回编辑",6,bottom,205,48,Action::Back);
        button(_body,intent==0?"确认发送":intent==1?"确认撤回":"确认",222,bottom,_width-228,48,Action::DirectSend,0,true);
    }
}
void BiliBili::directSnapshot(){
    const auto &m=*_model;
    if(_dm.owner&&(_dm.owner!=m.mid||m.account!=bili::AccountState::SignedIn)){
        _dm=DirectUI{};
        if(isDirectView()&&_view!=View::Inbox){_trailSize=0;_page=1;_waitingFor=0;navigate(View::Inbox,0);}
        return;
    }
    if(!_dm.pending||m.direct_serial!=_dm.pending||m.completed_serial<_dm.pending)return;
    _dm.pending=0;_rebuild=true;
    const bool current=_view==View::DirectReview;
    if(m.direct_result==bili::CommentResult::Published) {
        if(!_dm.intent)_dm.draft[0]=0;
        markDirectLock(false);
        const char *done[]={"私信已发送","已撤回","已取消置顶","已置顶","免打扰已关闭","免打扰已开启","已标为已读"};
        const auto *notice=done[std::clamp(_dm.intent,0,6)];
        if(current){
            returnPage(false);
            if(_view==View::Conversation){_page=1;_dm.bottom=true;refresh(true);showNotice(notice);}
        }
    } else if(m.direct_result==bili::CommentResult::Unverified)markDirectLock(true);
}
void BiliBili::directAction(Action a,int value) {
    auto &m=*_model;
    if(a==Action::Preferences){open(View::Preferences);return;}
    if(a==Action::Preference){directToggle(value);return;}
    if(a==Action::Inbox){if(open(View::Inbox))refresh();return;}
    if(a==Action::DirectNotice&&_view==View::Inbox&&value>=0&&value<4){
        const ExtraKind kinds[]={ExtraKind::NotificationReply,ExtraKind::NotificationLike,ExtraKind::NotificationMention,ExtraKind::NotificationSystem};
        if(!_waitingFor)openExtra(kinds[value]);
        return;
    }
    if(_dm.pending||_waitingFor)return;
    if(a==Action::DirectAuthor) {
        if(value==1&&_view==View::Author&&m.author_mid==_authorMid)openDirect(m.author_mid,m.author_name);
        else if(!value&&_view==View::Detail&&!strcmp(m.selected.bvid,_detailBvid))openDirect(m.selected.author_mid,m.selected.author);
        return;
    }
    if(a==Action::DirectRefresh&&(_view==View::Inbox||_view==View::Conversation)){
        _page=1;_dm.bottom=_view==View::Conversation;_returnScroll=0;refresh(true);return;
    }
    if(a==Action::DirectHistory&&(_view==View::Inbox||_view==View::Conversation)&&directCurrent(_view==View::Inbox)){
        if((value==1&&m.direct->more&&_page<100)||(value==-1&&_page>1)){
            _page+=value;_dm.bottom=_view==View::Conversation;refresh();
        }
        return;
    }
    if(a==Action::DirectOpen&&_view==View::Inbox&&directCurrent(true)&&value>=0&&unsigned(value)<m.direct->count) {
        const auto &row=m.direct->rows[value];openDirect(row.mid,row.name);return;
    }
    if(!directCurrent())return;
    if(a==Action::DirectTools&&_view==View::Conversation){open(View::DirectTools);return;}
    if(a==Action::DirectProfile&&_view==View::DirectTools) {
        if(open(View::Author)){_authorMid=_dm.peer;refresh();}return;
    }
    if(a==Action::DirectMedia&&_view==View::Conversation&&value>=0&&unsigned(value)<m.direct->count){
        const auto &row=m.direct->rows[value];
        if(!strcmp(row.kind,"video")&&row.bvid[0]&&open(View::Detail)){
            _resumePosition=0;_resumeCid=0;_folder=0;copyText(_detailBvid,sizeof(_detailBvid),row.bvid);refresh();
        }else if(!strcmp(row.kind,"image")&&trustedPicture(row.picture)&&open(View::ExtraImage)){
            copyText(_extraImage,sizeof(_extraImage),row.picture);_imageZoom=2;
        }
        return;
    }
    if(a==Action::DirectResolve&&_view==View::Conversation&&_dm.uncertain) {
        markDirectLock(false);showNotice("已解除锁定，没有重发");_rebuild=true;return;
    }
    if(a==Action::DirectCheck&&_view==View::DirectReview&&_dm.uncertain){
        if(returnPage(false)){_page=1;_dm.bottom=true;refresh(true);}return;
    }
    if(_dm.uncertain){showNotice("请先核对上次提交结果");return;}
    if(a==Action::DirectCompose&&_view==View::Conversation){
        _showEmotes=false;_dm.intent=0;open(View::DirectCompose);return;
    }
    if(a==Action::DirectReview&&_view==View::DirectCompose&&_edit){
        const char *v=lv_textarea_get_text(_edit);
        if(!v||!*v||strspn(v," \n\r\t")==strlen(v)){showNotice("请输入私信内容");return;}
        if(strlen(v)>=sizeof(_dm.draft)){showNotice("内容过长，请控制在 384 字节内");return;}
        copyText(_dm.draft,sizeof(_dm.draft),v);_dm.intent=0;navigate(View::DirectReview,0);return;
    }
    if(a==Action::DirectIntent&&_view==View::Conversation&&value>=10&&unsigned(value-10)<m.direct->count){
        const auto &item=m.direct->rows[value-10];
        if(item.mine&&item.can_recall&&m.dm_recall&&open(View::DirectReview)){
            _dm.intent=1;copyText(_dm.ref,sizeof(_dm.ref),item.id);copyText(_dm.preview,sizeof(_dm.preview),item.text);
        }return;
    }
    if(_view==View::DirectTools&&(a==Action::DirectRead||(a==Action::DirectIntent&&value>=2&&value<=5))) {
        if(a==Action::DirectRead&&(m.direct->page!=1||!m.direct->latest[0]))return;
        if(a==Action::DirectIntent&&(!m.dm_settings||((value<4?m.direct->pinned:m.direct->muted)<0)))return;
        _dm.intent=a==Action::DirectRead?6:value;
        copyText(_dm.ref,sizeof(_dm.ref),m.direct->latest);
        navigate(View::DirectReview,1);return;
    }
    if(a!=Action::DirectSend||_view!=View::DirectReview)return;
    if(!directLockAvailable()){showNotice("请先核对尚未确认的操作");return;}
    bili::Command cmd;
    cmd.op=_dm.intent==0?bili::Op::DirectSend:_dm.intent==1?bili::Op::DirectRecall:
        _dm.intent==6?bili::Op::DirectRead:bili::Op::DirectSetting;
    if(cmd.op==bili::Op::DirectSend)copyText(cmd.text,sizeof(cmd.text),_dm.draft);
    cmd.author_mid=_dm.peer;cmd.folder=_dm.owner;cmd.value=_dm.intent-2;
    copyText(cmd.extra_ref,sizeof(cmd.extra_ref),_dm.ref);
    if(send(cmd)){_dm.pending=cmd.serial;_rebuild=true;}
}
