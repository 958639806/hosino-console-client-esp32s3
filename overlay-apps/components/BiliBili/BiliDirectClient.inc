// SPDX-License-Identifier: Apache-2.0
// Single-worker private message transport. Only the currently displayed page
// is shared with LVGL. Never store direct messages with public browse pages.
static int8_t directFlag(cJSON *object,const char *key) {
    const auto *v=cJSON_GetObjectItemCaseSensitive(object,key);
    return cJSON_IsBool(v)?static_cast<int8_t>(cJSON_IsTrue(v)):-1;
}
static bool directSequence(const char *v) {
    return v&&v[0]&&v[0]!='0'&&strlen(v)<=25&&strspn(v,"0123456789")==strlen(v);
}
static void directRequest(Worker &w,Model &m,const Command &cmd) {
    const bool list=cmd.op==Op::DirectList;
    const bool query=list||cmd.op==Op::DirectHistory;
    const auto mid=cmd.author_mid;
    if(query) m.direct.reset();
    else {m.direct_serial=cmd.serial;m.direct_result=CommentResult::Rejected;}
    if(w.media_active||w.offline_active.load()) {text(m.error,sizeof(m.error),"请先停止当前播放或下载");return;}
    if(query&&(!m.mid||m.account!=AccountState::SignedIn))fetchAccount(w,m);
    if(!m.mid||m.account!=AccountState::SignedIn) {
        if(!m.error[0])text(m.error,sizeof(m.error),"请先在我的页面登录");
        return;
    }
    if(!list&&(!mid||mid==m.mid||mid>9007199254740991ULL)) {
        text(m.error,sizeof(m.error),"私信对象无效");return;
    }
    if(query) {
        if(!w.native_aspect_known)(void)bridgeSupportsNativeAspect(w,m);
        char path[128];
        if(list) snprintf(path,sizeof(path),"/v1/dm/sessions?page=%d",cmd.page);
        else snprintf(path,sizeof(path),"/v1/dm/messages?mid=%llu&page=%d",static_cast<unsigned long long>(mid),cmd.page);
        int status=0;
        std::unique_ptr<cJSON,decltype(&cJSON_Delete)> root(request(w,m,path,HTTP_METHOD_GET,nullptr,false,ResponseLimit,18,&status),cJSON_Delete);
        if(!root) {
            if(status==404)text(m.error,sizeof(m.error),"请更新哔哩桥接服务以使用私信");
            return;
        }
        auto *data=cJSON_GetObjectItemCaseSensitive(root.get(),"data");
        auto *items=cJSON_GetObjectItemCaseSensitive(data,"items");
        if(safeId(number(data,"account_mid"))!=m.mid) {
            w.browse.clear();clearAccount(m,AccountState::Unknown);
            text(m.error,sizeof(m.error),"账号已切换，请刷新个人页");return;
        }
        if(!cJSON_IsArray(items)||cJSON_GetArraySize(items)>int(PageSize)||number(data,"page")!=cmd.page||
           (!list&&safeId(number(data,"mid"))!=mid)) {
            text(m.error,sizeof(m.error),"私信数据不匹配，请刷新");return;
        }
        void *mem=heap_caps_malloc(sizeof(DirectPage),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
        if(!mem){text(m.error,sizeof(m.error),"私信页面内存不足");return;}
        auto page=std::shared_ptr<DirectPage>(new(mem) DirectPage{},[](DirectPage *p){
            p->~DirectPage();heap_caps_free(p);
        });
        page->account=m.mid;page->peer=list?0:mid;page->page=cmd.page;page->more=flag(data,"has_more");
        text(page->name,sizeof(page->name),str(data,"name"));readPicture(page->avatar,data);
        page->pinned=directFlag(data,"pinned");page->muted=directFlag(data,"muted");
        if(directSequence(str(data,"latest_seq")))text(page->latest,sizeof(page->latest),str(data,"latest_seq"));
        cJSON *v;
        cJSON_ArrayForEach(v,items) {
            if(!cJSON_IsObject(v))continue;
            auto &row=page->rows[page->count];
            row.mid=list?safeId(number(v,"mid")):mid;
            if(!row.mid||row.mid==m.mid)continue;
            text(row.name,sizeof(row.name),str(v,"name"));text(row.text,sizeof(row.text),str(v,"text"));
            if(directSequence(str(v,"seq")))text(row.seq,sizeof(row.seq),str(v,"seq"));
            if(directSequence(str(v,"id")))text(row.id,sizeof(row.id),str(v,"id"));
            text(row.kind,sizeof(row.kind),str(v,"kind"));
            readPicture(row.picture,v,list?"avatar":"image");
            const auto *bv=str(v,"bvid");
            if(strlen(bv)==12&&!strncmp(bv,"BV",2)&&strspn(bv,"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789")==12)
                text(row.bvid,sizeof(row.bvid),bv);
            row.mine=flag(v,"mine");row.can_recall=row.mine&&row.id[0]&&flag(v,"can_recall");
            row.timestamp=static_cast<uint32_t>(std::clamp(number(v,"created_at"),0.0,4294967295.0));
            row.unread=static_cast<uint32_t>(std::clamp(number(v,"unread"),0.0,99999.0));
            row.pinned=directFlag(v,"pinned");row.muted=directFlag(v,"muted");
            ++page->count;
        }
        m.direct=std::move(page);
        return;
    }
    const auto page=m.direct;
    if(!page||page->account!=m.mid||page->peer!=mid||cmd.folder!=m.mid) {
        text(m.error,sizeof(m.error),"会话已变化，请重新打开");return;
    }
    const bool send=cmd.op==Op::DirectSend,recall=cmd.op==Op::DirectRecall,read=cmd.op==Op::DirectRead;
    const bool pin=cmd.value<2;
    bool permitted=false;
    if(send) permitted=cmd.text[0]&&strspn(cmd.text," \r\n\t")<strlen(cmd.text);
    else if(read)permitted=page->page==1&&directSequence(page->latest)&&!strcmp(page->latest,cmd.extra_ref);
    else if(recall&&m.dm_recall){
        for(unsigned j=0;j<page->count;j++)if(page->rows[j].can_recall&&!strcmp(page->rows[j].id,cmd.extra_ref))permitted=true;
    }else if(cmd.op==Op::DirectSetting&&m.dm_settings&&cmd.value>=0&&cmd.value<4) {
        const int old=pin?page->pinned:page->muted;
        permitted=old>=0&&old!=(cmd.value&1);
    }
    if(!permitted){text(m.error,sizeof(m.error),"当前操作已失效，请刷新会话");return;}
    auto *body=cJSON_CreateObject();
    bool ok=body&&cJSON_AddNumberToObject(body,"account_mid",double(m.mid))&&cJSON_AddNumberToObject(body,"mid",double(mid));
    if(send||recall) {
        uint32_t random[4];esp_fill_random(random,sizeof(random));
        char id[33];snprintf(id,sizeof(id),"%08x%08x%08x%08x",unsigned(random[0]),unsigned(random[1]),unsigned(random[2]),unsigned(random[3]));
        ok=ok&&cJSON_AddStringToObject(body,"request_id",id)&&cJSON_AddStringToObject(body,send?"text":"id",send?cmd.text:cmd.extra_ref);
    }else if(read)ok=ok&&cJSON_AddStringToObject(body,"seq",page->latest);
    else ok=ok&&cJSON_AddStringToObject(body,"action",pin?"pin":"mute")&&cJSON_AddBoolToObject(body,"value",cmd.value&1);
    if(!read)ok=ok&&cJSON_AddTrueToObject(body,"confirmed");
    char *payload=ok?cJSON_PrintUnformatted(body):nullptr;cJSON_Delete(body);
    if(!payload){text(m.error,sizeof(m.error),"私信请求编码失败");return;}
    int status=0;
    const char *path=send?"/v1/dm/send":read?"/v1/dm/read":recall?"/v1/dm/recall":"/v1/dm/settings";
    auto *root=request(w,m,path,HTTP_METHOD_POST,payload,false,8192,18,&status);
    cJSON_free(payload);
    auto *result=cJSON_GetObjectItemCaseSensitive(root,"data");
    const bool accepted=send?flag(result,"sent"):read?flag(result,"read"):recall?
        flag(result,"recalled")&&!strcmp(str(result,"id"),cmd.extra_ref):
        flag(result,"confirmed")&&!strcmp(str(result,"action"),pin?"pin":"mute")&&directFlag(result,"value")==int(cmd.value&1);
    if(root&&accepted) m.direct_result=CommentResult::Published;
    else if(status==409&&!strncmp(m.error,"dm_account_changed",18)){
        w.browse.clear();m.direct.reset();clearAccount(m,AccountState::Unknown);
        text(m.error,sizeof(m.error),"账号已切换，请刷新个人页");
    } else if(status==409&&(!strncmp(m.error,"dm_read_stale",13)||!strncmp(m.error,"dm_recall_stale",15)||
                           !strncmp(m.error,"dm_setting_unavailable",22))) {
        text(m.error,sizeof(m.error),"操作已失效，请刷新会话");
    } else if(status<400||status>=500||status==408||status==409) {
        m.direct_result=CommentResult::Unverified;
        text(m.error,sizeof(m.error),"结果待核对，请刷新会话，勿重复提交");
    }
    cJSON_Delete(root);
}
