/* FM's AIRBAND page in AM: the channel scanner.

   The band across the top, every channel that has talked standing on it with
   its name, and the bracket walking under it is the scan. Then who is
   talking: the frequency large, what the channel is, and its carrier over
   the last quarter minute. Under that every channel heard, newest first,
   each with its own ten minutes. A name is the one the person gave it
   (FREQS, mine.csv), else the airport's from the data pack for here, else
   the use the band plan gives that channel everywhere. Idle, the page offers
   the plans one tap each. */
#include "fm_air_view.h"
#include "../../ls_drag_scroll.h"
#include "../../ls_key_face.h"

#include <stdio.h>
#include <string.h>

#include "../../ls_braille.h"
#include "../../ls_calls.h"
#include "../../ls_fieldkit.h"
#include "../../ls_freqs.h"
#include "../../ls_keyboard.h"
#include "../../ls_motion.h"
#include "../../ls_radio_select.h"
#include "../../ls_tui_ui.h"
#include "apps/fm/fm_bcast.h"
#include "apps/fm/fm_state.h"
#include "scan_engine.h"
#include "ls_packs.h"
#include "esp_attr.h"
#include "ls_textpack.h"

static EXT_RAM_BSS_ATTR fm_air_status_t s_st;
static EXT_RAM_BSS_ATTR uint8_t s_lv[AIR_MAX_CH];
static int s_nlv;
static int s_sel;
static int s_order[AIR_HITS], s_norder;
static tui_rect s_buttons, s_list;
static int s_list_first;

/* What a channel is for, where the band plan gives it one use everywhere in
   the United States. */
static const char *use_of(uint32_t hz, int cb)
{
    if (cb) return cb == 9 ? "EMERGENCY" : cb == 19 ? "HIGHWAY" : cb == 38 ? "SIDEBAND" : "";
    switch (hz / 1000) {
    case 121500: return "GUARD"; case 122750: case 123450: return "AIR TO AIR"; case 123100: return "SEARCH, RESCUE";
    case 122700: case 122800: case 122725: case 122975: case 123000: case 123050: case 123075: return "UNICOM";
    case 122900: return "MULTICOM"; case 122200: return "FLIGHT SERVICE";
    default: return hz >= 121600000 && hz <= 121925000 ? "GROUND" : "";
    }
}

/* ---- names --------------------------------------------------------------- */

#define NAMES 96
typedef struct { uint32_t hz; bool mine; char name[LS_FREQ_NAME]; } air_name_t;
static EXT_RAM_BSS_ATTR air_name_t s_name[NAMES];
static EXT_RAM_BSS_ATTR ls_pack_sys_t s_field[10];
static int s_nname, s_nfield, s_next_field, s_named_for = -1;

