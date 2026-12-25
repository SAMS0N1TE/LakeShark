#include "ls_lora_watch.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

static uint32_t le32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static unsigned le16(const uint8_t *p) { return (unsigned)(p[0] | p[1] << 8); }

void ls_lw_reset(ls_lw_watch_t *w) { const uint32_t s = w->serial; memset(w, 0, sizeof(*w)); w->serial = s + 1; }

const char *ls_lw_kind_name(ls_lw_kind_t k)
{
    static const char *const N[LS_LW_KINDS] = { "damaged", "Meshtastic", "LoRaWAN", "MeshCore", "other" };
    return N[k < LS_LW_KINDS ? k : LS_LW_OTHER];
}

/* ---- MeshCore's frame ---- */
enum { MC_REQ, MC_RESPONSE, MC_TEXT, MC_ACK, MC_ADVERT, MC_GROUP, MC_GROUP_DATA, MC_ANON, MC_PATH, MC_TRACE, MC_MULTI, MC_CONTROL };
static int mc_type(const ls_lw_packet_t *p) { return (p->data[0] >> 2) & 15; }
static bool mc_flood(const ls_lw_packet_t *p) { return (p->data[0] & 3) < 2; }
/* Path: how many hashes, how long each, where they start. Answers where the
   payload starts, 0 for a frame that is not one. */
static int mc_path(const ls_lw_packet_t *p, int *count, int *size, int *at)
{
    int i = 1 + ((p->data[0] & 3) == 0 || (p->data[0] & 3) == 3 ? 4 : 0);
    if (i >= p->len) return 0;
    const int c = p->data[i] & 63, s = (p->data[i] >> 6) + 1;
    i++;
    if (s == 4 || c * s > 64 || i + c * s >= p->len) return 0;
    if (count) *count = c;
    if (size) *size = s;
    if (at) *at = i;
    return i + c * s;
}
static bool mc_two_ends(int t) { return t == MC_REQ || t == MC_RESPONSE || t == MC_TEXT || t == MC_PATH; }

ls_lw_kind_t ls_lw_kind(const ls_lw_packet_t *p)
{
    /* A LoRaWAN gateway leaves the checksum out by design; nobody else does. */
    if (p->no_crc) return p->sync == LS_LW_SYNC_LORAWAN && p->len >= 5 ? LS_LW_LORAWAN : LS_LW_OTHER;
    if (!p->crc) return LS_LW_BAD;
    if (p->sync == LS_LW_SYNC_MESHTASTIC && p->len >= 16) return LS_LW_MESHTASTIC;
    if (p->sync == LS_LW_SYNC_LORAWAN && p->len >= 5) return LS_LW_LORAWAN;
    if (p->sync == LS_LW_SYNC_PRIVATE && p->len >= 3 && mc_path(p, NULL, NULL, NULL)) return LS_LW_MESHCORE;
    return LS_LW_OTHER;
}

bool ls_lw_sender(const ls_lw_packet_t *p, uint32_t *id, bool *short_id)
{
    const uint8_t *d = p->data;
    *short_id = false;
    switch (ls_lw_kind(p)) {
    case LS_LW_MESHTASTIC: *id = le32(d + 4); return true;
    case LS_LW_LORAWAN: {
        const int mt = d[0] >> 5;
        if (mt == 0 && p->len >= 23) { *id = le32(d + 9); return true; }                 /* DevEUI, low half */
        if ((mt == 2 || mt == 4) && p->len >= 12) { *id = le32(d + 1); return true; }
        return false;
    }
    case LS_LW_MESHCORE: {
        const int at = mc_path(p, NULL, NULL, NULL), t = mc_type(p);
        if (t == MC_ADVERT && at + 32 <= p->len) { *id = (uint32_t)d[at] << 24 | (uint32_t)d[at + 1] << 16 | (uint32_t)d[at + 2] << 8 | d[at + 3]; return true; }
        if (mc_two_ends(t) && at + 2 <= p->len) { *id = (uint32_t)d[at + 1] << 24; *short_id = true; return true; }
        return false;
    }
    default: return false;
    }
}
static bool target(const ls_lw_packet_t *p, uint32_t *id, bool *short_id, bool *all)
{
    const uint8_t *d = p->data;
    *short_id = *all = false;
    switch (ls_lw_kind(p)) {
    case LS_LW_MESHTASTIC: *id = le32(d); *all = *id == 0xffffffffu; return true;
    case LS_LW_MESHCORE: {
        const int at = mc_path(p, NULL, NULL, NULL), t = mc_type(p);
        if (t == MC_ADVERT || t == MC_GROUP || t == MC_GROUP_DATA) { *all = true; return true; }
        if (mc_two_ends(t) || t == MC_ANON) { *id = (uint32_t)d[at] << 24; *short_id = true; return true; }
        return false;
    }
    default: return false;
    }
}
int ls_lw_passed(const ls_lw_packet_t *p)
{
    int c = 0;
    switch (ls_lw_kind(p)) {
    case LS_LW_LORAWAN: return 0;
    case LS_LW_MESHTASTIC: { const int left = p->data[12] & 7, of = p->data[12] >> 5; return of >= left ? of - left : -1; }
    case LS_LW_MESHCORE: if (!mc_flood(p)) return -1; mc_path(p, &c, NULL, NULL); return c;
    default: return -1;
    }
}

