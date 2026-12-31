/* Receive-only link evidence and strength history. No payloads or bearings. */
#ifndef LS_DRONE_WATCH_H
#define LS_DRONE_WATCH_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "../../../app-sdk/lib/lap_wide.h"
#ifdef __cplusplus
extern "C" {
#endif
#define LS_DW_ENTRIES 32
#define LS_DW_HISTORY 32
typedef enum { LS_DW_ELRS900, LS_DW_ELRS24, LS_DW_HOPPER900,
    LS_DW_WIDE24, LS_DW_ANALOG58, LS_DW_RID, LS_DW_SOURCES } ls_dw_source_t;
/* An entry's source beyond the watch's own six: LS_DW_SOURCES is gear (ls_rid_wifi.h), this one the page's search for
 * digital video (ls_drone_video.h), with a switch of its own. */
#define LS_DW_VIDEO24 ((ls_dw_source_t)(LS_DW_SOURCES + 1))
/* SEEN: a signal that is no drone by itself. Shown on DRONES, never an alert, a count or a WARDRIVE find. */
typedef enum { LS_DW_SEEN, LS_DW_POSSIBLE, LS_DW_LIKELY, LS_DW_CONFIRMED } ls_dw_confidence_t;
typedef enum { LS_DW_STEADY, LS_DW_APPROACHING, LS_DW_RECEDING } ls_dw_trend_t;
typedef struct { int64_t us; float dbm; } ls_dw_rssi_t;
typedef struct {
    uint64_t id, centre_hz;
    ls_dw_source_t source;
    unsigned band_mhz;
    char channel[16], identity[41]; /* RID aircraft Basic ID only; no operator fields */
    float rssi_dbm, peak_dbm, db_per_10s, hits_per_second;
    bool calibrated; /* false: SDR relative dB, never pass off dBFS as dBm */
    unsigned link_rate_hz, link_score, link_channels, link_hits, channel_hits, cadence_percent;
    ls_dw_trend_t trend;
    ls_dw_confidence_t confidence;
    int64_t first_us, last_us;
    unsigned history_count;
    ls_dw_rssi_t history[LS_DW_HISTORY]; /* oldest first */
} ls_drone_watch_entry_t;
typedef struct {
    bool enabled, alerts;
    uint32_t sources, cycle_ms, dropped;
    bool running[LS_DW_SOURCES];
    char reason[LS_DW_SOURCES][96], config[96];
} ls_drone_watch_status_t;
/* Starts a static PSRAM-stack RF worker on core 0. No screen registration. */
bool ls_drone_watch_start(void);
/* Nonblocking snapshots: SIZE_MAX / false means busy; preserve previous view. */
size_t ls_drone_watch_snapshot(ls_drone_watch_entry_t *out, size_t cap);
bool ls_drone_watch_status(ls_drone_watch_status_t *out);
bool ls_drone_watch_read(uint64_t id, ls_drone_watch_entry_t *out);
const char *ls_drone_watch_source(ls_dw_source_t source);
const char *ls_drone_watch_label(ls_dw_source_t source);
bool ls_drone_watch_enable(bool on);
bool ls_drone_watch_source_enable(ls_dw_source_t source, bool on);
bool ls_drone_watch_alerts(bool on);
/* Where each source last actually measured: lo..hi MHz at `us` (0 = never).
 * For drawing scan progress from real measurements; lock free. */
typedef struct { uint32_t lo_mhz, hi_mhz; int64_t us; } ls_dw_cursor_t;
void ls_drone_watch_cursor(ls_dw_cursor_t out[LS_DW_SOURCES]);
/* Live entries above SEEN, cheap enough for a home tile every frame. */
unsigned ls_drone_watch_count(void);
/* DRONES is on screen: the watch may pause MeshCore to use the LoRa radio.
 * In the background it waits for the mesh instead. */
void ls_drone_watch_foreground(bool on);
bool ls_drone_watch_borrows(const char *screen, uint32_t lora_caps);
/* Callback runs on the RF worker, after the bounded detector queue accepts.
 * Must be nonblocking; entry is call-local. NULL removes it. */
typedef void (*ls_drone_watch_notice_fn)(uint64_t id, bool approaching, void *ctx);
void ls_drone_watch_notice_hook(ls_drone_watch_notice_fn fn, void *ctx);
void ls_drone_watch_legacy(bool enabled); /* detector's old ELRS900 request */
void ls_drone_watch_step(int64_t now_us); /* worker only; bounded radio pass */
int ls_drone_watch_command(int argc, char **argv);
/* Producer API; all calls below are serialized on the RF worker. Useful for
 * recorded/fake feeds too. Packet activity is preamble/header only. */
void ls_drone_watch_lora900(unsigned band, unsigned channel, unsigned sf, float dbm, int64_t us);
/* One look for ELRS 2.4 is over: a quarter of a second on one channel at SF5 + sf, dbm the strongest answer, 0 for none. */
void ls_drone_watch_elrs24(uint64_t hz, unsigned sf, float dbm, int64_t us);
/* What the wide source swept in this round: a copy, the time of its last sweep, and the round's number. A round has
 * LS_DW_WIDE_ROWS sweeps or more and is over when the radio went on to another source, or at LS_DW_WIDE_FULL. */
#define LS_DW_WIDE_ROWS 24
#define LS_DW_WIDE_FULL 120
unsigned ls_drone_watch_wide(lap_wide_t *out, int64_t *last_us);
/* Contiguous RSSI bins, each pass's actual measurement timestamp, not a timer.
 * Sequential sweeps are heuristic evidence, never proof of modulation. */
void ls_drone_watch_spectrum(ls_dw_source_t source, const float *dbm, size_t n,
    uint32_t lo_hz, uint32_t hi_hz, int64_t us);
/* Envelope power, >=2 ms at >=100 kS/s. No video demodulation or pixels. */
bool ls_drone_watch_video(const float *power, size_t n, uint32_t sample_rate);
void ls_drone_watch_analog(unsigned channel, const float *power, size_t n,
    uint32_t sample_rate, float level, bool calibrated, int64_t us);
/* A digital video link the page has made sure of. key: the same for the same link. Any task. */
void ls_drone_watch_video24(unsigned key, uint64_t hz, float db, const char *channel, int64_t us);
/* Strict v1 numeric JSON schema, validated atomically; worker only, idle. */
bool ls_drone_watch_configure(const char *json, size_t len);
#ifdef __cplusplus
}
#endif
#endif
