// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "dy_media.h"

enum { DY_PORTRAIT_W = 240, DY_PORTRAIT_H = 426 };

/* Fixed 6:5 horizontal downsample in RGB565, no temporary rows or lookup
 * allocation. In each six-pixel group, four output centres are closest to
 * one source, and the middle centre falls exactly between two pixels.
 * Average those two without carry between packed colour channels.
 * The nearest source row is calculated once per line, preserving both edges.
 * Buffers must be distinct and tightly packed. */
static inline void dy_feed_fit_rgb565(uint16_t *dst, const uint16_t *src)
{
    for (unsigned y = 0; y < DY_FEED_H; ++y) {
        const unsigned sy = (2 * y + 1) * DY_PORTRAIT_H / (2 * DY_FEED_H);
        const uint16_t *p = src + sy * DY_PORTRAIT_W;
        for (unsigned x = 0; x < DY_FEED_W / 5; ++x, p += 6, dst += 5) {
            const unsigned a = p[2], b = p[3];
            dst[0] = p[0];
            dst[1] = p[1];
            dst[2] = (uint16_t)((a & b) + (((a ^ b) & 0xf7deu) >> 1));
            dst[3] = p[4];
            dst[4] = p[5];
        }
    }
}