uint32_t ls_lw_air_us(int sf, uint32_t bw, int cr, int preamble, int len)
{
    if (sf < 5 || sf > 12 || !bw) return 0;
    const double sym = 1e6 * (double)(1u << sf) / bw;
    const int slow = sym >= 16000 ? 1 : 0;
    double k = ceil((8.0 * len - 4 * sf + 28 + 16) / (4.0 * (sf - 2 * slow)));
    if (k < 0) k = 0;
    return (uint32_t)lround((preamble + 4.25 + 8 + k * (cr + 4)) * sym);
}
uint32_t ls_lw_packet_air_us(const ls_lw_packet_t *p)
{
    return ls_lw_air_us(p->sf, p->bw_hz, 1, p->sync == LS_LW_SYNC_LORAWAN ? 8 : 16, p->len);
}
float ls_lw_snr_floor(int sf) { return sf <= 5 ? -2.5f : -2.5f * (float)(sf - 4); }
float ls_lw_spread(const ls_lw_node_t *n) { return n->nfei > 1 ? sqrtf(n->m2 / (float)(n->nfei - 1)) : 0; }

/* ---- who ---- */

static int node_for(ls_lw_watch_t *w, uint32_t id, ls_lw_kind_t kind, bool short_id, int64_t us)
{
    for (int i = 0; i < w->nnode; i++) {
        ls_lw_node_t *n = &w->node[i];
        if (n->kind != kind) continue;
        if (n->id == id && n->short_id == short_id) return i;
        if (kind == LS_LW_MESHCORE && (n->short_id || short_id) && n->id >> 24 == id >> 24) {
            if (!short_id) { n->id = id; n->short_id = false; }             /* its advert gives the rest */
            return i;
        }
    }
    int at = w->nnode;
    if (at < LS_LW_NODES) w->nnode++;
    else {                                      /* the one silent longest goes, and what was drawn to it */
        at = 0;
        for (int i = 1; i < LS_LW_NODES; i++) if (w->node[i].us < w->node[at].us) at = i;
        int keep = 0;
        for (int k = 0; k < w->nlink; k++) if (w->link[k].a != at && (w->link[k].to_all || w->link[k].b != at)) w->link[keep++] = w->link[k];
        w->nlink = keep;
    }
    ls_lw_node_t *n = &w->node[at];
    memset(n, 0, sizeof(*n));
    n->id = id; n->kind = (uint8_t)kind; n->short_id = short_id; n->hops = -1; n->us = us;
    n->rssi = n->best = -200;
    return at;
}
static void link_to(ls_lw_watch_t *w, int a, int b, bool all, int64_t us)
{
    if (!all && a == b) return;
    int at = -1, old = 0;
    for (int i = 0; i < w->nlink; i++) {
        const ls_lw_link_t *l = &w->link[i];
        if (l->a == a && l->to_all == all && (all || l->b == b)) { at = i; break; }
        if (l->us < w->link[old].us) old = i;
    }
    if (at < 0) {
        at = w->nlink < LS_LW_LINKS ? w->nlink++ : old;
        w->link[at] = (ls_lw_link_t){ .a = (uint8_t)a, .b = (uint8_t)(all ? a : b), .to_all = all };
    }
    w->link[at].n++;
    w->link[at].us = us;
}
/* Every transmitter's crystal is a little off by its own amount. An id that
   comes back far from where it was is another radio using that id. */
