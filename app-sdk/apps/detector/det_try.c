#include "det_try.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- the things ------------------------------------------------------------- */

static det_thing_t *slot(det_things_t *m, unsigned kind, unsigned source, uint64_t entity, int64_t at)
{
    det_thing_t *t = NULL, *old = &m->t[0];
    for (int i = 0; i < DET_THINGS && !t; i++) {
        det_thing_t *x = &m->t[i];
        if (x->kind == kind && x->source == source && x->entity == entity) t = x;
        else if (old->kind && (!x->kind || x->at < old->at)) old = x;
    }
    if (!t) {
        t = old;
        memset(t, 0, sizeof(*t));
        t->kind = (uint8_t)kind;
        t->source = (uint16_t)source;
        t->entity = entity;
        t->first = at;
        t->best = -128;
        t->nearest_x10_km = DET_NO_DISTANCE;
        t->lowest_ft = INT32_MIN;
    }
    /* an aircraft is looked at every second, heard again or not */
    if (!t->count || kind != DET_THING_AIR || at - t->at > 300000) t->count++;
    t->at = at;
    return t;
}
static void level(det_thing_t *t, int rssi) { if (rssi && rssi > t->best) t->best = (int8_t)rssi; }
det_thing_t *det_things_obs(det_things_t *m, const det_obs_t *o, int64_t at)
{
    det_thing_t *t = slot(m, DET_THING_OBS, o->source, o->entity, at);
    t->u.obs = *o;
    level(t, o->rssi);
    return t;
}
det_thing_t *det_things_signal(det_things_t *m, const det_t *d, const det_signal_t *s, int64_t at)
{
    det_thing_t *t = slot(m, DET_THING_SIGNAL, s->source, det_signal_key(s), at);
    t->words = 0;
    for (unsigned i = 0; i < d->n_rules && i < 64; i++)
        if ((d->rules[i].sig_mask & DET_SIG_WORDS) && det_signal_word(&d->rules[i], s) >= 0) t->words |= UINT64_C(1) << i;
    t->u.sig = *s;
    if (s->source == DET_POCSAG) memset(t->u.sig.text, 0, sizeof(t->u.sig.text));
    level(t, s->rssi);
    return t;
}
det_thing_t *det_things_air(det_things_t *m, const det_air_t *a, int64_t at)
{
    det_thing_t *t = slot(m, DET_THING_AIR, DET_ADSB, det_air_key(a), at);
    t->u.air = *a;
    if (a->distance_x10_km < t->nearest_x10_km) t->nearest_x10_km = a->distance_x10_km;
    if (a->altitude_ft != INT32_MIN && (t->lowest_ft == INT32_MIN || a->altitude_ft < t->lowest_ft)) t->lowest_ft = a->altitude_ft;
    return t;
}
int det_things_order(const det_things_t *m, uint8_t out[DET_THINGS])
{
    int n = 0;
    for (int i = 0; i < DET_THINGS; i++) {
        if (!m->t[i].kind) continue;
        int k = n++;
        for (; k > 0 && m->t[out[k - 1]].at < m->t[i].at; k--) out[k] = out[k - 1];
        out[k] = (uint8_t)i;
    }
    return n;
}

/* ---- why ---------------------------------------------------------------------- */

