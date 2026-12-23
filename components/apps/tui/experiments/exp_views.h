/* What each experiment answers about itself, for its page (exp_page.h) and
   the bench: a copy, taken under the experiment's own lock. Nothing here
   touches a radio. */
#ifndef LS_EXP_VIEWS_H
#define LS_EXP_VIEWS_H

#include <stdbool.h>
#include <stdint.h>

#include "exp_rate.h"

/* ---- RS41 SONDES ---- */
typedef struct {
    uint32_t hz;
    bool locked, inverted;
    unsigned good, fixed, bad, encrypted;
    exp_rate_t rate;               /* good frames, by the second */
} exp_rs41_view_t;
void exp_rs41_view(exp_rs41_view_t *out);
void exp_rs41_tune(double mhz);

/* ---- RADIOSONDE (DFM) ---- */
#define EXP_DFM_BINS 601           /* 400-406 MHz, 10 kHz each */
typedef struct {
    uint32_t hz;                   /* tuned to, or what START will use */
    bool autoscan, scanning, held;
    bool have_row;
    uint32_t rows, best_hz;
    float best_dbm, floor_dbm;
    bool have_carrier, have_frame;
    float carrier_dbm, frame_dbm;
    uint32_t heard, good, bad_blocks, bits_fixed;
    char type[8];
    exp_rate_t rate;
} exp_dfm_view_t;
void exp_dfm_view(exp_dfm_view_t *out);
void exp_dfm_tune(double mhz);     /* 0 sweeps the band for one */
/* The last whole sweep, in dBm; how many bins, 0 before there is one. */
int  exp_dfm_row(float *dbm, int max);

/* ---- PAGER RECON ---- */
#define EXP_PGR_MAX 128
#define EXP_PGR_PAGES 8
enum { EXP_PGR_QUIET, EXP_PGR_CARRIER, EXP_PGR_FLEX, EXP_PGR_POCSAG };
typedef struct {
    uint32_t hz;
    uint8_t kind;                  /* EXP_PGR_* */
    char tag[8];                   /* the rate it was read at: "1200N", "3200/4" */
    bool measured, caps_over;
    float peak, avg;               /* dBm */
    uint32_t frames, pages, codewords, fixed, bad, flex, hot;
    uint16_t caps;                 /* different pagers addressed */
    int64_t last_us;               /* < 0 never */
} exp_pgr_ch_t;
typedef struct {
    bool started, running, single, listening, text_on, have_now, have_floor;
    char plan[16], tag[8];         /* the channel plan, the setting being tried */
    int n, cur, pass, dwell_s;
    float now, floor;
    int n_kind[4];
    uint32_t frames, pages, refused;
    int n_pages;
    struct { uint32_t hz, cap; char type; char text[44]; } page[EXP_PGR_PAGES];
    exp_rate_t rate;               /* POCSAG batches, ten seconds each */
} exp_pgr_view_t;
void exp_pgr_view(exp_pgr_view_t *out);
/* The channels of the plan, with what each has shown; how many. */
int  exp_pgr_channels(exp_pgr_ch_t *out, int max);
/* Stay on one channel, or 0 to go back to the whole plan. */
void exp_pgr_only(uint32_t hz);

/* ---- LR433 ---- */
#define EXP_LR_DEVS 32
#define EXP_LR_PLANS 9
enum { EXP_LR_TYRE, EXP_LR_SENSOR, EXP_LR_METER, EXP_LR_PACKET };
typedef struct {
    uint8_t cls;                   /* EXP_LR_* */
    uint8_t proto;                 /* lr433_dec.h */
    int8_t channel, battery_ok;    /* -1 unknown */
    bool owned;                    /* a tyre's readings show only for your own */
    char name[16], id[16], packet[16];
    uint32_t hz;
    float kpa, temp_c, humidity, rssi;   /* NAN when it did not send one */
    int64_t consumption;                 /* -1 none */
    uint32_t count;
    int64_t last_us;
} exp_lr_dev_t;
typedef struct {
    bool running;
    int cur;                       /* the session on now, -1 none */
    int n_on, dwell_s;
    int64_t left_us;               /* until it moves to the next */
    uint32_t hz;                   /* where it is listening */
    char fail[48];
    struct {
        const char *name, *what;
        bool on, refused;
        uint32_t hz, decoded, unknown;
        float loudest;             /* of what did not decode; NAN none */
        int64_t unknown_us;
    } plan[EXP_LR_PLANS];
    exp_rate_t rate;               /* messages decoded, ten seconds each */
} exp_lr_view_t;
void exp_lr_view(exp_lr_view_t *out);
int  exp_lr_devs(exp_lr_dev_t *out, int max);     /* newest first */
/* 0 all, 1 315 MHz, 2 433, 3 915, 4 the utility meters. */
int  exp_lr_bands(void);
void exp_lr_set_bands(int v);

