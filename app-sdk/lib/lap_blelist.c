/* A Bluetooth LE device list that stays usable in a busy room: see
   lap_blelist.h. */
#include "lap_blelist.h"
#include <string.h>

/* ---- what an advert says ---------------------------------------------------------------------- */

/* Kinds by how much they say: a tracker beats audio beats a wearable, and
   so on down to unknown. */
static const uint8_t rank[LAP_BL_KINDS] = {
    [LAP_BL_K_UNKNOWN] = 0, [LAP_BL_K_OTHER] = 1, [LAP_BL_K_BEACON] = 2, [LAP_BL_K_PHONE] = 3,
    [LAP_BL_K_WEAR] = 4, [LAP_BL_K_AUDIO] = 5, [LAP_BL_K_TRACKER] = 6,
};
static void kind(lap_bl_ad_t *o, uint8_t k)
{
    if (rank[k] > rank[o->kind]) o->kind = k;
}
#define MIX(h, b) ((h) = ((h) ^ (uint8_t)(b)) * 16777619u)

/* A 16-bit service, listed or carrying data (v may be NULL). */
static void by_service(lap_bl_ad_t *o, uint16_t u, const uint8_t *v, size_t n)
{
    switch (u) {
    case 0xFEED: case 0xFEEC:               /* Tile */
    case 0xFD5A:                            /* Samsung SmartTag */
    case 0xFE33: case 0xFE65:               /* Chipolo */
    case 0xFCB2:                            /* unwanted-tracking (DULT) */
        kind(o, LAP_BL_K_TRACKER); break;
    case 0xFE2C:                            /* Google Fast Pair: earbuds, speakers */
    case 0x184E: case 0x184F: case 0x1850: case 0x1853: case 0x1854: case 0x1844:  /* LE Audio, hearing access, volume */
        kind(o, LAP_BL_K_AUDIO); break;
    case 0x180D: case 0x1814: case 0x1816: case 0x1822:     /* heart rate, running, cycling, pulse oximeter */
    case 0xFEE0: case 0xFEE1:               /* Huami (Mi Band, Amazfit) */
        kind(o, LAP_BL_K_WEAR); break;
    case 0xFEF3:                            /* Google (Android nearby) */
        kind(o, LAP_BL_K_PHONE); break;
    case 0xFEAA:                            /* Eddystone; frames 0x40/0x41 are Find My Device tags */
        kind(o, v && n && (v[0] == 0x40 || v[0] == 0x41) ? LAP_BL_K_TRACKER : LAP_BL_K_BEACON); break;
    default: break;
    }
}
static void by_look(lap_bl_ad_t *o, uint16_t look)
{
    switch (look >> 6) {
    case 1: kind(o, LAP_BL_K_PHONE); break;
    case 3: case 13: case 17: case 18: case 49: case 81: kind(o, LAP_BL_K_WEAR); break;     /* watch, heart rate, running, cycling, oximeter, outdoor */
    case 8: case 9: kind(o, LAP_BL_K_TRACKER); break;                                         /* tag, keyring */
    case 33: case 34: case 37: case 41: kind(o, LAP_BL_K_AUDIO); break;                       /* audio sink, source, wearable audio, hearing aid */
    default: break;
    }
}
/* Manufacturer data: the maker's sub-type and the record's length make the
   shape; the bytes after them change from advert to advert, so they stay out. */
