/* LakeShark Node (T-Beam 1W2): shared state between the link, the jobs and
 * the OLED. See ../PROTOCOL.md for the line protocol. */
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define NODE_FW "0.1.0"
#define NODE_LINE_MAX 240

/* ---- events: one text line to the P4 (when linked) and the console ---- */
void node_emit(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
/* Commands from BLE or the console: queued and run in order on one task. */
void node_submit(const char *line);
void node_exec(const char *line);

/* ---- BLE link (node_link.c) ---- */
void link_init(const char *name);
bool link_up(void);
bool link_subscribed(void);
int link_rssi(void);
unsigned link_mtu(void);
void link_send_line(const char *s, unsigned n);  /* adds '\n', chunks by MTU */
int link_scan(bool on);                          /* BLE observer for wardrive */
void link_adv_status(void);                      /* refresh the status advert */

/* ---- scanners (node_scan.c) ---- */
void scan_init(void);
int wd_start(void);
void wd_stop(void);
bool wd_on(void);
void scan_ble_advert(const uint8_t addr[6], uint8_t addr_type, int8_t rssi,
                     const uint8_t *data, unsigned len);

/* ---- radio jobs (node_radio.c) ---- */
typedef enum { JOB_IDLE, JOB_WATCH, JOB_SURVEY, JOB_CENSUS } job_kind;
void radio_jobs_init(void);
int job_watch(int argc, char **argv);
int job_survey(int argc, char **argv);
int job_census(int argc, char **argv);
void job_stop(void);
job_kind job_current(void);
const char *job_name(job_kind k);

/* ---- GPS (node_gps.c) ---- */
void gps_init(void);

/* ---- board sensors (node_main.c) ---- */
float node_battery_v(void);
float node_pa_c(void);

/* ---- OLED (node_oled.c) ---- */
void oled_init(void);
void oled_note(const char *s);
void oled_screen(const char *name);  /* home, wd, watch, survey, census, log, next */
void oled_log(const char *line);    /* every emitted line, for the LOG screen */
void oled_dump(void);               /* FB lines: mirror the OLED on the P4 */

/* ---- what the OLED draws. Written by the jobs, read by the OLED task. ---- */
#define WATCH_MAX 6
#define HIST 72
#define SV_BINS 128
#define XT_KEEP 48
typedef struct {
    /* node */
    uint32_t events, cmds;
    char note[22];
    uint8_t lr_major, lr_minor;
    bool radio_ok;
    int session_khz;
    /* wardrive */
    unsigned wf_aps, wf_new_min, bl_devs, bl_new_min, wf_sweeps, tags, deauth;
    uint16_t wf_ch[14];
    char wf_last[33]; int8_t wf_last_rssi;
    char bl_last[20]; int8_t bl_last_rssi;
    char tag_last[24];
    /* GPS */
    bool gps_fix; uint8_t gps_sats; float gps_hdop; double lat, lon; float alt;
    char utc[9];
    /* watch */
    unsigned w_n, w_cycles;
    struct { uint32_t hz; float db, floor_db; bool on; uint32_t keyups; uint32_t on_ms; uint8_t hist[HIST]; } w[WATCH_MAX];
    /* survey: dB per OLED column across the whole span, peak hold */
    uint32_t sv_lo, sv_hi; unsigned sv_pass; int8_t sv_db[SV_BINS], sv_pk[SV_BINS];
    unsigned sv_cursor;
    /* census */
    uint32_t xt_hz; unsigned xt_rate, xt_bursts, xt_ids; float xt_floor;
    unsigned xt_head;
    struct { float t, off, dur, db; } xt[XT_KEEP];
} node_view_t;
extern node_view_t V;
