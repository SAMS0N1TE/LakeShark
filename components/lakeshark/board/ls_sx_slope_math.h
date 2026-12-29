#ifndef LS_SX_SLOPE_MATH_H
#define LS_SX_SLOPE_MATH_H

#include <stdbool.h>
#include <stdint.h>

enum { SX_SLOPE_RATE = 15625, SX_SLOPE_TICK_US = 64 };
enum { SX_SLOPE_P25_BW = 29300, SX_SLOPE_P25_OFFSET = 15515 };
enum { SX_SLOPE_RING_PAIRS = 2048, SX_SLOPE_GAP_TAG = 4096 };

typedef struct {
    int16_t pair[2];
} sx_slope_slot_t;

typedef struct {
    int32_t baseline;
    bool gated;
} sx_slope_math_t;

/* GetRssiInst gives unsigned negative half-dBm. Center the observed slope
   with a slow DC filter. A nominal 1000 Hz/dB edge gain puts an uncalibrated
   reading on the discriminator scale of 65536 counts per 31250 Hz. */
static inline __attribute__((always_inline)) void sx_slope_pair(sx_slope_math_t *state, uint8_t raw,
                                 int offset, bool p25, int16_t out[2])
{
    if (p25) {
        out[0] = (int16_t)(raw * 100);
        out[1] = (int16_t)(-5 * raw - 1);
        return;
    }
    const int32_t magnitude = (int32_t)raw * 256;
    int32_t delta = state->baseline - magnitude;
    if (state->baseline == 0 || state->gated) {
        state->baseline = magnitude;
        delta = 0;
    } else {
        state->baseline -= delta / 128;
    }
    state->gated = raw >= (state->gated ? 212u : 220u);
    int32_t disc = delta * 1049 / 256;
    if (offset < 0) disc = -disc;
    if (disc < INT16_MIN) disc = INT16_MIN;
    if (disc > INT16_MAX) disc = INT16_MAX;
    out[0] = state->gated ? 0 : (int16_t)disc;
    out[1] = (int16_t)(state->gated ? 5 * raw : -5 * raw);
}

/* Re-anchor after missing an entire sample period. */
static inline __attribute__((always_inline)) int64_t sx_slope_pace(int64_t now, int64_t due, bool *gap)
{
    if (!due || now - due >= SX_SLOPE_TICK_US) {
        *gap = true;
        return now;
    }
    return due;
}

/* Leave enough lead time to write the compare registers. A delayed ISR
   schedules the first usable tick on the original timer grid. */
static inline __attribute__((always_inline)) uint64_t sx_slope_next_compare(uint64_t timer_us)
{
    return (timer_us + 8u + SX_SLOPE_TICK_US) & ~(uint64_t)(SX_SLOPE_TICK_US - 1);
}

/* Count only full nominal slots between two genuine reads of one run. */
static inline __attribute__((always_inline)) uint64_t sx_slope_sample_slot(uint64_t timer_us)
{
    return (timer_us + SX_SLOPE_TICK_US / 2) / SX_SLOPE_TICK_US;
}

static inline __attribute__((always_inline)) unsigned sx_slope_missing_slots(uint64_t last, uint64_t current)
{
    return last && current > last ? (unsigned)(current - last - 1) : 0;
}

static inline __attribute__((always_inline)) bool sx_slope_correctable(unsigned missing, bool hard_gap,
                                                                      unsigned free_pairs)
{
    return missing == 1 && !hard_gap && free_pairs >= 2;
}

/* Only defer the first missed launch in a continuous run. The usual
 * midpoint and ring capacity checks apply when a real sample arrives. */
static inline __attribute__((always_inline)) bool sx_slope_busy_retry(uint64_t last, uint64_t slot,
                                                                     bool hard_gap)
{
    return !hard_gap && last && slot == last + 1u;
}

enum { SX_SLOPE_COLLECT_MIN_US = 32, SX_SLOPE_COLLECT_MAX_US = 96 };

/* Keep a recently launched frame pending. One still-busy response beyond
   that window may be rechecked once before it becomes a transport fault. */
static inline __attribute__((always_inline)) bool sx_slope_collect_early(uint32_t age_cycles,
                                                                       unsigned cycles_per_us)
{
    return age_cycles < SX_SLOPE_COLLECT_MIN_US * cycles_per_us;
}

static inline __attribute__((always_inline)) bool sx_slope_collect_retry(uint32_t age_cycles,
                 unsigned cycles_per_us, bool already_rechecked)
{
    return !already_rechecked && age_cycles < SX_SLOPE_COLLECT_MAX_US * cycles_per_us;
}

/* Some overdue periodic interrupts arrive back-to-back. One such callback
   cannot substitute for a sample whose time has already passed. */
static inline __attribute__((always_inline)) bool sx_slope_tick_usable(int64_t now, int64_t last)
{
    return !last || now - last >= SX_SLOPE_TICK_US / 2;
}

/* A discontinuity belongs to the returned batch even if it occurs in the
   middle of it. Drain up to cap pairs so a full ring can recover. */
static inline unsigned sx_slope_drain(const sx_slope_slot_t *ring, unsigned read,
                                     unsigned write, int16_t *pairs, unsigned cap,
                                     bool *gap)
{
    unsigned count = write - read;
    if (count > cap) count = cap;
    for (unsigned n = 0; n < count; n++) {
        const int16_t *slot = ring[(read + n) % SX_SLOPE_RING_PAIRS].pair;
        const bool tagged = slot[1] > SX_SLOPE_GAP_TAG / 2;
        if (gap && tagged) *gap = true;
        pairs[2 * n] = slot[0];
        pairs[2 * n + 1] = tagged ? slot[1] - SX_SLOPE_GAP_TAG : slot[1];
    }
    return count;
}

#endif