static uint32_t why_obs(const det_rule_t *r, const det_obs_t *o)
{
    uint32_t m = 0;
    if (o->source == DET_DRONE_WATCH) {                 /* its rules name it alone, and take little else */
        if (r->categories && !(r->categories & (1u << DET_CAT_DRONE))) m |= DET_NO_CATEGORY;
        if (r->has_min_rssi && (!o->validated || o->rssi < r->min_rssi_dbm)) m |= DET_NO_LEVEL;
        if (r->bands) m |= DET_NO_BAND;
        if (r->sections) m |= DET_NO_SECTION;
        if (r->has_validated) m |= DET_NO_CHECKED;
        if (r->min_hits_per_min) m |= DET_NO_RATE;
        return m;
    }
    if (r->categories && (o->category >= DET_CATS || !(r->categories & (1u << o->category)))) m |= DET_NO_CATEGORY;
    if (r->bands && (o->source != DET_LORA || !(r->bands & (o->band == 868 ? 1 : 2)))) m |= DET_NO_BAND;
    if (r->has_min_rssi && o->rssi < r->min_rssi_dbm) m |= DET_NO_LEVEL;
    if (r->min_hits_per_min && (o->source != DET_LORA || o->hits_per_min < r->min_hits_per_min)) m |= DET_NO_RATE;
    if (r->sections && (o->section > 2 || !(r->sections & (1u << o->section)))) m |= DET_NO_SECTION;
    if (r->has_validated && (o->source != DET_RID || r->validated != o->validated)) m |= DET_NO_CHECKED;
    return m;
}
static uint32_t why_signal(const det_rule_t *r, const det_thing_t *t, unsigned rule)
{
    const det_signal_t *s = &t->u.sig;
    const unsigned src = s->source;
    uint32_t m = 0;
    if (r->sig_mask & DET_SIG_NUM) {
        bool hit = r->num_key == 1 ? src == DET_POCSAG : src == DET_P25;
        if (hit) {
            const uint32_t v = r->num_key == 3 ? s->b : s->a;
            hit = false;
            for (unsigned i = 0; i < r->nums; i++) hit |= r->num[i] == v;
        }
        if (!hit) m |= DET_NO_NUMBER;
    }
    const bool sub = src & (DET_REC | DET_CATCH);
    if ((r->sig_mask & DET_SIG_FREQ) && (!sub || s->a / 1000 < r->khz_lo || s->a / 1000 > r->khz_hi)) m |= DET_NO_FREQ;
    if ((r->sig_mask & DET_SIG_NOVEL) && (!sub || !(s->flag & 1))) m |= DET_NO_NOVEL;
    if ((r->sig_mask & DET_SIG_EMERG) && (!(src & (DET_P25 | DET_MESH_ALERT)) || !(s->flag & 1))) m |= DET_NO_EMERG;
    if ((r->sig_mask & DET_SIG_EVENT) && (src != DET_MESH_PEER || !(r->events & (1u << s->kind)))) m |= DET_NO_EVENT;
    if ((r->sig_mask & DET_SIG_WORDS) && (!(src & (DET_POCSAG | DET_MESH_ALERT)) || rule > 63 || !((t->words >> rule) & 1))) m |= DET_NO_WORDS;
    return m;
}
static uint32_t why_air(const det_rule_t *r, const det_air_t *a)
{
    static const struct { uint8_t bit; uint32_t no; } EACH[] = {
        {DET_AIR_SQUAWK, DET_NO_SQUAWK}, {DET_AIR_EMERG, DET_NO_EMERG}, {DET_AIR_CALL, DET_NO_CALL}, {DET_AIR_ICAO, DET_NO_ICAO},
        {DET_AIR_CAT, DET_NO_KIND}, {DET_AIR_KM, DET_NO_KM}, {DET_AIR_ALT, DET_NO_ALT}};
    if (!r->air_mask) return DET_NO_SOURCE;
    uint32_t m = 0;
    det_rule_t one = *r;                                /* the engine's own test, a condition at a time */
    for (unsigned i = 0; i < sizeof(EACH) / sizeof(*EACH); i++) {
        if (!(r->air_mask & EACH[i].bit)) continue;
        one.air_mask = EACH[i].bit;
        if (!det_air_match(&one, a)) m |= EACH[i].no;
    }
    return m;
}
static uint32_t why_rule(const det_rule_t *r, unsigned rule, const det_thing_t *t)
{
    const bool alone = t->source == DET_DRONE_WATCH || t->source == DET_ADSB;
    if (alone ? r->sources != t->source : !(r->sources & t->source)) return DET_NO_SOURCE;
    return t->kind == DET_THING_OBS ? why_obs(r, &t->u.obs) : t->kind == DET_THING_SIGNAL ? why_signal(r, t, rule) : why_air(r, &t->u.air);
}
uint32_t det_why(const det_t *d, unsigned rule, const det_thing_t *t)
{
    return rule < d->n_rules ? why_rule(&d->rules[rule], rule, t) : rule == DET_RULES || rule == DET_RULES + 1 ? 0 : DET_NO_SOURCE;
}
static int bits(uint32_t v) { int n = 0; for (; v; v &= v - 1) n++; return n; }
int det_nearest(const det_t *d, const det_thing_t *t, uint32_t *why)
{
    int best = -1, score = 999;
    bool own = false;                                   /* a drone.watch rule replaces the built-in one, on or off */
    *why = DET_NO_SOURCE;
    for (unsigned i = 0; i < d->n_rules; i++) {
        const uint32_t m = why_rule(&d->rules[i], i, t);
        if (m & DET_NO_SOURCE) continue;
        own = true;
        /* of two as near, the one that is on, then the one a measured value away */
        const int s = bits(m) * 4 + 2 * !d->rules[i].enabled + !!(m & ~(uint32_t)(DET_NO_LEVEL | DET_NO_KM | DET_NO_ALT | DET_NO_RATE));
        if (s < score) { score = s; best = (int)i; *why = m; }
    }
    if ((t->source == DET_DRONE_WATCH && !own) || (t->source == DET_MESH_ALERT && score)) {
        *why = 0;
        return t->source == DET_DRONE_WATCH ? DET_RULES : DET_RULES + 1;
    }
    return best;
}
static void km_text(char *o, size_t cap, unsigned x10, bool metric)
{
    const unsigned v = metric ? x10 : (unsigned)(x10 * 0.621371f + 0.5f);
    if (v >= 100) snprintf(o, cap, "%u", (v + 5) / 10); else snprintf(o, cap, "%u.%u", v / 10, v % 10);
}
void det_why_text(const det_t *d, unsigned rule, const det_thing_t *t, uint32_t why, bool metric, char *out, size_t cap)
{
    static const char *const SECT[3] = {"WITH YOU", "NEW", "PASSING"};
    out[0] = 0;
    if (rule >= d->n_rules || !why) return;
    const det_rule_t *r = &d->rules[rule];
    const det_obs_t *o = &t->u.obs;
    const det_air_t *a = &t->u.air;
    char w[40] = "", x[16];
    size_t n = 0;
    if (why & DET_NO_SOURCE) snprintf(out, cap, "not for this source");
    else if (why & DET_NO_CATEGORY) {
        for (unsigned i = 0; i < DET_CATS; i++)
            if ((r->categories >> i) & 1) n += (size_t)snprintf(w + n, n < sizeof(w) ? sizeof(w) - n : 0, "%s%s", n ? "/" : "", det_category_name(i));
        snprintf(out, cap, "wants %s, is %s", w, t->source == DET_DRONE_WATCH ? "DRONE" : o->category < DET_CATS ? det_category_name(o->category) : "no category");
    } else if (why & DET_NO_SECTION) {
        for (unsigned i = 0; i < 3; i++)
            if ((r->sections >> i) & 1) n += (size_t)snprintf(w + n, n < sizeof(w) ? sizeof(w) - n : 0, "%s%s", n ? "/" : "", SECT[i]);
        snprintf(out, cap, "wants %s, is %s", w, o->section < 3 ? SECT[o->section] : "neither");
    } else if (why & DET_NO_LEVEL) snprintf(out, cap, "wants %d dBm, is %d%s", r->min_rssi_dbm, o->rssi, t->source == DET_DRONE_WATCH && !o->validated ? " dB, uncalibrated" : "");
    else if (why & DET_NO_BAND) snprintf(out, cap, "wants %s MHz, is %u", r->bands == 1 ? "868" : r->bands == 2 ? "915" : "868/915", o->band);
    else if (why & DET_NO_RATE) snprintf(out, cap, "wants %u a minute, is %u", (unsigned)r->min_hits_per_min, (unsigned)o->hits_per_min);
    else if (why & DET_NO_CHECKED) snprintf(out, cap, "wants a message that %s", r->validated ? "checks out" : "does not check out");
    else if (why & DET_NO_NUMBER) snprintf(out, cap, "not %s", r->num_key == 1 ? "its capcode" : r->num_key == 2 ? "its talkgroup" : "its unit");
    else if (why & DET_NO_FREQ) snprintf(out, cap, "wants %u.%u-%u.%u MHz", (unsigned)(r->khz_lo / 1000), (unsigned)(r->khz_lo / 100 % 10), (unsigned)(r->khz_hi / 1000), (unsigned)(r->khz_hi / 100 % 10));
    else if (why & DET_NO_NOVEL) snprintf(out, cap, "wants a new pattern, this is known");
    else if (why & DET_NO_WORDS) snprintf(out, cap, "none of its words");
    else if (why & DET_NO_SQUAWK) {
        for (unsigned i = 0; i < r->air_squawks && i < 3; i++) n += (size_t)snprintf(w + n, sizeof(w) - n, "%s%04u", n ? "/" : "", r->air_squawk[i]);
        if (a->squawk) snprintf(out, cap, "wants %s, is %04u", w, a->squawk); else snprintf(out, cap, "wants %s, none sent", w);
    } else if (why & DET_NO_EMERG) snprintf(out, cap, "wants an emergency");
    else if (why & DET_NO_EVENT) snprintf(out, cap, "wants a %s node", r->events == 1 ? "new" : "lost");
    else if (why & DET_NO_CALL) snprintf(out, cap, "wants callsign %s%s", r->air_call[0], r->air_calls > 1 ? "..." : "");
    else if (why & DET_NO_ICAO) snprintf(out, cap, "not its address");
    else if (why & DET_NO_KIND) {
        unsigned i = 0;
        while (i < 15 && !((r->air_cats >> i) & 1)) i++;
        snprintf(out, cap, "wants %s, is %s", det_air_category_name(i), a->category < 0 ? "not said" : det_air_category_name((unsigned)a->category));
    } else if (why & DET_NO_KM) {
        km_text(w, sizeof(w), r->air_km * 10u, metric);
        const char *u = metric ? "km" : "mi";
        if (a->distance_x10_km == DET_NO_DISTANCE) snprintf(out, cap, "wants %s %s, no position", w, u);
        else { km_text(x, sizeof(x), a->distance_x10_km, metric); snprintf(out, cap, "wants %s %s, is %s", w, u, x); }
    } else if (a->altitude_ft == INT32_MIN) snprintf(out, cap, "wants under %d ft, none sent", (int)r->air_alt_below_ft);
    else snprintf(out, cap, "wants under %d ft, is %d", (int)r->air_alt_below_ft, (int)a->altitude_ft);
}
void det_why_brief(const det_t *d, unsigned rule, const det_thing_t *t, uint32_t why, bool metric, char *out, size_t cap)
{
    static const char *const SECT[3] = {"WITH YOU", "NEW", "PASSING"};
    out[0] = 0;
    if (rule >= d->n_rules || !why) return;
    const det_rule_t *r = &d->rules[rule];
    const det_obs_t *o = &t->u.obs;
    const det_air_t *a = &t->u.air;
    char w[16], x[16];
    if (why & DET_NO_SOURCE) snprintf(out, cap, "other source");
    else if (why & DET_NO_CATEGORY) snprintf(out, cap, "is %s", t->source == DET_DRONE_WATCH ? "DRONE" : o->category < DET_CATS ? det_category_name(o->category) : "no category");
    else if (why & DET_NO_SECTION) snprintf(out, cap, "is %s", o->section < 3 ? SECT[o->section] : "neither");
    else if (why & DET_NO_LEVEL) snprintf(out, cap, t->source == DET_DRONE_WATCH && !o->validated ? "%d dB, uncalibrated" : "%d under %d dBm", o->rssi, r->min_rssi_dbm);
    else if (why & DET_NO_BAND) snprintf(out, cap, "on %u MHz", o->band);
    else if (why & DET_NO_RATE) snprintf(out, cap, "%u of %u a minute", (unsigned)o->hits_per_min, (unsigned)r->min_hits_per_min);
    else if (why & DET_NO_CHECKED) snprintf(out, cap, "message %s", o->validated ? "checks out" : "unchecked");
    else if (why & DET_NO_NUMBER) snprintf(out, cap, "other %s", r->num_key == 1 ? "capcode" : r->num_key == 2 ? "talkgroup" : "unit");
    else if (why & DET_NO_FREQ) snprintf(out, cap, "other frequency");
    else if (why & DET_NO_NOVEL) snprintf(out, cap, "known pattern");
    else if (why & DET_NO_WORDS) snprintf(out, cap, "none of its words");
    else if (why & DET_NO_SQUAWK) snprintf(out, cap, a->squawk ? "squawk %04u" : "no squawk", a->squawk);
    else if (why & DET_NO_EMERG) snprintf(out, cap, "no emergency");
    else if (why & DET_NO_EVENT) snprintf(out, cap, "node is %s", t->u.sig.kind ? "lost" : "new");
    else if (why & DET_NO_CALL) snprintf(out, cap, "other callsign");
    else if (why & DET_NO_ICAO) snprintf(out, cap, "other address");
    else if (why & DET_NO_KIND) snprintf(out, cap, "%s", a->category < 0 ? "kind not sent" : det_air_category_name((unsigned)a->category));
    else if (why & DET_NO_KM) {
        if (a->distance_x10_km == DET_NO_DISTANCE) { snprintf(out, cap, "no position"); return; }
        km_text(w, sizeof(w), r->air_km * 10u, metric);
        km_text(x, sizeof(x), a->distance_x10_km, metric);
        snprintf(out, cap, "%s over %s %s", x, w, metric ? "km" : "mi");
    } else if (a->altitude_ft == INT32_MIN) snprintf(out, cap, "no altitude");
    else snprintf(out, cap, "%d over %d ft", (int)a->altitude_ft, (int)r->air_alt_below_ft);
}
unsigned det_wait_s(const det_t *d, unsigned rule, const det_thing_t *t, int64_t now)
{
    if (rule >= DET_RULES + 2) return 0;
    uint64_t key = t->entity;
    if (t->kind == DET_THING_AIR && rule < d->n_rules && (d->rules[rule].air_mask & (DET_AIR_SQUAWK | DET_AIR_EMERG)))
        key ^= ((uint64_t)t->u.air.squawk << 40) ^ ((uint64_t)t->u.air.emergency << 56);
    int64_t until = d->window[rule].until;
    for (int i = 0; i < DET_COOLDOWNS; i++)
        if (d->cooldown[i].until > until && d->cooldown[i].entity == key && d->cooldown[i].rule == rule) until = d->cooldown[i].until;
    return until > now ? (unsigned)((until - now + 999999) / 1000000) : 0;
}