static void crystal(ls_lw_node_t *n, int32_t fei)
{
    const float x = (float)fei;
    n->fei = fei;
    if (n->nfei >= 3 && fabsf(x - n->mean) > 4 * ls_lw_spread(n) + 400) { n->odd++; n->flagged = true; return; }
    if (n->nfei < 60000) n->nfei++;
    const float d = x - n->mean;
    n->mean += d / n->nfei;
    n->m2 += d * (x - n->mean);
}
static void advert(ls_lw_node_t *n, const uint8_t *d, int len)
{
    if (len < 1) return;
    int i = 1;
    static const char R[] = { 0, 'C', 'R', 'O', 'S' };
    n->role = (d[0] & 15) < 5 ? R[d[0] & 15] : 0;
    if (d[0] & 0x10) {
        if (i + 8 > len) return;
        const float la = (float)(int32_t)le32(d + i) / 1e6f, lo = (float)(int32_t)le32(d + i + 4) / 1e6f;
        n->placed = fabsf(la) <= 90 && fabsf(lo) <= 180 && (la != 0 || lo != 0);
        n->lat = la; n->lon = lo;
        i += 8;
    }
    i += (d[0] & 0x20 ? 2 : 0) + (d[0] & 0x40 ? 2 : 0);
    if (!(d[0] & 0x80)) return;
    int k = 0;
    for (; i < len && k + 1 < (int)sizeof(n->name); i++) if (d[i] >= 32 && d[i] < 127) n->name[k++] = (char)d[i];
    n->name[k] = 0;
}

void ls_lw_feed(ls_lw_watch_t *w, const ls_lw_packet_t *p)
{
    const ls_lw_kind_t kind = ls_lw_kind(p);
    const uint32_t air = ls_lw_packet_air_us(p);
    w->serial++;
    w->total++;
    w->kind[kind]++;
    w->air_us += air;
    uint32_t id, to = 0;
    bool brief, to_brief, all;
    if (!ls_lw_sender(p, &id, &brief)) return;
    const int a = node_for(w, id, kind, brief, p->us);
    ls_lw_node_t *n = &w->node[a];
    n->n++;
    n->bytes += p->len;
    n->air_ms += air / 1000;
    n->us = p->us;
    const int hops = ls_lw_passed(p);
    if (hops >= 0 && (n->hops < 0 || hops < n->hops)) n->hops = (int8_t)hops;
    if (hops == 0) {
        n->straight++;
        n->rssi = p->rssi; n->snr = p->snr;
        if (p->rssi > n->best) n->best = p->rssi;
        const float v = p->rssi < -127 ? -127 : p->rssi > 20 ? 20 : p->rssi;
        n->sig[n->nsig++ % LS_LW_SIG] = (int8_t)lroundf(v);
        if (n->nsig >= 2 * LS_LW_SIG) n->nsig -= LS_LW_SIG;
        if (p->fei_ok) crystal(n, p->fei);
    }
    if (kind == LS_LW_MESHCORE && !brief) { const int at = mc_path(p, NULL, NULL, NULL) + 32 + 4 + 64; if (at < p->len) advert(n, p->data + at, p->len - at); }
    if (!target(p, &to, &to_brief, &all)) return;
    if (all) link_to(w, a, a, true, p->us);
    else {
        const int b = node_for(w, to, kind, to_brief, p->us);
        if (w->node[a].kind == kind) link_to(w, a, b, false, p->us);
    }
}

/* ---- said in words ---- */

static const char *const MC_TYPE[16] = { "request", "answer", "message", "got it", "advert", "group message", "group data", "first request",
                                         "path back", "trace", "part of more", "control", "type 12", "type 13", "type 14", "raw" };
static const char *const MC_ROUTE[4] = { "flooded in a region", "flooded", "along a known path", "known path, in a region" };
static const char *const LW_TYPE[8] = { "asks to join", "join answer", "report", "to device", "report, wants answer", "to device, wants answer", "rejoins", "proprietary" };

const char *ls_lw_node_name(const ls_lw_node_t *n, char *out, size_t len)
{
    if (n->name[0]) snprintf(out, len, "%s", n->name);
    else if (n->kind == LS_LW_MESHTASTIC) snprintf(out, len, "!%08lx", (unsigned long)n->id);
    else if (n->short_id) snprintf(out, len, "%02X..", (unsigned)(n->id >> 24));
    else snprintf(out, len, "%08lX", (unsigned long)n->id);
    return out;
}

