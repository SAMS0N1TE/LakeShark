/* Drone RF watch evidence (dwatch.h), from LakeShark's ls_drone_watch.c.
 * The sweeps are sequential, so wide occupancy is only ever POSSIBLE. No
 * payloads, no transmit, no operator fields.
 * ELRS parameters: ExpressLRS tag 3.5.3, src/lib/FHSS/FHSS.cpp and
 * src/src/common.cpp. ISM2G4's 80 centres: 2400.4..2479.4 MHz. */
#include "dwatch.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef ESP_PLATFORM
#include "esp_attr.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
static StaticSemaphore_t lock_memory;
static SemaphoreHandle_t mutex;
static portMUX_TYPE once_mux = portMUX_INITIALIZER_UNLOCKED;
static void lock(void)
{
    if(!mutex) {
        portENTER_CRITICAL(&once_mux);
        if(!mutex) mutex = xSemaphoreCreateMutexStatic(&lock_memory);
        portEXIT_CRITICAL(&once_mux);
    }
    xSemaphoreTake(mutex, portMAX_DELAY);
}
static void unlock(void) { xSemaphoreGive(mutex); }
#define PSRAM EXT_RAM_BSS_ATTR
#elif defined(NAPP_BUILD)
/* a node app (SDK.md): the whole app is in PSRAM already; dw_lock_open
 * comes first, from napp_main */
#include "napp.h"
static void *mutex;
void dw_lock_open(void) { if(!mutex) mutex = napp_mutex_new(); }
void dw_lock_close(void) { napp_mutex_free(mutex); mutex = NULL; }
static void lock(void) { napp_mutex_take(mutex); }
static void unlock(void) { napp_mutex_give(mutex); }
#define PSRAM
#else
#include <pthread.h>
static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
static void lock(void) { pthread_mutex_lock(&mutex); }
static void unlock(void) { pthread_mutex_unlock(&mutex); }
#define PSRAM
#endif

const dw_config_t DW_DEFAULTS = {.gate_db = 12, .min_dbm = 100, .ttl_s = 60, .alert_s = 30, .approach_db10s = 3,
                                 .hopper_channels = 5, .hopper_hits = 6, .cadence_percent = 25, .wide_mhz = 10,
                                 .wide_hits = 4, .wifi_tolerance_us = 9000};
static const dw_config_t *const cfg = &DW_DEFAULTS;

typedef struct {
    dw_entry_t pub;
    int64_t notice_us, rate_start;
    unsigned rate_hits;
    bool announced, approach_announced;
} track_t;
static PSRAM track_t tracks[DW_ENTRIES];
static unsigned sources = (1u << DW_SOURCES) - 1;
static bool alerts = true;
static dw_notice_fn notice_fn;
static void *notice_ctx;
static uint32_t gen;

const char *dw_source_name(dw_source_t s)
{
    static const char *const n[] = {"elrs900", "elrs24", "hopper900", "wide24", "rid"};
    return (unsigned)s < DW_SOURCES ? n[s] : "?";
}
const char *dw_source_label(dw_source_t s)
{
    static const char *const n[] = {"ELRS 900", "ELRS 2.4", "900 HOP", "2.4 WIDE", "REMOTE ID"};
    return (unsigned)s < DW_SOURCES ? n[s] : "?";
}
bool dw_source_enabled(dw_source_t s) { return (unsigned)s < DW_SOURCES && (sources & (1u << s)); }
void dw_source_enable(dw_source_t s, bool on)
{
    if((unsigned)s >= DW_SOURCES) return;
    if(on) sources |= 1u << s;
    else sources &= ~(1u << s);
}
void dw_alerts(bool on) { alerts = on; }
void dw_notice_hook(dw_notice_fn fn, void *ctx) { lock(); notice_fn = fn; notice_ctx = ctx; unlock(); }
static bool valid_level(float v) { return isfinite(v) && v >= -160 && v <= 0; }

/* Hop evidence for ELRS: hits on many channels in a short window. One LoRa
 * node (a mesh neighbour) or one Wi-Fi burst sits on one channel and never
 * qualifies. Producer side only, like every caller of observe(). */
