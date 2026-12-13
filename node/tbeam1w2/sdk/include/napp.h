/* LakeShark Node app SDK, API 1: a native app for the T-Beam node, one .elf
 * file in /apps on the SD card. SDK.md says how to write, build and install
 * one; sdk/napp.py builds it and refuses a call that is not listed here.
 *
 * The app is code that runs on the node: its screen on the OLED, its keys,
 * and, when it asks, its own radio job on the LR2021. It is loaded when it is
 * opened (APPS, or `app open NAME`) and unloaded when another app opens or on
 * `app close`, so it costs no firmware space and no RAM until then.
 *
 *   #include "napp.h"
 *   static void draw(uint32_t now) { clear(); header("HELLO", NULL); }
 *   static const napp_t APP = {NAPP_API, "HELLO", draw};
 *   int napp_main(int argc, char **argv) { napp_register(&APP); return 0; }
 *
 * Threads: draw, key and tick run on the OLED task; radio runs on the radio
 * task (core 1, priority 6) while the job lasts; cmd runs on the console
 * task. Data shared between them wants napp_mutex_*. */
#pragma once
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "napp_core.h"
#if defined(NAPP_HOST) && !defined(__GLIBC__) && !defined(__APPLE__)
size_t strlcpy(char *d, const char *s, size_t n);   /* the host render's (app_host.c): the node has it */
#endif

/* ------------------------------------------------------------ the node */
void node_emit(const char *fmt, ...) __attribute__((format(printf, 1, 2)));   /* one line to the console, BLE and SD log */
void ui_job(const char *cmd, uint32_t now_ms);   /* run a node command as a key would (now_ms 0: from no key) */
void oled_screen(const char *name);              /* "napp": this app's screen */
int64_t esp_timer_get_time(void);                /* microseconds since boot */

/* ------------------------------------------------------------ the screen: 128 x 64, 1 bit */
enum { UI_LEFT, UI_RIGHT, UI_UP, UI_DOWN, UI_OK, UI_BACK, UI_MENU, UI_NEXT, UI_CFG, UI_STOP, UI_HOME, UI_MAIN, UI_SCREEN };
#define W 128
#define H 64
void px(int x, int y, bool on);
void clear(void);
void hline(int x0, int x1, int y, bool on);
void vline(int x, int y0, int y1, bool on);
void fill(int x0, int y0, int x1, int y1, bool on);
void line(int x0, int y0, int x1, int y1, bool on);
void rframe(int x0, int y0, int x1, int y1, bool on);
void card(int x0, int y0, int x1, int y1);
void circle(int cx, int cy, int r, bool on);
int text(int x, int y, const char *s, bool inv);          /* 8 px font, lower and upper case */
int textf(int x, int y, bool inv, const char *fmt, ...) __attribute__((format(printf, 4, 5)));
int small(int x, int y, const char *s, bool on);          /* 5 px capitals */
int smallf(int x, int y, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
int small_w(const char *s);
int big(int x, int y, const char *s, const char *old, float roll);
int big_w(const char *s);
typedef struct { uint8_t w, h; const char *rows[9]; } icon_t;
void icon(int x, int y, const icon_t *ic, bool on);
extern const icon_t IC_ANT, IC_CHIP, IC_PLAY, IC_PAUSE, IC_WIFI, IC_SAT, IC_BLE, IC_EYE, IC_RADAR, IC_GRID, IC_LINES,
    IC_GEAR, IC_SPEC, IC_ARROW, IC_CROSS, IC_PIN, IC_STAR, IC_HOP, IC_BUG, IC_DRONE;
void header(const char *title, const char *badge);       /* the top bar */
void strip(const char *s, const char *tag);              /* the bottom line */
void hints(const char *l, const char *c, const char *r);
void toast(const char *m, uint32_t now_ms);               /* shown on any screen for a moment */
void empty_note(const char *line1, const char *line2);
void age_str(char *b, size_t n, uint32_t ms);             /* 9S, 4M, 2H */
void dist_str(char *b, size_t n, double m);               /* in the GPS units */
const char *upper(const char *s);                        /* a static upper-case copy */
void spark(int x0, int y0, int x1, int y1, const int8_t *v, int n, int lo, int hi);   /* a line of v[] from lo to hi */
typedef struct { char label[16], state[8], info[30]; const icon_t *ic; bool chevron; } row_t;
/* the node's list: *cur and *top are the app's; the selected row shows its info line */
void list_draw(const char *title, const char *badge, const row_t *r, int n, int *cur, int *top);
int text_dark(int x, int y, const char *s);               /* dark text on a lit ground */
/* a settings page, the node's own look: LEFT / RIGHT change the picked row's
 * value (the app does that in its key handler), the hint shows at the bottom */
typedef struct { const char *label; char val[14]; const char *hint; uint8_t kind, id; bool pending; } crow_t;
enum { RK_VAL, RK_ACT, RK_DIAL, RK_CONFIRM, RK_INFO };
void cfg_draw(const char *title, const crow_t *r, int n, int *cur, int *top);

/* ------------------------------------------------------------ the radio (LR2021) */
/* The OLED's I2C reads as bursts below 1 GHz: band(true) holds its frame for
 * the job, frame(ms) asks for one held frame and waits until it is out. */
void job_band(bool subghz);
void job_frame(unsigned max_ms);

/* ------------------------------------------------------------ Bluetooth, Remote ID, GPS */
#include "ls_rid.h"              /* ls_rid_snapshot, ls_rid_generation, ls_rid_fresh: the node's Remote ID table */
double gps_dist_m(double la1, double lo1, double la2, double lo2);
double gps_bearing(double la1, double lo1, double la2, double lo2);
