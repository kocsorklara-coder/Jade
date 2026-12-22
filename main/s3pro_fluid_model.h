#ifndef S3PRO_FLUID_MODEL_H
#define S3PRO_FLUID_MODEL_H

// Pure, bounded carousel geometry and gesture state. No wallet or button events.
#include <stdbool.h>
#include <stdint.h>
#define S3PRO_FLUID_COUNT 5
#define S3PRO_FLUID_UNIT 1024
#define S3PRO_FLUID_CYCLE (S3PRO_FLUID_COUNT * S3PRO_FLUID_UNIT)

typedef struct {
    int pos, target, start_pos, start_x, start_y, last_x, velocity;
    uint32_t last_ms;
    bool dragging, moved;
} s3pro_fluid_model_t;

static inline int s3pro_fluid_abs(int n) { return n < 0 ? -n : n; }
static inline int s3pro_fluid_wrap(int n)
{
    n %= S3PRO_FLUID_COUNT;
    return n < 0 ? n + S3PRO_FLUID_COUNT : n;
}
static inline int s3pro_fluid_round(int n)
{
    return n >= 0 ? (n + S3PRO_FLUID_UNIT / 2) / S3PRO_FLUID_UNIT
                  : -((-n + S3PRO_FLUID_UNIT / 2) / S3PRO_FLUID_UNIT);
}
static inline bool s3pro_fluid_settled(const s3pro_fluid_model_t* m)
{
    return !m->dragging && m->pos == m->target;
}
static inline void s3pro_fluid_normalize(s3pro_fluid_model_t* m)
{
    if (s3pro_fluid_settled(m)) {
        m->pos = m->target = s3pro_fluid_wrap(s3pro_fluid_round(m->pos)) * S3PRO_FLUID_UNIT;
    }
}
static inline void s3pro_fluid_step(s3pro_fluid_model_t* m, int dir)
{
    if (!m->dragging) {
        // Bound repeated physical presses without losing wraparound.
        if (s3pro_fluid_abs(m->target - m->pos) < 3 * S3PRO_FLUID_UNIT) {
            m->target += dir * S3PRO_FLUID_UNIT;
        }
    }
}
static inline void s3pro_fluid_begin(s3pro_fluid_model_t* m, int x, int y, uint32_t ms)
{
    m->dragging = true;
    m->moved = m->pos != m->target; // touching a moving card brakes; never opens it
    m->start_pos = m->pos;
    m->start_x = m->last_x = x;
    m->start_y = y;
    m->last_ms = ms;
    m->velocity = 0;
}
static inline void s3pro_fluid_drag(s3pro_fluid_model_t* m, int x, int y, uint32_t ms, int pitch)
{
    if (!m->dragging) { return; }
    const int dx = x - m->start_x, dy = y - m->start_y;
    if (s3pro_fluid_abs(dx) > 12 || s3pro_fluid_abs(dy) > 12) { m->moved = true; }
    const uint32_t elapsed = ms - m->last_ms;
    if (elapsed >= 10 && x != m->last_x) {
        m->velocity = elapsed <= 150 ? (x - m->last_x) * 1000 / (int)elapsed : 0;
        m->last_ms = ms;
        m->last_x = x;
    } else if (elapsed > 120) { m->velocity = 0; }
    if (m->moved) { m->pos = m->start_pos - dx * S3PRO_FLUID_UNIT / pitch; }
}
// Returns true only for a stationary tap on the center card. Side taps scroll.
static inline bool s3pro_fluid_release(s3pro_fluid_model_t* m, int x, uint32_t ms, int center, int pitch)
{
    if (!m->dragging) { return false; }
    m->dragging = false;
    const int dx = x - m->start_x;
    int target = s3pro_fluid_round(m->pos);
    if (m->moved) {
        int projected = m->pos;
        if (s3pro_fluid_abs(dx) > 24 && ms - m->last_ms <= 120) {
            int extra = m->velocity * S3PRO_FLUID_UNIT / pitch / 5;
            if (extra > S3PRO_FLUID_UNIT) { extra = S3PRO_FLUID_UNIT; }
            if (extra < -S3PRO_FLUID_UNIT) { extra = -S3PRO_FLUID_UNIT; }
            projected -= extra;
        }
        target = s3pro_fluid_round(projected);
        if (s3pro_fluid_abs(dx) > 24 && target == s3pro_fluid_round(m->start_pos)) {
            target += dx < 0 ? 1 : -1;
        }
    } else if (x < center - pitch / 2) {
        --target;
    } else if (x > center + pitch / 2) {
        ++target;
    } else if (m->pos == m->target) {
        return true;
    }
    m->target = target * S3PRO_FLUID_UNIT;
    return false;
}
static inline void s3pro_fluid_cancel(s3pro_fluid_model_t* m)
{
    m->dragging = false;
    m->target = s3pro_fluid_round(m->pos) * S3PRO_FLUID_UNIT;
    s3pro_fluid_normalize(m);
}
static inline bool s3pro_fluid_tick(s3pro_fluid_model_t* m)
{
    if (m->dragging || m->pos == m->target) { return false; }
    int d = m->target - m->pos;
    m->pos += s3pro_fluid_abs(d) <= 24 ? d : d * 2 / 5;
    s3pro_fluid_normalize(m);
    return true;
}
#endif
