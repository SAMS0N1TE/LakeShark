#ifndef SP_CORE_H
#define SP_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define SP_TRACK_MAX 32
#define SP_FIND_MAX 32
#define SP_CAND_MAX 64
#define SP_HIST 120
#define SP_NO_DB (-200.0f)
#define SP_ROOT "/sdcard/lakeshark"
#define SP_DIR SP_ROOT "/spectre"
#define SP_CSV_ROW 208
#define SP_SHAPE 49                 /* bins of its look at its strongest, the middle one is it */
#define SP_AWAY_MS 500u             /* off for so long: the next time is another time */

enum { SP_SORT_HOLD, SP_SORT_NOW, SP_SORT_FREQ, SP_SORT_UP, SP_SORT_RARE, SP_SORT_COUNT };

typedef struct {
    uint64_t hz;
    float now_db, hold_db, over_db;
    uint32_t first_ms, last_ms, sweeps_up, first_sweep, id;
    bool up, in_span;
    float hist[SP_HIST];
    int hist_n, hist_at;
    float hist_acc;
    uint32_t hist_ms;
    /* how it comes and goes; only time spent listening there counts */
    bool on;
    uint32_t times, on_ms, longest_ms, run_ms, away_ms, span_ms;
    uint32_t width_hz;                  /* 10 dB down when it was strongest */
    float shape[SP_SHAPE];
} sp_peak_t;

typedef struct {
    float min_over_db;
    uint32_t merge_hz;
} sp_track_cfg_t;

typedef struct {
    sp_peak_t p[SP_TRACK_MAX];
    int n;
    uint32_t sweeps, next_id;
    float floor_db;
    bool have_floor;
    uint64_t center;
    uint32_t last_feed_ms, here_ms;     /* listened since the last tuning */
} sp_track_t;

typedef struct {
    const char *radio, *window, *gain;
    uint64_t center;
    uint32_t span;
    int bins, averages;
    float floor_db;
    int64_t secs;
} sp_trace_info_t;

uint64_t sp_bin_hz(uint64_t center, uint32_t span, int n, int bin);
int sp_hz_bin(uint64_t center, uint32_t span, int n, uint64_t hz);
bool sp_in_span(uint64_t center, uint32_t span, uint64_t hz);
int sp_merge_bins(uint32_t span, int n, uint32_t merge_hz);
int sp_step_bins(uint32_t span, int n, int64_t step_hz);
int sp_max_bin(const float *db, int n);
float sp_floor(const float *db, int n);
int sp_find_peaks(const float *db, int n, float threshold_db, int merge_bins, int *out, int max);
int sp_next_peak(const int *pk, int npk, const float *db, int n, int from, int merge_bins);

void sp_track_reset(sp_track_t *t);
void sp_track_feed(sp_track_t *t, const float *db, int n, uint64_t center, uint32_t span,
                   const sp_track_cfg_t *cfg, uint32_t now_ms);
int sp_track_rank(const sp_track_t *t, int sort, bool span_only, int *order, int max);
int sp_track_find(const sp_track_t *t, uint32_t id);
int sp_track_history(const sp_peak_t *p, float *out, int max);
float sp_track_share(const sp_peak_t *p);          /* 0..1 of the time listened there; below 0 unknown */
int sp_track_up_pct(const sp_track_t *t, const sp_peak_t *p);

void sp_fmt_hz(char *out, size_t cap, uint64_t hz);
void sp_fmt_mhz3(char *out, size_t cap, uint64_t hz);
void sp_fmt_dhz(char *out, size_t cap, int64_t d);
void sp_fmt_db1(char *out, size_t cap, float db);
void sp_fmt_span(char *out, size_t cap, uint32_t ms);     /* "340 ms", "4.2 s", "12 s", "4:05", "2 h 10" */
void sp_fmt_share(char *out, size_t cap, float share);   /* "0.4 %", "37 %" */
void sp_fmt_age(char *out, size_t cap, uint32_t ms);

int64_t sp_days_from_civil(int y, int m, int d);
int64_t sp_local_secs(int y, int mo, int d, int h, int mi, int s);
void sp_fmt_stamp(char *out, size_t cap, int64_t secs);
void sp_file_name(char *out, size_t cap, const char *kind, int64_t secs);

int sp_csv_trace_head(char *out, size_t cap, const sp_trace_info_t *info);
int sp_csv_trace_row(char *out, size_t cap, uint64_t hz, float db, float hold_db, float usual_db, float share);
int sp_csv_peaks_head(char *out, size_t cap);
int sp_csv_peak_row(char *out, size_t cap, int64_t now_secs, uint32_t now_ms, int rank,
                    const sp_peak_t *p, float floor_db);

#endif
