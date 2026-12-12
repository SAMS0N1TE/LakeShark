/* CARRIER LEVEL's engine: I/Q in, the level of a narrow channel at the
 * tuning, and the readout. Pure (no lap_* calls), for the bench
 * (bench/tests/test_carrier_app.c). */
#ifndef CARRIER_METER_H
#define CARRIER_METER_H

#include "../burst/burst_det.h"

#define METER_LINE 52
#define METER_FILTER_HZ  12500u  /* the channel */
#define METER_READING_US 2000u   /* one reading */
/* The bar's ends. */
#define METER_BAR_LO (-100.0f)
#define METER_BAR_HI 0.0f
#define METER_BAR_CELLS 30

#define METER_ROLL_DONE 8
#define METER_MINUTES 90
#define METER_ALARM_HYST 2.0f
#define METER_GAIN_AUTO (-32768)
#define METER_CSV_HEADER "end_time,freq_mhz,interval_s,mean_dbfs,min_dbfs,max_dbfs,reads,gaps,gain_db,alarm\n"

typedef struct { float lo, hi; double sum; uint32_t n; } meter_span_t;

typedef struct {
    meter_span_t span;
    uint32_t gaps;
    uint32_t idx;
} meter_ivl_t;

typedef struct {
    int64_t period_us;
    int64_t t0;
    bool started;
    meter_span_t acc;
    uint32_t gaps, idx;
    meter_ivl_t done[METER_ROLL_DONE];
    int done_n;
    uint32_t lost;
} meter_roll_t;

typedef struct {
    bool on, above;
    float level;
    uint32_t hold_ms;
    bool in, fired_any;
    int64_t fired_us;
    uint32_t trips, fired, over_reads;
    float at;
} meter_alarm_t;

typedef struct {
    burst_level_t lvl;
    uint32_t hz;
    float now;
    bool have_now;
    meter_span_t second;        /* the last whole second */
    meter_span_t total;         /* since start */
    meter_span_t acc;           /* the second being gathered */
    int64_t acc_t0;
    bool started;
    uint32_t reads, gaps;
    int64_t tt[32];
    float db[32];
    int avg_reads;
    double avg_sum;
    int avg_k;
    float level;
    bool have_level;
    meter_alarm_t alarm;
    meter_roll_t log, minute;
} meter_t;

typedef struct {
    float lo, hi, avg;
    uint32_t n;
    int32_t tod;
} meter_minute_t;

typedef struct {
    meter_minute_t v[METER_MINUTES];
    int n;
    uint32_t next;
} meter_minutes_t;

typedef struct { int year, month, day, hour, minute, second; } meter_clock_t;

void meter_start(meter_t *m, uint32_t hz, uint32_t rate);
void meter_feed(meter_t *m, const int16_t *iq, int n, uint64_t first, bool gap);
/* The readout; before the first run, the frequency the next one uses. */
int meter_lines(const meter_t *m, uint32_t next_hz, char (*out)[METER_LINE], int max);

void meter_set_avg(meter_t *m, int reads);
void meter_roll_init(meter_roll_t *r, uint32_t period_ms);
bool meter_roll_take(meter_roll_t *r, meter_ivl_t *out);
void meter_roll_partial(const meter_roll_t *r, meter_ivl_t *out);
void meter_alarm_set(meter_alarm_t *a, bool on, bool above, float level, uint32_t hold_ms);
bool meter_alarm_step(meter_alarm_t *a, float db, int64_t t_us, uint32_t reads);
uint32_t meter_alarm_secs(const meter_alarm_t *a);

void meter_minutes_clear(meter_minutes_t *mm);
void meter_minutes_push(meter_minutes_t *mm, const meter_ivl_t *iv, int32_t tod);
const meter_minute_t *meter_minutes_ago(const meter_minutes_t *mm, int ago);
void meter_tod_text(int32_t tod, char *out, size_t cap);

int meter_csv_line(char *out, size_t cap, const meter_clock_t *c, uint32_t hz, uint32_t ivl_ms,
                   const meter_ivl_t *iv, int gain_tenths, const meter_alarm_t *a);
int meter_stats_csv(char *out, size_t cap, const meter_clock_t *c, uint32_t hz, const meter_span_t *session,
                    const meter_alarm_t *a, const meter_minutes_t *mm, const meter_ivl_t *part, int32_t part_tod);

#endif /* CARRIER_METER_H */