static bool in_plan(const air_preset_t *p, uint32_t hz)
{
    const int ch = air_channel_find(p, hz);
    const int64_t off = ch < 0 ? 99999 : (int64_t)air_channel_hz(p, ch) - (int64_t)hz;
    return off > -3000 && off < 3000;
}
static void keep_name(uint32_t hz, bool mine, const char *name)
{
    int at = -1;
    for (int i = 0; i < s_nname; ++i) if (s_name[i].hz == hz) at = i;
    if (at >= 0 && s_name[at].mine && !mine) return;
    if (at < 0) { if (s_nname >= NAMES) return; at = s_nname++; }
    s_name[at].hz = hz; s_name[at].mine = mine;
    snprintf(s_name[at].name, sizeof(s_name[at].name), "%s", name);
}
static bool take_mine(const ls_freq_t *e, void *ctx)
{
    const air_preset_t *p = ctx;
    if (e->name[0] && in_plan(p, e->hz)) keep_name(e->hz, true, e->name);
    return s_nname < NAMES;
}
/* The person's own first, then one airport a frame off the card. */
static void names_step(const air_preset_t *p)
{
    if (s_named_for != s_st.preset) {
        s_named_for = s_st.preset;
        s_nname = s_next_field = 0;
        char path[96];
        snprintf(path, sizeof(path), "%s/mine.csv", ls_freqs_root());
        FILE *f = fopen(path, "r");
        if (f) { ls_freq_tally_t t; ls_freq_kind_t k; ls_freq_read(f, "", take_mine, (void *)p, &t, &k); fclose(f); }
        s_nfield = strcmp(p->band, "CB") ? ls_packs_nearest(LS_PK_AIR, 80, s_field, (int)(sizeof(s_field) / sizeof(s_field[0]))) : 0;
        return;
    }
    if (s_next_field >= s_nfield) return;
    static EXT_RAM_BSS_ATTR ls_pack_freq_t fr[24];
    const ls_pack_sys_t *a = &s_field[s_next_field++];
    const int n = ls_packs_freqs(a, fr, 24);
    static const char *const ROLE[][2] = { {"twr", "TOWER"}, {"gnd", "GROUND"}, {"atis", "ATIS"}, {"app", "APPROACH"}, {"dep", "DEPARTURE"},
        {"clr", "CLEARANCE"}, {"del", "CLEARANCE"}, {"ctr", "CENTER"}, {"wx", "WEATHER"}, {"awos", "WEATHER"}, {"ctaf", "CTAF"}, {"uni", "UNICOM"} };
    for (int i = 0; i < n; ++i) {
        if (!fr[i].hz || fr[i].hz > UINT32_MAX || !in_plan(p, (uint32_t)fr[i].hz)) continue;
        const char *role = fr[i].label;
        for (unsigned k = 0; k < sizeof(ROLE) / sizeof(ROLE[0]); ++k) if (!strcmp(fr[i].role, ROLE[k][0])) role = ROLE[k][1];
        char ident[12], name[LS_FREQ_NAME];
        if (!ls_pack_extra(a, "ident", ident, sizeof(ident))) snprintf(ident, sizeof(ident), "%.10s", a->id);
        snprintf(name, sizeof(name), "%s %.13s", ident, role);
        keep_name((uint32_t)fr[i].hz, false, name);
    }
}
static const char *name_at(uint32_t hz, bool *mine)
{
    if (mine) *mine = false;
    for (int i = 0; i < s_nname; ++i) {
        const int64_t off = (int64_t)s_name[i].hz - (int64_t)hz;
        if (off > -3000 && off < 3000) { if (mine) *mine = s_name[i].mine; return s_name[i].name; }
    }
    return NULL;
}
/* What to call a channel; "" when nobody has said. */
static const char *called(const air_preset_t *p, int ch, bool *mine)
{
    const uint32_t hz = air_channel_hz(p, ch);
    const char *n = name_at(hz, mine);
    static char num[2][12];
    static int turn;
    if (n) return n;
    const int cb = air_channel_number(p, ch);
    n = use_of(hz, cb);
    if (*n || !cb) return n;
    turn ^= 1;
    snprintf(num[turn], sizeof(num[turn]), "CH %d", cb);
    return num[turn];
}

static const ls_btn_t START[] = {
    { .label = "AIR 25k" }, { .label = "AIR 8.33k" }, { .label = "CB AM" },
    { .label = "CB USB" }, { .label = "CB LSB" },
};
static const int START_PRESET[] = {
    AIR_PRESET_AIR25, AIR_PRESET_AIR833, AIR_PRESET_CB_AM, AIR_PRESET_CB_USB, AIR_PRESET_CB_LSB,
};
#define N_START ((int)(sizeof(START) / sizeof(START[0])))

static void snap(void)
{
    fm_air_status(&s_st);
    s_nlv = fm_air_levels(s_lv, AIR_MAX_CH);
    /* Hits newest first. */
    s_norder = 0;
    for (int i = 0; i < s_st.nhits && i < AIR_HITS; ++i) {
        int j = s_norder++;
        while (j > 0 && s_st.hits[s_order[j - 1]].last_us < s_st.hits[i].last_us) {
            s_order[j] = s_order[j - 1];
            --j;
        }
        s_order[j] = i;
    }
    if (s_sel >= s_norder) s_sel = s_norder - 1;
    if (s_sel < 0) s_sel = 0;
}

const char *fm_air_tab(void)
{
    fm_air_status(&s_st);
    const air_preset_t *p = air_preset(s_st.preset);
    return p && !strcmp(p->band, "CB") ? "CB" : "AIRBAND";
}

static void fmt_hz(char *out, size_t n, uint32_t hz)
{
    snprintf(out, n, "%u.%04u", (unsigned)(hz / 1000000u), (unsigned)(hz % 1000000u / 100u));
}

static void fmt_age(char *out, size_t n, int64_t us)
{
    const long s = (long)(us / 1000000);
    if (s < 60) snprintf(out, n, "%lds", s < 0 ? 0 : s);
    else if (s < 3600) snprintf(out, n, "%ldm", s / 60);
    else snprintf(out, n, "%ldh", s / 3600);
}

static bool recent_hit(int ch)
{
    for (int i = 0; i < s_st.nhits; ++i)
        if (s_st.hits[i].channel == ch && s_st.now_us - s_st.hits[i].last_us < 120000000LL) return true;
    return false;
}

/* What a channel shows on the band: its last measurement, or for one that
   has talked, its peak fading over five minutes, so the strip keeps where
   the activity is between the moments it is on the air. */
