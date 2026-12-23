/* See exp_heard.h: each experiment's own view, put into one kind of record.
   Tyres that are not marked as yours are left out, as on LR433's page, and a
   pager channel says how busy it is, never what was sent. */
#include "exp_heard.h"

#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "../ls_experiments.h"
#include "esp_attr.h"
#include "esp_timer.h"
#include "exp_views.h"
#include "rs41_store.h"

static const char *const ID[] = {
    [LAP_HEAR_SENSORS] = "lr433", [LAP_HEAR_SONDES] = "rs41", [LAP_HEAR_SONDES_DFM] = "dfm17", [LAP_HEAR_COLLARS] = "atemos",
    [LAP_HEAR_PAGERS] = "pagers", [LAP_HEAR_LORA] = "loramon", [LAP_HEAR_ZWAVE] = "zwave", [LAP_HEAR_WISUN] = "wisun",
    [LAP_HEAR_UAT] = "uat", [LAP_HEAR_MODES] = "aviation", [LAP_HEAR_P25] = "p25site", [LAP_HEAR_SIGNALS] = "survey",
};
#define WHATS ((int)(sizeof(ID) / sizeof(ID[0])))

/* The views are copied here first: too big for a caller's stack. */
static EXT_RAM_BSS_ATTR union {
    exp_lr_dev_t dev[EXP_LR_DEVS];
    rs41_sonde_t sonde;
    exp_dog_t dog[EXP_DOGS];
    exp_pgr_ch_t ch[EXP_PGR_MAX];
    exp_net_t net;
    exp_uat_plane_t plane[EXP_UAT_MAX];
    exp_av_view_t av;
    exp_p25_ch_t site[EXP_P25_MAX];
    exp_sv_view_t sv;
} s_v;
static atomic_flag s_using = ATOMIC_FLAG_INIT;

typedef struct { char *out; int n, max; size_t size; int64_t now; } sink_t;
static lap_heard_t *next(sink_t *k, int what, int64_t us, uint32_t hz, uint32_t count, float dbm)
{
    if (k->n >= k->max) return NULL;
    lap_heard_t *h = (lap_heard_t *)(k->out + (size_t)k->n++ * k->size);
    memset(h, 0, sizeof(*h));
    h->what = (uint8_t)what;
    h->hz = hz;
    h->count = count;
    h->age_ms = us > 0 && k->now > us ? (uint32_t)((k->now - us) / 1000) : 0;
    if (isfinite(dbm) && dbm < 0) { h->has |= LAP_HEARD_LEVEL; h->level_dbm = dbm; }
    return h;
}
static void place(lap_heard_t *h, double lat, double lon) { h->has |= LAP_HEARD_PLACE; h->lat = lat; h->lon = lon; }
static void figure(lap_heard_t *h, uint16_t bit, float *to, float v) { if (isfinite(v)) { h->has |= bit; *to = v; } }

