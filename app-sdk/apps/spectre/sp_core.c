#include "sp_core.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

static int fit(int n, size_t cap)
{
    if (n < 0 || !cap) return 0;
    return (size_t)n >= cap ? (int)cap - 1 : n;
}

static int u64_str(char *out, size_t cap, uint64_t v)
{
    char t[24];
    int n = 0, k = 0;
    do {
        t[n++] = (char)('0' + (int)(v % 10u));
        v /= 10u;
    } while (v && n < 23);
    if (!cap) return 0;
    while (n > 0 && (size_t)k + 1 < cap) out[k++] = t[--n];
    out[k] = 0;
    return k;
}

static int db1_str(char *out, size_t cap, float db)
{
    const int t = (int)floorf(db * 10.0f + 0.5f);
    const int a = t < 0 ? -t : t;
    return fit(snprintf(out, cap, "%s%d.%d", t < 0 ? "-" : "", a / 10, a % 10), cap);
}

uint64_t sp_bin_hz(uint64_t center, uint32_t span, int n, int bin)
{
    if (n <= 0) return center;
    const uint64_t lo = center - span / 2u;
    return lo + (uint64_t)span * (uint64_t)(2 * bin + 1) / (uint64_t)(2 * n);
}

int sp_hz_bin(uint64_t center, uint32_t span, int n, uint64_t hz)
{
    if (n <= 0 || !span) return 0;
    const uint64_t lo = center - span / 2u;
    if (hz <= lo) return 0;
    const uint64_t k = (hz - lo) * (uint64_t)n / (uint64_t)span;
    return k >= (uint64_t)n ? n - 1 : (int)k;
}

bool sp_in_span(uint64_t center, uint32_t span, uint64_t hz)
{
    const uint64_t lo = center - span / 2u;
    return hz >= lo && hz < lo + span;
}

int sp_merge_bins(uint32_t span, int n, uint32_t merge_hz)
{
    if (!span || n <= 0) return 1;
    const uint64_t b = ((uint64_t)merge_hz * (uint64_t)n + span / 2u) / span;
    return b < 1 ? 1 : b > (uint64_t)n ? n : (int)b;
}

int sp_step_bins(uint32_t span, int n, int64_t step_hz)
{
    if (!span || n <= 0) return 1;
    const uint64_t a = (uint64_t)(step_hz < 0 ? -step_hz : step_hz);
    const uint64_t b = (a * (uint64_t)n + span / 2u) / span;
    return b < 1 ? 1 : b > (uint64_t)n ? n : (int)b;
}

int sp_max_bin(const float *db, int n)
{
    if (!db || n <= 0) return -1;
    int at = 0;
    for (int i = 1; i < n; i++)
        if (db[i] > db[at]) at = i;
    return at;
}

float sp_floor(const float *db, int n)
{
    if (!db || n <= 0) return SP_NO_DB;
    uint16_t h[240];
    memset(h, 0, sizeof(h));
    for (int i = 0; i < n; i++) {
        const float v = db[i];
        const int b = v > -200.0f ? (v < 39.0f ? (int)(v + 200.0f) : 239) : 0;
        h[b]++;
    }
    const float half = (float)n * 0.5f;
    float acc = 0.0f;
    for (int b = 0; b < 240; b++) {
        if (!h[b]) continue;
        if (acc + (float)h[b] >= half) return -200.0f + (float)b + (half - acc) / (float)h[b];
        acc += (float)h[b];
    }
    return 40.0f;
}