/* ---- thresholds ------------------------------------------------------------------ */

int det_tune_kind(const det_rule_t *r)
{
    if (r->air_mask & DET_AIR_KM) return DET_TUNE_KM;
    if (r->air_mask & DET_AIR_ALT) return DET_TUNE_FT;
    return r->sources && !(r->sources & ~(DET_RID | DET_BLE | DET_WIFI | DET_LORA)) ? DET_TUNE_DBM : DET_TUNE_NONE;
}
void det_tune_range(int kind, int *lo, int *hi, int *step)
{
    *lo = kind == DET_TUNE_DBM ? DET_ANY_DBM : kind == DET_TUNE_KM ? 1 : 500;
    *hi = kind == DET_TUNE_DBM ? -20 : kind == DET_TUNE_KM ? 100 : 40000;
    *step = kind == DET_TUNE_DBM ? 2 : kind == DET_TUNE_KM ? 1 : 500;
}
int det_tune_get(const det_rule_t *r)
{
    switch (det_tune_kind(r)) {
    case DET_TUNE_KM: return r->air_km;
    case DET_TUNE_FT: return (int)r->air_alt_below_ft;
    case DET_TUNE_DBM: return r->has_min_rssi ? r->min_rssi_dbm : DET_ANY_DBM;
    default: return 0;
    }
}
void det_tune_set(det_rule_t *r, int v)
{
    const int k = det_tune_kind(r);
    if (k == DET_TUNE_KM) r->air_km = (uint16_t)(v < 1 ? 1 : v > 1000 ? 1000 : v);
    else if (k == DET_TUNE_FT) r->air_alt_below_ft = v < 0 ? 0 : v > 60000 ? 60000 : v;
    else if (k == DET_TUNE_DBM) { r->has_min_rssi = v > DET_ANY_DBM; r->min_rssi_dbm = (int8_t)(r->has_min_rssi ? (v > 0 ? 0 : v) : 0); }
}
bool det_tune_of(int kind, const det_thing_t *t, int *v)
{
    if (kind == DET_TUNE_DBM && t->kind != DET_THING_AIR && t->best != -128) { *v = t->best; return true; }
    if (t->kind != DET_THING_AIR) return false;
    if (kind == DET_TUNE_KM && t->nearest_x10_km != DET_NO_DISTANCE) { *v = (t->nearest_x10_km + 9) / 10; return true; }
    if (kind == DET_TUNE_FT && t->lowest_ft != INT32_MIN) { *v = (int)t->lowest_ft; return true; }
    return false;
}
/* The thing as it was at its strongest, nearest and lowest. */
static det_thing_t at_best(const det_thing_t *t)
{
    det_thing_t b = *t;
    if (b.kind == DET_THING_OBS && b.best != -128) b.u.obs.rssi = b.best;
    if (b.kind == DET_THING_AIR) { b.u.air.distance_x10_km = b.nearest_x10_km; b.u.air.altitude_ft = b.lowest_ft; }
    return b;
}
int det_try(const det_t *d, unsigned rule, int value, const det_things_t *m, int *others)
{
    int n = 0, all = 0;
    if (rule < d->n_rules) {
        det_rule_t r = d->rules[rule];
        const int k = det_tune_kind(&r);
        const uint32_t own = k == DET_TUNE_DBM ? DET_NO_LEVEL : k == DET_TUNE_KM ? DET_NO_KM : k == DET_TUNE_FT ? DET_NO_ALT : 0;
        det_tune_set(&r, value);
        for (int i = 0; i < DET_THINGS; i++) {
            if (!m->t[i].kind) continue;
            const det_thing_t b = at_best(&m->t[i]);
            const uint32_t w = why_rule(&r, rule, &b);
            all += !(w & ~own);
            n += !w;
        }
    }
    if (others) *others = all;
    return n;
}

