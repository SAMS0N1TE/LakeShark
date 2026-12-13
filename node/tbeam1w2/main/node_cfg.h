#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define CFG_VER 6
#define CFG_APPS 13
#define CFG_PRESETS 16
#define CFG_SCAN 6
#define CFG_FAVS 4
#define CFG_KEYS 9
#define CFG_SAVED 24
#define CFG_WPT 16
#define PAGER_SCAN_N 4
#define PAGER_PLAN_N 13
#define PAGER_MAX_CHANNELS (PAGER_PLAN_N + PAGER_SCAN_N)
#define PAGER_VHF_HZ 152600000u
#define METER_CENTER 912600000u
enum { PAGER_US, PAGER_LIST, PAGER_US_LIST, PAGER_VHF, PAGER_PLAN_COUNT };
enum { METER_LEGACY, METER_HOP, METER_FIXED };
extern const uint32_t pager_us_hz[PAGER_PLAN_N];
extern const unsigned pager_rates[3];
bool pager_hz_ok(uint32_t hz);
const char *pager_plan_label(void);

enum { KM_X, KM_B, KM_A, KM_Y, KM_ALT, KM_ALT_HOLD, KM_MENU, KM_MENU_HOLD, KM_OK_HOLD };
enum { KF_NONE, KF_UP, KF_DOWN, KF_LEFT, KF_RIGHT, KF_OK, KF_BACK, KF_CFG, KF_STOP, KF_HOME, KF_MENU, KF_SCREEN, KF_N };

typedef struct {
    uint8_t ver;
    uint8_t last_app, boot_to;
    uint8_t last_mode[CFG_APPS];
    uint8_t order[CFG_APPS];
    uint16_t hidden;
    uint8_t fav[CFG_FAVS];
    uint8_t keymap[CFG_KEYS];
    uint8_t bright;
    uint32_t sub_hz;
    uint8_t sub_span, sub_thr, sub_wthr, sub_win, sub_gain, sub_rate, sub_lock;
    uint32_t scan_hz[CFG_SCAN];
    uint8_t n_presets;
    uint32_t presets[CFG_PRESETS];
    uint8_t mesh_preset, mesh_sort;
    uint32_t mesh_hz;
    uint8_t ble_ch, zb_ch, s24_span, s24_sort;
    uint8_t wd_sort, wd_filter;
    uint8_t gps_track, gps_units;
    uint8_t bh_mode, bh_room, bh_car, bh_region, bh_no24;   /* BUG HUNT (v4) */
    uint8_t dr_sort, dr_alert;                              /* DRONES (v5) */
    uint8_t pager_plan, pager_rate, pager_polarity, meter_band;
    uint32_t pager_hz[PAGER_SCAN_N], meter_hz;
} ui_cfg_t;

typedef struct {
    uint32_t hz, utc_day, utc_s;
    int32_t lat, lon;
    uint16_t baud, dev;
    int8_t db, snr;
    uint8_t mod;
    char name[13];
} cfg_sig_t;

typedef struct {
    int32_t lat, lon;
    uint32_t utc_day, utc_s;
    char name[12];
} cfg_wpt_t;

extern ui_cfg_t CFG;
extern cfg_sig_t CFG_SIG[CFG_SAVED];
extern unsigned CFG_SIG_N;
extern cfg_wpt_t CFG_WP[CFG_WPT];
extern unsigned CFG_WP_N;

enum { CFGD_MAIN = 1, CFGD_SIG = 2, CFGD_WPT = 4, CFGD_WATCH = 8, CFGD_SOUND = 16 };
unsigned cfg_watch(void);
void cfg_watch_toggle(unsigned flag, uint32_t now);
unsigned cfg_sound(void);
void cfg_sound_set(unsigned value, uint32_t now);
void cfg_load(void);
void cfg_defaults(void);
void cfg_keys_default(void);
void cfg_mark(unsigned what, uint32_t now_ms);
bool cfg_dirty(void);
void cfg_tick(uint32_t now_ms, bool radio_idle);
void cfg_flush(void);

int cfg_preset_find(uint32_t hz);
bool cfg_preset_add(uint32_t hz);
bool cfg_preset_del(uint32_t hz);

bool cfg_sig_add(const cfg_sig_t *s);
void cfg_sig_del(unsigned i);
bool cfg_wpt_add(const cfg_wpt_t *w);
void cfg_wpt_del(unsigned i);

bool cfg_nv_load(const char *key, void *p, size_t n);
void cfg_nv_save(const char *key, const void *p, size_t n);