#define HOP_RING 24
typedef struct { int64_t us[HOP_RING]; uint32_t ch[HOP_RING]; float dbm[HOP_RING]; unsigned w; } hops_t;
static PSRAM hops_t hops[2];
static unsigned hop_distinct;   /* set just before observe() for an ELRS source */
static bool hop_evidence(hops_t *h, uint32_t ch, float dbm, int64_t now, float *best)
{
    h->us[h->w % HOP_RING] = now; h->ch[h->w % HOP_RING] = ch; h->dbm[h->w % HOP_RING] = dbm; h->w++;
    uint32_t seen[HOP_RING];
    unsigned n = 0;
    *best = -200;
    for(unsigned i = 0; i < HOP_RING && i < h->w; i++) {
        if(now - h->us[i] > 3000000) continue;
        if(h->dbm[i] > *best) *best = h->dbm[i];
        bool dup = false;
        for(unsigned k = 0; k < n; k++) dup |= seen[k] == h->ch[i];
        if(!dup) seen[n++] = h->ch[i];
    }
    hop_distinct = n;
    return n >= 3 && *best >= -90.0f;
}

static void update_strength(track_t *t, float level, int64_t now)
{
    dw_entry_t *e = &t->pub;
    /* At most one point a second: the latest level within it. */
    unsigned n = e->history_count;
    if(n && now / 1000000 == e->history[n - 1].us / 1000000) e->history[n - 1] = (dw_rssi_t){now, level};
    else {
        if(n == DW_HISTORY) { memmove(e->history, e->history + 1, (n - 1) * sizeof(e->history[0])); n--; }
        e->history[n++] = (dw_rssi_t){now, level};
        e->history_count = n;
    }
    /* Least-squares slope over the last 10 s, from 4 points; an EWMA
     * smooths the slope, never a distance. */
    double sx = 0, sy = 0, sxx = 0, sxy = 0;
    unsigned points = 0;
    for(unsigned i = 0; i < n; i++)
        if(now - e->history[i].us <= 10000000) {
            const double x = (e->history[i].us - now) / 1e6, y = e->history[i].dbm;
            sx += x; sy += y; sxx += x * x; sxy += x * y; points++;
        }
    if(points >= 4) {
        const double den = points * sxx - sx * sx;
        if(den > 1) {
            const float slope = (float)(10 * (points * sxy - sx * sy) / den);
            e->db_per_10s = .65f * e->db_per_10s + .35f * slope;
        }
    }
    e->trend = e->db_per_10s >= cfg->approach_db10s ? DW_APPROACHING
               : e->db_per_10s <= -(float)cfg->approach_db10s ? DW_RECEDING : DW_STEADY;
    const int64_t dt = now - t->rate_start;
    t->rate_hits++;
    if(dt >= 1000000) { e->hits_per_second = t->rate_hits * 1e6f / (float)dt; t->rate_hits = 0; t->rate_start = now; }
}

typedef struct { const lr_link_result_t *r; unsigned channel_hits; } link_t;
static void observe(dw_source_t source, uint64_t key, uint64_t hz, float level, const char *channel,
                    const char *identity, int64_t now, const link_t *link)
{
    if((unsigned)source >= DW_SOURCES || (!link && !valid_level(level)) || now < 0 || !dw_source_enabled(source)) return;
    /* Source namespace plus a canonical frequency, or RID's serial. */
    const uint64_t id = ((uint64_t)(source + 1) << 56) | (key & UINT64_C(0x00ffffffffffffff));
    lock();
    track_t *t = NULL, *oldest = &tracks[0];
    for(unsigned i = 0; i < DW_ENTRIES; i++) {
        if(tracks[i].pub.id == id) { t = &tracks[i]; break; }
        if(!tracks[i].pub.id && !t) t = &tracks[i];
        if(tracks[i].pub.last_us < oldest->pub.last_us) oldest = &tracks[i];
    }
    if(!t) t = oldest;
    const bool fresh = t->pub.id != id;
    if(fresh) {
        memset(t, 0, sizeof(*t));
        t->pub.id = id; t->pub.first_us = now; t->pub.peak_dbm = link ? -200 : level; t->rate_start = now;
    }
    dw_entry_t *e = &t->pub;
    if(!fresh && now <= e->last_us) { unlock(); return; }
    e->source = source;
    e->centre_hz = hz;
    e->band_mhz = source == DW_RID ? 2400 : hz < 1000000000u ? 900 : 2400;
    if(source == DW_ELRS900) e->band_mhz = hz < 880000000u ? 868 : 915;
    e->level = !link;
    if(!link) { e->rssi_dbm = level; if(level > e->peak_dbm) e->peak_dbm = level; }
    e->last_us = now;
    e->confidence = source == DW_RID ? DW_CONFIRMED
                    : source == DW_ELRS24 ? (hop_distinct >= 6 ? DW_LIKELY : DW_POSSIBLE) : DW_POSSIBLE;
    if(channel) snprintf(e->channel, sizeof(e->channel), "%s", channel);
    if(identity) snprintf(e->identity, sizeof(e->identity), "%.40s", identity);
    if(link) {
        e->link_rate_hz = link->r->rate_hz;
        e->link_score = link->r->confidence;
        e->cadence_percent = link->r->cadence_percent;
        e->link_channels = link->r->channels;
        e->link_hits = link->r->hits;
        e->channel_hits = link->channel_hits;
        e->confidence = link->r->type == LR_LINK_ELRS_CAD && e->link_score >= 70 ? DW_LIKELY : DW_POSSIBLE;
    } else update_strength(t, level, now);
    const bool approaching = e->trend == DW_APPROACHING;
    if(!approaching) t->approach_announced = false;
    bool alert = alerts && (!t->announced || (approaching && !t->approach_announced)) &&
                 (!t->announced || now - t->notice_us >= (int64_t)cfg->alert_s * 1000000);
    if(alert) { t->notice_us = now; t->announced = true; t->approach_announced = approaching; }
    gen++;
    const dw_notice_fn fn = notice_fn;
    void *ctx = notice_ctx;
    dw_entry_t copy;
    if(alert && fn) copy = *e;
    unlock();
    if(alert && fn) fn(&copy, approaching, ctx);
}

