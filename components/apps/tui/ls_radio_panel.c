#include "ls_radio_panel.h"
#include "ls_level.h"
#include "ls_key_face.h"
#include "esp_timer.h"
#include <stdlib.h>
#include "ls_slide.h"
#include "ls_square_list.h"
#include "ls_deskui.h"
#include "ls_box.h"
#include "ls_slider_drag.h"
#include "ls_numpad.h"
#include "ls_radio_select.h"
#include "ls_glyph.h"
#include "ls_braille.h"
#include "ls_tui.h"
#include "ls_i18n.h"
#include "ls_tui_screen.h"
#include "ls_scan_options.h"
#include "scan_engine.h"
#include "esp_attr.h"
#include "scan_channels.h"
#include <stdio.h>
#include <string.h>
#include "ls_cold.h"
#include "ls_textpack.h"

/* A key on a square face is an outline on the page's own black, not a
   textured field with a black box behind its word. */
static bool key_outline(tui_surface *sf, tui_rect r, uint8_t edge)
{
    if (!ls_tui_is_square() || r.h < 3 || r.w < 3) return false;
    tui_fill(sf, r, ' ', TUI_ATTR(TUI_WHITE, TUI_BLACK));
    ls_rframe(sf, r, r, '-', edge);
    return true;
}

static const uint8_t cyan = TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK);
static const uint8_t amber = TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK);
static const uint8_t white = TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK);

static void line(tui_surface *sf, tui_rect a, int row, const char *text, uint8_t attr)
{
    tui_rect clip = tui_rect_make(a.x + 1, a.y, a.w - 2, a.h);
    tui_put_str(sf, clip, a.x + 2, a.y + row, text, attr);
}

void ls_radio_digits_draw(tui_surface *sf, tui_rect a, int row, const char *text,
                          uint8_t attr)
{
    static const uint8_t digits[10][5] = {
        {7, 5, 5, 5, 7}, {2, 6, 2, 2, 7}, {7, 1, 7, 4, 7}, {7, 1, 7, 1, 7}, {5, 5, 7, 1, 1},
        {7, 4, 7, 1, 7}, {7, 4, 7, 5, 7}, {7, 1, 1, 1, 1}, {7, 5, 7, 5, 7}, {7, 5, 7, 1, 7}};
    int width = (int)strlen(text) * 4 - 2;
    if (a.w < width + 2) {
        line(sf, a, row, text, attr);
        return;
    }
    int x = a.x + (a.w - width) / 2;
    if (ls_dui_desk()) {
        /* A desk window: the figures are a VFD's, lit segments over the
           ghosts of every 8, on their own black glass. Same cells as below. */
        uint8_t lit, ghost;
        ls_dui_vfd_inks(attr == LS_ATTR_FAINT ? LS_DUI_VFD_CYAN : LS_DUI_VFD_CYAN, &lit, &ghost);
        if (attr == LS_ATTR_FAINT) lit = ghost;           /* nothing tuned: only the ghosts */
        const tui_rect glass = tui_rect_intersect(a, tui_rect_make(x - 1, a.y + row, width + 2, 5));
        tui_fill(sf, glass, ' ', TUI_ATTR(TUI_WHITE, TUI_BLACK));
        ls_ink_mark(glass, LS_INK_K_VFD);
        for (const char *p = text; *p; ++p) {
            if (*p == '.') { ls_box_put(sf, a, x, a.y + row + 4, LS_SHAPE_DOT, lit); x += 2; }
            else { ls_dui_seg(sf, a, x, a.y + row, 3, 5, *p, lit, ghost); x += 4; }
        }
        return;
    }
    for (const char *p = text; *p; ++p) {
        if (*p == '.') {
            tui_put_char(sf, a, x, a.y + row + 4, LS_TUI_BLOCK_FULL, attr);
            x += 2;
        } else {
            for (int r = 0; r < 5; r++)
                for (int c = 0; c < 3; c++)
                    if (digits[*p - '0'][r] & (4 >> c))
                        tui_put_char(sf, a, x + c, a.y + row + r, LS_TUI_BLOCK_FULL, attr);
            x += 4;
        }
    }
}

void ls_radio_frequency_draw(tui_surface *sf, tui_rect a, int row, uint32_t hz,
                             uint8_t attr)
{
    char text[20];
    snprintf(text,sizeof(text),"%lu.%04lu",(unsigned long)(hz/1000000),
             (unsigned long)((hz%1000000)/100));
    ls_radio_digits_draw(sf,a,row,text,attr);
}

/* ===================================================================== */
/* THE SCANNER'S GLASS AND DECK                                          */
/*                                                                       */
/* The scanner used to be a stack of boxes with its volume and squelch   */
/* printed in one of them as text: the screen you actually run a scan     */
/* from could not turn the audio down or open the gate without leaving    */
/* for the VFO. It is now the same instrument the VFO page is - one piece */
/* of ASCII glass with a deck of filled stepper cards under it - because  */
/* it is the same receiver, and a handheld does not change its face when  */
/* you press SCAN.                                                       */
/*                                                                       */
/* Everything here is fixed storage: the cards, their hit rects, the      */
/* ninety-six byte activity ring and one float of peak hold. Drawing the  */
/* scanner allocates nothing, and the only state it keeps between frames  */
/* is that ring, the peak and the key flash.                             */
/* ===================================================================== */

/* The deck, in the VFO deck's order so a thumb learns one layout. */
enum { CARD_VOL, CARD_SQL, CARD_HANG, CARD_THRESH, N_CARD };

static tui_rect s_card[N_CARD], s_card_down[N_CARD], s_card_up[N_CARD],
                s_card_val[N_CARD], s_card_bar[N_CARD];
static int      s_cards;          /* how many the last draw laid out      */
static uint8_t  s_card_id[N_CARD];/* which setting each drawn slot is     */
static tui_rect s_gate;           /* the squelch slider under the meter   */

/* A finger dragging a travel or the gate row. The bars it is handed are
   indexed by setting (CARD_*), the gate after them, so it keeps the setting
   it took even if the deck lays out differently under it. While it moves,
   the deck draws the value under the finger (s_drag_id, s_drag_value). */
#define DRAG_GATE N_CARD
static ls_slider_drag_t s_drag;
static int s_drag_id = -1, s_drag_value;

/* A tap on a +/- key lights it for a few frames, the acknowledgement the
   VFO's own cards give: the value lands a frame or two later, and a key that
   looks the same before and after the touch is one a thumb cannot tell it
   reached. */
#define FLASH_FRAMES 6
static int  s_flash = -1;
static bool s_flash_up;
static int  s_flash_ttl;

/* The activity trace: the last readings of the same quieting the squelch is
   already measuring, scrolling right to left. No acquisition, no FFT, no
   buffer beyond these bytes. */
#define TRACE_N 96
static uint8_t s_trace[TRACE_N];
static int     s_trace_head, s_trace_len;
static float   s_hold;            /* decaying peak on the signal meter    */

/* The channel the options list acts on: whatever the list is showing. */
static int s_sel_ch = -1;

/* The screen's own setters, picked up from the view each draw. One panel
   draws at a time, so the keypad trampolines can reach them from here
   without the panel ever learning which receiver it is driving. */
static void (*s_set_vol)(int);
static void (*s_set_sql)(int);
static void numpad_vol(double v)    { if (s_set_vol) s_set_vol((int)(v + 0.5)); }
static void numpad_sql(double v)    { if (s_set_sql) s_set_sql((int)(v + 0.5)); }
static void numpad_hang(double s)   { scan_engine_set_hang_ms((int)(s * 1000.0 + 0.5)); }
static void numpad_thresh(double p) { scan_engine_set_threshold_pct((int)(p + 0.5)); }

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

static void trace_push(float sig, bool have)
{
    const float s = have ? (sig < 0.0f ? 0.0f : sig > 1.0f ? 1.0f : sig) : 0.0f;
    s_trace[s_trace_head] = (uint8_t)(s * 255.0f);
    s_trace_head = (s_trace_head + 1) % TRACE_N;
    if (s_trace_len < TRACE_N) s_trace_len++;
}

/* LINES, NOT SLABS: LS_TUI_TRACE is a two pixel line standing in the middle
   of the cell, so each reading is its own lit filament instead of a hundred
   readings running together into one coloured rectangle. */
static void trace_draw(tui_surface *sf, tui_rect box, int x0, int y, int w, int h,
                       float gate)
{
    if (w <= 0 || h <= 0) return;
    if (w > TRACE_N) w = TRACE_N;
    const int gate_q = (int)(gate * (float)(h * 8));
    for (int i = 0; i < w; ++i) {
        const int age = w - 1 - i;
        int v = 0;
        if (age < s_trace_len) {
            const int idx = ((s_trace_head - 1 - age) % TRACE_N + TRACE_N) % TRACE_N;
            v = s_trace[idx];
        }
        const int q = v * h * 8 / 255;
        for (int r = 0; r < h; ++r) {
            const int base = (h - 1 - r) * 8;
            const int fill = q - base;
            if (fill < 1) continue;
            const uint8_t hue = q < gate_q      ? TUI_CYAN
                              : base >= 6 * h   ? (TUI_RED | TUI_BRIGHT)
                              : base >= 3 * h   ? (TUI_YELLOW | TUI_BRIGHT)
                                                : (TUI_GREEN | TUI_BRIGHT);
            tui_put_char(sf, box, x0 + i, y + r,
                         LS_TUI_TRACE(fill > 8 ? 8 : fill), TUI_ATTR(hue, TUI_BLACK));
        }
    }
}

/* An annunciator: a lit field with a word on it, the same vocabulary as the
   buttons below it. Answers where the next one starts. */
int ls_radio_chip(tui_surface *sf, tui_rect box, int x, int y, const char *text,
                  bool on, uint8_t hue)
{
    text = ls_tr(text);
    const int n = (int)strlen(text);
    if (x + n + 2 > box.x + box.w) return x;
    tui_rect field = tui_rect_make(x, y, n + 2, 1);
    ls_fill_dither(sf, field, on ? LS_DITHER_HEAVY : LS_DITHER_LIGHT,
                   on ? hue : LS_FAINT_FG);
    /* A lit chip is a filled field with the word ON it, not a word with two
       coloured crumbs beside it: the letters carry the hue as their ground. */
    tui_put_str(sf, box, x + 1, y, text,
                on ? ls_ink(LS_INK_KEY_ON, TUI_ATTR(TUI_BLACK, hue | TUI_BRIGHT))
                   : TUI_ATTR(LS_DIM_FG, TUI_BLACK));
    return x + n + 3;
}

/* One lit filament of a bargraph, full cell height. */
void ls_radio_filament(tui_surface *sf, tui_rect box, int x, int y, int rows, uint8_t hue)
{
    for (int r = 0; r < rows; ++r)
        tui_put_char(sf, box, x, y + r, LS_TUI_TRACE(8), TUI_ATTR(hue, TUI_BLACK));
}

/* The bezel: a ruled frame, heavier than a panel outline, so the glass does
   not read as one more card in a stack of cards. */
void ls_radio_bezel(tui_surface *sf, tui_rect r, const char *title)
{
    title = ls_tr(title);
    if (ls_dui_desk() && r.w >= 4 && r.h >= 3) {
        /* A desk window: the glass is sunk into the face, its caption on
           the top edge in the scheme's words. Nothing inside is cleared. */
        ls_ink_keep(tui_rect_make(r.x + 1, r.y + 1, r.w - 2, r.h - 2));
        ls_dui_edge(sf, r, true);
        if (title && r.w > (int)strlen(title) + 8) {
            char cap[40];
            snprintf(cap, sizeof(cap), " %s ", title);
            tui_put_str(sf, r, r.x + 2, r.y, cap, ls_ink(LS_INK_TEXT, TUI_ATTR(TUI_WHITE, TUI_BLACK)));
        }
        return;
    }
    ls_ink_keep(r);              /* a scope stays on black in any scheme */
    const uint8_t edge = TUI_ATTR(TUI_CYAN, TUI_BLACK);
    for (int x = 0; x < r.w; ++x) {
        tui_put_char(sf, r, r.x + x, r.y, '=', edge);
        tui_put_char(sf, r, r.x + x, r.y + r.h - 1, '=', edge);
    }
    for (int y = 1; y < r.h - 1; ++y) {
        tui_put_char(sf, r, r.x, r.y + y, '|', edge);
        tui_put_char(sf, r, r.x + r.w - 1, r.y + y, '|', edge);
    }
    if (title && r.w > (int)strlen(title) + 8)
        tui_put_str(sf, r, r.x + 3, r.y, title, TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK));
}

/* The signal meter and, under it, the squelch gate: a caret on the same
   travel, and the row it sits on is the slider that sets it. Above the caret
   is audio, below it is silence. */
static void meter(tui_surface *sf, tui_rect box, int x0, int y, int w,
                  const ls_radio_view_t *v, bool gate_row)
{
    tui_put_str(sf, box, x0, y, ls_tr("SIG"), TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK));
    const int bx = x0 + 4;
    const int bw = w - 10;
    if (bw < 6) return;
    const int segs = bw / 2;
    if (segs < 2) return;
    if (!v->has_squelch && !v->has_signal) {
        tui_put_str(sf, box, bx, y, ls_tr("--"), LS_ATTR_DIM);
    } else {
        const float sig = v->signal < 0.0f ? 0.0f : v->signal > 1.0f ? 1.0f : v->signal;
        if (sig >= s_hold) s_hold = sig;
        else               s_hold -= (s_hold - sig) * 0.06f;
        const int lit  = (int)(sig * (float)segs + 0.5f);
        const int hold = (int)(s_hold * (float)segs);
        for (int s = 0; s < segs; ++s) {
            const bool on = s < lit;
            uint8_t hue = on ? (s >= segs * 3 / 4 ? (TUI_RED | TUI_BRIGHT)
                              : s >= segs / 2     ? (TUI_YELLOW | TUI_BRIGHT)
                                                  : (TUI_GREEN | TUI_BRIGHT))
                             : LS_FAINT_FG;
            if (!on && s == hold && hold > lit) hue = TUI_WHITE | TUI_BRIGHT;
            ls_radio_filament(sf, box, bx + s * 2, y, 1, hue);
        }
        char pct[8];
        snprintf(pct, sizeof(pct), "%3d%%", (int)(sig * 100.0f + 0.5f));
        tui_put_str(sf, box, bx + segs * 2 + 1, y, pct,
                    TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
    }
    if (!gate_row) return;
    const int g = clampi((int)(v->gate * (float)segs), 0, segs - 1);
    tui_put_str(sf, box, x0, y + 1, ls_tr("SQL"), TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK));
    for (int s = 0; s < segs; ++s)
        tui_put_char(sf, box, bx + s * 2, y + 1, s == g ? '^' : '.',
                     TUI_ATTR(s == g ? (v->squelch_open ? (TUI_GREEN | TUI_BRIGHT)
                                                        : (TUI_CYAN | TUI_BRIGHT))
                                     : LS_FAINT_FG, TUI_BLACK));
    /* The whole row answers a tap, not just the caret's own cell. */
    s_gate = tui_rect_make(bx, y + 1, segs * 2, 1);
}

/* --------------------------------------------------------------- the deck */

typedef struct {
    const char *label, *shortname;
    char        value[12];
    float       frac;
    uint8_t     hue;
    bool        live;
    /* Whether this card can be given a value outright, which is what the
       travel does. Volume and squelch belong to the screen: without its
       setter they can still be stepped, but there is no slider to press,
       and a slider that cannot set is not drawn as a target. */
    bool        settable;
} card_t;

static void card_fill(card_t *c, int id, const ls_radio_view_t *v)
{
    memset(c, 0, sizeof(*c));
    switch (id) {
    case CARD_VOL:
        c->label = "VOLUME"; c->shortname = "VOL"; c->hue = TUI_GREEN;
        /* Volume is on every screen that draws this panel, and the keys the
           card presses are the ones its own quick controls already carry, so
           it is live whether or not the screen handed over a setter. */
        c->live = true;
        c->settable = v->set_volume_pct != NULL;
        c->frac = clampi(v->volume, 0, 100) / 100.0f;
        snprintf(c->value, sizeof(c->value), "%d%%", clampi(v->volume, 0, 100));
        break;
    case CARD_SQL:
        c->label = "SQUELCH"; c->shortname = "SQL"; c->hue = TUI_CYAN;
        c->live = v->set_squelch_pct != NULL || v->has_squelch;
        c->settable = v->set_squelch_pct != NULL;
        c->frac = v->gate < 0.0f ? 0.0f : v->gate > 1.0f ? 1.0f : v->gate;
        if (c->live) snprintf(c->value, sizeof(c->value), "%d%%",
                              (int)(c->frac * 100.0f + 0.5f));
        else snprintf(c->value, sizeof(c->value), "--");
        break;
    case CARD_HANG: {
        /* These two are applied when a dragging finger lets go, so until
           then the card shows where the finger is. */
        const int ms = id == s_drag_id ? s_drag_value : scan_engine_get_hang_ms();
        c->label = "HANG"; c->shortname = "HANG"; c->hue = TUI_YELLOW;
        c->live = c->settable = true;
        c->frac = clampi(ms, 0, 30000) / 30000.0f;
        snprintf(c->value, sizeof(c->value), "%.1fs", ms / 1000.0);
        break;
    }
    default: {
        const int pct = id == s_drag_id ? s_drag_value : scan_engine_get_threshold_pct();
        c->label = "OPEN AT"; c->shortname = "OPEN"; c->hue = TUI_MAGENTA;
        c->live = c->settable = true;
        c->frac = clampi(pct, 0, 100) / 100.0f;
        snprintf(c->value, sizeof(c->value), "%d%%", pct);
        break;
    }
    }
}

/* THE TRAVEL SETS, IT DOES NOT TYPE: the column under the thumb is the
   value, in the card's own range and steps. Volume and squelch in percent,
   hang in the half seconds its keys use, so the travel and the keys cannot
   disagree about what a value is, and OPEN AT from 1. */
static int card_value_at(int id, tui_rect bar, int x)
{
    const int span = bar.w > 1 ? bar.w - 1 : 1;
    const int pos = clampi(x - bar.x, 0, span);
    switch (id) {
    case CARD_VOL:
    case CARD_SQL:
        return clampi(pos * 100 / span, 0, 100);
    case CARD_HANG: {
        const int ms = pos * 30000 / span;
        return clampi((ms + 250) / 500 * 500, 0, 30000);
    }
    default:
        return clampi(1 + pos * 99 / span, 1, 100);
    }
}

/* One write, the tap's: saved wherever that setting saves. */
static void card_set(const ls_radio_view_t *v, int id, int value)
{
    switch (id) {
    case CARD_VOL:  if (v->set_volume_pct) v->set_volume_pct(value); break;
    case CARD_SQL:  if (v->set_squelch_pct) v->set_squelch_pct(value); break;
    case CARD_HANG: scan_engine_set_hang_ms(value); break;
    default:        scan_engine_set_threshold_pct(value); break;
    }
}

/* While the finger is still down: what the screen lets be heard now, saving
   nothing. Hang and the threshold have nothing to hear until a scan stops
   on something, so they wait for the lift. */
static void card_preview(const ls_radio_view_t *v, int id, int value)
{
    if (id == CARD_VOL && v->preview_volume_pct) v->preview_volume_pct(value);
    else if (id == CARD_SQL && v->preview_squelch_pct) v->preview_squelch_pct(value);
}

/* Once a frame, before the deck and the glass lay out again: a finger that
   went down on a travel, or on the gate row, carries it. */
static void deck_follow(const ls_radio_view_t *v)
{
    tui_rect bars[N_CARD + 1];
    memset(bars, 0, sizeof(bars));
    for (int i = 0; i < s_cards; ++i) bars[s_card_id[i]] = s_card_bar[i];
    if (v->set_squelch_pct) bars[DRAG_GATE] = s_gate;
    const int ev = ls_slider_drag(&s_drag, bars, N_CARD + 1);
    if (ev == LS_SLIDER_IDLE) {
        if (!ls_slider_drag_moving(&s_drag)) s_drag_id = -1;
        return;
    }
    const int id = s_drag.bar == DRAG_GATE ? CARD_SQL : s_drag.bar;
    const int value = card_value_at(id, s_drag.rect, s_drag.col);
    if (ev == LS_SLIDER_MOVE) {
        s_drag_id = id;
        s_drag_value = value;
        card_preview(v, id, value);
    } else {
        s_drag_id = -1;
        card_set(v, id, value);
    }
}

