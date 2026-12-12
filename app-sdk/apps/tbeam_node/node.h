/* NODE core: the LakeShark Node text protocol (node/tbeam1w2/PROTOCOL.md),
 * kept free of drawing and Bluetooth so it builds and is tested on the host
 * (test/test_node_core.c). main.c owns the link and the screens.
 *
 * Pieces:
 *   node_rx_*      joins notification payloads into lines ('\n' ends one)
 *   node_line      parses one event line into node_t and says what it was
 *   node_advert    reads an advert or scan response: is it a node, its name,
 *                  and the status bytes (company 0xFFFF, 'L' 'S' job wd batt)
 *   node_freqs     parses a typed MHz list ("851.0125, 852.5") into Hz */
#ifndef NODE_H
#define NODE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define NODE_LINE_MAX 256       /* the node sends lines up to 240 bytes */
#define NODE_LOG 32
#define NODE_LOG_W 96
#define NODE_WATCH_MAX 6
#define NODE_HIST 96            /* watch history slots, one a WS report (10 s): 16 minutes */
#define NODE_CA_LOG 16          /* the latest key-ups and drops */
#define NODE_SV_COLS 128
#define NODE_RECENT 12          /* recent Wi-Fi and BLE rows */
#define NODE_TRACKERS 8
#define NODE_XT 64
#define NODE_SEEN 512           /* unique addresses remembered per kind */
#define NODE_WF_CH 14

/* 128-bit UUIDs as they come over the air (little endian). */
extern const uint8_t NODE_UUID_SERVICE[16];
extern const uint8_t NODE_UUID_CMD[16];
extern const uint8_t NODE_UUID_EVT[16];

/* ---- joining notifications into lines ------------------------------------ */

typedef struct {
    char buf[NODE_LINE_MAX];
    int n;
    bool skipping;              /* a line ran past NODE_LINE_MAX: drop to '\n' */
    uint32_t lines, overflows;
} node_rx_t;
typedef void (*node_line_fn)(const char *line, void *ctx);
void node_rx_reset(node_rx_t *rx);
/* Feed one payload; every complete line goes to fn (without '\r' or '\n'). */
void node_rx_feed(node_rx_t *rx, const uint8_t *data, size_t len, node_line_fn fn, void *ctx);

/* ---- what a line was ------------------------------------------------------ */

enum {
    NL_NONE = 0, NL_HI, NL_PONG, NL_ST, NL_OK, NL_ER, NL_JOB, NL_WF, NL_BL, NL_DT, NL_GP,
    NL_CA_ON, NL_CA_OFF, NL_WS, NL_SV, NL_SP, NL_XT, NL_FB, NL_OTHER, NL_BAD
};
/* Jobs, as the scan response numbers them. */
enum { NODE_JOB_IDLE = 0, NODE_JOB_WATCH, NODE_JOB_SURVEY, NODE_JOB_CENSUS, NODE_JOB_MESH };

typedef struct {
    uint32_t hz;
    bool on;
    float db;                   /* over the floor: CA on, or the latest WS */
    float dbfs, floor_dbfs;
    float peak_db;              /* the last key-up's peak */
    uint32_t keyups;
    uint32_t last_ms;           /* how long the last key-up lasted */
    uint32_t on_at;             /* app ms when it keyed up */
    uint8_t hist[NODE_HIST];    /* oldest first: 1 keyed at some point in that slot */
} node_chan_t;

typedef struct {
    uint32_t hz;
    bool on;
    float db;                   /* on: over the floor; off: the peak */
    float dbfs;                 /* on only */
    uint32_t ms;                /* off: how long it was up */
    uint32_t at;                /* app ms */
    uint32_t node_ms;           /* node uptime clock, 0 from older firmware */
} node_ca_t;

typedef struct {
    uint8_t bssid[6];
    int8_t rssi;
    uint8_t ch;
    char auth[10];
    char ssid[33];
    bool has_pos;
    double lat, lon;
} node_wf_t;

typedef struct {
    uint8_t addr[6];
    int8_t rssi;
    char kind[10];
    char name[24];
    bool has_pos;
    double lat, lon;
} node_bl_t;

typedef struct {
    uint8_t addr[6];
    char kind[10];
    int seen_min, count, rssi, moved;
    uint32_t at_ms;             /* app ms of the latest DT */
    uint32_t reports;
    bool has_pos;
    double lat, lon;
} node_tracker_t;

typedef struct {
    float t_s;
    uint32_t abs_hz;
    int32_t off_hz;
    int32_t width_hz;
    float dur_ms, pwr_db;
} node_xt_t;

