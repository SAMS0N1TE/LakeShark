/* See rt_engine.h. */
#include "rt_engine.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#define SEEN_HITS     2             /* a single stray packet starts nothing */
#define BLE_GONE_S    60
#define WIFI_GONE_S   120           /* scans are 30 s apart and miss one now and then */
#define DETECT_GONE_S 120
#define MOVED_M       400.0         /* "moving": a quarter of a mile with you */
#define REST_MS       5000          /* between runs of a rule with no COOLDOWN */
#define FIRING_MS     1000
#define ASK_MS        30000
#define LATE_MS       30000         /* a step that never answers has failed */
#define FIX_OLD_MS    600000
#define PRESS_OLD_MS  5400000           /* a weather station sends every 5 to 30 min */
#define NODE_BACK_S   1800
#define DEAF_MS       90000         /* a source quiet this long isn't listening */

bool rt_h12;
void rt_clock(char *out, size_t cap, int m)
{
    const int h = m / 60 % 24;
    if (rt_h12) snprintf(out, cap, "%d:%02d%c", (h + 11) % 12 + 1, m % 60, h < 12 ? 'a' : 'p');
    else snprintf(out, cap, "%02d:%02d", h, m % 60);
}
const char *rt_outcome_word(int o)
{
    static const char *const W[RT_OUTCOMES] = { "", "RAN", "FAILED", "ELSE", "ENDED", "HELD", "RESTING", "HOURS",
                                                "BUSY", "ASKED", "SKIPPED", "TOO LATE" };
    return o >= 0 && o < RT_OUTCOMES ? W[o] : "";
}

/* ----------------------------------------------------------------- words -- */

bool rt_has(const char *hay, const char *needle)
{
    if (!needle[0]) return false;
    for (; *hay; hay++) {
        int i = 0;
        while (needle[i] && hay[i] && tolower((unsigned char)hay[i]) == tolower((unsigned char)needle[i])) i++;
        if (!needle[i]) return true;
    }
    return false;
}

bool rt_named(const char *p, const char *s)
{
    const char *star = NULL, *back = NULL;
    while (*s) {
        if (*p == '*') { star = p++; back = s; }
        else if (tolower((unsigned char)*p) == tolower((unsigned char)*s)) { p++; s++; }
        else if (star) { p = star + 1; s = ++back; }
        else return false;
    }
    while (*p == '*') p++;
    return !*p;
}

double rt_far_m(double lat1, double lon1, double lat2, double lon2)
{
    double dlon = lon2 - lon1;
    if (dlon > 180) dlon -= 360;
    if (dlon < -180) dlon += 360;
    const double k = 111194.9, mid = (lat1 + lat2) * 0.5 * 0.017453292519943295;
    const double y = (lat2 - lat1) * k, x = dlon * k * cos(mid);
    return sqrt(x * x + y * y);
}

/* "0.4 mi", "300 ft", "2.1 km". */
static void far_words(const rt_engine_t *e, double m, char *out, size_t cap)
{
    if (e->metric) {
        if (m < 1000) snprintf(out, cap, "%d m", (int)m);
        else snprintf(out, cap, "%d.%d km", (int)(m / 1000), (int)(m / 100) % 10);
    } else {
        const double mi = m / 1609.344;
        if (mi < 0.2) snprintf(out, cap, "%d ft", (int)(m / 0.3048));
        else snprintf(out, cap, "%d.%d mi", (int)mi, (int)(mi * 10) % 10);
    }
}

static void span_words(int64_t s, char *out, size_t cap)
{
    if (s < 0) s = 0;
    if (s < 100) snprintf(out, cap, "%ds", (int)s);
    else if (s < 6000) snprintf(out, cap, "%dm", (int)((s + 30) / 60));
    else snprintf(out, cap, "%dh %02dm", (int)(s / 3600), (int)(s / 60 % 60));
}

/* ----------------------------------------------------------------- facts -- */

static int minute_of(const rt_now_t *t) { return t->local_s > 0 ? (int)(t->local_s % 86400 / 60) : -1; }
static bool within(int a, int b, int m) { return a < b ? m >= a && m < b : m >= a || m < b; }
static const rt_place_t *place_of(const rt_engine_t *e, const char *name)
{
    for (int i = 0; i < e->places; i++) if (!strcmp(e->place[i].name, name)) return &e->place[i];
    return NULL;
}
bool rt_engine_var(const rt_engine_t *e, const char *name)
{
    for (int i = 0; i < RT_VARS; i++) if (!strcmp(e->var[i].name, name)) return e->var[i].on;
    return false;
}
static bool listening(const rt_engine_t *e, int src) { return e->alive_ms[src] && e->now.ms - e->alive_ms[src] < DEAF_MS; }

static int find_stmt(const rt_slot_t *s, int kind) { return rt_find(&s->r, kind); }
static const rt_stmt_t *when_of(const rt_slot_t *s)
{
    const int i = find_stmt(s, RT_WHEN);
    return i < 0 ? NULL : &s->r.st[i];
}
static bool live(const rt_slot_t *s) { return s->used && !s->bad && rt_enabled(&s->r); }

/* One state, whether as a trigger or a condition. `held`: it was true, so the
   edge to leave it sits a little further out. */
