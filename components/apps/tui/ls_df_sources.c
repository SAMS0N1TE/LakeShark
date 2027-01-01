#include "ls_df_sources.h"
#include "../../lakeshark/core/ls_mem_plain.h"
#include "ls_drone_watch.h"
#ifndef ESP_PLATFORM
#pragma weak ls_drone_watch_read
#endif
#include "ls_df_band.h"
#include "ls_trail.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "esp_attr.h"

/* RADIOS' names for whoever holds a dongle (scr_radios.c). */
bool ls_radios_holder(const char *endpoint_id, char *app, size_t n) __attribute__((weak));
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "ls_df.h"
#include "ls_field.h"
#include "ls_ble_heard.h"
#include "ls_ble_names.h"
#include "ls_wireless.h"
#include "../../../main/ls_wifi.h"
#include "ls_value.h"
#include "ls_mesh.h"
#include "ls_mixrf.h"
#include "ls_mixrf_control.h"
#include "ls_lora.h"
#include "ls_radio_select.h"
#include "radio/radio_endpoint.h"
#include "ls_textpack.h"

#define FRESH_US     1500000
#define SDR_OFFSET   200000        /* tune beside the target, away from DC */
#define SDR_PAIRS    2048
#define SDR_BAND     25000
#define SDR_DC       20000         /* closer than this to the centre is the DC spike */
#define WIFI_SCAN_US 3000000
#define QUEUE        64
#define DWELL_MIN_MS 150


typedef struct {
    bool active;
    uint64_t drone_id, measured_hz;
    ls_dfs_t source;
    uint32_t freq[LS_DFS_CHANNELS];
    int nch;
    uint32_t dwell_ms;
    bool address_target;
    int target;                     /* -1: everything the source hears */
    char target_key[40];            /* SSID, BLE address or mesh id */
    char target_name[40];
    float level;
    int64_t level_us;
    uint32_t updates;
    const char *unit;
    char status[96];
    bool retune;                    /* worker must re-apply the channels */
    int cur;                        /* channel being dwelt on, from the worker */
    char owner[16];                 /* who started it: the SDR is claimed in this name */
} slot_t;