static void maker(lap_bl_ad_t *o, uint32_t *h, const uint8_t *v, size_t n)
{
    switch (o->company) {
    case 0x004C:                            /* Apple: a run of continuity type/length records */
        for (size_t k = 0; k + 2 <= n;) {
            const uint8_t t = v[k], l = v[k + 1];
            if (k + 2u + l > n) break;
            MIX(*h, t); MIX(*h, l);
            if (!o->sub) o->sub = t;
            if (t == 0x12) kind(o, LAP_BL_K_TRACKER);                   /* Find My, away from its owner */
            else if (t == 0x07) kind(o, LAP_BL_K_AUDIO);                /* proximity pairing: AirPods, Beats */
            else if (t == 0x02 && l == 0x15) kind(o, LAP_BL_K_BEACON);  /* iBeacon */
            else if (t == 0x0B) kind(o, LAP_BL_K_WEAR);                 /* watch on the wrist */
            else if (t == 0x05 || (t >= 0x0C && t <= 0x10)) kind(o, LAP_BL_K_PHONE);   /* AirDrop, handoff, tethering, nearby */
            k += 2u + l;
        }
        break;
    case 0x0006:                            /* Microsoft: scenario, then the device type in five bits */
        if (n >= 2) {
            const uint8_t dev = v[1] & 0x1F;
            MIX(*h, v[0]); MIX(*h, dev);
            o->sub = dev;
            if (dev == 6 || dev == 8 || dev == 11) kind(o, LAP_BL_K_PHONE);
        }
        break;
    case 0x0087: case 0x006B: case 0x0157:  /* Garmin, Polar, Huami */
        MIX(*h, n); kind(o, LAP_BL_K_WEAR); break;
    case 0x009E:                            /* Bose */
        MIX(*h, n); kind(o, LAP_BL_K_AUDIO); break;
    default:
        MIX(*h, n);
        if (n) { MIX(*h, v[0]); o->sub = v[0]; }
        if (n >= 2 && v[0] == 0xBE && v[1] == 0xAC) kind(o, LAP_BL_K_BEACON);     /* AltBeacon */
        break;
    }
}

bool lap_bl_parse(const uint8_t *ad, size_t n, lap_bl_ad_t *o)
{
    memset(o, 0, sizeof(*o));
    o->company = 0xFFFF;
    uint32_t h = 2166136261u;
    bool any = false, ok = true;
    for (size_t j = 0; j < n;) {
        const size_t len = ad[j];
        if (!len) break;                    /* padding: the rest is zero */
        if (j + 1 + len > n) { ok = false; break; }
        const uint8_t type = ad[j + 1], *v = ad + j + 2;
        const size_t vl = len - 1;
        MIX(h, type);
        switch (type) {
        case 0x01: if (vl) MIX(h, v[0]); break;
        case 0x02: case 0x03:
            for (size_t k = 0; k + 1 < vl; k += 2) {
                const uint16_t u = (uint16_t)(v[k] | v[k + 1] << 8);
                MIX(h, v[k]); MIX(h, v[k + 1]);
                if (!o->svc) o->svc = u;
                by_service(o, u, NULL, 0);
                any = true;
            }
            break;
        case 0x04: case 0x05: case 0x06: case 0x07:
            for (size_t k = 0; k < vl; k++) MIX(h, v[k]);
            any = true;
            break;
        case 0x08: case 0x09:
            if (vl && (type == 0x09 || o->name_type != 0x09)) {
                size_t m = vl < sizeof(o->name) - 1 ? vl : sizeof(o->name) - 1;
                for (size_t k = 0; k < m; k++) o->name[k] = v[k] >= 32 && v[k] < 127 ? (char)v[k] : '.';
                o->name[m] = 0;
                o->name_type = type;
            }
            for (size_t k = 0; k < vl; k++) MIX(h, v[k]);
            any = true;
            break;
        case 0x0A: if (vl) MIX(h, v[0]); break;
        case 0x16:
            if (vl >= 2) {
                const uint16_t u = (uint16_t)(v[0] | v[1] << 8);
                MIX(h, v[0]); MIX(h, v[1]); MIX(h, vl);
                if (u == 0xFEAA && vl >= 3) MIX(h, v[2]);   /* Eddystone frame type */
                if (!o->svc) o->svc = u;
                by_service(o, u, v + 2, vl - 2);
                any = true;
            }
            break;
        case 0x20: case 0x21:
            for (size_t k = 0; k < vl && k < (type == 0x20 ? 4u : 16u); k++) MIX(h, v[k]);
            MIX(h, vl);
            any = true;
            break;
        case 0x19:
            if (vl >= 2) {
                o->look = (uint16_t)(v[0] | v[1] << 8);
                MIX(h, v[0]); MIX(h, v[1]);
                by_look(o, o->look);
                any = true;
            }
            break;
        case 0xFF:
            if (vl >= 2) {
                o->company = (uint16_t)(v[0] | v[1] << 8);
                MIX(h, v[0]); MIX(h, v[1]);
                maker(o, &h, v + 2, vl - 2);
                any = true;
            }
            break;
        default: MIX(h, vl); break;
        }
        j += len + 1;
    }
    if (o->kind == LAP_BL_K_UNKNOWN && (any || o->name[0])) o->kind = LAP_BL_K_OTHER;
    o->fp = h ? h : 1;
    return ok;
}

