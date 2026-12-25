#include "rooms.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

void rooms_clear(rooms_t *r, const char *ssid)
{
    memset(r, 0, sizeof(*r));
    r->at = -1;
    snprintf(r->k.ssid, sizeof(r->k.ssid), "%s", ssid ? ssid : "");
}
int rooms_ap(rooms_t *r, const uint8_t *mac, uint8_t channel, bool add)
{
    int on = -1, n = 0, bare = -1;
    for (int i = 0; i < r->k.naps; i++) {
        rooms_ap_t *a = &r->k.ap[i];
        if (mac && a->has_mac && !memcmp(a->mac, mac, 6)) { a->channel = channel; return i; }
        if (a->channel == channel) { on = i; n++; if (!a->has_mac) bare = i; }
    }
    if (!mac && n) return n == 1 ? on : -1;             /* two on one channel: whose is it? */
    if (mac && bare >= 0) {                             /* its address, now that a beacon came */
        memcpy(r->k.ap[bare].mac, mac, 6);
        r->k.ap[bare].has_mac = 1;
        return bare;
    }
    if (!add || r->k.naps >= ROOMS_AP) return -1;
    rooms_ap_t *a = &r->k.ap[r->k.naps];
    memset(a, 0, sizeof(*a));
    if (mac) { memcpy(a->mac, mac, 6); a->has_mac = 1; }
    a->channel = channel;
    for (int i = 0; i < ROOMS_N; i++) r->k.room[i].dbm[r->k.naps] = r->k.room[i].before[r->k.naps] = ROOMS_NONE;
    return r->k.naps++;
}
int rooms_add(rooms_t *r, const char *name)
{
    if (r->k.nrooms >= ROOMS_N) return -1;
    rooms_room_t *m = &r->k.room[r->k.nrooms];
    memset(m, 0, sizeof(*m));
    memset(m->dbm, ROOMS_NONE, sizeof(m->dbm));
    memset(m->before, ROOMS_NONE, sizeof(m->before));
    snprintf(m->name, sizeof(m->name), "%s", name);
    /* a second BEDROOM is BEDROOM 2 */
    for (int k = 2; k < 10; k++) {
        bool taken = false;
        for (int i = 0; i < r->k.nrooms; i++) taken |= !strcmp(r->k.room[i].name, m->name);
        if (!taken) break;
        snprintf(m->name, sizeof(m->name), "%.*s %d", ROOMS_NAME - 3, name, k);
    }
    return r->k.nrooms++;
}
bool rooms_remove(rooms_t *r, int room)
{
    if (room < 0 || room >= r->k.nrooms || r->at >= 0) return false;
    memmove(&r->k.room[room], &r->k.room[room + 1], sizeof(r->k.room[0]) * (size_t)(r->k.nrooms - room - 1));
    r->k.nrooms--;
    return true;
}
void rooms_begin(rooms_t *r, int room, uint32_t now)
{
    if (room < 0 || room >= r->k.nrooms) return;
    r->at = room;
    r->t0 = now;
    memset(r->sum, 0, sizeof(r->sum));
    memset(r->sq, 0, sizeof(r->sq));
    memset(r->n, 0, sizeof(r->n));
}
void rooms_sample(rooms_t *r, int ap, int rssi)
{
    if (r->at < 0 || ap < 0 || ap >= ROOMS_AP || r->n[ap] == UINT16_MAX) return;
    r->sum[ap] += rssi;
    r->sq[ap] += rssi * rssi;
    r->n[ap]++;
}
int rooms_level(const rooms_t *r, int ap)
{
    if (ap < 0 || ap >= ROOMS_AP || !r->n[ap]) return ROOMS_NONE;
    const int n = r->n[ap];
    return (int)((r->sum[ap] - n / 2) / n);             /* levels are negative */
}
/* Standard deviation, rounded up. Two or three readings (scans alone) say
   little about it: 5 dB is taken then, and never less than 1. */
static uint8_t scatter(const rooms_t *r, int ap)
{
    const float n = r->n[ap];
    if (n < 4) return 5;
    const float mean = (float)r->sum[ap] / n, var = (float)r->sq[ap] / n - mean * mean;
    const float s = var > 0 ? ceilf(sqrtf(var)) : 0;
    return (uint8_t)(s < 1 ? 1 : s > 30 ? 30 : s);
}
void rooms_stop(rooms_t *r)
{
    if (r->at >= 0 && !r->k.room[r->at].measured) {     /* a new room never measured goes again */
        const int at = r->at;
        r->at = -1;
        rooms_remove(r, at);
    }
    r->at = -1;
}
bool rooms_tick(rooms_t *r, uint32_t now, bool heard)
{
    if (r->at < 0 || now - r->t0 < ROOMS_MS || !heard) return false;
    rooms_room_t *m = &r->k.room[r->at];
    if (m->measured) { memcpy(m->before, m->dbm, sizeof(m->before)); memcpy(m->was_spread, m->spread, sizeof(m->was_spread)); }
    for (int i = 0; i < ROOMS_AP; i++) { m->dbm[i] = (int8_t)rooms_level(r, i); m->spread[i] = scatter(r, i); }
    if (m->measured < 2) m->measured++;
    r->at = -1;
    return true;
}
int rooms_best(const int8_t dbm[ROOMS_AP])
{
    int b = -1;
    for (int i = 0; i < ROOMS_AP; i++) if (dbm[i] != ROOMS_NONE && (b < 0 || dbm[i] > dbm[b])) b = i;
    return b;
}
int rooms_change(const rooms_room_t *m)
{
    const int a = rooms_best(m->before), b = rooms_best(m->dbm);
    return m->measured < 2 || a < 0 || b < 0 ? ROOMS_NONE : m->dbm[b] - m->before[a];
}
bool rooms_same(const rooms_room_t *m)
{
    const int d = rooms_change(m), a = rooms_best(m->before), b = rooms_best(m->dbm);
    if (d == ROOMS_NONE) return false;
    const int s = m->was_spread[a], q = m->spread[b];
    return d * d <= s * s + q * q;
}
int rooms_worst(const rooms_t *r)
{
    int w = -1, lv = 0;
    for (int i = 0; i < r->k.nrooms; i++) {
        const rooms_room_t *m = &r->k.room[i];
        if (!m->measured) continue;
        const int b = rooms_best(m->dbm), l = b < 0 ? ROOMS_NONE : m->dbm[b];
        if (w < 0 || l < lv) { w = i; lv = l; }
    }
    return w;
}
int rooms_served(const rooms_t *r, int ap)
{
    int n = 0;
    for (int i = 0; i < r->k.nrooms; i++) n += r->k.room[i].measured && rooms_best(r->k.room[i].dbm) == ap;
    return n;
}
bool rooms_unpack(rooms_t *r, const rooms_kept_t *k, size_t n)
{
    if (n != sizeof(*k) || !k->ssid[0] || k->ssid[sizeof(k->ssid) - 1] || k->naps < 0 || k->naps > ROOMS_AP ||
        k->nrooms < 0 || k->nrooms > ROOMS_N) { rooms_clear(r, ""); return false; }
    for (int i = 0; i < k->nrooms; i++)
        if (k->room[i].name[ROOMS_NAME - 1] || k->room[i].measured > 2) { rooms_clear(r, ""); return false; }
    rooms_clear(r, "");
    r->k = *k;
    return true;
}
