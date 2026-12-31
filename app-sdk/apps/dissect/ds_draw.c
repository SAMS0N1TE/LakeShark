/* DISSECT drawing parts: see ds_draw.h. */
#include "ds_draw.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- inks and names ------------------------------------------------------ */

uint8_t ds_field_ink(uint8_t type)
{
    switch (type) {
    case LAP_SIG_F_PREAMBLE: return LAP_CYAN;
    case LAP_SIG_F_SYNC:     return LAP_MAGENTA | LAP_BRIGHT;
    case LAP_SIG_F_LENGTH:   return LAP_YELLOW | LAP_BRIGHT;
    case LAP_SIG_F_SRC:      return LAP_BLUE | LAP_BRIGHT;
    case LAP_SIG_F_DST:      return LAP_CYAN | LAP_BRIGHT;
    case LAP_SIG_F_SEQ:      return LAP_GREEN | LAP_BRIGHT;
    case LAP_SIG_F_TYPE:     return LAP_MAGENTA;
    case LAP_SIG_F_DATA:     return LAP_WHITE | LAP_BRIGHT;
    case LAP_SIG_F_CHECKSUM: return LAP_RED | LAP_BRIGHT;
    case LAP_SIG_F_CUSTOM:   return LAP_GREEN;
    default:                 return LAP_WHITE;
    }
}

uint8_t ds_mod_ink(uint8_t mod)
{
    switch (mod) {
    case LAP_SIG_OOK:   return LAP_YELLOW | LAP_BRIGHT;
    case LAP_SIG_ASK:   return LAP_MAGENTA | LAP_BRIGHT;
    case LAP_SIG_FSK:   return LAP_CYAN | LAP_BRIGHT;
    case LAP_SIG_PSK:   return LAP_BLUE | LAP_BRIGHT;
    case LAP_SIG_CHIRP: return LAP_GREEN | LAP_BRIGHT;
    default:            return LAP_WHITE;
    }
}

const char *ds_mod_name(uint8_t mod)
{
    static const char *const n[] = { "?", "OOK", "ASK", "FSK", "PSK", "CHIRP" };
    return mod <= LAP_SIG_CHIRP ? n[mod] : "?";
}

uint8_t ds_note_ink(uint8_t level)
{
    switch (level) {
    case DS_NOTE_GOOD:  return DS_GOOD;
    case DS_NOTE_WARN:  return DS_WARN;
    case DS_NOTE_ALARM: return DS_ALARM;
    default:            return DS_DIM;
    }
}

const char *ds_view_name(int view)
{
    return view == DS_VIEW_BIT ? "BITS" : view == DS_VIEW_ASC ? "ASCII" : "HEX";
}

const char *ds_trace_name(int kind)
{
    switch (kind) {
    case DS_TR_IQ: return "I/Q";
    case DS_TR_FREQ: return "FREQUENCY";
    case DS_TR_DEMOD: return "DEMOD";
    case DS_TR_WF: return "WATERFALL";
    default: return "ENVELOPE";
    }
}

int ds_trace_step(int kind, int dir)
{
    static const uint8_t order[] = { DS_TR_IQ, DS_TR_ENV, DS_TR_FREQ, DS_TR_DEMOD, DS_TR_WF };
    const int n = (int)sizeof(order);
    int i = 1;
    for (int k = 0; k < n; k++) if (order[k] == kind) i = k;
    return order[(i + (dir < 0 ? n - 1 : 1)) % n];
}

const char *ds_wf_name(int style) { return style == DS_WF_DOTS ? "DOTS" : "HQ"; }

const char *ds_stage_name(uint8_t stage)
{
    static const char *const n[] = { "reading", "queued", "measuring", "slicing", "decoding", "done", "failed" };
    return stage <= DS_ST_FAILED ? n[stage] : "?";
}

const char *ds_field_label(const ds_proto_t *p, int f)
{
    if (!p || f < 0 || f >= p->nfield) return "";
    if (p->field_name[f][0]) return p->field_name[f];
    return ds_field_type_name(p->field[f].type);
}

/* ---- text ---------------------------------------------------------------- */

static int put_clip(int x, int y, int w, uint8_t attr, const char *s)
{
    if (w <= 0 || !s) return 0;
    char line[256];
    int n = (int)strlen(s);
    if (n > w) n = w;
    if (n > (int)sizeof(line) - 1) n = (int)sizeof(line) - 1;
    memcpy(line, s, (size_t)n);
    line[n] = 0;
    lap_put_str(x, y, line, attr);
    return n;
}

int ds_put(int x, int y, int w, uint8_t attr, const char *fmt, ...)
{
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    return put_clip(x, y, w, attr, buf);
}

int ds_put_r(int xr, int y, int w, uint8_t attr, const char *fmt, ...)
{
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    int n = (int)strlen(buf);
    if (n > w) { memmove(buf, buf + (n - w), (size_t)w + 1); n = w; }
    return put_clip(xr - n, y, n, attr, buf);
}

static char *ring(void)
{
    static char b[8][24];
    static unsigned i;
    return b[i++ & 7];
}

const char *ds_mhz(uint64_t hz)
{
    char *s = ring();
    const uint32_t mhz = (uint32_t)(hz / 1000000u), frac = (uint32_t)((hz % 1000000u) / 100u);
    snprintf(s, 24, "%lu.%04lu", (unsigned long)mhz, (unsigned long)frac);
    return s;
}

const char *ds_baud(float baud)
{
    char *s = ring();
    if (baud <= 0.0f) snprintf(s, 24, "?");
    else if (baud < 10000.0f) snprintf(s, 24, "%d", (int)(baud + 0.5f));
    else if (baud < 100000.0f) snprintf(s, 24, "%d.%dk", (int)(baud / 1000.0f), (int)(baud / 100.0f + 0.5f) % 10);
    else snprintf(s, 24, "%dk", (int)(baud / 1000.0f + 0.5f));
    return s;
}

const char *ds_hzs(float hz, bool sign)
{
    char *s = ring();
    const char *sg = sign ? (hz < 0.0f ? "-" : "+") : (hz < 0.0f ? "-" : "");
    float a = hz < 0.0f ? -hz : hz;
    if (a < 1000.0f) snprintf(s, 24, "%s%d", sg, (int)(a + 0.5f));
    else if (a < 100000.0f) snprintf(s, 24, "%s%d.%dk", sg, (int)(a / 1000.0f), (int)(a / 100.0f + 0.5f) % 10);
    else snprintf(s, 24, "%s%dk", sg, (int)(a / 1000.0f + 0.5f));
    return s;
}

