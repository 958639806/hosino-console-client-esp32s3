// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <string_view>

namespace esp_brookesia::apps::ncm {
inline bool isVerificationPage(std::string_view url, size_t capacity) {
    if(url.empty()||url.size()>=capacity)return false;
    // qa-yyy.igame.163.com is the risk-notice host. Its generic 403 page
    // cannot complete an account challenge.
    if(url.rfind("https://music.163.com/",0)!=0&&url.rfind("https://aq.163.com/",0)!=0)return false;
    for(unsigned char c:url)if(c<=32||c>=127||c=='\\')return false;
    return true;
}
}
