/* What a walk or a drive adds up to: distance, time on the move, the
   fastest, the climb, and the last minutes as graphs. Fed one fix at a time;
   a receiver that stands still and wanders by a few feet adds nothing.
   Pure, no allocation: the caller owns the memory. */
#ifndef LS_TRIP_H
#define LS_TRIP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LS_TRIP_HIST 720        /* ten minutes of seconds, or three hours of quarters */
#define LS_TRIP_PATH 1024

typedef struct { int16_t alt_dm; uint16_t speed_cms; } ls_trip_sample_t;   /* alt INT16_MIN: no fix then */
typedef struct { int32_t lat_e7, lon_e7; bool start; } ls_trip_pt_t;
typedef struct {
    ls_trip_sample_t v[LS_TRIP_HIST];
    uint16_t at, n;
    uint32_t every_ms, due_ms, sum_n;
    float sum_alt, top_speed;
    bool any;
} ls_trip_hist_t;

typedef struct {
    bool     started;
    uint32_t fixes, start_ms, last_ms;
    double   dist_m, climb_m, drop_m;
    uint32_t moving_ms, still_ms;
    float    max_mps, alt_lo, alt_hi, alt_now;
    bool     moving;
    double   from_lat, from_lon;        /* where it began */
    /* ---- inside ---- */
    double   at_lat, at_lon;            /* the place distance is measured from */
    uint32_t at_ms;
    float    alt_ref, alt_low;          /* the climb's own step, and the smoothed height */
    float    sp[3];
    ls_trip_pt_t path[LS_TRIP_PATH];    /* thinned by half whenever it fills */
    uint16_t npath;
    float    path_step_m;
    ls_trip_hist_t fine, coarse;        /* one a second, one every 15 s */
} ls_trip_t;

void ls_trip_reset(ls_trip_t *t);
/* A fix at `ms` (any steady clock). alt in metres, speed in m/s. A fix with a
   dilution over 8 is drawn in no graph and moves nothing. */
void ls_trip_fix(ls_trip_t *t, uint32_t ms, double lat, double lon, float alt, float mps, float hdop);
/* The clock without a fix: the graphs show the gap. */
void ls_trip_blank(ls_trip_t *t, uint32_t ms);
/* metres a second over the time on the move; 0 before any. */
float ls_trip_average(const ls_trip_t *t);
/* i = 0 is the newest. False past the end or where there was no fix. */
bool ls_trip_hist_at(const ls_trip_hist_t *h, int i, float *alt_m, float *mps);
double ls_trip_metres(double lat0, double lon0, double lat1, double lon1);

/* A GPX file summed up as it streams by, any size, in the same numbers. The
   caller feeds chunks of any length. */
#define LS_TRIP_SUM_PTS 160
typedef struct {
    int      points;
    double   dist_m, climb_m, drop_m;
    float    alt_lo, alt_hi, max_mps;
    int64_t  first, last;               /* epoch seconds, 0 when the file has none */
    uint32_t moving_s;
    char     name[40];
    int32_t  lat_lo, lat_hi, lon_lo, lon_hi;
    struct { int32_t lat_e7, lon_e7; int16_t alt; bool start; } pt[LS_TRIP_SUM_PTS];
    int      npt, every, skip;
    /* ---- inside ---- */
    bool     has, brk, in_trk;
    double   lat, lon, plat, plon;
    float    alt, alt_ref;
    int64_t  t, pt_t;
    char     tag[160], text[48];
    uint8_t  tn, xn;
    bool     intag;
} ls_trip_sum_t;
void ls_trip_sum_begin(ls_trip_sum_t *s);
void ls_trip_sum_feed(ls_trip_sum_t *s, const char *data, size_t n);

#ifdef __cplusplus
}
#endif
#endif