const char *ds_dur(uint32_t pairs, uint32_t rate_hz)
{
    char *s = ring();
    if (!rate_hz) { snprintf(s, 24, "?"); return s; }
    const uint32_t us = (uint32_t)((uint64_t)pairs * 1000000u / rate_hz);
    if (us < 10000u) snprintf(s, 24, "%lu.%lums", (unsigned long)(us / 1000u), (unsigned long)(us / 100u % 10u));
    else if (us < 1000000u) snprintf(s, 24, "%lums", (unsigned long)(us / 1000u));
    else snprintf(s, 24, "%lu.%02lus", (unsigned long)(us / 1000000u), (unsigned long)(us / 10000u % 100u));
    return s;
}

const char *ds_db(int16_t tenths)
{
    char *s = ring();
    const int a = tenths < 0 ? -tenths : tenths;
    snprintf(s, 24, "%s%d.%d", tenths < 0 ? "-" : "", a / 10, a % 10);
    return s;
}

const char *ds_cap_line(int i, int w)
{
    static char s[96];
    const ds_cap_t *c = ds_cap(i);
    if (!c) { s[0] = 0; return s; }
    char what[40];
    if (c->stage == DS_ST_DONE && c->sig.mod == LAP_SIG_CHIRP)
        snprintf(what, sizeof(what), "CHIRP SF%u %s", (unsigned)c->sig.chirp_sf, ds_hzs(c->sig.chirp_bw_hz, false));
    else if (c->stage == DS_ST_DONE)
        snprintf(what, sizeof(what), "%-5s %5s %4lub", ds_mod_name(c->sig.mod), ds_baud(c->sig.baud), (unsigned long)c->nraw);
    else if (c->stage == DS_ST_FAILED)
        snprintf(what, sizeof(what), "%-16s", c->err == LAP_SIG_ENOSIGNAL ? "no signal" : "unreadable");
    else
        snprintf(what, sizeof(what), "%-16s", ds_stage_name(c->stage));
    const int pk = c->meta.peak_tenths_dbfs;
    const int pdb = pk < 0 ? (pk - 5) / 10 : (pk + 5) / 10;     /* whole dB, rounded */
    if (w >= 44)
        snprintf(s, sizeof(s), "#%-3lu %-8s %s %6s %ddB", (unsigned long)c->id, c->clock[0] ? c->clock : "--:--:--",
                 what, ds_dur(c->meta.pairs, c->meta.rate_hz), pdb);
    else if (w >= 30)
        snprintf(s, sizeof(s), "#%-3lu %s %s", (unsigned long)c->id, what, ds_dur(c->meta.pairs, c->meta.rate_hz));
    else
        snprintf(s, sizeof(s), "#%-3lu %s", (unsigned long)c->id, what);
    if ((int)strlen(s) > w && w >= 0 && w < (int)sizeof(s)) s[w] = 0;
    return s;
}

/* ---- braille canvas ------------------------------------------------------- */

#define CV_W 256                /* cells */
#define CV_H 48
static uint8_t cv_dot[CV_H][CV_W];
static uint8_t cv_ink[CV_H][CV_W];
static uint8_t cv_pri[CV_H][CV_W];     /* the weight of the ink a cell shows */
static int cv_w, cv_h;

static void cv_begin(int w, int h)
{
    cv_w = w > CV_W ? CV_W : w;
    cv_h = h > CV_H ? CV_H : h;
    for (int r = 0; r < cv_h; r++) {
        memset(cv_dot[r], 0, (size_t)cv_w);
        memset(cv_ink[r], 0, (size_t)cv_w);
        memset(cv_pri[r], 0, (size_t)cv_w);
    }
}

/* A cell shows one ink: the heaviest put in it wins (later wins a tie), so
   an outline keeps its colour over the fill it shares a cell with. */
enum { PRI_FAINT = 1, PRI_FILL = 2, PRI_EDGE = 3, PRI_MARK = 4 };
static void cv_put(int dx, int dy, uint8_t ink, uint8_t pri)
{
    static const uint8_t bit[2][4] = { { 0x01, 0x02, 0x04, 0x40 }, { 0x08, 0x10, 0x20, 0x80 } };
    if (dx < 0 || dy < 0 || dx >= cv_w * 2 || dy >= cv_h * 4) return;
    cv_dot[dy / 4][dx / 2] |= bit[dx & 1][dy & 3];
    if (pri >= cv_pri[dy / 4][dx / 2]) {
        cv_pri[dy / 4][dx / 2] = pri;
        cv_ink[dy / 4][dx / 2] = ink;
    }
}

static void cv_dot_at(int dx, int dy, uint8_t ink)
{
    cv_put(dx, dy, ink, (ink & LAP_BRIGHT) && (ink & 7) ? PRI_EDGE : PRI_FILL);
}

static void cv_span(int dx, int dy0, int dy1, uint8_t ink)
{
    if (dy0 > dy1) { const int t = dy0; dy0 = dy1; dy1 = t; }
    for (int d = dy0; d <= dy1; d++) cv_dot_at(dx, d, ink);
}

static void cv_span_pri(int dx, int dy0, int dy1, uint8_t ink, uint8_t pri)
{
    if (dy0 > dy1) { const int t = dy0; dy0 = dy1; dy1 = t; }
    for (int d = dy0; d <= dy1; d++) cv_put(dx, d, ink, pri);
}

/* Every other dot from dy0 to dy1, offset by column, so a filled area reads
   as a shade under its outline instead of a solid wall. */
static void cv_hatch(int dx, int dy0, int dy1, uint8_t ink)
{
    if (dy0 > dy1) { const int t = dy0; dy0 = dy1; dy1 = t; }
    for (int d = dy0; d <= dy1; d++)
        if (((d + dx) & 1) == 0) cv_put(dx, d, ink, PRI_FILL);
}

static void cv_flush(int x, int y, uint8_t empty_attr, int16_t empty_ch)
{
    for (int r = 0; r < cv_h; r++)
        for (int c = 0; c < cv_w; c++) {
            if (cv_dot[r][c]) lap_put_cell(x + c, y + r, LAP_BRAILLE(cv_dot[r][c]), DS_A(cv_ink[r][c]));
            else if (empty_ch) lap_put_cell(x + c, y + r, empty_ch, empty_attr);
        }
}

/* ---- pictures ------------------------------------------------------------- */

static int16_t t_lo[CV_W * 2], t_hi[CV_W * 2];