static rt_truth_t state_of(const rt_engine_t *e, const rt_slot_t *s, int i, bool held, char *f, size_t cap)
{
    const rt_stmt_t *q = &s->r.st[i];
    char a[24];
    const int now = minute_of(&e->now);
    if (cap) f[0] = 0;
    switch (q->verb) {
    case RT_V_TIME_BETWEEN: case RT_V_DAY: case RT_V_TIME_AT: case RT_V_TIME_EVERY:
        if (now < 0) { snprintf(f, cap, "the clock isn't set"); return RT_UNKNOWN; }
        if (q->verb == RT_V_DAY) {
            static const char *const D[7] = { "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday" };
            const int d = (int)((e->now.local_s / 86400 + 4) % 7);
            snprintf(f, cap, "it is %s", D[d]);
            return q->n[0].v & (1 << d) ? RT_TRUE : RT_FALSE;
        }
        char at[16];
        rt_clock(at, sizeof(at), now);
        snprintf(f, cap, "it is %s", at);
        return q->verb == RT_V_TIME_BETWEEN && within(q->n[0].v, q->n[1].v, now) ? RT_TRUE : RT_FALSE;
    case RT_V_BATT_BELOW: case RT_V_BATT_ABOVE: {
        if (!e->have_batt) { snprintf(f, cap, "no battery reading"); return RT_UNKNOWN; }
        snprintf(f, cap, "battery is %d%%", e->percent);
        const int lim = q->n[0].v / 10;
        if (q->verb == RT_V_BATT_BELOW) return e->percent < lim + (held ? 3 : 0) ? RT_TRUE : RT_FALSE;
        return e->percent > lim - (held ? 3 : 0) ? RT_TRUE : RT_FALSE;
    }
    case RT_V_CHARGING:
        if (!e->have_batt) { snprintf(f, cap, "no battery reading"); return RT_UNKNOWN; }
        snprintf(f, cap, e->charging ? "on charge" : "not on charge");
        return e->charging ? RT_TRUE : RT_FALSE;
    case RT_V_CARD_IN:
        if (e->card < 0) return RT_UNKNOWN;
        snprintf(f, cap, e->card ? "the card is in" : "no card");
        return e->card ? RT_TRUE : RT_FALSE;
    case RT_V_CARD_FREE: {
        if (e->space < 0) { snprintf(f, cap, e->card ? "the card isn't measured yet" : "no card"); return RT_UNKNOWN; }
        snprintf(f, cap, "%d.%d%% of the card is free", e->space / 10, e->space % 10);
        return e->space < q->n[0].v + (held ? 10 : 0) ? RT_TRUE : RT_FALSE;
    }
    case RT_V_PRESS_FALL: {
        if (!e->presses || e->now.ms - e->press_ms > PRESS_OLD_MS) { snprintf(f, cap, "no pressure reading"); return RT_UNKNOWN; }
        const int64_t span = (int64_t)rt_secs(&q->n[1]) * 1000;
        int32_t top = e->press_now;
        int64_t at = e->press_ms;
        for (int k = 0; k < e->presses; k++)
            if (e->now.ms - e->press[k].ms <= span && e->press[k].v > top) { top = e->press[k].v; at = e->press[k].ms; }
        const int d = (int)(top - e->press_now);
        if (d) { span_words((e->press_ms - at) / 1000, a, sizeof(a)); snprintf(f, cap, "%s is down %d.%dmb in %s", e->station_name, d / 10, d % 10, a); }
        else snprintf(f, cap, "%s isn't falling, %d.%dmb", e->station_name, (int)(e->press_now / 10), (int)(e->press_now % 10));
        return d * 2 >= q->n[0].v * (held ? 1 : 2) ? RT_TRUE : RT_FALSE;
    }
    case RT_V_WIFI_JOINED:
        if (!e->joined) { snprintf(f, cap, "not on Wi-Fi"); return RT_FALSE; }
        snprintf(f, cap, "on %s", e->ssid);
        return q->by == RT_BY_NAME && rt_named(q->text, e->ssid) ? RT_TRUE : RT_FALSE;
    case RT_V_GPS_SPEED: {
        if (!e->have_fix || e->now.ms - e->fix_ms > 30000) { snprintf(f, cap, "no GPS fix"); return RT_UNKNOWN; }
        const float lim = rt_kmh(&q->n[0]);
        snprintf(f, cap, "going %d %s", (int)(e->metric ? e->kmh : e->kmh / 1.609344f), e->metric ? "km/h" : "mph");
        return e->kmh > lim * (held ? 0.85f : 1.0f) ? RT_TRUE : RT_FALSE;
    }
    case RT_V_INSIDE: case RT_V_GPS_ENTER: case RT_V_GPS_EXIT: {
        const rt_place_t *p = place_of(e, q->text);
        if (!p) { snprintf(f, cap, "no place named %s", q->text); return RT_UNKNOWN; }
        if (!e->have_fix || e->now.ms - e->fix_ms > FIX_OLD_MS) { snprintf(f, cap, "no GPS fix"); return RT_UNKNOWN; }
        const double d = rt_far_m(p->lat, p->lon, e->lat, e->lon), r = rt_metres(&p->r);
        far_words(e, d, a, sizeof(a));
        snprintf(f, cap, "%s is %s away", q->text, a);
        const bool in = d <= (held ? r * 1.15 + 30 : r);
        return (q->verb == RT_V_GPS_EXIT ? !in : in) ? RT_TRUE : RT_FALSE;
    }
    case RT_V_WIFI_VISIBLE: case RT_V_BLE_NEAR: {
        const int src = q->verb == RT_V_BLE_NEAR ? RT_S_BLE : RT_S_WIFI;
        if (!listening(e, src)) { snprintf(f, cap, src == RT_S_BLE ? "Bluetooth isn't listening" : "Wi-Fi isn't scanning"); return RT_UNKNOWN; }
        const int64_t ago = (e->listen[src] - s->see[i].ms) / 1000;
        if (!s->see[i].hits) { snprintf(f, cap, "%s not seen", q->text); return RT_FALSE; }
        span_words(ago, a, sizeof(a));
        snprintf(f, cap, "%.32s seen %s ago", q->text, a);
        return ago <= (src == RT_S_BLE ? BLE_GONE_S : WIFI_GONE_S) ? RT_TRUE : RT_FALSE;
    }
    case RT_V_APP_IS:
        snprintf(f, cap, "%s is open", e->app[0] ? e->app : "HOME");
        return !strcmp(q->text, e->app[0] ? e->app : "home") ? RT_TRUE : RT_FALSE;
    case RT_V_VAR_IS: {
        const bool on = rt_engine_var(e, q->text);
        snprintf(f, cap, "%s is %s", q->text, on ? "on" : "off");
        return on == (q->n[0].v != 0) ? RT_TRUE : RT_FALSE;
    }
    default: return RT_FALSE;
    }
}

rt_truth_t rt_engine_truth(const rt_engine_t *e, int slot, int stmt, char *fact, size_t cap)
{
    const rt_slot_t *s = &e->slot[slot];
    char own[4];
    if (!cap) { fact = own; cap = sizeof(own); }
    fact[0] = 0;
    if (slot < 0 || slot >= RT_ROUTINES || stmt < 0 || stmt >= s->r.lines) return RT_UNKNOWN;
    const rt_stmt_t *q = &s->r.st[stmt];
    if (q->kind == RT_WHEN) {
        rt_truth_t t = s->level ? RT_TRUE : RT_FALSE;
        switch (q->verb) {
        case RT_V_BLE_SEEN: case RT_V_BLE_GONE: case RT_V_WIFI_SEEN: case RT_V_WIFI_GONE: case RT_V_DETECT: {
            const bool wifi = q->verb == RT_V_WIFI_SEEN || q->verb == RT_V_WIFI_GONE;
            if (!listening(e, wifi ? RT_S_WIFI : RT_S_BLE)) { snprintf(fact, cap, wifi ? "Wi-Fi isn't scanning" : "Bluetooth isn't listening"); return s->level ? RT_TRUE : RT_UNKNOWN; }
            int n = 0;
            for (int i = 0; i < RT_CANDS; i++) n += s->cand[i].key != 0;
            if (n) snprintf(fact, cap, n == 1 ? "in range now" : "%d in range now", n);
            else snprintf(fact, cap, "none in range");
            return t;
        }
        case RT_V_AIR_WITHIN: case RT_V_AIR_SQUAWK:
            if (!listening(e, RT_S_AIR)) { snprintf(fact, cap, "ADS-B isn't running"); return RT_UNKNOWN; }
            if (q->verb == RT_V_AIR_WITHIN && q->opts & 2 && !place_of(e, q->text)) { snprintf(fact, cap, "no place named %s", q->text); return RT_UNKNOWN; }
            return t;
        case RT_V_GPS_EXIT: case RT_V_GPS_ENTER: case RT_V_GPS_SPEED: case RT_V_TIME_AT: case RT_V_TIME_EVERY: case RT_V_TIME_BETWEEN:
        case RT_V_BATT_ABOVE: case RT_V_BATT_BELOW: case RT_V_CHARGING: case RT_V_CARD_IN: case RT_V_WIFI_JOINED: case RT_V_CARD_FREE: case RT_V_PRESS_FALL:
            return state_of(e, s, stmt, s->level, fact, cap);
        default: return RT_FALSE;
        }
    }
    const rt_truth_t t = state_of(e, s, stmt, false, fact, cap);
    return t == RT_UNKNOWN ? t : (t == RT_TRUE) != q->negate ? RT_TRUE : RT_FALSE;
}

