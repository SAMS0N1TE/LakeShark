/* Drone RF watch: link evidence and strength history, receive only. Ported
 * from LakeShark's drone watch (components/apps/tui/ls_drone_watch.c): the
 * same tests on the same measurements, without its settings store, seen log,
 * HackRF video source or mesh lease. Evidence is not identity: only Remote ID
 * names an aircraft; everything else is a hopping link or a wide burst that
 * looks like one. The node's radio job (main/node_dwatch.c) feeds it. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "lr_link_detect.h"

#ifdef NAPP_BUILD
void dw_lock_open(void);    /* a node app: before any other dw_ call */
void dw_lock_close(void);   /* and when it closes */
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define DW_ENTRIES 16
#define DW_HISTORY 16
typedef enum { DW_ELRS900, DW_ELRS24, DW_HOPPER900, DW_WIDE24, DW_RID, DW_SOURCES } dw_source_t;
typedef enum { DW_POSSIBLE, DW_LIKELY, DW_CONFIRMED } dw_confidence_t;
typedef enum { DW_STEADY, DW_APPROACHING, DW_RECEDING } dw_trend_t;
typedef struct { int64_t us; float dbm; } dw_rssi_t;
typedef struct {
    uint64_t id, centre_hz;
    dw_source_t source;
    unsigned band_mhz;
    char channel[16], identity[41];   /* RID: the aircraft's Basic ID only */
    float rssi_dbm, peak_dbm, db_per_10s, hits_per_second;
    bool level;                       /* rssi_dbm is a measured level (a link verdict has none) */
    unsigned link_rate_hz, link_score, link_channels, link_hits, channel_hits, cadence_percent;
    dw_trend_t trend;
    dw_confidence_t confidence;
    int64_t first_us, last_us;
    unsigned history_count;
    dw_rssi_t history[DW_HISTORY];    /* oldest first, at most one point a second */
} dw_entry_t;

/* LakeShark's data/drone-watch/defaults.json, v1, minus the video keys. */
typedef struct {
    unsigned gate_db, min_dbm, ttl_s, alert_s, approach_db10s, hopper_channels, hopper_hits,
        cadence_percent, wide_mhz, wide_hits, wifi_tolerance_us;
} dw_config_t;
extern const dw_config_t DW_DEFAULTS;

/* Back to the defaults, every source on, alerts on, table and evidence empty. */
void dw_reset(void);
void dw_source_enable(dw_source_t s, bool on);
bool dw_source_enabled(dw_source_t s);
void dw_alerts(bool on);
/* Runs after the table lock is dropped, with a copy, when an entry is new or
 * starts approaching (at most once per alert_s for one entry). NULL: none. */
typedef void (*dw_notice_fn)(const dw_entry_t *e, bool approaching, void *ctx);
void dw_notice_hook(dw_notice_fn fn, void *ctx);

/* Producers. ELRS 2.4 preamble activity on one of its 80 channels. */
void dw_activity(dw_source_t s, uint64_t hz, float dbm, int64_t us);
/* One sequential RSSI row, n contiguous bins lo..hi, us when it finished.
 * HOPPER900: 860..930 MHz; WIDE24 and ELRS24 (its RSSI fallback):
 * 2400..2483.5 MHz. */
void dw_spectrum(dw_source_t s, const float *dbm, size_t n, uint32_t lo_hz, uint32_t hi_hz, int64_t us);
/* A 900 MHz link window's verdict (lr_link_result). Only hopping counts. */
void dw_link(const lr_link_result_t *r, unsigned band_mhz, uint32_t hz, unsigned channel_hits, int64_t us);
/* A Remote ID aircraft from the BLE/Wi-Fi receiver. */
void dw_rid(uint32_t serial, int rssi, const char *uas_id, int64_t us);

/* Drop entries not heard for ttl_s. */
void dw_expire(int64_t now);
void dw_clear(void);
size_t dw_snapshot(dw_entry_t *out, size_t cap);
unsigned dw_count(void);
uint32_t dw_generation(void);   /* bumps on every change of the table */
const char *dw_source_name(dw_source_t s);   /* elrs900 elrs24 hopper900 wide24 rid */
const char *dw_source_label(dw_source_t s);  /* ELRS 900, ELRS 2.4, 900 HOP, 2.4 WIDE, REMOTE ID */

#ifdef __cplusplus
}
#endif