static void sensors(sink_t *k)
{
    const int n = exp_lr_devs(s_v.dev, EXP_LR_DEVS);
    for (int i = 0; i < n; i++) {
        const exp_lr_dev_t *d = &s_v.dev[i];
        if (d->cls == EXP_LR_TYRE && !d->owned) continue;
        lap_heard_t *h = next(k, LAP_HEAR_SENSORS, d->last_us, d->hz, d->count, d->rssi);
        if (!h) return;
        snprintf(h->id, sizeof(h->id), "%.15s", d->id);
        snprintf(h->name, sizeof(h->name), "%.15s", d->name);
        if (d->cls == EXP_LR_METER && d->consumption >= 0) snprintf(h->text, sizeof(h->text), "meter %lld", (long long)d->consumption);
        else if (d->channel >= 0) snprintf(h->text, sizeof(h->text), "channel %d", d->channel);
        else snprintf(h->text, sizeof(h->text), "%.15s", d->packet);
        figure(h, LAP_HEARD_TEMP, &h->temp_c, d->temp_c);
        figure(h, LAP_HEARD_HUMIDITY, &h->humidity, d->humidity);
        figure(h, LAP_HEARD_PRESSURE, &h->pressure_kpa, d->kpa);
        if (d->battery_ok >= 0) { h->has |= LAP_HEARD_BATTERY; h->battery = d->battery_ok ? 100 : 10; }
    }
}
static void sondes(sink_t *k, int what)
{
    for (int i = 0; i < RS41_SONDES; i++) {
        if (!rs41_store_head(i, &s_v.sonde, k->now)) continue;
        const rs41_report_t *r = &s_v.sonde.report;
        if ((r->kind == RS41_KIND_DFM) != (what == LAP_HEAR_SONDES_DFM)) continue;
        lap_heard_t *h = next(k, what, s_v.sonde.heard_us, r->hz, s_v.sonde.count, NAN);
        if (!h) return;
        snprintf(h->id, sizeof(h->id), "%.8s", r->serial);
        snprintf(h->name, sizeof(h->name), "%s", r->kind == RS41_KIND_DFM ? "DFM" : "RS41");
        if (r->sats) snprintf(h->text, sizeof(h->text), "%u satellites", r->sats);
        if (r->position) {
            place(h, r->lat, r->lon);
            figure(h, LAP_HEARD_ALT, &h->alt_m, (float)r->alt);
            figure(h, LAP_HEARD_CLIMB, &h->climb_mps, r->climb);
        }
        if (r->have_temp) figure(h, LAP_HEARD_TEMP, &h->temp_c, r->temp_c);
    }
}
static void collars(sink_t *k)
{
    static const char *const DOES[] = { "parked", "moving", "on point", "treed" };
    const int n = exp_dogs(s_v.dog, EXP_DOGS);
    for (int i = 0; i < n; i++) {
        const exp_dog_t *d = &s_v.dog[i];
        lap_heard_t *h = next(k, LAP_HEAR_COLLARS, d->heard_us, 169412500u + 12500u * d->ch, d->count, d->rssi);
        if (!h) return;
        snprintf(h->id, sizeof(h->id), "%u-%u", d->ch + 1u, d->addr);
        snprintf(h->name, sizeof(h->name), "collar %u", d->addr);
        snprintf(h->text, sizeof(h->text), "%s", DOES[d->behavior & 3]);
        if (d->placed) place(h, d->lat, d->lon);
        static const uint8_t UP_TO[] = { 10, 25, 50, 75, 100 };
        if (d->battery < 5) { h->has |= LAP_HEARD_BATTERY; h->battery = UP_TO[d->battery]; }
    }
}
static void pagers(sink_t *k)
{
    const int n = exp_pgr_channels(s_v.ch, EXP_PGR_MAX);
    for (int i = 0; i < n; i++) {
        const exp_pgr_ch_t *c = &s_v.ch[i];
        if (!c->measured || c->kind == EXP_PGR_QUIET) continue;
        lap_heard_t *h = next(k, LAP_HEAR_PAGERS, c->last_us, c->hz, c->kind == EXP_PGR_FLEX ? c->flex : c->frames, c->peak);
        if (!h) return;
        snprintf(h->id, sizeof(h->id), "%lu", (unsigned long)c->hz);
        snprintf(h->name, sizeof(h->name), "%s", c->kind == EXP_PGR_FLEX ? "FLEX" : c->kind == EXP_PGR_POCSAG ? "POCSAG" : "carrier");
        if (c->kind == EXP_PGR_POCSAG) snprintf(h->text, sizeof(h->text), "%.7s, %lu pages", c->tag, (unsigned long)c->pages);
        else snprintf(h->text, sizeof(h->text), "%.7s", c->tag);
    }
}
static void network(sink_t *k, int what)
{
    exp_net_t *v = &s_v.net;
    (what == LAP_HEAR_LORA ? exp_loramon_net : what == LAP_HEAR_ZWAVE ? exp_zwave_net : exp_wisun_net)(v);
    for (int i = 0; i < v->n && i < EXP_NET_NODES; i++) {
        const exp_net_node_t *d = &v->node[i];
        /* Z-Wave has three speeds on three frequencies, in lf_net's order. */
        static const uint32_t ZW[] = { 908420000, 908400000, 916000000 };
        lap_heard_t *h = next(k, what, d->last_us, what == LAP_HEAR_ZWAVE && d->slot < 3 ? ZW[d->slot] : v->hz, d->count, d->rssi);
        if (!h) return;
        if (what == LAP_HEAR_ZWAVE) snprintf(h->id, sizeof(h->id), "%08lX/%lu", (unsigned long)d->network, (unsigned long)d->id);
        else snprintf(h->id, sizeof(h->id), d->kind == 2 ? "%02lX" : "%08lX", (unsigned long)d->id);     /* 2: one byte of a hash */
        snprintf(h->name, sizeof(h->name), "%.19s", d->name);
        snprintf(h->text, sizeof(h->text), "%.11s, %lu ms on the air", d->slot < 4 ? v->slot[d->slot] : "", (unsigned long)d->air_ms);
    }
}
static void planes(sink_t *k)
{
    const int n = exp_uat_planes(s_v.plane, EXP_UAT_MAX);
    for (int i = 0; i < n; i++) {
        const exp_uat_plane_t *p = &s_v.plane[i];
        lap_heard_t *h = next(k, LAP_HEAR_UAT, p->heard_us, 978000000, p->count, p->rssi);
        if (!h) return;
        snprintf(h->id, sizeof(h->id), "%06lX", (unsigned long)p->address);
        snprintf(h->name, sizeof(h->name), "%.8s", p->call);
        snprintf(h->text, sizeof(h->text), "%s", p->airground == 2 ? "on the ground" : "flying");
        if (p->placed) place(h, p->lat, p->lon);
        if (p->has_alt) figure(h, LAP_HEARD_ALT, &h->alt_m, (float)p->alt_ft * 0.3048f);
        if (p->has_speed) {
            figure(h, LAP_HEARD_SPEED, &h->speed_mps, p->mph * 0.44704f);
            figure(h, LAP_HEARD_COURSE, &h->course_deg, p->course);
        }
        if (p->has_climb) figure(h, LAP_HEARD_CLIMB, &h->climb_mps, (float)p->fpm * 0.00508f);
    }
}
/* Who answers on 1090 MHz: an address and a level, no place. */
static void mode_s(sink_t *k)
{
    exp_av_view_t *v = &s_v.av;
    exp_av_view(v);
    for (int i = 0; i < v->n && i < EXP_AV_MAX; i++) {
        lap_heard_t *h = next(k, LAP_HEAR_MODES, v->plane[i].heard_us, 1090000000, v->plane[i].count, v->plane[i].rssi);
        if (!h) return;
        snprintf(h->id, sizeof(h->id), "%06lX", (unsigned long)v->plane[i].icao);
        snprintf(h->text, sizeof(h->text), "%s", v->plane[i].df == 17 ? "own report" : "answers a radar");
    }
}
static void sites(sink_t *k)
{
    const int n = exp_p25_channels(s_v.site, EXP_P25_MAX);
    for (int i = 0; i < n; i++) {
        const exp_p25_ch_t *c = &s_v.site[i];
        if (!c->frames) continue;
        lap_heard_t *h = next(k, LAP_HEAR_P25, c->last_us, c->hz, c->frames, c->avg);
        if (!h) return;
        snprintf(h->id, sizeof(h->id), "%lu", (unsigned long)c->hz);
        snprintf(h->name, sizeof(h->name), "%.17s", c->label);
        snprintf(h->text, sizeof(h->text), "NAC %03X, %s", c->nac[0], c->type[3] * 2 > c->frames ? "control channel" : "voice channel");
    }
}
static void signals(sink_t *k)
{
    exp_sv_view_t *v = &s_v.sv;
    exp_sv_view(v);
    for (int i = 0; i < v->n_top && i < EXP_SV_TOP; i++) {
        const int64_t ago = v->secs > v->top[i].last_s ? v->secs - v->top[i].last_s : 0;
        lap_heard_t *h = next(k, LAP_HEAR_SIGNALS, k->now - ago * 1000000, v->top[i].hz, 0, v->top[i].dbm);
        if (!h) return;
        snprintf(h->id, sizeof(h->id), "%lu", (unsigned long)v->top[i].hz);
        snprintf(h->text, sizeof(h->text), "%.0f per cent of the time", (double)v->top[i].duty);
    }
}