/* A card: its own rule, the label and value on one line, the travel under
   them as filaments, and a key at each end of it. The keys keep
   the dithered field every other button on this firmware has - a key with no
   surface is not a key - and the value field is the way to exact entry, so
   the number is never only steppable. */
void ls_radio_card_draw(tui_surface *sf, tui_rect b, ls_radio_card_t *c)
{
    c->down = c->up = c->value_rect = c->bar = tui_rect_make(0, -1, 0, 0);
    if (ls_tui_compact()) {
        /* The desk form: one row, the same four targets. */
        ls_slider1_draw(sf, tui_rect_make(b.x, b.y + (b.h - 1) / 2, b.w, 1), c->label,
                        c->value, c->frac, c->hue, c->live, &c->down, &c->up,
                        &c->value_rect, &c->bar);
        if (!c->settable) c->bar = tui_rect_make(0, -1, 0, 0);
        return;
    }
    if (b.w < 20 || b.h < 5) return;
    const uint8_t h = c->live ? c->hue : LS_FAINT_FG;
    const uint8_t edge = TUI_ATTR(h, TUI_BLACK);
    const uint8_t face = TUI_ATTR(c->live ? (h | TUI_BRIGHT) : LS_DIM_FG, TUI_BLACK);

    for (int x = 0; x < b.w; ++x) {
        tui_put_char(sf, b, b.x + x, b.y, '=', edge);
        tui_put_char(sf, b, b.x + x, b.y + b.h - 1, '=', edge);
    }
    for (int y = 1; y < b.h - 1; ++y) {
        tui_put_char(sf, b, b.x, b.y + y, '|', edge);
        tui_put_char(sf, b, b.x + b.w - 1, b.y + y, '|', edge);
    }

    const int label_y = b.y + 1;
    const int inner_y = label_y + 1;
    const int inner_h = b.h - 3;
    const int right = b.x + b.w - 2;
    const int key_w = b.w >= 30 ? 6 : 5;

    c->down = tui_rect_make(b.x + 1, inner_y, key_w, inner_h);
    c->up   = tui_rect_make(right - key_w + 1, inner_y, key_w, inner_h);

    /* THE HEADER IS THE NUMBER; THE TRAVEL IS THE SETTING.

       These are two targets and they must not overlap. The value field used
       to be given the bar's rows as well, so a tap meant for the travel
       opened the keypad - the one thing a slider must never do. The number
       now wears brackets and keeps row one; the filaments own the rows under
       it and set the value where they are pressed. */
    const char *card_label = ls_tr(c->label);
    tui_put_str(sf, b, b.x + 2, label_y, card_label, face);
    char field[20];
    snprintf(field, sizeof(field), "[%s]", c->value);
    const int after = b.x + 2 + (int)strlen(card_label) + 1, end = right - (int)strlen(field);
    const int field_x = end > after ? end : after;
    tui_put_str(sf, b, field_x, label_y, field,
                c->live ? TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK) : LS_ATTR_DIM);
    c->value_rect = c->live ? tui_rect_make(field_x, label_y, right - field_x + 1, 1)
                            : tui_rect_make(0, -1, 0, 0);
    const int bar_x = c->down.x + key_w + 1, bar_w = c->up.x - 1 - bar_x;
    const int segs = bar_w / 2;
    if (segs >= 2) {
        const int lit = (int)(c->frac * (float)segs + 0.5f);
        for (int s = 0; s < segs; ++s)
            ls_radio_filament(sf, b, bar_x + s * 2, inner_y, inner_h,
                     c->live && s < lit ? (h | TUI_BRIGHT) : LS_FAINT_FG);
        if (c->live && c->settable)
            c->bar = tui_rect_make(bar_x, inner_y, segs * 2 - 1, inner_h);
    }
    LS_LEVEL_NOTE(c->label, c->down, c->up, c->bar, false);

    for (int k = 0; k < 2; ++k) {
        const tui_rect key = k ? c->up : c->down;
        const bool flash = c->live && (k ? c->flash_up : c->flash_down);

        ls_fill_dither(sf, key,
                       flash ? LS_DITHER_HEAVY : c->live ? LS_DITHER_MEDIUM : LS_DITHER_LIGHT,
                       flash ? (TUI_WHITE | TUI_BRIGHT) : c->live ? h : LS_FAINT_FG);
        if (!flash && key_outline(sf, key, edge)) { /* a square face: no fill */ }
        else for (int x = 0; x < key.w; ++x) {
            tui_put_char(sf, b, key.x + x, key.y, '=', edge);
            tui_put_char(sf, b, key.x + x, key.y + key.h - 1, '=', edge);
        }
        const char sign[2] = { k ? '+' : '-', 0 };
        tui_put_str(sf, b, key.x + (key.w - 1) / 2, key.y + (key.h - 1) / 2, sign,
                    TUI_ATTR(flash ? TUI_BLACK : c->live ? (TUI_WHITE | TUI_BRIGHT) : LS_DIM_FG,
                             flash ? (TUI_WHITE | TUI_BRIGHT) : TUI_BLACK));
    }
}

/* The scanner's own cards: the shared drawing above, with the panel's hit
   rects and its key flash. One implementation, two screens. */
static void card_draw(tui_surface *sf, int slot, const card_t *c)
{
    ls_radio_card_t card = { .label = c->label, .value = c->value, .frac = c->frac,
                             .hue = c->hue, .live = c->live, .settable = c->settable };
    const bool lit = s_flash == slot && s_flash_ttl > 0;
    card.flash_down = lit && !s_flash_up;
    card.flash_up   = lit && s_flash_up;
    ls_radio_card_draw(sf, s_card[slot], &card);
    s_card_down[slot] = card.down;
    s_card_up[slot]   = card.up;
    s_card_val[slot]  = card.value_rect;
    s_card_bar[slot]  = card.bar;
}

/* A VFD bargraph, the house measurement: thin filaments every other column so
   a reading reads as a reading and not as a coloured slab. */
void ls_radio_bargraph(tui_surface *sf, tui_rect box, int x, int y, int w,
                       int rows, float frac, float peak)
{
    const int segs = w / 2;
    if (segs < 1 || rows < 1) return;
    if (frac < 0.0f) frac = 0.0f;
    if (frac > 1.0f) frac = 1.0f;
    const int lit  = (int)(frac * (float)segs + 0.5f);
    const int hold = peak >= 0.0f ? (int)((peak > 1.0f ? 1.0f : peak) * (float)segs) : -1;
    for (int s = 0; s < segs; ++s) {
        const bool on = s < lit;
        uint8_t hue = on ? (s >= segs * 3 / 4 ? (TUI_RED | TUI_BRIGHT)
                          : s >= segs / 2     ? (TUI_YELLOW | TUI_BRIGHT)
                                              : (TUI_GREEN | TUI_BRIGHT))
                         : LS_FAINT_FG;
        if (!on && s == hold && hold > lit) hue = TUI_WHITE | TUI_BRIGHT;
        ls_radio_filament(sf, box, x + s * 2, y, rows, hue);
    }
}

/* A pane with no rows for cards keeps the one-line control: the value, and a
   minus and plus beside it, which still sets everything the card does. */
static void card_draw_line(tui_surface *sf, int slot, const card_t *c)
{
    const tui_rect b = s_card[slot];
    if (b.w < 13 || b.h < 1) return;
    const uint8_t h = c->live ? c->hue : LS_FAINT_FG;
    const int right = b.x + b.w - 1;
    s_card_down[slot] = tui_rect_make(right - 7, b.y, 3, 1);
    s_card_up[slot]   = tui_rect_make(right - 3, b.y, 3, 1);
    tui_put_str(sf, b, b.x, b.y, c->shortname, TUI_ATTR(h | TUI_BRIGHT, TUI_BLACK));
    /* One line has no travel to press, so the bracketed number is the only
       target here and it is exact entry - never a half-slider. */
    char field[20];
    snprintf(field, sizeof(field), "[%s]", c->value);
    const int field_x = b.x + (int)strlen(c->shortname) + 1;
    tui_put_str(sf, b, field_x, b.y, field,
                c->live ? TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK) : LS_ATTR_DIM);
    s_card_val[slot] = c->live
        ? tui_rect_make(field_x, b.y, (int)strlen(field), 1)
        : tui_rect_make(0, -1, 0, 0);
    for (int k = 0; k < 2; ++k) {
        const tui_rect key = k ? s_card_up[slot] : s_card_down[slot];
        const bool flash = c->live && s_flash == slot && s_flash_up == (k != 0) &&
                           s_flash_ttl > 0;
        ls_fill_dither(sf, key, flash ? LS_DITHER_HEAVY : LS_DITHER_LIGHT,
                       flash ? (TUI_WHITE | TUI_BRIGHT) : h);
        tui_put_char(sf, b, key.x + 1, b.y, k ? '+' : '-',
                     TUI_ATTR(flash ? TUI_BLACK : c->live ? (TUI_WHITE | TUI_BRIGHT) : LS_DIM_FG,
                              flash ? (TUI_WHITE | TUI_BRIGHT) : TUI_BLACK));
    }
}

/* Sideways the levels are one strip with one slider (ls_levels_draw). */
EXT_RAM_BSS_ATTR static ls_levels_t s_levels;
static bool deck_strip(tui_rect area)
{
    return ls_tui_is_wide() && !ls_tui_compact() && area.w >= 80 && area.h >= ls_levels_rows(area.w);
}
static void deck_strip_draw(tui_surface *sf, tui_rect area, const ls_radio_view_t *v)
{
    card_t c[N_CARD];
    ls_radio_card_t k[N_CARD];
    int n = 0;
    for (int id = 0; id < N_CARD; ++id) {
        if (id == CARD_SQL && !v->set_squelch_pct && !v->has_squelch) continue;
        card_fill(&c[n], id, v);
        const bool lit = s_flash == n && s_flash_ttl > 0;
        k[n] = (ls_radio_card_t){ .label = c[n].label, .value = c[n].value, .frac = c[n].frac,
                                  .hue = c[n].hue, .live = c[n].live, .settable = c[n].settable,
                                  .flash_down = lit && !s_flash_up, .flash_up = lit && s_flash_up };
        s_card_id[n++] = (uint8_t)id;
    }
    area.h = ls_levels_rows(area.w);
    ls_levels_draw(&s_levels, sf, area, k, n);
    for (int i = 0; i < n; ++i) {
        s_card[i] = area;
        s_card_down[i] = k[i].down;
        s_card_up[i]   = k[i].up;
        s_card_val[i]  = k[i].value_rect;
        s_card_bar[i]  = k[i].bar;
    }
    s_cards = n;
}

/* How the deck lays out in the rows it is given: full cards when there is
   height for them, one-line controls across the width when there is not. */
static void deck_plan(tui_rect area, int want, int *n, int *card_h, int *cols)
{
    *n = 0; *card_h = 0; *cols = 0;
    if (want < 1 || area.h < 1 || area.w < 13) return;
    /* More cards beats taller cards: the deck would rather show squelch on a
       five row card than volume alone on a six row one. */
    if (area.w >= 20) {
        /* Cards one over the other, a fingertip apart (ls_level_stack). Two
           full ones beat four short ones: SETUP has the rest. */
        int gap;
        const int k = ls_level_stack(area.h, want, 6, card_h, &gap);
        if (k) { *n = k; *cols = 1; return; }
        if (area.h >= 5) { *n = 1; *card_h = 5; *cols = 1; return; }
    }
    *n = *cols = *card_h = 1;           /* one line: one level, never two on top of each other */
}

/* The desk's deck: one-row sliders, two across a wide pane. */
static int compact_cols(tui_rect area) { return area.w >= 100 ? 2 : 1; }

static int deck_rows(tui_rect area, int want)
{
    if (ls_tui_compact()) {
        const int cols = compact_cols(area);
        const int rows = (want + cols - 1) / cols;
        return rows < area.h ? rows : area.h;
    }
    if (deck_strip(area)) return ls_levels_rows(area.w);
    int n, card_h, cols;
    deck_plan(area, want, &n, &card_h, &cols);
    if (!n) return 0;
    const int rows = (n + cols - 1) / cols;
    if (card_h > 1) return rows * card_h + (rows - 1) * ls_level_gap(card_h, 2);
    return rows;
}

static void deck_draw(tui_surface *sf, tui_rect area, const ls_radio_view_t *v, int want)
{
    memset(s_card, 0, sizeof(s_card));
    memset(s_card_down, 0, sizeof(s_card_down));
    memset(s_card_up, 0, sizeof(s_card_up));
    memset(s_card_val, 0, sizeof(s_card_val));
    memset(s_card_bar, 0, sizeof(s_card_bar));
    s_cards = 0;
    memset(s_levels.name, 0, sizeof(s_levels.name));
    if (deck_strip(area)) { deck_strip_draw(sf, area, v); return; }
    int n, card_h, cols;
    deck_plan(area, want, &n, &card_h, &cols);
    if (ls_tui_compact() && area.h >= 1 && area.w >= 24) {
        cols = compact_cols(area);
        n = want;
        if (n > cols * area.h) n = cols * area.h;
        card_h = 2;                    /* through card_draw, one row a card */
    }
    if (!n) return;
    /* A receiver with no squelch (P25 gates on sync, not quieting) gets no
       dead SQUELCH card. On the glass HANG and OPEN AT are in SETUP. */
    uint8_t ids[N_CARD];
    int avail = 0;
    for (int id = 0; id < (ls_tui_compact() || want > 2 ? N_CARD : CARD_HANG); ++id)
        if (id != CARD_SQL || v->set_squelch_pct || v->has_squelch) ids[avail++] = (uint8_t)id;
    if (n > avail) n = avail;
    s_cards = n;
    for (int i = 0; i < n; ++i) {
        s_card_id[i] = ids[i];
        card_t c;
        card_fill(&c, ids[i], v);
        if (ls_tui_compact()) {
            const int cw = area.w / cols;
            s_card[i] = tui_rect_make(area.x + (i % cols) * cw, area.y + i / cols,
                                      cw - 2, 1);
            card_draw(sf, i, &c);
        } else if (card_h > 1) {
            const int rows = (n + cols - 1) / cols;
            int gap = ls_level_gap(card_h, 2);
            if (rows > 1 && rows * card_h + (rows - 1) * (gap + 1) <= area.h) gap++;
            const int used = rows * card_h + (rows - 1) * gap;
            const int y0 = area.y + (area.h - used) / 2;
            const int cw = cols > 1 ? area.w / cols : area.w;
            s_card[i] = tui_rect_make(area.x + (i % cols) * cw,
                                      y0 + (i / cols) * (card_h + gap),
                                      cols > 1 ? cw - 1 : area.w, card_h);
            card_draw(sf, i, &c);
        } else {
            const int cw = area.w / cols;
            s_card[i] = tui_rect_make(area.x + (i % cols) * cw, area.y + i / cols,
                                      cw - 1, 1);
            card_draw_line(sf, i, &c);
        }
    }
}

/* --------------------------------------------------------------- the glass */

/* Rows the glass wants here: enough for the rail and the block figures, and
   the meter, the gate and some trace when the pane can pay for them. */
static int glass_rows(tui_rect area, bool wide)
{
    if (wide) return area.h >= 6 ? 6 : area.h;
    if (area.h >= 24) return 14;
    if (area.h >= 18) return 11;
    return area.h >= 9 ? 9 : area.h;
}

static void glass(tui_surface *sf, tui_rect r, const ls_radio_panel_t *p,
                  const ls_radio_view_t *v, bool wide)
{
    s_gate = tui_rect_make(0, -1, 0, 0);
    if (r.h < 6 || r.w < 20) return;
    const bool framed = !wide && r.h >= 12 && r.w >= 34;
    tui_rect in = r;
    if (framed) {
        /* Not "SCANNER": the word SCAN belongs to the button that starts one,
           and a title a thumb cannot press must not wear a button's name. */
        ls_radio_bezel(sf, r, " RECEIVER ");
        in = tui_rect_make(r.x + 1, r.y + 1, r.w - 2, r.h - 2);
    }
    const bool active = scan_engine_active();
    const bool band = scan_engine_get_source() == SCAN_SRC_BAND;
    const scan_channel_t *ch = active && !band ? scan_channel_get(scan_engine_candidate())
                                               : NULL;
    const uint32_t hz = v->receiver.effective_center_known
                            ? (uint32_t)v->receiver.effective_center_hz
                            : v->frequency;

    /* The rail: what the scanner is, and the states a thumb put it in. */
    int x = in.x;
    x = ls_radio_chip(sf, in, x, in.y, band ? "BAND" : "CHANNELS", true,
             band ? TUI_YELLOW : TUI_BLUE);
    x = ls_radio_chip(sf, in, x, in.y, active ? "RUN" : "IDLE", active, TUI_GREEN);
    if (scan_engine_manual_hold()) x = ls_radio_chip(sf, in, x, in.y, "HOLD", true, TUI_RED);
    if (!band && scan_engine_mixed()) x = ls_radio_chip(sf, in, x, in.y, "MIX", true, TUI_MAGENTA);
    if (!band && scan_engine_location()) x = ls_radio_chip(sf, in, x, in.y, "GPS", true, TUI_CYAN);
    {
        char zone[10];
        const int z = scan_engine_get_zone();
        if (z < 0) snprintf(zone, sizeof(zone), "Z ALL");
        else snprintf(zone, sizeof(zone), "Z%d", z);
        x = ls_radio_chip(sf, in, x, in.y, zone, true, TUI_BLUE);
    }
    (void)x;

    /* The carrier, in block figures, and the meter: side by side where the
       pane is wide and short, stacked where it is tall. */
    tui_rect dial = tui_rect_make(in.x, in.y + 1, in.w, in.h - 1);
    tui_rect side = dial;
    if (wide && in.w >= 64) {
        dial.w = 34;
        side.x = dial.x + dial.w;
        side.w = in.w - dial.w;
    } else {
        side = tui_rect_make(in.x, in.y + 6, in.w, in.h - 6);
    }
    ls_radio_frequency_draw(sf, dial, 0, hz, active ? amber : white);

    int row = 0;
    char text[96];
    if (side.h > row) {
        if (ch) snprintf(text, sizeof(text), "%s  Z%d  %s", ch->name, ch->zone,
                         ch->mode == SCAN_MODE_P25 ? "P25" : "FM");
        else snprintf(text, sizeof(text), "MHz  %s", v->mode);
        tui_put_str(sf, side, side.x + (wide ? 1 : 0), side.y + row, text, cyan);
        row++;
    }
    if (side.h > row + 1) {
        meter(sf, side, side.x + (wide ? 1 : 0), side.y + row, side.w - (wide ? 2 : 0),
              v, true);
        row += 2;
    }
    const int missing = side.h > row && v->sdr_job_set && !v->receiver.receiver_streaming
        ? ls_rsel_sdr_missing_draw(sf, side, side.x + (wide ? 1 : 0), side.y + row,
                                   side.w - (wide ? 2 : 0), side.h - row >= 4 ? 2 : 1,
                                   (ls_rsel_job_t)v->sdr_job, NULL)
        : 0;
    if (missing) row += missing;
    else if (side.h > row) {
        tui_put_str(sf, side, side.x + (wide ? 1 : 0), side.y + row,
                    ls_tr(!v->receiver.receiver_streaming        ? "RECEIVER OFFLINE"
                    : v->receiver.tune_state == LS_IQ_RESULT_PENDING ? "TUNE PENDING"
                    : v->receiver.tune_state == LS_IQ_RESULT_FAILED  ? "TUNE FAILED"
                    : v->detail[0][0]                      ? v->detail[0]
                                                            : "RECEIVER READY"),
                    LS_ATTR_DIM);
        row++;
    }
    if (side.h > row + 1)
        trace_draw(sf, side, side.x + (wide ? 1 : 0), side.y + row,
                   side.w - (wide ? 2 : 1), side.h - row - (framed ? 0 : 1), v->gate);
    (void)p;
}