static int shown_level(int ch)
{
    int v = ch < s_nlv ? s_lv[ch] : 0;
    for (int i = 0; i < s_st.nhits; ++i) {
        if (s_st.hits[i].channel != ch) continue;
        const int64_t age = s_st.now_us - s_st.hits[i].last_us;
        const int64_t fade = 300000000LL;
        if (age < fade) {
            const int mem = (int)((int64_t)s_st.hits[i].peak_db * (fade - age) / fade);
            if (mem > v) v = mem;
        }
    }
    return v;
}

/* The band, `rows` tall: two braille columns a cell, each the loudest of
   the channels it covers, 40 dB to the top. */
static void draw_band(tui_surface *sf, tui_rect a, int x, int y, int w, int rows,
                      const air_preset_t *p)
{
    const int cols = w * 2, n = s_nlv;
    if (n <= 0 || cols <= 0) return;
    const int dots = rows * 4;
    for (int cx = 0; cx < w; ++cx) {
        int h[2] = {0, 0};
        uint8_t hue = TUI_GREEN;
        for (int sub = 0; sub < 2; ++sub) {
            const int c0 = (cx * 2 + sub) * n / cols, c1 = ((cx * 2 + sub + 1) * n / cols) - 1;
            int pk = 0;
            for (int ch = c0; ch <= c1 && ch < n; ++ch) {
                const int lv = shown_level(ch);
                if (lv > pk) pk = lv;
                if (ch == s_st.listen_ch) hue = TUI_WHITE | TUI_BRIGHT;
                else if (hue == TUI_GREEN && recent_hit(ch)) hue = TUI_YELLOW | TUI_BRIGHT;
            }
            h[sub] = pk * dots / 40;
            if (h[sub] > dots) h[sub] = dots;
            if (pk >= (int)s_st.thresh_db && hue == TUI_GREEN) hue = TUI_GREEN | TUI_BRIGHT;
        }
        for (int r = 0; r < rows; ++r) {
            /* r counts up from the baseline. */
            unsigned bits = 0;
            for (int sub = 0; sub < 2; ++sub) {
                int lv = h[sub] - r * 4;
                if (lv > 4) lv = 4;
                if (lv > 0) bits |= ls_braille_column((unsigned)lv, sub);
            }
            if (!bits && r == 0) bits = ls_braille_dot(0, 0) | ls_braille_dot(0, 1);
            ls_braille_put(sf, a, x + cx, y + rows - 1 - r, (int16_t)(0x2800 | bits),
                           TUI_ATTR(bits == (unsigned)(ls_braille_dot(0, 0) | ls_braille_dot(0, 1)) && r == 0
                                    ? (TUI_BLACK | TUI_BRIGHT) : hue, TUI_BLACK));
        }
    }
    /* The ruler: the band's ends, the bracket on the part being measured. */
    const int ry = y + rows;
    for (int cx = 0; cx < w; ++cx) tui_put_char(sf, a, x + cx, ry, '-', LS_ATTR_FAINT);
    char lo[16], hi[16];
    snprintf(lo, sizeof(lo), "%.3f ", air_channel_hz(p, 0) / 1e6);
    snprintf(hi, sizeof(hi), " %.3f", air_channel_hz(p, air_channel_count(p) - 1) / 1e6);
    fk_put(sf, a, x, ry, FK_A(TUI_BLUE), "%s", lo);
    fk_right(sf, a, x + w, ry, FK_A(TUI_BLUE), hi);
    if (s_st.nch > 0 && s_st.phase == AIR_PH_HOP) {
        const int c0 = air_channel_find(p, s_st.win_lo_hz), c1 = air_channel_find(p, s_st.win_hi_hz);
        if (c0 >= 0 && c1 >= c0) {
            const int x0 = c0 * w / s_st.nch, x1 = c1 * w / s_st.nch;
            for (int cx = x0; cx <= x1 && cx < w; ++cx)
                tui_put_char(sf, a, x + cx, ry, cx == x0 ? '[' : cx == x1 ? ']' : '=', FK_B(TUI_CYAN));
        }
    }
    if (p->guard_hz && s_st.nch > 0) {
        const int g = air_channel_find(p, p->guard_hz);
        if (g >= 0) tui_put_char(sf, a, x + g * w / s_st.nch, ry, '|', s_st.guard_on ? FK_B(TUI_RED) : FK_A(TUI_RED));
    }
    if (s_st.listen_ch >= 0 && s_st.nch > 0) tui_put_char(sf, a, x + s_st.listen_ch * w / s_st.nch, ry, '^', FK_B(TUI_WHITE));
}

/* The channels heard, named where they stand on the band: newest first, and
   one that would run into another keeps only its mark. */