int lap_bl_ad_clean(const uint8_t *in, size_t n, uint8_t out[LAP_BL_AD])
{
    size_t o = 0;
    for (size_t j = 0; j < n;) {
        const size_t len = in[j];
        if (!len || j + 1 + len > n || o + 1 + len > LAP_BL_AD) break;
        memcpy(out + o, in + j, len + 1);
        o += len + 1;
        j += len + 1;
    }
    return (int)o;
}

/* ---- the table -------------------------------------------------------------------------------- */

void lap_bl_init(lap_bl_t *L)
{
    memset(L, 0, sizeof(*L));
    L->age_ms = 60000;
    L->dirty = true;
}
static bool rotates(const uint8_t addr[6], uint8_t type) { return (type & 1) && (addr[5] & 0xC0) != 0xC0; }

int lap_bl_find(const lap_bl_t *L, const uint8_t addr[6], uint8_t type)
{
    for (int i = 0; i < LAP_BL_MAX; i++) {
        if (!L->used[i]) continue;
        const lap_bl_row_t *r = &L->row[i];
        if (r->type != (type & 1)) continue;
        if (!memcmp(r->addr, addr, 6)) return i;
        for (int k = 0; k < LAP_BL_ADDRS; k++) if (r->ring[k].last && !memcmp(r->ring[k].a, addr, 6)) return i;
    }
    return -1;
}
/* Note an address on its row: true when the row had not heard it. */
static bool ring_note(lap_bl_row_t *r, const uint8_t addr[6], uint32_t now)
{
    int old = 0;
    const uint32_t t = now ? now : 1;
    for (int k = 0; k < LAP_BL_ADDRS; k++) {
        if (r->ring[k].last && !memcmp(r->ring[k].a, addr, 6)) { r->ring[k].last = t; return false; }
        if (!r->ring[k].last) { old = k; break; }
        if (r->ring[k].last < r->ring[old].last) old = k;
    }
    memcpy(r->ring[old].a, addr, 6);
    r->ring[old].last = t;
    r->naddr++;
    return true;
}
static void drop(lap_bl_t *L, int s)
{
    L->used[s] = false;
    int k = 0;
    for (int i = 0; i < L->nord; i++) if (L->ord[i] != s) L->ord[k++] = L->ord[i];
    L->nord = k;
    L->dirty = true;
}
int lap_bl_count(const lap_bl_t *L) { return L->nord; }

