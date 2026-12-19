// SPDX-License-Identifier: Apache-2.0
// The server supplies UTC seconds. The watch uses the same UTC+8 clock as
// the desktop. Keep raw message content out of persistent history and logs.
static void directTime(char *out,size_t cap,uint32_t stamp) {
    *out=0;if(!stamp)return;
    time_t local=static_cast<time_t>(stamp)+28800;
    struct tm date{};
#ifdef _WIN32
    if(gmtime_s(&date,&local))return;
#else
    if(!gmtime_r(&local,&date))return;
#endif
    strftime(out,cap,"%m-%d %H:%M",&date);
}
bool BiliBili::isDirectView() const {
    return _view==View::Inbox||_view==View::Conversation||_view==View::DirectTools||
           _view==View::DirectReview||_view==View::DirectCompose;
}
bool BiliBili::directCurrent(bool list) const {
    const auto &m=*_model;
    if(!m.direct||!m.mid||m.direct->account!=m.mid||m.account!=bili::AccountState::SignedIn)return false;
    if(list)return !m.direct->peer&&m.direct->page==unsigned(_page);
    return _dm.peer&&m.direct->peer==_dm.peer&&_dm.owner==m.mid&&
        (_view!=View::Conversation||m.direct->page==unsigned(_page));
}
void BiliBili::directAvatar(lv_obj_t *root,int x,int y,int size,const char *url,bool mine) {
    auto *dot=panel(root,x,y,size,size,size/2,mine?_palette.accent:0x7ac8e7);
    lv_obj_center(glyph(dot,bili_glyph_person,0xffffff));bindAvatar(dot,url,size);
}
void BiliBili::paintInbox() {
    const auto &m=*_model;
    const char *names[]={"回复我的","收到的赞","提到我的","系统通知"};
    const lv_image_dsc_t *icons[]={&bili_glyph_message,&bili_glyph_like,&bili_glyph_person,&bili_glyph_mail};
    const uint32_t colors[]={0x62bce7,0xff789b,0xf6a054,0x8e9cf4};
    for(int i=0;i<4;++i){
        int w=_width/4;
        auto *key=feedKey(_body,i*w,0,w,79,Action::DirectNotice,i);
        auto *dot=panel(key,w/2-20,4,40,40,20,colors[i]);
        lv_obj_center(glyph(dot,*icons[i],0xffffff));
        auto *l=feedLine(key,names[i],0,50,w,_palette.text,&hosino_font_16);
        lv_obj_set_style_text_align(l,LV_TEXT_ALIGN_CENTER,0);
    }
    panel(_body,0,82,_width,6,0,_palette.surface);
    feedLine(_body,"我的私信",8,99,192,_palette.text,&hosino_font_18);
    auto *state=feedLine(_body,_experience.previewMessages?"消息预览已开启":"消息预览已隐藏",_width-178,102,168,_palette.muted,&hosino_font_14);
    lv_obj_set_style_text_align(state,LV_TEXT_ALIGN_RIGHT,0);
    if(_waitingFor||!directCurrent(true)) {
        const bool login=bili::canRequestQr(m.account);
        const char *note=_waitingFor?"正在读取私信…":login?"登录后可以查看私信":m.error[0]?m.error:"暂时无法读取私信";
        feedLine(_body,note,16,168,_width-32,_palette.muted,bodyFont(),3);
        if(!_waitingFor)button(_body,login?"扫码登录":"重新加载",(_width-148)/2,248,148,44,login?Action::Login:Action::DirectRefresh,0,true);
        return;
    }
    const auto &list=*m.direct;
    int y=131;
    for(unsigned i=0;i<list.count;i++) {
        const auto &item=list.rows[i];
        auto *r=feedKey(_body,0,y,_width,72,Action::DirectOpen,i);
        if(item.pinned==1){lv_obj_set_style_bg_color(r,lv_color_hex(_palette.surface),0);lv_obj_set_style_bg_opa(r,LV_OPA_COVER,0);}
        directAvatar(r,6,11,48,item.picture,false);
        char title[144],when[24],preview[256];
        if(item.name[0])snprintf(title,sizeof(title),"%s%s",item.pinned==1?"置顶 · ":"",item.name);
        else snprintf(title,sizeof(title),"UID %llu",static_cast<unsigned long long>(item.mid));
        feedLine(r,title,65,9,_width-180,_palette.text,bodyFont());
        directTime(when,sizeof(when),item.timestamp);
        auto *tm=feedLine(r,when,_width-114,11,105,_palette.muted,&hosino_font_14);
        lv_obj_set_style_text_align(tm,LV_TEXT_ALIGN_RIGHT,0);
        snprintf(preview,sizeof(preview),"%s%s%s",item.muted==1?"免打扰 · ":"",(_experience.previewMessages&&item.mine)?"我：":"",
                !_experience.previewMessages?"[私信]":item.text[0]?item.text:"暂无消息");
        feedLine(r,preview,65,39,_width-122,_palette.muted,bodyFont());
        if(item.unread) {
            auto *badge=panel(r,_width-44,35,36,23,12,item.muted==1?_palette.muted:_palette.accent);
            char n[12];snprintf(n,sizeof(n),"%u%s",unsigned(std::min<uint32_t>(99,item.unread)),item.unread>99?"+":"");
            auto *l=label(badge,n,0,0,LV_SIZE_CONTENT,&hosino_font_14);
            lv_obj_set_style_text_color(l,lv_color_white(),0);lv_obj_center(l);
        }
        panel(r,64,71,_width-70,1,0,dayMode()?0xeceef1:_palette.surface);
        y+=73;
    }
    if(!list.count){feedLine(_body,"最近没有私信",15,y+18,_width-30,_palette.muted,bodyFont());y+=62;}
    if(_page>1)button(_body,"上一页",8,y+6,210,44,Action::DirectHistory,-1);
    if(list.more)button(_body,"下一页",_width-218,y+6,210,44,Action::DirectHistory,1);
}
void BiliBili::paintConversation() {
    if(!directCurrent()){
        feedLine(_body,_model->error[0]?_model->error:"未能打开这段对话",14,90,_width-28,_palette.muted,bodyFont(),3);
        button(_body,"重新加载",(_width-148)/2,185,148,44,Action::DirectRefresh);return;
    }
    const auto &data=*_model->direct;
    const bool tools=_view==View::DirectTools;
    if(tools){
        directAvatar(_body,16,9,50,data.avatar,false);
        feedLine(_body,_dm.name,80,10,_width-100,_palette.text,bodyFont());
        char id[48];snprintf(id,sizeof(id),"UID %llu",static_cast<unsigned long long>(_dm.peer));
        feedLine(_body,id,80,38,_width-100,_palette.muted,&hosino_font_14);
        int y=77;
        auto option=[&](const lv_image_dsc_t &icon,const char *text,Action a,int value=0){
            iconButton(_body,icon,text,4,y,_width-8,48,a,value); y+=55;
        };
        option(bili_glyph_person,"查看个人空间",Action::DirectProfile);
        if(data.page==1&&data.latest[0])option(bili_glyph_mail,"标为已读",Action::DirectRead);
        if(_model->dm_settings&&data.pinned>=0)
            option(bili_glyph_bookmark,data.pinned?"取消置顶":"置顶这段对话",Action::DirectIntent,data.pinned?2:3);
        if(_model->dm_settings&&data.muted>=0)
            option(bili_glyph_moon,data.muted?"关闭免打扰":"开启免打扰",Action::DirectIntent,data.muted?4:5);
        feedLine(_body,"只查看消息不会自动标为已读。",12,y+5,_width-24,_palette.muted,&hosino_font_14,2);
        return;
    }
    if(data.name[0])copyText(_dm.name,sizeof(_dm.name),data.name);
    if(_headerTitle)lv_label_set_text(_headerTitle,_dm.name);
    int y=5;
    if(data.more){button(_body,"查看更早的消息",(_width-190)/2,y,190,39,Action::DirectHistory,1);y+=51;}
    if(!data.count){feedLine(_body,"还没有消息，可以发一条私信。",20,y+64,_width-40,_palette.muted,bodyFont(),2);y+=138;}
    uint32_t prior=0;
    for(unsigned i=0;i<data.count;i++){
        const auto &v=data.rows[i];
        if(v.timestamp&&(!prior||v.timestamp<prior||v.timestamp-prior>=300)) {
            char when[24];directTime(when,sizeof(when),v.timestamp);
            auto *l=feedLine(_body,when,0,y,_width,_palette.muted,&hosino_font_14);
            lv_obj_set_style_text_align(l,LV_TEXT_ALIGN_CENTER,0);y+=28;
        }
        prior=v.timestamp;
        if(!strcmp(v.kind,"withdrawn")){
            auto *l=feedLine(_body,"消息已撤回",0,y,_width,_palette.muted,&hosino_font_14);
            lv_obj_set_style_text_align(l,LV_TEXT_ALIGN_CENTER,0);y+=35;continue;
        }
        bool image=!strcmp(v.kind,"image")&&trustedPicture(v.picture);
        bool video=!strcmp(v.kind,"video")&&v.bvid[0];
        const char *content=v.text[0]?v.text:image?"[图片]":video?"[视频]":"[暂不支持的消息]";
        lv_point_t extent{};
        const int maxw=_width-140;
        lv_text_get_size(&extent,content,bodyFont(),0,3,maxw,LV_TEXT_FLAG_NONE);
        int bw=std::clamp<int>(extent.x+26,video||image?174:54,maxw+26);
        int bh=std::max<int>(42,extent.y+20)+(video||image?28:0);
        const int x=v.mine?_width-56-bw:56;
        directAvatar(_body,v.mine?_width-46:4,y,41,v.mine?_model->avatar:data.avatar,v.mine);
        auto *bubble=panel(_body,x,y,bw,bh,14,v.mine?(dayMode()?0xffe7f0:0x57293e):_palette.surface);
        auto *body=label(bubble,content,13,9,bw-26);
        lv_label_set_long_mode(body,LV_LABEL_LONG_MODE_WRAP);lv_obj_set_style_text_line_space(body,3,0);
        if(video||image){
            auto *key=feedKey(bubble,0,0,bw,bh,Action::DirectMedia,i);
            feedLine(key,video?"打开视频  ›":"查看图片  ›",13,bh-29,bw-26,_palette.accent,&hosino_font_14);
        }
        y+=bh+11;
        if(v.can_recall&&_model->dm_recall){
            auto *k=feedKey(_body,_width-148,y-8,94,36,Action::DirectIntent,int(i)+10);
            lv_obj_center(feedLine(k,"撤回",0,0,LV_SIZE_CONTENT,_palette.muted,&hosino_font_14));y+=31;
        }
    }
    if(_page>1){button(_body,"较新消息",6,y,214,42,Action::DirectHistory,-1);
                button(_body,"回到最新",_width-220,y,214,42,Action::DirectRefresh);y+=52;}
    auto *bar=panel(_root,0,_height-55,_width,55,0,_palette.background);
    panel(bar,0,0,_width,1,0,dayMode()?0xe8ebee:_palette.surface);
    iconButton(bar,bili_glyph_refresh,nullptr,0,6,51,43,Action::DirectRefresh,0,IconLayout::Symbol);
    auto *compose=button(bar,_dm.uncertain?"已核对，解除发送锁定":_dm.draft[0]?"继续编辑草稿":"发一条私信…",57,6,_width-58,43,
                         _dm.uncertain?Action::DirectResolve:Action::DirectCompose);
    lv_obj_set_style_radius(compose,21,0);
    if(_dm.bottom){_returnScroll=INT32_MAX/2;_dm.bottom=false;}
}
