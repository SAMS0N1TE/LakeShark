/* Census burst detector and measurement. No ESP-IDF here, so
 * test/census_test.c can replay synthetic I/Q through it on the PC. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "node_subghz.h"

#define CEN_CAP 65536u          /* longest burst kept, in pairs */
#define CEN_BLK 64u             /* detector block, in pairs */
#define CEN_FFT_MAX 16384u
#define CEN_FP_MAX 64
#define CEN_ENV 32              /* XE envelope points */

typedef enum { MOD_OOK, MOD_FSK, MOD_WIDE, MOD_CW } cen_mod;   /* cw: a steady narrow carrier, never keyed */

typedef struct {
    double hz;                  /* FSK: centre between the tones */
    float dev, baud, dur;
    uint32_t n;
    float first_t, last_t;
    float last_dur;             /* the latest burst's length, capped ones too */
    uint8_t mod;
} cen_fp_t;

typedef struct {
    /* set before cen_start */
    unsigned rate, pair_bytes;
    uint32_t center_hz;
    float thr, fp_hz, bw_hz;
    uint64_t t0_us;
    uint64_t (*now_us)(void);   /* optional: times analyse() into an_max_us */
    int16_t *biq;               /* CEN_CAP pairs */
    float *re, *im, *fq;        /* CEN_FFT_MAX each */
    int32_t *edges;             /* optional SUB_EDGES scratch */
    void (*describe)(const int32_t *, sub_signal_t *);
    void (*record)(unsigned slot, uint32_t id, const sub_signal_t *, const int32_t *, bool announce);
    /* results */
    unsigned bursts, analysed, xt_dropped, nfp, an_max_us;
    double floor_e, max_e;
    cen_fp_t fp[CEN_FP_MAX];
} cen_t;

extern cen_t CEN;

void cen_start(void);                       /* clears the detector state, keeps the config */
void cen_feed(const uint8_t *p, size_t n);  /* raw FIFO bytes */
void cen_flush(void);                       /* ends a burst in progress */
const char *cen_mod_name(unsigned m);

void dsp_fft(float *re, float *im, unsigned n);