void dw_activity(dw_source_t s, uint64_t hz, float dbm, int64_t us)
{
    if(s != DW_ELRS24 || hz < 2400400000u || hz > 2479400000u) return;
    float best;
    if(!hop_evidence(&hops[1], (uint32_t)(hz / 100000u), dbm, us, &best)) return;
    observe(s, 2400, hz, best, NULL, NULL, us, NULL);
}

void dw_link(const lr_link_result_t *r, unsigned band_mhz, uint32_t hz, unsigned channel_hits, int64_t us)
{
    if(!r || r->kind != LR_LINK_HOPPING) return;
    const link_t l = {r, channel_hits};
    observe(DW_ELRS900, band_mhz, hz, NAN, r->type == LR_LINK_CROSSFIRE_BURST ? "Crossfire-like" : "ELRS-like", NULL,
            us, &l);
}

void dw_rid(uint32_t serial, int rssi, const char *uas_id, int64_t us)
{
    if(!serial) return;
    observe(DW_RID, serial, 0, (float)rssi, NULL, uas_id && uas_id[0] ? uas_id : NULL, us, NULL);
}

typedef struct {
    float floor[96];
    unsigned learned, hits, used, channels[16];
    int64_t last, period;
    unsigned beacon_hits;
    bool high;
} evidence_t;
static PSRAM evidence_t evidence[3];

