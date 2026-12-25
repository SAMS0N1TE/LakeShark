/* LAKE TV screen (scr_tv.c): the parts with no drawing in them, so the
   bench can check them (bench/tests/test_tv_logic.c). How OPTIONS packs
   into the two saved words, which number a viewer sees for a lineup entry,
   and how wide the GUIDE grid's window is. */
#ifndef SCR_TV_LOGIC_H
#define SCR_TV_LOGIC_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include "tv_lab.h"

/* Modes match the lineup's kinds: TV is video, RADIO sound only, TEXT pages. */
enum { TV_UI_TV = TV_KIND_VIDEO, TV_UI_RADIO = TV_KIND_RADIO, TV_UI_TEXT = TV_KIND_TEXT, TV_UI_MODES = 3 };

/* Everything OPTIONS sets, saved as two packed words and a frequency. */
typedef struct {
    uint8_t lower;       /* below the set: 0 stream tape, 1 channel list, 2 both */
    uint8_t osd;         /* on-screen number: 0 off, 1 3 s after a change, 2 6 s, 3 always */
    uint8_t span;        /* signal history: 0 one minute, 1 two, 2 five */
    uint8_t start_on;    /* 0 last channel, 1 lowest channel, 2 the guide */
    uint8_t conceal;     /* 0 hold picture, 1 hold tiles, 2 show damage */
    uint8_t page_timer;  /* LAKETEXT next page: 0 off, 1 10 s, 2 20 s, 3 30 s */
    uint8_t surf;        /* SURF every: 0 5 s, 1 10 s, 2 30 s */
    uint8_t mode;        /* the mode last used */
    uint8_t last_ch;     /* TV channel number last watched, 0 none */
    uint8_t band;        /* 0 915 MHz, 1 2445 MHz */
    bool other_band;     /* search the other band when lost */
    bool parity, half, mute, keep_sound;
    uint8_t volume;      /* 0..100 */
    uint8_t jitter;      /* x 50 ms, 0..10 */
    uint8_t lockx;       /* lock timeout = 400 + 200 x, 0..23 */
    uint8_t hidden;      /* TV channel n skipped by CH -/+ when bit n-2 is set, n 2..9 */
    uint16_t start_page; /* 100..199 */
    uint32_t freq;       /* manual frequency, 0 band centre */
} tv_ui_opts_t;

static inline void tv_ui_opts_defaults(tv_ui_opts_t *o)
{
    memset(o, 0, sizeof(*o));
    o->lower = 2; o->osd = 1; o->surf = 1; o->other_band = true; o->parity = true;
    o->volume = 60; o->jitter = 3; o->lockx = 6;
    o->start_page = 100;
}

/* a: lower 0-1, osd 2-3, span 4-5, start_on 6-7, band 10, conceal 11-12,
   page_timer 13-14, surf 15-16, mode 17-18, other_band 19, parity 20,
   half 21, mute 22, keep_sound 23, last_ch 24-30, 31 saved at least once.
   b: volume 0-6, jitter 7-10, lockx 11-15, start_page - 100 16-22,
   hidden 24-31. */
static inline void tv_ui_opts_pack(const tv_ui_opts_t *o, uint32_t *a, uint32_t *b, uint32_t *freq)
{
    *a = (uint32_t)(o->lower & 3) | (uint32_t)(o->osd & 3) << 2 | (uint32_t)(o->span & 3) << 4 |
         (uint32_t)(o->start_on & 3) << 6 | (uint32_t)(o->band & 1) << 10 | (uint32_t)(o->conceal & 3) << 11 |
         (uint32_t)(o->page_timer & 3) << 13 | (uint32_t)(o->surf & 3) << 15 | (uint32_t)(o->mode & 3) << 17 |
         (uint32_t)o->other_band << 19 | (uint32_t)o->parity << 20 | (uint32_t)o->half << 21 |
         (uint32_t)o->mute << 22 | (uint32_t)o->keep_sound << 23 | (uint32_t)(o->last_ch & 127) << 24 | 1u << 31;
    *b = (uint32_t)(o->volume & 127) | (uint32_t)(o->jitter & 15) << 7 | (uint32_t)(o->lockx & 31) << 11 |
         (uint32_t)((o->start_page - 100) & 127) << 16 | (uint32_t)o->hidden << 24;
    *freq = o->freq;
}

/* The saved words back into options, out-of-range fields reset. Defaults
   when nothing was ever saved; false then. */
