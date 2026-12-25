/* A made-up 2.4 GHz band for WIFI ENERGY's test and for its pictures: what a
   narrow receiver would read at a time and a frequency. Nothing from the air. */
#ifndef AIR24_H
#define AIR24_H
#include <math.h>
#include <stdint.h>

typedef struct {
    struct { int ch; float dbm, duty; } wifi[6];
    float ble_dbm; int ble;             /* advertisers, ten calls a second each */
    float hop_dbm, hop_duty;            /* a hopping link */
    float oven_dbm, oven_from, oven_to; int oven_hz;
    float still_dbm, still_lo, still_hi;        /* never stops */
    float burst_dbm, burst_mhz, burst_duty;     /* somebody unknown, 4 MHz wide */
    float quiet;
} air24_t;

static inline float air24_dice(uint32_t a, uint32_t b)
{
    uint32_t x = a * 2654435761u ^ (b * 40503u + 977u);
    x ^= x >> 15; x *= 2246822519u; x ^= x >> 13; x *= 3266489917u; x ^= x >> 16;
    return (float)(x >> 8) / 16777216.0f;
}
static inline float air24_max(float a, float b) { return a > b ? a : b; }
static inline float air24_at(const air24_t *a, double t, float mhz)
{
    const uint32_t ms = (uint32_t)(t * 1000);
    float v = a->quiet + 3 * air24_dice((uint32_t)(t * 9000), (uint32_t)(mhz * 2)) - 1.5f;
    for (int i = 0; i < 6; i++) {
        if (!a->wifi[i].ch) continue;
        const float off = fabsf(mhz - (2407 + 5 * (float)a->wifi[i].ch));
        const float down = off < 8.6f ? 0 : off < 11 ? (off - 8.6f) * 9 : off < 22 ? 22 + (off - 11) * 1.6f : 99;
        const float busy = a->wifi[i].duty * (0.4f + 1.2f * air24_dice((uint32_t)(t / 3), 70u + (uint32_t)i));
        if (air24_dice(ms / 2, 100u + (uint32_t)i) < busy) v = air24_max(v, a->wifi[i].dbm - down + 5 * air24_dice(ms, 200u + (uint32_t)i));
    }
    static const float ADV[3] = { 2402, 2426, 2480 };
    for (int k = 0; k < 3; k++) if (fabsf(mhz - ADV[k]) < 0.6f)
        for (int i = 0; i < a->ble; i++) {
            const uint32_t turn = (uint32_t)(t * 10 + 0.13 * i);
            const double at = t * 10 + 0.13 * i - turn, from = 0.8 * air24_dice(turn, 300u + (uint32_t)i) + 0.008 * k;
            if (at >= from && at < from + 0.004) v = air24_max(v, a->ble_dbm - 4 * (float)i);
        }
    if (a->hop_duty > 0) {
        const uint32_t s = (uint32_t)(t * 1600);
        if (air24_dice(s, 400) < a->hop_duty && fabsf(2402 + (float)(int)(79 * air24_dice(s, 401)) - mhz) < 0.6f) v = air24_max(v, a->hop_dbm);
    }
    if (a->oven_hz) {
        const double turn = t * a->oven_hz, p = turn - floor(turn);
        const float mid = 2456 + 6 * sinf((float)t * 0.7f);
        if (p < 0.47 && mhz > a->oven_from && mhz < a->oven_to) v = air24_max(v, a->oven_dbm - fabsf(mhz - mid) * 0.9f + 8 * air24_dice(ms, 500));
    }
    if (a->still_dbm < 0 && mhz > a->still_lo && mhz < a->still_hi) v = air24_max(v, a->still_dbm + 2 * air24_dice(ms, 600));
    if (a->burst_duty > 0 && fabsf(mhz - a->burst_mhz) < 2.6f && air24_dice(ms / 4, 700) < a->burst_duty) v = air24_max(v, a->burst_dbm);
    return v;
}
/* The strongest reading of a look of 2 ms, in tenths; when: the time it was read. */
static inline int air24_look(const air24_t *a, double t, float mhz, double *when)
{
    float v = -200;
    for (int i = 0; i < 16; i++) {
        const double at = t + i * 0.000125;
        const float r = air24_at(a, at, mhz);
        if (r > v) { v = r; if (when) *when = at; }
    }
    return (int)(v * 10);
}
#endif
