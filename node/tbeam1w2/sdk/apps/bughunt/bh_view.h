/* BUG HUNT app: what the sweep and the finder show. Written by bughunt.c
 * (radio task, BLE host), read by bhui.c (the OLED). Plain data so the host
 * UI render can fill it. */
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define BHV_BANDS 12
#define BHV_SLOTS 96
#define BHV_FIND 12
#define BHV_HIST 96

enum { BHV_IDLE, BHV_SWEEP, BHV_DONE, BHV_HUNT };
enum { BHV_HT_FREQ = 1, BHV_HT_BLE };
#define BHV_BLE_SIGNATURE 11        /* classification row, without a confidence score */

typedef struct {
    char name[8];
    uint8_t kind;                   /* BH_BAND_* */
    bool failed;
    int16_t peak, floor;            /* tenths of a dBm; floor: the band's quietest step */
    uint16_t nburst;
    uint8_t hot[BHV_SLOTS / 8];     /* bit per time slot: something over its step's hot line */
} bhv_band_t;

typedef struct {
    uint8_t kind, conf, target;     /* BH_F_*, 0..100, BH_T_* */
    uint32_t khz;
    uint8_t addr[6], addr_type;
    int16_t level;                  /* tenths of a dBm */
    uint32_t period_ms;
    uint16_t count;
    char title[48];
    char detail[160];
} bhv_find_t;

typedef struct {
    volatile uint8_t state;         /* BHV_* */
    uint8_t mode, region;           /* BH_ROOM / BH_CAR, BH_REG_* */
    bool has24, ble;
    uint32_t t0_ms, dur_ms, end_ms;
    unsigned passes, samples, adverts, tags, nstep;
    uint32_t pass_ms;               /* one pass of the whole plan, measured */
    int16_t ref;                    /* the plan's quiet level */
    int slot;                       /* the slot now, 0..BHV_SLOTS-1 */
    int nband;
    bhv_band_t band[BHV_BANDS];
    int nfind;
    bhv_find_t find[BHV_FIND];
    /* HUNT */
    uint8_t h_target;               /* BHV_HT_* */
    uint32_t h_khz;
    uint8_t h_addr[6];
    char h_title[48];
    int16_t h_now, h_peak, h_floor; /* tenths; BH_HNONE (-32768) none */
    int16_t h_lo, h_hi;             /* the meter's range now */
    int8_t h_trend;
    uint32_t h_period_ms, h_last_ms;
    uint16_t h_bursts;
    int8_t h_hist[BHV_HIST];        /* dB over the floor, newest last; -128 none */
    unsigned gen;                   /* bumped on every change worth a redraw */
} bh_view_t;
extern bh_view_t BV;

/* bughunt.c */
int bh_cmd(int argc, char **argv);   /* bughunt room|car [min] [us|ar|both] [no24] | hunt <MHz>|ble <addr> | find */
const char *bh_kind_word(int kind);   /* short word for a finding kind, for lists */
/* bhui.c */
void bhui_open(void);
void bhui_close(void);
void bhui_draw(uint32_t now);
bool bhui_key(int key, uint32_t now);