static void draw_names(tui_surface *sf, tui_rect a, int x, int y, int w, int rows, const air_preset_t *p)
{
    uint8_t used[4][32] = {{0}};
    if (s_st.nch < 1 || rows > 4 || w > 250) return;
    for (int i = 0; i < s_norder; ++i) {
        const air_hit_t *h = &s_st.hits[s_order[i]];
        const char *n = called(p, h->channel, NULL);
        char t[16];
        if (*n) snprintf(t, sizeof(t), "%.14s", n);
        else snprintf(t, sizeof(t), "%u.%03u", (unsigned)(h->hz / 1000000u), (unsigned)(h->hz % 1000000u / 1000u));
        const int len = (int)strlen(t), cx = h->channel * w / s_st.nch;
        const bool live = h->channel == s_st.listen_ch;
        int at = cx - len / 2;
        if (at + len > w) at = w - len;
        if (at < 0) at = 0;
        for (int r = rows - 1; r >= 0; --r) {
            bool room = true;
            for (int k = at - 1; k <= at + len; ++k) if (k >= 0 && k < w && (used[r][k >> 3] >> (k & 7) & 1)) room = false;
            if (!room) continue;
            for (int k = at; k < at + len && k < w; ++k) used[r][k >> 3] |= (uint8_t)(1 << (k & 7));
            for (int q = r + 1; q < rows; ++q) if (!(used[q][cx >> 3] >> (cx & 7) & 1)) tui_put_char(sf, a, x + cx, y + q, ':', LS_ATTR_FAINT);
            fk_put(sf, a, x + at, y + r, live ? FK_B(TUI_WHITE) : h->guard ? FK_B(TUI_RED) : FK_A(TUI_YELLOW), "%s", t);
            break;
        }
    }
}

/* Ten minutes of one channel, two slots a cell on a wide strip: as tall as
   the share of the slot it talked. A slot nobody scanned stays black, so a
   gap in the strip is a gap in the scanning. */
static void draw_talk(tui_surface *sf, tui_rect a, int x, int y, int w, int rows, int ch, uint8_t at)
{
    uint8_t t[FM_AIR_SLOTS];
    fm_air_talk(ch, t);
    for (int i = 0; i < w; ++i) {
        int high[2] = {0, 0}; bool watched = false;
        for (int sub = 0; sub < 2; ++sub) {
            const int k0 = (i * 2 + sub) * FM_AIR_SLOTS / (w * 2), k1 = (i * 2 + sub + 1) * FM_AIR_SLOTS / (w * 2);
            int best = 0;
            for (int k = k0; k < k1 || k == k0; ++k) if (t[k] > best) best = t[k];
            watched |= best > 0;
            if (best > 1) high[sub] = 1 + best * (rows * 4 - 1) / FM_AIR_FULL;
        }
        for (int r = 0; r < rows; ++r) {
            unsigned bits = 0;
            for (int sub = 0; sub < 2; ++sub) if (high[sub] > r * 4) bits |= ls_braille_column((unsigned)(high[sub] - r * 4 > 4 ? 4 : high[sub] - r * 4), sub);
            if (bits) ls_braille_put(sf, a, x + i, y + rows - 1 - r, (int16_t)(0x2800 | bits), at);
            else if (!r && watched) ls_braille_put(sf, a, x + i, y + rows - 1, (int16_t)(0x2800 | ls_braille_dot(0, 0)), LS_ATTR_FAINT);
        }
    }
}
static bool trace_at(void *ctx, int i, float *v)
{
    const uint8_t *t = ctx;
    *v = t[i];
    return t[i] > 0;
}

