// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <memory>
#include "cJSON.h"
#include "esp_heap_caps.h"
#define JSMN_STATIC
#define JSMN_STRICT
#define JSMN_PARENT_LINKS
// https://github.com/zserge/jsmn/blob/v1.1.0/jsmn.h (MIT, notice in the header).
#include "vendor/jsmn.h"

namespace esp_brookesia::apps::ncm {
// A paged playlist includes metadata for many unshown tracks. Index the original
// PSRAM buffer in PSRAM, without allocating individual DOM nodes in DMA-capable RAM.
struct Document {
    char *bytes=nullptr;
    jsmntok_t *tokens=nullptr;
    int count=0;
    ~Document(){heap_caps_free(tokens);heap_caps_free(bytes);}
    bool parse(size_t len) {
        jsmn_parser parser;jsmn_init(&parser);
        count=jsmn_parse(&parser,bytes,len,nullptr,0);
        if(count<1||count>40000)return false;
        tokens=static_cast<jsmntok_t *>(heap_caps_malloc(sizeof(*tokens)*count,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
        jsmn_init(&parser);
        return tokens&&jsmn_parse(&parser,bytes,len,tokens,count)==count&&tokens[0].type==JSMN_OBJECT;
    }
};
struct Node {
    Document *doc=nullptr;
    int i=-1;
    explicit operator bool()const{return doc&&i>=0&&i<doc->count;}
    jsmntype_t type()const{return *this?doc->tokens[i].type:JSMN_UNDEFINED;}
    int size()const{return *this?doc->tokens[i].size:0;}
    int end()const {
        auto *first=doc->tokens+i+1;
        auto *past=std::lower_bound(first,doc->tokens+doc->count,doc->tokens[i].end,
            [](const jsmntok_t &t,int pos){return t.start<pos;});
        return int(past-doc->tokens);
    }
    Node field(const char *key)const {
        if(type()!=JSMN_OBJECT)return {};
        const size_t n=strlen(key);
        int k=i+1;
        for(int child=0;child<size()&&k+1<doc->count;++child){
            const auto &t=doc->tokens[k];
            Node value{doc,k+1};
            if(t.type==JSMN_STRING&&size_t(t.end-t.start)==n&&!memcmp(doc->bytes+t.start,key,n))return value;
            k=value.end();
        }
        return {};
    }
    Node at(int index)const {
        if(type()!=JSMN_ARRAY||index<0||index>=size())return {};
        Node item{doc,i+1};
        for(int n=0;n<index;++n)item.i=item.end();
        return item;
    }
    const char *string()const {
        if(type()!=JSMN_STRING)return "";
        const auto &t=doc->tokens[i];char *s=doc->bytes+t.start;
        // Decode escapes only on the few selected leaf strings. Keep token offsets intact.
        if(doc->bytes[t.end]&&memchr(s,'\\',t.end-t.start)){
            auto *j=cJSON_ParseWithLength(s-1,t.end-t.start+2);
            if(!j||!cJSON_IsString(j)){cJSON_Delete(j);return "";}
            memmove(s,j->valuestring,strlen(j->valuestring)+1);cJSON_Delete(j);
        }
        doc->bytes[t.end]=0;return s;
    }
    double number()const{return type()==JSMN_PRIMITIVE?strtod(doc->bytes+doc->tokens[i].start,nullptr):0;}
    bool yes()const{return type()==JSMN_PRIMITIVE&&doc->bytes[doc->tokens[i].start]=='t';}
};
using Json=std::unique_ptr<Document>;
inline Node root(const Json &j){return {j.get(),0};}
inline const char *str(Node n,const char *k){return n.field(k).string();}
inline double number(Node n,const char *k){return n.field(k).number();}
}
