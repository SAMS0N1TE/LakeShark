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

#endif