/* --------------------------------------------------------------- history -- */

const rt_hist_t *rt_engine_history(const rt_engine_t *e, int back)
{
    if (back < 0 || back >= RT_HISTORY || (uint32_t)back >= e->hists) return NULL;
    return &e->hist[(e->hists - 1 - (uint32_t)back) % RT_HISTORY];
}

/* The bin of this moment; those nobody wrote in between are empty. */
static rt_bin_t *bin_now(rt_slot_t *s, int64_t ms)
{
    const int64_t at = ms / RT_BIN_MS;
    if (at - s->bin_at >= RT_BINS || at < s->bin_at) { memset(s->bin, 0, sizeof(s->bin)); s->bin_at = at; }
    while (s->bin_at < at) s->bin[++s->bin_at % RT_BINS] = (rt_bin_t){ 0 };
    return &s->bin[at % RT_BINS];
}
void rt_slot_day(const rt_slot_t *s, int64_t ms, rt_bin_t out[RT_BINS])
{
    const int64_t at = ms / RT_BIN_MS;
    for (int i = 0; i < RT_BINS; i++) {
        const int64_t b = at - (RT_BINS - 1) + i;
        out[i] = b < 0 || b > s->bin_at || b <= s->bin_at - RT_BINS ? (rt_bin_t){ 0 } : s->bin[b % RT_BINS];
    }
}

static void record(rt_engine_t *e, int i, int outcome, int stmt, const char *why, const char *note)
{
    rt_slot_t *s = &e->slot[i];
    s->outcome = (uint8_t)outcome;
    rt_bin_t *b = bin_now(s, e->now.ms);
    if (outcome == RT_O_FIRED || outcome == RT_O_FAILED || outcome == RT_O_ELSE) { if (b->ran < 255) b->ran++; }
    else if (outcome >= RT_O_IF && outcome <= RT_O_SKIPPED && outcome != RT_O_ASKED && b->held < 255) b->held++;
    rt_hist_t h = { .ms = e->now.ms, .local_s = e->now.local_s, .outcome = (uint8_t)outcome, .stmt = (uint8_t)stmt,
                    .ok = s->ok, .failed = s->failed, .times = 1 };
    if (outcome >= RT_O_IF) h.ok = h.failed = 0;
    snprintf(h.name, sizeof(h.name), "%s", s->r.name);
    snprintf(h.why, sizeof(h.why), "%s", why);
    snprintf(h.note, sizeof(h.note), "%s", note);
    /* The same refusal over and over is one row with a count, so it can't
       push the real runs off the page. */
    rt_hist_t *last = e->hists ? &e->hist[(e->hists - 1) % RT_HISTORY] : NULL;
    if (last && outcome >= RT_O_IF && last->outcome == outcome && last->stmt == stmt && !strcmp(last->name, h.name)) {
        h.times = last->times < 9999 ? last->times + 1 : 9999;
        *last = h;
    } else {
        e->hist[e->hists % RT_HISTORY] = h;
        e->hists++;
        last = &e->hist[(e->hists - 1) % RT_HISTORY];
    }
    if (e->host.note) e->host.note(e->host.ctx, e, last);
}

/* --------------------------------------------------------------- running -- */

static void trigger(rt_engine_t *e, int i, const char *why, int depth);
static void request(rt_engine_t *e, int i, int section, const char *why, int depth);

/* The first step of a section that would take the screen from an app the
   person has open, or -1. What a routine opened itself is its own to close. */
static int conflict(const rt_engine_t *e, const rt_slot_t *s, int section)
{
    if (!e->app[0]) return -1;
    for (int i = 0; i < s->r.lines; i++) {
        const rt_stmt_t *q = &s->r.st[i];
        if (rt_section_of(&s->r, i) != section) continue;
        const rt_verb_t *v = rt_verb(q->verb);
        if (!v || !(v->ctx & RT_C_SCREEN)) continue;
        if (v->ctx & RT_C_STOP) { if (strcmp(e->app, e->opened)) return i; continue; }
        if (strcmp(e->app, q->verb == RT_V_P25_PROFILE ? "p25" : q->text)) return i;
    }
    return -1;
}

static void finish(rt_engine_t *e, int i)
{
    rt_slot_t *s = &e->slot[i];
    s->running = false;
    s->fired_ms = e->now.ms;
    s->fired_local_s = e->now.local_s;
    if (s->section == 0) s->fired++;
    record(e, i, s->failed ? RT_O_FAILED : s->section == 1 ? RT_O_EXIT : s->section == 2 ? RT_O_ELSE : RT_O_FIRED,
           s->fail_at, s->why, s->fail_note);
    if (s->section != 0 || s->depth) return;            /* chaining is one level */
    for (int j = 0; j < RT_ROUTINES; j++) {
        const rt_stmt_t *w = live(&e->slot[j]) ? when_of(&e->slot[j]) : NULL;
        char why[80];
        if (j == i || !w || w->verb != RT_V_ROUTINE || strcmp(w->text, s->r.name)) continue;
        snprintf(why, sizeof(why), "%s ran", s->r.name);
        trigger(e, j, why, 1);
    }
}

static bool run_other(rt_engine_t *e, int i, const rt_stmt_t *q, char *res, size_t cap)
{
    rt_slot_t *s = &e->slot[i];
    if (s->depth) { snprintf(res, cap, "a routine run by a routine can't run another"); return false; }
    for (int j = 0; j < RT_ROUTINES; j++) {
        rt_slot_t *o = &e->slot[j];
        char why[80];
        if (!o->used || strcmp(o->r.name, q->text)) continue;
        if (o->bad) { snprintf(res, cap, "%s has a mistake in it", q->text); return false; }
        if (o->running || o->pend) { snprintf(res, cap, "%s is busy", q->text); return false; }
        snprintf(why, sizeof(why), "run by %s", s->r.name);
        request(e, j, 0, why, 1);
        return true;
    }
    snprintf(res, cap, "no routine named %s", q->text);
    return false;
}

static bool set_var(rt_engine_t *e, const char *name, bool on)
{
    int at = -1;
    for (int i = RT_VARS - 1; i >= 0; i--) if (!e->var[i].name[0]) at = i;
    for (int i = 0; i < RT_VARS; i++) if (!strcmp(e->var[i].name, name)) at = i;
    if (at < 0) return false;
    if (!e->var[at].name[0]) memcpy(e->var[at].name, name, strnlen(name, sizeof(e->var[at].name) - 1));
    e->var[at].on = on;
    return true;
}

static void step_result(rt_engine_t *e, rt_slot_t *s, bool good, const char *res)
{
    const rt_stmt_t *q = &s->r.st[s->step];
    if (good && (q->verb == RT_V_OPEN || q->verb == RT_V_P25_PROFILE))
        snprintf(e->opened, sizeof(e->opened), "%.23s", q->verb == RT_V_P25_PROFILE ? "p25" : q->text);
    s->mark[s->step] = s->ran.how[s->step] = good ? RT_M_YES : RT_M_NO;
    s->ran.after[s->step] = (uint32_t)(e->now.ms - s->ran.ms);
    if (good) s->ok++;
    else if (!s->failed++) {
        s->fail_at = s->step;
        snprintf(s->fail_note, sizeof(s->fail_note), "%s", res[0] ? res : "it did not work");
        s->ran.fail_at = s->step;
        memcpy(s->ran.note, s->fail_note, sizeof(s->ran.note));
    }
}