/* Who is talking, or the last one who did. */
static int draw_now(tui_surface *sf, tui_rect a, int x, int y, int w, int rows, const air_preset_t *p)
{
    const bool on = s_st.phase == AIR_PH_LISTEN && s_st.listen_ch >= 0;
    const air_hit_t *last = s_norder ? &s_st.hits[s_order[0]] : NULL;
    const int ch = on ? s_st.listen_ch : last ? last->channel : -1;
    const uint8_t hue = on && s_st.carrier ? TUI_GREEN : on ? TUI_YELLOW : TUI_CYAN;
    char b[64], t[24];
    if (on) snprintf(b, sizeof(b), "%s", s_st.carrier ? "TALKING NOW" : s_st.held ? "HELD HERE" : "WAITING FOR A REPLY");
    else if (last) { fmt_age(t, sizeof(t), s_st.now_us - last->last_us); snprintf(b, sizeof(b), "LAST HEARD %s AGO", t); }
    else snprintf(b, sizeof(b), "NOBODY HEARD YET");
    fk_put(sf, a, x, y, FK_B(hue), "%s", b);
    if (s_st.guard_now) snprintf(b, sizeof(b), "guard");
    else if (s_st.phase == AIR_PH_HOP) snprintf(b, sizeof(b), "at %.3f", s_st.win_lo_hz / 1e6);
    else snprintf(b, sizeof(b), "%s", s_st.held ? "HOLD" : "");
    fk_right(sf, a, x + w, y, s_st.held ? FK_B(TUI_MAGENTA) : FK_B(TUI_CYAN), b);
    if (ch < 0) {
        fk_put(sf, a, x, y + 1, FK_A(TUI_WHITE), "%d channels, one pass in %lu.%lu s", s_st.nch, (unsigned long)(s_st.sweep_ms / 1000), (unsigned long)(s_st.sweep_ms % 1000 / 100));
        return y + 3;
    }
    bool mine;
    const uint32_t hz = air_channel_hz(p, ch);
    const char *n = called(p, ch, &mine);
    snprintf(b, sizeof(b), "%u.%03u", (unsigned)(hz / 1000000u), (unsigned)(hz % 1000000u / 1000u));
    int tx;
    if (rows >= 5) {
        tx = fk_big(sf, a, x, y + 1, b, on ? FK_B(TUI_WHITE) : FK_A(TUI_WHITE)) + 2;
        fk_put(sf, a, x, y + 4, FK_B(mine ? TUI_MAGENTA : TUI_YELLOW), "%s", *n ? n : "NO NAME YET");
        if (on && s_st.carrier) {
            const int lv = ch < s_nlv ? s_lv[ch] : 0;
            snprintf(b, sizeof(b), "%d dB over the floor", lv);
            fk_right(sf, a, x + w, y + 4, FK_A(TUI_GREEN), b);
        }
    } else {
        tx = x + fk_put(sf, a, x, y + 1, FK_B(TUI_WHITE), "%s", b) + 1;
        tx += fk_put(sf, a, tx, y + 1, FK_B(mine ? TUI_MAGENTA : TUI_YELLOW), "%s", n) + 2;
    }
    static EXT_RAM_BSS_ATTR uint8_t tr[FM_AIR_TRACE];
    fm_air_trace(tr);
    const tui_rect g = tui_rect_make(tx, y + 1, x + w - tx, rows >= 5 ? 3 : 1);
    if (g.w >= 8) fk_hills(sf, g, trace_at, tr, FM_AIR_TRACE, 0, 40, on && s_st.carrier ? TUI_GREEN : TUI_CYAN);
    return y + (rows >= 5 ? 6 : 3);
}

static void draw_idle(tui_surface *sf, tui_rect a, int x0, int iw, int y, int last)
{
    static const char *const ART[] = {
        "      .   (( | ))   .     ",
        "   .        \\|/        .  ",
        "             |            ",
        "  __________/_\\__________ ",
    };
    for (int i = 0; i < 4 && y <= last; ++i, ++y)
        tui_put_str(sf, a, x0 + (iw - 26) / 2, y, ART[i], TUI_ATTR(i == 0 ? TUI_YELLOW | TUI_BRIGHT : TUI_CYAN, TUI_BLACK));
    y++;
    static const char *const TEXT[] = {
        "AIRCRAFT  118 to 137 MHz, 760 channels",
        "          every one passed in a sweep",
        "GUARD     121.5 MHz, between hops",
        "",
        "CB        channels 1 to 40, 27 MHz",
        "          AM, or either sideband",
    };
    for (int i = 0; i < 6 && y <= last; ++i, ++y)
        tui_put_str(sf, a, x0, y, TEXT[i], LS_ATTR_DIM);
}

/* The scanner lives on a dongle's wide capture: app_fm.c polls it only on
   the SDR path. On the LR2021, or with no dongle held, a plan would queue a
   request nothing takes, so the plans are dimmed and the page says why. */
static bool air_can_scan(void)
{
    return !FM.lr_iq_active && ls_rsel_sdr_held_by("fm") != LS_RSEL_NONE;
}

enum { A_NEXT, A_LAST, A_HOLD, A_LOCK, A_REPLAY, A_NAME, A_STOP, N_ACT };
static const char ACT_KEY[N_ACT] = { 'n', 'j', 'h', 'l', 'p', 'c', 'x' };
static int s_row_h = 2;
static ls_slide_pick_t s_slide;
/* The newest channel that is not the one being heard; -1 for none. */
static int last_other(void)
{
    for (int i = 0; i < s_norder; ++i) if (s_st.hits[s_order[i]].channel != s_st.listen_ch) return i;
    return -1;
}

