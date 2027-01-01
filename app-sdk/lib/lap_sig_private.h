#ifndef LAP_SIG_PRIVATE_H
#define LAP_SIG_PRIVATE_H

/* Mostly loops over every sample: worth the space, where apps are built small. */
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC optimize ("O2")
#endif
#include "lap_sig.h"
#include <limits.h>
#include <math.h>
#include <string.h>

#define LAP_SIG_PI 3.14159265358979323846f
#define LAP_SIG_FFT_MAX 4096u
#define LAP_SIG_FIXED (LAP_SIG_FFT_MAX * 5u * sizeof(float))
#define LAP_SIG_TICK 65536u
#define LAP_SIG_JOB 512u     /* an estimate under way, after the samples' part of the workspace */

/* Use the app ABI's 32-bit integer conversions. */

static inline float lap_sig_u64_to_float(uint64_t value)
{
    return (float)(uint32_t)(value >> 32) * 4294967296.0f + (float)(uint32_t)value;
}

static inline float lap_sig_i64_to_float(int64_t value)
{
    return value < 0 ? -lap_sig_u64_to_float(0u - (uint64_t)value) :
                       lap_sig_u64_to_float((uint64_t)value);
}

static inline uint64_t lap_sig_float_to_u64(float value)
{
    if (value < 4294967296.0f) return (uint32_t)value;
    uint32_t high = (uint32_t)(value / 4294967296.0f);
    uint32_t low = (uint32_t)(value - (float)high * 4294967296.0f);
    return ((uint64_t)high << 32) | low;
}

static inline uint32_t lap_sig_power(const int8_t *iq, uint32_t i)
{
    const int8_t *p = iq + 2u * (size_t)i;
    return (uint32_t)(p[0] * p[0] + p[1] * p[1]);
}

static inline bool lap_sig_amplitude(uint8_t mod)
{
    return mod == LAP_SIG_OOK || mod == LAP_SIG_ASK;
}

static inline bool lap_sig_workspace(const lap_sig_ws_t *ws, size_t need)
{
    return need != SIZE_MAX && ws && ws->buf && ws->size >= need && (uintptr_t)ws->buf % 8u == 0;
}

static inline bool lap_sig_message_set(const lap_sig_msgs_t *m)
{
    if (!m || (m->nmsg && (!m->msg || !m->bit))) return false;
    for (uint32_t i = 0; i < m->nmsg; ++i) {
        const lap_sig_msg_t *s = m->msg + i;
        if (s->first_bit > m->nbit || s->nbits > m->nbit - s->first_bit) return false;
    }
    return true;
}

static inline uint32_t lap_sig_find_pattern(const uint8_t *b, uint32_t n,
                                            const uint8_t *pat, uint32_t len)
{
    if (len <= n) {
        for (uint32_t i = 0; i <= n - len; ++i)
            if (memcmp(b + i, pat, len) == 0) return i;
    }
    return UINT32_MAX;
}

static inline uint64_t lap_sig_read_bits(const uint8_t *b, uint32_t n, bool le)
{
    uint64_t value = 0;
    for (uint32_t i = 0; i < n; ++i) value = (value << 1) | (b[i] & 1u);
    if (le && n % 8u == 0) {
        uint64_t swapped = 0;
        for (uint32_t i = 0; i < n; i += 8) {
            swapped = (swapped << 8) | (value & 255u);
            value >>= 8;
        }
        return swapped;
    }
    return value;
}

typedef struct {
    uint32_t pos, start, streak;
    int state, candidate;
} lap_sig_runs_t;

int16_t lap_sig_sin_q15(uint32_t phase);
unsigned lap_sig_fsk_radius(float sps, float deviation, uint32_t rate);
uint32_t lap_sig_isqrt(uint32_t x);
void lap_sig_demod_values_at_rate(const int8_t *iq, uint32_t pairs, const lap_sig_params_t *p,
                                  float rate, int16_t *out);
unsigned lap_sig_ask_radius(const lap_sig_params_t *p);
void lap_sig_smooth_ask(const int8_t *iq, uint32_t n, uint32_t noise_sq, unsigned radius, int16_t *v);
/* Follows a keyed carrier through its spaces by phase, see lap_sig_params_t.leak. */
typedef struct {
    int16_t re[17], im[17];
    uint16_t size[17];
    int32_t sum_re, sum_im, sum_size;
    uint32_t turn, mark, space, drift, next;    /* whole circles in 32 bits */
    unsigned radius, lost, dip, pause;
    int gate;
    bool active, jumped;
} lap_sig_leak_t;
lap_sig_leak_t lap_sig_leak_init(const lap_sig_params_t *p, float rate);
int16_t lap_sig_leak_next(const int8_t *iq, uint32_t n, const lap_sig_params_t *p, lap_sig_leak_t *l,
                          bool *swapped, int *error);
void lap_sig_leak_values(const int8_t *iq, uint32_t n, const lap_sig_params_t *p, float rate, int16_t *v);
void lap_sig_prime_fsk(const int8_t *iq, uint32_t n, const lap_sig_params_t *p, int16_t *v);
#define LAP_SIG_PHASE_BLOCK 8u
/* Narrower tones already use the sample-rate discriminator's long filter. */
static inline bool lap_sig_use_phase_blocks(float sps, float deviation, uint32_t rate)
{
    return sps >= 12 * LAP_SIG_PHASE_BLOCK && deviation >= 0.06f * (float)rate &&
           deviation <= 0.5f * (float)rate;
}

void lap_sig_prepare_fsk(const int8_t *iq, uint32_t n, uint32_t rate, const lap_sig_params_t *p,
                         int16_t *v, unsigned radius, int32_t *ring);
void lap_sig_shape_fsk(int16_t *v, uint32_t n, uint32_t rate, const lap_sig_params_t *p,
                       unsigned radius, int32_t *ring);
void lap_sig_gate_tones(int16_t *v, uint32_t n, int16_t center, int dev, uint32_t confirm);
uint32_t lap_sig_phase_blocks(const int8_t *iq, uint32_t n, int16_t *v);
int16_t lap_sig_angle(int re, int im);
int16_t lap_sig_frequency(const int8_t *iq, uint32_t i);
void lap_sig_filter_fsk(int16_t *v, uint32_t n, int16_t center, unsigned radius, int32_t *ring);
bool lap_sig_run_next(lap_sig_runs_t *r, const int16_t *v, uint32_t n,
                      const lap_sig_params_t *p, int *state, uint32_t *end);
uint32_t lap_sig_symbols(uint32_t length, uint64_t ticks);
size_t lap_sig_merge_plateaus(uint32_t *p, size_t n, uint32_t tol);
uint32_t lap_sig_tolerance(uint32_t *p, size_t n);
uint32_t lap_sig_bit_length(uint32_t *p, uint32_t n, uint32_t *hist);

#endif