static void steps(rt_engine_t *e, int i)
{
    rt_slot_t *s = &e->slot[i];
    s->resume_ms = 0;
    for (; s->step < s->r.lines; s->step++) {
        const rt_stmt_t *q = &s->r.st[s->step];
        char res[64] = "";
        bool good = true;
        if (rt_section_of(&s->r, s->step) != s->section) continue;
        switch (q->verb) {
        case RT_V_WAIT:
            s->resume_ms = e->now.ms + (int64_t)rt_secs(&q->n[0]) * 1000;
            s->mark[s->step] = s->ran.how[s->step] = RT_M_YES;
            s->ran.after[s->step] = (uint32_t)(e->now.ms - s->ran.ms);
            s->ok++;
            s->step++;
            return;
        case RT_V_VAR_SET: good = set_var(e, q->text, q->n[0].v); if (!good) snprintf(res, sizeof(res), "%d switches at most", RT_VARS); break;
        case RT_V_RUN: good = run_other(e, i, q, res, sizeof(res)); break;
        default: {
            const rt_act_t r = e->host.act ? e->host.act(e->host.ctx, e, i, q, res, sizeof(res)) : RT_ACT_OK;
            if (r == RT_ACT_LATER) { s->later = true; s->resume_ms = e->now.ms + LATE_MS; return; }
            good = r == RT_ACT_OK;
            break;
        }
        }
        step_result(e, s, good, res);
    }
    finish(e, i);
}

void rt_engine_done(rt_engine_t *e, rt_now_t now, int i, bool ok, const char *res)
{
    if (i < 0 || i >= RT_ROUTINES || !e->slot[i].used || !e->slot[i].running || !e->slot[i].later) return;
    rt_slot_t *s = &e->slot[i];
    e->now = now;
    s->later = false;
    step_result(e, s, ok, res);
    s->step++;
    steps(e, i);
}

static void begin(rt_engine_t *e, int i, int section, const char *why, int depth)
{
    rt_slot_t *s = &e->slot[i];
    const int c = find_stmt(s, RT_COOLDOWN);
    char keep[80];
    snprintf(keep, sizeof(keep), "%s", why);            /* why may be s->pend_why */
    s->pend = RT_P_NONE;
    s->running = true;
    s->section = (uint8_t)section;
    s->depth = (uint8_t)depth;
    s->step = s->ok = s->failed = s->fail_at = 0;
    s->fail_note[0] = 0;
    memcpy(s->why, keep, sizeof(keep));
    memset(&s->ran, 0, sizeof(s->ran));
    s->ran.ms = e->now.ms ? e->now.ms : 1;
    s->ran.local_s = e->now.local_s;
    s->ran.section = (uint8_t)section;
    memcpy(s->ran.why, keep, sizeof(keep));
    if (section != 1) s->cool_ms = e->now.ms + (c >= 0 ? (int64_t)rt_secs(&s->r.st[c].n[0]) * 1000 : REST_MS);
    if (section == 0 && s->level) s->fired_here = true;
    for (int k = 0; k < s->r.lines; k++) if (s->r.st[k].kind == RT_DO) s->mark[k] = RT_M_NONE;
    e->next_ms = e->now.ms + FIRING_MS;
    steps(e, i);
}

static void hold(rt_engine_t *e, int i, rt_pend_t how, int section, const char *why, int depth)
{
    rt_slot_t *s = &e->slot[i];
    if (why != s->pend_why) snprintf(s->pend_why, sizeof(s->pend_why), "%s", why);
    s->pend = (uint8_t)how;
    s->pend_section = (uint8_t)section;
    s->pend_depth = (uint8_t)depth;
    s->pend_ms = e->now.ms;
}

static void request(rt_engine_t *e, int i, int section, const char *why, int depth)
{
    rt_slot_t *s = &e->slot[i];
    if (e->now.ms < e->next_ms) { hold(e, i, RT_P_RATE, section, why, depth); return; }
    const int at = conflict(e, s, section);
    if (at >= 0) {
        const int r = find_stmt(s, RT_RADIO);
        char note[80];
        switch (r < 0 ? RT_RADIO_ASK : s->r.st[r].n[0].v) {
        case RT_RADIO_TAKE: break;
        case RT_RADIO_SKIP:
            s->pend = RT_P_NONE;
            snprintf(note, sizeof(note), "%s was open", e->app);
            record(e, i, RT_O_SKIPPED, at, why, note);
            return;
        case RT_RADIO_WAIT:
            snprintf(note, sizeof(note), "waiting for you to leave %s", e->app);
            record(e, i, RT_O_ASKED, at, why, note);
            hold(e, i, RT_P_HOME, section, why, depth);
            return;
        default:
            snprintf(note, sizeof(note), "%s was open, so you were asked", e->app);
            record(e, i, RT_O_ASKED, at, why, note);
            hold(e, i, RT_P_ASK, section, why, depth);
            if (e->host.ask) e->host.ask(e->host.ctx, e, i);
            return;
        }
    }
    begin(e, i, section, why, depth);
}

static void trigger(rt_engine_t *e, int i, const char *why, int depth)
{
    rt_slot_t *s = &e->slot[i];
    const int w = find_stmt(s, RT_WHEN), h = find_stmt(s, RT_HOURS);
    char note[80], fact[64];
    if (s->running || s->pend) {
        record(e, i, RT_O_BUSY, w, why, s->running ? "it was still running" : "it was still waiting");
        return;
    }
    s->tried_ms = e->now.ms;
    memset(s->mark, 0, sizeof(s->mark));
    if (w >= 0) s->mark[w] = RT_M_YES;
    if (h >= 0) {
        const int m = minute_of(&e->now);
        const bool in = m >= 0 && within(s->r.st[h].n[0].v, s->r.st[h].n[1].v, m);
        s->mark[h] = in ? RT_M_YES : RT_M_NO;
        if (!in) {
            if (m < 0) snprintf(note, sizeof(note), "the clock isn't set");
            else { rt_clock(fact, sizeof(fact), m); snprintf(note, sizeof(note), "it was %.15s, outside HOURS", fact); }
            record(e, i, RT_O_HOURS, h, why, note);
            return;
        }
    }
    if (e->now.ms < s->cool_ms) {
        char left[16];
        const int c = find_stmt(s, RT_COOLDOWN);
        span_words((s->cool_ms - e->now.ms + 999) / 1000, left, sizeof(left));
        snprintf(note, sizeof(note), "resting %s more", left);
        if (c >= 0) s->mark[c] = RT_M_NO;
        record(e, i, RT_O_COOLDOWN, c < 0 ? w : c, why, note);
        return;
    }
    int bad = -1;
    for (int k = 0; k < s->r.lines; k++) {
        if (s->r.st[k].kind != RT_IF) continue;
        char f[64];
        const rt_truth_t t = rt_engine_truth(e, i, k, f, sizeof(f));
        s->mark[k] = t == RT_TRUE ? RT_M_YES : t == RT_FALSE ? RT_M_NO : RT_M_UNKNOWN;
        if (t != RT_TRUE && bad < 0) { bad = k; memcpy(fact, f, sizeof(fact)); }
    }
    if (bad >= 0) {
        if (find_stmt(s, RT_ELSE) >= 0) {
            char w2[80];
            snprintf(w2, sizeof(w2), "%.40s, but %.30s", why, fact);
            request(e, i, 2, w2, depth);
        } else {                            /* which one said no, and what it saw */
            char cl[96];
            rt_write_clause(&s->r.st[bad], cl, sizeof(cl));
            snprintf(note, sizeof(note), "IF %.36s: %.38s", cl, fact);
            record(e, i, RT_O_IF, bad, why, note);
        }
        return;
    }
    request(e, i, 0, why, depth);
}