void ls_lw_line(const ls_lw_packet_t *p, char *out, size_t n)
{
    const uint8_t *d = p->data;
    switch (ls_lw_kind(p)) {
    case LS_LW_BAD: snprintf(out, n, "damaged, %d bytes", p->len); return;
    case LS_LW_MESHTASTIC: {
        char to[12];
        if (le32(d) == 0xffffffffu) snprintf(to, sizeof(to), "all"); else snprintf(to, sizeof(to), "!%08lx", (unsigned long)le32(d));
        const int h = ls_lw_passed(p);
        if (h > 0) snprintf(out, n, "!%08lx > %s  passed on %d", (unsigned long)le32(d + 4), to, h);
        else snprintf(out, n, "!%08lx > %s%s", (unsigned long)le32(d + 4), to, h == 0 ? "  straight" : "");
        return;
    }
    case LS_LW_LORAWAN: {
        const int mt = d[0] >> 5;
        if (mt == 0 && p->len >= 23) snprintf(out, n, "%08lX%08lX asks to join", (unsigned long)le32(d + 13), (unsigned long)le32(d + 9));
        else if (mt >= 2 && mt <= 5 && p->len >= 12) snprintf(out, n, "%08lX  %s, no %u", (unsigned long)le32(d + 1), LW_TYPE[mt], le16(d + 6));
        else snprintf(out, n, "%s, %d bytes", LW_TYPE[mt], p->len);
        return;
    }
    case LS_LW_MESHCORE: {
        const int t = mc_type(p), at = mc_path(p, NULL, NULL, NULL), h = ls_lw_passed(p);
        char who[24] = "";
        if (t == MC_ADVERT && at + 32 <= p->len) {
            ls_lw_node_t q = { .id = (uint32_t)d[at] << 24 | (uint32_t)d[at + 1] << 16 | (uint32_t)d[at + 2] << 8 | d[at + 3], .kind = LS_LW_MESHCORE };
            if (at + 100 < p->len) advert(&q, d + at + 100, p->len - at - 100);
            ls_lw_node_name(&q, who, sizeof(who));
        } else if (mc_two_ends(t) && at + 2 <= p->len) snprintf(who, sizeof(who), "%02X > %02X", d[at + 1], d[at]);
        const int k = snprintf(out, n, "%s%s%s", who, who[0] ? "  " : "", MC_TYPE[t]);
        if (h > 0 && k > 0 && (size_t)k < n) snprintf(out + k, n - (size_t)k, ", passed on %d", h);
        return;
    }
    default: snprintf(out, n, "%d bytes, sync %02X%s", p->len, p->sync, p->no_crc ? ", no checksum" : "");
    }
}

int ls_lw_header(const ls_lw_packet_t *p)
{
    int h = 0;
    switch (ls_lw_kind(p)) {
    case LS_LW_MESHTASTIC: h = 16; break;
    case LS_LW_LORAWAN: { const int mt = p->data[0] >> 5; h = mt >= 2 && mt <= 5 && p->len >= 12 ? 8 + (p->data[5] & 15) : mt == 0 ? 19 : 1; break; }
    case LS_LW_MESHCORE: { const int t = mc_type(p); h = mc_path(p, NULL, NULL, NULL); h += mc_two_ends(t) ? 2 : t == MC_ADVERT ? 32 : t == MC_GROUP || t == MC_GROUP_DATA || t == MC_ANON ? 1 : 0; break; }
    default: break;
    }
    return h > p->len ? p->len : h;
}