int sp_find_peaks(const float *db, int n, float threshold_db, int merge_bins, int *out, int max)
{
    if (!db || !out || n <= 0 || max <= 0) return 0;
    int cand[SP_CAND_MAX];
    int nc = 0;
    for (int i = 0; i < n; i++) {
        const float v = db[i];
        if (!(v >= threshold_db)) continue;
        if (i > 0 && db[i - 1] > v) continue;
        if (i < n - 1 && db[i + 1] > v) continue;
        if (nc == SP_CAND_MAX && v <= db[cand[SP_CAND_MAX - 1]]) continue;
        int j = nc < SP_CAND_MAX ? nc++ : SP_CAND_MAX - 1;
        while (j > 0 && db[cand[j - 1]] < v) {
            cand[j] = cand[j - 1];
            j--;
        }
        cand[j] = i;
    }
    int m = 0;
    for (int c = 0; c < nc && m < max; c++) {
        bool near = false;
        for (int k = 0; k < m && !near; k++) {
            const int d = cand[c] - out[k];
            near = (d < 0 ? -d : d) <= merge_bins;
        }
        if (!near) out[m++] = cand[c];
    }
    return m;
}

int sp_next_peak(const int *pk, int npk, const float *db, int n, int from, int merge_bins)
{
    if (!pk || npk <= 0) return -1;
    if (!db || from < 0 || from >= n) return pk[0];
    for (int k = 0; k < npk; k++) {
        const int d = pk[k] - from;
        if ((d < 0 ? -d : d) <= merge_bins) return k + 1 < npk ? pk[k + 1] : pk[0];
    }
    for (int k = 0; k < npk; k++)
        if (db[pk[k]] < db[from]) return pk[k];
    return pk[0];
}

void sp_track_reset(sp_track_t *t)
{
    if (t) memset(t, 0, sizeof(*t));
}

static int new_slot(sp_track_t *t, const bool *taken, const bool *busy)
{
    if (t->n < SP_TRACK_MAX) return t->n++;
    int at = -1;
    for (int i = 0; i < t->n; i++) {
        if (taken[i] || busy[i]) continue;
        const sp_peak_t *p = &t->p[i], *q = at >= 0 ? &t->p[at] : NULL;
        if (!q || p->hold_db < q->hold_db || (p->hold_db == q->hold_db && p->last_ms < q->last_ms)) at = i;
    }
    return at;
}

static void hump(const float *db, int n, int at, float floor_db, int *a, int *z)
{
    float edge = db[at] - 10.0f;
    if (edge < floor_db + 3.0f) edge = floor_db + 3.0f;
    *a = *z = at;
    while (*a > 0 && db[*a - 1] >= edge) --*a;
    while (*z < n - 1 && db[*z + 1] >= edge) ++*z;
}

/* Speech and data are ragged on top: two tops are one signal while the line between them stays up. */
static bool same_hump(const float *db, int a, int b, float thr, int wide)
{
    const float weak = db[a] < db[b] ? db[a] : db[b];
    if (a > b) { const int t = a; a = b; b = t; }
    float low = weak;
    for (int k = a + 1; k < b; k++) if (db[k] < low) low = db[k];
    return low >= weak - 6.0f || (b - a <= wide && low >= thr);
}

/* What it looks like now, and how wide it is 10 dB down (or where it meets the noise). */
static void look(sp_peak_t *p, const float *db, int n, int at, float floor_db, uint64_t bin_hz)
{
    for (int k = 0; k < SP_SHAPE; k++) {
        const int b = at - SP_SHAPE / 2 + k;
        p->shape[k] = b >= 0 && b < n ? db[b] : SP_NO_DB;
    }
    int a, z;
    hump(db, n, at, floor_db, &a, &z);
    p->width_hz = (uint32_t)((uint64_t)(z - a + 1) * bin_hz);
}