/* ---- kept on the card -------------------------------------------------------------- */

void det_tuned_start(det_tuned_t *k, const det_t *d)
{
    memset(k, 0, sizeof(*k));
    for (unsigned i = 0; i < d->n_rules; i++) k->file[i] = det_tune_get(&d->rules[i]);
}
void det_tuned_keep(det_tuned_t *k, det_t *d, unsigned i, int v)
{
    if (i >= d->n_rules || det_tune_kind(&d->rules[i]) == DET_TUNE_NONE) return;
    det_tune_set(&d->rules[i], v);
    k->on[i] = det_tune_get(&d->rules[i]) != k->file[i];
    d->revision++;
}
void det_tuned_drop(det_tuned_t *k, det_t *d, unsigned i)
{
    if (i < d->n_rules && k->on[i]) det_tuned_keep(k, d, i, k->file[i]);
}
int det_tuned_read(det_tuned_t *k, det_t *d, const char *text, size_t len)
{
    int took = 0;
    for (size_t p = 0; p < len;) {
        size_t e = p;
        while (e < len && text[e] != '\n') e++;
        char line[64];
        const size_t n = e - p < sizeof(line) - 1 ? e - p : 0;      /* a longer line is none of ours */
        memcpy(line, text + p, n);
        line[n] = 0;
        p = e + 1;
        char *sp = strrchr(line, ' ');
        if (!sp) continue;
        *sp = 0;
        char *end;
        const long v = strtol(sp + 1, &end, 10);
        if (end == sp + 1 || (*end && *end != '\r')) continue;
        for (unsigned i = 0; i < d->n_rules; i++) {
            const int kind = det_tune_kind(&d->rules[i]);
            if (strcmp(d->rules[i].id, line) || kind == DET_TUNE_NONE) continue;
            int lo, hi, step;
            det_tune_range(kind, &lo, &hi, &step);
            if (v < lo || v > hi) break;
            det_tuned_keep(k, d, i, (int)v);
            took += k->on[i];
            break;
        }
    }
    return took;
}
size_t det_tuned_write(const det_tuned_t *k, const det_t *d, char *out, size_t cap)
{
    size_t n = 0;
    out[0] = 0;
    for (unsigned i = 0; i < d->n_rules; i++) {
        if (!k->on[i]) continue;
        const int m = snprintf(out + n, cap - n, "%s %d\n", d->rules[i].id, det_tune_get(&d->rules[i]));
        if (m < 0 || (size_t)m >= cap - n) { out[n] = 0; break; }
        n += (size_t)m;
    }
    return n;
}