void ds_mark(int x, int y, int w)
{
    ds_put(x, y, w, DS_TEXT, "DISSECT");
    const int ax = x + 8, aw = w - 9 > 16 ? 16 : w - 9;
    if (aw < 3) return;
    /* the newest capture still in RAM, as one row of envelope */
    const ds_cap_t *c = NULL;
    for (int i = ds_caps() - 1; i >= 0; i--) {
        const ds_cap_t *k = ds_cap(i);
        if (k && k->iq && k->pairs) { c = k; break; }
    }
    cv_begin(aw, 1);
    /* kept: it is on every frame, and a capture can be a second of samples */
    static struct { uint32_t id, pairs; int aw; uint8_t stage; int16_t v[32], top; } mark;
    if (c && (mark.id != c->id || mark.pairs != c->pairs || mark.aw != aw || mark.stage != c->stage)) {
        mark.id = 0;
        if (lap_sig_trace(c->iq, 0, c->pairs, LAP_SIG_TRACE_ENV, &c->sig, aw * 2, t_lo, t_hi) >= 0) {
            mark.top = 64;
            for (int i = 0; i < aw * 2; i++) { mark.v[i] = t_hi[i]; if (t_hi[i] > mark.top) mark.top = t_hi[i]; }
            mark.id = c->id; mark.pairs = c->pairs; mark.aw = aw; mark.stage = c->stage;
        }
    }
    if (c && mark.id == c->id) {
        const uint8_t ink = c->stage == DS_ST_DONE ? ds_mod_ink(c->sig.mod) : (LAP_WHITE | LAP_BRIGHT);
        for (int i = 0; i < aw * 2; i++) {
            const int h = (int)((int32_t)mark.v[i] * 3 / mark.top);     /* 0..3 */
            cv_span(i, 3 - (h < 0 ? 0 : h), 3, ink);
        }
    } else {
        for (int i = 0; i < aw * 2; i += 2) cv_dot_at(i, 3, LAP_BLACK | LAP_BRIGHT);
    }
    cv_flush(ax, y, 0, 0);
}

static int msg_at(const ds_cap_t *c, uint32_t pair)
{
    for (int m = 0; m < c->nmsg; m++)
        if (pair >= c->msg[m].start_pair && pair < c->msg[m].end_pair) return m;
    return -1;
}

/* The raw bit of message m that pair falls in, or -1 (before the slicer). */
static int32_t raw_bit_at(const ds_cap_t *c, int m, uint32_t pair)
{
    const lap_sig_msg_t *g = &c->msg[m];
    if (!c->raw_pair || !g->nbits) return -1;
    uint32_t lo = g->first_bit, hi = g->first_bit + g->nbits;
    if (hi > c->nraw) hi = c->nraw;
    if (lo >= hi || c->raw_pair[lo] > pair) return -1;
    while (hi - lo > 1) {
        const uint32_t mid = lo + (hi - lo) / 2;
        if (c->raw_pair[mid] <= pair) lo = mid; else hi = mid;
    }
    return (int32_t)lo;
}

/* The ink of raw bit rb of message m: its field's once the protocol is
   known, else the modulation's. */
static uint8_t raw_bit_ink(const ds_cap_t *c, int m, int32_t rb)
{
    const uint8_t mod = ds_mod_ink(c->sig.mod);
    const ds_proto_t *p = c->proto >= 0 ? ds_proto(c->proto) : NULL;
    const lap_sig_msg_t *g = &c->msg[m];
    if (!p || rb < 0 || !g->nbits || c->stage != DS_ST_DONE || !c->dlen[m]) return mod;
    const uint32_t d = (uint32_t)((uint64_t)((uint32_t)rb - g->first_bit) * c->dlen[m] / g->nbits);
    const int f = ds_field_at(p, d);
    return f < 0 ? mod : ds_field_ink(p->field[f].type);
}

/* Per dot column of the window: the message under it and its ink. */
typedef struct { int8_t msg; uint8_t ink; uint32_t p0, p1; } col_t;
static col_t t_col[CV_W * 2];

static int cmp_u16(const void *a, const void *b)
{
    return (int)*(const uint16_t *)a - (int)*(const uint16_t *)b;
}

/* A centred trace's scale: the 95th in a hundred of the columns' distances
   from zero inside the messages (anywhere when the window holds none), with
   a quarter to spare. FREQUENCY takes the 80th and half as much again: where
   a weak signal dips, one sample's phase jump reads as a spike many times the
   deviation, and a few of those flattened the signal to a line. */
static int32_t swing_scale(int cols, bool freq)
{
    static uint16_t v[CV_W * 4];
    int n = 0;
    for (int pass = 0; pass < 2 && n == 0; pass++)
        for (int i = 0; i < cols; i++) {
            if (t_hi[i] == LAP_SIG_NOISE || (pass == 0 && t_col[i].msg < 0)) continue;
            v[n++] = (uint16_t)(t_hi[i] < 0 ? -(int32_t)t_hi[i] : t_hi[i]);
            v[n++] = (uint16_t)(t_lo[i] < 0 ? -(int32_t)t_lo[i] : t_lo[i]);
        }
    if (!n) return 64;
    qsort(v, (size_t)n, sizeof v[0], cmp_u16);
    const int32_t top = (int32_t)v[(n - 1) * (freq ? 80 : 95) / 100] * (freq ? 6 : 5) / 4;
    return top < 64 ? 64 : top;
}
static int16_t t_top[CV_W * 2], t_bot[CV_W * 2];
#define FAINT_INK (LAP_BLACK | LAP_BRIGHT)

static void columns(const ds_cap_t *c, uint32_t first, uint32_t last, int cols)
{
    const uint64_t span = last - first;
    for (int i = 0; i < cols; i++) {
        col_t *k = &t_col[i];
        k->p0 = first + (uint32_t)(span * (uint32_t)i / (uint32_t)cols);
        k->p1 = first + (uint32_t)(span * (uint32_t)(i + 1) / (uint32_t)cols);
        if (k->p1 <= k->p0) k->p1 = k->p0 + 1;
        const uint32_t mid = k->p0 + (k->p1 - k->p0) / 2;
        const int m = msg_at(c, mid);
        k->msg = (int8_t)m;
        k->ink = m < 0 ? FAINT_INK : raw_bit_ink(c, m, raw_bit_at(c, m, mid));
    }
}

/* Outline and fill inks of column i: the picked message (or all of them,
   hi < 0) bright over its plain shade, the others plain over faint. */
static uint8_t edge_ink(int i, int hi, uint8_t ink)
{
    if (t_col[i].msg < 0) return FAINT_INK;
    if (hi >= 0 && t_col[i].msg != hi) return (uint8_t)((ink & 7) ? (ink & 7) : LAP_WHITE);
    return (uint8_t)(ink | LAP_BRIGHT);
}
static uint8_t fill_ink(int i, int hi, uint8_t ink)
{
    if (t_col[i].msg < 0 || (hi >= 0 && t_col[i].msg != hi)) return FAINT_INK;
    return (uint8_t)((ink & 7) ? (ink & 7) : LAP_WHITE);
}

/* The threshold the slicer used, as a dotted red line at dot row dc. */
static void threshold_line(int cols, int dc)
{
    if (dc < 0 || dc >= cv_h * 4) return;
    for (int i = 0; i < cols; i += 3) cv_put(i, dc, LAP_RED, PRI_FILL);
}