void fm_air_draw(tui_surface *sf, tui_rect area)
{
    snap();
    const air_preset_t *p = air_preset(s_st.preset);
    const bool running = p != NULL;
    const int bh = ls_btn_raised_height(area, running ? N_ACT : N_START);
    s_buttons = tui_rect_make(area.x, area.y + area.h - bh, area.w, bh);
    const tui_rect a = ls_clear_side_camera(tui_rect_make(area.x, area.y, area.w, area.h - bh));
    char title[40], buf[96];
    snprintf(title, sizeof(title), "%s / %s", p ? p->band : "AIRBAND", p ? p->name : "CHANNEL SCAN");
    ls_panel_box(sf, a, title, TUI_CYAN);
    s_list = tui_rect_make(0, -1, 0, 0);
    if (a.w < 24 || a.h < 8) return;
    const int x0 = a.x + 2, iw = a.w - 4, last = a.y + a.h - 2;
    int y = a.y + 1;

    if (!running) {
        draw_idle(sf, a, x0, iw, y + 1, last);
        if (air_can_scan()) {
            ls_btn_bar_raised_slot(sf, s_buttons, START, N_START, -1, LS_BTN_SLOT_WATERFALL);
            return;
        }
        ls_btn_t dim[N_START];
        for (int i = 0; i < N_START; ++i) { dim[i] = START[i]; dim[i].dim = true; }
        tui_put_str(sf, a, x0, last, "Channel scan needs an RTL-SDR or HackRF",
                    TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK));
        ls_btn_bar_raised_slot(sf, s_buttons, dim, N_START, -1, LS_BTN_SLOT_WATERFALL);
        return;
    }

    names_step(p);
    if (s_st.guard_on) {
        const bool live = s_st.guard_now || (s_st.listen_ch >= 0 && s_st.listen_hz == p->guard_hz);
        const char *g = live ? " GUARD 121.5 (!) " : " GUARD 121.5 ";
        fk_right(sf, a, a.x + a.w - 2, a.y, live ? FK_B(TUI_RED) : FK_A(TUI_RED), g);
    }
    /* The band, then who, then the channels. Sideways the last two stand
       side by side. */
    const bool wide = iw >= 84;
    const bool small = a.h < 18;
    const int tall = a.h >= 32, nrow = tall ? 3 : small && !wide ? 1 : 2, brow = tall ? 4 : wide ? 3 : 2;
    draw_names(sf, a, x0, y, iw, nrow, p);
    draw_band(sf, a, x0, y + nrow, iw, brow, p);
    y += nrow + brow + (small && !wide ? 1 : 2);
    const int nw = wide ? 40 : iw;
    const int ny = draw_now(sf, a, x0, y, nw, wide || a.h >= 24 ? 5 : 2, p);
    int lx = x0, lw = iw, ly = small && !wide ? ny - 1 : ny;
    if (wide) {
        lx = x0 + nw + 3; lw = iw - nw - 3; ly = y;
        if (ny + 1 <= last) {
            fk_put(sf, a, x0, ny, LS_ATTR_DIM, "%lu passes, one in %lu.%lu s", (unsigned long)s_st.sweeps, (unsigned long)(s_st.sweep_ms / 1000), (unsigned long)(s_st.sweep_ms % 1000 / 100));
            fk_put(sf, a, x0, ny + 1, LS_ATTR_DIM, "%d locked out%s", s_st.lockouts, s_st.demod_as_am ? ", SSB as AM" : "");
        }
    }
    /* One row a channel where the strip fits beside its name. */
    const bool full = lw >= 62, one = full || small;
    const int nmw = full ? 30 : 22;
    const int sx = one ? lx + nmw : lx + 3, sw = full ? lw - 40 : one ? lw - nmw : lw - 3;
    if (ly <= last) {
        tui_hline(sf, a, lx, ly, lw, '-', LS_ATTR_FAINT);
        fk_put(sf, a, lx, ly, FK_B(TUI_CYAN), "HEARD %d ", s_norder);
        fk_put(sf, a, sx + (one ? 0 : 8), ly, FK_A(TUI_CYAN), sw < 24 ? " 10 min " : " 10 min ago ");
        fk_right(sf, a, sx + sw, ly, FK_A(TUI_CYAN), " now");
        ly++;
    }
    s_list = tui_rect_make(lx, ly, lw, last - ly + 1);
    if (s_norder && s_list.h / s_norder < 3) ls_open_key(sf, &s_list, "LISTEN", TUI_GREEN);
    /* The strips take what room there is, up to four rows a channel. */
    s_row_h = s_norder ? s_list.h / s_norder : 1;
    if (s_row_h > (one ? 3 : 4)) s_row_h = one ? 3 : 4;
    if (s_row_h < (one ? 1 : 2)) s_row_h = one ? 1 : 2;
    const int show = s_list.h / s_row_h;
    if (show < 1) goto keys;
    ls_slide_view(&s_slide, s_list, s_row_h, &s_list_first, s_norder, show, &s_sel);
    if (!s_norder) {
        fk_put(sf, a, lx, ly, FK_A(TUI_WHITE), "nobody above %d dB in %lu pass%s", (int)s_st.thresh_db, (unsigned long)s_st.sweeps, s_st.sweeps == 1 ? "" : "es");
        goto keys;
    }
    for (int r = 0; r < show && s_list_first + r < s_norder; ++r) {
        const int idx = s_list_first + r;
        const air_hit_t *h = &s_st.hits[s_order[idx]];
        const bool sel = idx == s_sel, live = s_st.listen_ch == h->channel;
        const uint8_t bg = sel ? TUI_BLUE : TUI_BLACK;
        #define AT(c) TUI_ATTR(c, bg)
        const int yy = ly + s_row_h * r;
        bool mine;
        const char *n = called(p, h->channel, &mine);
        if (sel) tui_fill(sf, tui_rect_make(lx, yy, one ? nmw - 1 : lw, 1), ' ', AT(TUI_WHITE));
        fk_put(sf, a, lx, yy, AT(live ? TUI_GREEN | TUI_BRIGHT : TUI_WHITE), "%s", live ? s_st.carrier ? ">>" : "> " : "  ");
        fk_put(sf, a, lx + 3, yy, AT(h->guard ? TUI_RED | TUI_BRIGHT : TUI_WHITE | TUI_BRIGHT), "%u.%03u", (unsigned)(h->hz / 1000000u), (unsigned)(h->hz % 1000000u / 1000u));
        fk_put(sf, a, lx + 11, yy, AT(mine ? TUI_MAGENTA | TUI_BRIGHT : TUI_YELLOW | (sel ? TUI_BRIGHT : 0)), full ? "%.17s" : one ? "%.10s" : "%.19s", n);
        const unsigned long talk = h->talk_ms / 1000;
        if (!full && one) buf[0] = 0;
        else { if (talk < 60) snprintf(buf, sizeof(buf), "%ux %lus", h->count, talk); else snprintf(buf, sizeof(buf), "%ux %lum%02lu", h->count, talk / 60, talk % 60); }
        fk_right(sf, a, lx + lw, yy, one ? FK_A(TUI_WHITE) : AT(TUI_WHITE | (sel ? TUI_BRIGHT : 0)), buf);
        draw_talk(sf, a, sx, one ? yy : yy + 1, sw, one ? s_row_h - (s_row_h > 2) : s_row_h - 1, h->channel, live ? FK_B(TUI_GREEN) : h->guard ? FK_B(TUI_RED) : FK_B(mine ? TUI_MAGENTA : TUI_YELLOW));
        #undef AT
    }

