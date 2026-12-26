#ifndef TWATCH_TIME_POLICY_H
#define TWATCH_TIME_POLICY_H
#include <stdbool.h>
#include <stdint.h>

#define TWATCH_RTC_MIN_EPOCH UINT32_C(1577836800)
#define TWATCH_RTC_MAX_EPOCH UINT32_C(4102444799)
#define TWATCH_TIME_MAX_DRIFT UINT32_C(120)
#define TWATCH_TIME_BACKWARD_TOLERANCE UINT32_C(2)

typedef enum {
    TWATCH_TIME_REJECT_RANGE,
    TWATCH_TIME_REVIEW,
    TWATCH_TIME_INITIAL,
    TWATCH_TIME_FINE
} twatch_time_decision_t;

static inline bool twatch_time_valid(uint64_t epoch)
{
    return epoch >= TWATCH_RTC_MIN_EPOCH && epoch <= TWATCH_RTC_MAX_EPOCH;
}

// RTC is an independent drift anchor once established. A remote fine sync
// never rewrites it, preventing repeated remote steps from ratcheting it away.
// The persisted marker is a lower bound, not a trusted wall-clock timestamp.
static inline twatch_time_decision_t twatch_time_policy(uint64_t candidate, uint64_t now,
    uint32_t rtc, uint32_t marker)
{
    if (!twatch_time_valid(candidate)) { return TWATCH_TIME_REJECT_RANGE; }
    if (twatch_time_valid(marker) && candidate < marker) { return TWATCH_TIME_REVIEW; }
    if (twatch_time_valid(now) && candidate < now && now - candidate > TWATCH_TIME_BACKWARD_TOLERANCE) {
        return TWATCH_TIME_REVIEW;
    }
    const bool rtc_valid = twatch_time_valid(marker) && twatch_time_valid(rtc) && rtc >= marker;
    if (rtc_valid) {
        const uint64_t diff = candidate >= rtc ? candidate - rtc : rtc - candidate;
        return diff <= TWATCH_TIME_MAX_DRIFT ? TWATCH_TIME_FINE : TWATCH_TIME_REVIEW;
    }
    // Only bootstrap remotely if neither a validated RTC nor valid system
    // clock exists. A failed RTC while running requires local review.
    return twatch_time_valid(now) ? TWATCH_TIME_REVIEW : TWATCH_TIME_INITIAL;
}

static inline bool twatch_time_leap(unsigned year)
{
    return year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
}

static inline unsigned twatch_time_days(unsigned year, unsigned month)
{
    static const uint8_t days[] = {31,28,31,30,31,30,31,31,30,31,30,31};
    return month >= 1 && month <= 12 ? days[month-1] + (month == 2 && twatch_time_leap(year)) : 0;
}

static inline bool twatch_time_calendar(unsigned year, unsigned month, unsigned day,
    unsigned hour, unsigned minute, uint64_t* epoch)
{
    if (!epoch || year < 2020 || year > 2099 || !day || day > twatch_time_days(year, month)
        || hour > 23 || minute > 59) { return false; }
    uint64_t days = 0;
    for (unsigned y = 1970; y < year; ++y) { days += 365 + twatch_time_leap(y); }
    for (unsigned m = 1; m < month; ++m) { days += twatch_time_days(year, m); }
    *epoch = (days + day - 1) * 86400 + hour * 3600 + minute * 60;
    return twatch_time_valid(*epoch);
}
#endif