static void trace_env(int cols, int dots, int32_t top, int hi)
{
    const int base = dots - 1;
    for (int i = 0; i < cols; i++) {
        if (t_hi[i] == LAP_SIG_NOISE) { t_top[i] = (int16_t)base; continue; }
        int d = base - (int)((int64_t)t_hi[i] * (dots - 1) / top);
        t_top[i] = (int16_t)(d < 0 ? 0 : d);
    }
    for (int i = 0; i < cols; i++) {
        const int m = t_col[i].msg;
        if (m < 0) {
            /* the floor between bursts: faint, so the bursts stand out */
            cv_put(i, t_top[i], FAINT_INK, PRI_FAINT);
            if (i > 0 && t_col[i - 1].msg >= 0)     /* the falling edge of the burst before */
                cv_span_pri(i, t_top[i], t_top[i - 1], edge_ink(i - 1, hi, t_col[i - 1].ink), PRI_EDGE);
            continue;
        }
        cv_hatch(i, t_top[i] + 1, base, fill_ink(i, hi, t_col[i].ink));
        const int from = i > 0 ? t_top[i - 1] : t_top[i];
        cv_span_pri(i, t_top[i], from > t_top[i] ? from : t_top[i], edge_ink(i, hi, t_col[i].ink), PRI_EDGE);
    }
}

/* FREQUENCY: above the slicer's centre is a 1 (cyan), below a 0 (magenta). */
static uint8_t side_ink(int d, int dc, bool edge, int i, int hi)
{
    const uint8_t base = d <= dc ? LAP_CYAN : LAP_MAGENTA;
    if (t_col[i].msg < 0) return FAINT_INK;
    if (hi >= 0 && t_col[i].msg != hi) return edge ? base : FAINT_INK;
    return edge ? (uint8_t)(base | LAP_BRIGHT) : base;
}

static void trace_freq(int cols, int dots, int32_t top, int hi, int dc)
{
    const int mid = (dots - 1) / 2;
    for (int i = 0; i < cols; i++) {
        if (t_hi[i] == LAP_SIG_NOISE) { t_top[i] = t_bot[i] = (int16_t)mid; continue; }
        t_top[i] = (int16_t)(mid - (int)((int64_t)t_hi[i] * mid / top));
        t_bot[i] = (int16_t)(mid - (int)((int64_t)t_lo[i] * mid / top));
        if (t_top[i] > t_bot[i]) { const int16_t t = t_top[i]; t_top[i] = t_bot[i]; t_bot[i] = t; }
    }
    for (int i = 0; i < cols; i++) {
        if (t_hi[i] == LAP_SIG_NOISE || t_col[i].msg < 0) { cv_put(i, t_top[i], FAINT_INK, PRI_FAINT); continue; }
        for (int d = t_top[i] + 1; d < t_bot[i]; d++)
            if (((d + i) & 1) == 0) cv_put(i, d, side_ink(d, dc, false, i, hi), PRI_FILL);
        /* the upper and lower outlines, joined to the column before */
        const int pt = i > 0 && t_col[i - 1].msg >= 0 ? t_top[i - 1] : t_top[i];
        const int pb = i > 0 && t_col[i - 1].msg >= 0 ? t_bot[i - 1] : t_bot[i];
        const int a0 = t_top[i] < pt ? t_top[i] : pt, a1 = t_top[i] < pt ? pt : t_top[i];
        const int b0 = t_bot[i] < pb ? t_bot[i] : pb, b1 = t_bot[i] < pb ? pb : t_bot[i];
        for (int d = a0; d <= a1; d++) cv_put(i, d, side_ink(d, dc, true, i, hi), PRI_EDGE);
        for (int d = b0; d <= b1; d++) cv_put(i, d, side_ink(d, dc, true, i, hi), PRI_EDGE);
    }
}

/* DEMOD: the demodulated values faint, and over them the bits the slicer
   cut, as a square wave in their fields' inks. */
static void trace_demod(const ds_cap_t *c, int cols, int dots, int32_t top, int hi, bool centred)
{
    const int mid = (dots - 1) / 2, base = dots - 1;
    for (int i = 0; i < cols; i++) {
        if (t_hi[i] == LAP_SIG_NOISE) continue;
        int d0, d1;
        if (centred) {
            d0 = mid - (int)((int64_t)t_hi[i] * mid / top);
            d1 = mid - (int)((int64_t)t_lo[i] * mid / top);
        } else {
            d0 = base - (int)((int64_t)t_hi[i] * (dots - 1) / top);
            d1 = base - (int)((int64_t)(t_lo[i] < 0 ? 0 : t_lo[i]) * (dots - 1) / top);
        }
        cv_put(i, d0, LAP_WHITE, PRI_FAINT);
        cv_put(i, d1, LAP_WHITE, PRI_FAINT);
        cv_hatch(i, d0 + 1, d1 - 1, FAINT_INK);
    }
    if (c->stage < DS_ST_DECODE || !c->raw || !c->raw_pair) return;
    const int yh = dots > 8 ? 1 : 0, yl = dots > 8 ? dots - 2 : dots - 1;
    int prev = -1;
    for (int i = 0; i < cols; i++) {
        const int m = t_col[i].msg;
        if (m < 0) { prev = -1; continue; }
        const lap_sig_msg_t *g = &c->msg[m];
        int32_t rb = raw_bit_at(c, m, t_col[i].p0);
        if (rb < 0) rb = (int32_t)g->first_bit;
        bool has0 = false, has1 = false;
        const uint8_t ink = edge_ink(i, hi, raw_bit_ink(c, m, rb));
        int last_bit = -1, nb = 0;
        for (uint32_t b = (uint32_t)rb; b < g->first_bit + g->nbits && b < c->nraw; b++) {
            if (b != (uint32_t)rb && c->raw_pair[b] >= t_col[i].p1) break;
            if (c->raw[b]) has1 = true; else has0 = true;
            last_bit = c->raw[b] ? 1 : 0;
            nb++;
        }
        const int first_level = c->raw[rb] ? 1 : 0;
        if (nb > 2 && has0 && has1) {
            /* more bits than the column can show: both rails and a light
               fill in the field's ink, so the fields read as bands and the
               values stay visible between them */
            cv_put(i, yh, ink, PRI_MARK);
            cv_put(i, yl, ink, PRI_MARK);
            if ((i & 1) == 0)
                for (int d = yh + 2; d < yl - 1; d += 2) cv_put(i, d, ink, PRI_FILL);
        } else if ((has0 && has1) || (prev >= 0 && prev != first_level)) cv_span_pri(i, yh, yl, ink, PRI_MARK);
        else cv_put(i, has1 ? yh : yl, ink, PRI_MARK);
        prev = last_bit;
    }
}

