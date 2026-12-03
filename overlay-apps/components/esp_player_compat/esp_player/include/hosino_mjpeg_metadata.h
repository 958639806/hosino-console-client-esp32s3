/* SPDX-License-Identifier: Apache-2.0 */
#pragma once
#include <stdbool.h>
#include <stdint.h>

/* Explicit trusted bridge profiles only. Each tier can transpose its frame
 * envelope for portrait sources. Never replace nonzero container geometry,
 * infer from URL, or enable this for ordinary files/network media. */
static inline bool hosino_mjpeg_profile_valid(uint16_t w,uint16_t h,uint16_t fps)
{
    if (!w || !h || (w & 1U) || (h & 1U)) return false;
    const uint16_t longer = w > h ? w : h;
    const uint16_t shorter = w > h ? h : w;
    /* The client checks its selected tier; the decoder enforces the largest
     * supported geometry independently of the negotiated frame rate. */
    return longer <= 480 && shorter <= 270 &&
           (fps == 12 || fps == 15 || fps == 20 || fps == 24 || fps == 30);
}

/* A zero config field selects the original bridge's PCM16 mono rate. */
static inline uint32_t hosino_flv_pcm_rate(uint32_t requested)
{
    if (!requested) return 22050;
    if (requested == 11025 || requested == 22050 || requested == 44100) return requested;
    return 0;
}
static inline bool hosino_mjpeg_apply_metadata(bool managed,bool mjpeg,
        uint16_t hint_w,uint16_t hint_h,uint16_t hint_fps,
        uint16_t *w,uint16_t *h,uint16_t *fps)
{
    if(!managed||!mjpeg) return true;
    if(!hosino_mjpeg_profile_valid(hint_w,hint_h,hint_fps)||!w||!h||!fps) return false;
    if((*w&&*w!=hint_w)||(*h&&*h!=hint_h)||(*fps&&*fps!=hint_fps)) return false;
    if(!*w) *w=hint_w;
    if(!*h) *h=hint_h;
    if(!*fps) *fps=hint_fps;
    return true;
}
/* Decoder output can include the codec's up-to16-pixel row/block padding.
 * Reject a different picture size before allocating decoder-output blocks. */
static inline bool hosino_mjpeg_decoded_geometry(uint32_t w,uint32_t h,
        uint16_t hint_w,uint16_t hint_h,uint16_t hint_fps)
{
    return hosino_mjpeg_profile_valid(hint_w,hint_h,hint_fps)&&
           (w==hint_w||w==((hint_w+7U)&~7U)||w==((hint_w+15U)&~15U))&&
           (h==hint_h||h==((hint_h+7U)&~7U)||h==((hint_h+15U)&~15U));
}
