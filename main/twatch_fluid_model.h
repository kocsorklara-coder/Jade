#ifndef TWATCH_FLUID_MODEL_H
#define TWATCH_FLUID_MODEL_H

// Pure, bounded carousel geometry and gesture state. No wallet or button events.
#include <stdbool.h>
#include <stdint.h>
#define TWATCH_FLUID_COUNT 4
#define TWATCH_FLUID_UNIT 1024
#define TWATCH_FLUID_CYCLE (TWATCH_FLUID_COUNT * TWATCH_FLUID_UNIT)

typedef struct {
    int pos, target, start_pos, start_x, start_y, last_x, velocity;
    uint32_t last_ms;
    bool dragging, moved;
} twatch_fluid_model_t;

static inline int twatch_fluid_abs(int n) { return n < 0 ? -n : n; }
static inline int twatch_fluid_wrap(int n)
{
    n %= TWATCH_FLUID_COUNT;
    return n < 0 ? n + TWATCH_FLUID_COUNT : n;
}
static inline int twatch_fluid_round(int n)
{
    return n >= 0 ? (n + TWATCH_FLUID_UNIT / 2) / TWATCH_FLUID_UNIT
                  : -((-n + TWATCH_FLUID_UNIT / 2) / TWATCH_FLUID_UNIT);
}
static inline bool twatch_fluid_settled(const twatch_fluid_model_t* m)
{
    return !m->dragging && m->pos == m->target;
}
static inline void twatch_fluid_normalize(twatch_fluid_model_t* m)
{
    if (twatch_fluid_settled(m)) {
        m->pos = m->target = twatch_fluid_wrap(twatch_fluid_round(m->pos)) * TWATCH_FLUID_UNIT;
    }
}
static inline void twatch_fluid_step(twatch_fluid_model_t* m, int dir)
{
    if (!m->dragging) {
        // Bound repeated physical presses without losing wraparound.
        if (twatch_fluid_abs(m->target - m->pos) < 3 * TWATCH_FLUID_UNIT) {
            m->target += dir * TWATCH_FLUID_UNIT;
        }
    }
}
static inline void twatch_fluid_begin(twatch_fluid_model_t* m, int x, int y, uint32_t ms)
{
    m->dragging = true;
    m->moved = m->pos != m->target; // touching a moving card brakes; never opens it
    m->start_pos = m->pos;
    m->start_x = m->last_x = x;
    m->start_y = y;
    m->last_ms = ms;
    m->velocity = 0;
}
static inline void twatch_fluid_drag(twatch_fluid_model_t* m, int x, int y, uint32_t ms, int pitch)
{
    if (!m->dragging) { return; }
    const int dx = x - m->start_x, dy = y - m->start_y;
    if (twatch_fluid_abs(dx) > 12 || twatch_fluid_abs(dy) > 12) { m->moved = true; }
    const uint32_t elapsed = ms - m->last_ms;
    if (elapsed >= 10 && x != m->last_x) {
        m->velocity = elapsed <= 150 ? (x - m->last_x) * 1000 / (int)elapsed : 0;
        m->last_ms = ms;
        m->last_x = x;
    } else if (elapsed > 120) { m->velocity = 0; }
    if (m->moved) { m->pos = m->start_pos - dx * TWATCH_FLUID_UNIT / pitch; }
}
// Returns true only for a stationary tap on the center card. Side taps scroll.
static inline bool twatch_fluid_release(twatch_fluid_model_t* m, int x, uint32_t ms, int center, int pitch)
{
    if (!m->dragging) { return false; }
    m->dragging = false;
    const int dx = x - m->start_x;
    int target = twatch_fluid_round(m->pos);
    if (m->moved) {
        int projected = m->pos;
        if (twatch_fluid_abs(dx) > 24 && ms - m->last_ms <= 120) {
            int extra = m->velocity * TWATCH_FLUID_UNIT / pitch / 5;
            if (extra > TWATCH_FLUID_UNIT) { extra = TWATCH_FLUID_UNIT; }
            if (extra < -TWATCH_FLUID_UNIT) { extra = -TWATCH_FLUID_UNIT; }
            projected -= extra;
        }
        target = twatch_fluid_round(projected);
        if (twatch_fluid_abs(dx) > 24 && target == twatch_fluid_round(m->start_pos)) {
            target += dx < 0 ? 1 : -1;
        }
    } else if (x < center - pitch / 2) {
        --target;
    } else if (x > center + pitch / 2) {
        ++target;
    } else if (m->pos == m->target) {
        return true;
    }
    m->target = target * TWATCH_FLUID_UNIT;
    return false;
}
static inline void twatch_fluid_cancel(twatch_fluid_model_t* m)
{
    m->dragging = false;
    m->target = twatch_fluid_round(m->pos) * TWATCH_FLUID_UNIT;
    twatch_fluid_normalize(m);
}
static inline bool twatch_fluid_tick(twatch_fluid_model_t* m)
{
    if (m->dragging || m->pos == m->target) { return false; }
    int d = m->target - m->pos;
    m->pos += twatch_fluid_abs(d) <= 24 ? d : d * 2 / 5;
    twatch_fluid_normalize(m);
    return true;
}
#endif
