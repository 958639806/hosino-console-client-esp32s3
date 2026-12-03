// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <algorithm>
#include <cstdint>

namespace esp_brookesia::apps::ncm::glyph {
inline int to20(int value) {
    return (value*5+(value<0?-2:2))/4;
}

// The existing 16px mask occupies the start of LVGL's larger 20px buffer.
// Expand right-to-left, then bottom-to-top so unread pixels survive both passes.
inline void expandMask(uint8_t *data,int srcW,int srcH,int srcStride,int dstW,int dstH,int dstStride) {
    auto step=[](int from,int to){return to>1?((from-1)*65536+(to-1)/2)/(to-1):0;};
    auto blend=[](int a,int b,int weight){return uint8_t((a*(256-weight)+b*weight+128)>>8);};
    const int dx=step(srcW,dstW),dy=step(srcH,dstH);
    for(int y=srcH-1;y>=0;--y){
        const uint8_t *src=data+y*srcStride;
        uint8_t *dst=data+y*dstStride;
        for(int x=dstW-1;x>=0;--x){
            const int pos=std::min((dx*x+128)>>8,(srcW-1)*256);
            dst[x]=blend(src[pos>>8],src[(pos+255)>>8],pos&255);
        }
    }
    for(int y=dstH-1;y>=0;--y){
        const int pos=std::min((dy*y+128)>>8,(srcH-1)*256);
        const uint8_t *above=data+(pos>>8)*dstStride;
        const uint8_t *below=data+((pos+255)>>8)*dstStride;
        uint8_t *dst=data+y*dstStride;
        for(int x=0;x<dstW;++x)dst[x]=blend(above[x],below[x],pos&255);
    }
}
} // namespace esp_brookesia::apps::ncm::glyph
