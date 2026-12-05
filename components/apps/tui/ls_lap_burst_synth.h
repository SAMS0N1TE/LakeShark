#ifndef LS_LAP_BURST_SYNTH_H
#define LS_LAP_BURST_SYNTH_H

#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define LS_BURST_SYNTH_RATE_HZ 100000u
#define LS_BURST_SYNTH_PEAK_TENTHS (-21)
#define LS_BURST_SYNTH_FLOOR_TENTHS (-391)

typedef struct {
    size_t pairs;
    size_t trigger_pair;
    bool truncated, has_carrier;
} ls_burst_synth_result_t;

/* Signed runs are in microseconds. A positive run is a mark. */
static inline ls_burst_synth_result_t ls_burst_synth(
    const int32_t *runs, size_t count, bool fsk, uint32_t deviation_hz,
    size_t pre_pairs, uint32_t max_ms, int8_t *iq, size_t capacity_pairs)
{
    ls_burst_synth_result_t result = {0};
    if (!runs || count < 2 || !iq || !capacity_pairs) return result;

    size_t limit = capacity_pairs;
    uint64_t time_limit = (uint64_t)max_ms * (LS_BURST_SYNTH_RATE_HZ / 1000u);
    if (max_ms && time_limit < limit) limit = (size_t)time_limit;
    if (pre_pairs >= limit) {
        pre_pairs = limit - 1;
        result.truncated = true;
    }

    /* An idle pair has magnitude sqrt(2), about -39 dBFS. */
    uint32_t noise = 1;
    float re = 100.0f, im = 0.0f, cs = 1.0f, sn = 0.0f;
    if (fsk) {
        float step = 6.28318530718f * (deviation_hz ? deviation_hz : 25000u)
                     / LS_BURST_SYNTH_RATE_HZ;
        cs = cosf(step);
        sn = sinf(step);
    }

    uint64_t elapsed_us = 0;
    for (size_t run = 0; run <= count; ++run) {
        bool active = run != 0;
        bool mark = active && runs[run - 1] > 0;
        if (active) {
            int64_t duration = runs[run - 1];
            elapsed_us += (uint64_t)(duration < 0 ? -duration : duration);
        }
        /* Round cumulative boundaries so short runs do not accumulate drift. */
        uint64_t end = pre_pairs + (elapsed_us + 5u) / 10u;
        if (elapsed_us > (uint64_t)(limit - pre_pairs) * 10u) {
            end = limit;
            result.truncated = true;
        }
        if (active && (mark || fsk) && result.pairs < end) result.has_carrier = true;
        while (result.pairs < end) {
            int8_t *pair = iq + 2 * result.pairs++;
            if (active && fsk) {
                float s = mark ? sn : -sn;
                float next_re = re * cs - im * s;
                im = re * s + im * cs;
                re = next_re;
                pair[0] = (int8_t)lroundf(re);
                pair[1] = (int8_t)lroundf(im);
            } else if (mark) {
                pair[0] = 100;
                pair[1] = 0;
            } else {
                noise = noise * 1664525u + 1013904223u;
                pair[0] = noise & 0x80000000u ? 1 : -1;
                pair[1] = noise & 0x40000000u ? 1 : -1;
            }
        }
        if (result.pairs == limit && result.truncated) break;
    }
    result.trigger_pair = pre_pairs;
    if (result.pairs == pre_pairs) result.pairs = 0;
    return result;
}

#endif
