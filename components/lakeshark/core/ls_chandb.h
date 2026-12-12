#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "scan_channels.h"

#ifdef __cplusplus
extern "C" {
#endif

#define LS_CHANDB_MAX 4096
#define LS_CHANDB_MERGE_HZ 1000u
#define LS_CHANDB_CELL_KM 5
#define LS_CHANDB_MAX_AGE_S (90u * 24u * 3600u)
#ifndef LS_CHANDB_PATH
#define LS_CHANDB_PATH "/sdcard/lakeshark/chandb.bin"
#endif

enum {
    LS_CH_UNKNOWN, LS_CH_P25, LS_CH_P25P2, LS_CH_DMR, LS_CH_NXDN, LS_CH_NFM,
    LS_CH_WFM, LS_CH_AM, LS_CH_USB, LS_CH_LSB, LS_CH_POCSAG, LS_CH_FLEX,
    LS_CH_ADSB, LS_CH_MESHCORE, LS_CH_MESHTASTIC, LS_CH_LORA, LS_CH_AIS,
    LS_CH_ACARS, LS_CH_APRS, LS_CH_COUNT
};

enum { LS_CHS_DECODER, LS_CHS_SIGID, LS_CHS_IMPORT, LS_CHS_USER };
enum {
    LS_CHF_FAV = 1u, LS_CHF_USER = 2u, LS_CHF_HIDE = 4u, LS_CHF_POS = 8u,
    LS_CHF_P25IDS = 16u, LS_CHF_CC = 32u
};
enum {
    LS_CHO_NAC = 1u, LS_CHO_WACN = 2u, LS_CHO_SYSID = 4u, LS_CHO_SITE = 8u,
    LS_CHO_CC = 16u, LS_CHO_ID = 32u, LS_CHO_LORA = 64u
};

typedef struct ls_chan_obs {
    uint64_t hz;
    bool have_pos;
    double lat, lon;
    uint8_t mode, source;
    int16_t rssi10;
    uint32_t unix_s, have;
    uint16_t nac, sysid;
    uint32_t wacn;
    uint8_t rfss, site, cc;
    uint32_t id;
    uint8_t sf;
    uint32_t bw_hz;
    const char *label;
} ls_chan_obs_t;

typedef struct ls_chan {
    uint64_t hz;
    int32_t lat_e5, lon_e5;
    uint32_t first_s, last_s, up_s, hits, ids_seen, seq;
    uint32_t wacn, bw_hz, ids[6];
    char label[24];
    uint16_t flags, nac, sysid;
    int16_t best_rssi10, last_rssi10, lat_fraction, lon_fraction;
    uint8_t mode, source, rfss, site, cc, sf, n_ids, have;
} ls_chan_t;

bool ls_chandb_init(void);
void ls_chandb_set_path(const char *path);
bool ls_chandb_load(void);
bool ls_chandb_save(void);
bool ls_chandb_dirty(void);
uint32_t ls_chandb_rev(void);
int ls_chandb_count(void);
void ls_chandb_clear(void);
bool ls_chandb_observe(const ls_chan_obs_t *o);
bool ls_chandb_forget(uint64_t hz, uint8_t mode);
bool ls_chandb_set_label(uint64_t hz, uint8_t mode, const char *label);
bool ls_chandb_set_fav(uint64_t hz, uint8_t mode, bool on);
bool ls_chandb_set_hidden(uint64_t hz, uint8_t mode, bool on);
int ls_chandb_near(bool have_pos, double lat, double lon, float km,
                   uint32_t mode_mask, ls_chan_t *out, int cap);
int ls_chandb_at(uint64_t hz, uint32_t tol_hz, bool have_pos, double lat,
                 double lon, float km, ls_chan_t *out, int cap);
int ls_chandb_import_text(const char *text, size_t n, bool have_pos, double lat,
                          double lon, char *note, size_t note_cap);
int ls_chandb_export_csv(char *out, size_t cap, int first, int *next);
int ls_chandb_to_scan(const ls_chan_t *rows, int n, scan_channel_t *out, int cap);
const char *ls_chandb_mode_name(uint8_t mode);

#ifdef __cplusplus
}
#endif