bool ls_radio_panel_control_rect(int card, int part, int *x, int *y, int *w, int *h)
{
    tui_rect r = tui_rect_make(0, -1, 0, 0);
    if (card == LS_RADIO_CARD_GATE) r = s_gate;
    else if (card >= 0 && card < s_cards)
        r = part == LS_RADIO_PART_UP      ? s_card_up[card]
          : part == LS_RADIO_PART_VALUE   ? s_card_val[card]
          : part == LS_RADIO_PART_BAR     ? s_card_bar[card]
                                          : s_card_down[card];
    if (r.h <= 0 || r.w <= 0) return false;
    if (x) *x = r.x;
    if (y) *y = r.y;
    if (w) *w = r.w;
    if (h) *h = r.h;
    return true;
}

/* What the deck and the glass do with a tap, before the button bar sees it.
   Priority: the gate slider, then a card's keys, then its value field.
   `out` carries a key back to the screen for the two controls the screen
   owns: a screen that handed over a setter is driven directly, and one that
   has not is driven through the quick controls it already answers, so the
   deck works either way and the keyboard keeps doing what it always did. */
LS_COLD static bool deck_touch(const ls_radio_view_t *v, int x, int y, char *out)
{
    *out = 0;
    const int sql_now = (int)(v->gate * 100.0f + 0.5f);
    if (s_cards && ls_levels_pick(&s_levels, x, y)) return true;
    /* The gate row is a slider: the column tapped is where the squelch
       opens. Coarse on purpose - exact entry is the value field, which is a
       different target, because a slider that also types is a slider you
       cannot trust. */
    if (s_gate.h > 0 && tui_rect_contains(s_gate, x, y)) {
        if (!v->set_squelch_pct) return true;
        card_set(v, CARD_SQL, card_value_at(CARD_SQL, s_gate, x));
        return true;
    }
    for (int i = 0; i < s_cards; ++i) {
        const int id = s_card_id[i];
        const bool down = s_card_down[i].h > 0 && tui_rect_contains(s_card_down[i], x, y);
        const bool up   = s_card_up[i].h > 0 && tui_rect_contains(s_card_up[i], x, y);
        const bool bar  = s_card_bar[i].h > 0 && tui_rect_contains(s_card_bar[i], x, y);
        if (!down && !up && !bar &&
            !(s_card_val[i].h > 0 && tui_rect_contains(s_card_val[i], x, y)))
            continue;
        /* One write, where it was pressed (card_value_at). A tap never
           repeats; a finger that drags the travel is deck_follow's, which
           writes once when it lets go. */
        if (bar) {
            card_set(v, id, card_value_at(id, s_card_bar[i], x));
            return true;
        }
        if (down || up) {
            const int sign = up ? 1 : -1;
            switch (id) {
            case CARD_VOL:
                if (v->set_volume_pct) v->set_volume_pct(clampi(v->volume + sign * 5, 0, 100));
                else *out = up ? '+' : '-';
                break;
            case CARD_SQL:
                if (v->set_squelch_pct) v->set_squelch_pct(clampi(sql_now + sign * 2, 0, 100));
                else if (v->has_squelch) *out = up ? 's' : 'a';
                break;
            case CARD_HANG:
                scan_engine_set_hang_ms(clampi(scan_engine_get_hang_ms() + sign * 500,
                                               0, 30000));
                break;
            default:
                scan_engine_set_threshold_pct(clampi(scan_engine_get_threshold_pct() + sign * 2,
                                                     1, 100));
                break;
            }
            s_flash = i; s_flash_up = up; s_flash_ttl = FLASH_FRAMES;
            return true;
        }
        switch (id) {
        case CARD_VOL:
            if (!v->set_volume_pct) { *out = 'V'; break; }
            s_set_vol = v->set_volume_pct;
            ls_numpad_open("VOLUME", "0 to 100", v->volume, numpad_vol);
            break;
        case CARD_SQL:
            if (!v->set_squelch_pct) { if (v->has_squelch) *out = 'Q'; break; }
            s_set_sql = v->set_squelch_pct;
            ls_numpad_open("SQUELCH", "percent of quieting", sql_now, numpad_sql);
            break;
        case CARD_HANG:
            ls_numpad_open("HANG TIME", "seconds, 0 to 30",
                           scan_engine_get_hang_ms() / 1000.0, numpad_hang);
            break;
        default:
            ls_numpad_open("OPEN AT", "percent of quieting",
                           scan_engine_get_threshold_pct(), numpad_thresh);
            break;
        }
        return true;
    }
    return false;
}

static void buttons(ls_radio_panel_t *p, const ls_radio_view_t *v, bool deck)
{
    (void)v;
    /* The front: the start deck does the scanning, so the bar keeps what a
       scan is set up with. SETUP is the same list for FM and P25 ('C'). A
       pane too short for the deck puts the scan's own keys on the bar, so a
       scan can always be started and stopped by touch. */
    ls_btn_t b[6] = {{"LISTS", NULL, 'L', false, false},
                     {"SETUP", NULL, 'C', false, false},
                     {"BACK", NULL, 'M', false, false}};
    p->nbuttons = 3;
    if (!deck && !scan_engine_active()) {
        ls_btn_t s4[6] = {{"SCAN", NULL, 'S', false, false}, {"LISTS", NULL, 'L', false, false},
                          {"SETUP", NULL, 'C', false, false}, {"BACK", NULL, 'M', false, false}};
        memcpy(b, s4, sizeof(b));
        p->nbuttons = 4;
    } else if (!deck) {
        const bool hold = scan_engine_manual_hold();
        ls_btn_t r6[6] = {{hold ? "RESUME" : "HOLD", NULL, 'H', hold, false},
                          {"NEXT", NULL, 'N', false, false}, {"SKIP", NULL, 'K', false, false},
                          {"STOP", NULL, 'X', true, false},  {"LISTS", NULL, 'L', false, false},
                          {"SETUP", NULL, 'C', false, false}};
        memcpy(b, r6, sizeof(b));
        p->nbuttons = 6;
    }
    if (p->lists) {
        ls_btn_t l[] = {
            {"SAVE FREQ", NULL, 'F', false, false}, {"ENABLE", NULL, 'E', false, p->count == 0},
            {"ZONE", NULL, 'Z', false, false},
            {scan_engine_get_source() == SCAN_SRC_BAND ? "USE LIST" : "USE BAND", NULL, 'O',
             false, false},
            {"RANGE", NULL, 'R', false, false},     {"BACK", NULL, 'M', false, false}};
        memcpy(b, l, sizeof(b));
        p->nbuttons = 6;
    }
    memcpy(p->buttons, b, sizeof(b));
}

static void channel_list(ls_radio_panel_t *p, const ls_radio_view_t *v, tui_surface *sf, tui_rect a)
{
    p->count = 0;
    for (int i = 0; i < scan_channels_count(); i++) {
        const scan_channel_t *c = scan_channel_get(i);
        if (c && (c->mode == (v->fm ? SCAN_MODE_NFM : SCAN_MODE_P25) ||
                  (scan_engine_mixed() && c->mode <= SCAN_MODE_NFM)) &&
            p->count < (int)(sizeof(p->visible) / sizeof(p->visible[0])))
            p->visible[p->count++] = i;
    }
    if (!p->lists && scan_engine_get_source() == SCAN_SRC_CHANNELS) {
        for (int i = 0; i < p->count; i++)
            if (p->visible[i] == scan_engine_candidate()) {
                p->selected = i;
                break;
            }
    }
    if (p->selected >= p->count)
        p->selected = p->count ? p->count - 1 : 0;
    /* What SETUP's per-channel rows act on: whatever the list is showing. */
    s_sel_ch = p->count ? p->visible[p->selected] : -1;
    int rows = (a.h - 7) / 3;
    if (rows < 1)
        rows = 1;
    p->first = (p->selected / rows) * rows;
    p->list_area = a;
    p->previous = tui_rect_make(a.x + 1, a.y + a.h - 4, (a.w - 2) / 2, 3);
    p->next =
        tui_rect_make(p->previous.x + p->previous.w, p->previous.y, a.w - 2 - p->previous.w, 3);
    tui_box(sf, a, ls_tr(p->lists ? "SAVED CHANNELS / UP-DOWN SELECT" : "SCAN LIST"), cyan);
    if (p->lists && p->count > rows) {
        tui_box(sf, p->previous, ls_tr("< PREV"), cyan);
        tui_box(sf, p->next, ls_tr("NEXT >"), cyan);
    }
    if (!p->count) {
        line(sf, a, 2, LS_TEXT(t_ls_radio_panel_no_channels_saved_for, "No channels saved for this mode"), white);
        line(sf, a, 4, LS_TEXT(t_ls_radio_panel_lists_save_freq_or, "LISTS > SAVE FREQ, or choose BAND"), LS_ATTR_DIM);
    }
    for (int n = 0; n < rows && p->first + n < p->count; n++) {
        int pos = p->first + n, idx = p->visible[pos];
        const scan_channel_t *c = scan_channel_get(idx);
        if (!c)
            continue;
        char text[64];
        bool current =
            scan_engine_get_source() == SCAN_SRC_CHANNELS && scan_engine_candidate() == idx;
        LS_SNPRINTF(t_ls_radio_panel_c_s_lu_04lu, text, sizeof(text), "%c %s %lu.%04lu  Z%d %s",
                 p->lists ? (pos == p->selected ? '>' : ' ') : (current ? '>' : ' '),
                 c->flags & SCAN_FLAG_ENABLED ? "[x]" : "[ ]",
                 (unsigned long)(c->freq_hz / 1000000),
                 (unsigned long)((c->freq_hz % 1000000) / 100), c->zone,
                 c->flags & SCAN_FLAG_LOCKOUT ? "LOCK" : "");
        line(sf, a, 2 + n * 3, text, (p->lists ? pos == p->selected : current) ? amber : white);
        snprintf(text, sizeof(text), "%s %s", c->mode == SCAN_MODE_P25 ? "P25" : "FM", c->name);
        line(sf, a, 3 + n * 3, text, LS_ATTR_DIM);
    }
}

/* Band scan presets, cycled by RANGE. A band scan steps lo, lo+step, lo+2*step
   ... so lo and step together fix the raster, and every lo here is a multiple
   of its step counted from 0 Hz: the grid lands on the channel lattice, not on
   a round MHz.

   US VHF land mobile is not on a 12.5 kHz lattice. Its channels sit on a 2.5
   kHz-aligned raster (5, 7.5, 12.5, 15, 25 kHz families), and 155.0025 is 2.5
   kHz off a grid that starts at 150.000 and steps 12.5. A 7.5 kHz step from a
   multiple of 7.5 kHz lands every channel that is itself a multiple of 7.5
   kHz (155.0025 is step 667 from 150.000) and keeps any other 2.5 kHz-aligned
   channel within 2.5 kHz of a step, which the NFM filter takes; a 12.5 kHz
   step leaves up to 5 kHz. A 2.5 kHz step lands all of them and costs three
   times the pass. NOAA WX is its own 25 kHz preset so it lands exactly. UHF
   450-470 channels are 12.5 kHz centres, so 12.5 kHz from 450.000 lands them;
   press STEP for 6.25 kHz to reach the half-channel centres.

   A step costs about 230 ms (retune, then the NFM squelch's 100 ms settle and
   100 ms window), so the pass time is steps x 0.23 s. */
typedef struct {
    uint32_t lo, hi, step;
    const char *name;
} band_preset_t;

static const band_preset_t band_presets[] = {
    {150000000, 162600000, 7500, "VHF 150-162.6"},   /* 1681 steps, 6.4 min  */
    {136005000, 174000000, 7500, "VHF 136-174"},     /* 5067 steps, 19.4 min */
    {162400000, 162550000, 25000, "NOAA WX"},        /* 7 steps, 1.6 s       */
    {144000000, 148000000, 12500, "2m"},             /* 321 steps, 74 s      */
    {420000000, 450000000, 12500, "70cm"},           /* 2401 steps, 9.2 min  */
    {450000000, 470000000, 12500, "UHF 450-470"},    /* 1601 steps, 6.1 min  */
};
#define BAND_PRESETS ((int)(sizeof(band_presets) / sizeof(band_presets[0])))

/* The preset after the one the band is on now; the first when it is on none. */
static const band_preset_t *band_preset_next(void)
{
    uint32_t lo, hi;
    scan_engine_get_band(&lo, &hi, NULL);
    int next = 0;
    for (int i = 0; i < BAND_PRESETS; i++)
        if (band_presets[i].lo == lo && band_presets[i].hi == hi) {
            next = (i + 1) % BAND_PRESETS;
            break;
        }
    return &band_presets[next];
}


/* START: the source as chosen, except a list with nothing to visit, which
   would stop at once and look broken - that scans the band and says so. */
static int scan_eligible(const ls_radio_view_t *v);
static void scan_start_now(ls_radio_panel_t *p, const ls_radio_view_t *v)
{
    if (scan_engine_get_source() == SCAN_SRC_CHANNELS && scan_eligible(v) == 0) {
        scan_engine_set_source(SCAN_SRC_BAND);
        snprintf(p->notice, sizeof(p->notice), "%s", ls_tr("No saved channels: scanning the band"));
    }
    p->lists = p->scan_choice = false;
    scan_engine_start();
}

/* ----------------------------------------------------------- the start deck

   "Way too many buttons to just start." A scan used to be SCAN, then a page
   choosing CHANNEL LIST or BAND SCAN, then its switches, then START. Now the
   front of the scanner is one row of what to scan and one key that starts it:

       [ LIST  12 ] [ BAND ] [ GPS ON ]      what: tap to choose, stays chosen
       [========  SCAN 12 CHANNELS  ========]  one tap and it runs

   While it runs the big key splits into the four things a scan is told:
   HOLD NEXT SKIP STOP, the same words and keys as the VFO's TUNE card. The
   third rail key is the list's GPS coverage filter, or the band's RANGE
   preset when BAND is chosen. Everything else is in SETUP. */

enum { SRC_LIST, SRC_BAND, SRC_THIRD, N_SRC };
static tui_rect s_src[N_SRC];
static tui_rect s_go[4];
static int      s_go_n;

/* The channels a list scan would visit now: this mode (or both when mixed),
   enabled, not locked out, in the zone. What the START key promises. */
static bool scan_visits(const ls_radio_view_t *v, const scan_channel_t *c)
{
    const int zone = scan_engine_get_zone();
    if (!c || !(c->flags & SCAN_FLAG_ENABLED) || (c->flags & SCAN_FLAG_LOCKOUT)) return false;
    if (zone >= 0 && c->zone != zone) return false;
    return c->mode == (v->fm ? SCAN_MODE_NFM : SCAN_MODE_P25) ||
           (scan_engine_mixed() && c->mode <= SCAN_MODE_NFM);
}
static int scan_eligible(const ls_radio_view_t *v)
{
    int n = 0;
    for (int i = 0; i < scan_channels_count(); i++) n += scan_visits(v, scan_channel_get(i));
    return n;
}

/* Rows the start deck takes in `body` (after the glass): the tall form when
   two cards still fit under it, a four-row band when they would not, and
   none when even that leaves no row for a card (the bar carries SCAN). */
static int start_deck_rows(tui_rect body, bool wide)
{
    const int rest = body.h - glass_rows(body, wide);
    if (ls_tui_compact()) return body.w >= 30 && rest >= 4 ? 1 : 0;   /* one row of keys */
    if (!wide && body.w >= 30 && rest >= 9 + 1 + 1 + 11) return 9;
    if (body.w >= 30 && rest >= 4 + 1 + 1 + 1) return 4;
    return 0;
}

/* Where the scan is: the sweep across the band, or the step through the list,
   read from the engine each frame, so it moves only when the scan moves. */
static void scan_ruler(const ls_radio_view_t *v, tui_surface *sf, tui_rect go, bool band, uint32_t lo, uint32_t hi, bool held)
{
    const int y = go.y;
    char left[16], right[16];
    float frac = 0.0f;
    if (band) {
        const uint32_t hz = v->receiver.effective_center_known
                                ? (uint32_t)v->receiver.effective_center_hz
                                : v->frequency;
        frac = hi > lo ? (float)((double)((int64_t)hz - (int64_t)lo) / (double)(hi - lo))
                       : 0.0f;
        snprintf(left, sizeof(left), "%.1f", lo / 1e6);
        snprintf(right, sizeof(right), "%.1f", hi / 1e6);
    } else {
        /* Position in the list the scan walks: candidate among the
           eligible channels, in list order. */
        const int cand = scan_engine_candidate();
        int pos = 0, seen = 0;
        for (int i = 0; i < scan_channels_count(); i++) {
            if (!scan_visits(v, scan_channel_get(i))) continue;
            if (i == cand) pos = seen;
            seen++;
        }
        frac = seen > 1 ? (float)pos / (float)(seen - 1) : 0.0f;
        snprintf(left, sizeof(left), "CH 1");
        snprintf(right, sizeof(right), "%d", seen);
    }
    /* Not scanning and tuned outside the band: no mark. */
    const bool mark = scan_engine_active() || (frac >= 0.0f && frac <= 1.0f);
    if (frac < 0.0f) frac = 0.0f;
    if (frac > 1.0f) frac = 1.0f;
    const uint8_t dim = TUI_ATTR(TUI_CYAN, TUI_BLACK);
    const uint8_t lab = TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK);
    const uint8_t cur = TUI_ATTR(held ? (TUI_RED | TUI_BRIGHT) : (TUI_YELLOW | TUI_BRIGHT),
                                 TUI_BLACK);
    const int lw = (int)strlen(left), rw = (int)strlen(right);
    const int x0 = go.x + lw + 1, x1 = go.x + go.w - rw - 2;
    tui_put_str(sf, go, go.x, y, left, lab);
    tui_put_str(sf, go, x1 + 2, y, right, lab);
    if (x1 > x0 + 4) {
        tui_put_char(sf, go, x0, y, '|', dim);
        tui_put_char(sf, go, x1, y, '|', dim);
        for (int x = x0 + 1; x < x1; x++)
            tui_put_char(sf, go, x, y, (x - x0) % 8 == 0 ? '+' : '-', dim);
        const int at = x0 + 1 + (int)(frac * (float)(x1 - x0 - 2) + 0.5f);
        if (mark) tui_put_char(sf, go, at, y, held ? '#' : '^', cur);
    }
}

/* WHERE THE SCAN STOPPED: a bar at each frequency it stopped on a signal, as
   tall as it stopped there often, over the ruler of the band or the list. The
   newest is white, the picked one has its figures on the line above and SAVE
   makes it a channel. Empty until a scan has stopped somewhere. */
enum { STOPS_H = 10 };          /* upright: two lines, six rows of bars, the ruler and a gap */
typedef struct { uint32_t hz, at_ms, held_ms; int n, x; uint8_t mode; } stop_sum_t;
EXT_RAM_BSS_ATTR static stop_sum_t s_stops[SCAN_STOPS_MAX];
EXT_RAM_BSS_ATTR static scan_stop_t s_stop_raw[SCAN_STOPS_MAX];
static int s_stops_n;
static uint32_t s_stop_pick;
static tui_rect s_stop_area, s_stop_save;

static bool stop_saved(uint32_t hz)
{
    for (int i = 0; i < scan_channels_count(); i++) {
        const scan_channel_t *c = scan_channel_get(i);
        if (c && c->freq_hz == hz) return true;
    }
    return false;
}

