#pragma once

#include <math.h>
#include <stdbool.h>

typedef struct {
    float gyro[3];   // degrees per second
    float accel[3];  // g, with +1 along the local upward axis at rest
} air_sample_t;

enum { AIR_BLOCK_SAMPLES = 12, AIR_BLOCK_COUNT = 5 };
typedef struct {
    float accel[3], gyro[3];
    bool stable;
} air_block_t;

typedef struct {
    unsigned count, blocks, next;
    float sum[6], low[6], high[6], gyro_squares[3];
    air_block_t recent[AIR_BLOCK_COUNT];
    float bias[3], gravity[3];
} air_calibration_t;

typedef struct {
    float up[3], fraction_x, fraction_y;
    bool have_up;
} air_pointer_t;

// Trim each block's extrema so an isolated I2C/sample spike does not reset the
// whole window. Gyro variance guards against oscillations that average to zero.
static inline bool air_calibrate(air_calibration_t *c, const air_sample_t *sample)
{
    for (int i = 0; i < 6; ++i) {
        float v = i < 3 ? sample->accel[i] : sample->gyro[i - 3];
        if (!c->count) {
            c->low[i] = c->high[i] = v;
            c->sum[i] = 0;
            if (i >= 3) c->gyro_squares[i-3] = 0;
        }
        if (v < c->low[i]) c->low[i] = v;
        if (v > c->high[i]) c->high[i] = v;
        c->sum[i] += v;
        if (i >= 3) c->gyro_squares[i-3] += v*v;
    }
    if (++c->count < AIR_BLOCK_SAMPLES) return false;
    c->count = 0;
    air_block_t *b = &c->recent[c->next];
    c->next = (c->next + 1) % AIR_BLOCK_COUNT;
    if (c->blocks < AIR_BLOCK_COUNT) ++c->blocks;
    const float inv = 1.0f / (AIR_BLOCK_SAMPLES - 2);
    float norm2 = 0;
    b->stable = true;
    for (int i = 0; i < 3; ++i) {
        const int j = i + 3;
        b->accel[i] = (c->sum[i] - c->low[i] - c->high[i])*inv;
        norm2 += b->accel[i]*b->accel[i];
        b->gyro[i] = (c->sum[j] - c->low[j] - c->high[j])*inv;
        float mean_square = (c->gyro_squares[i] - c->low[j]*c->low[j] - c->high[j]*c->high[j])*inv;
        if (fabsf(b->gyro[i]) > 10.5f || mean_square - b->gyro[i]*b->gyro[i] > 0.49f) b->stable = false;
    }
    // The board's stationary mean measured 0.887g in its current mounting.
    if (norm2 < 0.56f || norm2 > 1.56f) b->stable = false;
    if (!b->stable || c->blocks < AIR_BLOCK_COUNT) return false;
    float bias[3] = {0}, up[3] = {0};
    unsigned agree = 0;
    for (unsigned k = 0; k < AIR_BLOCK_COUNT; ++k) {
        const air_block_t *other = &c->recent[k];
        if (!other->stable) continue;
        float gravity_shift = 0, speed_shift = 0;
        for (int i = 0; i < 3; ++i) {
            float delta = b->accel[i] - other->accel[i];
            gravity_shift += delta*delta;
            delta = b->gyro[i] - other->gyro[i];
            speed_shift += delta*delta;
        }
        if (gravity_shift > 0.04f || speed_shift > 1.0f) continue;
        ++agree;
        for (int i = 0; i < 3; ++i) {
            bias[i] += other->gyro[i];
            up[i] += other->accel[i];
        }
    }
    if (agree < AIR_BLOCK_COUNT - 1) return false;
    for (int i = 0; i < 3; ++i) {
        c->bias[i] = bias[i] / agree;
        c->gravity[i] = up[i] / agree;
    }
    return true;
}

// Slow gravity correction keeps horizontal motion usable with the screen tilted.
static inline void air_update_up(air_pointer_t *p, const float accel[3])
{
    float norm2 = accel[0]*accel[0] + accel[1]*accel[1] + accel[2]*accel[2];
    if (norm2 < 0.56f || norm2 > 1.56f) return;
    const float inv = 1.0f / sqrtf(norm2);
    const float gain = p->have_up ? 0.125f : 1.0f;
    for (int i = 0; i < 3; ++i) p->up[i] += gain * (accel[i] * inv - p->up[i]);
    p->have_up = true;
}

static inline int air_axis_counts(float speed, float counts_per_degree, float seconds, float *fraction)
{
    const float dead_zone = 0.60f;
    float magnitude = fabsf(speed) - dead_zone;
    if (magnitude <= 0) return 0;
    float displacement = copysignf(magnitude * counts_per_degree * seconds, speed) + *fraction;
    int pixels = (int)displacement;
    *fraction = displacement - pixels;
    return pixels;
}

static inline void air_move(air_pointer_t *p, const float gyro[3], const float bias[3],
                            float seconds, float sensitivity, int *dx, int *dy)
{
    *dx = *dy = 0;
    if (!p->have_up || seconds <= 0 || seconds > 0.05f) {
        p->fraction_x = p->fraction_y = 0;
        return;
    }
    float rate_x = gyro[0] - bias[0];
    float yaw = rate_x*p->up[0] + (gyro[1] - bias[1])*p->up[1] + (gyro[2] - bias[2])*p->up[2];
    // Project the PCB's left/right (X) axis onto the horizontal plane so
    // horizontal turns do not move the pointer vertically on a rolled wrist.
    float horizontal2 = 1.0f - p->up[0]*p->up[0];
    float pitch = horizontal2 > 0.12f
        ? (rate_x - yaw*p->up[0]) / sqrtf(horizontal2) : 0;
    // Use one gain for both axes, so a diagonal sweep keeps its direction.
    const float speed = sqrtf(yaw*yaw + pitch*pitch);
    const float counts_per_degree = sensitivity * (11.0f + 0.50f * (speed < 70.0f ? speed : 70.0f));
    *dx = air_axis_counts(-yaw, counts_per_degree, seconds, &p->fraction_x);
    *dy = air_axis_counts(-pitch, counts_per_degree, seconds, &p->fraction_y);
}