/* What the trigger was waiting for is over. */
static void ended(rt_engine_t *e, int i)
{
    rt_slot_t *s = &e->slot[i];
    s->level = false;
    if (s->pend && s->pend_section == 0 && !s->pend_depth) {
        s->pend = RT_P_NONE;
        record(e, i, RT_O_ENDED, 0, s->pend_why, "it was over before it could run");
    }
    if (s->fired_here && find_stmt(s, RT_ON_EXIT) >= 0) s->exit_due = true;
    s->fired_here = false;
}

/* -------------------------------------------------------------- sighting -- */

static uint32_t hash6(const uint8_t *m)
{
    uint32_t h = 2166136261u;
    for (int i = 0; i < 6; i++) h = (h ^ m[i]) * 16777619u;
    return h ? h : 1;
}

/* Whether a sighting is the device a line names. */
static bool is_device(const rt_stmt_t *q, const rt_event_t *ev)
{
    uint8_t mac[6];
    if (q->by == RT_BY_MAC) return rt_mac(q->text, mac) && !memcmp(mac, ev->mac, 6);
    if (q->by == RT_BY_NAME) return ev->text[0] && rt_named(q->text, ev->text);
    for (int b = 0; b < RT_CATS; b++) if ((ev->cats & (1 << b)) && !strcmp(q->text, rt_cat_word(b))) return true;
    return false;
}

static int src_of(const rt_event_t *ev)
{
    return ev->kind == RT_EV_WIFI ? RT_S_WIFI : ev->kind == RT_EV_AIR ? RT_S_AIR : ev->kind == RT_EV_DRONE ? RT_S_RID : RT_S_BLE;
}
static int gone_s(const rt_stmt_t *q)
{
    if (q->verb == RT_V_BLE_GONE || q->verb == RT_V_WIFI_GONE)
        return q->opts & 1 ? rt_secs(&q->n[0]) : q->verb == RT_V_BLE_GONE ? BLE_GONE_S : WIFI_GONE_S;
    return q->verb == RT_V_BLE_SEEN ? BLE_GONE_S : q->verb == RT_V_WIFI_SEEN ? WIFI_GONE_S : DETECT_GONE_S;
}

/* Counts a sighting towards a trigger. True when the device has now been
   seen as the rule asks. */
static bool counted(rt_engine_t *e, rt_slot_t *s, uint32_t key, int src, int for_s, bool moving)
{
    rt_cand_t *c = NULL, *old = NULL;
    for (int i = 0; i < RT_CANDS && !c; i++) {
        rt_cand_t *k = &s->cand[i];
        if (k->key == key && k->src == src) c = k;
        else if (!old || (old->key && (!k->key || (!k->passed && k->last < old->last)))) old = k;
    }
    if (!c) {
        c = old;
        *c = (rt_cand_t){ .key = key, .src = (uint8_t)src, .first = e->listen[src], .hit_ms = e->now.ms - 1000 };
    }
    if (e->now.ms - c->hit_ms >= 1000) { if (c->hits < 255) c->hits++; c->hit_ms = e->now.ms; }
    c->last = e->listen[src];
    const bool fix = e->have_fix && e->now.ms - e->fix_ms < DEAF_MS;
    if (fix && !c->placed) { c->placed = true; c->lat = e->lat; c->lon = e->lon; }
    if (c->hits < SEEN_HITS || c->last - c->first < (int64_t)for_s * 1000) return false;
    if (moving && !(fix && c->placed && (c->passed || rt_far_m(c->lat, c->lon, e->lat, e->lon) >= MOVED_M))) return false;
    c->passed = true;
    return true;
}

static void sighting(rt_engine_t *e, const rt_event_t *ev)
{
    const int src = src_of(ev);
    static const char *const VIA[RT_SOURCES] = { "Bluetooth", "Wi-Fi", "ADS-B", "Remote ID" };
    for (int i = 0; i < RT_ROUTINES; i++) {
        rt_slot_t *s = &e->slot[i];
        if (!live(s)) continue;
        for (int k = 0; k < s->r.lines; k++) {
            const rt_stmt_t *q = &s->r.st[k];
            if (q->kind != RT_IF || (q->verb != RT_V_BLE_NEAR && q->verb != RT_V_WIFI_VISIBLE)) continue;
            if ((q->verb == RT_V_BLE_NEAR) != (src == RT_S_BLE) || !is_device(q, ev)) continue;
            s->see[k].ms = e->listen[src];
            if (s->see[k].hits < 255) s->see[k].hits++;
        }
        const rt_stmt_t *w = when_of(s);
        char what[64], why[80];
        int for_s = 0;
        bool moving = false, rssi = false;
        uint32_t key = 1;
        if (!w) continue;
        snprintf(what, sizeof(what), "%.32s", ev->text);
        switch (w->verb) {
        case RT_V_BLE_SEEN: case RT_V_BLE_GONE: case RT_V_WIFI_SEEN: case RT_V_WIFI_GONE: {
            const bool wifi = w->verb == RT_V_WIFI_SEEN || w->verb == RT_V_WIFI_GONE;
            if (src != (wifi ? RT_S_WIFI : RT_S_BLE) || !is_device(w, ev)) continue;
            const bool seen = w->verb == RT_V_BLE_SEEN || w->verb == RT_V_WIFI_SEEN;
            /* While it is near, a weak packet still says it is here. */
            if (seen && (w->opts & 1) && ev->rssi <= w->n[0].v - (s->level ? 8 : 0)) continue;
            if (w->verb == RT_V_BLE_SEEN && (w->opts & 2)) for_s = rt_secs(&w->n[1]);
            if (w->by == RT_BY_CAT && seen) key = hash6(ev->mac);
            if (w->by != RT_BY_NAME) snprintf(what, sizeof(what), "%.32s", ev->text[0] && w->by == RT_BY_CAT ? ev->text : w->text);
            rssi = true;
            break;
        }
        case RT_V_DETECT: {
            const int hit = ev->cats & w->n[0].v;
            if (src == RT_S_AIR || !hit) continue;
            if (w->opts & 1) for_s = rt_secs(&w->n[1]);
            moving = (w->opts & 2) != 0;
            key = src == RT_S_RID ? ev->id | 1u : hash6(ev->mac);
            for (int b = 0; b < RT_CATS; b++) if (hit & (1 << b)) { snprintf(what, sizeof(what), ev->text[0] ? "%s \"%.20s\"" : "%s", rt_cat_word(b), ev->text); break; }
            rssi = src != RT_S_RID;
            break;
        }
        case RT_V_AIR_WITHIN: {
            /* Round a saved place it needs no fix: the board may be anywhere. */
            const rt_place_t *of = w->opts & 2 ? place_of(e, w->text) : NULL;
            if (src != RT_S_AIR || !ev->on) continue;
            if (w->opts & 2 ? !of : !e->have_fix || e->now.ms - e->fix_ms > FIX_OLD_MS) continue;
            const double d = of ? rt_far_m(of->lat, of->lon, ev->lat, ev->lon) : rt_far_m(e->lat, e->lon, ev->lat, ev->lon);
            char a[52];
            if (d > rt_metres(&w->n[0]) * (s->level ? 1.1 : 1.0)) continue;
            far_words(e, d, a, sizeof(a));
            if (w->opts & 1) {                  /* a height that isn't known is never low */
                if (!ev->high || ev->alt * 0.3048f > rt_metres(&w->n[1]) * (s->level ? 1.1f : 1.0f)) continue;
                const size_t k = strlen(a);
                if (e->metric) snprintf(a + k, sizeof(a) - k, " %dm up", (int)(ev->alt * 0.3048f));
                else snprintf(a + k, sizeof(a) - k, " %dft up", (int)ev->alt);
            }
            if (of) { const size_t k = strlen(a); snprintf(a + k, sizeof(a) - k, " from %.20s", of->name); }
            if (ev->text[0]) snprintf(what, sizeof(what), "%.9s, %s", ev->text, a);
            else snprintf(what, sizeof(what), "%06X, %s", (unsigned)ev->id & 0xFFFFFF, a);
            key = ev->id | 0x80000000u;
            break;
        }
        case RT_V_AIR_SQUAWK:
            if (src != RT_S_AIR || ev->n != w->n[0].v) continue;
            if (ev->text[0]) snprintf(what, sizeof(what), "%.9s sends %04d", ev->text, (int)ev->n);
            else snprintf(what, sizeof(what), "%06X sends %04d", (unsigned)ev->id & 0xFFFFFF, (int)ev->n);
            key = ev->id | 0x80000000u;
            break;
        default: continue;
        }
        if (!counted(e, s, key, src, for_s, moving)) continue;
        if (w->verb == RT_V_BLE_GONE || w->verb == RT_V_WIFI_GONE || s->level) continue;
        s->level = true;
        if (rssi) snprintf(why, sizeof(why), "%s on %s, %d dBm", what, VIA[src], ev->rssi);
        else snprintf(why, sizeof(why), "%s on %s", what, VIA[src]);
        trigger(e, i, why, 0);
    }
}

