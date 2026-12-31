#ifndef LS_BURST_TRIG_H
#define LS_BURST_TRIG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint32_t rate, pre_ms, hang_ms, max_ms, min_us;
    int trigger_tenths_db;
    bool only_tx, spectral;
    bool track_idle_drift; /* USB bursts follow gradual floor changes between bursts. */
    uint32_t floor_min_q8; /* A receiver with a known noise power never has less; 0 is none. */
    bool reseed_on_limit; /* Learn a changed USB noise floor after sustained overload. */
} burst_trig_config_t;

enum {
    BURST_TRIG_CLIPPED = 1, BURST_TRIG_TRUNCATED = 2, BURST_TRIG_GAP = 4,
};

typedef struct {
    uint64_t start_us;
    uint32_t pairs, trigger_pair, flags;
    int16_t floor_tenths_dbfs, peak_tenths_dbfs;
    int tx;
} burst_trig_event_t;

typedef int (*burst_trig_window_t)(void *ctx, uint64_t us);
typedef bool (*burst_trig_emit_t)(void *ctx, const burst_trig_event_t *event,
                                  const int8_t *iq);

typedef struct {
    burst_trig_config_t cfg;
    burst_trig_window_t window;
    burst_trig_emit_t emit;
    void *ctx;
    int8_t *pre, *iq, *block;
    struct spectrum *spectral;
    int spectral_bins, spectral_pairs;
    float ratio_floor_db, median_floor_db, flat_floor_db;
    /* Bench readout ('app burst'): the last block and the largest moves since
       the reader last cleared them. */
    float last_ratio_db, last_median_db, last_flat_db;
    float max_rise_db, max_drop_db, max_flat_drop_db;
    uint32_t starts_power, starts_ratio, starts_flat;
    uint32_t pre_cap, max_pairs, block_pairs, pre_at, pre_used, pending;
    uint32_t floor_q8, level_q8, top_q8 /* loudest since the caller cleared it */, ratio_q8, peak_q8, quiet, first_loud, last_loud;
    uint32_t ignored;
    uint64_t block_us, stream_us, stream_pairs;
    bool have_floor, active, suppress, halted, clock_set;
    bool have_spectral_floor, spectral_quiet;
    burst_trig_event_t event;
} burst_trig_t;

/* The caller owns the scratch memory. No allocation occurs in the trigger. */
size_t burst_trig_bytes(const burst_trig_config_t *cfg);
bool burst_trig_init(burst_trig_t *t, const burst_trig_config_t *cfg,
                     void *scratch, size_t bytes, burst_trig_window_t window,
                     burst_trig_emit_t emit, void *ctx);
void burst_trig_feed(burst_trig_t *t, const int8_t *iq, size_t pairs, uint64_t first_us);
void burst_trig_finish(burst_trig_t *t);
void burst_trig_reset(burst_trig_t *t, bool keep_floor);
void burst_trig_gap(burst_trig_t *t);
int16_t burst_trig_dbfs(uint32_t power_q8);

/* Spectral flatness drop (tenths of a dB) that starts a burst on a spectral
   trigger; 0 turns the flatness rule off. Bench tunable ('app burst flat N'). */
extern int burst_trig_flat_tenths;
#endif