static StaticSemaphore_t s_lock_memory;
static SemaphoreHandle_t s_lock;
static unsigned s_lock_once;
static void lock_init(void)
{
    unsigned expected = 0;
    if (__atomic_compare_exchange_n(&s_lock_once, &expected, 1, false,
                                    __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
        s_lock = xSemaphoreCreateMutexStatic(&s_lock_memory);
        __atomic_store_n(&s_lock_once, 2, __ATOMIC_RELEASE);
    } else {
        while (__atomic_load_n(&s_lock_once, __ATOMIC_ACQUIRE) != 2) vTaskDelay(1);
    }
}
EXT_RAM_BSS_ATTR static struct {
    slot_t slot[LS_DFS_SLOTS];
    ls_dfs_reading_t q[QUEUE];
    int qhead, qn;
} s;
static EXT_RAM_BSS_ATTR slot_t s_suspended[LS_DFS_SLOTS];

/* Worker-only. The radios themselves: two slots never share one, which
   ls_dfs_conflict makes sure of, so one of each is enough. */
static ls_radio_session_t *s_session;
static bool s_streaming, s_hackrf;
static uint64_t s_sdr_centre;
static int s_sdr_flush;            /* captures still to drop: they predate a change */
/* Gain in tenths of a dB, stepped so the strongest channel sits well
   inside the converter's range. A transmitter a few metres away pinned a
   fixed 29.7 dB at full scale in every direction, which leaves no bearing
   to find. Levels are reported with the gain taken off, so a step does
   not move the lobe. */
/* Zero follows the level-compensated search loop. Keep manual settings
   separate by tuner so a channel hop can reapply the same hardware step. */
static int find_step[2], find_applied;
int *ls_find_gain(int radio) { return &find_step[radio==LS_RSEL_SDR_HACKRF]; }
static int s_sdr_gain;
static int64_t s_sdr_gain_us;
/* The last capture with anything strong in it. A keyed transmitter's gaps
   look quiet one capture at a time; stepping up on one of those put the
   gain straight back into the burst. */
static int64_t s_sdr_warm_us;
#define SDR_GAIN_STEP 100
#define SDR_HOT_DBFS  (-8.0f)      /* this close to full scale: step down */
#define SDR_COLD_DBFS (-42.0f)     /* everything under this: step up, slowly */
#define SDR_UP_US     3000000
static uint8_t *s_iq;
static int64_t s_wifi_scan_us;
/* Worker-only, per slot. */
typedef struct {
    ls_dfs_t running;
    uint32_t heard;                 /* mesh packets, adverts, mixrf samples */
    uint32_t field_seq, wifi_rev, wifi_ms;
    int cur;
    int64_t dwell_until;
    uint32_t tuned_hz;
    int settle;                     /* readings still to drop after a retune */
    int64_t wifi_address_us;
    int64_t det_us, beacon_us;      /* last packet seen; last beacon packet */
} work_t;
static work_t w[LS_DFS_SLOTS] = { { .running = LS_DFS_COUNT }, { .running = LS_DFS_COUNT } };

static void lock(void) { lock_init(); xSemaphoreTake(s_lock, portMAX_DELAY); }
static void unlock(void) { xSemaphoreGive(s_lock); }

static bool slot_ok(int k) { return k >= 0 && k < LS_DFS_SLOTS; }

static void publish_at(int k, int ch, uint64_t hz, float level, const char *unit, uint8_t flags, int64_t now)
{
    lock();
    slot_t *sl = &s.slot[k];
    sl->level = level; sl->unit = unit; sl->level_us = now; sl->updates++;
    sl->measured_hz=hz;
    ls_dfs_reading_t *r = &s.q[(s.qhead + s.qn) % QUEUE];
    if (s.qn == QUEUE) s.qhead = (s.qhead + 1) % QUEUE;     /* the oldest goes */
    else s.qn++;
    *r = (ls_dfs_reading_t){ .us = now, .freq_hz = hz<=UINT32_MAX?(uint32_t)hz:0, .centre_hz=hz, .level = level, .slot = (uint8_t)k,
                             .channel = (uint8_t)ch, .flags = flags };
    unlock();
}

static void publish(int k, int ch, uint32_t hz, float level, const char *unit, uint8_t flags)
{
    publish_at(k, ch, hz, level, unit, flags, esp_timer_get_time());
}

/* What BAND has found, for the screen and the console. */
EXT_RAM_BSS_ATTR static ls_dfs_band_status_t s_band_pub;

/* The LS DF beacon's packets. See ls_df_sources.h. */
EXT_RAM_BSS_ATTR static ls_dfs_beacon_t s_beacon;

bool ls_dfs_beacon(ls_dfs_beacon_t *out)
{
    if (!out) return false;
    lock(); *out = s_beacon; unlock();
    return out->heard;
}

static void status(int k, const char *text) { lock(); snprintf(s.slot[k].status, sizeof(s.slot[k].status), "%s", text); unlock(); }

/* The radio behind a source, so the name and whether it is fitted come from
   the one place every app asks (ls_radio_select.h). MESH and BAND are the
   LoRa chip put to a particular use. */
static ls_rsel_radio_t radio_of(ls_dfs_t src)
{
    switch (src) {
    case LS_DFS_MESH: case LS_DFS_LORA: case LS_DFS_BAND: return LS_RSEL_LORA;
    case LS_DFS_RTL:    return LS_RSEL_SDR_RTL;
    case LS_DFS_HACKRF: return LS_RSEL_SDR_HACKRF;
    case LS_DFS_CC1101: return LS_RSEL_CC1101;
    case LS_DFS_NRF24:  return LS_RSEL_NRF24;
    case LS_DFS_WIFI:   return LS_RSEL_WIFI;
    case LS_DFS_BLE:    return LS_RSEL_BLE;
    case LS_DFS_NFC:    return LS_RSEL_NFC;
    case LS_DFS_GPS:    return LS_RSEL_GPS;
    default:            return LS_RSEL_NONE;
    }
}

const char *ls_dfs_name(ls_dfs_t src)
{
    if(src==LS_DFS_DRONE)return "DRONE WATCH";
    if (src == LS_DFS_MESH) return "MESH";
    if (src == LS_DFS_BAND) {
        EXT_RAM_BSS_ATTR static char band[24];
        snprintf(band, sizeof(band), "%s BAND", ls_rsel_name(LS_RSEL_LORA));
        return band;
    }
    const ls_rsel_radio_t r = radio_of(src);
    return r == LS_RSEL_NONE ? "?" : ls_rsel_name(r);
}

const char *ls_dfs_unavailable(ls_dfs_t src)
{
    if(src==LS_DFS_DRONE)return NULL; /* cached feed; owns no radio */
    if (src == LS_DFS_MESH) {
        ls_mesh_stats_t st; ls_mesh_get_stats(&st);
        return st.running ? NULL : "MeshCore is off: open MESH to start it";
    }
    const ls_rsel_radio_t r = radio_of(src);
    if (r == LS_RSEL_NONE) return "Unknown source";
    /* What it cannot do first: plugging in a radio that cannot aim would
       not help. */
    const char *why = ls_rsel_cant(LS_RSEL_FIND, r);
    return why ? why : ls_rsel_absent(r);
}

/* Radios that share hardware: the SX1262 (Mesh runs on it), the USB-A
   port, and the keyboard board's SPI bus. */
static int hardware(ls_dfs_t src)
{
    switch (src) {
    case LS_DFS_MESH: case LS_DFS_LORA: case LS_DFS_BAND: return 0;
    case LS_DFS_RTL: case LS_DFS_HACKRF: return 1;
    case LS_DFS_CC1101: case LS_DFS_NRF24: return 2;
    case LS_DFS_WIFI: return 3;
    case LS_DFS_BLE: return 4;
    default: return -1;
    }
}

const char *ls_dfs_conflict(int slot, ls_dfs_t src)
{
    if (!slot_ok(slot)) return "No such slot";
    lock();
    const slot_t *o = &s.slot[1 - slot];
    const bool clash = o->active && hardware(o->source) >= 0 && hardware(o->source) == hardware(src);
    const ls_dfs_t other = o->source;
    unlock();
    if (!clash) return NULL;
    static const char *const WHY[] = { NULL, "shares the USB-A port with",
                                       "shares the keyboard radio bus with", "is already", "is already" };
    char why[40];
    if (hardware(src) == 0) snprintf(why, sizeof(why), "shares the %s with", ls_rsel_name(LS_RSEL_LORA));
    else snprintf(why, sizeof(why), "%s", WHY[hardware(src)]);
    EXT_RAM_BSS_ATTR static char line[80];
    LS_SNPRINTF(t_ls_df_sources_s_s_the_other, line, sizeof(line), "%s %s the other slot's %s", ls_dfs_name(src), why, ls_dfs_name(other));
    return line;
}

bool ls_dfs_in_range(ls_dfs_t src, uint32_t hz)
{
    switch (src) {
    case LS_DFS_LORA:   return ls_lora_rx_range_ok(ls_lora_caps(), hz, hz);
    case LS_DFS_BAND:   return ls_lora_rx_range_ok(ls_lora_caps(), hz, hz);
    case LS_DFS_RTL:    return hz >= 24000000u + SDR_OFFSET && hz <= 1766000000u;
    case LS_DFS_HACKRF: return hz >= 1000000u + SDR_OFFSET && hz <= UINT32_MAX;
    case LS_DFS_CC1101: return (hz >= 300000000u && hz <= 348000000u) || (hz >= 387000000u && hz <= 464000000u) ||
                               (hz >= 779000000u && hz <= 928000000u);
    case LS_DFS_NRF24:  return hz >= 2400000000u && hz < 2400000000u + LS_MIXRF_CHANNELS * 1000000u;
    default: return false;
    }
}

static bool tunable(ls_dfs_t src)
{
    return src == LS_DFS_LORA || src == LS_DFS_BAND || src == LS_DFS_RTL || src == LS_DFS_HACKRF || src == LS_DFS_CC1101 || src == LS_DFS_NRF24;
}

/* Wi-Fi and Bluetooth observation is one switch on the co-processor: on
   while either slot wants it. */
static void wireless_refresh(void)
{
    lock();
    bool want = false, ble = false;
    for (int k = 0; k < LS_DFS_SLOTS; k++) {
        ble |= s.slot[k].active && s.slot[k].source == LS_DFS_BLE;
        want |= s.slot[k].active && (s.slot[k].source == LS_DFS_WIFI || s.slot[k].source == LS_DFS_BLE);
    }
    unlock();
    ls_wireless_observe(want);
    ls_wireless_find_ble(ble);
}

/* ------------------------------------------------------------ selection -- */

static void sdr_close(void)
{
    if (s_session) {
        if (s_streaming) ls_radio_iq_stop(s_session);
        ls_radio_release(s_session);
    }
    s_session = NULL; s_streaming = false;
}

bool ls_dfs_select_slot(int k, ls_dfs_t src, uint32_t freq_hz)
{
    if (!slot_ok(k) || src < 0 || src >= LS_DFS_COUNT || ls_dfs_unavailable(src) || ls_dfs_conflict(k, src)) return false;
    lock();
    slot_t *sl = &s.slot[k];
    const bool changed = !sl->active || sl->source != src;
    sl->active = true; sl->source = src; sl->retune = true;
    if (freq_hz && (!tunable(src) || ls_dfs_in_range(src, freq_hz))) { sl->freq[0] = freq_hz; if (changed || !sl->nch) sl->nch = 1; }
    if (!sl->nch) sl->nch = 1;
    if (!sl->dwell_ms) sl->dwell_ms = 400;
    /* A list tuned for another radio may not fit this one. */
    if (changed && tunable(src)) {
        int n = 0;
        for (int i = 0; i < sl->nch; i++) if (ls_dfs_in_range(src, sl->freq[i])) sl->freq[n++] = sl->freq[i];
        if (!n) {
            static const uint32_t TRY[] = { 915000000u, 433920000u, 462562500u, 2440000000u };
            for (unsigned i = 0; i < sizeof(TRY) / sizeof(TRY[0]) && !n; i++)
                if (ls_dfs_in_range(src, TRY[i])) { sl->freq[0] = TRY[i]; n = 1; }
        }
        sl->nch = n ? n : 1;
    }
    if (changed) { sl->address_target = false; sl->target = -1; sl->target_key[0] = sl->target_name[0] = 0; sl->level_us = 0; sl->status[0] = 0; sl->cur = 0; }
    unlock();
    wireless_refresh();
    return true;
}

bool ls_dfs_select(ls_dfs_t src, uint32_t freq_hz) { return ls_dfs_select_slot(0, src, freq_hz); }

bool ls_dfs_drone_target(int k,uint64_t id)
{
    ls_drone_watch_entry_t e;
#ifndef ESP_PLATFORM
    if(!ls_drone_watch_read)return false;
#endif
    if(!slot_ok(k) || !ls_drone_watch_read(id,&e) || e.link_rate_hz || !ls_dfs_select_slot(k,LS_DFS_DRONE,0))return false;
    lock();s.slot[k].drone_id=id;
    snprintf(s.slot[k].target_name,sizeof(s.slot[k].target_name),"Drone link %.3f MHz",e.centre_hz/1e6);
    unlock();return true;
}

int ls_dfs_set_channels(int k, const uint32_t *hz, int n, uint32_t dwell_ms)
{
    if (!slot_ok(k) || !hz || n < 1) return 0;
    lock();
    slot_t *sl = &s.slot[k];
    int kept = 0;
    for (int i = 0; i < n && kept < LS_DFS_CHANNELS; i++)
        if (!sl->active || !tunable(sl->source) || ls_dfs_in_range(sl->source, hz[i])) sl->freq[kept++] = hz[i];
    if (kept) {
        sl->nch = kept; sl->cur = 0; sl->retune = true;
        sl->dwell_ms = dwell_ms < DWELL_MIN_MS ? DWELL_MIN_MS : dwell_ms;
    }
    unlock();
    return kept;
}

bool ls_dfs_tune(uint32_t freq_hz) { return freq_hz && ls_dfs_set_channels(0, &freq_hz, 1, s.slot[0].dwell_ms) == 1; }

void ls_dfs_set_owner(int k, const char *owner)
{
    if (!slot_ok(k)) return;
    lock();
    if (strcmp(s.slot[k].owner, owner ? owner : "")) {
        snprintf(s.slot[k].owner, sizeof(s.slot[k].owner), "%s", owner ? owner : "");
        s.slot[k].retune = true;     /* an open SDR session is retaken under the new name */
    }
    unlock();
}

bool ls_dfs_owned_by(const char *prefix)
{
    bool yes = false;
    lock();
    for (int k = 0; k < LS_DFS_SLOTS; k++)
        yes |= s.slot[k].active && !strncmp(s.slot[k].owner, prefix, strlen(prefix));
    unlock();
    return yes;
}

void ls_dfs_suspend_owner(const char *owner)
{
    lock();
    for (int k = 0; k < LS_DFS_SLOTS; k++) {
        slot_t *slot = &s.slot[k];
        if (!slot->active || strcmp(slot->owner, owner)) continue;
        if (!s_suspended[k].active) s_suspended[k] = *slot;
        slot->active = false;
        slot->retune = true;
    }
    unlock();
    wireless_refresh();
}

void ls_dfs_restore_owner(bool resume)
{
    lock();
    for (int k = 0; k < LS_DFS_SLOTS; k++) {
        if (resume && s_suspended[k].active && !s.slot[k].active) {
            s.slot[k] = s_suspended[k];
            s.slot[k].retune = true;
        }
        s_suspended[k].active = false;
    }
    unlock();
    wireless_refresh();
}

void ls_dfs_stop_slot(int k)
{
    if (!slot_ok(k)) return;
    lock(); s.slot[k].active = false; s.slot[k].retune = true; unlock();
    wireless_refresh();
}

void ls_dfs_stop(void) { ls_dfs_stop_slot(0); }

bool ls_dfs_any_active(void)
{
    bool any = false;
    lock();
    for (int k = 0; k < LS_DFS_SLOTS; k++) any |= s.slot[k].active;
    unlock();
    return any;
}

void ls_dfs_poll_slot(int k, ls_dfs_status_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    if (!slot_ok(k)) { out->source = LS_DFS_COUNT; return; }
    lock();
    const slot_t *sl = &s.slot[k];
    out->source = sl->source; out->active = sl->active;
    out->fresh = sl->level_us && esp_timer_get_time() - sl->level_us < FRESH_US;
    out->level = sl->level; out->unit = sl->unit ? sl->unit : "";
    out->freq_hz = sl->freq[0]; out->updates = sl->updates;
    out->centre_hz=sl->measured_hz;
    out->channels = sl->nch ? sl->nch : 1; out->channel = sl->cur;
    memcpy(out->freqs, sl->freq, sizeof(out->freqs));
    /* BAND's channels are the emitters it has found, not a list. */
    if (sl->source == LS_DFS_BAND) {
        out->channels = LS_DFS_CHANNELS;
        for (int i = 0; i < LS_DFS_CHANNELS; i++) out->freqs[i] = s_band_pub.track[i].live ? s_band_pub.track[i].hz : 0;
    }
    snprintf(out->target, sizeof(out->target), "%s", sl->target_name[0] ? sl->target_name : "everything heard");
    snprintf(out->status, sizeof(out->status), "%s", sl->status);
    const ls_dfs_t src = sl->source;
    unlock();
    out->tunable = tunable(src);
    out->targets = src == LS_DFS_MESH || src == LS_DFS_WIFI || src == LS_DFS_BLE;
    if (!out->tunable) out->channels = 1;
}

bool ls_dfs_band_status(ls_dfs_band_status_t *out)
{
    if (!out) return false;
    lock();
    const bool on = (s.slot[0].active && s.slot[0].source == LS_DFS_BAND) || (s.slot[1].active && s.slot[1].source == LS_DFS_BAND);
    *out = s_band_pub;
    unlock();
    return on;
}

void ls_dfs_poll(ls_dfs_status_t *out) { ls_dfs_poll_slot(0, out); }

int ls_dfs_take(ls_dfs_reading_t *out, int max)
{
    if (!out || max < 1) return 0;
    lock();
    int n = 0;
    while (s.qn && n < max) { out[n++] = s.q[s.qhead]; s.qhead = (s.qhead + 1) % QUEUE; s.qn--; }
    unlock();
    return n;
}

/* --------------------------------------------------------------- targets -- */

EXT_RAM_BSS_ATTR static ls_ble_heard_t s_ble[LS_BLE_HEARD_MAX];
EXT_RAM_BSS_ATTR static ls_wireless_snapshot_t s_wsnap;

int ls_dfs_target_count(void)
{
    lock(); const ls_dfs_t src = s.slot[0].source; unlock();
    if (src == LS_DFS_BLE) return ls_ble_heard_list(s_ble, LS_BLE_HEARD_MAX, esp_timer_get_time(), 30000000);
    if (src == LS_DFS_WIFI) { ls_wireless_get(&s_wsnap); return s_wsnap.ap_count; }
    if (src == LS_DFS_MESH) { int n = 0; ls_mesh_peer_t p; while (n < 32 && ls_mesh_peer_at(n, &p)) n++; return n; }
    return 0;
}

static void addr_text(const uint8_t a[6], char *out, size_t cap)
{
    LS_SNPRINTF(t_ls_df_sources_02x_02x_02x_02x, out, cap, "%02X:%02X:%02X:%02X:%02X:%02X", a[5], a[4], a[3], a[2], a[1], a[0]);
}

bool ls_dfs_target_label(int i, char *label, size_t lcap, char *detail, size_t dcap)
{
    lock(); const ls_dfs_t src = s.slot[0].source; unlock();
    if (src == LS_DFS_BLE && i >= 0 && i < LS_BLE_HEARD_MAX) {
        char a[20]; addr_text(s_ble[i].addr, a, sizeof(a));
        /* no name in this advert: the one it gave before, else who made it
           (ls_ble_names: cache reads; the address turned to shown order) */
        const ls_ble_heard_t *h = &s_ble[i];
        uint8_t be[6];
        for (int k = 0; k < 6; k++) be[k] = h->addr[5 - k];
        char nm[LS_BLE_NAMES_LEN] = "";
        const int got = h->name[0] ? LS_BLE_LABEL_NONE
                      : ls_ble_names_label(be, h->addr_type, (h->ad_have & 1) ? h->company : -1,
                                           (h->ad_have & 2) ? h->uuid16 : -1, nm, sizeof(nm));
        if (h->name[0]) snprintf(label, lcap, "%s", h->name);
        else if (got == LS_BLE_LABEL_NAME) snprintf(label, lcap, "%s", nm);
        else if (got == LS_BLE_LABEL_GUESS) snprintf(label, lcap, "%s %s", nm, a + 9);   /* "Apple, Inc. DD:EE:FF": two tell apart */
        else snprintf(label, lcap, "%s", a);
        snprintf(detail, dcap, "%s  %d dBm", a, h->rssi);
        return true;
    }
    if (src == LS_DFS_WIFI && i >= 0 && i < s_wsnap.ap_count) {
        snprintf(label, lcap, "%s", s_wsnap.aps[i].ssid[0] ? s_wsnap.aps[i].ssid : "(hidden)");
        snprintf(detail, dcap, "ch %d  %d dBm", s_wsnap.aps[i].channel, s_wsnap.aps[i].rssi);
        return true;
    }
    if (src == LS_DFS_MESH) {
        ls_mesh_peer_t p;
        if (!ls_mesh_peer_at(i, &p)) return false;
        snprintf(label, lcap, "%s", p.name[0] ? p.name : p.id);
        snprintf(detail, dcap, "%.8s  %.0f dBm%s", p.id, p.rssi, p.has_loc ? "  has position" : "");
        return true;
    }
    return false;
}

bool ls_dfs_target_address(const uint8_t mac[6],const char *label) {
    if(!mac) return false;
    lock();slot_t *sl=&s.slot[0];
    if(sl->source!=LS_DFS_BLE && sl->source!=LS_DFS_WIFI) {unlock();return false;}
    sl->address_target=true;
    sl->target=0;memset(sl->target_key,0,sizeof(sl->target_key));memcpy(sl->target_key,mac,6);
    snprintf(sl->target_name,sizeof(sl->target_name),"%s",label?label:"SWEEP target");sl->level_us=0;unlock();return true;
}

bool ls_dfs_target_pick(int i)
{
    char label[40] = "", detail[48];
    lock(); const ls_dfs_t src = s.slot[0].source; unlock();
    char key[40] = "";
    if (i >= 0) {
        if (!ls_dfs_target_label(i, label, sizeof(label), detail, sizeof(detail))) return false;
        if (src == LS_DFS_BLE) memcpy(key, s_ble[i].addr, 6);
        else if (src == LS_DFS_WIFI) snprintf(key, sizeof(key), "%s", s_wsnap.aps[i].ssid);
        else if (src == LS_DFS_MESH) { ls_mesh_peer_t p; if (ls_mesh_peer_at(i, &p)) snprintf(key, sizeof(key), "%s", p.id); }
    }
    lock();
    slot_t *sl = &s.slot[0];
    sl->target = i;sl->address_target=false; memcpy(sl->target_key, key, sizeof(key));
    snprintf(sl->target_name, sizeof(sl->target_name), "%s", label);
    sl->level_us = 0;
    unlock();
    return true;
}

/* ---------------------------------------------------------------- worker -- */

static void set_cur(int k, int cur) { lock(); s.slot[k].cur = cur; unlock(); }

/* The next channel on a dwell: the list goes round. */
static void dwell_next(int k, const slot_t *c, int64_t now)
{
    if (c->nch > 1 && now >= w[k].dwell_until) {
        w[k].cur = (w[k].cur + 1) % c->nch;
        set_cur(k, w[k].cur);
    }
}

static void step_mesh(int k, const char *key, bool targeted)
{
    if (targeted) {
        ls_mesh_peer_t p;
        for (int r = 0; r < 32 && ls_mesh_peer_at(r, &p); r++)
            if (!strcmp(p.id, key)) {
                /* A peer's level changes only when it is heard again. */
                if (p.adverts != w[k].heard) { w[k].heard = p.adverts; publish(k, 0, 0, p.rssi, "dBm", 0); }
                return;
            }
        return;
    }
    ls_mesh_stats_t st; ls_mesh_get_stats(&st);
    if (st.rx_packets != w[k].heard) { w[k].heard = st.rx_packets; publish(k, 0, 0, st.last_rssi, "dBm", 0); }
}

static void step_lora(int k, const slot_t *c, bool retune)
{
    EXT_RAM_BSS_ATTR static ls_field_state_t f;
    const int64_t now = esp_timer_get_time();
    if (retune) {
        ls_field_mode(LS_LAB_PACKETS);
        ls_field_direct(true);
        w[k].tuned_hz = 0;
        status(k, LS_TEXT(t_ls_df_sources_taking_the_lora_radio, "Taking the LoRa radio from Mesh"));
    }
    const uint32_t want = c->freq[w[k].cur];
    if (w[k].tuned_hz != want) {
        ls_field_snapshot(&f);
        ls_lora_cfg_t cfg = f.config;
        if (want) cfg.freq_hz = want;
        ls_field_configure(&cfg);
        w[k].tuned_hz = want;
        w[k].field_seq = f.sequence;
        w[k].settle = 1;
        w[k].dwell_until = now + (int64_t)c->dwell_ms * 1000;
    }
    ls_field_snapshot(&f);
    if (!f.direct || f.config.freq_hz != want) return;       /* not applied yet */
    /* A packet from the LS DF beacon is filed at its own RSSI and the time
       it was received. A packet's level is measured over the whole packet
       and only when the beacon is on the air, so there are no gaps to
       read as nulls and nothing else on the channel is counted. While its
       packets keep arriving, carrier readings are not filed at all. */
    if (f.detection_count && f.detections[0].observed_us != w[k].det_us) {
        const ls_field_detection_t *d = &f.detections[0];
        w[k].det_us = d->observed_us;
        ls_dfs_beacon_t b = { 0 };
        if (d->frequency == want && isfinite(d->rssi) && ls_dfs_beacon_parse(f.packet, f.packet_len, &b)) {
            b.heard = true; b.us = d->observed_us; b.rssi = d->rssi; b.freq_hz = want;
            lock(); b.packets = s_beacon.packets + 1; s_beacon = b; unlock();
            w[k].beacon_us = d->observed_us;
            /* Heard at the packet's end; its middle is half an airtime back. */
            const int64_t mid = d->observed_us - (int64_t)ls_lora_airtime_ms(LS_DFS_BEACON_LEN) * 500;
            publish_at(k, w[k].cur, want, d->rssi, "dBm", 0, mid);
            status(k, b.fix ? "LS DF beacon packets, with its GPS position" : "LS DF beacon packets, beacon has no GPS fix");
        }
    }
    const bool beacon = w[k].beacon_us && now - w[k].beacon_us < 1500000;
    if (f.sequence != w[k].field_seq) {
        w[k].field_seq = f.sequence;
        const float v = f.trace[LS_FIELD_BINS - 1];
        if (w[k].settle > 0) w[k].settle--;
        else if (!beacon && isfinite(v) && v > -139) {
            publish(k, w[k].cur, want, v, "dBm", 0);
            status(k, c->nch > 1 ? "Carrier level, channel by channel" : "Carrier level at the tuned frequency");
        }
    }
    dwell_next(k, c, now);
}

static const char *borrowed_value(float *level, uint32_t *freq)
{
    /* The SDR is a radio app's: follow that app's own channel level. */
    static const char *const APPS[][3] = { { "p25.level", "p25.freq", "P25" }, { "fm.level", "fm.freq", "FM" } };
    for (unsigned i = 0; i < 2; i++) {
        ls_val_t v, f;
        if (ls_value_read(APPS[i][0], &v, NULL) && v.kind == LS_VAL_FLOAT && v.f != 0 &&
            ls_value_read(APPS[i][1], &f, NULL) && f.kind == LS_VAL_FLOAT && f.f > 0) {
            *level = v.f > 0 && v.f <= 1 ? 20.0f * log10f(v.f) : v.f;
            *freq = (uint32_t)(f.f * 1e6f);
            return APPS[i][2];
        }
    }
    return NULL;
}

/* How far from the centre one capture measures a channel well. */
static int64_t sdr_reach(bool hackrf) { return hackrf ? 800000 : 400000; }

static bool sdr_covers(uint64_t centre, uint32_t hz, bool hackrf)
{
    const int64_t off = (int64_t)hz - (int64_t)centre;
    const int64_t a = off < 0 ? -off : off;
    return a >= SDR_DC && a <= sdr_reach(hackrf);
}

static void step_sdr(int k, const slot_t *c, bool hackrf, bool retune)
{
    if (retune || hackrf != s_hackrf) sdr_close();
    if (hackrf != s_hackrf) s_sdr_gain = 0;        /* the other radio's scale */
    s_hackrf = hackrf;
    const uint32_t rate = hackrf ? 2000000 : 1024000;
    const uint32_t first = c->freq[w[k].cur];
    if (!first) { status(k, LS_TEXT(t_ls_df_sources_set_a_frequency_to, "Set a frequency to measure")); return; }
    if (!s_session) {
        const uint64_t centre = first - SDR_OFFSET;
        ls_radio_requirements_t req = { .required_caps = LS_RADIO_RX_IQ_U8,
            .min_hz = centre, .max_hz = centre, .sample_rate_hz = rate,
            .iq_format = LS_RADIO_IQ_FORMAT_U8_INTERLEAVED,
            .preferred_endpoint_id = hackrf ? LS_RADIO_ENDPOINT_HACKRF_USB : LS_RADIO_ENDPOINT_RTL_USB };
        /* In the name of whoever started the slot: one shared "compass-df"
           made RADIOS and every busy message say COMPASS while RF SURVEY or
           FOX HUNT had the SDR, and RADIOS' STOP could not stop it. */
        const ls_radio_err_t err = ls_radio_acquire(c->owner[0] ? c->owner : "compass-find", &req, &s_session);
        if (err != LS_RADIO_OK) {
            s_session = NULL;
            float level; uint32_t f;
            const char *app = borrowed_value(&level, &f);
            if (app && f == first) {
                publish(k, w[k].cur, f, level, "dB", 0);
                char line[96]; LS_SNPRINTF(t_ls_df_sources_s_has_the_sdr, line, sizeof(line), "%s has the SDR: following its level at %.4f MHz", app, f / 1e6);
                status(k, line);
            } else {
                /* Say who has it, as RADIOS does: "close the app using it"
                   left the user to guess, and the holder is often FM's
                   background receive, not an open screen. */
                char line[96], app[24];
                if (ls_radios_holder && ls_radios_holder(hackrf ? LS_RADIO_ENDPOINT_HACKRF_USB : LS_RADIO_ENDPOINT_RTL_USB, app, sizeof(app)))
                    snprintf(line, sizeof(line), "%s has the SDR", app);
                else LS_SNPRINTF(t_ls_df_sources_sdr_busy_s_close, line, sizeof(line), "SDR busy (%s); close the app using it", ls_radio_err_name(err));
                status(k, line);
            }
            return;
        }
        find_applied = __atomic_load_n(&find_step[hackrf],__ATOMIC_ACQUIRE);
        if (!s_sdr_gain) s_sdr_gain = hackrf ? 400 : 297;
        ls_radio_iq_config_t cfg = { .center_hz = centre, .sample_rate_hz = rate, .bandwidth_hz = rate,
            .gain_mode = LS_RADIO_GAIN_MANUAL, .gain_tenths_db = find_applied ? find_applied : s_sdr_gain }, actual;
        if (ls_radio_iq_configure(s_session, &cfg, &actual) != LS_RADIO_OK || ls_radio_iq_start(s_session) != LS_RADIO_OK) {
            status(k, LS_TEXT(t_ls_df_sources_the_sdr_would_not, "The SDR would not tune there")); sdr_close(); return;
        }
        s_streaming = true; s_sdr_centre = centre;
        s_sdr_gain = actual.gain_tenths_db;
        s_sdr_gain_us = esp_timer_get_time();
        s_sdr_flush = 2;                   /* the tuner settles after a start */
        w[k].dwell_until = esp_timer_get_time() + (int64_t)c->dwell_ms * 1000;
        if (!s_iq) s_iq = ls_mem_plain(heap_caps_malloc(2 * SDR_PAIRS, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        status(k, LS_TEXT(t_ls_df_sources_measuring_the_channel, "Measuring the channel"));
    }
    const int manual = __atomic_load_n(&find_step[hackrf],__ATOMIC_ACQUIRE);
    if (manual && manual != find_applied) {
        int applied;
        if (ls_radio_iq_set_gain(s_session,LS_RADIO_GAIN_MANUAL,manual,&applied)==LS_RADIO_OK) {
            s_sdr_gain = applied;
            find_applied = manual;
            s_sdr_flush = 1;
        }
    } else if (!manual) find_applied = 0;
    if (!s_iq) { status(k, LS_TEXT(t_ls_df_sources_no_memory_for_samples, "No memory for samples")); return; }
    size_t got = 0, n = 0;
    while (got < 2 * SDR_PAIRS) {
        if (ls_radio_iq_read(s_session, s_iq + got, 2 * SDR_PAIRS - got, 100, &n) != LS_RADIO_OK || !n) break;
        got += n;
    }
    if (got < 2 * SDR_PAIRS) { status(k, LS_TEXT(t_ls_df_sources_the_sdr_stopped_delivering, "The SDR stopped delivering samples")); sdr_close(); return; }
    /* Samples queued before a change belong to the old centre or gain. */
    if (s_sdr_flush > 0) { s_sdr_flush--; return; }
    /* A rail-to-rail sample says the front end is overloaded, and near
       the transmitter that flattens the very peak being looked for. */
    int rail = 0;
    for (int i = 0; i < 2 * SDR_PAIRS; i += 8) rail += s_iq[i] == 0 || s_iq[i] == 255;
    const bool overload = rail > SDR_PAIRS / 32;
    /* Every channel this capture reaches, from the one capture, with the
       gain taken off. */
    int measured = 0;
    float hottest = -200.0f;
    const float gain_db = s_sdr_gain / 10.0f;
    for (int i = 0; i < c->nch; i++) {
        if (!sdr_covers(s_sdr_centre, c->freq[i], hackrf)) continue;
        const int32_t off = (int32_t)((int64_t)c->freq[i] - (int64_t)s_sdr_centre);
        const float dbfs = ls_df_iq_band_db(s_iq, SDR_PAIRS, rate, off, SDR_BAND);
        if (dbfs > hottest) hottest = dbfs;
        publish(k, i, c->freq[i], dbfs - gain_db, "dB", overload ? LS_DFS_READ_OVERLOAD : 0);
        measured++;
    }
    const int64_t now = esp_timer_get_time();
    if (overload || hottest > SDR_COLD_DBFS) s_sdr_warm_us = now;
    /* Down at once when hot, up only after a quiet spell, so it does not
       hunt; the capture after a step is dropped. */
    const int max_gain = hackrf ? 620 : 496;
    int want = s_sdr_gain;
    if ((overload || hottest > SDR_HOT_DBFS) && s_sdr_gain > 0) want = s_sdr_gain - SDR_GAIN_STEP;
    else if (now - s_sdr_warm_us > SDR_UP_US && s_sdr_gain < max_gain && now - s_sdr_gain_us > SDR_UP_US) want = s_sdr_gain + SDR_GAIN_STEP;
    if (want < 0) want = 0;
    if (want > max_gain) want = max_gain;
    if (!manual && want != s_sdr_gain) {
        int got = want;
        if (ls_radio_iq_set_gain(s_session, LS_RADIO_GAIN_MANUAL, want, &got) == LS_RADIO_OK) {
            s_sdr_gain = got; s_sdr_flush = 1;
        }
        s_sdr_gain_us = now;
    }
    char line[96];
    if (overload && s_sdr_gain == 0) LS_SNPUTS(t_ls_df_sources_overloaded_at_0_db, line, sizeof(line), "OVERLOADED at 0 dB gain: step away or use a smaller antenna");
    else if (c->nch > 1) LS_SNPRINTF(t_ls_df_sources_d_of_d_channels, line, sizeof(line), "%d of %d channels per capture, gain %.1f dB", measured, c->nch, s_sdr_gain / 10.0);
    else LS_SNPRINTF(t_ls_df_sources_channel_level_25_khz, line, sizeof(line), "Channel level, 25 kHz wide, gain %.1f dB", s_sdr_gain / 10.0);
    status(k, line);
    /* The rest of the list needs another centre: go there after a dwell. */
    if (measured < c->nch && now >= w[k].dwell_until) {
        int next = w[k].cur;
        for (int step = 1; step <= c->nch; step++) {
            const int j = (w[k].cur + step) % c->nch;
            if (!sdr_covers(s_sdr_centre, c->freq[j], hackrf)) { next = j; break; }
        }
        uint64_t actual = 0;
        const uint64_t centre = c->freq[next] - SDR_OFFSET;
        if (ls_radio_iq_retune(s_session, centre, true, &actual) == LS_RADIO_OK) {
            s_sdr_centre = actual ? actual : centre;
            s_sdr_flush = 2;
            w[k].cur = next; set_cur(k, next);
        }
        w[k].dwell_until = now + (int64_t)c->dwell_ms * 1000;
    }
}

static void step_mixrf(int k, const slot_t *c, bool nrf, bool retune)
{
    EXT_RAM_BSS_ATTR static ls_mixrf_status_t m;
    const int64_t now = esp_timer_get_time();
    if (retune) {
        ls_mixrf_start();
        w[k].tuned_hz = 0; w[k].heard = 0;
    }
    if (nrf) {
        if(!ls_mixrf_scan_owned(k?LS_MIXRF_OWNER_FIND_2:LS_MIXRF_OWNER_FIND,true)) {
            ls_mixrf_snapshot(&m);
            char why[80];snprintf(why,sizeof(why),"nRF24 in use by %s",ls_mixrf_owner_name(m.scan_owner));
            status(k,m.scan_owner!=LS_MIXRF_OWNER_NONE?why:"nRF24 unavailable");return;
        }
        ls_mixrf_snapshot(&m);
        if (!ls_mixrf_survey_fresh(&m,w[k].heard)) return;
        w[k].heard = m.sweeps;
        /* One sweep hears every channel. */
        for (int i = 0; i < c->nch; i++) {
            const uint32_t hz = c->freq[i];
            int ch = hz >= 2400000000u ? (int)((hz - 2400000000u) / 1000000u) : 0;
            if (ch < 0 || ch >= LS_MIXRF_CHANNELS) ch = 0;
            publish(k, i, hz, m.occupancy[ch] * (100.0f / 255.0f), "%", 0);
        }
        return;
    }
    const uint32_t want = c->freq[w[k].cur];
    ls_mixrf_snapshot(&m);
    if (w[k].tuned_hz != want || m.cc_owner!=(k?LS_MIXRF_OWNER_FIND_2:LS_MIXRF_OWNER_FIND)) {
        if(!ls_mixrf_receive_owned(k?LS_MIXRF_OWNER_FIND_2:LS_MIXRF_OWNER_FIND,true,want)) {
            ls_mixrf_snapshot(&m);status(k,ls_mixrf_cc_refusal(&m));return;
        }
        w[k].tuned_hz = want; w[k].settle = 1;
        w[k].dwell_until = now + (int64_t)c->dwell_ms * 1000;
    }
    ls_mixrf_snapshot(&m);
    if (m.frequency != want || m.samples == w[k].heard) { dwell_next(k, c, now); return; }
    w[k].heard = m.samples;
    if (w[k].settle > 0) w[k].settle--;
    else publish(k, w[k].cur, want, m.rssi, "dBm", 0);
    dwell_next(k, c, now);
}

static void step_wifi(int k, const char *ssid, bool targeted)
{
    ls_wireless_get(&s_wsnap);
    if (!targeted) {
        if (s_wsnap.wifi_connected && s_wsnap.wifi_signal && s_wsnap.now_ms != w[k].wifi_ms) {
            w[k].wifi_ms = s_wsnap.now_ms; publish(k, 0, 0, (float)s_wsnap.wifi_rssi, "dBm", 0);
            status(k, LS_TEXT(t_ls_df_sources_the_network_this_board, "The network this board is joined to"));
        } else if (!s_wsnap.wifi_connected) status(k, LS_TEXT(t_ls_df_sources_pick_a_network_not, "Pick a network: not joined to one"));
        return;
    }
    const int64_t now = esp_timer_get_time();
    if (!s_wsnap.busy && now - s_wifi_scan_us > WIFI_SCAN_US) {
        s_wifi_scan_us = now; ls_wireless_request(LS_WIRELESS_SCAN, NULL, NULL);
    }
    if (s_wsnap.scan_revision == w[k].wifi_rev) return;
    w[k].wifi_rev = s_wsnap.scan_revision;
    for (int i = 0; i < s_wsnap.ap_count; i++)
        if (!strcmp(s_wsnap.aps[i].ssid, ssid)) {
            publish(k, 0, 0, (float)s_wsnap.aps[i].rssi, "dBm", 0);
            status(k, LS_TEXT(t_ls_df_sources_one_level_per_scan, "One level per scan, about every 3 s: turn slowly"));
            return;
        }
    status(k, LS_TEXT(t_ls_df_sources_network_not_in_the, "Network not in the last scan"));
}

static void step_wifi_address(int k,const uint8_t address[6]) {
    static EXT_RAM_BSS_ATTR ls_wifi_scan_ap_t aps[64];
    const int64_t now=esp_timer_get_time();
    ls_wireless_get(&s_wsnap);
    if(now-s_wifi_scan_us>WIFI_SCAN_US) {
        if(s_wsnap.busy) status(k,LS_TEXT(t_ls_df_sources_wi_fi_busy_waiting, "Wi-Fi busy / waiting to scan"));
        else {
            s_wifi_scan_us=now;
            status(k,ls_wireless_request(LS_WIRELESS_SCAN,NULL,NULL)?"Wi-Fi scan requested / turn slowly":"Wi-Fi scan unavailable / retrying");
        }
    }
    int64_t seen=0;int n=ls_wifi_scan_cached(aps,64,&seen);
    if(n<0) {status(k,LS_TEXT(t_ls_df_sources_wi_fi_cache_busy, "Wi-Fi cache busy / waiting"));return;}
    if(seen==w[k].wifi_address_us || now-seen>5000000) return;
    w[k].wifi_address_us=seen;
    for(int i=0;i<n;i++) if(!memcmp(aps[i].bssid,address,6)) {
        publish_at(k,0,0,aps[i].rssi,"dBm",0,seen);status(k,LS_TEXT(t_ls_df_sources_sweep_bssid_one_level, "SWEEP BSSID: one level per scan"));return;
    }
    status(k,LS_TEXT(t_ls_df_sources_sweep_address_not_in, "SWEEP address not in last scan"));
}

static void step_ble(int k, const uint8_t *addr, bool targeted)
{
    ls_wireless_get(&s_wsnap);
    if (!targeted) {
        if (s_wsnap.bt_ready && s_wsnap.bt_signal && s_wsnap.now_ms != w[k].wifi_ms) {
            w[k].wifi_ms = s_wsnap.now_ms; publish(k, 0, 0, (float)s_wsnap.bt_rssi, "dBm", 0);
            status(k, LS_TEXT(t_ls_df_sources_the_connected_bluetooth_peer, "The connected Bluetooth peer"));
        } else status(k, LS_TEXT(t_ls_df_sources_pick_a_device_heard, "Pick a device heard advertising"));
        return;
    }
    ls_ble_heard_t d;
    if (ls_ble_heard_find(addr, &d) && d.adverts != w[k].heard && esp_timer_get_time() - d.last_us < FRESH_US) {
        w[k].heard = d.adverts;
        publish(k, 0, 0, (float)d.rssi, "dBm", 0);
        status(k, LS_TEXT(t_ls_df_sources_one_level_per_advert, "One level per advert heard"));
    }
}

/* Give back whatever a slot's last source held. */
/* The band a BAND slot sweeps: from the lowest channel to the highest, or
   4 MHz either side of a single one. */
static void band_edges(const slot_t *c, uint32_t *lo, uint32_t *hi)
{
    uint32_t a = c->freq[0], b = c->freq[0];
    for (int i = 1; i < c->nch; i++) { if (c->freq[i] < a) a = c->freq[i]; if (c->freq[i] > b) b = c->freq[i]; }
    if (b - a < 1000000u) { a = c->freq[0] > 154000000u ? c->freq[0] - 4000000u : 150000000u; b = a + 8000000u; }
    if (b > 960000000u) { b = 960000000u; if (a > b - 1000000u) a = b - 1000000u; }
    *lo = a; *hi = b;
}

static void step_band(int k, const slot_t *c, bool retune)
{
    EXT_RAM_BSS_ATTR static ls_field_state_t f;
    EXT_RAM_BSS_ATTR static ls_dfb_t band;
    uint32_t lo, hi;
    band_edges(c, &lo, &hi);
    if (retune || band.lo_hz != lo || band.hi_hz != hi) {
        ls_field_mode(LS_LAB_SPECTRUM);
        ls_field_direct(true);
        ls_field_spectrum_span(lo, hi);
        ls_dfb_reset(&band, lo, hi);
        w[k].heard = 0;
        char line[96];
        LS_SNPRINTF(t_ls_df_sources_learning_3f_3f_mhz, line, sizeof(line), "Learning %.3f-%.3f MHz: what is always there", lo / 1e6, hi / 1e6);
        status(k, line);
        lock(); memset(&s_band_pub, 0, sizeof(s_band_pub)); s_band_pub.lo_hz = lo; s_band_pub.hi_hz = hi; unlock();
    }
    ls_field_snapshot(&f);
    if (!f.direct || f.mode != LS_LAB_SPECTRUM || !f.spectrum_sweeps || f.spectrum_sweeps == w[k].heard) return;
    w[k].heard = f.spectrum_sweeps;
    ls_dfb_read_t r[LS_DFB_TRACKS];
    const int n = ls_dfb_pass(&band, f.spectrum, f.spectrum_us, r, LS_DFB_TRACKS);
    for (int i = 0; i < n; i++) publish_at(k, r[i].track, r[i].hz, r[i].level, "dBm", 0, f.spectrum_us);
    int live = 0;
    lock();
    s_band_pub.passes = band.passes; s_band_pub.opened = band.opened; s_band_pub.floor = band.floor;
    for (int t = 0; t < LS_DFB_TRACKS && t < 8; t++) {
        const ls_dfb_track_t *tr = &band.track[t];
        s_band_pub.track[t].live = tr->live; s_band_pub.track[t].hz = tr->hz; s_band_pub.track[t].level = tr->level;
        s_band_pub.track[t].peak = tr->peak; s_band_pub.track[t].over = tr->over;
        s_band_pub.track[t].passes = tr->passes; s_band_pub.track[t].last_us = tr->last_us;
        live += tr->live;
    }
    unlock();
    char line[96];
    if (band.passes <= LS_DFB_WARM) LS_SNPRINTF(t_ls_df_sources_learning_the_band_pass, line, sizeof(line), "Learning the band: pass %lu of %d", (unsigned long)band.passes, LS_DFB_WARM);
    else LS_SNPRINTF(t_ls_df_sources_d_emitter_s_on, line, sizeof(line), "%d emitter%s on %.3f-%.3f MHz, floor %.0f dBm", live, live == 1 ? "" : "s",
                  lo / 1e6, hi / 1e6, band.floor);
    status(k, line);
}

static void release(int k, ls_dfs_t running, ls_dfs_t next, bool active)
{
    if (running == LS_DFS_BAND && (next != LS_DFS_BAND || !active)) {
        ls_field_spectrum_span(0, 0);
        ls_field_mode(LS_LAB_PACKETS);
        if (next != LS_DFS_LORA || !active) ls_field_direct(false);
    }
    if (running == LS_DFS_RTL || running == LS_DFS_HACKRF) sdr_close();
    if (running == LS_DFS_LORA && (next != LS_DFS_LORA || !active)) ls_field_direct(false);
    if ((running == LS_DFS_CC1101 || running == LS_DFS_NRF24) && (next != running || !active)) {
        ls_mixrf_owner_t owner=k?LS_MIXRF_OWNER_FIND_2:LS_MIXRF_OWNER_FIND;
        if(running==LS_DFS_CC1101)ls_mixrf_receive_owned(owner,false,0);
        else ls_mixrf_scan_owned(owner,false);
    }
}

static void step_drone(int k,uint64_t id)
{
    ls_drone_watch_entry_t e;
#ifndef ESP_PLATFORM
    if(!ls_drone_watch_read)return;
#endif
    int64_t now=esp_timer_get_time();
    if(ls_drone_watch_read(id,&e) && !e.link_rate_hz && e.last_us!=w[k].det_us && now>=e.last_us && now-e.last_us<FRESH_US) {
        w[k].det_us=e.last_us;
        publish_at(k,0,e.centre_hz,e.rssi_dbm,e.calibrated?"dBm":"dB",0,e.last_us);
        status(k,LS_TEXT(t_ls_df_sources_drone_watch_measured_level, "Drone Watch measured level; turn slowly between revisits"));
    } else status(k,LS_TEXT(t_ls_df_sources_waiting_for_this_drone, "Waiting for this Drone Watch entry to be revisited"));
}

void ls_dfs_step(void)
{
    ls_trail(LS_TRAIL_DFS, "step");
    EXT_RAM_BSS_ATTR static slot_t c[LS_DFS_SLOTS];
    for (int k = 0; k < LS_DFS_SLOTS; k++) {
        lock();
        c[k] = s.slot[k];
        s.slot[k].retune = false;
        unlock();
        const bool retune = c[k].retune;
        if (!c[k].active || c[k].source != w[k].running || retune) {
            release(k, w[k].running, c[k].source, c[k].active);
            w[k].running = c[k].active ? c[k].source : LS_DFS_COUNT;
            w[k].heard = w[k].field_seq = w[k].wifi_rev = 0;
            w[k].det_us=0;
            w[k].cur = 0; w[k].tuned_hz = 0; w[k].dwell_until = 0;
            if (c[k].active) set_cur(k, 0);
        }
        if (!c[k].active) continue;
        if (c[k].nch < 1) c[k].nch = 1;
        if (w[k].cur >= c[k].nch) w[k].cur = 0;
        const bool targeted = c[k].target >= 0;
        ls_trail(LS_TRAIL_DFS, ls_dfs_name(c[k].source));
        switch (c[k].source) {
        case LS_DFS_DRONE: step_drone(k,c[k].drone_id); break;
        case LS_DFS_MESH:   step_mesh(k, c[k].target_key, targeted); break;
        case LS_DFS_LORA:   step_lora(k, &c[k], retune); break;
        case LS_DFS_BAND:   step_band(k, &c[k], retune); break;
        case LS_DFS_RTL:    step_sdr(k, &c[k], false, retune); break;
        case LS_DFS_HACKRF: step_sdr(k, &c[k], true, retune); break;
        case LS_DFS_CC1101: step_mixrf(k, &c[k], false, retune); break;
        case LS_DFS_NRF24:  step_mixrf(k, &c[k], true, retune); break;
        case LS_DFS_WIFI:   if(c[k].address_target) step_wifi_address(k,(const uint8_t *)c[k].target_key);else step_wifi(k, c[k].target_key, targeted); break;
        case LS_DFS_BLE:    step_ble(k, (const uint8_t *)c[k].target_key, targeted); break;
        default: break;
        }
    }
}
