// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <cmath>
#include <cstdint>
#include <cstring>
#include "CloudMusicJson.hpp"

namespace esp_brookesia::apps::ncm::web {
constexpr unsigned Rates[]={128000,192000,320000,999000};
enum class Access { Unknown, Denied, Full, Preview, LowerQuality };

inline bool numeric(Node field) {
    if(field.type()!=JSMN_PRIMITIVE)return false;
    const char first=field.doc->bytes[field.doc->tokens[field.i].start];
    return first=='-' || (first>='0' && first<='9');
}
inline uint32_t durationMs(double value) {
    return value>0 && value<=UINT32_MAX ? static_cast<uint32_t>(value) : 0;
}
inline uint32_t previewLength(Node start,Node end,double scale) {
    if(!numeric(start) || !numeric(end))return 0;
    const double first=start.number(),last=end.number();
    if(first<0 || last<=first || last*scale>86400000.)return 0;
    return durationMs(std::round(last*scale)-std::round(first*scale));
}
inline Access permission(Node reply,uint64_t id,unsigned rate) {
    const Node rights=reply.field("privileges").at(0);
    if(number(reply,"code")!=200 || number(rights,"id")!=id ||
       !numeric(rights.field("st")) || !numeric(rights.field("pl")))return Access::Unknown;
    if(number(rights,"st")!=0)return Access::Denied;
    const auto maxRate=number(rights,"pl");
    if(maxRate>=rate)return Access::Full;
    if(maxRate>0)return Access::LowerQuality;
    const Node trial=rights.field("freeTrialPrivilege");
    if(trial.field("resConsumable").yes() && trial.field("userConsumable").yes())return Access::Preview;
    return Access::Denied;
}

inline bool supportedQuality(Node song,unsigned quality,const char *name) {
    if(quality>=sizeof(Rates)/sizeof(Rates[0]))return false;
    const char *type=str(song,"type");
    if(strcmp(type,"mp3") && strcmp(type,"flac"))return false;
    const char *level=str(song,"level");
    if(*level)return !strcmp(name,level);
    if(quality==3)return !strcmp(type,"flac");
    return !strcmp(type,"mp3") && std::abs(number(song,"br")-Rates[quality])<1500;
}
}