int ls_lw_explain(const ls_lw_packet_t *p, ls_lw_field_t *out, int max)
{
    const uint8_t *d = p->data;
    const int len = p->len;
    int n = 0;
#define ROW(label, ...) do { if (n < max) { snprintf(out[n].name, sizeof(out[n].name), "%s", label); \
        snprintf(out[n].value, sizeof(out[n].value), __VA_ARGS__); n++; } } while (0)
    const ls_lw_kind_t kind = ls_lw_kind(p);
    const int h = ls_lw_passed(p);
    char t[48];
    if (p->no_crc) ROW("CHECKSUM", "none sent, may be damaged");
    switch (kind) {
    case LS_LW_BAD: ROW("WHAT", "damaged on the way"); break;
    case LS_LW_MESHTASTIC: {
        const uint8_t f = d[12];
        ROW("WHAT", "Meshtastic, encrypted, %d bytes", len - 16);
        ROW("FROM", "!%08lx", (unsigned long)le32(d + 4));
        if (le32(d) == 0xffffffffu) ROW("TO", "everyone"); else ROW("TO", "!%08lx%s", (unsigned long)le32(d), f & 8 ? ", wants an answer" : "");
        ROW("PACKET", "%08lx", (unsigned long)le32(d + 8));
        if (h == 0) ROW("HEARD", "straight from it, %u hops left", f & 7);
        else if (h > 0) ROW("HEARD", "passed on %d time%s, %u hops left", h, h == 1 ? "" : "s", f & 7);
        else ROW("HOPS LEFT", "%u", f & 7);
        if (h > 0 && d[15]) ROW("PASSED BY", "a node ending in %02x", d[15]);
        if (d[14]) ROW("NEXT HOP", "a node ending in %02x", d[14]);
        ROW("CHANNEL", "number %02X%s", d[13], f & 16 ? ", came through the internet" : "");
        break;
    }
    case LS_LW_LORAWAN: {
        const int mt = d[0] >> 5;
        ROW("WHAT", "LoRaWAN, %s", LW_TYPE[mt]);
        if (mt == 0 && len >= 23) {
            ROW("DEVICE", "%08lX%08lX", (unsigned long)le32(d + 13), (unsigned long)le32(d + 9));
            ROW("JOINS", "%08lX%08lX", (unsigned long)le32(d + 5), (unsigned long)le32(d + 1));
            ROW("TRY", "%u", le16(d + 17));
        } else if (mt >= 2 && mt <= 5 && len >= 12) {
            const uint32_t a = le32(d + 1);
            const int port = 8 + (d[5] & 15);
            ROW("DEVICE", "%08lX%s", (unsigned long)a, a >> 25 == 0x13 ? ", The Things Network" : "");
            ROW("NUMBER", "%u", le16(d + 6));
            snprintf(t, sizeof(t), "%s%s", d[5] & 0x80 ? "network picks the rate" : "fixed rate", d[5] & 0x20 ? ", answers the last" : "");
            ROW("CONTROL", "%s", t);
            if (port < len - 4) ROW("PORT", "%u, %d bytes encrypted", d[port], len - 5 - port); else ROW("PORT", "none, no data in it");
            ROW("SEAL", "%08lX", (unsigned long)le32(d + len - 4));
        }
        break;
    }
    case LS_LW_MESHCORE: {
        int c = 0, s = 1, pa = 0;
        const int at = mc_path(p, &c, &s, &pa), ty = mc_type(p);
        ROW("WHAT", "MeshCore, %s", MC_TYPE[ty]);
        ROW("SENT", "%s", MC_ROUTE[d[0] & 3]);
        if (c) {
            int k = snprintf(t, sizeof(t), "%d:", c);
            for (int i = 0; i < c && k + 8 < (int)sizeof(t); i++) { k += snprintf(t + k, sizeof(t) - (size_t)k, " "); for (int q = 0; q < s; q++) k += snprintf(t + k, sizeof(t) - (size_t)k, "%02X", d[pa + i * s + q]); }
            ROW(mc_flood(p) ? "PASSED BY" : "STILL TO GO", "%s", t);
        } else ROW("HEARD", mc_flood(p) ? "straight from its sender" : "on its last hop");
        if (ty == MC_ADVERT && at + 32 <= len) {
            ls_lw_node_t q = { 0 };
            ROW("KEY", "%02X%02X%02X%02X%02X%02X%02X%02X..", d[at], d[at + 1], d[at + 2], d[at + 3], d[at + 4], d[at + 5], d[at + 6], d[at + 7]);
            if (at + 100 < len) advert(&q, d + at + 100, len - at - 100);
            if (q.name[0]) ROW("NAME", "%s", q.name);
            if (q.role) ROW("IS A", "%s", q.role == 'C' ? "companion" : q.role == 'R' ? "repeater" : q.role == 'O' ? "room server" : "sensor");
            if (q.placed) ROW("SAYS IT IS", "%.5f %.5f", (double)q.lat, (double)q.lon);
        } else if (mc_two_ends(ty) && at + 2 <= len) { ROW("FROM", "key starting %02X", d[at + 1]); ROW("TO", "key starting %02X", d[at]); ROW("INSIDE", "%d bytes, encrypted", len - at - 2); }
        else if ((ty == MC_GROUP || ty == MC_GROUP_DATA) && at < len) ROW("CHANNEL", "number %02X, %d bytes encrypted", d[at], len - at - 1);
        else if (ty == MC_ANON && at < len) ROW("TO", "key starting %02X", d[at]);
        else ROW("INSIDE", "%d bytes", len - at);
        break;
    }
    default: ROW("WHAT", "not a network known here"); break;
    }
    ROW("ON AIR", "about %.0f ms, %d bytes", ls_lw_packet_air_us(p) / 1000.0, len);
    ROW("TUNED", "%.4f MHz SF%u %g kHz", p->hz / 1e6, p->sf, p->bw_hz / 1000.0);
    const float spare = p->snr - ls_lw_snr_floor(p->sf);
    ROW("SIGNAL", "%.0f dBm, SNR %+.1f, %.0f dB to spare", (double)p->rssi, (double)p->snr, spare < 0 ? 0.0 : (double)spare);
    if (p->fei_ok) ROW("OFFSET", "%+.2f kHz", p->fei / 1000.0);
#undef ROW
    return n;
}