static void scan_stops(const ls_radio_view_t *v, tui_surface *sf, tui_rect r)
{
    int listed = scan_eligible(v);
    /* With no channel in the list SCAN walks the band, so that is the scale. */
    const bool band = scan_engine_get_source() == SCAN_SRC_BAND || !listed;
    const bool held = scan_engine_manual_hold() || scan_engine_audio_open();
    uint32_t lo, hi, step;
    scan_engine_get_band(&lo, &hi, &step);
    char a[16], b[16];
    if (band) { snprintf(a, sizeof(a), "%.1f", lo / 1e6); snprintf(b, sizeof(b), "%.1f", hi / 1e6); }
    else { snprintf(a, sizeof(a), "CH 1"); snprintf(b, sizeof(b), "%d", listed); }
    scan_ruler(v, sf, tui_rect_make(r.x, r.y + r.h - 1, r.w, 1), band, lo, hi, held);
    const int x0 = r.x + (int)strlen(a) + 2, x1 = r.x + r.w - (int)strlen(b) - 3;   /* scan_ruler's own ends */

    /* The stops inside this band or list, a sum a frequency, newest first. */
    const int raw = scan_engine_stops(s_stop_raw, SCAN_STOPS_MAX);
    int most = 0;
    s_stops_n = 0;
    for (int i = 0; i < raw; i++) {
        const scan_stop_t *s = &s_stop_raw[i];
        float frac = -1.0f;
        if (band) { if (s->hz >= lo && s->hz <= hi && hi > lo) frac = (float)((double)(s->hz - lo) / (double)(hi - lo)); }
        else for (int k = 0, seen = 0; k < scan_channels_count(); k++) {
            const scan_channel_t *c = scan_channel_get(k);
            if (!scan_visits(v, c)) continue;
            if (c->freq_hz == s->hz) { frac = listed > 1 ? (float)seen / (float)(listed - 1) : 0.0f; break; }
            seen++;
        }
        if (frac < 0.0f) continue;
        int k = 0;
        while (k < s_stops_n && s_stops[k].hz != s->hz) k++;
        if (k == s_stops_n) {
            s_stops[k] = (stop_sum_t){ .hz = s->hz, .at_ms = s->at_ms, .mode = s->mode,
                                       .x = x0 + (int)(frac * (float)(x1 - x0 - 1) + 0.5f) };
            s_stops_n++;
        }
        s_stops[k].n++;
        s_stops[k].held_ms += s->held_ms;
        if (s_stops[k].n > most) most = s_stops[k].n;
    }
    const tui_rect line1 = tui_rect_make(r.x, r.y, r.w, 1);
    if (!s_stops_n) {
        s_stop_pick = 0;
        tui_put_str(sf, line1, r.x, r.y, ls_tr("STOPS  none yet"), LS_ATTR_DIM);
        return;
    }
    int pick = 0;
    for (int k = 0; k < s_stops_n; k++) if (s_stops[k].hz == s_stop_pick) pick = k;
    const stop_sum_t *s = &s_stops[pick];
    const scan_channel_t *name = NULL;
    for (int i = 0; i < scan_channels_count() && !name; i++) {
        const scan_channel_t *c = scan_channel_get(i);
        if (c && c->freq_hz == s->hz) name = c;
    }
    char t[112], ago[20];
    const uint32_t gone = ((uint32_t)(esp_timer_get_time() / 1000) - s->at_ms) / 1000;
    if (gone < 90) snprintf(ago, sizeof(ago), ls_tr("%u s ago"), (unsigned)gone);
    else if (gone < 5400) snprintf(ago, sizeof(ago), ls_tr("%u min ago"), (unsigned)(gone / 60));
    else snprintf(ago, sizeof(ago), ls_tr("%u h ago"), (unsigned)(gone / 3600));
    snprintf(t, sizeof(t), ls_tr(s->n == 1 ? "%d stop, %.1f s, %s" : "%d stops, %.1f s, %s"), s->n, s->held_ms / 1000.0, ago);
    char f[40];
    int fl = snprintf(f, sizeof(f), "%.4f", s->hz / 1e6);
    if (name && strncmp(name->name, f, 4)) snprintf(f + fl, sizeof(f) - (size_t)fl, " %s", name->name);
    const uint8_t hue = pick ? TUI_YELLOW | TUI_BRIGHT : TUI_WHITE | TUI_BRIGHT;
    tui_put_str(sf, line1, r.x, r.y, ls_tr(pick ? "STOP" : "LAST STOP"), TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK));
    tui_put_str(sf, line1, r.x + 11, r.y, f, TUI_ATTR(hue, TUI_BLACK));
    const int head = r.w < 80 ? 2 : 1;                /* upright the figures take a second row */
    if (head == 2) tui_put_str(sf, r, r.x, r.y + 1, t, TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK));
    else tui_put_str(sf, line1, r.x + 14 + (int)strlen(f), r.y, t, TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK));

    const int top = r.y + head, rows = r.h - 1 - head;
    for (int k = s_stops_n - 1; k >= 0; k--) {
        const int h = (s_stops[k].n * rows + most - 1) / most;
        const uint8_t c = k == pick ? hue : k == 0 ? TUI_WHITE | TUI_BRIGHT : TUI_GREEN | (k < 4 ? TUI_BRIGHT : 0);
        for (int y = 0; y < h; y++)
            tui_put_char(sf, r, s_stops[k].x, top + rows - 1 - y, y == h - 1 ? '^' : '|', TUI_ATTR(c, TUI_BLACK));
    }
    s_stop_area = tui_rect_make(r.x, top, r.w, rows + 1);
    if (!name && scan_channels_count() < SCAN_MAX_CHANNELS && rows >= 2) {
        s_stop_save = tui_rect_make(r.x + r.w - 12, r.y, 12, rows >= 3 ? 3 : 2);
        for (int k = 0; k < s_stops_n; k++)          /* never over a bar */
            if (s_stops[k].x >= s_stop_save.x - 1 && s_stops[k].x < s_stop_save.x + 13 &&
                (s_stops[k].n * rows + most - 1) / most > rows - s_stop_save.h + 1) {
                s_stop_save.x = s_stops[k].x > r.x + r.w / 2 ? r.x + r.w / 2 : s_stop_save.x;
                break;
            }
        ls_freq_key_draw(sf, s_stop_save, ls_tr("SAVE"), 0, TUI_GREEN, false);
    }
}

static bool stops_touch(ls_radio_panel_t *p, int x, int y)
{
    if (s_stop_save.w > 0 && tui_rect_contains(s_stop_save, x, y)) {
        const stop_sum_t *s = &s_stops[0];
        for (int k = 0; k < s_stops_n; k++) if (s_stops[k].hz == s_stop_pick) s = &s_stops[k];
        char name[16];
        snprintf(name, sizeof(name), "%.4f MHz", s->hz / 1e6);
        const int zone = scan_engine_get_zone();
        if (!stop_saved(s->hz)) {
            const bool ok = scan_channel_add(name, s->hz, (scan_mode_t)s->mode, zone < 0 ? 0 : zone) >= 0;
            snprintf(p->notice, sizeof(p->notice), ls_tr(ok ? "%s saved" : "%s not saved, the list is full"), name);
        }
        return true;
    }
    if (s_stop_area.w <= 0 || !tui_rect_contains(s_stop_area, x, y) || !s_stops_n) return false;
    int best = 0;
    for (int k = 1; k < s_stops_n; k++) if (abs(s_stops[k].x - x) < abs(s_stops[best].x - x)) best = k;
    if (abs(s_stops[best].x - x) <= 6) s_stop_pick = s_stops[best].hz;
    return true;
}

static void start_deck(ls_radio_panel_t *p, const ls_radio_view_t *v, tui_surface *sf,
                       tui_rect r, bool wide)
{
    for (int i = 0; i < N_SRC; i++) s_src[i] = tui_rect_make(0, -1, 0, 0);
    s_go_n = 0;
    if (r.w < 24 || r.h < (ls_tui_compact() ? 1 : 4)) return;
    const bool active = scan_engine_active();
    const bool band = scan_engine_get_source() == SCAN_SRC_BAND;
    const int n = scan_eligible(v);
    uint32_t lo, hi, step;
    scan_engine_get_band(&lo, &hi, &step);

    /* Tall: the rail is three rows over a five-row go key. Flat (a short
       pane): one band, rail on the left and SCAN on the right; while a scan
       runs the band is all scan keys, since the source cannot change then. */
    const bool flat = r.h < 9;
    const int rail_w = r.w >= 60 ? r.w * 2 / 5 : r.w / 2;
    tui_rect rail = flat ? tui_rect_make(r.x, r.y, active ? 0 : rail_w, r.h)
                         : tui_rect_make(r.x, r.y, r.w, 3);
    tui_rect go = !flat ? tui_rect_make(r.x, r.y + 4, r.w, 5)
                : active ? r
                         : tui_rect_make(rail.x + rail.w + 1, r.y, r.w - rail.w - 1, r.h);

    char list_cap[16], third_cap[16];
    snprintf(list_cap, sizeof(list_cap), ls_tr("LIST %d"), n);
    if (band) snprintf(third_cap, sizeof(third_cap), "%s", ls_tr("RANGE"));
    else snprintf(third_cap, sizeof(third_cap), "%s",
                  ls_tr(scan_engine_location() ? "GPS ON" : "GPS OFF"));
    const char *cap[N_SRC] = { list_cap, ls_tr("BAND"), third_cap };
    /* Narrow keys get the short words: the count and the state move to the
       SCAN key and the rail's lit key. */
    if (rail.w / N_SRC < 10) { cap[0] = ls_tr("LIST"); if (!band) cap[2] = "GPS"; }
    const uint8_t hue[N_SRC] = { TUI_BLUE, TUI_YELLOW, band ? TUI_YELLOW : TUI_CYAN };
    for (int i = 0; i < N_SRC && rail.w >= N_SRC * 4; i++) {
        const int x0 = rail.x + rail.w * i / N_SRC, x1 = rail.x + rail.w * (i + 1) / N_SRC;
        s_src[i] = tui_rect_make(x0, rail.y, x1 - x0 - 1, rail.h);
        const bool on = i == SRC_LIST ? !band : i == SRC_BAND ? band
                      : !band && scan_engine_location();
        ls_freq_key_draw(sf, s_src[i], cap[i], 0, hue[i], on);
    }

    if (!active) {
        char what[48];
        if (!band && n == 0)
            /* Nothing to visit: say what START will do instead of failing. */
            snprintf(what, sizeof(what), ls_tr("SCAN BAND  (list empty)"));
        else if (band)
            snprintf(what, sizeof(what), ls_tr("SCAN %.1f-%.1f MHz"), lo / 1e6, hi / 1e6);
        else
            snprintf(what, sizeof(what), ls_tr(n == 1 ? "SCAN %d CHANNEL" : "SCAN %d CHANNELS"), n);
        if ((int)strlen(what) > go.w - 2) {
            if (!band && n > 0) snprintf(what, sizeof(what), ls_tr("SCAN %d"), n);
            else snprintf(what, sizeof(what), "%s", ls_tr("SCAN"));
        }
        s_go[0] = go;
        s_go_n = 1;
        ls_freq_key_draw(sf, go, what, 0, TUI_GREEN, true);
        if (!flat && go.w >= 30) {
            char sub[40];
            if (band || n == 0)
                snprintf(sub, sizeof(sub), ls_tr("%.2fk step  /  hang %.1fs"), step / 1000.0,
                         scan_engine_get_hang_ms() / 1000.0);
            else {
                const int z = scan_engine_get_zone();
                if (z < 0) snprintf(sub, sizeof(sub), ls_tr("all zones  /  hang %.1fs"),
                                    scan_engine_get_hang_ms() / 1000.0);
                else snprintf(sub, sizeof(sub), ls_tr("zone %d  /  hang %.1fs"), z,
                              scan_engine_get_hang_ms() / 1000.0);
            }
            const int sx = go.x + (go.w - (int)strlen(sub)) / 2;
            tui_put_str(sf, go, sx, go.y + go.h - 2, sub,
                        TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK));
        }
    } else {
        const bool held = scan_engine_manual_hold() || scan_engine_audio_open();
        const char *k[4] = { scan_engine_manual_hold() ? "RESUME" : "HOLD", "NEXT", "SKIP",
                             "STOP" };
        const uint8_t kh[4] = { TUI_RED, TUI_CYAN, TUI_CYAN, TUI_MAGENTA };
        /* Tall: keys of three rows and, under them, where the scan is - the
           sweep across the band, or the step through the list - read from
           the engine each frame, so it moves only when the scan moves. */
        const bool ruler = !wide && go.h >= 5 && go.w >= 30;
        const int kh_rows = ruler ? go.h - 2 : go.h;
        for (int i = 0; i < 4; i++) {
            const int x0 = go.x + go.w * i / 4, x1 = go.x + go.w * (i + 1) / 4;
            s_go[i] = tui_rect_make(x0, go.y, x1 - x0 - 1, kh_rows);
            ls_freq_key_draw(sf, s_go[i], k[i], 0, kh[i], i == 0 && held);
        }
        s_go_n = 4;
        if (ruler) {
            scan_ruler(v, sf, tui_rect_make(go.x, go.y + go.h - 1, go.w, 1), band, lo, hi, held);
        }
    }
    (void)p;
}

/* The deck's own taps: true when one landed. */
LS_COLD static bool start_touch(ls_radio_panel_t *p, const ls_radio_view_t *v, int x, int y)
{
    if (stops_touch(p, x, y)) return true;
    for (int i = 0; i < N_SRC; i++) {
        if (s_src[i].h <= 0 || !tui_rect_contains(s_src[i], x, y)) continue;
        const bool band = scan_engine_get_source() == SCAN_SRC_BAND;
        if (i == SRC_LIST || i == SRC_BAND) {
            const scan_src_t want = i == SRC_LIST ? SCAN_SRC_CHANNELS : SCAN_SRC_BAND;
            if (scan_engine_get_source() != want) {
                scan_engine_stop();
                scan_engine_set_source(want);
            }
        } else if (band) {
            const band_preset_t *b = band_preset_next();
            scan_engine_stop();
            scan_engine_set_band(b->lo, b->hi, b->step);
            snprintf(p->notice, sizeof(p->notice), "RANGE: %s", b->name);
        } else {
            scan_engine_stop();
            scan_engine_set_location(!scan_engine_location());
        }
        return true;
    }
    for (int i = 0; i < s_go_n; i++) {
        if (!tui_rect_contains(s_go[i], x, y)) continue;
        if (s_go_n == 1) scan_start_now(p, v);
        else {
            static const char key[4] = { 'H', 'N', 'K', 'X' };
            (void)ls_radio_scan_key(key[i]);
        }
        return true;
    }
    return false;
}

/* Large text leaves 34x41 cells in portrait and 79x17 in landscape. Keep
   the same actions and hit testing, but spend fewer rows on decoration. */
/* THE FRONT: glass, the start deck, then the list a running scan walks or
   the cards. The VFO page is made of the same pieces, so the two pages are
   one instrument. A scan on the stored list keeps the list in view -
   watching it hop is most of the point - and the deck down to two cards. */
static void front(ls_radio_panel_t *p, const ls_radio_view_t *v, tui_surface *sf,
                  tui_rect body, bool wide)
{
    const bool active = scan_engine_active();
    int gh = glass_rows(body, wide);
    if (ls_tui_compact()) {
        /* Desk: the keys are one row each, so the glass keeps the rest. */
        const bool on_list = active && scan_engine_get_source() == SCAN_SRC_CHANNELS;
        const int keys = 3 + deck_rows(body, on_list ? 2 : 4);
        if (!on_list && body.h - keys > gh) gh = body.h - keys;
    }
    const int sh = start_deck_rows(body, wide);
    const int glass_cards = v->set_squelch_pct || v->has_squelch ? 2 : 1;
    if (!ls_tui_compact() && !wide && !(active && scan_engine_get_source() == SCAN_SRC_CHANNELS)) {
        /* Upright, what the stops do not need is level history on the glass. */
        const tui_rect under = tui_rect_make(body.x, body.y, body.w, body.h - gh - (sh ? sh + 2 : 0));
        const int spare = under.h - deck_rows(under, glass_cards) - STOPS_H;
        if (spare > 0) gh += spare;
    }
    glass(sf, tui_rect_make(body.x, body.y, body.w, gh), p, v, wide);
    tui_rect rest = tui_rect_make(body.x, body.y + gh, body.w, body.h - gh);
    if (sh) {
        start_deck(p, v, sf, ls_clear_side_camera(tui_rect_make(rest.x, rest.y + 1, rest.w, sh)), wide);
        rest.y += sh + 2;
        rest.h -= sh + 2;
    } else {
        start_deck(p, v, sf, tui_rect_make(0, 0, 0, 0), wide);
    }
    if (deck_strip(rest)) {
        const int dh = ls_levels_rows(rest.w);
        if (rest.h - dh >= 5) scan_stops(v, sf, tui_rect_make(rest.x, rest.y, rest.w, rest.h - dh - 1));
        rest.y += rest.h - dh;
        rest.h = dh;
        deck_draw(sf, rest, v, N_CARD);
        return;
    }
    const bool list = active && scan_engine_get_source() == SCAN_SRC_CHANNELS;
    /* Two columns of cards fit a short wide pane, so width buys the whole
       deck back that height could not. */
    /* On the glass a level that is set once a month (HANG, OPEN AT) stays in
       SETUP and its rows show where the scan has stopped. */
    const int want = !ls_tui_compact() ? glass_cards : list ? 2 : (rest.h >= 13 || rest.w >= 56) ? 4 : 2;
    const int dh = deck_rows(rest, want);
    if (!list && !ls_tui_compact() && rest.h - dh >= 8) {
        scan_stops(v, sf, tui_rect_make(rest.x, rest.y, rest.w, rest.h - dh - 1));
        rest.y += rest.h - dh;
        rest.h = dh;
    }
    if (list && rest.h - dh >= 10) {
        channel_list(p, v, sf, tui_rect_make(rest.x, rest.y, rest.w, rest.h - dh));
        rest.y += rest.h - dh;
        rest.h = dh;
    }
    deck_draw(sf, rest, v, want);
}

/* The one line over everything: what the scan is doing, a notice from the
   last tap, or the receiver's state. */
static void status_text(const ls_radio_panel_t *p, const ls_radio_view_t *v, char *text,
                        size_t n, bool compact)
{
    if (p->lists)
        snprintf(text, n, ls_tr("SAVED CHANNELS / ZONE %d"), scan_engine_get_zone());
    else if (scan_engine_manual_hold())
        snprintf(text, n, "%s", ls_tr(scan_engine_get_source() == SCAN_SRC_BAND
                                      ? "BAND SCAN / HOLD" : "CHANNEL LIST / HOLD"));
    else if (scan_engine_active()) {
        char state[64];
        scan_engine_status(state, sizeof(state));
        if (compact) snprintf(text, n, "%s", state);
        else snprintf(text, n, "%s / %s",
                      ls_tr(scan_engine_get_source() == SCAN_SRC_BAND ? "BAND SCAN" : "CHANNEL LIST"),
                      state);
    } else if (p->notice[0])
        snprintf(text, n, "%s", p->notice);
    else if (!v->receiver.receiver_streaming)
        snprintf(text, n, "%s / %s", v->mode,
                 ls_tr(compact ? "NO USB RECEIVER" : "NO RECEIVER / CONNECT USB SDR"));
    else
        snprintf(text, n, "%s / %s", v->mode, ls_tr("READY / TAP SCAN"));
}

static void compact_panel(ls_radio_panel_t *p, const ls_radio_view_t *v,
                          tui_surface *sf, tui_rect a)
{
    const bool wide = a.w > 72;
    a.x++;
    a.w -= 2;
    /* Three keys fit across in one row; the list bar keeps its two rows. A
       pane with no room for the start deck gets the scan keys on the bar. */
    buttons(p, v, true);
    if (!p->lists && !start_deck_rows(tui_rect_make(a.x, a.y + 4, a.w, a.h - (wide ? 4 : 5) - 5),
                                      wide))
        buttons(p, v, false);
    const int bh = p->nbuttons > 4 ? (wide ? 4 : 10) : (wide ? 4 : 5);
    tui_rect controls = tui_rect_make(a.x, a.y + a.h - bh, a.w, bh);
    if (!wide && p->nbuttons > 4) {
        /* Two columns of list keys with padding: letting a 32-column pane
           choose three silently truncates the labels. */
        controls.x += (controls.w - 28) / 2;
        controls.w = 28;
    }
    const bool short_view = wide && a.h < 15;
    const int header = short_view ? 1 : 4;
    tui_rect body = tui_rect_make(a.x, a.y + header, a.w, controls.y - a.y - header - !short_view);
    tui_rect lens;
    if (wide && ls_tui_cutout(&lens) && controls.y < lens.y+lens.h && controls.y+bh > lens.y) {
        controls.y=body.y;
        body.y+=bh;
    }
    tui_rect state = tui_rect_make(a.x, a.y, a.w, 3);
    char text[96];
    status_text(p, v, text, sizeof(text), true);
    if (short_view) tui_put_str(sf, state, state.x, state.y, text, amber);
    else {
        tui_box(sf, state, NULL, cyan);
        line(sf, state, 1, text, amber);
    }
    if (wide) body = ls_clear_side_camera(body);
    if (p->lists) channel_list(p, v, sf, body);
    else front(p, v, sf, body, wide);
    if (wide && !ls_tui_compact()) {
        controls.x--;
        controls.w+=2;
        ls_btn_bar_grid_slot(sf,controls,p->buttons,p->nbuttons,p->focus,LS_BTN_SLOT_SCREEN,1,NULL);
    } else ls_btn_bar_raised(sf, controls, p->buttons, p->nbuttons, p->focus);
}