/* I/Q: the raw samples, I in a lane over Q, each column's min and max. */
static void trace_iq(const int8_t *iq, int cols, int dots, int hi, int x, int y)
{
    static int8_t imin[CV_W * 2], imax[CV_W * 2], qmin[CV_W * 2], qmax[CV_W * 2];
    int32_t amp = 4;
    for (int i = 0; i < cols; i++) {
        int8_t a = 127, b = -128, e = 127, f = -128;
        const uint32_t step = (t_col[i].p1 - t_col[i].p0) > 4096u ? (t_col[i].p1 - t_col[i].p0) / 4096u : 1u;
        for (uint32_t p = t_col[i].p0; p < t_col[i].p1; p += step) {
            const int8_t vi = iq[2 * p], vq = iq[2 * p + 1];
            if (vi < a) a = vi;
            if (vi > b) b = vi;
            if (vq < e) e = vq;
            if (vq > f) f = vq;
        }
        imin[i] = a; imax[i] = b; qmin[i] = e; qmax[i] = f;
        const int32_t m = a < 0 ? -a : a, n = b < 0 ? -b : b, o = e < 0 ? -e : e, q = f < 0 ? -f : f;
        if (m > amp) amp = m;
        if (n > amp) amp = n;
        if (o > amp) amp = o;
        if (q > amp) amp = q;
    }
    const int lane = dots / 2, half = (lane - 1) / 2 > 0 ? (lane - 1) / 2 : 1;
    const int ci = (lane - 1) / 2, cq = lane + (lane - 1) / 2;
    for (int pass = 0; pass < 2; pass++) {
        const int8_t *lo = pass ? qmin : imin, *up = pass ? qmax : imax;
        const int cz = pass ? cq : ci;
        const uint8_t hue = pass ? LAP_MAGENTA : LAP_CYAN;
        for (int i = 0; i < cols; i += 4) cv_put(i, cz, FAINT_INK, PRI_FAINT);      /* the zero line */
        int pt = -1, pb = -1;
        for (int i = 0; i < cols; i++) {
            const int d0 = cz - (int)((int32_t)up[i] * half / amp), d1 = cz - (int)((int32_t)lo[i] * half / amp);
            const uint8_t e = t_col[i].msg < 0 ? FAINT_INK : edge_ink(i, hi, hue), f = fill_ink(i, hi, hue);
            if (t_col[i].msg >= 0) cv_hatch(i, d0 + 1, d1 - 1, f);
            cv_span_pri(i, d0, pt >= 0 ? pt : d0, e, t_col[i].msg < 0 ? PRI_FAINT : PRI_EDGE);
            cv_span_pri(i, d1, pb >= 0 ? pb : d1, e, t_col[i].msg < 0 ? PRI_FAINT : PRI_EDGE);
            pt = d0; pb = d1;
        }
    }
    (void)x; (void)y;
}

/* A trace's columns, kept while the window stays where it is: a second of
   samples is a lot to walk for a picture that has not changed. */
static bool trace_of(const ds_cap_t *c, const int8_t *iq, uint32_t pairs, uint32_t first, uint32_t last, int kind, int cols)
{
    static int16_t lo[CV_W * 2], hi[CV_W * 2];
    static uint32_t id, a, b, n;
    static int k, w;
    static lap_sig_params_t sig;
    if (id != c->id || a != first || b != last || n != pairs || k != kind || w != cols || memcmp(&sig, &c->sig, sizeof(sig))) {
        id = 0;
        if (lap_sig_trace(iq, first, last, kind, &c->sig, cols, lo, hi) < 0) return false;
        id = c->stage > DS_ST_READING ? c->id : 0; a = first; b = last; n = pairs; k = kind; w = cols; sig = c->sig;
    }
    memcpy(t_lo, lo, (size_t)cols * sizeof(lo[0]));
    memcpy(t_hi, hi, (size_t)cols * sizeof(hi[0]));
    return true;
}

void ds_trace(int x, int y, int w, int h, int ci, uint32_t first, uint32_t last, int kind, int hi)
{
    if (w <= 0 || h <= 0) return;
    const ds_cap_t *c = ds_cap(ci);
    uint32_t pairs = 0;
    const int8_t *iq = c ? ds_cap_iq(ci, &pairs) : NULL;
    if (!iq || !pairs) {
        const char *why = !c ? "no capture" : (c->mark & DS_MARK_STAR) ? "loading the samples" : "samples not kept";
        ds_put(x + (w - (int)strlen(why)) / 2, y + h / 2, w, DS_FAINT, "%s", why);
        return;
    }
    if (last > pairs) last = pairs;
    if (first >= last) return;
    cv_begin(w, h);
    const int cols = cv_w * 2, dots = cv_h * 4;
    columns(c, first, last, cols);
    if (kind == DS_TR_IQ) {
        trace_iq(iq, cols, dots, hi, x, y);
        cv_flush(x, y, 0, 0);
        if (h >= 4) {
            const int lane = dots / 2;
            lap_put_cell(x, y + ((lane - 1) / 2) / 4, 'I', DS_A(LAP_CYAN | LAP_BRIGHT));
            lap_put_cell(x, y + (lane + (lane - 1) / 2) / 4, 'Q', DS_A(LAP_MAGENTA | LAP_BRIGHT));
        }
        return;
    }
    if (!trace_of(c, iq, pairs, first, last, kind, cols)) return;
    /* the envelope scales to its loudest column so a weak burst still fills
       the box; the others to most of their swing, and the odd wild column at
       a burst's edge is clipped instead of squashing the rest */
    int32_t top = 64;
    if (kind == DS_TR_ENV) {
        for (int i = 0; i < cols; i++)
            if (t_hi[i] != LAP_SIG_NOISE && t_hi[i] > top) top = t_hi[i];
    } else {
        top = swing_scale(cols, kind == DS_TR_FREQ);
        for (int i = 0; i < cols; i++) {
            if (t_hi[i] == LAP_SIG_NOISE) continue;
            if (t_hi[i] > top) t_hi[i] = (int16_t)top;
            if (t_hi[i] < -top) t_hi[i] = (int16_t)-top;
            if (t_lo[i] > top) t_lo[i] = (int16_t)top;
            if (t_lo[i] < -top) t_lo[i] = (int16_t)-top;
        }
    }
    const int mid = (dots - 1) / 2;
    const bool have_c = (c->sig.have & LAP_SIG_HAVE_CENTER) != 0;
    /* DEMOD of an amplitude modulation sits on a baseline like the envelope */
    const bool centred = !(kind == DS_TR_DEMOD && (c->sig.mod == LAP_SIG_OOK || c->sig.mod == LAP_SIG_ASK));
    int dc = mid;
    if (have_c) dc = centred ? mid - (int)((int64_t)c->sig.center * mid / top)
                             : (dots - 1) - (int)((int64_t)c->sig.center * (dots - 1) / top);
    if (kind == DS_TR_ENV) trace_env(cols, dots, top, hi);
    else if (kind == DS_TR_FREQ) trace_freq(cols, dots, top, hi, dc);
    else trace_demod(c, cols, dots, top, hi, centred);
    if (kind != DS_TR_ENV && have_c) threshold_line(cols, dc);
    cv_flush(x, y, 0, 0);
}