/* Devices that have been quiet long enough while we were listening. */
static void quiet(rt_engine_t *e, int i)
{
    rt_slot_t *s = &e->slot[i];
    const rt_stmt_t *w = when_of(s);
    bool any = false;
    if (!w) return;
    const bool cands = w->verb == RT_V_BLE_SEEN || w->verb == RT_V_WIFI_SEEN || w->verb == RT_V_DETECT || w->verb == RT_V_AIR_WITHIN || w->verb == RT_V_AIR_SQUAWK;
    const bool gone = w->verb == RT_V_BLE_GONE || w->verb == RT_V_WIFI_GONE;
    if (!cands && !gone) return;
    for (int k = 0; k < RT_CANDS; k++) {
        rt_cand_t *c = &s->cand[k];
        if (!c->key) continue;
        if (e->listen[c->src] - c->last < (int64_t)gone_s(w) * 1000) { any |= c->passed; continue; }
        const bool was = c->hits >= SEEN_HITS;
        c->key = 0;
        if (gone && was) {
            char why[80], a[16];
            span_words(gone_s(w), a, sizeof(a));
            snprintf(why, sizeof(why), "%.40s not heard for %s", w->text, a);
            trigger(e, i, why, 0);
        }
    }
    if (cands && s->level && !any) ended(e, i);
}

/* ----------------------------------------------------- states and pulses -- */

/* Triggers that follow one fact. */
static void follow(rt_engine_t *e, int i)
{
    rt_slot_t *s = &e->slot[i];
    const int k = find_stmt(s, RT_WHEN);
    if (k < 0) return;
    char fact[64];
    switch (s->r.st[k].verb) {
    case RT_V_TIME_BETWEEN: case RT_V_BATT_BELOW: case RT_V_BATT_ABOVE: case RT_V_CHARGING: case RT_V_CARD_IN: case RT_V_WIFI_JOINED: case RT_V_CARD_FREE: case RT_V_PRESS_FALL: break;
    default: return;
    }
    const rt_truth_t t = state_of(e, s, k, s->level, fact, sizeof(fact));
    if (t == RT_UNKNOWN) return;
    const bool first = s->known < 0;
    s->known = t == RT_TRUE;
    if (t == RT_TRUE && !s->level) {
        s->level = true;
        /* A card or a cable that was there already did not just arrive. */
        if (first && (s->r.st[k].verb == RT_V_CARD_IN || s->r.st[k].verb == RT_V_CHARGING)) return;
        trigger(e, i, fact, 0);
    } else if (t == RT_FALSE && s->level) ended(e, i);
}

static void moved(rt_engine_t *e, int i)
{
    rt_slot_t *s = &e->slot[i];
    const int k = find_stmt(s, RT_WHEN);
    char fact[64], why[80], a[24];
    if (k < 0) return;
    const rt_stmt_t *w = &s->r.st[k];
    if (w->verb == RT_V_GPS_MOVED) {
        if (!s->placed) { s->placed = true; s->lat = e->lat; s->lon = e->lon; return; }
        const double d = rt_far_m(s->lat, s->lon, e->lat, e->lon);
        if (d < rt_metres(&w->n[0])) return;
        s->lat = e->lat; s->lon = e->lon;
        far_words(e, d, a, sizeof(a));
        snprintf(why, sizeof(why), "moved %s", a);
        trigger(e, i, why, 0);
        return;
    }
    if (w->verb != RT_V_GPS_ENTER && w->verb != RT_V_GPS_EXIT && w->verb != RT_V_GPS_SPEED) return;
    /* Inside (or fast) twice in a row, then outside twice in a row. */
    const bool in = s->known == 1;
    rt_truth_t t;
    if (w->verb == RT_V_GPS_SPEED) t = state_of(e, s, k, in, fact, sizeof(fact));
    else {
        const rt_place_t *p = place_of(e, w->text);
        if (!p) return;
        const double d = rt_far_m(p->lat, p->lon, e->lat, e->lon), r = rt_metres(&p->r);
        t = d <= (in ? r * 1.15 + 30 : r) ? RT_TRUE : RT_FALSE;
    }
    if (t == RT_UNKNOWN || (s->known >= 0 && (t == RT_TRUE) == in)) { s->hits = 0; return; }
    if (++s->hits < 2) return;
    const bool first = s->known < 0;
    s->hits = 0;
    s->known = t == RT_TRUE;
    if (w->verb == RT_V_GPS_EXIT) {
        s->level = false;
        if (first || s->known) return;
        snprintf(why, sizeof(why), "left %s", w->text);
        trigger(e, i, why, 0);
    } else if (s->known) {
        s->level = true;
        if (w->verb == RT_V_GPS_SPEED) snprintf(why, sizeof(why), "%s", fact);
        else snprintf(why, sizeof(why), "arrived at %s", w->text);
        trigger(e, i, why, 0);
    } else if (s->level) ended(e, i);
}

