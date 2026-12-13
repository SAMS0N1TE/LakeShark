/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include "s4_lr.h"

enum { S4_DEVICES = 24, S4_RECENT = 16, S4_SESSIONS = 7 };
typedef enum { S4_ALL, S4_TPMS, S4_WX, S4_REMOTES, S4_METERS, S4_PLANS } s4_plan_t;

typedef struct {
    lr433_class_t cls;
    lr433_proto_t proto;
    char model[28], id[16], readings[96], unit[12];
    double value;                 /* NAN when the packet has no reading */
    int8_t channel, battery;      /* -1 absent, Acurite channels are ASCII */
    int16_t rssi;                 /* tenths dBm, S4_NO_RSSI when unknown */
    uint32_t count, first_ms, last_ms;
} s4_device_t;

typedef struct {
    const char *tag;
    uint32_t hz;                  /* exact tuned MHz = hz / 1e6 */
    uint32_t bursts, decoded, undecoded, last_burst_ms;
    int16_t rssi_now;             /* tenths dBm, S4_NO_RSSI before first sample */
    int16_t err;                  /* the last setup or poll error, 0 none */
    uint32_t errors, rerr;        /* rerr: napp_radio_errors() after the last error */
} s4_session_t;

typedef struct {
    s4_device_t devices[S4_DEVICES];
    unsigned device_count;
    struct { unsigned device; uint32_t ms; } recent[S4_RECENT];
    unsigned head, count;         /* next recent slot and number valid */
    s4_session_t sessions[S4_SESSIONS]; /* stable indices across plan changes */
    int current;                  /* -1 between sessions and while idle */
    uint32_t since_ms, change;
    s4_plan_t plan;
    int offset_khz;               /* requested settings for the next start */
    bool running;
} s4_view_t;

extern s4_view_t S4;
void s4_lock(void);
void s4_unlock(void);
/* Command/UI thread, outside the view lock. "offset <signed kHz>" takes
 * effect on the next start. "start <plan>" saves and starts the plan. */
int s4_cmd(int argc, char **argv);
extern volatile bool s4_animating;   /* s4ui.c: flaps move, the radio loop gives frames sooner */
void s4ui_open(void);
void s4ui_close(void);
void s4ui_draw(uint32_t now);
bool s4ui_key(int key, uint32_t now);
void s4ui_tick(uint32_t now);