/* ---- BAND SURVEY ---- */
#define EXP_SV_CHUNKS 48
#define EXP_SV_BINS 64
#define EXP_SV_TOP 16
#define EXP_SV_LOG 12
typedef struct {
    uint32_t lo_hz, hi_hz, rows;   /* rows 0: not swept yet */
    int8_t floor;                  /* dBm */
    int8_t now[EXP_SV_BINS];       /* the last row */
    int8_t peak[EXP_SV_BINS];
    uint8_t duty[EXP_SV_BINS];     /* per cent of rows over the threshold */
} exp_sv_chunk_t;
typedef struct { uint32_t hz; float dbm, duty; uint32_t first_s, last_s; } exp_sv_top_t;
typedef struct {
    bool started, running;
    int n, cur, thresh_db;
    uint32_t cycles, rows, errors, secs;
    int n_top, n_log;
    exp_sv_top_t top[EXP_SV_TOP];                                /* strongest first */
    struct { uint32_t hz, t_s; float dbm; } log[EXP_SV_LOG];     /* newest first */
} exp_sv_view_t;
void exp_sv_view(exp_sv_view_t *out);
/* The pieces of the spectrum, in frequency order; before it has run, the ones it will sweep. */
int  exp_sv_chunks(exp_sv_chunk_t *out, int max);
/* Sweep one stretch, or 0, 0 for the band list. */
void exp_sv_range(uint32_t lo_hz, uint32_t hi_hz);
bool exp_sv_custom(uint32_t *lo_hz, uint32_t *hi_hz);

/* ---- P25 SITE FINDER ---- */
#define EXP_P25_MAX 32
typedef struct {
    uint32_t hz;
    int16_t want;                  /* the NAC the profile says, -1 none */
    char label[18];
    uint32_t syncs, frames, bad;   /* syncs = frames read + not read */
    uint32_t clean[3];             /* of the frames: with 0, 1 and 2 bits wrong */
    uint32_t type[7];              /* HDU TDU LDU1 TSBK LDU2 PDU TDULC */
    uint16_t nac[4];               /* most heard first */
    uint32_t nac_n[4];
    bool measured;
    float avg, peak;
    int64_t last_us;
} exp_p25_ch_t;
typedef struct {
    bool started, running, single, have_now;
    int n, cur, pass, dwell_s;
    float now;
    uint32_t refused;
    exp_rate_t rate;               /* frames read, by the second */
} exp_p25_view_t;
void exp_p25_view(exp_p25_view_t *out);
int  exp_p25_channels(exp_p25_ch_t *out, int max);
/* The channels a start would use, for before there has been one. Reads the card. */
void exp_p25_load(char *why, size_t n);
void exp_p25_only(uint32_t hz);    /* stay on one; 0 goes back to the profile */
/* Add a control channel to the P25 profile on the card; says what happened. */
bool exp_p25_add(uint32_t hz, int nac, char *said, size_t n);

/* ---- DOG COLLARS ---- */
#define EXP_DOGS 8
#define EXP_DOG_TRACK 64
typedef struct {
    uint8_t ch, addr;              /* channel 0-4 and the collar's number: who it is */
    uint8_t behavior;              /* 0 parked, 1 moving, 2 on point, 3 treed */
    uint8_t battery, rate;         /* 0-4: up to 10, 25, 50, 75, 100 per cent; how often it sends, 0-4 */
    bool placed;
    double lat, lon;
    float rssi;
    uint32_t count;
    int64_t heard_us;              /* 0: this place is empty */
    int n;                         /* track points, oldest first */
    struct { double lat, lon; int64_t us; } track[EXP_DOG_TRACK];
} exp_dog_t;
typedef struct {
    int ch, pick;                  /* listening on; 0 tries all five, 1-5 stays */
    unsigned good, bad, other;
    uint32_t events;               /* collars met, and dogs that went on point or treed */
    char event[40];                /* the last of those, in words */
    exp_rate_t rate;               /* bursts, ten seconds each */
} exp_dogs_view_t;
void exp_dogs_view(exp_dogs_view_t *out);
int  exp_dogs(exp_dog_t *out, int max);          /* newest met last: a place in the list stays */
void exp_dogs_channel(int pick);