LS_COLD static char action(ls_radio_panel_t *p, const ls_radio_view_t *v, char c);
/* ------------------------------------------------------ the square face ---

   What a scan would visit, or where a running one is, and thumb keys under
   it: what to scan and one key that starts it, or the four things a running
   scan is told. */
EXT_RAM_BSS_ATTR static ls_sq_key_t s_sqk[2][4];
static tui_rect s_sqb[2];
static int s_sqn[2], s_sq_from;
EXT_RAM_BSS_ATTR static ls_sq_list_t s_sq;
static const ls_radio_panel_t *s_sqp;

static void sq_chan(int i, ls_sq_row_t *o)
{
    memset(o, 0, sizeof(*o));
    o->km = -1;
    o->kind = "";
    const scan_channel_t *c = scan_channel_get(s_sqp->visible[(s_sq_from + i) % s_sqp->count]);
    if (!c) return;
    const bool off = !(c->flags & SCAN_FLAG_ENABLED), out = c->flags & SCAN_FLAG_LOCKOUT;
    o->hue = off || out ? TUI_BLUE : c->mode == SCAN_MODE_P25 ? TUI_GREEN : TUI_YELLOW;
    snprintf(o->name, sizeof(o->name), "%.*s", (int)sizeof(c->name), c->name);
    snprintf(o->right, sizeof(o->right), "%.4f", c->freq_hz / 1e6);
    snprintf(o->line, sizeof(o->line), "%s  zone %d%s", c->mode == SCAN_MODE_P25 ? "P25" : "FM", c->zone,
             off ? "  off" : out ? "  skipped" : "  on");
}

static void sq_fact(tui_surface *sf, tui_rect a, int y, const char *k, const char *t)
{
    tui_put_str(sf, a, a.x + 1, y, ls_tr(k), cyan);
    tui_put_str(sf, a, a.x + 11, y, t, amber);
}

static void sq_scan(ls_radio_panel_t *p, const ls_radio_view_t *v, tui_surface *sf, tui_rect a)
{
    static EXT_RAM_BSS_ATTR char now[4][20];
    char t[64], state[40];
    const bool active = scan_engine_active(), hold = scan_engine_manual_hold();
    const bool list = scan_engine_get_source() == SCAN_SRC_CHANNELS;
    const int n = scan_eligible(v), zone = scan_engine_get_zone();
    const ls_rsel_sdr_state_t sdr = v->sdr_job_set
                                        ? ls_rsel_sdr_missing((ls_rsel_job_t)v->sdr_job) : LS_RSEL_SDR_HERE;
    const bool gone = sdr == LS_RSEL_SDR_NONE || sdr == LS_RSEL_SDR_GONE;
    uint32_t lo, hi, step;
    scan_engine_get_band(&lo, &hi, &step);
    p->lists = false;
    s_go_n = 0;
    for (int i = 0; i < N_SRC; i++) s_src[i] = tui_rect_make(0, -1, 0, 0);
    s_sq.list = tui_rect_make(0, -1, 0, 0);
    s_sqp = p;
    p->count = s_sq_from = 0;
    for (int i = 0; i < scan_channels_count() && p->count < (int)(sizeof(p->visible) / sizeof(p->visible[0])); i++) {
        const scan_channel_t *c = scan_channel_get(i);
        if (active ? !scan_visits(v, c) : !c || !(c->mode == (v->fm ? SCAN_MODE_NFM : SCAN_MODE_P25) ||
                                                  (scan_engine_mixed() && c->mode <= SCAN_MODE_NFM))) continue;
        if (active && i == scan_engine_candidate()) s_sq_from = p->count + 1;
        p->visible[p->count++] = i;
    }
    if (p->selected >= p->count) p->selected = p->count ? p->count - 1 : 0;
    s_sel_ch = p->count ? p->visible[p->selected] : -1;

    s_sqb[1] = tui_rect_make(a.x, a.y + a.h - LS_SQ_KEY_H, a.w, LS_SQ_KEY_H);
    s_sqb[0] = tui_rect_make(0, -1, 0, 0);
    a.h -= LS_SQ_KEY_H;
    if (active) {
        s_sqn[1] = 4;
        s_sqk[1][0] = (ls_sq_key_t){ hold ? "RESUME" : "HOLD", TUI_RED, hold, 'H', hold ? "held" : "stay here" };
        s_sqk[1][1] = (ls_sq_key_t){ "NEXT", TUI_CYAN, false, 'N', ">" };
        s_sqk[1][2] = (ls_sq_key_t){ "SKIP", TUI_YELLOW, false, 'K', "leave out" };
        s_sqk[1][3] = (ls_sq_key_t){ "STOP", TUI_MAGENTA, false, 'X', "scan" };
    } else {
        a.h -= LS_SQ_KEY_H;
        s_sqb[0] = tui_rect_make(a.x, a.y + a.h, a.w, LS_SQ_KEY_H);
        snprintf(now[0], sizeof(now[0]), "%d ch", n);
        snprintf(now[1], sizeof(now[1]), "%.0f-%.0f", lo / 1e6, hi / 1e6);
        snprintf(now[2], sizeof(now[2]), "%.4f", v->frequency / 1e6);
        s_sqn[0] = 4;
        s_sqk[0][0] = (ls_sq_key_t){ "LIST", TUI_BLUE, list, 'L', now[0] };
        s_sqk[0][1] = (ls_sq_key_t){ "BAND", TUI_YELLOW, !list, 'B', now[1] };
        s_sqk[0][2] = (ls_sq_key_t){ "SAVE", TUI_MAGENTA, false, 'F', now[2] };
        s_sqk[0][3] = (ls_sq_key_t){ "SETUP", TUI_CYAN, false, 'C', "scan" };
        ls_sq_keys_draw(sf, s_sqb[0], s_sqk[0], s_sqn[0]);
        if (!list || !n) snprintf(now[3], sizeof(now[3]), "%.1f to %.1f MHz", lo / 1e6, hi / 1e6);
        else snprintf(now[3], sizeof(now[3]), "%d channel%s", n, n == 1 ? "" : "s");
        s_sqn[1] = 1;
        s_sqk[1][0] = gone ? (ls_sq_key_t){ "RADIO", TUI_YELLOW, true, 'r', "choose one" }
                           : (ls_sq_key_t){ "START", TUI_GREEN, true, 'S', now[3] };
    }
    ls_sq_keys_draw(sf, s_sqb[1], s_sqk[1], s_sqn[1]);

    /* A long notice has a row of its own over the figures. */
    const bool rows = list && !active && p->count, own = !rows && strlen(p->notice) > 22;
    snprintf(state, sizeof(state), "%s", ls_tr(p->notice[0] && !own ? p->notice : gone ? "no radio"
             : hold ? "held" : active ? scan_engine_audio_open() ? "stopped on a call" : "scanning"
             : !v->receiver.receiver_streaming ? "receiver off" : "ready"));
    if (rows) {
        if (zone < 0) snprintf(t, sizeof(t), "%d saved", p->count);
        else snprintf(t, sizeof(t), "%d saved, zone %d", p->count, zone);
        s_sq.open = "TUNE";
        ls_sq_list_draw(&s_sq, sf, a, t, state, TUI_BLUE, p->count, sq_chan, "", &p->selected);
        return;
    }
    snprintf(t, sizeof(t), "%s", ls_tr(list && (active || !n) ? active ? "the list" : "no saved channels" : "the band"));
    ls_sq_list_draw(&s_sq, sf, tui_rect_make(a.x, a.y, a.w, 1), t, state, list ? TUI_BLUE : TUI_YELLOW, 0, sq_chan, "", NULL);
    if (own) tui_put_str(sf, a, a.x + 1, a.y + 1, p->notice, amber);
    const uint32_t hz = v->receiver.effective_center_known ? (uint32_t)v->receiver.effective_center_hz : v->frequency;
    snprintf(t, sizeof(t), "%lu.%04lu", (unsigned long)(hz / 1000000), (unsigned long)(hz % 1000000 / 100));
    /* Keep the ruler above the first key when the receiver tray is up. */
    const bool compact = a.h < (active ? 11 : 9);
    if (compact) tui_put_str(sf, a, a.x + (a.w - (int)strlen(t)) / 2, a.y + 2, t, active ? amber : white);
    else ls_radio_glass_number(sf, a, a.x + (a.w - ls_radio_glass_number_w(t, 1)) / 2, a.y + 2, t, 1, active ? amber : white, NULL);
    int y = a.y + (compact ? 4 : 8);
    const scan_channel_t *c = active && list ? scan_channel_get(scan_engine_candidate()) : NULL;
    if (c) {
        snprintf(t, sizeof(t), "%.*s  zone %d  %s", (int)sizeof(c->name), c->name, c->zone, c->mode == SCAN_MODE_P25 ? "P25" : "FM");
        tui_put_str(sf, a, a.x + (a.w - (int)strlen(t)) / 2, y, t, cyan);
    }
    y += active;
    if (active && (v->has_squelch || v->has_signal)) { meter(sf, a, a.x + 1, y, a.w - 2, v, false); y++; }
    scan_ruler(v, sf, tui_rect_make(a.x + 1, y, a.w - 2, 1), !(active && list), lo, hi, hold || (active && scan_engine_audio_open()));
    y += 2;
    const tui_rect rest = tui_rect_make(a.x, y, a.w, a.y + a.h - y);
    if (rest.h <= 0) return;
    if (active && list && p->count > 1) {
        /* What it goes to next, in its order. */
        ls_sq_list_draw(&s_sq, sf, rest, ls_tr("next"), NULL, TUI_CYAN, p->count - 1, sq_chan, "", NULL);
        s_sq.list = tui_rect_make(0, -1, 0, 0);
    } else if (active) trace_draw(sf, rest, rest.x + 1, rest.y, rest.w - 2, rest.h, v->gate);
    else {
        const uint32_t steps = step ? (hi - lo) / step + 1 : 1;
        snprintf(t, sizeof(t), "%.2f kHz, %lu of them", step / 1000.0, (unsigned long)steps);
        sq_fact(sf, a, y, "STEPS", t);
        const unsigned s = (unsigned)(steps * 23 / 100);
        if (s < 120) snprintf(t, sizeof(t), "about %u s", s ? s : 1);
        else snprintf(t, sizeof(t), "about %u min", (s + 30) / 60);
        sq_fact(sf, a, y + 1, "ONE PASS", t);
    }
}

static char sq_scan_touch(ls_radio_panel_t *p, const ls_radio_view_t *v, int x, int y)
{
    int id = -1;
    for (int b = 0; b < 2 && id < 0; b++) id = ls_sq_keys_hit(s_sqb[b], s_sqk[b], s_sqn[b], x, y);
    if (id == 'r') return 'r';
    if (id < 0) {
        const int i = ls_sq_list_hit(&s_sq, x, y);
        if (i < 0 || i >= p->count) return 0;
        p->selected = i;
        id = 'E';
    }
    p->notice[0] = 0;
    if (id == 'L' || id == 'B') {
        const scan_src_t want = id == 'L' ? SCAN_SRC_CHANNELS : SCAN_SRC_BAND;
        if (scan_engine_get_source() != want) scan_engine_set_source(want);
        /* The band again: the next range. */
        else if (id == 'B') { p->lists = true; (void)action(p, v, 'R'); }
    } else {
        p->lists = id == 'E' || id == 'F';
        (void)action(p, v, (char)id);
    }
    p->lists = false;
    return 0;
}

void ls_radio_panel_draw(ls_radio_panel_t *p, const ls_radio_view_t *v, tui_surface *sf, tui_rect a)
{
    ls_radio_view_t actual = *v;
    if (scan_engine_active() && scan_engine_mixed()) {
        const scan_channel_t *c = scan_channel_get(scan_engine_candidate());
        if (c) {
            actual.fm = c->mode == SCAN_MODE_NFM;
            actual.mode = actual.fm ? "NFM / MIXED" : "P25 I / MIXED";
            actual.frequency = c->freq_hz;
            scan_engine_receiver_status(&actual.receiver);
            v = &actual;
        }
    }
    /* A drag first, against the bars the last frame drew; then they are
       forgotten until the deck and the glass draw them again, so a layout
       without them (the lists, a pane too small) has none to take or tap.
       The value under a dragging finger is what the deck and gate show. */
    deck_follow(v);
    s_cards = 0;
    s_gate = tui_rect_make(0, -1, 0, 0);
    s_stop_area = s_stop_save = tui_rect_make(0, -1, 0, 0);
    if (s_drag_id == CARD_VOL || s_drag_id == CARD_SQL) {
        /* `actual` already holds the view, whichever one v points at. */
        if (s_drag_id == CARD_VOL) actual.volume = s_drag_value;
        else actual.gate = s_drag_value / 100.0f;
        v = &actual;
    }
    /* Once a frame, and only here: the activity trace advances by one reading
       and a key lit by a tap fades. Both are animation the panel owns, so
       neither costs the receiver anything. */
    trace_push(v->signal, v->has_squelch || v->has_signal);
    if (s_flash_ttl > 0 && --s_flash_ttl == 0) s_flash = -1;
    const bool wide = a.w > 72;
    p->scan_choice = false;
    if (ls_tui_is_square()) { sq_scan(p, v, sf, a); return; }
    if (a.w >= 32 && a.h >= (wide ? 11 : 30) && (a.w < 38 || a.h < 20)) {
        compact_panel(p, v, sf, a);
        return;
    }
    if (a.w < 38 || a.h < (wide ? 20 : 34)) {
        ls_panel_notice(sf, a, "RADIO", LS_TEXT(t_ls_radio_panel_open_a_larger_radio, "Open a larger radio view"), LS_KEYS(LS_TEXT(t_ls_radio_panel_m_detailed_controls, "M: detailed controls"), "DETAILS opens the controls"));
        ls_btn_clear_hits();
        return;
    }
    a.x++;
    a.w -= 2;
    char text[96];
    status_text(p, v, text, sizeof(text), false);
    tui_rect status = tui_rect_make(a.x, a.y + 1, a.w, 3);
    /* A desk window: the state line sits in a sunken well, the keys in an
       etched group at the foot (the app's toolbar is above). */
    const bool desk = ls_tui_compact() && ls_dui_desk();
    /* Sideways the front's status is one line, the page has the rows. */
    const bool flat = !p->lists && !ls_tui_compact() && wide && ls_tui_is_wide() && a.w >= 80;
    if (desk) ls_dui_well(sf, status, NULL);
    else if (!flat) tui_box(sf, status, NULL, cyan);
    if (flat) line(sf, tui_rect_make(a.x - 2, a.y, a.w, 1), 0, text, amber);
    else line(sf, status, 1, text, amber);
    buttons(p, v, true);
    if (!p->lists && !start_deck_rows(tui_rect_make(a.x, a.y + 5, a.w, a.h - 11), wide))
        buttons(p, v, false);
    const int bh = desk ? 3 : ls_tui_compact() ? 1 : flat ? (ls_tui_real_keys() ? 3 : 4) : p->nbuttons > 4 ? (wide ? 5 : 10) : 5;
    tui_rect controls = tui_rect_make(a.x, a.y + a.h - bh, a.w, bh);
    tui_rect body = flat ? tui_rect_make(a.x, a.y + 1, a.w, controls.y - a.y - 2)
                         : tui_rect_make(a.x, a.y + 5, a.w, controls.y - a.y - 6);
    if (desk) controls = ls_dui_group(sf, controls, "Scanner");
    if (p->lists) {
        uint32_t lo, hi, step;
        scan_engine_get_band(&lo, &hi, &step);
        LS_SNPRINTF(t_ls_radio_panel_s_zone_d_1fs, text, sizeof(text), "%s / ZONE %d / %.1fs hang",
                 scan_engine_get_source() == SCAN_SRC_BAND ? "BAND" : "CHANNELS",
                 scan_engine_get_zone(), scan_engine_get_hang_ms() / 1000.0);
        line(sf, body, 0, text, amber);
        LS_SNPRINTF(t_ls_radio_panel_4f_4f_mhz_1fk, text, sizeof(text), "%.4f - %.4f MHz / %.1fk", lo / 1e6, hi / 1e6, step / 1000.0);
        if (ls_tui_compact() && (int)strlen(text) + 4 <= body.w)
            /* A desk window: the band being scanned is a readout, on a VFD. */
            ls_dui_vfd(sf, tui_rect_make(body.x + 1, body.y + (wide ? 1 : 2), (int)strlen(text) + 2, 1), text,
                       LS_DUI_VFD_CYAN | LS_DUI_VFD_SMALL);
        else
        line(sf, body, wide ? 1 : 2, text, white);
        line(sf, body, wide ? 2 : 4,
             p->notice[0] ? p->notice : "Zone -1 = all / changes stop scanning", LS_ATTR_DIM);
        body.y += wide ? 3 : 6;
        body.h -= wide ? 3 : 6;
        channel_list(p, v, sf, body);
    } else {
        front(p, v, sf, body, wide);
    }
    if (!ls_tui_compact() && controls.h>=4 && p->nbuttons<=4) {
        controls.x--;
        controls.w+=2;
        ls_btn_bar_grid_slot(sf,controls,p->buttons,p->nbuttons,p->focus,LS_BTN_SLOT_SCREEN,1,NULL);
    } else ls_btn_bar_raised(sf, controls, p->buttons, p->nbuttons, p->focus);
}

LS_COLD static char action(ls_radio_panel_t *p, const ls_radio_view_t *v, char c)
{
    ls_radio_view_t actual = *v;
    if (scan_engine_active() && scan_engine_mixed()) {
        const scan_channel_t *channel = scan_channel_get(scan_engine_candidate());
        if (channel) {
            actual.fm = channel->mode == SCAN_MODE_NFM;
            scan_engine_receiver_status(&actual.receiver);
            actual.frequency = actual.receiver.effective_center_known ?
                (uint32_t)actual.receiver.effective_center_hz : channel->freq_hz;
            v = &actual;
        }
    }
    if (c >= 'a' && c <= 'z')
        c -= 32;
    if (p->lists) {
        if (c == 'M') {
            p->lists = false;
            p->notice[0] = 0;
            return 0;
        }
        if (c == 'F') {
            scan_engine_stop();
            int mode = v->fm ? SCAN_MODE_NFM : SCAN_MODE_P25;
            int zone = scan_engine_get_zone();
            if (zone < 0)
                zone = 0;
            if (v->fm && strcmp(v->mode, "NFM")) {
                LS_SNPUTS(t_ls_radio_panel_select_nfm_before_saving, p->notice, sizeof(p->notice), "Select NFM before saving a scan channel");
                return 0;
            }
            char name[16];
            snprintf(name, sizeof(name), "%.4f MHz", v->frequency / 1e6);
            int idx = -1;
            for (int i = 0; i < scan_channels_count(); i++) {
                const scan_channel_t *saved = scan_channel_get(i);
                if (saved && saved->freq_hz == v->frequency && saved->zone == zone &&
                    saved->mode == mode) {
                    idx = i;
                    break;
                }
            }
            if (idx >= 0)
                LS_SNPRINTF(t_ls_radio_panel_already_saved_in_zone, p->notice, sizeof(p->notice), "Already saved in zone %d", zone);
            else {
                idx = scan_channel_add(name, v->frequency, mode, zone);
                snprintf(p->notice, sizeof(p->notice),
                         idx >= 0 ? "Channel saved" : "Could not save channel / list full");
                if (idx >= 0 && v->fm && v->tone_required &&
                    !scan_channel_set_tone(idx, v->tone_required))
                    LS_SNPUTS(t_ls_radio_panel_could_not_save_receive, p->notice, sizeof(p->notice), "Could not save receive tone");
            }
        } else if (c == 'E' && p->count) {
            scan_engine_stop();
            int idx = p->visible[p->selected];
            const scan_channel_t *ch = scan_channel_get(idx);
            if (ch)
                scan_channel_set_enabled(idx, !(ch->flags & SCAN_FLAG_ENABLED));
        } else if (c == 'Z') {
            scan_engine_stop();
            int z = scan_engine_get_zone() + 1;
            scan_engine_set_zone(z >= SCAN_MAX_ZONES ? -1 : z);
        } else if (c == 'O') {
            /* USE LIST / USE BAND: what the big SCAN key will start. */
            scan_engine_stop();
            const bool band = scan_engine_get_source() == SCAN_SRC_BAND;
            scan_engine_set_source(band ? SCAN_SRC_CHANNELS : SCAN_SRC_BAND);
            snprintf(p->notice, sizeof(p->notice), "%s",
                     ls_tr(band ? "SCAN will visit the list" : "SCAN will sweep the band"));
        } else if (c == 'R') {
            scan_engine_stop();
            const band_preset_t *b = band_preset_next();
            scan_engine_set_band(b->lo, b->hi, b->step);
            scan_engine_set_source(SCAN_SRC_BAND);
            LS_SNPRINTF(t_ls_radio_panel_range_s_1fk_step, p->notice, sizeof(p->notice), "RANGE: %s / %.1fk step", b->name,
                     b->step / 1000.0);
        }
        return 0;
    }
    if (c == 'C') {
        /* SETUP: source, zone, GPS filter, mixed audio, hang, the threshold,
           the priority look, the band and the per-channel flags - the same
           house options list on FM and P25. */
        ls_opt_open(ls_scan_options(v->fm, s_sel_ch));
    } else if (c == 'L') {
        p->lists = true;
        p->notice[0] = 0;
    } else if (c == 'S') {
        /* One key, one tap: START what the rail says. */
        if (!scan_engine_active()) scan_start_now(p, v);
    } else if (!ls_radio_scan_key(c))
        return c;
    if (c == 'X') p->notice[0] = 0;
    return 0;
}