static inline bool tv_ui_opts_unpack(tv_ui_opts_t *o, bool saved, uint32_t a, uint32_t b, uint32_t freq)
{
    tv_ui_opts_defaults(o);
    if (!saved || !(a >> 31)) return false;
    o->lower = a & 3; o->osd = a >> 2 & 3; o->span = a >> 4 & 3; o->start_on = a >> 6 & 3;
    o->band = a >> 10 & 1; o->conceal = a >> 11 & 3; o->page_timer = a >> 13 & 3; o->surf = a >> 15 & 3;
    o->mode = a >> 17 & 3; o->other_band = a >> 19 & 1; o->parity = a >> 20 & 1; o->half = a >> 21 & 1;
    o->mute = a >> 22 & 1; o->keep_sound = a >> 23 & 1; o->last_ch = a >> 24 & 127;
    o->volume = b & 127; o->jitter = b >> 7 & 15; o->lockx = b >> 11 & 31;
    o->start_page = (uint16_t)(100 + (b >> 16 & 127));
    o->hidden = b >> 24 & 255;
    o->freq = freq;
    if (o->lower > 2) o->lower = 0;
    if (o->span > 2) o->span = 0;
    if (o->start_on > 2) o->start_on = 0;
    if (o->conceal > 2) o->conceal = 0;
    if (o->surf > 2) o->surf = 1;
    if (o->mode >= TV_UI_MODES) o->mode = TV_UI_TV;
    if (o->volume > 100) o->volume = 60;
    if (o->jitter > 10) o->jitter = 3;
    if (o->lockx > 23) o->lockx = 6;
    if (o->start_page > 199) o->start_page = 100;
    return true;
}

/* Lineup entries of one kind, in lineup order: their indexes into `idx`. */
static inline int tv_ui_of_kind(const tv_lab_channel_t *line, int n, int kind, int *idx)
{
    int k = 0;
    for (int i = 0; i < n && i < TV_LAB_MAX_CHANNELS; i++)
        if ((int)line[i].kind == kind) idx[k++] = i;
    return k;
}

/* The number a viewer sees for entry i: the station's for TV and TEXT,
   1..N among the radio entries for RADIO. 0 for no entry. */
static inline int tv_ui_shown_number(const tv_lab_channel_t *line, int n, int i)
{
    if (i < 0 || i >= n || i >= TV_LAB_MAX_CHANNELS) return 0;
    if (line[i].kind == TV_KIND_RADIO) {
        int idx[TV_LAB_MAX_CHANNELS];
        const int m = tv_ui_of_kind(line, n, TV_KIND_RADIO, idx);
        for (int k = 0; k < m; k++) if (idx[k] == i) return k + 1;
    }
    return line[i].number;
}

/* The GUIDE grid's window in seconds: an hour, as cable had it, unless the
   station's files are short; then it narrows until the shortest programme
   on now (of the `n` entries in idx) gets ten of the grid's `gw` columns,
   down to five minutes. */
static inline int tv_ui_guide_span(const tv_lab_channel_t *line, const int *idx, int n, int gw)
{
    static const int spans[] = { 3600, 1800, 900, 600, 300 };
    int shortest = 0;
    for (int k = 0; k < n; k++) {
        const int len = (int)line[idx[k]].now_length_s;
        if (len > 0 && (!shortest || len < shortest)) shortest = len;
    }
    int span = 3600;
    for (int k = 0; k < (int)(sizeof(spans) / sizeof(spans[0])); k++) {
        span = spans[k];
        if (!shortest || (long)shortest * gw / span >= 10) break;
    }
    return span;
}

/* GUIDE's columns: the channel name's width, and the grid's to its right. */
static inline int tv_ui_guide_name_w(int cols) { return cols >= 56 ? 12 : 10; }
static inline int tv_ui_guide_grid_w(int cols) { return cols - (tv_ui_guide_name_w(cols) + 5); }

/* What arrived, a quarter second a sample, newest first, split by what it
   carried: the graph under a square face's picture. From the receiver's own
   running totals, so a stall in the drawing shows as its true average and
   never as a gap or a spike. */
#define TV_RATE_N 96                 /* two a cell */
#define TV_RATE_MS 250
#define TV_RATE_WIRE 192             /* bytes a packet is on the air */
enum { TV_RATE_MINE, TV_RATE_OTHER, TV_RATE_GUIDE, TV_RATE_REPAIR, TV_RATE_LANES };
typedef struct {
    uint32_t pkts[TV_RATE_LANES], missed, fixed, at_ms;     /* the totals last read, and when */
    int n;
    bool primed;
    uint16_t kbps[TV_RATE_LANES][TV_RATE_N];
    uint8_t lost[TV_RATE_N], mended[TV_RATE_N];
} tv_rate_t;

static inline uint8_t tv_rate_share(uint32_t d, uint32_t k, uint32_t step)
{
    const uint32_t v = (uint32_t)((uint64_t)d * (k + 1) / step - (uint64_t)d * k / step);
    return (uint8_t)(v > 255 ? 255 : v);
}
/* True when samples were added. Totals that went back (a new channel, a
   restarted receiver) count from nothing, not as four billion packets. */
