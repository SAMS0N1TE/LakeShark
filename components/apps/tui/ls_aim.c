#include "ls_aim.h"
#include "ls_bearing.h"
#include "ls_bearing_view.h"
#include "ls_braille.h"
#include "ls_calls.h"
#include "ls_i18n.h"
#include "ls_plate.h"
#include "ls_slide.h"
#include "ls_tui_ui.h"
#include "esp_attr.h"
#include "esp_timer.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#define A(fg) TUI_ATTR((fg), TUI_BLACK)
#define BRIGHT(h) A((uint8_t)((h) | TUI_BRIGHT))
#define DIM LS_ATTR_DIM

/* The last two minutes in half seconds, [0] the newest, NAN where nothing
   was measured. */
#define SLOTS 240
#define SLOT_US 500000
static EXT_RAM_BSS_ATTR float slot[SLOTS];
static int slot_n;                      /* readings in the newest */
static int64_t slot_id;
static EXT_RAM_BSS_ATTR ls_brg_map_t map;
static EXT_RAM_BSS_ATTR ls_brg_live_t live;
static uint32_t last_serial;
static float now_dbm;
static int64_t now_us;
static float look_deg;                  /* the heading and the time the level before came at */
static int64_t look_us;

void ls_aim_clear(void)
{
    ls_brg_clear(&map);
    for (int i = 0; i < SLOTS; i++) slot[i] = NAN;
    slot_n = 0;
    slot_id = esp_timer_get_time() / SLOT_US;
    last_serial = 0;
    now_dbm = NAN;
    look_us = 0;
}

void ls_aim_open(void) { ls_brg_live_begin(); ls_aim_clear(); ls_brg_live(&live); }
void ls_aim_close(void) { ls_brg_live_end(); }

static void slide(int64_t t)
{
    for (int64_t id = t / SLOT_US; slot_id < id; slot_id++) {
        if (id - slot_id > SLOTS) { slot_id = id - SLOTS; }
        memmove(slot + 1, slot, sizeof(slot) - sizeof(slot[0]));
        slot[0] = NAN;
        slot_n = 0;
    }
}

/* A receiver that takes seconds over one level measured it over all the ways
   the board pointed meanwhile, so it is put down for each of them: 25
   degrees for a board held still, less than an antenna's own width. */
static void lay(float dbm, int64_t t)
{
    ls_brg_head_t h = live.head;
    const int64_t took = t - look_us;
    const bool slow = look_us && took > 1200000 && took < 6000000 && LS_BRG_HEAD_USABLE(h.state) && isfinite(h.deg) && isfinite(look_deg);
    const float swept = slow ? fmodf(h.deg - look_deg + 540.0f, 360.0f) - 180.0f : 0;
    const float from = h.deg - (swept > 0 ? swept : 0);
    look_us = t;
    look_deg = h.deg;
    if (!slow) { (void)ls_brg_add(&map, &h, live.motion, true, dbm, t); return; }
    if (fabsf(swept) > 100) return;                 /* too fast to say which way it was */
    const float wide = fabsf(swept) < 25 ? 25 : fabsf(swept);
    for (float d = 0; d <= wide; d += 5) {
        h.deg = fmodf(from - (wide - fabsf(swept)) / 2 + d + 360.0f, 360.0f);
        (void)ls_brg_add(&map, &h, live.motion, true, dbm, t);
    }
}

void ls_aim_level(float dbm, int64_t heard_us, uint32_t serial)
{
    const int64_t t = esp_timer_get_time();
    if (serial == last_serial || !isfinite(dbm)) return;
    last_serial = serial;
    slide(t);
    slot[0] = slot_n ? (slot[0] * slot_n + dbm) / (slot_n + 1) : dbm;
    if (slot_n < 100) slot_n++;
    now_dbm = dbm;
    now_us = heard_us;
    /* a level from before the board last turned belongs to another heading */
    if (t - heard_us < 1500000) lay(dbm, t);
}

static void put(tui_surface *sf, tui_rect c, int x, int y, const char *s, uint8_t at) { tui_put_str(sf, c, x, y, s, at); }

static void figure(tui_surface *sf, tui_rect c, const char *name, const char *value, uint8_t ink)
{
    put(sf, c, c.x, c.y, ls_tr(name), DIM);
    if (ls_calls_big_width(value) > c.w) { put(sf, c, c.x, c.y + 2, value, ink); return; }
    const int sign = value[0] == '-';           /* the big digits have no minus */
    if (sign) put(sf, c, c.x, c.y + 2, "-", ink);
    ls_calls_big_text(sf, c, c.x + sign, c.y + 1, value + sign, ink);
}