void sp_track_feed(sp_track_t *t, const float *db, int n, uint64_t center, uint32_t span,
                   const sp_track_cfg_t *cfg, uint32_t now_ms)
{
    if (!t || !db || !cfg || n < 3 || !span) return;
    const float f = sp_floor(db, n);
    t->floor_db = t->have_floor ? t->floor_db * 0.8f + f * 0.2f : f;
    t->have_floor = true;
    t->sweeps++;
    const float thr = t->floor_db + cfg->min_over_db;
    const int mb = sp_merge_bins(span, n, cfg->merge_hz);
    const uint64_t bw = (uint64_t)span / (uint64_t)n;
    const uint64_t merge = (uint64_t)cfg->merge_hz > bw ? (uint64_t)cfg->merge_hz : bw;
    /* A pause longer than two seconds is a radio that was away, not listening. */
    uint32_t dt = t->last_feed_ms ? now_ms - t->last_feed_ms : 0;
    if (dt > 2000u) dt = 0;
    t->last_feed_ms = now_ms ? now_ms : 1u;
    if (center != t->center) { t->center = center; t->here_ms = 0; }
    t->here_ms += dt;
    bool taken[SP_TRACK_MAX], busy[SP_TRACK_MAX];
    memset(taken, 0, sizeof(taken));
    memset(busy, 0, sizeof(busy));
    for (int i = 0; i < t->n; i++) {
        sp_peak_t *p = &t->p[i];
        p->up = false;
        p->in_span = sp_in_span(center, span, p->hz);
        if (!p->in_span) continue;
        p->span_ms += dt;
        const int b = sp_hz_bin(center, span, n, p->hz);
        p->now_db = db[b];
        p->over_db = p->now_db - t->floor_db;
        for (int k = b - mb; k <= b + mb && !busy[i]; k++)
            if (k >= 0 && k < n && db[k] >= thr) busy[i] = true;
    }
    int pk[SP_FIND_MAX];
    const int np = sp_find_peaks(db, n, thr, mb, pk, SP_FIND_MAX);
    const int wide = sp_merge_bins(span, n, 30000u);
    for (int k = 0; k < np; k++) {
        bool part = false;
        for (int j = 0; j < k && !part; j++) part = same_hump(db, pk[j], pk[k], thr, wide);
        if (part) continue;
        int a, z;
        hump(db, n, pk[k], t->floor_db, &a, &z);
        const uint64_t hz = sp_bin_hz(center, span, n, z - a >= 4 ? (a + z) / 2 : pk[k]);
        const float lv = db[pk[k]];
        int best = -1;
        uint64_t bd = 0;
        for (int i = 0; i < t->n; i++) {
            if (taken[i]) continue;
            const uint64_t d = t->p[i].hz > hz ? t->p[i].hz - hz : hz - t->p[i].hz;
            if ((d <= merge || d <= t->p[i].width_hz) && (best < 0 || d < bd)) {
                best = i;
                bd = d;
            }
        }
        if (best < 0) {
            best = new_slot(t, taken, busy);
            if (best < 0) continue;
            sp_peak_t *p = &t->p[best];
            memset(p, 0, sizeof(*p));
            p->id = ++t->next_id;
            p->first_ms = now_ms;
            p->first_sweep = t->sweeps;
            p->hold_db = lv;
            p->hist_acc = SP_NO_DB;
            p->hist_ms = now_ms;
            p->span_ms = t->here_ms;
            look(p, db, n, pk[k], t->floor_db, bw);
        }
        sp_peak_t *p = &t->p[best];
        taken[best] = true;
        p->hz = hz;
        p->now_db = lv;
        if (lv > p->hold_db) {
            p->hold_db = lv;
            look(p, db, n, pk[k], t->floor_db, bw);
        }
        p->over_db = lv - t->floor_db;
        p->last_ms = now_ms;
        p->sweeps_up++;
        p->up = true;
        p->in_span = true;
    }
    for (int i = 0; i < t->n; i++) {
        sp_peak_t *p = &t->p[i];
        if (p->up) {
            if (!p->on) { p->times++; p->run_ms = 0; p->on = true; }
            p->run_ms += dt;                            /* one look counts for the time since the last one */
            p->on_ms += dt;
            p->away_ms = 0;
            if (p->run_ms > p->longest_ms) p->longest_ms = p->run_ms;
        } else if (p->in_span && p->on && (p->away_ms += dt) >= SP_AWAY_MS) p->on = false;
        else if (!p->in_span) p->on = false;
        if (p->in_span && p->now_db > p->hist_acc) p->hist_acc = p->now_db;
        if (now_ms - p->hist_ms >= 1000u) {
            p->hist[p->hist_at] = p->hist_acc;
            p->hist_at = (p->hist_at + 1) % SP_HIST;
            if (p->hist_n < SP_HIST) p->hist_n++;
            p->hist_acc = SP_NO_DB;
            p->hist_ms = now_ms;
        }
    }
}