static int list(int what, lap_heard_t *out, int max, size_t size)
{
    if (atomic_flag_test_and_set(&s_using)) return LAP_RX_EAGAIN;     /* the screen's app and a service at once */
    sink_t k = { (char *)out, 0, max, size, esp_timer_get_time() };
    for (int w = what ? what : 1; w < (what ? what + 1 : WHATS); w++) {
        if (w == LAP_HEAR_SENSORS) sensors(&k);
        else if (w == LAP_HEAR_SONDES || w == LAP_HEAR_SONDES_DFM) sondes(&k, w);
        else if (w == LAP_HEAR_COLLARS) collars(&k);
        else if (w == LAP_HEAR_PAGERS) pagers(&k);
        else if (w == LAP_HEAR_UAT) planes(&k);
        else if (w == LAP_HEAR_MODES) mode_s(&k);
        else if (w == LAP_HEAR_P25) sites(&k);
        else if (w == LAP_HEAR_SIGNALS) signals(&k);
        else network(&k, w);
    }
    atomic_flag_clear(&s_using);
    return k.n;
}
static bool start(int what)
{
    const ls_experiment_t *e = what > 0 && what < WHATS ? ls_exp_find(ID[what]) : NULL;
    if (e) ls_exp_start(e);
    return e;
}
static int state(int what, bool *busy, char *text, size_t n)
{
    const ls_experiment_t *e = ls_exp_wanted();
    int runs = e ? -1 : 0;
    for (int i = 1; e && i < WHATS; i++) if (!strcmp(e->id, ID[i])) runs = i;
    *busy = ls_exp_busy();
    const ls_experiment_t *ask = what > 0 && what < WHATS ? ls_exp_find(ID[what]) : e;
    if (text && n) { text[0] = 0; if (ask) ls_exp_state_line(ask, text, n); }
    return runs;
}
const exp_heard_api_t exp_heard_api = { start, ls_exp_stop, state, list };