/* The level against the clock, the best of it as a line across. */
static void past(tui_surface *sf, tui_rect r, int best)
{
    static const uint8_t bit[2][4] = { { 0x01, 0x02, 0x04, 0x40 }, { 0x08, 0x10, 0x20, 0x80 } };
    char t[24];
    const tui_rect g = tui_rect_make(r.x + 5, r.y, r.w - 5, r.h - 1);
    const int cols = g.w * 2 < SLOTS ? g.w * 2 : SLOTS, dots = g.h * 4;
    float lo = 1e9f, hi = -1e9f;
    for (int i = 0; i < cols; i++) if (isfinite(slot[i])) { lo = fminf(lo, slot[i]); hi = fmaxf(hi, slot[i]); }
    if (hi < lo || g.w < 10 || g.h < 2) return;
    lo -= 2; hi += 1;
    if (hi - lo < 15) lo = hi - 15;
    snprintf(t, sizeof(t), "%4.0f", hi);
    put(sf, r, r.x, g.y, t, DIM);
    snprintf(t, sizeof(t), "%4.0f", lo);
    put(sf, r, r.x, g.y + g.h - 1, t, DIM);
    const int by = best >= 0 ? (int)lrintf((slot[best] - lo) * (float)(dots - 1) / (hi - lo)) : -1;
    if (by >= 0) for (int x = g.x; x < g.x + g.w; x++) tui_put_char(sf, r, x, g.y + g.h - 1 - by / 4, '-', A(TUI_GREEN));
    for (int col = 0; col < g.w; col++) {
        int from[2] = { -1, -1 }, to[2] = { -1, -1 };
        for (int k = 0; k < 2; k++) {
            const int i = (g.w - 1 - col) * 2 + (1 - k);
            if (i >= cols || !isfinite(slot[i])) continue;
            /* joined to the reading before it, up to five seconds back */
            int p = i + 1;
            while (p < cols && p <= i + 10 && !isfinite(slot[p])) p++;
            const int y = (int)lrintf((slot[i] - lo) * (float)(dots - 1) / (hi - lo));
            const int was = p < cols && p <= i + 10 ? (int)lrintf((slot[p] - lo) * (float)(dots - 1) / (hi - lo)) : y;
            from[k] = y < was ? y : was;
            to[k] = y > was ? y : was;
        }
        for (int row = 0; row < g.h; row++) {
            int bits = 0;
            for (int k = 0; k < 2; k++)
                for (int d = 0; d < 4; d++) {
                    const int level = (g.h - 1 - row) * 4 + (3 - d);
                    if (from[k] >= 0 && level >= from[k] && level <= to[k]) bits |= bit[k][d];
                }
            if (bits) ls_braille_put(sf, r, g.x + col, g.y + row, (int16_t)(0x2800 | bits),
                                     BRIGHT(row < g.h / 3 ? TUI_YELLOW : row < 2 * g.h / 3 ? TUI_GREEN : TUI_CYAN));
        }
    }
    snprintf(t, sizeof(t), "%d s ago", cols / 2);
    put(sf, r, g.x, r.y + r.h - 1, t, DIM);
    put(sf, r, r.x + r.w - 3, r.y + r.h - 1, "now", DIM);
}

/* What a person may walk on: "sure" only where the true way also lies within the +- (test_ls_aim). */
static const char *sure(const ls_brg_fix_t *f) { return f->confidence >= 70 && f->spread <= 25 ? "sure" : f->confidence >= 40 && f->spread <= 45 ? "likely" : "not sure"; }