void ds_bit_ruler(int x, int y, int w, int ci, uint32_t first, uint32_t last, int hi)
{
    const ds_cap_t *c = ds_cap(ci);
    if (!c || w <= 0 || last <= first || c->stage < DS_ST_DECODE) return;
    const uint32_t span = last - first;
    const uint8_t mod = ds_mod_ink(c->sig.mod);
    const bool fit = c->raw_pair && c->sig.sps > 0.0f && c->sig.sps * (float)w >= (float)span;
    for (int m = 0; m < c->nmsg; m++) {
        const lap_sig_msg_t *g = &c->msg[m];
        if (g->end_pair <= first || g->start_pair >= last) continue;
        const uint8_t ink = (hi < 0 || m == hi) ? mod : (uint8_t)(mod & 7);
        if (fit) {
            for (uint32_t b = g->first_bit; b < g->first_bit + g->nbits && b < c->nraw; b++) {
                const uint32_t p = c->raw_pair[b];
                if (p < first || p >= last) continue;
                const int col = (int)((uint64_t)(p - first) * (uint32_t)w / span);
                lap_put_cell(x + col, y, c->raw[b] ? '1' : '0', DS_A(c->raw[b] ? ink : (uint8_t)(ink & 7)));
            }
        } else {
            const uint32_t a = g->start_pair < first ? first : g->start_pair;
            const uint32_t e = g->end_pair > last ? last : g->end_pair;
            const int c0 = (int)((uint64_t)(a - first) * (uint32_t)w / span);
            int c1 = (int)((uint64_t)(e - first) * (uint32_t)w / span);
            if (c1 <= c0) c1 = c0 + 1;
            lap_hline(x + c0, y, c1 - c0, '-', DS_A((uint8_t)(ink & 7)));
            lap_put_cell(x + c0, y, '[', DS_A(ink));
            if (c1 - c0 >= 2) lap_put_cell(x + c1 - 1, y, ']', DS_A(ink));
            if (c1 - c0 >= 6) ds_put(x + c0 + 1, y, c1 - c0 - 2, DS_A(ink), "%d", m + 1);
        }
    }
}

/* The board's heat by height: cool at the floor, hot at the top. */
static uint8_t heat_ink(int r)
{
    const int f = ((cv_h - 1 - r) * 100 + 50) / cv_h;
    return f > 86 ? (LAP_WHITE | LAP_BRIGHT) : f > 70 ? (LAP_RED | LAP_BRIGHT) : f > 52 ? (LAP_YELLOW | LAP_BRIGHT)
         : f > 36 ? (LAP_GREEN | LAP_BRIGHT) : f > 20 ? (LAP_CYAN | LAP_BRIGHT) : LAP_CYAN;
}

void ds_draw_spectrum(int x, int y, int w, int h, const float *db, const float *top, int bins, float lo_db, float hi_db,
                 float trig_db)
{
    if (w <= 0 || h <= 0 || !db || bins <= 0 || hi_db <= lo_db) return;
    cv_begin(w, h);
    const int cols = cv_w * 2, dots = cv_h * 4;
    const float per = (float)dots / (hi_db - lo_db);
    /* the trigger, where a burst starts being kept */
    const int dt = dots - (int)((trig_db - lo_db) * per + 0.5f);
    if (dt >= 0 && dt < dots) for (int i = 0; i < cols; i += 3) cv_put(i, dt, LAP_MAGENTA | LAP_BRIGHT, PRI_FAINT);
    for (int i = 0; i < cols; i++) {
        const int b0 = i * bins / cols;
        int b1 = (i + 1) * bins / cols;
        if (b1 <= b0) b1 = b0 + 1;
        float v = -999.0f, t = -999.0f;
        for (int b = b0; b < b1 && b < bins; b++) {
            if (db[b] > v) v = db[b];
            if (top && top[b] > t) t = top[b];
        }
        int hd = (int)((v - lo_db) * per + 0.5f), td = (int)((t - lo_db) * per + 0.5f);
        if (hd < 1) hd = 1;
        if (hd > dots) hd = dots;
        if (td > dots) td = dots;
        for (int d = dots - hd; d < dots; d++) cv_put(i, d, heat_ink(d / 4), PRI_FILL);
        if (td > hd + 1) cv_put(i, dots - td, LAP_WHITE, PRI_FAINT);
    }
    cv_flush(x, y, 0, 0);
}

/* A whole capture's envelope, kept so the map and the small pictures cost
   nothing while it stays the selection. */
typedef struct { uint32_t id, pairs, used; int cols; int16_t v[CV_W * 2], top; } shape_t;
static shape_t shape_kept[3];           /* the list's, the map's and the row's, each its own width */

static const shape_t *shape_of(int ci, const ds_cap_t *c, int cols)
{
    static uint32_t tick;
    if (c->stage <= DS_ST_READING) return NULL;          /* its samples are still coming in */
    shape_t *s = &shape_kept[0];
    for (int i = 0; i < 3; i++) {
        shape_t *k = &shape_kept[i];
        if (k->pairs && k->id == c->id && k->cols == cols) { k->used = ++tick; return k; }
        if (k->used < s->used) s = k;
    }
    uint32_t pairs = 0;
    const int8_t *iq = ds_cap_iq(ci, &pairs);
    if (!iq || !pairs) return NULL;
    if (lap_sig_trace(iq, 0, pairs, LAP_SIG_TRACE_ENV, &c->sig, cols, t_lo, t_hi) < 0) return NULL;
    s->top = 64;
    for (int i = 0; i < cols; i++) {
        s->v[i] = t_hi[i] == LAP_SIG_NOISE ? 0 : t_hi[i];
        if (s->v[i] > s->top) s->top = s->v[i];
    }
    s->id = c->id; s->cols = cols; s->pairs = pairs; s->used = ++tick;
    return s;
}

bool ds_shape(int x, int y, int w, int h, int ci, uint32_t a, uint32_t b)
{
    const ds_cap_t *c = ds_cap(ci);
    if (!c || w <= 0 || h <= 0) return false;
    cv_begin(w, h);
    const int cols = cv_w * 2, dots = cv_h * 4;
    const shape_t *shape = shape_of(ci, c, cols);
    if (!shape) return false;
    if (b > shape->pairs) b = shape->pairs;
    columns(c, 0, shape->pairs, cols);
    const bool part = a > 0 || b < shape->pairs;
    int first = -1, last = -1, prev = dots - 1;
    for (int i = 0; i < cols; i++) {
        const bool in = t_col[i].p1 > a && t_col[i].p0 < b;
        if (in) { if (first < 0) first = i; last = i; }
        int d = dots - 1 - (int)((int32_t)shape->v[i] * (dots - 1) / shape->top);
        if (d < 0) d = 0;
        const bool on = t_col[i].msg >= 0;
        const uint8_t edge = !in || !on ? FAINT_INK : (uint8_t)(t_col[i].ink | LAP_BRIGHT);
        const uint8_t fill = !in || !on ? FAINT_INK : fill_ink(i, -1, t_col[i].ink);
        if (h > 3) {
            cv_hatch(i, d + 1, dots - 1, fill);
            cv_span_pri(i, d, i ? prev : d, edge, on ? PRI_EDGE : PRI_FAINT);
        } else cv_span_pri(i, d, dots - 1, edge, PRI_FILL);
        prev = d;
    }
    if (part && first >= 0) {
        /* the window: a post at each end */
        cv_span_pri(first, 0, dots - 1, LAP_WHITE | LAP_BRIGHT, PRI_MARK);
        cv_span_pri(last, 0, dots - 1, LAP_WHITE | LAP_BRIGHT, PRI_MARK);
    }
    cv_flush(x, y, 0, 0);
    return true;
}

