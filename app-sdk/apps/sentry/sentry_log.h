#ifndef SENTRY_LOG_H
#define SENTRY_LOG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define SENTRY_ENV 16
#define SENTRY_RING 64
#define SENTRY_PEND 128
#define SENTRY_TOP_DB 60
#define SENTRY_CSV_LINE 128
#define SENTRY_CSV_HEADER "date,time,length_s,peak_db,floor_dbfs,freq_mhz,width_khz,radio,clock_set\n"

typedef struct {
    uint32_t seq;
    uint16_t year;
    uint8_t month, day, hour, minute, second, clock_set;
    uint32_t len_ms;
    uint64_t freq_hz;
    uint32_t width_hz;
    float peak_db, floor_db;
    uint8_t env[SENTRY_ENV];
    uint8_t env_n, acc;
    uint32_t env_step, acc_n;
    char radio[16];
    uint8_t is, is_seen, is_of;     /* lap_week: usual at this hour? */
} sentry_ev_t;

typedef struct {
    sentry_ev_t ev[SENTRY_RING];
    int head, n;
    uint32_t total;
} sentry_ring_t;

typedef struct {
    int year, month, day;
    uint32_t count, on_ms, longest_ms;
    uint8_t longest_hour, longest_minute;
    float strongest_db;
    int per_hour[24];
} sentry_day_t;

enum { SENTRY_START = 1, SENTRY_UP = 2, SENTRY_COUNTED = 4, SENTRY_DOWN = 8, SENTRY_BLIP = 16 };

typedef struct {
    float threshold;
    uint32_t hold_ms, min_ms;
    bool up, counted;
    int above;
    uint32_t first_ms, last_ms;
    sentry_ev_t ev;
    uint8_t pend[SENTRY_PEND];
    int npend;
    uint32_t blips;
} sentry_det_t;

void sentry_det_init(sentry_det_t *d, float threshold, uint32_t hold_ms, uint32_t min_ms);
int sentry_det_feed(sentry_det_t *d, uint32_t now_ms, float level);
int sentry_det_stop(sentry_det_t *d);
uint32_t sentry_det_len(const sentry_det_t *d);

void sentry_env_add(sentry_ev_t *e, float level);
void sentry_env_close(sentry_ev_t *e);
int sentry_env_points(const sentry_ev_t *e, float *out, int n);

void sentry_ring_clear(sentry_ring_t *r);
const sentry_ev_t *sentry_ring_push(sentry_ring_t *r, const sentry_ev_t *e);
const sentry_ev_t *sentry_ring_at(const sentry_ring_t *r, int i);

void sentry_day_clear(sentry_day_t *d);
void sentry_day_roll(sentry_day_t *d, int year, int month, int day);
bool sentry_day_add(sentry_day_t *d, const sentry_ev_t *e);
int sentry_day_busiest(const sentry_day_t *d, int *count);

bool sentry_quiet_hour(int hour, int from, int until);
int sentry_fmt_len(char *out, size_t cap, uint32_t ms);
int sentry_csv_line(const sentry_ev_t *e, char *out, size_t cap);
int sentry_csv_ring(const sentry_ring_t *r, char *out, size_t cap);
int sentry_csv_name(char *out, size_t cap, const char *dir, const char *stem, int year, int month, int day,
                    int hour, int minute, int second);

#endif