static bool ranks_before(const sp_peak_t *a, const sp_peak_t *b, int sort)
{
    switch (sort) {
    case SP_SORT_NOW: {
        const float x = a->in_span ? a->now_db : SP_NO_DB, y = b->in_span ? b->now_db : SP_NO_DB;
        if (x != y) return x > y;
        break;
    }
    case SP_SORT_FREQ:
        if (a->hz != b->hz) return a->hz < b->hz;
        break;
    case SP_SORT_UP:
        if (a->sweeps_up != b->sweeps_up) return a->sweeps_up > b->sweeps_up;
        break;
    case SP_SORT_RARE: {
        const float x = sp_track_share(a), y = sp_track_share(b);
        if (x != y) return x < y;
        break;
    }
    default:
        break;
    }
    if (a->hold_db != b->hold_db) return a->hold_db > b->hold_db;
    return a->id < b->id;
}

int sp_track_rank(const sp_track_t *t, int sort, bool span_only, int *order, int max)
{
    if (!t || !order || max <= 0) return 0;
    int all[SP_TRACK_MAX];
    int m = 0;
    for (int i = 0; i < t->n && i < SP_TRACK_MAX; i++) {
        if (span_only && !t->p[i].in_span) continue;
        int j = m++;
        while (j > 0 && ranks_before(&t->p[i], &t->p[all[j - 1]], sort)) {
            all[j] = all[j - 1];
            j--;
        }
        all[j] = i;
    }
    if (m > max) m = max;
    memcpy(order, all, (size_t)m * sizeof(int));
    return m;
}

int sp_track_find(const sp_track_t *t, uint32_t id)
{
    if (!t || !id) return -1;
    for (int i = 0; i < t->n; i++)
        if (t->p[i].id == id) return i;
    return -1;
}

int sp_track_history(const sp_peak_t *p, float *out, int max)
{
    if (!p || !out || max <= 0) return 0;
    const int n = p->hist_n < max ? p->hist_n : max;
    for (int k = 0; k < n; k++) {
        int at = p->hist_at - n + k;
        while (at < 0) at += SP_HIST;
        out[k] = p->hist[at % SP_HIST];
    }
    return n;
}

float sp_track_share(const sp_peak_t *p)
{
    if (!p || !p->span_ms) return -1.0f;
    const float f = (float)p->on_ms / (float)p->span_ms;
    return f > 1.0f ? 1.0f : f;
}

int sp_track_up_pct(const sp_track_t *t, const sp_peak_t *p)
{
    if (!t || !p || t->sweeps < p->first_sweep) return 0;
    const uint32_t seen = t->sweeps - p->first_sweep + 1u;
    const uint32_t pct = p->sweeps_up * 100u / seen;
    return pct > 100u ? 100 : (int)pct;
}

void sp_fmt_hz(char *out, size_t cap, uint64_t hz)
{
    const uint32_t mhz = (uint32_t)(hz / 1000000u), khz = (uint32_t)(hz / 1000u % 1000u), rest = (uint32_t)(hz % 1000u);
    snprintf(out, cap, "%lu.%03lu.%03lu", (unsigned long)mhz, (unsigned long)khz, (unsigned long)rest);
}

void sp_fmt_mhz3(char *out, size_t cap, uint64_t hz)
{
    const uint64_t k = (hz + 500u) / 1000u;
    snprintf(out, cap, "%lu.%03lu", (unsigned long)(k / 1000u), (unsigned long)(k % 1000u));
}

