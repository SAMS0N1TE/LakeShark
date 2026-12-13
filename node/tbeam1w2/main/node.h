/* LakeShark Node (T-Beam 1W2): shared state between the link, the jobs and
 * the OLED. See ../PROTOCOL.md for the line protocol. */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "mesh_line.h"
#include "node_subghz.h"

#define NODE_FW "0.17.1"
#define NODE_LINE_MAX 240
#define NODE_EVENT_MAX 420  /* extended pager lines sent to the P4 */

/* ---- events: one text line to the P4 (when linked) and the console ---- */
void node_emit(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void node_emit_pager(const char *metadata, const char *event);
/* Commands from BLE or the console: queued and run in order on one task. */
void node_submit(const char *line);
void node_submit_link(const char *line, unsigned generation);   /* from BLE, generation nonzero for the current P4 */
unsigned node_cmd_link_generation(void);
bool node_cmd_from_link(void);               /* the command running now came over BLE */
bool node_cmd_from_host(void);               /* over BLE or the USB console, not the OLED or an SD app */
bool node_cmd_from_app(void);                /* an SD app sent it (napp_node_cmd): the screen stays on the app */
void node_submit_app(const char *line);
void node_exec(const char *line);
void node_emit_raw(const char *s, bool sd);   /* console and BLE only, never the OLED LOG */

/* ---- BLE link (node_link.c) ---- */
void link_init(const char *name);
bool link_up(void);
bool link_subscribed(void);
unsigned link_drops(void);
int link_rssi(void);
unsigned link_mtu(void);
unsigned link_generation(void);                  /* counts P4 connections */
void link_send_line(const char *s, unsigned n);  /* adds '\n', chunks by MTU */
void link_send_reply(unsigned generation, const char *s);
int link_scan(bool on);                          /* BLE observer on or off; use link_scan_for */
/* The observer runs while any of these wants it: WARDRIVE, BUG HUNT, DRONES. */
enum { SCAN_WD = 1, SCAN_DR = 4, SCAN_APP = 8 };
int link_scan_for(unsigned who, bool on);

/* node_drones.c: Remote ID */
bool drones_on(void);
int drones_listen(bool on);
int drones_cmd(int argc, char **argv);
void drones_ble(const uint8_t addr[6], uint8_t addr_type, int8_t rssi, const uint8_t *data, unsigned len);
void drones_wifi_hook(void);   /* after esp_wifi_start: beacons' Remote ID elements to the table */
void link_adv_status(void);                      /* refresh the status advert */
void link_readvertise(void);                     /* advertise again if someone may come (HID on or off) */

/* ---- scanners (node_scan.c) ---- */
void scan_init(void);
int wd_start(void);
void wd_stop(void);
bool wd_on(void);
bool wd_radio_idle(void);
void scan_ble_advert(const uint8_t addr[6], uint8_t addr_type, int8_t rssi,
                     const uint8_t *data, unsigned len);
bool gps_place(int32_t *lat, int32_t *lon);
void hw_watch_alert(unsigned kind, bool quiet);

/* ---- radio jobs (node_radio.c) ---- */
typedef enum { JOB_IDLE, JOB_WATCH, JOB_SURVEY, JOB_CENSUS, JOB_MESH, JOB_APP, JOB_REPLAY, JOB_PAGERS, JOB_METERS } job_kind;
void radio_jobs_init(void);
int job_watch(int argc, char **argv);
int job_survey(int argc, char **argv);
int job_census(int argc, char **argv);
int job_receive(job_kind kind, int argc, char **argv);
int job_mesh(int argc, char **argv);    /* mesh [preset] [MHz] [sf= bw= cr= sync= pre=], mesh arm|disarm|tx */
int job_app(void);                      /* an SD app's radio job (node_napp.c) */
void job_band(bool subghz);             /* a job that changes band: sub-GHz holds the OLED frame */
void job_frame(unsigned max_ms);        /* sub-GHz job: one held OLED frame now, back when it is on the panel */
/* ---- MESH presets (node_mesh.c) ---- */
int mesh_presets(void);
const char *mesh_preset_name(int i);
const char *mesh_preset_tag(int i);
uint32_t mesh_preset_hz(int i);
int mesh_preset_find(const char *s);
uint32_t mesh_preset_bw(int i);
bool mesh_preset_lora(int i, ml_lora *o);   /* false: not a LoRa preset */
void mesh_run(int preset, uint32_t hz, const ml_lora *lo, volatile bool *stop);
int mesh_tx_cmd(int argc, char **argv);   /* mtx <seq> <k>/<n> <hex> */
int mesh_arm_cmd(int argc, char **argv);  /* mesh arm [dBm] | disarm | tx */
int job_replay(uint32_t hz);
bool job_storage_idle(void);
bool job_sd_begin(void);
void job_sd_end(void);
void job_stop(void);
job_kind job_current(void);
bool job_subghz(void);   /* a job is running below 1 GHz: the OLED holds its frame */
void job_view_shown(void);   /* the OLED calls this right after flushing its held frame */
bool job_window(uint32_t *lo, uint32_t *hi);   /* RF span the job listens to; false: none or too wide */
const char *job_name(job_kind k);

/* ---- TK21 keys (node_keys.c) ---- */
void keys_cmd(int argc, char **argv);   /* console: keys [secs] */
void *node_adc1(void);                  /* node_main.c's ADC1 oneshot unit; NULL until it opens */

/* ---- UF2 MODE (node_uf2.c, UF2.md) ---- */
enum { UF2_NO_SLOT, UF2_EMPTY, UF2_READY };   /* old layout; no TinyUF2 in the uf2 slot; ready */
int uf2_state(void);
const char *uf2_state_name(int s);   /* OLD MAP, NONE, READY */
void uf2_cmd(int argc, char **argv); /* console: uf2 (reboot into TinyUF2) | uf2 info */
void uf2_boot_check(void);           /* app_main, first: the bootloader ignored a UF2 request */

/* ---- GPS (node_gps.c) ---- */
void gps_init(void);
uint64_t gps_utc_at_us(void);   /* when the last RMC line set V.utc / V.date, 0: none or being written */

/* ---- board sensors (node_main.c) ---- */
float node_battery_v(void);
float node_pa_c(void);
float node_pa_c_fresh(uint32_t max_age_ms);   /* reads now if older, even while linked; NAN: no reading */

/* ---- LED, fan, PPS (node_hw.c) ---- */
enum { HW_LED_OFF, HW_LED_RF, HW_LED_ON };
enum { HW_FAN_AUTO, HW_FAN_ON, HW_FAN_OFF };
void hw_init(void);
void hw_cmd(int argc, char **argv);   /* led [off|rf|on], fan [auto|on|off] */
int hw_led_mode(void);
int hw_fan_mode(void);
void hw_set_led(int m);
void hw_set_fan(int m);
const char *hw_led_name(int m);
const char *hw_fan_name(int m);
bool hw_fan_on(void);
bool hw_pps_locked(void);
uint32_t hw_pps_count(void);
uint64_t hw_pps_us(void);       /* the last PPS edge, esp_timer microseconds */
void node_heap(unsigned *internal, unsigned *psram);   /* free bytes */

/* ---- OLED (node_oled.c) ---- */
void oled_init(void);
void oled_note(const char *s);
void oled_screen(const char *name);  /* home, wd, watch, survey, census, apps, pad, log, next, off, on, live, hold */
void oled_log(const char *line);    /* every emitted line, for the LOG screen */
void oled_dump(void);               /* FB lines: mirror the OLED on the P4 */
void oled_rec(unsigned n);          /* shot rec N: keep the next N panel frames */
void oled_rec_dump(void);           /* shot dump: FR lines */
void oled_contrast(int v);          /* 1..255, set on the next frame */

/* ---- what the OLED draws. Written by the jobs, read by the OLED task. ---- */
#define WATCH_MAX 6
#define HIST 72
#define SV_BINS 128
#define SV_WF 23
#define XT_KEEP 48
#define MESH_MAX 32
#define MESH_LOG 16
#define SIG_MAX 24
#define SIG_LV 16
#define WD_LIST 24
#define WD_RH 8
typedef struct { uint8_t a[6]; char name[18]; char auth[7]; int8_t rssi, best; uint8_t kind, ch, rh_n; bool hint; uint16_t n;
                 uint32_t first_s, last_s; int8_t rh[WD_RH]; } wd_item_t;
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
    bool gps_fix; uint8_t gps_sats, gps_view; float gps_hdop; double lat, lon; float alt, gps_kmh, gps_course;
    char utc[9], date[11];   /* hh:mm:ss, yyyy-mm-dd from RMC */
    /* watch */
    unsigned w_n, w_cycles;
    struct { uint32_t hz; float db, floor_db; bool on; uint32_t keyups; uint32_t on_ms; uint8_t hist[HIST]; } w[WATCH_MAX];
    /* survey: dB per OLED column across the whole span, peak hold */
    uint32_t sv_lo, sv_hi; unsigned sv_pass; int8_t sv_db[SV_BINS], sv_pk[SV_BINS];
    /* the last SV_WF passes, row (sv_pass - 1) % SV_WF the newest: the job
     * keeps them, so the OLED's waterfall fills while its frame is held */
    int8_t sv_wf[SV_WF][SV_BINS];
    unsigned sv_cursor;
    /* census */
    uint32_t xt_hz; unsigned xt_rate, xt_bursts, xt_ids; float xt_floor;
    unsigned xt_head;
    struct { float t, off, dur, db, over_floor; } xt[XT_KEEP];
    /* mesh: nodes heard (Meshtastic 'T', MeshCore 'C') and the last packets */
    uint32_t mesh_hz; uint8_t mesh_preset; unsigned mesh_pkts, mesh_bad, mesh_n, mesh_log_head; float mesh_floor;
    struct { uint32_t id, last_ms; char name[16], last[7]; int8_t rssi, snr; uint8_t hops, kind, classified; bool has_pos, hint;
             uint16_t count; int32_t lat, lon; int8_t rh[WD_RH]; uint8_t rh_n; } mesh[MESH_MAX];
    struct { char s[40]; uint32_t ms, id; } mesh_log[MESH_LOG];
    struct { uint32_t hz, first_ms, last_ms; uint16_t n, baud, dev, dur_ms; int8_t db, snr; uint8_t mod, fp, gen, lv_n;
             int8_t lv[SIG_LV]; int32_t lat, lon; uint32_t id; sub_signal_t raw; } sig[SIG_MAX];
    unsigned sig_n, sig_gen;
    volatile uint8_t sig_clear;
    wd_item_t ap[WD_LIST], dev[WD_LIST];
    unsigned ap_n, dev_n;
    /* mesh job: frames forwarded to the P4, sends, TX gate */
    unsigned mfwd, mtx_sent, mtx_fail, mtx_q; uint8_t mesh_lora, mtx_armed, mtx_latch, mtx_link; int8_t mtx_dbm;
    float mtx_pa; uint32_t mfwd_ms, mtx_ms; int8_t mfwd_rssi, mfwd_snr; uint8_t mfwd_len, mtx_len;
    ml_lora mesh_cfg;
    uint32_t poke;   /* bumped when a held frame should be redrawn (a mesh packet) */
} node_view_t;
extern node_view_t V;