int lap_bl_heard(lap_bl_t *L, const uint8_t addr[6], uint8_t type, int rssi, const uint8_t *ad, size_t n,
                 bool scan_response, uint32_t now, int pick, bool *made)
{
    bool fresh = false;
    if (made) *made = false;
    type &= 1;
    L->adverts++;
    const uint32_t sec = now / 1000u;
    if (sec != L->rate_sec) { L->rate_last = sec == L->rate_sec + 1 ? L->rate_now : 0; L->rate_now = 0; L->rate_sec = sec; }
    L->rate_now++;
    lap_bl_ad_t a;
    lap_bl_parse(ad, n, &a);                 /* a broken tail: what came before it still counts */
    int s = lap_bl_find(L, addr, type);
    if (s < 0 && scan_response) return -1;  /* a reply to a scan from nobody listed: its advert makes the row */
    if (s < 0 && rotates(addr, type)) {
        /* a new address that changes: the row whose advert has this shape, the one heard last */
        for (int i = 0; i < LAP_BL_MAX; i++) {
            const lap_bl_row_t *r = &L->row[i];
            if (!L->used[i] || !(r->flags & LAP_BL_F_ROTATES) || r->type != type || (r->fp != a.fp && r->fp2 != a.fp)) continue;
            if (s < 0 || r->last > L->row[s].last) s = i;
        }
        if (s >= 0) L->merged++;
    }
    if (s < 0) {
        if (L->hold) { L->held_out++; return -1; }
        for (int i = 0; i < LAP_BL_MAX && s < 0; i++) if (!L->used[i]) s = i;
        if (s < 0) {                          /* full: the longest unheard goes, never the pick */
            for (int i = 0; i < LAP_BL_MAX; i++)
                if (i != pick && (s < 0 || L->row[i].last < L->row[s].last)) s = i;
            if (s < 0) { L->held_out++; return -1; }
            drop(L, s);
            L->evicted++;
        }
        lap_bl_row_t *r = &L->row[s];
        memset(r, 0, sizeof(*r));
        memcpy(r->addr, addr, 6);
        r->type = type;
        r->company = 0xFFFF;
        r->flags = rotates(addr, type) ? LAP_BL_F_ROTATES : 0;
        r->fp = a.fp;
        r->first = now;
        r->seq = ++L->seq;
        r->avg = (int16_t)(rssi * 16);
        L->used[s] = true;
        L->ord[L->nord++] = (int16_t)s;   /* new rows join at the bottom until the next sort */
        L->dirty = true;
        fresh = true;
        if (made) *made = true;
    }
    lap_bl_row_t *r = &L->row[s];
    ring_note(r, addr, now);
    memcpy(r->addr, addr, 6);
    r->rssi = (int8_t)(rssi < -128 ? -128 : rssi > 127 ? 127 : rssi);
    if (!fresh) r->avg = (int16_t)(r->avg + (rssi * 16 - r->avg) / 4);
    r->last = now;
    r->count++;
    /* its own name: a complete one wins over a short one, so the two never take turns */
    if (a.name_type && (a.name_type == 0x09 || !(r->flags & LAP_BL_F_FULLNAME)) && strcmp(a.name, r->name))
        memcpy(r->name, a.name, sizeof(r->name));
    if (a.name_type == 0x09) r->flags |= LAP_BL_F_FULLNAME;
    if (a.company != 0xFFFF) { r->company = a.company; r->sub = a.sub; }
    if (a.svc) r->svc = a.svc;
    if (a.look) r->look = a.look;
    if (rank[a.kind] > rank[r->kind]) r->kind = a.kind;
    if (scan_response) r->rsp_len = (uint8_t)lap_bl_ad_clean(ad, n, r->rsp);
    else {
        r->adv_len = (uint8_t)lap_bl_ad_clean(ad, n, r->adv);
        if (a.fp != r->fp) r->fp2 = a.fp;
    }
    return s;
}

void lap_bl_touch(lap_bl_t *L, uint32_t now) { L->touched = now ? now : 1; }
void lap_bl_dirty(lap_bl_t *L) { L->dirty = true; }

int lap_bl_live(const lap_bl_row_t *r, uint32_t now)
{
    int n = 0;
    for (int k = 0; k < LAP_BL_ADDRS; k++) n += r->ring[k].last && now - r->ring[k].last < LAP_BL_LIVE_MS;
    return n;
}
bool lap_bl_is_new(const lap_bl_row_t *r, uint32_t now) { return now - r->first < LAP_BL_NEW_MS; }

static const char *label_of(const lap_bl_t *L, const lap_bl_row_t *r, char *buf, size_t cap)
{
    const char *t = L->label ? L->label(r, buf, cap) : NULL;
    return t ? t : r->name;
}
bool lap_bl_wanted(const lap_bl_t *L, const lap_bl_row_t *r)
{
    if (L->kinds && !(L->kinds & (1u << r->kind))) return false;
    if (L->strong && r->avg < LAP_BL_STRONG * 16) return false;
    if (L->named && !r->name[0]) {
        char b[LAP_BL_NAME + 8];
        const char *t = label_of(L, r, b, sizeof(b));
        if (!t || !t[0] || t[0] == '(') return false;          /* a guess in brackets is not a name */
    }
    return true;
}

