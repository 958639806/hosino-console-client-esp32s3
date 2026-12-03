// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>

typedef enum {
    BILI_GESTURE_NONE,
    BILI_GESTURE_BRIGHTNESS,
    BILI_GESTURE_VOLUME,
    BILI_GESTURE_SEEK,
} BiliGestureTarget;

typedef enum {
    BILI_GESTURE_IDLE,
    BILI_GESTURE_PENDING,
    BILI_GESTURE_ACTIVE,
    BILI_GESTURE_BLOCKED,
} BiliGesturePhase;

typedef struct {
    BiliGestureTarget target;
    BiliGesturePhase phase;
    int x, y;
    int start_value, last_value, travel;
    bool can_seek;
} BiliPlaybackGesture;

typedef struct {
    BiliGestureTarget target;
    int value;
    bool changed;
} BiliGestureUpdate;

static inline int bili_player_gesture_clamp(BiliGestureTarget target, int value)
{
    const int minimum = target == BILI_GESTURE_BRIGHTNESS ? 20 : 0;
    return value < minimum ? minimum : value > 100 ? 100 : value;
}

static inline void bili_player_gesture_begin(BiliPlaybackGesture *gesture,
                                            int x, int y, int split_x, int bottom_reserved_y,
                                            int travel_pixels, int brightness, int volume, int seek_radius)
{
    gesture->target = x < split_x ? BILI_GESTURE_BRIGHTNESS : BILI_GESTURE_VOLUME;
    gesture->phase = y >= bottom_reserved_y ? BILI_GESTURE_BLOCKED : BILI_GESTURE_PENDING;
    gesture->x = x;
    gesture->y = y;
    gesture->can_seek = seek_radius > 0 && x >= split_x - seek_radius && x <= split_x + seek_radius;
    gesture->travel = travel_pixels > 0 ? travel_pixels : 1;
    gesture->start_value = bili_player_gesture_clamp(gesture->target,
        gesture->target == BILI_GESTURE_BRIGHTNESS ? brightness : volume);
    gesture->last_value = gesture->start_value;
}

static inline BiliGestureUpdate bili_player_gesture_move(BiliPlaybackGesture *gesture, int x, int y)
{
    enum { Slop = 14 };
    BiliGestureUpdate result = {BILI_GESTURE_NONE, 0, false};
    if (gesture->phase != BILI_GESTURE_PENDING && gesture->phase != BILI_GESTURE_ACTIVE) return result;

    const int dx = x - gesture->x;
    const int dy = gesture->y - y;
    const int horizontal = dx < 0 ? -dx : dx;
    const int vertical = dy < 0 ? -dy : dy;
    if (gesture->phase == BILI_GESTURE_PENDING) {
        if (horizontal < Slop && vertical < Slop) return result;
        if (vertical >= Slop && vertical * 3 >= horizontal * 4) {
            gesture->phase = BILI_GESTURE_ACTIVE;
        } else if (gesture->can_seek && horizontal >= Slop && horizontal * 3 >= vertical * 4) {
            gesture->phase = BILI_GESTURE_ACTIVE;
            gesture->target = BILI_GESTURE_SEEK;
            gesture->last_value = 0;
        } else {
            gesture->phase = BILI_GESTURE_BLOCKED;
            return result;
        }
    }

    const bool seeking = gesture->target == BILI_GESTURE_SEEK;
    const int displacement = seeking ? dx : dy;
    const int distance = displacement > Slop ? displacement - Slop :
                         displacement < -Slop ? displacement + Slop : 0;
    const int value = seeking ? distance : bili_player_gesture_clamp(gesture->target,
        gesture->start_value + distance * 100 / gesture->travel);
    result.target = gesture->target;
    result.value = value;
    result.changed = value != gesture->last_value;
    gesture->last_value = value;
    return result;
}

static inline void bili_player_gesture_cancel(BiliPlaybackGesture *gesture)
{
    gesture->target = BILI_GESTURE_NONE;
    gesture->phase = BILI_GESTURE_IDLE;
}

static inline bool bili_player_gesture_release(BiliPlaybackGesture *gesture)
{
    const bool tap = gesture->phase == BILI_GESTURE_PENDING;
    bili_player_gesture_cancel(gesture);
    return tap;
}
