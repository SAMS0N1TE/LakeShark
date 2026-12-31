/* See guard.h. */
#include "guard.h"
#include <string.h>

void guard_set(guard_t *g, const char *ssid)
{
    memset(g, 0, sizeof(*g));
    strncpy(g->ssid, ssid ? ssid : "", sizeof(g->ssid) - 1);
    g->learn_s = G_LEARN_S;
}
static guard_row_t *find(guard_row_t *r, int n, const uint8_t *m)
{
    for (int i = 0; i < n; i++) if (!memcmp(r[i].mac, m, 6)) return &r[i];
    return NULL;
}
static bool person(const uint8_t *m) { return !lap_dot11_is_multicast(m) && memcmp(m, "\0\0\0\0\0", 6); }

static guard_row_t *add(guard_t *g, bool ap, const uint8_t *mac)
{
    guard_row_t *t = ap ? g->ap : g->dev;
    int *n = ap ? &g->naps : &g->ndevs;
    const int max = ap ? G_APS : G_DEVS;
    guard_row_t *r = NULL;
    if (*n < max) r = &t[(*n)++];
    else {                                      /* room is made of strangers only, never of yours */
        for (int i = 0; i < max; i++) if (!t[i].known && (!r || t[i].last_ms < r->last_ms)) r = &t[i];
        if (!r) { g->over++; return NULL; }
    }
    memset(r, 0, sizeof(*r));
    memcpy(r->mac, mac, 6);
    r->known = g->learn_s > 0;
    return r;
}
static int heard(guard_row_t *r, bool sent, int8_t rssi, uint32_t now)
{
    const bool first = !r->here;
    if (first) { r->first_ms = now ? now : 1; r->lev_at = now / 10000u; memset(r->lev, 0, sizeof(r->lev)); }
    r->here = true;
    r->frames++; r->last_ms = now;
    if (sent && rssi) {
        r->rssi = rssi;
        const uint32_t t = now / 10000u;
        if (t - r->lev_at >= LAP_LANE_SLOTS) memset(r->lev, 0, sizeof(r->lev));
        else for (uint32_t k = r->lev_at + 1; k <= t; k++) r->lev[k % LAP_LANE_SLOTS] = 0;
        r->lev_at = t;
        int8_t *v = &r->lev[t % LAP_LANE_SLOTS];
        if (!*v || rssi > *v) *v = rssi;
    }
    lap_lane_hit(&r->lane, now, 1);
    return first;
}

int guard_level(const guard_row_t *r, uint32_t now, int ago)
{
    const int32_t a = ago - (int32_t)(now / 10000u - r->lev_at);
    return !r->here || a < 0 || a >= LAP_LANE_SLOTS || (uint32_t)a > r->lev_at ? 0 : r->lev[(r->lev_at - (uint32_t)a) % LAP_LANE_SLOTS];
}
int guard_frame(guard_t *g, const lap_dot11_t *f, int8_t rssi, uint8_t ch, uint32_t now, const guard_row_t **who)
{
    *who = NULL;
    if (!g->ssid[0]) return G_NONE;
    if (f->type == LAP_DOT11_MGMT && (f->subtype == LAP_DOT11_BEACON || f->subtype == LAP_DOT11_PROBE_RESP) && f->naddr >= 3) {
        guard_row_t *r = find(g->ap, g->naps, f->bssid);
        /* a hidden network's access point is known by the name it answers with */
        if (!r && (!f->ssid_len || f->ssid_hidden || strcmp(f->ssid, g->ssid))) return G_NONE;
        const bool fresh = !r;
        if (!r && !(r = add(g, true, f->bssid))) return G_NONE;
        heard(r, true, rssi, now);
        r->channel = f->channel ? f->channel : ch;
        if (f->security) r->sec = f->security;
        *who = r;
        return fresh && !r->known ? G_NEW_AP : G_NONE;
    }
    if (!f->have_bssid || !find(g->ap, g->naps, f->bssid)) return G_NONE;
    if (f->type == LAP_DOT11_MGMT && (f->subtype == LAP_DOT11_DEAUTH || f->subtype == LAP_DOT11_DISASSOC)) {
        g->kicks++; g->kick_ms = now;
        lap_lane_hit(&g->kick_lane, now, 1);
        return G_NONE;
    }
    if (f->type != LAP_DOT11_DATA || f->to_ds == f->from_ds) return G_NONE;     /* between access points, or none */
    const uint8_t *m = f->to_ds ? f->ta : f->ra;
    if (!person(m) || find(g->ap, g->naps, m)) return G_NONE;
    guard_row_t *r = find(g->dev, g->ndevs, m);
    /* Anybody can send a frame at your access point. On it is only who it answers. */
    if (!r && f->to_ds) return G_NONE;
    const bool fresh = !r;
    if (!r && !(r = add(g, false, m))) return G_NONE;
    heard(r, f->to_ds, rssi, now);
    r->channel = ch;
    *who = r;
    return fresh && !r->known ? G_NEW_DEV : G_NONE;
}

