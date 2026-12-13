#pragma once
#include "node.h"
#include "node_ui.h"
#include "node_cfg.h"
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define W UI_W
#define H UI_H

extern uint8_t *fb;
void px(int x, int y, bool on);
void flip(int x, int y);
void clear(void);
void hline(int x0, int x1, int y, bool on);
void vline(int x, int y0, int y1, bool on);
void fill(int x0, int y0, int x1, int y1, bool on);
void line(int x0, int y0, int x1, int y1, bool on);
void rframe(int x0, int y0, int x1, int y1, bool on);
void card(int x0, int y0, int x1, int y1);
void circle(int cx, int cy, int r, bool on);
void ripple(int cx, int cy, int r, bool dotted);
int text(int x, int y, const char *s, bool inv);
int text_dark(int x, int y, const char *s);
int textf(int x, int y, bool inv, const char *fmt, ...) __attribute__((format(printf, 4, 5)));
int small(int x, int y, const char *s, bool on);
int smallf(int x, int y, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
int small_w(const char *s);
int big(int x, int y, const char *s, const char *old, float roll);
int big_w(const char *s);

typedef struct { uint8_t w, h; const char *rows[9]; } icon_t;
void icon(int x, int y, const icon_t *ic, bool on);
extern const icon_t IC_ANT, IC_CHIP, IC_PLAY, IC_PAUSE, IC_WIFI, IC_SAT, IC_TEMP, IC_BLE, IC_EYE, IC_RADAR, IC_GRID,
    IC_PADI, IC_LINES, IC_GEAR, IC_MASTS, IC_SPEC, IC_FISHI, IC_ARROW, IC_KNOB, IC_CROSS, IC_OUT, IC_SUB, IC_MESH, IC_PIN,
    IC_DISK, IC_STAR, IC_BATT, IC_KEY, IC_HOP, IC_SAVE, IC_BUG, IC_DRONE;

typedef struct { uint8_t w, h, tail; const char *const *rows; } spr_t;
extern const spr_t SHARK_L, SHARK_S, FISHES[3];
void shark(int x, int y, bool large, int dir, int flex, int tilt);
void fish(int cx, int cy, int size, int dir, bool lit);
void lake(int x0, int x1, int ys, int y1, unsigned phase);

extern bool ui_hold_now;
void header(const char *title, const char *badge);
void strip(const char *s, const char *tag);
void hints(const char *l, const char *c, const char *r);
void toast(const char *m, uint32_t now);
void toast_notice(const char *m, uint32_t now);
void toast_detail(const char *m, const char *detail, uint32_t now);
void draw_toast(uint32_t now, int lake_width);
uint32_t toast_remaining(uint32_t now);
bool toast_dismiss(uint32_t now);
void cell(int xr, int y, const char *s, bool sel);
void spark(int x0, int y0, int x1, int y1, const int8_t *v, int n, int lo, int hi);
void age_str(char *b, size_t n, uint32_t ms);
const char *upper(const char *s);
void empty_note(const char *line1, const char *line2);

typedef struct { char label[16], state[8], info[30]; const icon_t *ic; bool chevron; } row_t;
void list_draw(const char *title, const char *badge, const row_t *r, int n, int *cur, int *top);

bool fresh(uint32_t t, uint32_t now, uint32_t ms);
float age01(uint32_t t, uint32_t now, uint32_t ms);

enum { A_SUB, A_MESH, A_24, A_WD, A_GPS, A_PAD, A_APPS, A_LOG, A_SET, A_BUG, A_DRONE, A_PAGERS, A_METERS, A_N };   /* new apps go last: NVS keeps indices */
enum {
    MD_READ, MD_ANLZ, MD_WATCH, MD_SCAN, MD_SAVED,
    MD_NODES, MD_PKTS,
    MD_BLE, MD_ZB, MD_ANLZ24,
    MD_DRIVE, MD_APS, MD_DEVS,
    MD_POS, MD_WPTS, MD_MARK,
    MD_MOUSE, MD_VOL, MD_KEYS, MD_TUNE,
    MD_NAP, MD_LOG,
    MD_STATUS, MD_POWER, MD_STORAGE, MD_DEVICE, MD_DESK, MD_ORDER, MD_KEYMAP,
    MD_LINK,
    MD_DRLIST, MD_DRRADAR,
    MD_NAPP,
    MD_PINS,
    MD_PAGERS, MD_METERS, MD_WDWATCH, MD_WFOUND,
    MD_PGSCAN, MD_MSCAN, MD_MAP, MD_BURSTS, MD_MAP_HOME,
    MD_N
};
enum { CP_NONE = -1, CP_SUB, CP_MESH, CP_24, CP_WD, CP_GPS, CP_PAD, CP_DEVICE, CP_DESK, CP_KEYS, CP_DRONE, CP_PINS, CP_PAGERS, CP_METERS, CP_N };

enum { MK_SCREEN, MK_ACTION, MK_CFG, MK_ORDER };
typedef struct { const char *name, *fav; uint8_t app; const icon_t *ic; int8_t cfg_page; uint8_t kind; } mode_def_t;
extern const mode_def_t MODES[MD_N];
typedef struct { const char *name, *tag; const icon_t *ic; int8_t modes[9]; uint8_t n; int8_t cfg; } app_def_t;
extern const app_def_t APPS_DEF[A_N];

typedef struct { const char *label; char val[14]; const char *hint; uint8_t kind, id; bool pending; } crow_t;
enum { RK_VAL, RK_ACT, RK_DIAL, RK_CONFIRM, RK_INFO };
#define CROWS_MAX 24
void cfg_draw(const char *title, const crow_t *r, int n, int *cur, int *top);   /* exported to SD apps */

int mode_start(int md, uint32_t now);
bool mode_running(int md);
void mode_draw(int md, uint32_t now, bool quiet);
bool mode_key(int md, int key, uint32_t now);
void mode_row(int md, char *state, size_t sn, char *info, size_t in);
bool info_draw(uint32_t now);
bool info_key(int key, uint32_t now);
void info_open(int kind, int idx);
int info_kind(void);
enum { IK_NONE, IK_SIG, IK_SAVED, IK_NODE, IK_AP, IK_DEV, IK_WPT, IK_NAPROWS, IK_DRONE, IK_SUBFILE, IK_PAGER, IK_METER, IK_WFOUND };
void watchui_draw(bool found);
bool watchui_key(bool found, int key, uint32_t now);
bool watchui_detail(uint32_t now);
void mapui_draw(uint32_t now);
bool mapui_key(int key, uint32_t now);
void mapui_home_draw(void);
bool mapui_home_key(int key, uint32_t now);

void rxui_draw(int mode, uint32_t now);
bool rxui_key(int mode, int key, uint32_t now);
void rxui_open(bool meter, unsigned slot);
void rxui_detail(bool meter, uint32_t now);
bool rxui_detail_key(bool meter, int key);

/* BUG HUNT (node_ui_bh.c) */

/* DRONES (node_ui_dr.c) */
void drui_row(int md, char *st, size_t sn, char *in, size_t inn);
bool drui_running(int md);
int drui_start(int md, uint32_t now);
void drui_tick(uint32_t now);
void drui_draw(int md, uint32_t now, bool quiet);
bool drui_key(int md, int key, uint32_t now);
void drui_info_open(int idx);
bool drui_info_draw(uint32_t now);
bool drui_info_key(int key, uint32_t now);
int drui_cfg_rows(crow_t *r, int n);
void drui_cfg_change(int id, int dir);
void drui_cfg_ok(int id, uint32_t now);

int cfgpage_rows(int page, crow_t *r);
void cfgpage_change(int page, int id, int dir, uint32_t now);
void cfgpage_ok(int page, int id, uint32_t now);
void cfgpage_leave(int page, uint32_t now);
const char *cfgpage_title(int page);

void ui_go_mode(int md, uint32_t now);
void ui_show_mode(int md, uint32_t now);
void ui_go_info(int kind, int idx, uint32_t now);
void ui_go_cfg(int page, uint32_t now);
void ui_back(uint32_t now);
void ui_job(const char *cmd, uint32_t now);
void ui_commit(uint32_t now);
int ui_cur_mode(void);
int ui_level(void);
bool ui_info_active(void);
int ui_fav_count(void);
int app_busy(int app, char *label, size_t n, const char **cmd);
void apps_tick(uint32_t now);
int pad_draw(uint32_t now);
bool utc_now(uint32_t *day, uint32_t *s);
void ui_emit(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
extern uint32_t t_uijob;

uint32_t survey_hz(int c);
int survey_peaks(int *pk, int max);
int sv_best(void);
uint32_t sub_span_lo(int i);
uint32_t sub_span_hi(int i);

extern uint32_t t_event, t_cmd, t_burst, t_ap, t_bl, t_key[WATCH_MAX], t_pass, t_log, t_tag, t_link;
extern char ap_old[8], bl_old[8];
extern unsigned swim;
extern int pk_col;
extern uint32_t pk_t;
extern uint32_t ch_t[14];

#define LOGN 32
unsigned log_snapshot(char out[LOGN][22]);
unsigned log_total(void);

double gps_dist_m(double la1, double lo1, double la2, double lo2);
double gps_bearing(double la1, double lo1, double la2, double lo2);
void dist_str(char *b, size_t n, double m);
void fish_name(char *out, size_t n, uint32_t seed);

int oled_bright_level(int i);
const char *job_word(void);