keys:;
    ls_btn_t run[N_ACT];
    memset(run, 0, sizeof(run));
    static const char *const LABEL[N_ACT] = { "NEXT", "LAST", "HOLD", "LOCKOUT", "REPLAY", "NAME", "STOP" };
    for (int i = 0; i < N_ACT; ++i) { run[i].label = LABEL[i]; run[i].key = ACT_KEY[i]; }
    if (s_st.held) { run[A_HOLD].label = "RESUME"; run[A_HOLD].on = true; }
    run[A_LOCK].dim = s_st.phase != AIR_PH_LISTEN;
    run[A_LAST].dim = last_other() < 0;
    run[A_REPLAY].dim = run[A_NAME].dim = !s_norder;
    ls_btn_bar_raised_slot(sf, s_buttons, run, N_ACT, -1, LS_BTN_SLOT_WATERFALL);
}

static void listen_selected(void)
{
    if (s_sel < 0 || s_sel >= s_norder) return;
    fm_air_request(FM_AIR_REQ_LISTEN, s_st.hits[s_order[s_sel]].channel);
}

static uint32_t s_naming;
static void named(const char *text)
{
    const air_preset_t *p = air_preset(s_st.preset);
    if (!p || !text || !*text) return;
    char msg[80];
    ls_freqs_offer(s_naming, p->demod == AIR_DEMOD_USB ? "USB" : p->demod == AIR_DEMOD_LSB ? "LSB" : "AM", text, "airband", msg, sizeof(msg));
    keep_name(s_naming, true, text);
}
static void act(int i)
{
    const air_hit_t *h = s_norder ? &s_st.hits[s_order[s_sel]] : NULL;
    const int other = last_other();
    switch (i) {
    case A_NEXT: fm_air_request(FM_AIR_REQ_SKIP, 0); break;
    case A_LAST: if (other >= 0) { s_sel = other; listen_selected(); } break;
    case A_HOLD: fm_air_request(FM_AIR_REQ_HOLD, !s_st.held); break;
    case A_LOCK: fm_air_request(FM_AIR_REQ_LOCKOUT, 0); break;
    case A_REPLAY: if (h) ls_calls_replay("FM", h->hz); break;
    case A_NAME:
        if (!h) break;
        s_naming = h->hz;
        const char *was = name_at(h->hz, NULL);
        ls_keyboard_open("NAME THIS CHANNEL", was ? was : "", LS_FREQ_NAME - 1, named);
        break;
    case A_STOP: fm_air_request(FM_AIR_REQ_PRESET, 0); break;
    default: break;
    }
}

