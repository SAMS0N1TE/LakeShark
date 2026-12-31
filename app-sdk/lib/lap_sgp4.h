/* SPDX-License-Identifier: MIT. See lap_sgp4.LICENSE. */
#ifndef LAP_SGP4_H
#define LAP_SGP4_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    LAP_SGP4_OK, LAP_SGP4_FORMAT, LAP_SGP4_CHECKSUM, LAP_SGP4_CATALOG,
    LAP_SGP4_RANGE, LAP_SGP4_DEEP_SPACE, LAP_SGP4_EPHEMERIS, /* DEEP_SPACE is a legacy value. */
    LAP_SGP4_DECAYED, LAP_SGP4_NUMERIC
} lap_sgp4_result_t;

typedef struct {
    /* Columns are the coefficients of F2, F3 and sin(true anomaly). */
    double terms[5][3], phase;
} lap_sgp4_third_body_t;

/* Caller-owned SGP4/SDP4 model. Initialize with lap_sgp4_init and treat
   the fields as read-only. No allocation or firmware calls. */
typedef struct {
    double epoch, period_minutes;
    char catalog[6];
    bool ready, simple;
    double n, a, e, i, node, arg, mean, bstar, cos_i, sin_i;
    double c1, c4, c5, d2, d3, d4, t2, t3, t4, t5;
    double mean_rate, arg_rate, node_rate, node_drag;
    double arg_drag, mean_drag, eta, epoch_eta3, epoch_sin;
    double ay, xl;
    bool deep;
    lap_sgp4_third_body_t solar, lunar;
    double deep_e_rate, deep_i_rate, deep_mean_rate, deep_arg_rate, deep_node_rate;
    unsigned resonance_terms;
    double resonance[10], sidereal_epoch, resonance_phase, resonance_drift;
} lap_sgp4_t;

typedef struct { double position_km[3], velocity_km_s[3]; } lap_sgp4_teme_t;
typedef struct { double lat_deg, lon_deg, altitude_m; } lap_sgp4_site_t;
typedef struct { double az_deg, el_deg, range_km, range_rate_km_s; } lap_sgp4_look_t;
typedef struct {
    double rise, peak, set;   /* Unix UTC seconds */
    double peak_deg;
    bool ongoing;             /* already above mask at search start */
} lap_sgp4_pass_t;

typedef struct { double minutes, longitude, motion; } lap_sgp4_resonance_t;

/* Incremental search. The model must outlive the search. */
typedef struct {
    const lap_sgp4_t *model;
    double east[3], north[3], up[3], ecef[3]; /* prepared WGS-84 observer */
    double cursor, end, mask, rise, best_time, best_el;
    bool above, ongoing, done;
    lap_sgp4_resonance_t resonance;
} lap_sgp4_scan_t;

/* Exactly 69 TLE columns per line, with optional trailing CR. */
lap_sgp4_result_t lap_sgp4_init(lap_sgp4_t *model, const char *line1, const char *line2);
const char *lap_sgp4_message(lap_sgp4_result_t result);
lap_sgp4_result_t lap_sgp4_teme(const lap_sgp4_t *model, double utc, lap_sgp4_teme_t *out);
bool lap_sgp4_site_valid(const lap_sgp4_site_t *site);
lap_sgp4_result_t lap_sgp4_look(const lap_sgp4_t *model, const lap_sgp4_site_t *site,
                              double utc, lap_sgp4_look_t *out);

/* mask is 0..89 degrees. end-start is at most seven days. The search returns
   complete passes only, truncating the first rise to start if already up. */
lap_sgp4_result_t lap_sgp4_scan_start(lap_sgp4_scan_t *scan, const lap_sgp4_t *model,
                                    const lap_sgp4_site_t *site, double start, double end,
                                    double mask);
/* 1 emits a pass, 0 needs more calls, 2 is finished, negative is -lap_sgp4_result_t.
   Budget counts coarse samples. A final crossing also refines rise, set and peak. */
int lap_sgp4_scan_step(lap_sgp4_scan_t *scan, unsigned budget, lap_sgp4_pass_t *out);

#ifdef __cplusplus
}
#endif
#endif