void sp_fmt_dhz(char *out, size_t cap, int64_t d)
{
    const char sign = d < 0 ? '-' : '+';
    const uint64_t a = (uint64_t)(d < 0 ? -d : d);
    if (!a) snprintf(out, cap, "0 Hz");
    else if (a < 1000u) snprintf(out, cap, "%c%lu Hz", sign, (unsigned long)a);
    else if (a < 1000000u)
        snprintf(out, cap, "%c%lu.%03lu kHz", sign, (unsigned long)(a / 1000u), (unsigned long)(a % 1000u));
    else
        snprintf(out, cap, "%c%lu.%06lu MHz", sign, (unsigned long)(a / 1000000u), (unsigned long)(a % 1000000u));
}

void sp_fmt_db1(char *out, size_t cap, float db)
{
    db1_str(out, cap, db);
}

void sp_fmt_span(char *out, size_t cap, uint32_t ms)
{
    const unsigned long s = ms / 1000u;
    if (ms < 1000u) snprintf(out, cap, "%lu ms", (unsigned long)ms);
    else if (ms < 10000u) snprintf(out, cap, "%lu.%lu s", s, (unsigned long)(ms / 100u % 10u));
    else if (s < 60u) snprintf(out, cap, "%lu s", s);
    else if (s < 3600u) snprintf(out, cap, "%lu:%02lu", s / 60u, s % 60u);
    else snprintf(out, cap, "%lu h %02lu", s / 3600u, s / 60u % 60u);
}

void sp_fmt_share(char *out, size_t cap, float f)
{
    if (!(f >= 0)) { snprintf(out, cap, "--"); return; }
    const int t = (int)(f * 1000.0f + 0.5f);
    if (!t && f > 0) snprintf(out, cap, "<.1%%");
    else if (t < 100) snprintf(out, cap, "%d.%d%%", t / 10, t % 10);
    else snprintf(out, cap, "%d%%", (t + 5) / 10);
}

void sp_fmt_age(char *out, size_t cap, uint32_t ms)
{
    const unsigned long s = ms / 1000u;
    if (s < 60u) snprintf(out, cap, "%lus", s);
    else if (s < 3600u) snprintf(out, cap, "%lum", s / 60u);
    else if (s < 86400u) snprintf(out, cap, "%luh", s / 3600u);
    else snprintf(out, cap, "%lud", s / 86400u);
}