bool fm_air_key(ls_tk_t k, char ch)
{
    snap();
    if (s_st.preset == AIR_PRESET_OFF) return false;
    if (k == LS_TK_UP) { if (s_sel > 0) s_sel--; return true; }
    if (k == LS_TK_DOWN) { if (s_sel + 1 < s_norder) s_sel++; return true; }
    if (k == LS_TK_ENTER) { listen_selected(); return true; }
    if (k != LS_TK_CHAR) return false;
    if (ch >= 'A' && ch <= 'Z') ch = (char)(ch + 32);
    for (int i = 0; i < N_ACT; ++i) if (ch == ACT_KEY[i]) { act(i); return true; }
    return false;
}

bool fm_air_touch(int col, int row)
{
    snap();
    const bool running = s_st.preset != AIR_PRESET_OFF;
    if (ls_btn_in_bar(s_buttons, LS_BTN_SLOT_WATERFALL, col, row)) {
        const int slot = ls_btn_hit_slot(col, row, LS_BTN_SLOT_WATERFALL);
        if (running) act(slot);
        else if (slot >= 0 && slot < N_START && air_can_scan()) {
            /* The stored-channel scanner owns the tuner too: one at a time. */
            scan_engine_stop();
            fm_air_request(FM_AIR_REQ_PRESET, START_PRESET[slot]);
        }
        return true;
    }
    if (running && ls_open_key_hit(col, row)) { listen_selected(); return true; }
    if (running && tui_rect_contains(s_list, col, row)) {
        if (ls_slide_pick_tap_is_lift(&s_slide)) return true;
        const int i = s_list_first + (row - s_list.y) / s_row_h;
        if (i >= 0 && i < s_norder) {
            /* First tap picks, a second on the same row listens. */
            if (i == s_sel) listen_selected();
            else s_sel = i;
        }
        return true;
    }
    return true;
}

/* ------------------------------------------------------------- OPTIONS -- */

static const char *const PLAN_NAMES[] = { "OFF", "AIR 25k", "AIR 8.33k", "CB AM", "CB USB", "CB LSB" };
static int o_plan(const ls_opt_t *o) { (void)o; fm_air_status(&s_st); return s_st.preset < 6 ? s_st.preset : 0; }
static void o_set_plan(const ls_opt_t *o, int v)
{
    (void)o;
    if (v < 0 || v >= 6) return;
    if (v) scan_engine_stop();
    fm_air_request(FM_AIR_REQ_PRESET, v);
}
static int o_guard(const ls_opt_t *o) { (void)o; return !fm_bcast_opt(FM_BC_GUARD_OFF); }
static void o_set_guard(const ls_opt_t *o, int v) { (void)o; fm_bcast_set_opt(FM_BC_GUARD_OFF, !v); }
static double o_thresh(const ls_opt_t *o) { (void)o; fm_air_status(&s_st); return s_st.thresh_db > 0 ? s_st.thresh_db : 10; }
static void o_set_thresh(const ls_opt_t *o, double v) { (void)o; fm_air_request(FM_AIR_REQ_THRESH, (int)(v + 0.5)); }
static void o_clear(const ls_opt_t *o) { (void)o; fm_air_request(FM_AIR_REQ_CLEAR_LOCKOUTS, 0); }
static void o_show_locks(const ls_opt_t *o, char *out, size_t n)
{
    (void)o; fm_air_status(&s_st); snprintf(out, n, "%d locked", s_st.lockouts);
}
static const ls_opt_t ROWS[] = {
    { .label = "PLAN", .kind = LS_OPT_CYCLE, .names = PLAN_NAMES, .n = 6, .get = o_plan, .set = o_set_plan },
    { .label = "GUARD 121.5", .kind = LS_OPT_TOGGLE, .get = o_guard, .set = o_set_guard },
    { .label = "OPENS ABOVE", .kind = LS_OPT_LEVEL, .step = 2, .num = o_thresh, .set_num = o_set_thresh,
      .lo = 4, .hi = 40, .unit = "dB over the window's noise floor" },
    { .label = "CLEAR LOCKOUTS", .kind = LS_OPT_ACTION, .mark = LS_OPT_ERASES, .act = o_clear, .show = o_show_locks },
};
const ls_opt_ctx_t fm_air_options = {
    .name = "CHANNEL SCAN", .job = LS_RSEL_FM, .radio = LS_RSEL_NONE, LS_OPT_ROWS(ROWS)
};

void fm_air_options_show(const ls_opt_t *o, char *out, size_t n)
{
    (void)o;
    fm_air_status(&s_st);
    snprintf(out, n, "%s", PLAN_NAMES[s_st.preset < 6 ? s_st.preset : 0]);
}