void ls_aim_draw(tui_surface *sf, tui_rect r, const char *quality, const char *none)
{
    const int64_t t = esp_timer_get_time();
    slide(t);
    ls_brg_live(&live);
    ls_brg_fix_t f;
    /* two minutes, as the graph: a receiver that looks every few seconds takes a minute for a circle */
    ls_brg_fix(&map, LS_BRG_PEAK, t, (int64_t)SLOTS * SLOT_US, &f);
    const bool compass = LS_BRG_HEAD_USABLE(live.head.state) && isfinite(live.head.deg);
    char s[80], v[16];
    if (compass) snprintf(s, sizeof(s), "COMPASS +-%.0f", live.head.sigma);
    else snprintf(s, sizeof(s), "%s", live.head.state == LS_BRG_HEAD_NOCAL ? "COMPASS NOT CALIBRATED" : live.head.state == LS_BRG_HEAD_BENT ? "COMPASS DISTURBED" : "NO COMPASS");
    const tui_rect in = ls_plate(sf, r, r, TUI_CYAN, "WHICH WAY", ls_tr(s), compass ? TUI_GREEN : TUI_YELLOW);
    if (in.w <= 0) return;
    int best = -1, readings = 0;
    for (int i = 0; i < SLOTS; i++) {
        if (!isfinite(slot[i])) continue;
        readings++;
        if (best < 0 || slot[i] > slot[best]) best = i;
    }
    if (best < 0) {
        put(sf, in, in.x, in.y + 1, none ? ls_tr(none) : "", BRIGHT(TUI_WHITE));
        return;
    }
    const float under = slot[best] - now_dbm;
    const bool stale = t - now_us > 8000000;
    /* three figures: what to do, the level, the best of it */
    const int w = in.w / 3;
    tui_rect c = tui_rect_make(in.x, in.y, w - 1, 4);
    const char *word;
    uint8_t ink = BRIGHT(TUI_YELLOW);
    if (compass && f.valid) {
        float off = fmodf(f.bearing - live.head.deg + 540.0f, 360.0f) - 180.0f;
        const bool there = fabsf(off) < 12;
        word = there ? "HOLD IT THERE" : off < 0 ? "TURN LEFT" : "TURN RIGHT";
        if (there) ink = BRIGHT(TUI_GREEN);
        snprintf(v, sizeof(v), "%.0f", fabsf(off));
    } else if (compass) {
        word = "DEG TURNED";
        snprintf(v, sizeof(v), "%d", f.coverage);
    } else {
        const bool there = under < 2;
        word = there ? "AT THE BEST" : "dB TO BEST";
        if (there) ink = BRIGHT(TUI_GREEN);
        snprintf(v, sizeof(v), "%.0f", under > 0 ? under : 0);
    }
    figure(sf, c, word, v, ink);
    c.x += w;
    snprintf(v, sizeof(v), "%.0f", now_dbm);
    figure(sf, c, stale ? "LAST LEVEL" : "dBm NOW", v, stale ? DIM : BRIGHT(TUI_WHITE));
    c.x += w;
    snprintf(v, sizeof(v), "%.0f", slot[best]);
    snprintf(s, sizeof(s), best < 200 ? "BEST %ds AGO" : "BEST 2m AGO", best / 2);
    figure(sf, c, best < 2 ? "BEST IS NOW" : s, v, BRIGHT(TUI_GREEN));

    /* one line on the answer, one on what comes in */
    int y = in.y + 5;
    if (compass && f.valid) {
        if (f.ambiguous && isfinite(f.alt))
            snprintf(s, sizeof(s), "%.0f %s or %.0f %s, as loud as each other", fmodf(f.bearing + 360, 360), ls_brg_point(f.bearing), fmodf(f.alt + 360, 360), ls_brg_point(f.alt));
        else snprintf(s, sizeof(s), "%.0f %s +-%.0f, %s, %.0f dB over the worst", fmodf(f.bearing + 360, 360), ls_brg_point(f.bearing), f.spread, sure(&f), f.contrast);
        put(sf, in, in.x, y, s, f.confidence >= 40 && !f.ambiguous ? BRIGHT(TUI_YELLOW) : A(TUI_WHITE));
    } else if (compass) put(sf, in, in.x, y, live.motion == LS_BRG_WALKING ? "Walking: stand still and turn" : "Turn slowly once round", A(TUI_WHITE));
    else {
        float lo = slot[best];
        for (int i = 0; i < SLOTS; i++) if (isfinite(slot[i]) && slot[i] < lo) lo = slot[i];
        snprintf(s, sizeof(s), slot[best] - lo < 4 ? "%.0f dB between best and worst: no way stands out" : "%.0f dB between best and worst", slot[best] - lo);
        put(sf, in, in.x, y, s, slot[best] - lo < 4 ? A(TUI_WHITE) : BRIGHT(TUI_YELLOW));
    }
    y++;
    if (quality) { put(sf, in, in.x, y, quality, A(TUI_CYAN)); y++; }
    y++;
    /* the circle where there is a compass, the clock under or beside it */
    tui_rect left = tui_rect_make(in.x, y, in.w, in.y + in.h - y);
    if (compass && left.h >= 9) {
        tui_rect rose = left;
        if (in.w >= 60) { rose.w = in.w / 2; left.x += rose.w + 1; left.w -= rose.w + 1; }
        else { rose.h = left.h >= 18 ? left.h - (left.h / 4 > 5 ? left.h / 4 : 5) - 1 : left.h; left.y += rose.h + 1; left.h -= rose.h + 1; }
        const ls_brg_view_t bv = { .map = &map, .fix = &f, .head = &live.head, .pitch = live.pitch, .roll = live.roll,
                                   .heading_up = true, .now_us = t };
        ls_brg_draw(sf, rose, &bv);
    }
    if (left.h >= 3) past(sf, left, best);
}