char ls_radio_panel_key(ls_radio_panel_t *p, const ls_radio_view_t *v, ls_tk_t k, char c)
{
    if (k == LS_TK_ESC) {
        if (p->lists) {
            p->lists = false;
            return 0;
        }
        return 'M';
    }
    if (p->lists && !p->scan_choice && (k == LS_TK_UP || k == LS_TK_DOWN)) {
        if (p->count)
            p->selected = (p->selected + (k == LS_TK_UP ? p->count - 1 : 1)) % p->count;
        return 0;
    }
    /* Lists and scan setup retain navigation. The receiver owns left/right tuning. */
    if (!p->lists && !p->scan_choice && (k == LS_TK_LEFT || k == LS_TK_RIGHT)) {
        p->focus = -1;
        return k == LS_TK_LEFT ? '[' : ']';
    }
    if (k == LS_TK_CHAR)
        return action(p, v, c);
    if (k == LS_TK_ENTER && p->focus >= 0 && p->focus < p->nbuttons)
        return action(p, v, p->buttons[p->focus].key);
    ls_btn_navigate(k, &p->slot, &p->focus, false);
    return 0;
}
LS_COLD char ls_radio_panel_touch(ls_radio_panel_t *p, const ls_radio_view_t *v, int x, int y)
{
    /* The deck first: its keys and the gate slider are inside the body, so a
       tap there is never a tap on the bar, and the bar's own hit table only
       covers the rows it drew. */
    /* The lift of a drag that already set its value, not a press. */
    if (ls_slider_drag_tap_is_lift(&s_drag)) return 0;
    if (ls_tui_is_square()) return sq_scan_touch(p, v, x, y);
    if (!p->lists) {
        if (v->sdr_job_set &&
            ls_rsel_sdr_missing_touch(x, y, (ls_rsel_job_t)v->sdr_job, NULL, NULL)) return 0;
        if (start_touch(p, v, x, y)) return 0;
        char pass = 0;
        if (deck_touch(v, x, y, &pass)) return pass;
    }
    if (p->lists && !p->scan_choice &&
        (tui_rect_contains(p->previous, x, y) || tui_rect_contains(p->next, x, y))) {
        int rows = (p->list_area.h - 7) / 3;
        if (rows < 1)
            rows = 1;
        p->selected += tui_rect_contains(p->previous, x, y) ? -rows : rows;
        if (p->selected < 0)
            p->selected = 0;
        if (p->selected >= p->count)
            p->selected = p->count ? p->count - 1 : 0;
        return 0;
    }
    if (p->lists && !p->scan_choice && tui_rect_contains(p->list_area, x, y)) {
        int rows = (p->list_area.h - 7) / 3;
        if (rows < 1) rows = 1;
        int pos = p->first + (y - p->list_area.y - 2) / 3;
        if (y >= p->list_area.y + 2 && pos < p->first + rows && pos < p->count)
            p->selected = pos;
        return 0;
    }
    int hit = ls_btn_hit(x, y);
    return hit >= 0 && hit < p->nbuttons ? action(p, v, p->buttons[hit].key) : 0;
}

/* ------------------------------------------------ the frequency keypad -- */

/* FM's VFO keypad, moved here so P25 draws the same one rather than a copy
   that drifts. Drawing only: the caller owns the entry text and the rects. */
void ls_freq_key_draw(tui_surface *sf, tui_rect k, const char *cap, char badge,
                      uint8_t hue, bool strong)
{
    if (k.w < 3 || k.h < 1) return;
    if (ls_tui_compact()) {
        /* A one-row key centred in its rect; the rect stays the target. */
        const ls_btn_t b = { .label = cap, .key = badge, .on = strong };
        const int w = ls_key1_width(&b);
        ls_key1_draw(sf, k, k.x + (k.w > w ? (k.w - w) / 2 : 0), k.y + (k.h - 1) / 2, &b, false);
        (void)hue;
        return;
    }
    cap = ls_tr(cap);
    const bool outline = ls_tui_is_square() && k.h >= 3;
    if (outline) tui_fill(sf, k, ' ', TUI_ATTR(TUI_WHITE, TUI_BLACK));
    else ls_fill_dither(sf, k, strong ? LS_DITHER_HEAVY : LS_DITHER_LIGHT, hue);
    const uint8_t edge = TUI_ATTR(hue, TUI_BLACK);
    const uint8_t face = TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK);
    if (outline) ls_rframe(sf, k, k, strong ? '=' : '-', TUI_ATTR(hue | TUI_BRIGHT, TUI_BLACK));
    else if (k.h >= 3) {
        for (int x = 0; x < k.w; ++x) {
            tui_put_char(sf, k, k.x + x, k.y, '=', edge);
            tui_put_char(sf, k, k.x + x, k.y + k.h - 1, '=', edge);
        }
    }
    const int n = (int)strlen(cap);
    if (n == 1 && k.h >= 7 && k.w >= 9 && ls_glyph_has(cap[0])) {
        ls_glyph_draw(sf, k, cap[0], face);
    } else if (n == 1 && k.h >= 5 && k.w >= 5 && (cap[0] == '.' ? k.h < 7 : ls_glyph_has(cap[0]))) {
        /* Three rows between the key's own edges: the same figure in dots,
           two to a stroke. */
        const char *const *fig = cap[0] == '.' ? NULL : ls_glyph_figure(cap[0]);
        const int x0 = k.x + (k.w - 3) / 2, y0 = k.y + (k.h - 3) / 2;
        for (int y = 0; y < 3; ++y) for (int x = -1; x < 4; ++x)
            tui_put_char(sf, k, x0 + x, y0 + y, ' ', face);
        for (int cy = 0; cy < 3; ++cy) for (int cx = 0; cx < 3; ++cx) {
            unsigned bits = 0;
            for (int d = 0; d < 4; ++d) {
                const int py = (cy * 4 + d - 1) / 2;
                if (cy * 4 + d < 1 || py >= LS_GLYPH_ROWS) continue;
                if (fig ? fig[py][cx] == 'X' : py == 4 && cx == 1) bits |= d < 3 ? 9u << d : 0xC0u;
            }
            if (bits) ls_braille_glyph_put(sf, k, x0 + cx, y0 + cy, (int16_t)(0x2800 | bits), face);
        }
    } else if (n == 1 && cap[0] == '.' && k.h >= 5) {
        /* A point the size of the point on the figures beside it. */
        const int px = k.x + (k.w - 3) / 2, py = k.y + k.h - 3;
        for (int yy = 0; yy < 2; ++yy)
            for (int xx = 0; xx < 3; ++xx)
                tui_put_char(sf, k, px + xx, py + yy, LS_TUI_SHADE_FULL, face);
    } else {
        const int x = k.x + (k.w - n) / 2, y = k.y + (k.h - 1) / 2;
        if (x - 1 > k.x) tui_put_char(sf, k, x - 1, y, ' ', face);
        if (x + n < k.x + k.w - 1) tui_put_char(sf, k, x + n, y, ' ', face);
        tui_put_str(sf, k, x, y, cap, face);
    }
    if (badge && k.w >= 5)
        tui_put_char(sf, k, k.x + 1, k.y, badge, edge);
}

void ls_freq_pad_draw(tui_surface *sf, tui_rect area, const char *entry,
                      bool invalid, uint32_t blink, tui_rect keys[12],
                      tui_rect actions[3])
{
    static const char *const KEY[12] = { "1", "2", "3", "4", "5", "6",
                                         "7", "8", "9", ".", "0", "DEL" };
    static const char BADGE[12] = { '1','2','3','4','5','6','7','8','9','.','0',0 };
    static const char *const ACT[3] = { "CLEAR", "CANCEL", "TUNE" };
    const uint8_t edge = TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK);
    memset(keys, 0, 12 * sizeof(tui_rect));
    memset(actions, 0, 3 * sizeof(tui_rect));

    if (ls_tui_compact()) {
        /* The desk has a keyboard: a field to type into and three keys,
           on one row. The digit keys are not drawn and take no taps. */
        int x = area.x + 1;
        const int y = area.y;
        tui_put_str(sf, area, x, y, ls_tr("FREQUENCY"), edge);
        x += 10;
        ls_field1_draw(sf, area, x, y, 16, entry, true, TUI_YELLOW | TUI_BRIGHT);
        x += 17;
        tui_put_str(sf, area, x, y, ls_tr("MHz"), edge);
        x += 5;
        static const char HOT[3] = { 'c', 0, 0 };
        for (int i = 0; i < 3; ++i) {
            const ls_btn_t b = { .label = ACT[i], .key = HOT[i], .on = i == 2 };
            const int w = ls_key1_width(&b);
            actions[i] = tui_rect_make(x, y, w, 1);
            x += ls_key1_draw(sf, area, x, y, &b, false) + 1;
        }
        if (invalid)
            tui_put_str(sf, area, x + 1, y, ls_tr("INVALID RANGE"),
                        TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK));
        if (area.h >= 2)
            tui_put_str(sf, area, area.x + 1, y + 1,
                        ls_tr(LS_HINT("type digits and . / ENTER tunes / ESC cancels", "")),
                        TUI_ATTR(LS_DIM_FG, TUI_BLACK));
        (void)blink; (void)BADGE; (void)KEY;
        return;
    }

    if (ls_tui_is_square()) {
        /* Telephone order, the three actions beside it; the glass above is
           where the figures land. */
        const int gw = area.w * 2 / 3, kh = area.h / 4;
        for (int i = 0; i < 12; ++i) {
            const int x0 = area.x + gw * (i % 3) / 3, x1 = area.x + gw * (i % 3 + 1) / 3;
            keys[i] = tui_rect_make(x0, area.y + i / 3 * kh, x1 - x0 - 1, kh);
            ls_freq_key_draw(sf, keys[i], KEY[i], 0, TUI_CYAN, false);
        }
        for (int i = 0; i < 3; ++i) {
            actions[i] = tui_rect_make(area.x + gw, area.y + i * kh, area.w - gw, i == 2 ? kh * 2 : kh);
            ls_freq_key_draw(sf, actions[i], ACT[i], 0, i == 2 ? TUI_GREEN : i == 1 ? TUI_MAGENTA : TUI_CYAN, i == 2);
        }
        return;
    }
    tui_put_str(sf, area, area.x + 2, area.y, ls_tr("FREQUENCY / MHz"), edge);
    char edit[20];
    snprintf(edit, sizeof(edit), "%s%s", entry, ((blink / 8) & 1) ? "|" : "_");
    tui_put_str(sf, area, area.x + 2, area.y + 1, ls_tr("MHz"), edge);
    tui_put_str(sf, area, area.x + 6, area.y + 1, edit,
                TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK));
    if (invalid && area.w >= 32)
        tui_put_str(sf, area, area.x + area.w - 15, area.y + 1, ls_tr("INVALID RANGE"),
                    TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK));

    const int top = area.y + 2;
    const int avail = area.y + area.h - top;
    if (avail < 4 || area.w < 18) return;

    /* A key is only a key if the figure on it is the size of a fingertip,
       and the figure wants five rows. Portrait has the height for four rows
       of three; landscape has none and all the width in the world, so the
       same twelve go two deep and six across with the actions beside them. */
    const bool flat = ls_tui_is_wide() && area.w >= 72;
    const int rows = flat ? 2 : 4;
    const int cols = flat ? 6 : 3;
    /* Row-major slot for each key, so '.' and '0' keep a sane order. */
    static const int FLAT_SLOT[12] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 10, 9, 11 };
    const int act_w = flat ? area.w / 4 : 0;
    const int grid_w = area.w - act_w;
    const int key_h = flat ? avail / rows
                           : (avail - (avail / 5 < 3 ? 3 : avail / 5)) / rows;
    const int pad_h = key_h * rows;
    if (key_h < 1) return;

    for (int i = 0; i < 12; ++i) {
        const int slot = flat ? FLAT_SLOT[i] : i;
        const int row = slot / cols, col = slot % cols;
        const int x0 = area.x + grid_w * col / cols;
        const int x1 = area.x + grid_w * (col + 1) / cols;
        keys[i] = tui_rect_make(x0, top + row * key_h, x1 - x0 - 1, key_h);
        ls_freq_key_draw(sf, keys[i], KEY[i], BADGE[i], TUI_CYAN, false);
    }

    if (flat) {
        const int ax = area.x + grid_w;
        const int half = act_w / 2;
        actions[0] = tui_rect_make(ax, top, half - 1, key_h);
        actions[1] = tui_rect_make(ax + half, top, act_w - half - 1, key_h);
        actions[2] = tui_rect_make(ax, top + key_h, act_w - 1, pad_h - key_h);
        for (int i = 0; i < 3; ++i)
            ls_freq_key_draw(sf, actions[i], ACT[i], 0, i == 2 ? TUI_GREEN : TUI_CYAN, i == 2);
        return;
    }
    const int act_y = top + pad_h;
    const int act_h = area.y + area.h - act_y;
    if (act_h < 1) return;
    for (int i = 0; i < 3; ++i) {
        const int x0 = area.x + area.w * i / 3;
        const int x1 = area.x + area.w * (i + 1) / 3;
        actions[i] = tui_rect_make(x0, act_y, x1 - x0 - 1, act_h);
        ls_freq_key_draw(sf, actions[i], ACT[i], 0, i == 2 ? TUI_GREEN : TUI_CYAN, i == 2);
    }
}

char ls_freq_pad_hit(const tui_rect keys[12], const tui_rect actions[3],
                     int col, int row)
{
    static const char KEY[12] = { '1','2','3','4','5','6','7','8','9','.','0','d' };
    static const char ACT[3] = { 'c', 'x', 't' };
    for (int i = 0; i < 12; ++i)
        if (keys[i].h > 0 && tui_rect_contains(keys[i], col, row)) return KEY[i];
    for (int i = 0; i < 3; ++i)
        if (actions[i].h > 0 && tui_rect_contains(actions[i], col, row)) return ACT[i];
    return 0;
}

void ls_freq_entry_add(char *entry, size_t cap, char c)
{
    size_t n = strlen(entry);
    if (n + 1 >= cap) return;
    if (c >= '0' && c <= '9' && strchr(entry, '.') &&
        strlen(strchr(entry, '.') + 1) >= 6) return;
    if (c == '.') {
        if (strchr(entry, '.')) return;
        if (!n) entry[n++] = '0';
        if (n + 1 >= cap) return;
    }
    entry[n] = c;
    entry[n + 1] = '\0';
}

void ls_freq_entry_delete(char *entry)
{
    size_t n = strlen(entry);
    if (n) entry[n - 1] = '\0';
}

/* Parse MHz as integer Hz, with at most six fractional places. */
bool ls_freq_entry_hz(const char *entry, uint32_t *out)
{
    return ls_freq_entry_hz_min(entry, 24000000u, out);
}

bool ls_freq_entry_hz_min(const char *entry, uint32_t min_hz, uint32_t *out)
{
    uint64_t whole = 0, frac = 0;
    bool dot = false, digit = false;
    unsigned places = 0;
    for (const char *p = entry; *p; ++p) {
        if (*p == '.') { if (dot) return false; dot = true; continue; }
        if (*p < '0' || *p > '9') return false;
        digit = true;
        if (!dot) {
            whole = whole * 10 + (unsigned)(*p - '0');
            if (whole > 1766) return false;
        } else {
            if (++places > 6) return false;
            frac = frac * 10 + (unsigned)(*p - '0');
        }
    }
    if (!digit) return false;
    while (places++ < 6) { frac *= 10; }
    const uint64_t hz = whole * 1000000u + frac;
    if (hz < min_hz || hz > 1766000000u) return false;
    *out = (uint32_t)hz;
    return true;
}

/* Shared receiver LCD; state belongs to the calling screen. */
uint32_t ls_radio_glass_tick(ls_radio_glass_t *g, uint32_t hz)
{
    if (hz != g->dial_target) {
        g->dial_target = hz;
        g->dial_frames = 10;
        if (g->dial_hz == 0) g->dial_hz = hz;
    }
    if (g->dial_frames > 0) {
        g->dial_frames--;
        const int64_t gap = (int64_t)g->dial_target - (int64_t)g->dial_hz;
        g->dial_hz = (uint32_t)((int64_t)g->dial_hz + gap / 3);
        if (g->dial_frames == 0) g->dial_hz = g->dial_target;
    } else {
        g->dial_hz = g->dial_target;
    }
    return g->dial_hz ? g->dial_hz : hz;
}

#define LCD_FIG_W 4
#define LCD_FIG_H LS_RADIO_FIG_H
static const char *const LCD_FIG[11][LCD_FIG_H] = {
    {"XXXX","X..X","X..X","X..X","XXXX"},   /* 0 */
    {"..XX","..XX","..XX","..XX","..XX"},   /* 1 */
    {"XXXX","...X","XXXX","X...","XXXX"},   /* 2 */
    {"XXXX","...X","XXXX","...X","XXXX"},   /* 3 */
    {"X..X","X..X","XXXX","...X","...X"},   /* 4 */
    {"XXXX","X...","XXXX","...X","XXXX"},   /* 5 */
    {"XXXX","X...","XXXX","X..X","XXXX"},   /* 6 */
    {"XXXX","...X","...X","...X","...X"},   /* 7 */
    {"XXXX","X..X","XXXX","X..X","XXXX"},   /* 8 */
    {"XXXX","X..X","XXXX","...X","XXXX"},   /* 9 */
    {"....","....","XXXX","....","...."},   /* - */
};

static int lcd_fig(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    return c == '-' ? 10 : -1;
}

static int lcd_char_w(char c, int xs)
{
    if (c == '.') return 2 * xs;
    return lcd_fig(c) >= 0 ? LCD_FIG_W * xs : 0;
}

/* The field a string of figures needs, one blank column between them. */
static int lcd_text_w(const char *s, int xs)
{
    int w = 0;
    for (const char *p = s; *p; ++p) {
        const int cw = lcd_char_w(*p, xs);
        if (cw) w += cw + 1;
    }
    return w > 0 ? w - 1 : 0;
}

static void lcd_char(tui_surface *sf, tui_rect box, int x, int y, char c,
                     int xs, uint8_t attr, char ink)
{
    if (c == '.') {
        for (int i = 0; i < 2 * xs; ++i)
            tui_put_char(sf, box, x + i, y + LCD_FIG_H - 1, ink, attr);
        return;
    }
    const int f = lcd_fig(c);
    if (f < 0) return;
    for (int r = 0; r < LCD_FIG_H; ++r)
        for (int c2 = 0; c2 < LCD_FIG_W; ++c2)
            if (LCD_FIG[f][r][c2] == 'X')
                for (int k = 0; k < xs; ++k)
                    tui_put_char(sf, box, x + c2 * xs + k, y + r, ink, attr);
}

/* `now` is what the dial is showing and `settled` where it is going, so a
   digit still moving is drawn in the moving colour and the retune is visible
   as the thing it is. `pad` is the unlit remainder - every segment of the
   figures not yet typed, faintly, which is what an LCD looks like with half
   a frequency entered and is how you can see how many are left. */