typedef struct {
    /* HI */
    bool have_hi;
    char name[24], fw[24], mac[24], radio[12], lr[12], caps[64];
    char spi_khz[12], session_khz[12];
    /* ST: kept as the node wrote them, numbers parsed where they are */
    bool have_st;
    uint32_t st_at;             /* app ms */
    char up[16], job[12], wd[6], bat[12], pa[12], heap[12], psram[12], gps[16], ev[12];
    float bat_v, pa_c;          /* < -999 when unknown */
    int job_id;                 /* NODE_JOB_*, from ST, JOB and our own commands */
    bool wd_on;
    uint32_t pong_ms, pong_at;
    char last_ok[48], last_er[64];

    /* GP: the node's own GPS */
    bool gp_have, gp_fix;
    double gp_lat, gp_lon;
    float gp_alt, gp_hdop;
    int gp_sats;
    char gp_utc[16];

    /* WATCH */
    int nchan;
    node_chan_t chan[NODE_WATCH_MAX];
    uint32_t ws_passes, ws_count;
    float ws_ms_pass, ws_ms_dwell;
    uint32_t ca_count;
    node_ca_t ca_log[NODE_CA_LOG];
    int ca_head, ca_n;

    /* SURVEY */
    uint32_t sv_lo, sv_hi;
    uint8_t sv_cur[NODE_SV_COLS], sv_peak[NODE_SV_COLS];   /* dBFS + 160; 0 = none */
    uint32_t sv_lines, sv_passes;
    uint32_t sp_hz, sp_steps;
    float sp_dbfs, sp_ms;
    bool sp_have;

    /* WARDRIVE */
    uint32_t wf_lines, bl_lines, dt_lines;
    uint16_t wf_unique, bl_unique;
    uint16_t wf_per_ch[NODE_WF_CH + 1];     /* unique APs on channels 1..14; [0] other */
    node_wf_t wf[NODE_RECENT];  int wf_head, wf_n;
    node_bl_t bl[NODE_RECENT];  int bl_head, bl_n;
    node_tracker_t trk[NODE_TRACKERS]; int ntrk;
    uint8_t wf_seen[NODE_SEEN][6]; uint8_t wf_seen_ch[NODE_SEEN];
    uint8_t bl_seen[NODE_SEEN][6];

    /* CENSUS */
    uint32_t census_hz;
    node_xt_t xt[NODE_XT]; int xt_head, xt_n;
    uint32_t xt_total;

    /* MIRROR: the OLED, 8 pages of 128 columns, bit 0 the top row */
    uint8_t fb[8][128];
    uint16_t fb_rows;           /* which of the 16 FB lines arrived since the last shot */
    uint32_t fb_serial;

    /* LOG: the latest lines, FB/SV/WS left out */
    struct { char text[NODE_LOG_W]; uint8_t kind; uint32_t at; } log[NODE_LOG];
    int log_head, log_n;

    uint32_t lines, bad;
} node_t;

/* Where a tagged sighting was: filled by the app (board GPS, else node GP). */
typedef struct { bool ok; double lat, lon; } node_pos_t;

/* What the app may want to act on, from the line just parsed. */
typedef struct {
    int kind;                   /* NL_* */
    int index;                  /* CA: channel; DT: tracker; WF/BL: recent row */
    bool fresh;                 /* DT: first report of this tracker; WF/BL: first time seen */
} node_ev_t;

void node_init(node_t *n);
/* Parse one line. now_ms stamps it; pos tags WF/BL/DT (may be NULL). */
int node_line(node_t *n, const char *line, uint32_t now_ms, const node_pos_t *pos, node_ev_t *ev);

/* Before a new watch, survey or census: forget the old one's results. */
void node_watch_set(node_t *n, const uint32_t *hz, int count);
void node_survey_clear(node_t *n, bool peaks_only);
void node_census_clear(node_t *n, uint32_t hz);
void node_wardrive_clear(node_t *n);

/* ---- adverts ------------------------------------------------------------- */

typedef struct {
    bool node;                  /* the service UUID, an LS-NODE- name or LS status bytes */
    bool has_uuid, has_name, has_status;
    char name[32];
    uint8_t job, wd, batt;      /* batt in 0.05 V steps, 0 = USB with no cell */
} node_adv_t;
void node_advert(const uint8_t *p, size_t n, node_adv_t *out);

/* ---- helpers --------------------------------------------------------------- */

/* "851.0125,852.5 853" to Hz; returns how many (up to max), -1 if one was not a number. */
int node_freqs(const char *text, uint32_t *hz, int max);
/* A decimal number ("-87.5", "12", "4.05V"): true when it began with one. */
bool node_num(const char *s, double *out);
/* MHz with the trailing zeros trimmed: 851012500 -> "851.0125". */
void node_fmt_mhz(char *out, size_t cap, uint32_t hz);
/* "aa:bb:cc:dd:ee:ff" (or no separators) to bytes in written order. */
bool node_mac(const char *s, uint8_t out[6]);
const char *node_job_name(int job);

#endif
