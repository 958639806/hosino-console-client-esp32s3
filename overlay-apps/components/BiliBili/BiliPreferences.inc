// SPDX-License-Identifier: Apache-2.0
void BiliBili::paintPreferences() {
    int y=1;
    const int w=_width;
    const auto rowColor=dayMode()?0xf6f7f9:_palette.surface;
    auto heading=[&](const char *name) {
        feedLine(_body,name,12,y+6,w-24,_palette.muted,&hosino_font_14);
        y+=31;
    };
    auto row=[&](const lv_image_dsc_t &image,const char *title,Action a,int toggle=-1,bool on=false,const char *hint=nullptr){
        auto *key=feedKey(_body,1,y,w-2,48,a,toggle<0?0:toggle);
        lv_obj_set_style_bg_color(key,lv_color_hex(rowColor),0);
        lv_obj_set_style_bg_opa(key,LV_OPA_COVER,0);lv_obj_set_style_radius(key,11,0);
        lv_obj_align(glyph(key,image,_palette.accent),LV_ALIGN_LEFT_MID,13,0);
        auto *l=feedLine(key,title,47,13,w-145,_palette.text,&hosino_font_16);
        lv_obj_align(l,LV_ALIGN_LEFT_MID,48,0);
        if(toggle>=0) {
            auto *track=panel(key,w-64,11,47,26,13,on?_palette.accent:dayMode()?0xc7cbd3:0x515765);
            panel(track,on?24:3,3,20,20,10,0xffffff);
        } else {
            if(hint) {
                auto *sub=feedLine(key,hint,0,0,120,_palette.muted,&hosino_font_14);
                lv_obj_set_style_text_align(sub,LV_TEXT_ALIGN_RIGHT,0);lv_obj_align(sub,LV_ALIGN_RIGHT_MID,-37,0);
            }
            lv_obj_align(glyph(key,bili_glyph_arrow,_palette.muted),LV_ALIGN_RIGHT_MID,-9,0);
        }
        y+=51;
    };
    heading("播放与下载");
    row(bili_glyph_play,"播放设置",Action::Options,-1,false,"画质与帧率");
    row(bili_glyph_chat,"弹幕样式",Action::DanmakuOptions);
    row(bili_glyph_download,"离线缓存",Action::OfflineOpen);
    heading("首页与显示");
    row(bili_glyph_person,"显示用户头像",Action::Preference,0,_experience.avatars);
    row(bili_glyph_film,"高清推荐封面",Action::Preference,1,_experience.hdCovers);
    row(bili_glyph_chart,"显示播放量和弹幕数",Action::Preference,2,_experience.showStats);
    row(bili_glyph_search,"滚动时收起搜索栏",Action::Preference,6,_experience.autoFold);
    row(bili_glyph_grid,"频道和页面转场动画",Action::Preference,7,_experience.animate);
    row(bili_glyph_moon,"主题和启动页",Action::WearSettings,-1,false,bili::BiliSmallScreenPrefs::themeCaption(_smallScreen.theme()));
    row(bili_glyph_keys,"按键快捷方式",Action::Shortcuts);
    heading("消息与隐私");
    row(bili_glyph_mail,"显示私信内容预览",Action::Preference,3,_experience.previewMessages);
    row(bili_glyph_search,"记录本机搜索词",Action::Preference,4,_experience.rememberSearch);
    row(bili_glyph_clock,"保存本机播放进度",Action::Preference,5,_experience.rememberProgress);
    heading("服务");
    row(bili_glyph_sliders,"桥接设置",Action::Settings,-1,false,_model->configured?"已配置":"未配置");
    feedLine(_body,"开关自动保存。关闭记录不会清除已有的本机历史。",10,y+8,w-20,_palette.muted,&hosino_font_14,2);
}
void BiliBili::directToggle(int index) {
    if(_view!=View::Preferences||index<0||index>7)return;
    auto next=_experience;
    bool *options[]={&next.avatars,&next.hdCovers,&next.showStats,&next.previewMessages,
                    &next.rememberSearch,&next.rememberProgress,&next.autoFold,&next.animate};
    *options[index]=!*options[index];
    if(next.save()!=ESP_OK){showNotice("设置保存失败，请重试");return;}
    _experience=next;
    for(auto &entry:_recentFeed)entry=FeedPreview{};
    _rebuild=true;
}