#define LCD_PAD "8888.8888"

/* The desk form: a VFD. Every figure is segments, lit over the ghost of an
   8, on black glass in any scheme; the cells and the widths are the LCD's. */
static void lcd_number_vfd(tui_surface *sf, tui_rect box, int x, int y,
                           const char *now, const char *settled, int xs, const char *pad)
{
    uint8_t lit, ghost;
    ls_dui_vfd_inks(LS_DUI_VFD_CYAN, &lit, &ghost);
    const uint8_t moving = TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK);
    const char *field = pad && (int)strlen(pad) > (int)strlen(now) ? pad : now;
    const tui_rect glass = tui_rect_intersect(box, tui_rect_make(x - 1, y, lcd_text_w(field, xs) + 2, LCD_FIG_H));
    tui_fill(sf, glass, ' ', TUI_ATTR(TUI_WHITE, TUI_BLACK));
    ls_ink_mark(glass, LS_INK_K_VFD);
    int cx = x, n = 0;
    const int settled_n = settled ? (int)strlen(settled) : 0;
    for (const char *p = now; *p; ++p) {
        const int cw = lcd_char_w(*p, xs);
        if (!cw) continue;
        const bool diff = n < settled_n && settled[n] != *p;
        if (*p == '.') ls_box_put(sf, box, cx + xs - 1, y + LCD_FIG_H - 1, LS_SHAPE_DOT, diff ? moving : lit);
        else ls_dui_seg(sf, box, cx, y, cw, LCD_FIG_H, *p, diff ? moving : lit, ghost);
        cx += cw + 1;
        n++;
    }
    if (!pad) return;
    const int pad_n = (int)strlen(pad);
    for (int i = n; i < pad_n; ++i) {
        const int cw = lcd_char_w(pad[i], xs);
        if (!cw) continue;
        if (pad[i] != '.') ls_dui_seg(sf, box, cx, y, cw, LCD_FIG_H, '8', ghost, 0);
        cx += cw + 1;
    }
}

static void lcd_number(tui_surface *sf, tui_rect box, int x, int y,
                       const char *now, const char *settled, int xs,
                       uint8_t lit, uint8_t moving, const char *pad)
{
    if (ls_dui_desk()) { lcd_number_vfd(sf, box, x, y, now, settled, xs, pad); return; }
    const uint8_t ghost = TUI_ATTR(TUI_BLACK | TUI_BRIGHT, TUI_BLACK);
    int cx = x, n = 0;
    const int settled_n = settled ? (int)strlen(settled) : 0;
    for (const char *p = now; *p; ++p) {
        const int cw = lcd_char_w(*p, xs);
        if (!cw) continue;
        const bool diff = n < settled_n && settled[n] != *p;
        lcd_char(sf, box, cx, y, *p, xs, diff ? moving : lit, LS_TUI_SHADE_FULL);
        cx += cw + 1;
        n++;
    }
    if (!pad) return;
    /* Six decimals can type past the ghost: stop at its end, never read beyond. */
    const int pad_n = (int)strlen(pad);
    for (int i = n; i < pad_n; ++i) {
        const int cw = lcd_char_w(pad[i], xs);
        if (!cw) continue;
        lcd_char(sf, box, cx, y, pad[i], xs, ghost, LS_TUI_SHADE_25);
        cx += cw + 1;
    }
}

/* FM's figures for any string of digits: another receiver's glass (DMR's
   talkgroup) reads in the same block figures as the dial. */
int ls_radio_glass_number_w(const char *s, int xs) { return lcd_text_w(s, xs); }
void ls_radio_glass_number(tui_surface *sf, tui_rect box, int x, int y,
                           const char *s, int xs, uint8_t lit, const char *pad)
{
    lcd_number(sf, box, x, y, s, NULL, xs, lit, lit, pad);
}

/* An annunciator: a lit field with a word on it, exactly as dense as the
   buttons on the bar above, because it is the same vocabulary. */
int ls_radio_glass_chip(tui_surface *sf, tui_rect box, int x, int y,
                    const char *text, bool on, uint8_t hue)
{
    const int n = (int)strlen(text);
    tui_rect chip = tui_rect_make(x, y, n + 2, 1);
    ls_fill_dither(sf, chip, on ? LS_DITHER_HEAVY : LS_DITHER_LIGHT,
                   on ? hue : (TUI_BLACK | TUI_BRIGHT));
    tui_put_str(sf, box, x + 1, y, text,
                TUI_ATTR(on ? (TUI_WHITE | TUI_BRIGHT) : LS_DIM_FG, TUI_BLACK));
    return x + n + 3;
}

/* THE ACTIVITY TRACE.

   The reference radio prints a little band picture inside its glass. This is
   the honest version of it: not a second spectrum - that is what the SPECTRUM
   page is for, and this page asks the receiver for nothing extra - but the
   last hundred frames of the same quieting measurement the meter and the
   squelch already read, scrolling right to left. */
#define GLASS_TRACE_N LS_RADIO_TRACE_N

void ls_radio_glass_sample(ls_radio_glass_t *g, float signal)
{
    if (!(signal >= 0.0f)) signal = 0.0f;
    if (signal > 1.0f) signal = 1.0f;
    g->trace[g->trace_head] = (uint8_t)(signal * 255.0f);
    g->trace_head = (g->trace_head + 1) % LS_RADIO_TRACE_N;
    if (g->trace_n < LS_RADIO_TRACE_N) g->trace_n++;
}

/* LINES, NOT SLABS.

   Filling these cells solid turned the history into one coloured rectangle:
   a hundred readings all touching each other read as a block, not as a hundred
   readings. LS_TUI_TRACE is the house primitive for exactly this - a two pixel
   line standing in the middle of the cell, eighths of a cell tall - so each
   sample is its own lit filament with the cell's other eight pixels left
   black on either side. That is what a vacuum display's bargraph looks like,
   and it is the same ramp of colour it always was. */
void ls_radio_glass_trace(const ls_radio_glass_t *g, tui_surface *sf, tui_rect box,
                          int x0, int y, int w, int h, float threshold)
{
    if (w <= 0 || h <= 0) return;
    const int gate = (int)(threshold * 8 * h);
    for (int i = 0; i < w; ++i) {
        const int idx = g->trace_n - w + i;
        const int v = (idx >= 0 && idx < g->trace_n) ? g->trace[(g->trace_head - g->trace_n + idx + LS_RADIO_TRACE_N) % LS_RADIO_TRACE_N] : 0;
        const int q = v * h * 8 / 255;    /* eighths of a cell, up the column */
        for (int r = 0; r < h; ++r) {
            const int base = (h - 1 - r) * 8;
            const int fill = q - base;
            if (fill < 1) continue;
            const uint8_t hue = q < gate     ? TUI_CYAN
                              : base >= 6 * h ? (TUI_RED | TUI_BRIGHT)
                              : base >= 3 * h ? (TUI_YELLOW | TUI_BRIGHT)
                                              : (TUI_GREEN | TUI_BRIGHT);
            tui_put_char(sf, box, x0 + i, y + r,
                         LS_TUI_TRACE(fill > 8 ? 8 : fill),
                         TUI_ATTR(hue, TUI_BLACK));
        }
    }
}

/* The meter: one filament a segment, the unlit ones left standing in grey so
   the scale is readable with no signal on it at all. Peak hold and the
   squelch gate are the ones from the old panel and mean the same things. */
void ls_radio_glass_meter(ls_radio_glass_t *g, tui_surface *sf, tui_rect box,
                          int x0, int y, int w, int rows, float sig,
                          bool available, bool open, bool gate_row, float threshold,
                          const char *gate_label)
{
    /* Only this row band routes around the camera; the glass stays put. */
    tui_rect hole;
    if (ls_tui_cutout(&hole) && hole.y < y + rows + (gate_row ? 1 : 0) &&
        hole.y + hole.h > y) {
        if (hole.x > x0 && hole.x < x0 + w) w = hole.x - x0 - 1;
        else if (hole.x <= x0 && hole.x + hole.w > x0) {
            const int shift = hole.x + hole.w + 1 - x0;
            x0 += shift; w -= shift;
        }
    }
    const uint8_t lab = TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK);
    tui_put_str(sf, box, x0, y, ls_tr("SIG"), lab);
    const int bx = x0 + 4;
    const int bw = w - 10;
    if (bw < 6) return;
    if (!available) {
        tui_put_str(sf, box, bx, y, ls_tr("--"), LS_ATTR_DIM);
        return;
    }
    if (!(sig >= 0.0f)) sig = 0.0f;
    if (sig > 1.0f) sig = 1.0f;
    if (sig >= g->hold) g->hold = sig;
    else                   g->hold -= (g->hold - sig) * 0.06f;

    const int segs = bw / 2;
    if (segs < 2) return;
    const int lit  = (int)(sig * (float)segs + 0.5f);
    const int hold = (int)(g->hold * (float)segs);
    for (int s = 0; s < segs; ++s) {
        const bool on = s < lit;
        uint8_t hue = on ? (s >= segs * 3 / 4 ? (TUI_RED | TUI_BRIGHT)
                          : s >= segs / 2     ? (TUI_YELLOW | TUI_BRIGHT)
                                              : (TUI_GREEN | TUI_BRIGHT))
                         : (TUI_BLACK | TUI_BRIGHT);
        if (!on && s == hold && hold > lit) hue = TUI_WHITE | TUI_BRIGHT;
        ls_radio_filament(sf, box, bx + s * 2, y, rows, hue);
    }
    char pct[6];
    snprintf(pct, sizeof(pct), "%3d%%", (int)(sig * 100.0f + 0.5f));
    tui_put_str(sf, box, bx + segs * 2 + 1, y + rows / 2, pct,
                TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
    if (!gate_row) return;

    int gate = (int)(threshold * (float)segs);
    if (gate < 0) gate = 0;
    if (gate >= segs) gate = segs - 1;
    tui_put_str(sf, box, x0, y + rows, ls_tr(gate_label ? gate_label : "SQL"),
                TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK));
    tui_put_char(sf, box, bx + gate * 2, y + rows, '^',
                 TUI_ATTR(open ? (TUI_GREEN | TUI_BRIGHT) : (TUI_CYAN | TUI_BRIGHT),
                          TUI_BLACK));
}

int ls_radio_glass_frequency(ls_radio_glass_t *g, tui_surface *sf, tui_rect r,
                             int y, uint32_t hz, const char *entry,
                             uint32_t blink, bool wide)
{
    return ls_radio_glass_figures(g, sf, r, y, hz, entry, blink, wide, true);
}

int ls_radio_glass_figures(ls_radio_glass_t *g, tui_surface *sf, tui_rect r,
                           int y, uint32_t hz, const char *entry,
                           uint32_t blink, bool wide, bool gap)
{
    const int x0 = r.x + 2, iw = r.w - 4, last = r.y + r.h - 2;
    const uint8_t val = TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK);
    const uint8_t key = TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK);
    char now[24], end[24];
    const uint32_t shown = ls_radio_glass_tick(g, hz);
    snprintf(end, sizeof(end), "%u.%04u", (unsigned)(hz / 1000000u),
             (unsigned)((hz % 1000000u) / 100u));
    snprintf(now, sizeof(now), "%u.%04u", (unsigned)(shown / 1000000u),
             (unsigned)((shown % 1000000u) / 100u));

    /* A square glass is the figures' own width: the unit goes over them, and
       a gigahertz gives up its last place. */
    const bool square = ls_tui_is_square();
    const int unit = square ? 0 : 5;
    if (square && lcd_text_w(end, 1) > iw) end[strlen(end) - 1] = 0;
    if (square && lcd_text_w(now, 1) > iw) now[strlen(now) - 1] = 0;
    const char *figures = entry != NULL ? entry : now;
    const char *against = entry != NULL ? NULL : end;
    const char *pad = entry != NULL ? square ? "8888.888" : LCD_PAD : NULL;
    const char *field = pad ? pad : now;

    /* Landscape keeps a column for the readouts; portrait gives the whole
       width to the figures and puts the readouts under them. */
    const int fig_w = wide ? (iw * 2) / 3 : iw;
    int xs = 2;
    while (xs > 1 && lcd_text_w(field, xs) + unit > fig_w) xs--;
    const bool big = last - y + 1 >= LCD_FIG_H + (gap ? 1 : 0) &&
                     lcd_text_w(field, 1) + unit <= fig_w;

    if (big) {
        const int w = lcd_text_w(field, xs);
        const int fx = wide ? x0 : x0 + (fig_w - w - (unit ? 4 : 0)) / 2;
        if (square && gap) tui_put_str(sf, r, x0 + iw - 3, y, ls_tr("MHz"), key);
        if (gap) y++;
        lcd_number(sf, r, fx, y, figures, against, xs, val,
                   TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK), pad);
        /* The caret sits under the next figure, blinking, so a half-typed
           frequency says where the next press lands. */
        if (entry != NULL && ((blink / 8) & 1)) {
            const int cx = fx + lcd_text_w(entry, xs) +
                           (entry[0] ? 1 : 0);
            if (cx + LCD_FIG_W * xs <= fx + w)
                for (int i = 0; i < LCD_FIG_W * xs; ++i)
                    tui_put_char(sf, r, cx + i, y + LCD_FIG_H - 1,
                                 LS_TUI_SHADE_75, key);
        }
        if (unit) tui_put_str(sf, r, fx + w + 2, y + LCD_FIG_H - 2, ls_tr("MHz"), key);
        y += LCD_FIG_H;
    } else if (entry != NULL) {
        /* Too few rows for the figures - a split landscape pane - but the
           glass still has to be where the typing shows up, or the entry is
           only in the echo beside the keys. */
        char line[24];
        snprintf(line, sizeof(line), "%s%s", entry,
                 ((blink / 8) & 1) ? "|" : "_");
        tui_put_str(sf, r, x0, y, ls_tr("ENT"), key);
        tui_put_str(sf, r, x0 + 4, y, line, val);
        y++;
    } else {
        /* The compact readout advances exactly as FM's old draw_dial did. */
        const uint32_t compact = ls_radio_glass_tick(g, hz);
        char line[24], settled[24];
        snprintf(line, sizeof(line), "%u.%04u MHz", (unsigned)(compact / 1000000u),
                 (unsigned)((compact % 1000000u) / 100u));
        snprintf(settled, sizeof(settled), "%u.%04u MHz", (unsigned)(hz / 1000000u),
                 (unsigned)((hz % 1000000u) / 100u));
        const int fx = wide ? x0 : r.x + (r.w - (int)strlen(line)) / 2;
        for (int i = 0; line[i]; ++i)
            tui_put_char(sf, r, fx + i, y, line[i],
                         settled[i] && settled[i] != line[i] ?
                         TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK) : val);
        y++;
    }

    return y;
}

/* Where the wipe's column is this frame, or -1 when there is none: twelve
   frames across the rect after a change of `mode`, none on the first. */
static int glass_wipe_column(ls_radio_glass_t *g, tui_rect r, int mode)
{
    if (!g->mode_known || g->mode != mode) {
        if (g->mode_known) g->wipe_frames = 12;
        g->mode = mode;
        g->mode_known = true;
    }
    if (g->wipe_frames <= 0) return -1;
    const int col = (12 - g->wipe_frames) * (r.w - 2) / 12;
    g->wipe_frames--;
    return col;
}

void ls_radio_glass_wipe(ls_radio_glass_t *g, tui_surface *sf, tui_rect r,
                         int first_y, int y, int mode)
{
    const int last = r.y + r.h - 2;
    const bool square = ls_tui_is_square();
    const uint8_t key = TUI_ATTR((square ? TUI_RED : TUI_CYAN) | TUI_BRIGHT, TUI_BLACK);
    const int col = glass_wipe_column(g, r, mode);
    if (col < 0) return;
    const int x = r.x + 1 + col;
    for (int i = first_y; i < y && i <= last; ++i) {
        /* On a square face the figures fill the glass, and a column over them
           reads as a fault in the panel: there it passes behind, in red. */
        if (square && sf && sf->back && x >= 0 && x < sf->w && i >= 0 && i < sf->h) {
            const tui_cell *c = &sf->back[i * sf->w + x];
            if (c->ch != ' ' || (c->attr >> 4) != TUI_BLACK) continue;
        }
        tui_put_char(sf, r, x, i, LS_TUI_SHADE_50, key);
    }
}

/* The same sweep over a page of text, passing behind it: only background is
   shaded - a cell that is blank and has blank cells either side - so neither
   a word nor the space between two words is cut while the column crosses
   them. FM wipes one figure line; a page wipes everything it shows. */
static bool glass_blank(const tui_surface *sf, int x, int y)
{
    return x < 0 || x >= sf->w || sf->back[y * sf->w + x].ch == ' ';
}
void ls_radio_glass_wipe_behind(ls_radio_glass_t *g, tui_surface *sf, tui_rect r,
                                int first_y, int y, int mode)
{
    const int last = r.y + r.h - 2;
    const uint8_t key = TUI_ATTR((ls_tui_is_square() ? TUI_RED : TUI_CYAN) | TUI_BRIGHT, TUI_BLACK);
    const int col = glass_wipe_column(g, r, mode);
    if (col < 0 || !sf || !sf->back) return;
    const int x = r.x + 1 + col;
    if (x < 0 || x >= sf->w) return;
    for (int i = first_y; i < y && i <= last; ++i) {
        if (i < 0 || i >= sf->h) continue;
        if (!glass_blank(sf, x, i) || !glass_blank(sf, x - 1, i) ||
            !glass_blank(sf, x + 1, i)) continue;
        tui_put_char(sf, r, x, i, LS_TUI_SHADE_50, key);
    }
}

void ls_radio_glass_bezel(tui_surface *sf, tui_rect r, const char *title)
{
    title = ls_tr(title);
    char cap[32];
    snprintf(cap, sizeof(cap), " %s ", title ? title : "");
    if (ls_dui_desk()) { ls_radio_bezel(sf, r, title); return; }
    ls_radio_bezel(sf, r, NULL);
    if (title && r.w > (int)strlen(title) + 8)
        tui_put_str(sf, r, r.x + 3, r.y, cap,
                    TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK));
}

void ls_radio_glass_rail(tui_surface *sf, tui_rect r, int x0, int y, int iw,
                         const ls_radio_chip_t *left, int left_n,
                         const ls_radio_chip_t *right, int right_n)
{
    int x = x0;
    for (int i = 0; i < left_n; ++i) {
        if (!left[i].text) continue;
        const char *t = ls_tr(left[i].text);
        if (i && x + (int)strlen(t) + 3 >= x0 + iw) break;
        x = ls_radio_glass_chip(sf, r, x, y, t, left[i].on, left[i].hue);
    }
    int width = 0;
    for (int i = 0; i < right_n; ++i) width += (int)strlen(ls_tr(right[i].text)) + 3;
    int rx = x0 + iw - width + 1;
    if (rx <= x + 1) return;
    for (int i = 0; i < right_n; ++i)
        rx = ls_radio_glass_chip(sf, r, rx, y, ls_tr(right[i].text), right[i].on, right[i].hue);
}

/* One layout supplies both the unchanged paint and its touch rectangles. */
static void vfo_card_geometry(tui_rect b, ls_radio_card_t *c, char edit[20])
{
    const int right = b.x + b.w - 2;
    const int inner_y = b.y + 2, inner_h = b.h - 3, key_w = 6;
    snprintf(edit, 20, "[%s]", c->value);
    c->up = tui_rect_make(right - key_w + 1, inner_y, key_w, inner_h);
    c->down = tui_rect_make(b.x + 1, inner_y, key_w, inner_h);
    /* the value at the right, or one past a long label */
    const int lw = c->label ? (int)strlen(c->label) : 0;
    int value_w = (int)strlen(edit);
    const int vx = lw + 3 > b.w - 2 - value_w ? lw + 3 : b.w - 2 - value_w;
    if (value_w > b.w - vx) value_w = b.w - vx;
    c->value_rect = tui_rect_make(b.x + vx, b.y + 1, value_w, 1);
    const int bar_x = c->down.x + key_w + 1, bar_w = c->up.x - 1 - bar_x;
    c->bar = bar_w / 2 >= 2 ? tui_rect_make(bar_x, inner_y, bar_w, inner_h)
                           : tui_rect_make(0, -1, 0, 0);
}