/* Triggers that are over as they happen. */
static void pulse(rt_engine_t *e, const rt_event_t *ev)
{
    for (int i = 0; i < RT_ROUTINES; i++) {
        rt_slot_t *s = &e->slot[i];
        const rt_stmt_t *w = live(s) ? when_of(s) : NULL;
        char why[80] = "";
        if (!w) continue;
        if (ev->kind == RT_EV_BOOT && w->verb == RT_V_BOOT) snprintf(why, sizeof(why), "the board started");
        else if (ev->kind == RT_EV_P25 && w->verb == RT_V_P25_TG && ev->id == (uint32_t)w->n[0].v) snprintf(why, sizeof(why), "call on talkgroup %u", (unsigned)ev->id);
        else if (ev->kind == RT_EV_P25 && w->verb == RT_V_P25_EMERGENCY && ev->on) snprintf(why, sizeof(why), "emergency on talkgroup %u", (unsigned)ev->id);
        else if (ev->kind == RT_EV_PAGE && w->verb == RT_V_PAGE && rt_has(ev->text, w->text)) snprintf(why, sizeof(why), "page: %.60s", ev->text);
        else if (ev->kind == RT_EV_MESH && w->verb == RT_V_MESH && rt_has(ev->text, w->text)) snprintf(why, sizeof(why), "mesh: %.60s", ev->text);
        else if (ev->kind == RT_EV_ALERT && w->verb == RT_V_WX_ALERT && (!(w->opts & 1) || rt_has(ev->text, w->text))) snprintf(why, sizeof(why), "%.79s", ev->text);
        else if (ev->kind == RT_EV_NODE && w->verb == RT_V_MESH_HEARD && rt_named(w->text, ev->text) && ev->n >= (w->opts & 1 ? rt_secs(&w->n[0]) : NODE_BACK_S)) {
            char a[16];
            span_words(ev->n, a, sizeof(a));
            snprintf(why, sizeof(why), "%.32s heard after %s", ev->text, a);
        } else if (ev->kind == RT_EV_SAYS && w->verb == RT_V_APP_SAYS) {
            const size_t k = strcspn(ev->text, " ");
            if (strlen(w->text) == k && !strncmp(w->text, ev->text, k)) snprintf(why, sizeof(why), "%.79s", ev->text[k] ? ev->text + k + 1 : ev->text);
        }
        if (why[0]) trigger(e, i, why, 0);
    }
}

/* A reading every 10 minutes is kept; another station starts over. */
static void pressed(rt_engine_t *e, const rt_event_t *ev)
{
    if (ev->id != e->station) { e->presses = 0; e->station = ev->id; }
    snprintf(e->station_name, sizeof(e->station_name), "%.11s", ev->text);
    e->press_ms = e->now.ms;
    e->press_now = ev->n;
    if (e->presses && e->now.ms - e->press[e->presses - 1].ms < 600000) return;
    if (e->presses == RT_PRESS) memmove(e->press, e->press + 1, sizeof(e->press[0]) * --e->presses);
    e->press[e->presses].ms = e->now.ms;
    e->press[e->presses++].v = ev->n;
}

/* ----------------------------------------------------------------- outside -- */

void rt_engine_event(rt_engine_t *e, rt_now_t now, const rt_event_t *ev)
{
    e->now = now;
    switch (ev->kind) {                                     /* facts are kept even while off, for the screen */
    case RT_EV_LISTEN:
        for (int s = 0; s < RT_SOURCES; s++) {
            if (!(ev->cats & (1 << s))) continue;
            const int64_t dt = e->alive_ms[s] ? now.ms - e->alive_ms[s] : 0, cap = s == RT_S_WIFI ? 60000 : 5000;
            /* A break in listening does not count as quiet: nobody has gone. */
            if (dt > 0) e->listen[s] += dt < cap ? dt : cap;
            e->alive_ms[s] = now.ms ? now.ms : 1;
        }
        return;
    case RT_EV_FIX: e->have_fix = true; e->lat = ev->lat; e->lon = ev->lon; e->kmh = ev->kmh; e->fix_ms = now.ms; break;
    case RT_EV_BATT: e->have_batt = true; e->percent = ev->n; e->charging = ev->on; break;
    case RT_EV_CARD: e->card = ev->on; if (!ev->on) e->space = -1; break;
    case RT_EV_SPACE: e->space = ev->n; break;
    case RT_EV_PRESS: pressed(e, ev); break;
    case RT_EV_LINK: e->joined = ev->on; snprintf(e->ssid, sizeof(e->ssid), "%.32s", ev->on ? ev->text : ""); break;
    case RT_EV_APP:
        snprintf(e->app, sizeof(e->app), "%.23s", ev->text);
        if (strcmp(e->app, e->opened)) e->opened[0] = 0;
        break;
    default: break;
    }
    if (!e->on) return;
    switch (ev->kind) {
    case RT_EV_BLE: case RT_EV_WIFI: case RT_EV_DRONE: case RT_EV_AIR: sighting(e, ev); break;
    case RT_EV_FIX: for (int i = 0; i < RT_ROUTINES; i++) if (live(&e->slot[i])) moved(e, i); break;
    case RT_EV_BATT: case RT_EV_CARD: case RT_EV_LINK: case RT_EV_SPACE: case RT_EV_PRESS: for (int i = 0; i < RT_ROUTINES; i++) if (live(&e->slot[i])) follow(e, i); break;
    case RT_EV_APP: break;
    default: pulse(e, ev); break;
    }
}

void rt_engine_tick(rt_engine_t *e, rt_now_t now)
{
    const rt_now_t was = e->ticked;
    e->now = e->ticked = now;
    if (!e->on) return;
    for (int i = 0; i < RT_ROUTINES; i++) {
        rt_slot_t *s = &e->slot[i];
        if (!s->used || s->bad) continue;
        if (s->running && s->resume_ms && now.ms >= s->resume_ms) {
            if (s->later) rt_engine_done(e, now, i, false, "it took too long");
            else steps(e, i);
        }
        if (!live(s)) continue;
        const rt_stmt_t *w = when_of(s);
        if (!w) continue;
        bin_now(s, now.ms)->on = true;
        follow(e, i);
        quiet(e, i);
        if (w->verb == RT_V_TIME_EVERY) {
            const int64_t every = (int64_t)rt_secs(&w->n[0]) * 1000;
            if (!s->due_ms) s->due_ms = now.ms + every;
            else if (now.ms >= s->due_ms) {
                char why[80], a[16];
                s->due_ms += every;
                if (s->due_ms <= now.ms) s->due_ms = now.ms + every;    /* asleep: once, not for each one missed */
                span_words(every / 1000, a, sizeof(a));
                snprintf(why, sizeof(why), "every %s", a);
                trigger(e, i, why, 0);
            }
        } else if (w->verb == RT_V_TIME_AT && now.local_s > 0 && was.local_s > 0) {
            /* Crossed since the last look. An hour of jump is a clock change
               in the night; more than that is a clock being set. */
            const int64_t jump = now.local_s - was.local_s;
            if (jump > 0 && jump <= 3700) for (int64_t d = was.local_s / 86400; d <= now.local_s / 86400; d++) {
                const int64_t at = d * 86400 + w->n[0].v * 60;
                char why[80];
                if (at <= was.local_s || at > now.local_s || s->day == (int32_t)d) continue;
                s->day = (int32_t)d;                        /* once a day, also when an hour repeats */
                char clk[16];
                rt_clock(clk, sizeof(clk), (int)w->n[0].v);
                snprintf(why, sizeof(why), "it is %s", clk);
                trigger(e, i, why, 0);
            }
        }
    }
    /* What waits: the oldest first, one a second. */
    for (;;) {
        int at = -1;
        for (int i = 0; i < RT_ROUTINES; i++) {
            rt_slot_t *s = &e->slot[i];
            if (!s->used || s->bad) continue;
            if (s->pend == RT_P_ASK && now.ms - s->pend_ms >= ASK_MS) {
                s->pend = RT_P_NONE;
                record(e, i, RT_O_SKIPPED, 0, s->pend_why, "nobody answered in 30s");
            }
            const bool ready = s->pend == RT_P_RATE || (s->pend == RT_P_HOME && !e->app[0]);
            if (ready && (at < 0 || s->pend_ms < e->slot[at].pend_ms)) at = i;
        }
        if (at < 0 || now.ms < e->next_ms) break;
        rt_slot_t *s = &e->slot[at];
        s->pend = RT_P_NONE;
        char why[80];
        memcpy(why, s->pend_why, sizeof(why));
        request(e, at, s->pend_section, why, s->pend_depth);
        if (s->pend) break;
    }
    for (int i = 0; i < RT_ROUTINES; i++) {
        rt_slot_t *s = &e->slot[i];
        if (!s->used || !s->exit_due || s->running || s->pend) continue;
        s->exit_due = false;
        request(e, i, 1, "it was over", 0);
    }
}