int64_t sp_days_from_civil(int y, int m, int d)
{
    y -= m <= 2;
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const int64_t yoe = y - era * 400;
    const int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

static void civil_from_days(int64_t z, int *y, int *m, int *d)
{
    z += 719468;
    const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const int64_t doe = z - era * 146097;
    const int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const int64_t mp = (5 * doy + 2) / 153;
    *d = (int)(doy - (153 * mp + 2) / 5 + 1);
    *m = (int)(mp < 10 ? mp + 3 : mp - 9);
    *y = (int)(yoe + era * 400 + (*m <= 2));
}

int64_t sp_local_secs(int y, int mo, int d, int h, int mi, int s)
{
    return sp_days_from_civil(y, mo, d) * 86400 + (int64_t)h * 3600 + (int64_t)mi * 60 + s;
}

static void split(int64_t secs, int *y, int *mo, int *d, int *h, int *mi, int *s)
{
    int64_t days = secs / 86400, rem = secs % 86400;
    if (rem < 0) {
        rem += 86400;
        days--;
    }
    civil_from_days(days, y, mo, d);
    *h = (int)(rem / 3600);
    *mi = (int)(rem / 60 % 60);
    *s = (int)(rem % 60);
}

void sp_fmt_stamp(char *out, size_t cap, int64_t secs)
{
    int y, mo, d, h, mi, s;
    split(secs, &y, &mo, &d, &h, &mi, &s);
    snprintf(out, cap, "%04d-%02d-%02d %02d:%02d:%02d", y, mo, d, h, mi, s);
}

void sp_file_name(char *out, size_t cap, const char *kind, int64_t secs)
{
    int y, mo, d, h, mi, s;
    split(secs, &y, &mo, &d, &h, &mi, &s);
    snprintf(out, cap, SP_DIR "/%s-%04d%02d%02d-%02d%02d%02d.csv", kind, y, mo, d, h, mi, s);
}

typedef struct {
    char *p;
    size_t cap;
    int len;
} sp_out_t;

static void add(sp_out_t *o, const char *fmt, ...)
{
    if ((size_t)o->len + 1 >= o->cap) return;
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(o->p + o->len, o->cap - (size_t)o->len, fmt, ap);
    va_end(ap);
    o->len += fit(n, o->cap - (size_t)o->len);
}

int sp_csv_trace_head(char *out, size_t cap, const sp_trace_info_t *info)
{
    if (!out || !cap) return 0;
    out[0] = 0;
    if (!info) return 0;
    sp_out_t o = { out, cap, 0 };
    char t[24], c[24], fl[16];
    sp_fmt_stamp(t, sizeof(t), info->secs);
    u64_str(c, sizeof(c), info->center);
    db1_str(fl, sizeof(fl), info->floor_db);
    add(&o, "# SPECTRE trace\n# time,%s\n# radio,%s\n# center_hz,%s\n# span_hz,%lu\n", t,
        info->radio ? info->radio : "", c, (unsigned long)info->span);
    add(&o, "# bins,%d\n# window,%s\n# averages,%d\n# gain,%s\n# floor_db,%s\nfreq_hz,db,hold_db,usual_db,there_pct\n", info->bins,
        info->window ? info->window : "", info->averages, info->gain ? info->gain : "", fl);
    return o.len;
}

int sp_csv_trace_row(char *out, size_t cap, uint64_t hz, float db, float hold_db, float usual_db, float share)
{
    if (!out || !cap) return 0;
    char f[24], a[16], h[16], u[16] = "", p[16] = "";
    if (usual_db == usual_db) db1_str(u, sizeof(u), usual_db);
    if (share >= 0) {
        const int m = (int)(share * 10000.0f + 0.5f);
        snprintf(p, sizeof(p), "%d.%02d", m / 100, m % 100);
    }
    u64_str(f, sizeof(f), hz);
    db1_str(a, sizeof(a), db);
    db1_str(h, sizeof(h), hold_db);
    return fit(snprintf(out, cap, "%s,%s,%s,%s,%s\n", f, a, h, u, p), cap);
}

int sp_csv_peaks_head(char *out, size_t cap)
{
    if (!out || !cap) return 0;
    return fit(snprintf(out, cap, "time,rank,freq_hz,now_db,hold_db,over_floor_db,floor_db,first_seen,last_seen,sweeps_up,up_now,times,on_ms,listened_ms,width_hz\n"),
               cap);
}

int sp_csv_peak_row(char *out, size_t cap, int64_t now_secs, uint32_t now_ms, int rank,
                    const sp_peak_t *p, float floor_db)
{
    if (!out || !cap) return 0;
    out[0] = 0;
    if (!p) return 0;
    char t[24], f[24], nw[16] = "", hd[16], ov[16] = "", fl[16], fs[24], ls[24];
    sp_fmt_stamp(t, sizeof(t), now_secs);
    u64_str(f, sizeof(f), p->hz);
    if (p->in_span) {
        db1_str(nw, sizeof(nw), p->now_db);
        db1_str(ov, sizeof(ov), p->over_db);
    }
    db1_str(hd, sizeof(hd), p->hold_db);
    db1_str(fl, sizeof(fl), floor_db);
    sp_fmt_stamp(fs, sizeof(fs), now_secs - (int64_t)((now_ms - p->first_ms) / 1000u));
    sp_fmt_stamp(ls, sizeof(ls), now_secs - (int64_t)((now_ms - p->last_ms) / 1000u));
    return fit(snprintf(out, cap, "%s,%d,%s,%s,%s,%s,%s,%s,%s,%lu,%d,%lu,%lu,%lu,%lu\n", t, rank, f, nw, hd, ov, fl, fs, ls,
                        (unsigned long)p->sweeps_up, p->up ? 1 : 0, (unsigned long)p->times,
                        (unsigned long)p->on_ms, (unsigned long)p->span_ms, (unsigned long)p->width_hz),
               cap);
}