/* +/- always win; both the displayed value and bar open exact entry. */
int ls_radio_vfo_card_hit(tui_rect down, tui_rect up, tui_rect value,
                         tui_rect bar, int col, int row)
{
    if (tui_rect_contains(down, col, row)) return LS_RADIO_PART_DOWN;
    if (tui_rect_contains(up, col, row)) return LS_RADIO_PART_UP;
    if (tui_rect_contains(bar, col, row)) return LS_RADIO_PART_BAR;
    if (tui_rect_contains(value, col, row)) return LS_RADIO_PART_VALUE;
    return -1;
}

/* A tap on the bar is a slider: the segment pressed and everything left of it
   lit. Segments are drawn every second column from bar.x (see the draw). */
float ls_radio_vfo_card_bar_frac(tui_rect bar, int col)
{
    /* The desk slider is one row of cells, every one of them a position. */
    if (ls_tui_compact() && bar.h == 1) {
        if (bar.w < 2) return 0.0f;
        float f = (float)(col - bar.x) / (float)(bar.w - 1);
        return f < 0.0f ? 0.0f : f > 1.0f ? 1.0f : f;
    }
    const int segs = bar.w / 2;
    if (segs < 1) return 0.0f;
    int s = (col - bar.x) / 2;
    if (s < 0) s = 0;
    if (s >= segs) s = segs - 1;
    return (float)(s + 1) / (float)segs;
}

/* FM/P25 VFO cards share the same title, travel and filled +/- keys. */
void ls_radio_vfo_card_draw(tui_surface *sf, tui_rect b, ls_radio_card_t *c)
{
    c->down = c->up = c->value_rect = c->bar = tui_rect_make(0, -1, 0, 0);
    c->label = ls_tr(c->label);
    const uint8_t h = c->live ? c->hue : (TUI_BLACK | TUI_BRIGHT);
    const uint8_t edge = TUI_ATTR(h, TUI_BLACK);
    const uint8_t face = TUI_ATTR(c->live ? (h | TUI_BRIGHT) : LS_DIM_FG, TUI_BLACK);
    if (ls_tui_compact()) {
        /* The desk form: one row, the same four targets. */
        ls_slider1_draw(sf, tui_rect_make(b.x, b.y + (b.h - 1) / 2, b.w, 1), c->label,
                        c->value, c->frac, c->hue, c->live, &c->down, &c->up,
                        &c->value_rect, &c->bar);
        if (!c->settable) c->bar = tui_rect_make(0, -1, 0, 0);
        return;
    }
    if (b.w < 24 || b.h < 5) return;

    /* The card's own outline, then the field inside it. */
    for (int x = 0; x < b.w; ++x) {
        tui_put_char(sf, b, b.x + x, b.y, '=', edge);
        tui_put_char(sf, b, b.x + x, b.y + b.h - 1, '=', edge);
    }
    for (int y = 1; y < b.h - 1; ++y) {
        tui_put_char(sf, b, b.x, b.y + y, '|', edge);
        tui_put_char(sf, b, b.x + b.w - 1, b.y + y, '|', edge);
    }

    const int label_y = b.y + 1;
    const int inner_y = label_y + 1;
    const int inner_h = b.h - 3;
    const int right = b.x + b.w - 2;

    char edit[20];
    vfo_card_geometry(b, c, edit);
    tui_put_str(sf, b, b.x + 2, label_y, c->label, face);
    tui_put_str(sf, b, c->value_rect.x, c->value_rect.y, edit,
                c->live ? TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK) : LS_ATTR_DIM);
    if (ls_tui_keyboard_mode() && b.w >= 30 && c->key_up) {
        char badge[6] = { '[', c->key_down, '/', c->key_up, ']', 0 };
        tui_put_str(sf, b, b.x + 3 + (int)strlen(c->label), label_y, badge, edge);
    }
    /* Filaments retain HEAD geometry; the whole bar is an entry target. */
    const int bar_x = c->bar.x;
    const int bar_w = c->bar.w;
    const int segs = bar_w / 2;
    if (segs >= 2) {
        float frac = c->frac;
        if (frac < 0.0f) frac = 0.0f;
        if (frac > 1.0f) frac = 1.0f;
        const int lit = (int)(frac * (float)segs + 0.5f);
        for (int s = 0; s < segs; ++s)
            ls_radio_filament(sf, b, bar_x + s * 2, inner_y, inner_h,
                    c->live && s < lit ? (h | TUI_BRIGHT) : (TUI_BLACK | TUI_BRIGHT));
    }

    if (!c->live) c->bar = tui_rect_make(0, -1, 0, 0);

    /* The keys: a lit field, a rule top and bottom, and the sign in the
       middle. No '+' corners, so the only plus on the card is the one a
       thumb is meant to press. */
    for (int k = 0; k < 2; ++k) {
        const tui_rect key = k ? c->up : c->down;
        const bool flash = c->live && (k ? c->flash_up : c->flash_down);
        ls_fill_dither(sf, key, flash ? LS_DITHER_HEAVY : c->live ? LS_DITHER_MEDIUM : LS_DITHER_LIGHT,
                       flash ? (TUI_WHITE | TUI_BRIGHT) : c->live ? h : (TUI_BLACK | TUI_BRIGHT));
        if (!flash && key_outline(sf, key, edge)) { /* a square face: no fill */ }
        else for (int x = 0; x < key.w; ++x) {
            tui_put_char(sf, b, key.x + x, key.y, '=', edge);
            tui_put_char(sf, b, key.x + x, key.y + key.h - 1, '=', edge);
        }
        const char sign[2] = { k ? '+' : '-', 0 };
        tui_put_str(sf, b, key.x + (key.w - 1) / 2, key.y + (key.h - 1) / 2,
                    sign, TUI_ATTR(flash ? TUI_BLACK : c->live ? (TUI_WHITE | TUI_BRIGHT) : LS_DIM_FG,
                                   flash ? (TUI_WHITE | TUI_BRIGHT) : TUI_BLACK));
    }
    LS_LEVEL_NOTE(c->label, c->down, c->up, c->bar, false);
}

/* ------------------------------------------------------------------ levels */

enum { LV_WIDE = 80, LV_KEY = 6 };

int ls_levels_rows(int w)
{
    return ls_tui_compact() ? 1 : w < LV_WIDE ? 8 : ls_tui_real_keys() ? 2 : 5;
}

bool ls_levels_pick(ls_levels_t *s, int col, int row)
{
    for (int i = 0; i < LS_LEVELS_MAX; i++)
        if (i != s->sel && s->name[i].w > 0 && tui_rect_contains(s->name[i], col, row)) {
            s->sel = (int8_t)i;
            return true;
        }
    return false;
}

/* A name, its value, and with the room for it how far up it is. */
static void level_name(tui_surface *sf, tui_rect r, const ls_radio_card_t *c, bool lit, bool plain)
{
    const uint8_t h = c->live ? c->hue : TUI_BLACK | TUI_BRIGHT;
    const uint8_t word = c->live ? TUI_ATTR(lit ? TUI_BLACK : h | TUI_BRIGHT, lit ? h | TUI_BRIGHT : TUI_BLACK) : LS_ATTR_DIM;
    const uint8_t value = c->live ? TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK) : LS_ATTR_DIM;
    const char *label = ls_tr(c->label);
    int y = r.y;
    if (!plain) {
        ls_fill_dither(sf, r, lit ? LS_DITHER_MEDIUM : LS_DITHER_LIGHT, h);
        for (int x = 0; x < r.w; x++) {
            tui_put_char(sf, r, r.x + x, r.y, '=', TUI_ATTR(h, TUI_BLACK));
            tui_put_char(sf, r, r.x + x, r.y + r.h - 1, '=', TUI_ATTR(h, TUI_BLACK));
        }
        y += r.h > 3 ? 1 : 0;
    }
    char t[16];
    snprintf(t, sizeof(t), plain && !lit ? "%s" : " %s ", label);
    const int lx = plain ? r.x : r.x + (r.w - (int)strlen(t)) / 2;
    tui_put_str(sf, r, lx, y, t, word);
    snprintf(t, sizeof(t), plain && !lit ? "%s" : " %s ", c->value);
    tui_put_str(sf, r, plain ? r.x : r.x + (r.w - (int)strlen(t)) / 2, y + 1, t, value);
    if (!plain && r.h >= 5) ls_meter_ascii(sf, r, r.x + 1, y + 2, r.w - 2, c->frac, h);
}

void ls_levels_draw(ls_levels_t *s, tui_surface *sf, tui_rect a, ls_radio_card_t *c, int n)
{
    if (n > LS_LEVELS_MAX) n = LS_LEVELS_MAX;
    memset(s->name, 0, sizeof(s->name));
    for (int i = 0; i < n; i++) {
        c[i].down = c[i].up = c[i].value_rect = c[i].bar = tui_rect_make(0, -1, 0, 0);
        /* Only a setting change takes the slider. Live status can change on its own. */
        if (s->was[i] != c[i].frac) {
            if (s->seen && c[i].live) s->sel = (int8_t)i;
            s->was[i] = c[i].frac;
        }
    }
    s->seen = true;
    if (n < 1) return;
    if (ls_tui_compact()) {                        /* the desk: one-row sliders side by side */
        for (int i = 0; i < n; i++) {
            const int x0 = a.w * i / n, x1 = a.w * (i + 1) / n;
            ls_radio_vfo_card_draw(sf, tui_rect_make(a.x + x0, a.y, x1 - x0 - 1, a.h), &c[i]);
        }
        return;
    }
    if (n == 1 && a.w < LV_WIDE && (a.h < 5 || ls_tui_is_wide())) {      /* one level beside other things */
        ls_level_t l = {0};
        ls_level_draw(&l, sf, a, c->label, c->value, c->frac, c->hue, c->live);
        c->down = l.down; c->up = l.up;
        if (c->settable) c->bar = l.bar;
        return;
    }
    int each, gap;
    if (a.w < LV_WIDE && ls_level_stack(a.h, n, 9, &each, &gap) == n) {   /* upright: a card each, a fingertip apart */
        const int y = a.y + (a.h - each * n - gap * (n - 1)) / 2;
        for (int i = 0; i < n; i++)
            ls_radio_vfo_card_draw(sf, tui_rect_make(a.x, y + i * (each + gap), a.w, each), &c[i]);
        return;
    }
    if (s->sel < 0 || s->sel >= n) s->sel = 0;
    for (int i = 0; !c[s->sel].live && i < n; i++)
        if (c[i].live) s->sel = (int8_t)i;

    const bool plain = ls_tui_real_keys(), two = a.w < LV_WIDE;
    /* the names stand as clear of the slider as two sliders of each other */
    int free = two ? ls_tui_rows_mm(LS_LEVEL_APART) : 0;
    if (two && free > a.h - 5) free = a.h > 5 ? a.h - 5 : 0;
    const int nh = two ? (a.h - free) / 2 : a.h, nw = two ? (a.w + 1) / n - 1 : plain ? 10 : 12;
    for (int i = 0; i < n; i++) {
        s->name[i] = tui_rect_make(a.x + i * (nw + 1), a.y, nw, nh);
        level_name(sf, s->name[i], &c[i], i == s->sel, plain);
    }
    ls_radio_card_t *k = &c[s->sel];
    k->value_rect = s->name[s->sel];
    /* Leave a full cell beside the names even at the tightest TFT inset. */
    const int start = n * (nw + 1) + (a.w >= n * (nw + 1) + 4 + 2 * LV_KEY + 40 ? 4 : 0);
    tui_rect r = two ? tui_rect_make(a.x, a.y + nh + free, a.w, a.h - nh - free)
                     : tui_rect_make(a.x + start, a.y, a.w - start, a.h);
    const uint8_t h = k->live ? k->hue : TUI_BLACK | TUI_BRIGHT;
    if (!plain) {
        k->down = tui_rect_make(r.x, r.y, LV_KEY, r.h);
        k->up = tui_rect_make(r.x + r.w - LV_KEY, r.y, LV_KEY, r.h);
        ls_freq_key_draw(sf, k->down, "-", 0, h, k->live && k->flash_down);
        ls_freq_key_draw(sf, k->up, "+", 0, h, k->live && k->flash_up);
        r.x += LV_KEY + 1;
        r.w -= 2 * LV_KEY + 2;
    }
    const int segs = r.w / 2, lit = (int)((k->frac < 0 ? 0 : k->frac > 1 ? 1 : k->frac) * (float)segs + 0.5f);
    for (int i = 0; i < segs; i++)
        ls_radio_filament(sf, r, r.x + 2 * i, r.y, r.h, k->live && i < lit ? h | TUI_BRIGHT : TUI_BLACK | TUI_BRIGHT);
    if (k->live && k->settable) k->bar = r;
    if (!k->live) k->down = k->up = tui_rect_make(0, -1, 0, 0);
    LS_LEVEL_NOTE(k->label, k->down, k->up, k->bar, false);
}

/* Scanner and VFO dispatch the same scan actions. Resume advances, as before. */
bool ls_radio_scan_key(int c)
{
    if (c == 'X') scan_engine_stop();
    else if (c == 'H') {
        if (scan_engine_manual_hold()) scan_engine_next();
        else scan_engine_hold(true);
    } else if (c == 'N') scan_engine_next();
    else if (c == 'K') scan_engine_skip();
    else return false;
    return true;
}

void ls_radio_tune_step_label(uint32_t hz, char *out, size_t n)
{
    /* HF steps go down to 10 Hz, where "0.01k" reads worse than the Hz. */
    if (hz < 1000u) { snprintf(out, n, "%uHz", (unsigned)hz); return; }
    snprintf(out, n, hz >= 1000000u ? "%gM" : "%gk",
             hz / (hz >= 1000000u ? 1000000.0 : 1000.0));
}

uint32_t ls_radio_tune_step_next(uint32_t hz)
{
    /* The seven receiver raster choices. */
    uint32_t next = hz == 5000 ? 6250 : hz == 6250 ? 10000 :
        hz == 10000 ? 12500 : hz == 12500 ? 25000 :
        hz == 25000 ? 100000 : hz == 100000 ? 1000000 : 5000;
    return next;
}

void ls_radio_tune_draw(ls_radio_tune_t *t, tui_surface *sf, tui_rect area)
{
    char step[24];
    ls_radio_tune_step_label(t->step(), step, sizeof(step));
    const char *cap[5] = {step, "<<", "<", ">", ">>"};
    const bool active = scan_engine_active();
    const bool held = active && (scan_engine_manual_hold() || scan_engine_audio_open());
    if (active) {
        cap[1] = "NEXT"; cap[2] = "SKIP";
        cap[3] = scan_engine_manual_hold() ? "RESUME" : "HOLD";
        cap[4] = "STOP";
    }
    if (ls_tui_compact()) {
        /* The desk form: one row, a word and five keys. */
        const int dir = scan_engine_seek_direction();
        char title[48];
        if (active)
            snprintf(title, sizeof(title), ls_tr("SCAN %s%lu.%04lu"), held ? ls_tr("HELD ") : "",
                     (unsigned long)(t->frequency() / 1000000),
                     (unsigned long)((t->frequency() % 1000000) / 100));
        else snprintf(title, sizeof(title), "%s", ls_tr("TUNE"));
        int x = area.x;
        tui_put_str(sf, area, x, area.y, title, TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK));
        x += (int)strlen(title) + 1;
        static const char SCAN_KEY[5] = { 0, 'N', 'K', 'H', 'X' };
        for (int i = 0; i < 5; ++i) {
            ls_btn_t b = { .label = i == 0 ? "STEP" : cap[i], .value = i == 0 ? step : NULL,
                           .key = active ? SCAN_KEY[i] : 0,
                           .on = active ? (i == 3 && held) : (i == 1 && dir < 0) || (i == 4 && dir > 0) };
            const int w = ls_key1_draw(sf, area, x, area.y, &b, false);
            t->keys[i] = tui_rect_make(x, area.y, w, 1);
            x += w + 1;
        }
        return;
    }
    if (ls_tui_is_square()) {
        /* Keys only, as tall as the bar: the glass has the frequency. */
        const int d = scan_engine_seek_direction();
        for (int i = 0; i < 5; ++i) {
            const int x0 = area.x + area.w * i / 5, x1 = area.x + area.w * (i + 1) / 5;
            t->keys[i] = tui_rect_make(x0, area.y, x1 - x0 - (i < 4), area.h);
            ls_freq_key_draw(sf, t->keys[i], cap[i], 0, i == 0 ? TUI_YELLOW : TUI_CYAN,
                             active ? (i == 3 && held) : (i == 1 && d < 0) || (i == 4 && d > 0));
        }
        if (area.h >= 5)
            tui_put_str(sf, t->keys[0], t->keys[0].x + 2, area.y + 1, ls_tr("STEP"),
                        TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK));
        return;
    }
    const bool portrait = !ls_tui_is_wide();
    if (active) {
        char title[64];
        snprintf(title, sizeof(title), ls_tr("SCAN  %s%lu.%04lu"), held ? ls_tr("HELD ") : "",
                 (unsigned long)(t->frequency() / 1000000),
                 (unsigned long)((t->frequency() % 1000000) / 100));
        if (portrait) tui_box(sf, area, title, TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK));
        else tui_put_str(sf, area, area.x + 1, area.y, title,
                         TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK));
    } else if (portrait) {
        char title[64];
        snprintf(title, sizeof(title), ls_tr(LS_KEYS("TUNE  STEP %s  / STEP ,/. SEEK", "TUNE  STEP %s")), step);
        tui_box(sf, area, title, TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK));
    } else {
        tui_put_str(sf, area, area.x + 1, area.y, ls_tr(LS_KEYS("TUNE  / STEP  ,/. SEEK  <|--+--|>", "TUNE  STEP  SEEK")),
                    TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK));
    }
    const int inset = portrait ? 1 : 0;
    const int width = area.w - 2 * inset;
    const int dir = scan_engine_seek_direction();
    for (int i = 0; i < 5; ++i) {
        int x0 = area.x + inset + width * i / 5;
        int x1 = area.x + inset + width * (i + 1) / 5;
        t->keys[i] = tui_rect_make(x0, area.y + 1, x1 - x0 - 1, portrait ? 5 : 3);
        ls_freq_key_draw(sf, t->keys[i], cap[i], 0,
                         i == 0 ? TUI_YELLOW : TUI_CYAN,
                         active ? (i == 3 && held) : (i == 1 && dir < 0) || (i == 4 && dir > 0));
        if (portrait && i == 0)
            tui_put_str(sf, t->keys[i], x0 + 2, area.y + 2, ls_tr("STEP"),
                        TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK));
    }
}

/* One TUNE card for receiver VFOs. Callbacks keep receiver policy local. */
static bool tune_action(ls_radio_tune_t *t, int i)
{
    if (scan_engine_active() && i > 0) {
        static const char key[5] = {0, 'N', 'K', 'H', 'X'};
        return ls_radio_scan_key(key[i]);
    }
    if (i == 0) t->cycle();
    else if (i == 1 || i == 4) t->seek(i == 1 ? -1 : 1);
    else return t->tune(i == 2 ? -1 : 1);
    return true;
}

int ls_radio_tune_hit(const ls_radio_tune_t *t, int col, int row)
{
    for (int i = 0; i < 5; ++i)
        if (tui_rect_contains(t->keys[i], col, row)) return i;
    return -1;
}

LS_COLD bool ls_radio_tune_touch(ls_radio_tune_t *t, int col, int row)
{
    int i = ls_radio_tune_hit(t, col, row);
    if (i < 0) return false;
    (void)tune_action(t, i);
    return true;
}

bool ls_radio_tune_key(ls_radio_tune_t *t, ls_tk_t k, char ch)
{
    if (k == LS_TK_CHAR && scan_engine_active()) {
        int c = ch >= 'a' && ch <= 'z' ? ch - 'a' + 'A' : ch;
        if (ls_radio_scan_key(c)) return true;
    }
    if (k == LS_TK_CHAR && (ch == ',' || ch == '.')) {
        t->seek(ch == ',' ? -1 : 1); return true;
    }
    if (k == LS_TK_CHAR && ch == '/') { t->cycle(); return true; }
    if (k == LS_TK_LEFT || k == LS_TK_RIGHT) {
        scan_engine_stop(); return t->tune(k == LS_TK_LEFT ? -1 : 1);
    }
    return false;
}