/* ---- LORA MONITOR, Z-WAVE, WI-SUN: who sends, how, and how much air ---- */
#define EXP_NET_NODES 12
#define EXP_NET_LOG 12
typedef struct { int64_t us; uint32_t network, id; float rssi, snr; uint16_t len; uint8_t kind, type, slot; bool known, ok; } exp_net_pkt_t;
typedef struct {
    uint32_t network, id, count, air_ms;
    int64_t last_us;
    float rssi;
    uint16_t types;                /* a bit for each frame type sent */
    uint8_t kind, slot;            /* kind of id: 0 whole, 1 a key's first bytes, 2 one byte of a hash */
    char name[20];
} exp_net_node_t;
typedef struct {
    int64_t t0;                    /* when it began, 0: not run yet */
    uint32_t hz, bw_hz;
    char plan[24];
    uint32_t frames, bad, errors, large;
    int slots;                     /* the spreading factors, or the speeds */
    char slot[4][12];
    uint32_t slot_n[4], slot_ms[4];
    uint32_t types[16];
    int n, n_log;
    exp_net_node_t node[EXP_NET_NODES];
    exp_net_pkt_t log[EXP_NET_LOG];        /* newest first */
    exp_rate_t rate;               /* packets, ten seconds each */
} exp_net_t;
void exp_loramon_net(exp_net_t *out);
void exp_zwave_net(exp_net_t *out);
void exp_wisun_net(exp_net_t *out);
int  exp_loramon_preset(int set);  /* -1 only asks */
int  exp_wisun_channel(int step);  /* 0 only asks; the channel now */

/* ---- UAT 978 ---- */
#define EXP_UAT_MAX 16
#define EXP_UAT_TRACK 32
typedef struct {
    uint32_t address, count;       /* count 0: this place is empty */
    char call[9];
    uint8_t airground;             /* 0 and 1 flying (1 fast), 2 on the ground */
    bool placed, has_alt, has_speed, has_climb;
    double lat, lon;
    int alt_ft, fpm;
    float mph, course, rssi;
    int64_t heard_us;
    int n;                         /* track, oldest first */
    struct { double lat, lon; int64_t us; } track[EXP_UAT_TRACK];
} exp_uat_plane_t;
typedef struct {
    bool started, running, both, uplink, have_peak;   /* uplink: that window now */
    uint32_t sync[2], valid[2], bad, corrected, errors, met;
    uint64_t listen_us[2];
    float peak;
    char last[12];                 /* the newest aircraft */
    exp_rate_t rate;               /* good frames, by the second */
} exp_uat_view_t;
void exp_uat_view(exp_uat_view_t *out);
int  exp_uat_planes(exp_uat_plane_t *out, int max);

/* ---- AVIATION PULSES ---- */
#define EXP_AV_CLASSES 40          /* av_class_t to 7, then 8 + Mode S format */
#define EXP_AV_MAX 12
typedef struct { uint32_t icao, count; uint8_t df; float rssi; int64_t heard_us; } exp_av_plane_t;
typedef struct {
    bool started, running, older, have_peak;          /* older: 1090's five seconds of A and C */
    int band;                      /* 1030, 1090, 0 for DME */
    uint32_t hz, errors, minute[EXP_AV_CLASSES], met;
    float peak, second[60];        /* captures in each second, oldest first */
    int n;
    exp_av_plane_t plane[EXP_AV_MAX];
} exp_av_view_t;
void exp_av_view(exp_av_view_t *out);
void exp_av_band(int band);        /* 1030, 1090, 0 */

/* ---- DOPPLER RADAR and FREQ OFFSET ---- */
#define EXP_RAD_COLS 49            /* the middle one is the carrier */
#define EXP_RAD_ROWS 48
#define EXP_RAD_HIST 240
typedef struct {
    int role;                      /* 1 sends the tone, 2 listens, 0 no radio */
    bool started, running, tone_on, timed_out, refused, locked, learning, everything, wide;
    uint32_t hz, rows;
    int dbm;
    int64_t since_us;
    float carrier_dbfs, offset_hz; /* the tone, off where it should be */
    float motion_db, echo_db, mps, hold_mps, span_mps;
    int n_wf, n_hist;
    char wf[EXP_RAD_ROWS][EXP_RAD_COLS];   /* newest first, " .:-=+*#%@" */
    int16_t speed[EXP_RAD_HIST];   /* cm/s, plus is closer, newest last; four a second */
    float ppm[EXP_RAD_HIST];       /* what the tone read, newest last */
    int n_ppm;
    bool mean_ready, tcxo;
    float mean, sd, saved;         /* ppm */
    uint32_t mean_n;
} exp_rad_view_t;
void exp_rad_view(exp_rad_view_t *out, bool cal);
void exp_rad_wide(bool on);                   /* the picture: cars too, or a walker filling it */
bool exp_rad_apply(char *said, size_t n);     /* save the correction measured */
const char *exp_rad_why_not(void);            /* why that cannot be done, NULL when it can */

#endif