static inline bool tv_rate_add(tv_rate_t *g, const uint32_t pkts[TV_RATE_LANES], uint32_t missed, uint32_t fixed, uint32_t now_ms)
{
    const uint32_t dt = now_ms - g->at_ms;
    if (g->primed && dt < TV_RATE_MS) return false;
    const bool was = g->primed;
    uint32_t dp[TV_RATE_LANES];
    for (int l = 0; l < TV_RATE_LANES; l++) { dp[l] = pkts[l] >= g->pkts[l] ? pkts[l] - g->pkts[l] : 0; g->pkts[l] = pkts[l]; }
    const uint32_t dm = missed >= g->missed ? missed - g->missed : 0, df = fixed >= g->fixed ? fixed - g->fixed : 0;
    g->primed = true;
    g->missed = missed; g->fixed = fixed; g->at_ms = now_ms;
    if (!was) return false;
    uint32_t step = (dt + TV_RATE_MS / 2) / TV_RATE_MS;
    if (step > TV_RATE_N) step = TV_RATE_N;
    for (int l = 0; l < TV_RATE_LANES; l++) {
        const uint64_t kb = (uint64_t)dp[l] * TV_RATE_WIRE * 8 / dt;    /* bits a millisecond is kbit/s */
        memmove(g->kbps[l] + step, g->kbps[l], (TV_RATE_N - step) * sizeof(g->kbps[0][0]));
        for (uint32_t k = 0; k < step; k++) g->kbps[l][k] = (uint16_t)(kb > 65535 ? 65535 : kb);
    }
    memmove(g->lost + step, g->lost, TV_RATE_N - step);
    memmove(g->mended + step, g->mended, TV_RATE_N - step);
    for (uint32_t k = 0; k < step; k++) {
        g->lost[k] = tv_rate_share(dm, k, step);
        g->mended[k] = tv_rate_share(df, k, step);
    }
    g->n = g->n + (int)step > TV_RATE_N ? TV_RATE_N : g->n + (int)step;
    return true;
}
/* Over the last second, for the number beside the line. */
static inline unsigned tv_rate_now(const tv_rate_t *g, int lane)
{
    unsigned sum = 0;
    const int n = g->n < 4 ? g->n : 4;
    for (int i = 0; i < n; i++) sum += g->kbps[lane][i];
    return n ? sum / (unsigned)n : 0;
}
static inline unsigned tv_rate_all(const tv_rate_t *g)
{
    unsigned sum = 0;
    for (int l = 0; l < TV_RATE_LANES; l++) sum += tv_rate_now(g, l);
    return sum;
}
/* A line's own scale over the last n samples. It starts at nothing unless
   the line never comes down that far: then its swings get the rows, and the
   number beside it says how much it is. */
static inline void tv_rate_span(const tv_rate_t *g, int lane, int n, unsigned *lo, unsigned *hi)
{
    unsigned a = 65535, b = 0;
    if (n > g->n) n = g->n;
    for (int i = 0; i < n; i++) {
        if (g->kbps[lane][i] < a) a = g->kbps[lane][i];
        if (g->kbps[lane][i] > b) b = g->kbps[lane][i];
    }
    if (a > b) a = 0;
    if (b < 16) b = 16;
    if (a * 2 < b) a = 0;
    else { const unsigned room = (b - a) / 2 > b / 16 ? (b - a) / 2 : b / 16; a = a > room ? a - room : 0; }
    *lo = a / 8 * 8;
    *hi = (b + 7) / 8 * 8;
}
static inline unsigned tv_rate_sum(const uint8_t *v, int n)
{
    unsigned sum = 0;
    for (int i = 0; i < n; i++) sum += v[i];
    return sum;
}
/* 1, 2-3, 4-9, 10 or more packets: one to four dots. */
static inline int tv_rate_mark(unsigned n) { return n >= 10 ? 4 : n >= 4 ? 3 : n >= 2 ? 2 : (int)n; }

/* A weak signal: more than 5 % of the packets missing for two seconds, until
   less than 3 % have been for two. `since_ms` is when it last changed. */
typedef struct { bool on, turning; uint32_t turn_ms, since_ms; } tv_weak_t;
static inline bool tv_weak_step(tv_weak_t *w, bool locked, unsigned loss_pm, uint32_t now)
{
    if (!locked) { w->on = w->turning = false; return false; }
    if (w->on ? loss_pm >= 30 : loss_pm <= 50) { w->turning = false; return w->on; }
    if (!w->turning) { w->turning = true; w->turn_ms = now; }
    else if (now - w->turn_ms >= 2000) { w->on = !w->on; w->turning = false; w->since_ms = now; }
    return w->on;
}

#endif