int32_t ds_heaps_span(const int32_t *us, int n)
{
    /* past the longest width that comes back at least three times, so one
       long gap does not squeeze the rest into a corner */
    int32_t most = 0;
    for (int i = 0; i < n; i++) {
        const int32_t u = us[i] < 0 ? -us[i] : us[i];
        if (u <= most) continue;
        int near = 0;
        for (int k = 0; k < n && near < 3; k++) {
            const int32_t o = us[k] < 0 ? -us[k] : us[k];
            near += o > u - u / 5 && o < u + u / 5;
        }
        if (near >= 3 || n < 12) most = u;
    }
    return most < 4 ? 0 : most + most / 5 + 1;
}

void ds_heaps(int x, int y, int w, int h, const int32_t *us, int n, int32_t most, float sym_us, bool high_low)
{
    if (w < 24 || h < 5 || n < 1 || most < 4) return;
    const int lab = 6, gx = x + lab, gw = w - lab, lane = (h - 1) / 2;
    static uint16_t bin[CV_W * 2];
    for (int l = 0; l < 2; l++) {
        cv_begin(gw, lane);
        const int cols = cv_w * 2, dots = cv_h * 4;
        memset(bin, 0, sizeof(bin));
        int top = 1, count = 0;
        for (int i = 0; i < n; i++) {
            const int32_t u = us[i] < 0 ? -us[i] : us[i];
            if ((us[i] > 0) != (l == 0) || u >= most) continue;
            const int b = (int)((int64_t)u * cols / most) & ~1;     /* two dots wide */
            count++;
            if (++bin[b] > top) top = bin[b];
        }
        const uint8_t ink = l ? (LAP_CYAN | LAP_BRIGHT) : (LAP_YELLOW | LAP_BRIGHT);
        /* a line at each whole number of symbols */
        if (sym_us >= 1.0f)
            for (int k = 1; k < 40; k++) {
                const int i = (int)((float)k * sym_us * (float)cols / (float)most);
                if (i >= cols || sym_us * (float)cols / (float)most < 6.0f) break;
                for (int d = 0; d < dots; d += 2) cv_put(i, d, FAINT_INK, PRI_FAINT);
            }
        for (int i = 0; i < cols; i++) {
            cv_put(i, dots - 1, FAINT_INK, PRI_FAINT);
            if (!bin[i & ~1]) continue;
            int d = bin[i & ~1] * (dots - 1) / top;
            cv_span_pri(i, dots - 1 - (d > 0 ? d : 1), dots - 1, ink, PRI_EDGE);
        }
        cv_flush(gx, y + l * lane, 0, 0);
        ds_put(x, y + l * lane + lane - 1, lab, DS_A(ink), "%s", high_low ? (l ? "LOW" : "HIGH") : (l ? "0" : "1"));
        if (lane >= 2) ds_put(x, y + l * lane + lane - 2, lab, DS_DIM, "%d", count);
    }
    const int r = y + 2 * lane;
    ds_put(gx, r, 1, DS_FAINT, "0");
    int right = gx + 2;
    if (sym_us >= 1.0f)
        for (int k = 1; k < 40; k++) {
            const int cx = gx + (int)((float)k * sym_us * (float)gw / (float)most);
            char t[12];
            if (k == 1 && sym_us < 100000.0f) snprintf(t, sizeof(t), "%dus", (int)(sym_us + 0.5f));
            else snprintf(t, sizeof(t), "x%d", k);
            const int l = (int)strlen(t), tx = cx - l / 2;
            if (cx >= gx + gw) break;
            if (tx < right || tx + l > gx + gw) continue;
            ds_put(tx, r, l, k == 1 ? DS_TEXT : DS_DIM, "%s", t);
            right = tx + l + 1;
        }
}

void ds_moves(int x, int y, int w, int h, const uint16_t *moved, uint32_t n, int of, const ds_proto_t *p, uint32_t align,
              int32_t cursor)
{
    if (w <= 0 || h < 1 || !n || of < 1) return;
    cv_begin(w, h);
    const uint32_t cols = (uint32_t)cv_w * 2u;
    const int dots = cv_h * 4;
    for (uint32_t i = 0; i < cols; i++) {
        const uint32_t b0 = i * n / cols;
        uint32_t b1 = (i + 1u) * n / cols;
        if (b1 <= b0) b1 = b0 + 1u;
        uint16_t m = 0;
        for (uint32_t b = b0; b < b1 && b < n; b++) if (moved[b] > m) m = moved[b];
        const int f = b0 >= align ? ds_field_at(p, b0 - align) : -1;
        const uint8_t ink = f >= 0 ? ds_field_ink(p->field[f].type) : LAP_WHITE;
        const bool here = cursor >= 0 && (uint32_t)cursor >= b0 && (uint32_t)cursor < b1;
        cv_put((int)i, dots - 1, m ? (uint8_t)(ink | LAP_BRIGHT) : (uint8_t)((ink & 7) ? (ink & 7) : LAP_WHITE), PRI_FAINT);
        if (m) {
            int d = (int)m * (dots - 1) / of;
            if (d > dots - 1) d = dots - 1;
            /* bits a cell or more wide keep a gap between them */
            const bool gap = cols >= n * 4u && (i + 1u) * n / cols != b0;
            if (!gap) cv_span_pri((int)i, dots - 1 - d, dots - 1, (uint8_t)(ink | LAP_BRIGHT), PRI_EDGE);
        }
        if (here) for (int d = 0; d < dots; d += 2) cv_put((int)i, d, LAP_WHITE | LAP_BRIGHT, PRI_MARK);
    }
    cv_flush(x, y, 0, 0);
}

