// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>

typedef enum {
    HOSINO_GESTURE_NONE,
    HOSINO_GESTURE_BRIGHTNESS,
    HOSINO_GESTURE_VOLUME,
    HOSINO_GESTURE_SEEK,
} HosinoGestureTarget;

typedef enum {
    HOSINO_GESTURE_IDLE,
    HOSINO_GESTURE_PENDING,
    HOSINO_GESTURE_ACTIVE,
    HOSINO_GESTURE_BLOCKED,
} HosinoGesturePhase;

typedef struct {
    HosinoGestureTarget target;
    HosinoGesturePhase phase;
    int x, y;
    int start_value, last_value, travel;
    bool can_seek;
} HosinoPlaybackGesture;

typedef struct {
    HosinoGestureTarget target;
    int value;
    bool changed;
} HosinoGestureUpdate;

static inline int hosino_player_gesture_clamp(HosinoGestureTarget target, int value)
{
    const int minimum = target == HOSINO_GESTURE_BRIGHTNESS ? 20 : 0;
    return value < minimum ? minimum : value > 100 ? 100 : value;
}

static inline void hosino_player_gesture_begin(HosinoPlaybackGesture *gesture,
                                            int x, int y, int split_x, int bottom_reserved_y,
                                            int travel_pixels, int brightness, int volume, int seek_radius)
{
    gesture->target = x < split_x ? HOSINO_GESTURE_BRIGHTNESS : HOSINO_GESTURE_VOLUME;
    gesture->phase = y >= bottom_reserved_y ? HOSINO_GESTURE_BLOCKED : HOSINO_GESTURE_PENDING;
    gesture->x = x;
    gesture->y = y;
    gesture->can_seek = seek_radius > 0 && x >= split_x - seek_radius && x <= split_x + seek_radius;
    gesture->travel = travel_pixels > 0 ? travel_pixels : 1;
    gesture->start_value = hosino_player_gesture_clamp(gesture->target,
        gesture->target == HOSINO_GESTURE_BRIGHTNESS ? brightness : volume);
    gesture->last_value = gesture->start_value;
}

static inline HosinoGestureUpdate hosino_player_gesture_move(HosinoPlaybackGesture *gesture, int x, int y)
{
    enum { Slop = 14 };
    HosinoGestureUpdate result = {HOSINO_GESTURE_NONE, 0, false};
    if (gesture->phase != HOSINO_GESTURE_PENDING && gesture->phase != HOSINO_GESTURE_ACTIVE) return result;

    const int dx = x - gesture->x;
    const int dy = gesture->y - y;
    const int horizontal = dx < 0 ? -dx : dx;
    const int vertical = dy < 0 ? -dy : dy;
    if (gesture->phase == HOSINO_GESTURE_PENDING) {
        if (horizontal < Slop && vertical < Slop) return result;
        if (vertical >= Slop && vertical * 3 >= horizontal * 4) {
            gesture->phase = HOSINO_GESTURE_ACTIVE;
        } else if (gesture->can_seek && horizontal >= Slop && horizontal * 3 >= vertical * 4) {
            gesture->phase = HOSINO_GESTURE_ACTIVE;
            gesture->target = HOSINO_GESTURE_SEEK;
            gesture->last_value = 0;
        } else {
            gesture->phase = HOSINO_GESTURE_BLOCKED;
            return result;
        }
    }

    const bool seeking = gesture->target == HOSINO_GESTURE_SEEK;
    const int displacement = seeking ? dx : dy;
    const int distance = displacement > Slop ? displacement - Slop :
                         displacement < -Slop ? displacement + Slop : 0;
    const int value = seeking ? distance : hosino_player_gesture_clamp(gesture->target,
        gesture->start_value + distance * 100 / gesture->travel);
    result.target = gesture->target;
    result.value = value;
    result.changed = value != gesture->last_value;
    gesture->last_value = value;
    return result;
}

static inline void hosino_player_gesture_cancel(HosinoPlaybackGesture *gesture)
{
    gesture->target = HOSINO_GESTURE_NONE;
    gesture->phase = HOSINO_GESTURE_IDLE;
}

static inline bool hosino_player_gesture_release(HosinoPlaybackGesture *gesture)
{
    const bool tap = gesture->phase == HOSINO_GESTURE_PENDING;
    hosino_player_gesture_cancel(gesture);
    return tap;
}