static bool before(const lap_bl_t *L, int a, int b)
{
    const lap_bl_row_t *x = &L->row[a], *y = &L->row[b];
    switch (L->sort) {
    case LAP_BL_SORT_NEW: return x->first > y->first;
    case LAP_BL_SORT_NAME: return strcmp(L->key[a], L->key[b]) < 0;
    default: return x->avg > y->avg + LAP_BL_HYST * 16;
    }
}
static void sort_rows(lap_bl_t *L)
{
    if (L->sort == LAP_BL_SORT_NAME)
        for (int i = 0; i < L->nord; i++) {
            const int s = L->ord[i];
            char b[LAP_BL_NAME + 8];
            const char *t = label_of(L, &L->row[s], b, sizeof(b));
            char *k = L->key[s];
            size_t o = 0;
            if (!t || !t[0]) k[o++] = 0x7F;                 /* nothing to go on: last */
            else {
                if (t[0] == '(') { k[o++] = '~'; t++; }     /* guesses after names */
                for (; *t && o < sizeof(L->key[0]) - 1; t++) k[o++] = (char)(*t >= 'A' && *t <= 'Z' ? *t + 32 : *t);
            }
            k[o] = 0;
        }
    /* insertion sort from the order shown: stable, and a row moves only
       when it is clearly ahead */
    for (int i = 1; i < L->nord; i++) {
        const int16_t x = L->ord[i];
        int j = i;
        while (j > 0 && before(L, x, L->ord[j - 1])) { L->ord[j] = L->ord[j - 1]; j--; }
        L->ord[j] = x;
    }
}

bool lap_bl_tick(lap_bl_t *L, uint32_t now, int pick)
{
    const bool settled = !L->hold && (!L->touched || now - L->touched >= LAP_BL_SETTLE_MS);
    if (settled && L->age_ms)
        for (int i = 0; i < LAP_BL_MAX; i++)
            if (L->used[i] && i != pick && now - L->row[i].last > L->age_ms) drop(L, i);
    if (settled && (!L->sorted || now - L->sorted >= LAP_BL_SORT_MS)) {
        int16_t was[LAP_BL_MAX];
        memcpy(was, L->ord, sizeof(was));
        sort_rows(L);
        L->sorted = now ? now : 1;
        if (memcmp(was, L->ord, (size_t)L->nord * sizeof(L->ord[0]))) L->dirty = true;
    }
    if (!L->dirty && L->viewed && now - L->viewed < 250u) return false;
    int16_t v[LAP_BL_MAX];
    int n = 0;
    for (int i = 0; i < L->nord; i++) if (lap_bl_wanted(L, &L->row[L->ord[i]])) v[n++] = L->ord[i];
    const bool changed = n != L->nview || memcmp(v, L->view, (size_t)n * sizeof(v[0]));
    memcpy(L->view, v, (size_t)n * sizeof(v[0]));
    L->nview = n;
    L->viewed = now ? now : 1;
    L->dirty = false;
    return changed;
}

int lap_bl_view_index(const lap_bl_t *L, int slot)
{
    for (int i = 0; i < L->nview; i++) if (L->view[i] == slot) return i;
    return -1;
}

const char *lap_bl_kind_word(int k)
{
    static const char *const w[LAP_BL_KINDS] = {"unknown", "tracker", "phone", "audio", "wearable", "beacon", "other"};
    return k >= 0 && k < LAP_BL_KINDS ? w[k] : "?";
}
char lap_bl_kind_letter(int k) { return k > 0 && k < LAP_BL_KINDS ? "?TPAWBO"[k] : '?'; }
const char *lap_bl_sort_word(int s) { return s == LAP_BL_SORT_NEW ? "NEWEST" : s == LAP_BL_SORT_NAME ? "NAME" : "SIGNAL"; }