void ds_level_meter(int x, int y, int w, const lap_burst_status_t *st, int16_t trig_tenths)
{
    if (w < 8) return;
    const int inner = w - 2;
    const int lo = -1200, hi = -200;            /* tenths of dBFS across the meter */
#define POS(t) ((int)(((int32_t)((t) < lo ? lo : (t) > hi ? hi : (t)) - lo) * (inner - 1) / (hi - lo)))
    lap_put_cell(x, y, '[', DS_FRAME);
    lap_put_cell(x + w - 1, y, ']', DS_FRAME);
    if (!st) { lap_hline(x + 1, y, inner, '-', DS_FAINT); return; }
    const int16_t trig = (int16_t)(st->floor_tenths_dbfs + (trig_tenths ? trig_tenths : 30));
    const int pf = POS(st->floor_tenths_dbfs), pt = POS(trig), pl = POS(st->level_tenths_dbfs);
    for (int i = 0; i < inner; i++) {
        int16_t ch = '-';
        uint8_t a = DS_FAINT;
        if (i < pl) { ch = '='; a = i >= pt ? DS_WARN : DS_LIVE; }
        else if (i == pl) { ch = '>'; a = pl >= pt ? DS_WARN : DS_LIVE; }
        if (i == pf) { ch = '|'; a = DS_A(LAP_CYAN | LAP_BRIGHT); }
        if (i == pt) { ch = ':'; a = DS_WARN; }
        lap_put_cell(x + 1 + i, y, ch, a);
    }
#undef POS
}

void ds_activity(int x, int y, int w, int h, uint32_t span_ms)
{
    if (w <= 0 || h <= 0 || !span_ms) return;
    cv_begin(w, h);
    const int cols = cv_w * 2, dots = cv_h * 4;
    for (int i = 0; i < cols; i += 2) cv_dot_at(i, dots - 1, LAP_BLACK | LAP_BRIGHT);  /* the time line */
    const uint32_t now = lap_millis();
    const int sel = ds_sel();
    for (int i = 0; i < ds_caps(); i++) {
        const ds_cap_t *c = ds_cap(i);
        if (!c || !c->got_ms || now - c->got_ms > span_ms) continue;
        const int dc = cols - 1 - (int)((uint64_t)(now - c->got_ms) * (uint32_t)(cols - 1) / span_ms);
        int lvl = (c->meta.peak_tenths_dbfs + 1100) * dots / 900;
        if (lvl < 2) lvl = 2;
        if (lvl > dots) lvl = dots;
        const uint8_t ink = i == sel ? (LAP_WHITE | LAP_BRIGHT)
                          : c->stage == DS_ST_DONE ? ds_mod_ink(c->sig.mod) : LAP_WHITE;
        cv_span(dc, dots - lvl, dots - 1, ink);
    }
    cv_flush(x, y, 0, 0);
}

/* ---- bits ----------------------------------------------------------------- */

int ds_bits_per_cell(int view)
{
    return view == DS_VIEW_BIT ? 1 : view == DS_VIEW_ASC ? 8 : 4;
}

int ds_field_at(const ds_proto_t *p, uint32_t b)
{
    if (!p) return -1;
    for (int f = 0; f < p->nfield; f++)
        if (b >= p->field[f].start && b < p->field[f].end) return f;
    return -1;
}

uint32_t ds_bits_row(int x, int y, int w, const uint8_t *bits, uint32_t n, uint32_t align,
                     const ds_proto_t *p, const ds_bitview_t *v)
{
    const int view = v ? v->view : DS_VIEW_HEX;
    const int bpc = ds_bits_per_cell(view);
    const uint32_t col0 = v ? v->col0 : 0;
    const uint32_t end = n + align;
    uint32_t a = col0;
    for (int i = 0; i < w && a < end; i++, a += (uint32_t)bpc) {
        unsigned val = 0;
        int have = 0, first_b = -1;
        bool differs = false, edited = false;
        for (int k = 0; k < bpc; k++) {
            const uint32_t aa = a + (uint32_t)k;
            val <<= 1;
            if (aa < align || aa >= end) continue;
            const uint32_t b = aa - align;
            val |= bits[b] ? 1u : 0u;
            if (first_b < 0) first_b = (int)b;
            have++;
            if (v && v->diff && aa < v->ndiff && v->diff[aa]) differs = true;
            if (v && v->changed && b < v->nchanged && v->changed[b]) edited = true;
        }
        if (!have) { lap_put_cell(x + i, y, ' ', DS_DIM); continue; }
        int16_t ch;
        if (view == DS_VIEW_BIT) ch = val ? '1' : '0';
        else if (view == DS_VIEW_HEX) ch = "0123456789abcdef"[val & 15];
        else ch = (val >= 32 && val < 127) ? (int16_t)val : '.';
        const int f = ds_field_at(p, (uint32_t)first_b);
        uint8_t ink = ds_field_ink(f >= 0 ? p->field[f].type : 0);
        uint8_t attr = DS_A(ink);
        if (have < bpc) attr = DS_A((uint8_t)(ink & 7));          /* a part cell at an edge */
        if (v && v->diff && !differs) attr = DS_FAINT;            /* the same as the reference row */
        if (v && f >= 0 && f == v->pick) attr = LAP_ATTR(ink, LAP_BLUE);
        if (edited) attr = DS_EDITED;
        if (v && v->marking && a + (uint32_t)bpc > v->mark_a && a <= v->mark_b)
            attr = LAP_ATTR(LAP_BLACK, LAP_MAGENTA | LAP_BRIGHT);
        if (v && v->cursor >= 0 && (uint32_t)v->cursor >= a && (uint32_t)v->cursor < a + (uint32_t)bpc) attr = DS_CURSOR;
        lap_put_cell(x + i, y, ch, attr);
    }
    return a > end ? end : a;
}

void ds_field_band(int x, int y, int w, const ds_proto_t *p, uint32_t align, const ds_bitview_t *v)
{
    if (!p || w <= 0) return;
    const int bpc = ds_bits_per_cell(v ? v->view : DS_VIEW_HEX);
    const uint32_t col0 = v ? v->col0 : 0;
    lap_hline(x, y, w, ' ', DS_DIM);
    for (int f = 0; f < p->nfield; f++) {
        const uint32_t a0 = p->field[f].start + align, a1 = p->field[f].end + align;
        if (a1 <= col0) continue;
        int c0 = a0 <= col0 ? 0 : (int)((a0 - col0) / (uint32_t)bpc);
        int c1 = (int)((a1 - col0 + (uint32_t)bpc - 1) / (uint32_t)bpc);
        if (c0 >= w) break;
        if (c1 > w) c1 = w;
        if (c1 <= c0) c1 = c0 + 1;
        const uint8_t ink = ds_field_ink(p->field[f].type);
        const bool picked = v && v->pick == f;
        lap_hline(x + c0, y, c1 - c0, '-', picked ? LAP_ATTR(ink, LAP_BLUE) : DS_A((uint8_t)(ink & 7)));
        lap_put_cell(x + c0, y, '|', picked ? LAP_ATTR(ink, LAP_BLUE) : DS_A(ink));
        if (c1 - c0 >= 2)
            ds_put(x + c0 + 1, y, c1 - c0 - 1, picked ? LAP_ATTR(LAP_WHITE | LAP_BRIGHT, LAP_BLUE) : DS_A(ink),
                   "%s", ds_field_label(p, f));
    }
}