void rt_engine_answer(rt_engine_t *e, rt_now_t now, int i, bool take)
{
    e->now = now;
    if (i < 0 || i >= RT_ROUTINES || !e->slot[i].used || e->slot[i].pend != RT_P_ASK) return;
    rt_slot_t *s = &e->slot[i];
    if (take) begin(e, i, s->pend_section, s->pend_why, s->pend_depth);
    else { s->pend = RT_P_NONE; record(e, i, RT_O_SKIPPED, 0, s->pend_why, "you said no"); }
}

bool rt_engine_fire(rt_engine_t *e, rt_now_t now, int i, const char *why)
{
    e->now = now;
    if (i < 0 || i >= RT_ROUTINES || !e->slot[i].used || e->slot[i].bad || e->slot[i].running) return false;
    memset(e->slot[i].mark, 0, sizeof(e->slot[i].mark));
    begin(e, i, 0, why, 0);
    return true;
}

static void forget(rt_slot_t *s)
{
    s->level = s->fired_here = s->exit_due = s->placed = s->running = s->later = false;
    s->known = -1;
    s->hits = 0;
    s->pend = RT_P_NONE;
    s->due_ms = s->cool_ms = s->resume_ms = 0;
    s->day = -1;
    memset(s->cand, 0, sizeof(s->cand));
    memset(s->see, 0, sizeof(s->see));
}

void rt_engine_init(rt_engine_t *e, const rt_host_t *host)
{
    memset(e, 0, sizeof(*e));
    if (host) e->host = *host;
    e->card = -1;
    e->space = -1;
}

void rt_engine_set(rt_engine_t *e, int i, const rt_routine_t *r)
{
    rt_slot_t *s = &e->slot[i];
    if (!s->used) return;
    /* The day stays the rule's own. The steps of its last run only while they are the same steps. */
    for (int k = 0; k < RT_LINES_MAX; k++) {
        const bool a = k < s->r.lines && rt_section_of(&s->r, k) >= 0, b = k < r->lines && rt_section_of(r, k) >= 0;
        if (a != b || (a && (rt_section_of(&s->r, k) != rt_section_of(r, k) || s->r.st[k].verb != r->st[k].verb || strcmp(s->r.st[k].text, r->st[k].text)))) s->ran.ms = 0;
    }
    s->r = *r;
    s->bad = false;
    s->err = (rt_err_t){ 0 };
    memset(s->mark, 0, sizeof(s->mark));
    s->outcome = RT_O_NONE;
    forget(s);
}

int rt_engine_add(rt_engine_t *e, const char *file, const rt_routine_t *r, const rt_err_t *err)
{
    int at = -1;
    for (int i = RT_ROUTINES - 1; i >= 0; i--) if (!e->slot[i].used) at = i;
    if (at < 0) return -1;
    rt_slot_t *s = &e->slot[at];
    memset(s, 0, sizeof(*s));
    s->used = true;
    snprintf(s->file, sizeof(s->file), "%.39s", file);
    if (r) s->r = *r;
    if (err && err->msg[0]) { s->bad = true; s->err = *err; }
    forget(s);
    e->count++;
    return at;
}

void rt_engine_drop(rt_engine_t *e, int i)
{
    if (i < 0 || i >= RT_ROUTINES || !e->slot[i].used) return;
    memset(&e->slot[i], 0, sizeof(e->slot[i]));
    e->count--;
}

void rt_engine_places(rt_engine_t *e, const rt_place_t *p, int n)
{
    e->places = n < RT_PLACES ? n : RT_PLACES;
    memcpy(e->place, p, sizeof(rt_place_t) * (size_t)e->places);
}

void rt_engine_power(rt_engine_t *e, rt_now_t now, bool on)
{
    e->now = now;
    e->on = on;
    e->ticked = now;
    e->next_ms = 0;
    for (int i = 0; i < RT_ROUTINES; i++) if (e->slot[i].used) forget(&e->slot[i]);
}

unsigned rt_routine_needs(const rt_routine_t *r)
{
    unsigned n = 0;
    for (int i = 0; i < r->lines; i++) {
        const rt_stmt_t *q = &r->st[i];
        if (q->kind != RT_WHEN && q->kind != RT_IF) continue;
        switch (q->verb) {
        case RT_V_BLE_SEEN: case RT_V_BLE_GONE: case RT_V_BLE_NEAR: n |= RT_N_BLE; break;
        case RT_V_WIFI_SEEN: case RT_V_WIFI_GONE: case RT_V_WIFI_VISIBLE: n |= RT_N_WIFI; break;
        case RT_V_GPS_ENTER: case RT_V_GPS_EXIT: case RT_V_GPS_MOVED: case RT_V_GPS_SPEED: case RT_V_INSIDE: n |= RT_N_GPS; break;
        case RT_V_DETECT:
            n |= RT_N_BLE;
            if (q->n[0].v & ~(RT_CAT_TRACKER | RT_CAT_DRONE)) n |= RT_N_WIFI;       /* cameras are on Wi-Fi too */
            if (q->n[0].v & RT_CAT_DRONE) n |= RT_N_RID | RT_N_WIFI;
            if (q->opts & 2) n |= RT_N_GPS;
            break;
        case RT_V_P25_TG: case RT_V_P25_EMERGENCY: n |= RT_N_P25; break;
        case RT_V_PAGE: n |= RT_N_PAGE; break;
        case RT_V_AIR_WITHIN: n |= RT_N_AIR | (q->opts & 2 ? 0 : RT_N_GPS); break;
        case RT_V_AIR_SQUAWK: n |= RT_N_AIR; break;
        case RT_V_MESH: n |= RT_N_MESH; break;
        case RT_V_MESH_HEARD: n |= RT_N_NODE; break;
        case RT_V_WX_ALERT: n |= RT_N_WX; break;
        case RT_V_PRESS_FALL: n |= RT_N_PRESS; break;
        case RT_V_CARD_FREE: n |= RT_N_SPACE; break;
        default: break;
        }
    }
    return n;
}
unsigned rt_engine_needs(const rt_engine_t *e)
{
    unsigned n = 0;
    if (e->on) for (int i = 0; i < RT_ROUTINES; i++) if (live(&e->slot[i])) n |= rt_routine_needs(&e->slot[i].r);
    return n;
}