void dw_spectrum(dw_source_t source, const float *dbm, size_t n, uint32_t lo, uint32_t hi, int64_t us)
{
    if((unsigned)source >= DW_SOURCES || !dw_source_enabled(source) || !dbm || n < 16 || n > 96 || hi <= lo || us < 0)
        return;
    if(source != DW_HOPPER900 && source != DW_WIDE24 && source != DW_ELRS24) return;
    if((source == DW_HOPPER900 && (lo < 860000000u || hi > 930000000u)) ||
       (source != DW_HOPPER900 && (lo < 2400000000u || hi > 2483500000u)))
        return;
    evidence_t *v = &evidence[source == DW_HOPPER900 ? 0 : source == DW_WIDE24 ? 1 : 2];
    for(size_t i = 0; i < n; i++)
        if(!valid_level(dbm[i])) return;
    if(!v->learned) { for(size_t i = 0; i < n; i++) v->floor[i] = dbm[i]; v->learned = 1; return; }
    unsigned hot = 0, run = 0, width = 0, peak = 0;
    for(size_t i = 0; i < n; i++) {
        const bool high = dbm[i] >= -(float)cfg->min_dbm && dbm[i] - v->floor[i] >= cfg->gate_db;
        if(high) { hot++; if(++run > width) width = run; if(dbm[i] > dbm[peak]) peak = (unsigned)i; }
        else { run = 0; v->floor[i] += (dbm[i] - v->floor[i]) * .08f; }
    }
    const uint32_t hz = lo + (uint32_t)((uint64_t)(hi - lo) * peak / (n - 1));
    const bool wide = width > 1 && (uint64_t)(width - 1) * (hi - lo) >= (uint64_t)cfg->wide_mhz * 1000000 * (n - 1);
    const bool high = source == DW_WIDE24 ? wide : (hot > 0 && hot <= 3);
    if(!high) { v->high = false; return; }
    /* Repeated high rows of a steady node or a busy channel are not bursts;
     * retuning through a wide signal cannot pass the narrow-hop test. */
    if(v->high) return;
    v->high = true;
    const int64_t delta = us - v->last;
    if(v->last && delta <= 0) return;
    if(v->last && delta > 2000000) { v->hits = v->used = v->beacon_hits = 0; v->period = 0; }
    if(v->last && delta > 0 && delta <= 2000000) {
        /* Beacon cadence, missed beacons too (up to 16 intervals). */
        const int64_t multiple = (delta + 51200) / 102400;
        if(multiple >= 1 && multiple <= 16 && llabs(delta - multiple * 102400) < (int64_t)cfg->wifi_tolerance_us)
            v->beacon_hits++;
        else v->beacon_hits = 0;
        if(v->period && llabs(delta - v->period) * 100 > v->period * (int64_t)cfg->cadence_percent &&
           source == DW_HOPPER900)
            v->hits = v->used = 0;
        v->period = v->period ? (v->period * 3 + delta) / 4 : delta;
    }
    v->last = us;
    v->hits++;
    bool known = false;
    for(unsigned i = 0; i < v->used; i++)
        if(v->channels[i] == hz) known = true;
    if(!known && v->used < 16) v->channels[v->used++] = hz;
    if(source == DW_HOPPER900) {
        if(v->hits >= cfg->hopper_hits && v->used >= cfg->hopper_channels)
            observe(source, 900, hz, dbm[peak], "narrow hops", NULL, us, NULL);
    } else if(source == DW_ELRS24) {
        /* RSSI bursts are not ELRS identity: POSSIBLE whatever they add up to. */
        if(v->hits >= cfg->hopper_hits && v->used >= cfg->hopper_channels) {
            hop_distinct = 0;
            observe(source, 2400, hz, dbm[peak], "RSSI fallback", NULL, us, NULL);
        }
    } else {
        /* Persistent channel 1/6/11 occupancy and beacon cadence are left
         * out: missing some real links beats warning about every access
         * point. RSSI cannot tell a DJI link from Wi-Fi. */
        bool wifi = false;
        const uint32_t centres[] = {2412000000u, 2437000000u, 2462000000u};
        for(unsigned c = 0; c < 3; c++)
            if(hz > centres[c] - 10000000u && hz < centres[c] + 10000000u) wifi = true;
        if(v->hits >= cfg->wide_hits && v->beacon_hits < 2 && !wifi)
            observe(source, 2400, hz, dbm[peak], "wide burst", NULL, us, NULL);
    }
}

void dw_expire(int64_t now)
{
    lock();
    for(unsigned i = 0; i < DW_ENTRIES; i++)
        if(tracks[i].pub.id && now - tracks[i].pub.last_us > (int64_t)cfg->ttl_s * 1000000) {
            memset(&tracks[i], 0, sizeof(tracks[i]));
            gen++;
        }
    unlock();
}
void dw_clear(void)
{
    lock();
    memset(tracks, 0, sizeof(tracks));
    memset(evidence, 0, sizeof(evidence));
    memset(hops, 0, sizeof(hops));
    gen++;
    unlock();
}
void dw_reset(void)
{
    dw_clear();
    lock();
    sources = (1u << DW_SOURCES) - 1;
    alerts = true;
    notice_fn = NULL;
    notice_ctx = NULL;
    unlock();
}
size_t dw_snapshot(dw_entry_t *out, size_t cap)
{
    size_t n = 0;
    lock();
    for(unsigned i = 0; i < DW_ENTRIES && n < cap; i++)
        if(tracks[i].pub.id) out[n++] = tracks[i].pub;
    unlock();
    return n;
}
unsigned dw_count(void)
{
    unsigned n = 0;
    lock();
    for(unsigned i = 0; i < DW_ENTRIES; i++) n += tracks[i].pub.id != 0;
    unlock();
    return n;
}
uint32_t dw_generation(void) { lock(); const uint32_t g = gen; unlock(); return g; }