int guard_second(guard_t *g, uint32_t now, const guard_row_t **who)
{
    *who = NULL;
    if (!g->ssid[0]) return G_NONE;
    bool any = false;
    for (int i = 0; i < g->naps; i++) { lap_lane_look(&g->ap[i].lane, now); any |= g->ap[i].here; }
    for (int i = 0; i < g->ndevs; i++) lap_lane_look(&g->dev[i].lane, now);
    lap_lane_look(&g->kick_lane, now);
    if (any && g->learn_s > 0) g->learn_s--;    /* only time in which the network was there */
    for (int i = 0; i < g->naps; i++) {
        guard_row_t *r = &g->ap[i];
        if (!r->here || !r->known) continue;
        const bool gone = now - r->last_ms > G_GONE_MS;
        if (gone == r->gone_said) continue;
        r->gone_said = gone;
        *who = r;
        return gone ? G_GONE : G_BACK;
    }
    return G_NONE;
}
void guard_accept(guard_t *g, guard_row_t *r)
{
    if (r) { r->known = 1; return; }
    for (int i = 0; i < g->naps; i++) g->ap[i].known = 1;
    for (int i = 0; i < g->ndevs; i++) g->dev[i].known = 1;
}
void guard_forget(guard_t *g, guard_row_t *r)
{
    const bool ap = r >= g->ap && r < g->ap + g->naps;
    guard_row_t *t = ap ? g->ap : g->dev;
    int *n = ap ? &g->naps : &g->ndevs;
    const int i = (int)(r - t);
    if (i < 0 || i >= *n) return;
    memmove(r, r + 1, (size_t)(*n - 1 - i) * sizeof(*r));
    (*n)--;
}
int guard_strangers(const guard_t *g)
{
    int n = 0;
    for (int i = 0; i < g->naps; i++) n += !g->ap[i].known;
    for (int i = 0; i < g->ndevs; i++) n += !g->dev[i].known;
    return n;
}

void guard_pack(const guard_t *g, guard_save_t *s)
{
    memset(s, 0, sizeof(*s));
    s->magic = GUARD_MAGIC;
    memcpy(s->ssid, g->ssid, sizeof(s->ssid));
    s->learn_s = (int16_t)g->learn_s;
    for (int i = 0; i < g->naps; i++) { memcpy(s->ap[i], g->ap[i].mac, 6); s->ap[i][6] = g->ap[i].sec; s->ap[i][7] = g->ap[i].known; }
    for (int i = 0; i < g->ndevs; i++) { memcpy(s->dev[i], g->dev[i].mac, 6); s->dev[i][7] = g->dev[i].known; }
    s->naps = (uint8_t)g->naps; s->ndevs = (uint8_t)g->ndevs;
}
bool guard_unpack(guard_t *g, const guard_save_t *s, size_t len)
{
    if (len != sizeof(*s) || s->magic != GUARD_MAGIC || s->naps > G_APS || s->ndevs > G_DEVS || s->ssid[sizeof(s->ssid) - 1]) return false;
    guard_set(g, s->ssid);
    g->learn_s = s->learn_s < 0 ? 0 : s->learn_s > G_LEARN_S ? G_LEARN_S : s->learn_s;
    g->naps = s->naps; g->ndevs = s->ndevs;
    for (int i = 0; i < g->naps; i++) { memcpy(g->ap[i].mac, s->ap[i], 6); g->ap[i].sec = s->ap[i][6]; g->ap[i].known = s->ap[i][7] == 1; }
    for (int i = 0; i < g->ndevs; i++) { memcpy(g->dev[i].mac, s->dev[i], 6); g->dev[i].known = s->dev[i][7] == 1; }
    return true;
}
