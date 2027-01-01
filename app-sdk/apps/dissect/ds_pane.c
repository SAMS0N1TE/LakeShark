/* DISSECT panes both front ends lay out (see ds_pane.h). */
#include "ds_pane.h"
#include "ds_files.h"
#include "ds_store.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int cmp_f(const void *a, const void *b)
{
    const float x = *(const float *)a, y = *(const float *)b;
    return (x > y) - (x < y);
}

/* The spectrum's own floor. Bins are per-bin FFT dB (a full-scale tone near
   0 dB), some 25 dB under the envelope's dBFS floor, so a range taken from
   the envelope left every line black. The 30th level in a hundred, eased
   over a few lines so one burst does not lift it. */
static float spectrum_floor(const float *db, int bins)
{
    static float eased;
    static bool have;
    float tmp[256];
    if (bins > 256) bins = 256;
    memcpy(tmp, db, (size_t)bins * sizeof(float));
    qsort(tmp, (size_t)bins, sizeof(float), cmp_f);
    const float p = tmp[bins * 3 / 10];
    eased = have ? eased + 0.25f * (p - eased) : p;
    have = true;
    return eased;
}

bool ds_in(const ds_box_t *b, int col, int row)
{
    return b->w > 0 && b->h > 0 && col >= b->x && col < b->x + b->w && row >= b->y && row < b->y + b->h;
}

static int centred(int x, int w, const char *s)
{
    const int n = (int)strlen(s);
    return n >= w ? x : x + (w - n) / 2;
}

void pane_empty(int x, int y, int w, int h, const char *what, const char *how)
{
    const int yy = y + (h - 2) / 2;
    if (what) ds_put(centred(x, w, what), yy, w, DS_TEXT, "%s", what);
    if (how && h > 1) ds_put(centred(x, w, how), yy + 1, w, DS_DIM, "%s", how);
}

/* An empty page with its picture over the words: a waveform for SIGNAL,
   bit rows in field colours for BITS, a sender for SEND. Each line is
   drawn a character at a time so every mark takes its own colour. */
typedef struct { const char *s; const char *ink; } art_line_t;
static uint8_t art_ink(char k)
{
    switch (k) {
    case 'c': return DS_A(LAP_CYAN | LAP_BRIGHT);
    case 'C': return DS_A(LAP_CYAN);
    case 'm': return DS_A(LAP_MAGENTA | LAP_BRIGHT);
    case 'y': return DS_A(LAP_YELLOW | LAP_BRIGHT);
    case 'Y': return DS_A(LAP_YELLOW);
    case 'g': return DS_A(LAP_GREEN | LAP_BRIGHT);
    case 'G': return DS_A(LAP_GREEN);
    case 'r': return DS_A(LAP_RED | LAP_BRIGHT);
    case 'b': return DS_A(LAP_BLUE | LAP_BRIGHT);
    case 'w': return DS_TEXT;
    default: return DS_FAINT;
    }
}
static void art(int x, int y, int w, const art_line_t *a, int n)
{
    int aw = 0;
    for (int i = 0; i < n; i++) if ((int)strlen(a[i].s) > aw) aw = (int)strlen(a[i].s);
    const int ax = x + (w - aw) / 2;
    for (int i = 0; i < n; i++) {
        const int len = (int)strlen(a[i].s), il = (int)strlen(a[i].ink);
        for (int k = 0; k < len && k < w; k++)
            if (a[i].s[k] != ' ') lap_put_cell(ax + k, y + i, a[i].s[k], art_ink(k < il ? a[i].ink[k] : '.'));
    }
}

void pane_empty_art(int x, int y, int w, int h, int kind, const char *what, const char *how)
{
    static const art_line_t wave[] = {
        { "  .-.         .-.         .-.    ", "  ccc         ccc         ccc    " },
        { " /   \\       /   \\       /   \\   ", " c   c       c   c       c   c   " },
        { "+-----+-----+-----+-----+-----+--", "c.....c.....c.....c.....c.....c.." },
        { "       \\   /       \\   /       \\  ", "       C   C       C   C       C  " },
        { "        '-'         '-'         ' ", "        CCC         CCC         C " },
    };
    static const art_line_t bits[] = {
        { "1010 1010  2DD4  06  4A71  89C1", "mmmm mmmm  cccc  yy  gggg  rrrr" },
        { "1010 1010  2DD4  06  4A71  0C51", "mmmm mmmm  cccc  yy  gggg  rrrr" },
        { "1010 1010  2DD4  06  4A72  E3F0", "mmmm mmmm  cccc  yy  gggg  rrrr" },
        { "PREAMBLE   SYNC LEN  DATA  CRC ", "mmmmmmmm   CCCC YYY  GGGG  rrr " },
    };
    static const art_line_t send[] = {
        { "  .-------.        .   .   .", "  yyyyyyyyy        y   Y   C" },
        { "  | 0x4A7 |  ===>   )   )   )", "  y wwwww y  yyyy   y   Y   C" },
        { "  '-------'        '   '   '", "  yyyyyyyyy        y   Y   C" },
    };
    const art_line_t *a = kind == 0 ? wave : kind == 1 ? bits : send;
    const int n = kind == 0 ? 5 : kind == 1 ? 4 : 3;
    if (h < n + 4 || w < 36) { pane_empty(x, y, w, h, what, how); return; }
    const int ay = y + (h - n - 3) / 2;
    art(x, ay, w, a, n);
    if (what) ds_put(centred(x, w, what), ay + n + 1, w, DS_TEXT, "%s", what);
    if (how) ds_put(centred(x, w, how), ay + n + 2, w, DS_DIM, "%s", how);
}

/* The glass when there is nothing live to draw: a dark scope screen, its
   graticule faint, the trace flat on the floor, and why it is quiet. */
static void glass_idle(int x, int y, int w, int h, const char *why)
{
    for (int r = 0; r < h; r++) {
        const bool major = r == h / 2;
        for (int c = 0; c < w; c++) {
            const bool tick = c % 8 == 0;
            if (major) lap_put_cell(x + c, y + r, tick ? '+' : '-', DS_A(LAP_GREEN));
            else if (tick && r % 2 == 0) lap_put_cell(x + c, y + r, '.', DS_FAINT);
        }
    }
    const int n = (int)strlen(why) + 4;
    const int bx = x + (w - n) / 2, by = y + h / 2;
    if (h >= 3) {
        lap_fill(bx, by, n, 1, ' ', DS_DIM);
        ds_put(bx + 2, by, n - 4, DS_A(LAP_GREEN | LAP_BRIGHT), "%s", why);
    }
}

/* ---- LISTEN ---------------------------------------------------------------- */

const char *pane_listen_state(void)
{
    const lap_burst_status_t *st = ds_listen_status();
    if (!st) return ds_rx_radio() < 0 ? "NO RADIO" : "OFF";
    if (st->state < 0) return "STOPPED";
    if (ds_listen_wait()) return "WAITING";
    switch (st->state) {
    case LAP_BURST_OPENING: return "OPENING";
    case LAP_BURST_LISTENING: return "LISTENING";
    case LAP_BURST_PAUSED: return "PAUSED, SENDING";
    default: return "DONE";
    }
}

static ds_box_t live_box;
bool pane_glass_live_hit(int col, int row) { return live_box.w > 0 && live_box.h > 0 && ds_in(&live_box, col, row); }

void pane_glass(int x, int y, int w, int h)
{
    live_box.w = 0;
    const ds_radio_t *rx = ds_radio(ds_rx_radio());
    const lap_burst_status_t *st = ds_listen_status();
    const ds_listen_cfg_t *l = ds_listen_cfg();
    char title[48];
    snprintf(title, sizeof(title), "%s%s%s", rx ? rx->info.name : ds_rx_radio() < 0 ? "" : "NO RADIO", rx || ds_rx_radio() >= 0 ? "  " : "", pane_listen_state());
    /* nothing measured until the radio runs: no level, and the gain it will ask for */
    const bool opening = st && st->state == LAP_BURST_OPENING;
    if (opening) st = NULL;
    lap_ui_bezel(x, y, w, h, title);
    int r = lap_ui_frequency(x + 1, y + 1, w - 2, h - 2, st ? st->center_hz : l->center_hz, NULL);
    if (r <= y + 1) r = y + 2;
    /* the readout: what the receiver is doing, from its own status, as
       labelled values (the label faint, the value in its colour) */
    char gain[16], bw[16], kept[16], trig[16], skip[16];
    /* listening: the gain in force ("AUTO" in front when AUTO picked it);
       stopped: the gain the next LISTEN will ask for */
    if (st && st->gain_tenths_db != LAP_GAIN_AUTO)
        snprintf(gain, sizeof(gain), "%s%s", l->gain_tenths_db == LAP_GAIN_AUTO ? "A " : "", ds_db((int16_t)st->gain_tenths_db));
    else if (!st && l->gain_tenths_db != LAP_GAIN_AUTO)
        snprintf(gain, sizeof(gain), "%s", ds_db((int16_t)l->gain_tenths_db));
    else snprintf(gain, sizeof(gain), "AUTO");
    const uint32_t bwhz = st && st->bandwidth_hz ? st->bandwidth_hz : l->bandwidth_hz;
    snprintf(bw, sizeof(bw), "%s", bwhz ? ds_hzs((float)bwhz, false) : "WIDE");
    snprintf(kept, sizeof(kept), "%lu", (unsigned long)(st ? st->bursts : 0));
    const int lift = ui_trigger_lift();
    snprintf(trig, sizeof(trig), "+%d", ((l->trigger_tenths_db ? l->trigger_tenths_db : 30) + 5) / 10);
    const uint32_t skip_us = l->min_us;
    if (skip_us >= 1000u) snprintf(skip, sizeof(skip), "<%lu.%lums", (unsigned long)(skip_us / 1000u), (unsigned long)(skip_us % 1000u / 100u));
    else snprintf(skip, sizeof(skip), "<%luus", (unsigned long)skip_us);
    const bool live = st && st->state >= 0;
    const bool paused = st && st->state == LAP_BURST_PAUSED;
    if (r < y + h - 1) {
        const char *sw = st && st->state == LAP_BURST_LISTENING ? "RX" : paused ? "TX" : "OFF";
        const uint8_t sh = !live ? (LAP_BLACK | LAP_BRIGHT) : paused ? (LAP_RED | LAP_BRIGHT) : (LAP_GREEN | LAP_BRIGHT);
        int cx = x + 2;
        const int xe = x + w - 1;
        lap_put_cell(cx, r, '[', DS_A(sh));
        cx += 1 + ds_put(cx + 1, r, 3, live ? DS_A(sh) : DS_FAINT, "%s", sw);
        lap_put_cell(cx++, r, ']', DS_A(sh));
        cx += 2;
        const struct { const char *lab, *val; uint8_t ink; } rd[] = {
            { "GAIN", gain, LAP_YELLOW | LAP_BRIGHT },
            { "BW", bw, LAP_CYAN | LAP_BRIGHT },
            { "TRIG", trig, lift > 0 ? (LAP_RED | LAP_BRIGHT) : (LAP_MAGENTA | LAP_BRIGHT) },
            { "SKIP", skip, ui_noise_skip() ? (LAP_GREEN | LAP_BRIGHT) : (LAP_BLUE | LAP_BRIGHT) },
        };
        const int nrd = skip_us ? 4 : 3;
        /* bursts caught this session ("kept" means starred on the card), or,
           once the engine dropped some, how many it lost */
        char right[24];
        const bool lost = st && st->dropped;
        if (lost) snprintf(right, sizeof(right), "%lu LOST", (unsigned long)st->dropped);
        else snprintf(right, sizeof(right), "%s CAUGHT", kept);
        const int rw = (int)strlen(right);
        for (int i = 0; i < nrd; i++) {
            const int need = (int)strlen(rd[i].lab) + 1 + (int)strlen(rd[i].val);
            if (cx + need > xe - rw - 2) break;
            cx += ds_put(cx, r, need, DS_FAINT, "%s ", rd[i].lab);
            cx += ds_put(cx, r, xe - cx, DS_A(rd[i].ink), "%s", rd[i].val) + 2;
        }
        if (lost) ds_put_r(xe, r, rw, DS_ALARM, "%s", right);
        else {
            ds_put_r(xe, r, 6, DS_FAINT, "CAUGHT");
            ds_put_r(xe - 7, r, (int)strlen(kept), DS_TEXT, "%s", kept);
        }
        r++;
    }
    /* spectrum, meter and the last minute fill what is left */
    const int bottom = y + h - 1;
    const int act_h = (bottom - r) >= 8 ? 2 : 1;
    const int sp_h = bottom - r - 1 - act_h;
    static float spec[256];
    static uint32_t seq;
    static int have_spec;
    const int bins = (w - 2) * 2 > 256 ? 256 : (w - 2) * 2;
    static float floor_db = -80.0f, held[256];
    const uint32_t last = seq;
    if (bins > 0 && ds_spectrum(spec, bins, &seq) == 1) {
        /* the loudest each bin has been, sinking slowly, line by line */
        const bool same = have_spec == bins;
        if (seq != last || !same)
            for (int i = 0; i < bins; i++) held[i] = same && held[i] - 0.4f > spec[i] ? held[i] - 0.4f : spec[i];
        have_spec = bins;
        /* every new line goes to the waterfall's history, shown or not, so
           switching to it finds the last seconds already there; a redraw
           with no new line pushes nothing */
        if (seq != last) {
            floor_db = spectrum_floor(spec, bins);
            /* All of the transform: the picture is drawn in pixels. */
            static float fine[512];
            uint32_t same_line = seq;
            const bool whole = ds_spectrum(fine, 512, &same_line) == 1 && same_line == seq;
            if (st) ds_live_push(whole ? fine : spec, whole ? 512 : bins, st->center_hz, st->rate_hz, floor_db - 6.0f, floor_db + 54.0f);
        }
    }
    const float trig_db = floor_db + (float)(l->trigger_tenths_db ? l->trigger_tenths_db : 30) / 10.0f;
    live_box = (ds_box_t){ x + 1, r, w - 2, sp_h > 0 ? sp_h : 0 };
    if (sp_h >= 1 && st && ui_prefs()->live == UI_LIVE_WATERFALL) {
        /* the spectrum over its history, as the board's own screens stack them */
        const bool hq = ui_prefs()->wf == DS_WF_HQ;
        const int s_h = sp_h < (hq ? 9 : 6) || have_spec != bins ? 0 : hq ? 4 : sp_h / 3;
        if (s_h) ds_draw_spectrum(x + 1, r, w - 2, s_h, spec, held, bins, floor_db - 6.0f, floor_db + 54.0f, trig_db);
        ds_live_waterfall(x + 1, r + s_h, w - 2, sp_h - s_h, hq ? DS_WF_HQ : DS_WF_DOTS);
    } else if (sp_h >= 1 && have_spec == bins && st) {
        ds_draw_spectrum(x + 1, r, w - 2, sp_h, spec, held, bins, floor_db - 6.0f, floor_db + 54.0f, trig_db);
    } else if (sp_h >= 1) {
        const char *why = !rx ? "no radio that captures bursts" : ds_listen_wait() ? ds_listen_wait() : !st && !opening ? "not listening" : "waiting for the first spectrum";
        glass_idle(x + 1, r, w - 2, sp_h, why);
    }
    /* the noise guard says what it did, on the glass's top line, for a while */
    const char *hint = ui_noise_hint();
    if (hint && st && sp_h >= 3) {
        const int n = (int)strlen(hint) + 2;
        if (n <= w - 4) {
            const int hx = x + (w - n) / 2;
            lap_fill(hx, r, n, 1, ' ', LAP_ATTR(LAP_BLACK, LAP_YELLOW | LAP_BRIGHT));
            ds_put(hx + 1, r, n - 2, LAP_ATTR(LAP_BLACK, LAP_YELLOW | LAP_BRIGHT), "%s", hint);
        }
    }
    r += sp_h > 0 ? sp_h : 0;
    if (r < bottom) {
        ds_level_meter(x + 1, r, w - 9 > 8 ? w - 9 : w - 2, st, l->trigger_tenths_db);
        if (st && w > 12) ds_put_r(x + w - 1, r, 7, DS_LIVE, "%s", ds_db(st->level_tenths_dbfs));
        r++;
    }
    if (r < bottom) ds_activity(x + 1, r, w - 2, bottom - r, 60000u);
}

static void empty_list(int x, int y, int w, int h)
{
    /* a mast sending rings, the rings in the page's green, the mast white */
    static const art_line_t mast[] = {
        { "  .   (  (  ( * )  )  )   .", "  .   G  g  g y g  g  G   ." },
        { "           \\  |  /", "           w  w  w" },
        { "            \\ | /", "            w w w" },
        { "             \\|/", "             www" },
        { "         _____|_____", "         CCCCCwCCCCC" },
    };
    const bool radio = ds_radio(ds_rx_radio()) != NULL;
    const char *a = ds_listening() ? "waiting for a burst" : radio ? "not listening" : "no radio here captures bursts";
    const char *b = ds_listening() ? "anything over the trigger is kept" :
                    radio ? "tap LISTEN to start" : w < 34 ? "OPTIONS > OPEN A FILE (.sub)" : "OPTIONS > OPEN A FILE takes a .sub";
    if (h < 8 || w < 30) { pane_empty(x, y, w, h, a, b); return; }
    const int ay = y + (h - 8) / 2;
    art(x, ay, w, mast, 5);
    ds_put(centred(x, w, a), ay + 6, w, DS_TEXT, "%s", a);
    ds_put(centred(x, w, b), ay + 7, w, DS_DIM, "%s", b);
}

void pane_captures(pane_list_t *L, int x, int y, int w, int h, uint8_t frame, bool files)
{
    char title[48];
    if (st_folder()[0]) snprintf(title, sizeof(title), "CAPTURES %d  %.*s", ds_caps(), w > 20 ? w - 20 : 0, st_open_project()->name);
    else snprintf(title, sizeof(title), "CAPTURES %d", ds_caps());
    lap_box(x, y, w, h, title, frame);
    const int n = ds_caps();
    const int lx = x + 1, ly = y + 1, lw = w - 2;
    int lh = h - 2;
    L->shape.w = 0;
    L->keys.n = 0;
    if (lh >= 6 && lw >= 24) {
        const ds_cap_t *c = ds_cap(ds_sel());
        const ui_face_t f[4] = {
            { "OPEN", NULL, '\r', false, !c }, { "KEEP", NULL, '*', c && (c->mark & DS_MARK_STAR), !c },
            { "MORE", NULL, 'z', false, !c }, { "FILES", NULL, '6', false, false },
        };
        const int kh = lh >= 18 ? 4 : 3;
        lh -= kh;
        const int in = lw >= 40;                /* clear of the frame where there is room */
        ui_strip(&L->keys, lx + in, ly + lh, lw - 2 * in, kh, files ? 4 : 3, LAP_CYAN | LAP_BRIGHT, f, files ? 4 : 3);
    }
    /* room to spare: the picked burst drawn under the rows */
    const int want = n < 6 ? 6 : n < lh / 2 ? n : lh / 2;
    if (n && ds_sel() >= 0 && lw >= 30 && lh - want >= 6) {
        const int sh = lh - want - 1 < 12 ? lh - want - 1 : 12;
        L->shape = (ds_box_t){ lx, ly + lh - sh, lw, sh };
        lh -= sh + 1;
    }
    L->rows = (ds_box_t){ lx, ly, lw, lh };
    if (lw <= 2 || lh <= 0) return;
    if (!n) { empty_list(lx, ly, lw, lh); return; }
    const int smax = n > lh ? n - lh : 0;
    bool moving;
    const int on = ui_list_finger(&L->drag, &L->rows, n, &L->top, false, &moving);
    if (on >= 0 && n - 1 - on != ds_sel()) { *ds_follow() = false; ui_select_cap(n - 1 - on); }
    const ds_cap_t *picked = ds_cap(ds_sel());
    if (ui_list_follow(&L->drag, picked ? (int32_t)picked->id : -1, moving)) {
        const int d = ds_sel() >= 0 ? n - 1 - ds_sel() : 0;
        if (d < L->top) L->top = d;
        if (d >= L->top + lh) L->top = d - lh + 1;
    }
    if (L->top > smax) L->top = smax;
    if (L->top < 0) L->top = 0;
    for (int r = 0; r < lh && L->top + r < n; r++) {
        const int i = n - 1 - (L->top + r);
        const ds_cap_t *c = ds_cap(i);
        const bool sel = i == ds_sel();
        const uint8_t ink = c->stage == DS_ST_DONE ? ds_mod_ink(c->sig.mod) : LAP_WHITE;
        lap_put_cell(lx, ly + r, (c->mark & DS_MARK_STAR) ? '*' : (c->mark & DS_MARK_CHECK) ? '<' : ' ',
                     DS_A((c->mark & DS_MARK_STAR) ? (LAP_YELLOW | LAP_BRIGHT) : LAP_MAGENTA));
        lap_put_cell(lx + 1, ly + r, sel ? '>' : ' ', DS_A(ink));
        ds_put(lx + 2, ly + r, lw - 2, sel ? LAP_ATTR(LAP_BLACK, ink) : (c->stage == DS_ST_FAILED ? DS_FAINT : DS_A(ink)),
               "%s", ds_cap_line(i, lw - 2));
    }
    if (L->shape.w > 0) {
        const ds_cap_t *c = ds_cap(ds_sel());
        const ds_box_t s = L->shape;
        lap_hline(s.x, s.y - 1, s.w, '-', DS_FAINT);
        const int k = ds_put(s.x + 1, s.y - 1, s.w - 2, DS_A(ds_mod_ink(c->sig.mod)), " #%lu ", (unsigned long)c->id);
        ds_put(s.x + 1 + k, s.y - 1, s.w - 2 - k, DS_DIM, "%s  %s ", ds_dur(c->meta.pairs, c->meta.rate_hz), ds_mhz(c->meta.center_hz + (uint64_t)(int32_t)c->sig.offset_hz));
        if (!ds_shape(s.x, s.y, s.w, s.h, ds_sel(), 0, UINT32_MAX)) ds_put(s.x + 2, s.y + s.h / 2, s.w - 4, DS_FAINT, "samples not in memory");
    }
}

char pane_captures_key(const pane_list_t *L, int col, int row)
{
    const char k = ui_strip_hit(&L->keys, col, row);
    if (k == '*') ds_cap_star(ds_sel(), !(ds_cap(ds_sel())->mark & DS_MARK_STAR));
    else if (k == 'z') files_capture_tray();
    else return k;
    return ' ';
}

int pane_captures_hit(const pane_list_t *L, int col, int row)
{
    if (!ds_in(&L->rows, col, row)) return -2;
    const int d = L->top + (row - L->rows.y), n = ds_caps();
    return d < n ? n - 1 - d : -1;
}

/* ---- SIGNAL ---------------------------------------------------------------- */

static uint32_t cap_pairs(const ds_cap_t *c)
{
    return !c ? 0 : c->pairs ? c->pairs : c->meta.pairs;
}

void sig_window(const ds_cap_t *c, uint32_t *first, uint32_t *last)
{
    const uint32_t pairs = cap_pairs(c);
    if (!ui_at.zoom_last || ui_at.zoom_last > pairs || ui_at.zoom_first >= ui_at.zoom_last) {
        ui_at.zoom_first = ui_at.zoom_last = 0;
        *first = 0; *last = pairs;
        return;
    }
    *first = ui_at.zoom_first; *last = ui_at.zoom_last;
}

void sig_zoom_step(void)
{
    const ds_cap_t *c = ds_cap(ds_sel());
    if (!c) return;
    const uint32_t pairs = cap_pairs(c);
    const int m = ui_at.msg >= 0 && ui_at.msg < c->nmsg ? ui_at.msg : (c->nmsg ? 0 : -1);
    const uint32_t span = ui_at.zoom_last ? ui_at.zoom_last - ui_at.zoom_first : pairs;
    if (m < 0) { ui_at.zoom_first = ui_at.zoom_last = 0; return; }
    const lap_sig_msg_t *g = &c->msg[m];
    const uint32_t mlen = g->end_pair > g->start_pair ? g->end_pair - g->start_pair : 1;
    uint32_t want;
    if (!ui_at.zoom_last) want = mlen + mlen / 8;
    else if (span > mlen / 2) want = mlen / 4;
    else if (span > mlen / 8) want = mlen / 16;
    else { ui_at.zoom_first = ui_at.zoom_last = 0; return; }
    if (want < 64) want = 64;
    uint32_t a = ui_at.zoom_last ? ui_at.zoom_first : (g->start_pair > mlen / 16 ? g->start_pair - mlen / 16 : 0);
    if (a + want > pairs) a = pairs > want ? pairs - want : 0;
    ui_at.zoom_first = a;
    ui_at.zoom_last = a + want > pairs ? pairs : a + want;
}

void sig_zoom_to(uint32_t first, uint32_t last)
{
    const ds_cap_t *c = ds_cap(ds_sel());
    const uint32_t pairs = cap_pairs(c);
    if (!pairs) return;
    if (first > last) { const uint32_t t = first; first = last; last = t; }
    if (last > pairs) last = pairs;
    if (last - first < 32) {
        const uint32_t mid = first + (last - first) / 2;
        first = mid > 16 ? mid - 16 : 0;
        last = first + 32 > pairs ? pairs : first + 32;
    }
    if (first == 0 && last >= pairs) { ui_at.zoom_first = ui_at.zoom_last = 0; return; }
    ui_at.zoom_first = first;
    ui_at.zoom_last = last;
}

/* The window from pair first over span pairs, its start on a whole column
   of the picture, so what is drawn slides instead of being worked out anew
   a little differently. */
static int view_cols;
static void sig_set(float first, float span)
{
    const float pairs = (float)cap_pairs(ds_cap(ds_sel()));
    if (span < 32.0f) span = 32.0f;
    if (pairs < 1.0f || span >= pairs) { ui_at.zoom_first = ui_at.zoom_last = 0; return; }
    if (view_cols > 0) {
        const float step = span / (float)view_cols;
        first = roundf(first / step) * step;
    }
    if (first > pairs - span) first = pairs - span;
    if (first < 0.0f) first = 0.0f;
    const uint32_t a = (uint32_t)(first + 0.5f), n = (uint32_t)(span + 0.5f), top = (uint32_t)pairs;
    ui_at.zoom_first = a + n > top ? top - n : a;
    ui_at.zoom_last = ui_at.zoom_first + n;
}

void sig_zoom_at(uint32_t pair, float in)
{
    const ds_cap_t *c = ds_cap(ds_sel());
    if (!cap_pairs(c) || in <= 0.0f) return;
    uint32_t first, last;
    sig_window(c, &first, &last);
    if (pair < first) pair = first;
    if (pair > last) pair = last;
    /* the sample under the pointer keeps its place in the window */
    const float was = (float)(last - first);
    float now = was / in;
    if (now < 32.0f) now = 32.0f;
    sig_set((float)pair - (float)(pair - first) * now / was, now);
}

void sig_zoom_wheel(uint32_t pair, int dir) { sig_zoom_at(pair, dir < 0 ? 2.0f : 0.5f); }

void sig_zoom_mid(float in)
{
    uint32_t first, last;
    const ds_cap_t *c = ds_cap(ds_sel());
    if (!c) return;
    sig_window(c, &first, &last);
    /* from the whole capture, in means into the burst, not the quiet middle */
    uint32_t mid = first + (last - first) / 2;
    if (!ui_at.zoom_last && c->nmsg) {
        const lap_sig_msg_t *g = &c->msg[ui_at.msg >= 0 && ui_at.msg < c->nmsg ? ui_at.msg : 0];
        if (mid < g->start_pair || mid > g->end_pair) mid = g->start_pair + (g->end_pair - g->start_pair) / 2;
    }
    sig_zoom_at(mid, in);
}

void sig_zoom_all(void) { ui_at.zoom_first = ui_at.zoom_last = 0; }

void sig_zoom_bits(int width)
{
    const ds_cap_t *c = ds_cap(ds_sel());
    if (!c || c->sig.sps < 1.0f || width < 8) return;
    /* two cells a bit, from where the window is, or from the message */
    const float span = c->sig.sps * (float)width / 2.0f;
    float first = (float)ui_at.zoom_first;
    if (!ui_at.zoom_last) {
        const int m = ui_at.msg >= 0 && ui_at.msg < c->nmsg ? ui_at.msg : 0;
        first = c->nmsg ? (float)c->msg[m].start_pair - 2.0f * c->sig.sps : 0.0f;
    } else first += ((float)(ui_at.zoom_last - ui_at.zoom_first) - span) / 2.0f;
    sig_set(first, span);
}

void sig_zoom_text(char *out, size_t cap)
{
    const uint32_t pairs = cap_pairs(ds_cap(ds_sel()));
    if (!ui_at.zoom_last || !pairs) { snprintf(out, cap, "all"); return; }
    const uint32_t span = ui_at.zoom_last - ui_at.zoom_first, t = (pairs * 10u + span / 2u) / span;
    if (t < 100u) snprintf(out, cap, "x%u.%u", (unsigned)(t / 10u), (unsigned)(t % 10u));
    else snprintf(out, cap, "x%u", (unsigned)((t + 5u) / 10u));
}

bool sig_zoom_deepest(void) { return ui_at.zoom_last && ui_at.zoom_last - ui_at.zoom_first <= 40u; }

void sig_pan(int cells, int width)
{
    if (!ui_at.zoom_last || width <= 0) return;
    const float span = (float)(ui_at.zoom_last - ui_at.zoom_first);
    sig_set((float)ui_at.zoom_first + (float)cells * span / (float)width, span);
}

/* ---- a finger or the mouse on the trace ------------------------------------ */

enum { GRAB_NONE = 0, GRAB_TRACE, GRAB_PAN, GRAB_ZOOM, GRAB_MAP, GRAB_SWEEP };
static struct {
    uint32_t id;                /* the capture it holds */
    uint8_t what;               /* GRAB_* */
    bool moved;
    int x0, y0, left, wide, two; /* pixels: where it landed, the trace, a drag that doubles the zoom */
    int lx;
    uint32_t lms;
    float first, span, at;      /* the window as it was; the pair it landed on */
    float vel;                  /* pairs a millisecond, for the glide */
} grab;

static uint32_t grab_id(void) { const ds_cap_t *c = ds_cap(ds_sel()); return c ? c->id : 0; }

bool sig_grab(const pane_trace_t *T, int px, int py, int cw, int ch)
{
    grab.what = GRAB_NONE;
    grab.vel = 0.0f;
    grab.moved = false;
    if (cw <= 0 || ch <= 0) return false;
    const int col = px / cw, row = py / ch;
    const ds_cap_t *c = ds_cap(ds_sel());
    if (!c || T->trace.w <= 0) return false;
    const bool map = ds_in(&T->bar, col, row);
    if (!map && !ds_in(&T->trace, col, row)) return false;
    uint32_t first, last;
    sig_window(c, &first, &last);
    grab.id = c->id;
    grab.x0 = grab.lx = px; grab.y0 = py;
    grab.left = T->trace.x * cw; grab.wide = T->trace.w * cw;
    grab.two = T->trace.h * ch / 4 > 3 * ch ? T->trace.h * ch / 4 : 3 * ch;
    grab.lms = lap_millis();
    grab.first = (float)first; grab.span = (float)(last - first);
    const float part = (float)(px - grab.left) / (float)grab.wide;
    if (map) {
        grab.at = part * (float)cap_pairs(c);
        grab.what = ui_at.zoom_last ? GRAB_MAP : GRAB_SWEEP;
        /* outside the window: it comes to the finger first */
        if (grab.what == GRAB_MAP && (grab.at < grab.first || grab.at > grab.first + grab.span)) {
            sig_set(grab.at - grab.span / 2.0f, grab.span);
            grab.first = (float)ui_at.zoom_first;
            grab.moved = true;
        }
        return true;
    }
    grab.at = grab.first + part * grab.span;
    grab.what = GRAB_TRACE;
    return true;
}

bool sig_drag(int px, int py)
{
    if (grab.what == GRAB_NONE) return false;
    if (grab.id != grab_id()) { grab.what = GRAB_NONE; return false; }
    const int dx = px - grab.x0, dy = py - grab.y0;
    const int ax = dx < 0 ? -dx : dx, ay = dy < 0 ? -dy : dy;
    const float per = 1.0f / (float)grab.wide;
    if (grab.what == GRAB_TRACE) {
        if (ax < 10 && ay < 10) return true;
        if (ax >= ay && !ui_at.zoom_last) { grab.what = GRAB_NONE; return false; }  /* all of it shows: the page's swipe */
        grab.what = ax >= ay ? GRAB_PAN : GRAB_ZOOM;
        /* from here, not from where it landed: no jump */
        grab.x0 = grab.lx = px; grab.y0 = py;
        grab.at = grab.first + (float)(px - grab.left) * per * grab.span;
        grab.moved = true;
        return true;
    }
    switch (grab.what) {
    case GRAB_PAN: {
        sig_set(grab.first - (float)dx * per * grab.span, grab.span);
        const uint32_t now = lap_millis(), dt = now - grab.lms;
        if (dt >= 15u) {
            const float v = (float)(grab.lx - px) * per * grab.span / (float)dt;
            grab.vel = grab.vel * 0.4f + v * 0.6f;
            grab.lx = px; grab.lms = now;
        }
        break;
    }
    case GRAB_ZOOM: {
        float span = grab.span * powf(2.0f, (float)dy / (float)grab.two);
        if (span < 32.0f) span = 32.0f;
        sig_set(grab.at - (float)(px - grab.left) * per * span, span);
        break;
    }
    case GRAB_MAP:
        if (ax >= 3) grab.moved = true;
        sig_set(grab.first + (float)dx * per * (float)cap_pairs(ds_cap(ds_sel())), grab.span);
        break;
    default: {              /* GRAB_SWEEP: the stretch between, and only that */
        if (ax < 10 && !grab.moved) return true;
        grab.moved = true;
        const float to = grab.at + (float)dx * per * (float)cap_pairs(ds_cap(ds_sel()));
        const float a = to < grab.at ? to : grab.at, z = to < grab.at ? grab.at : to;
        sig_zoom_to(a > 0.0f ? (uint32_t)a : 0u, z > 0.0f ? (uint32_t)z : 0u);
        break;
    }
    }
    return true;
}

bool sig_moved(void) { return grab.moved; }

bool sig_drop(void)
{
    const bool moved = grab.moved;
    if (grab.what != GRAB_PAN || lap_millis() - grab.lms > 120u) grab.vel = 0.0f;
    grab.what = GRAB_NONE;
    grab.lms = lap_millis();
    if (grab.vel != 0.0f) { grab.first = (float)ui_at.zoom_first; grab.span = (float)(ui_at.zoom_last - ui_at.zoom_first); }
    return moved;
}

void sig_glide(void)
{
    if (grab.what != GRAB_NONE || grab.vel == 0.0f) return;
    const uint32_t now = lap_millis();
    uint32_t dt = now - grab.lms;
    if (dt > 100u) dt = 100u;
    grab.lms = now;
    const float pairs = (float)cap_pairs(ds_cap(ds_sel()));
    if (grab.id != grab_id() || !ui_at.zoom_last || !dt) { if (dt) grab.vel = 0.0f; return; }
    grab.first += grab.vel * (float)dt;
    sig_set(grab.first, grab.span);
    grab.vel -= grab.vel * 3.0f * (float)dt / 1000.0f;
    /* slower than a pixel a frame, or at an end */
    if (fabsf(grab.vel) * (float)grab.wide < 0.02f * grab.span || grab.first <= 0.0f || grab.first >= pairs - grab.span) grab.vel = 0.0f;
}

/* Time under the trace: a tick and its time at round steps. */
static void time_ruler(int x, int y, int w, uint32_t first, uint32_t last, uint32_t rate)
{
    if (!rate || last <= first || w < 16) return;
    const float us = 1.0e6f / (float)rate, a = (float)first * us, span = (float)(last - first) * us;
    /* the smallest of 1, 2, 5 x 10^n that leaves a time room to stand */
    float step = 1.0f;
    for (int k = 0; step * (float)w / span < 11.0f && k < 24; k++) step *= k % 3 == 1 ? 2.5f : 2.0f;
    for (float t = floorf(a / step) * step; t < a + span; t += step) {
        const int cx = x + (int)((t - a) * (float)w / span);
        if (t < a || cx >= x + w) continue;
        char s[20];
        if (step >= 1000.0f) snprintf(s, sizeof(s), "%dms", (int)(t / 1000.0f + 0.5f));
        else if (step >= 100.0f) snprintf(s, sizeof(s), "%d.%dms", (int)(t + 0.5f) / 1000, (int)(t + 0.5f) % 1000 / 100);
        else if (step >= 10.0f) snprintf(s, sizeof(s), "%d.%02dms", (int)(t + 0.5f) / 1000, (int)(t + 0.5f) % 1000 / 10);
        else snprintf(s, sizeof(s), "%d.%03dms", (int)(t + 0.5f) / 1000, (int)(t + 0.5f) % 1000);
        lap_put_cell(cx, y, '|', DS_A(LAP_CYAN));
        if (cx + 1 + (int)strlen(s) <= x + w) ds_put(cx + 1, y, 12, DS_DIM, "%s", s);
    }
}

void pane_trace(pane_trace_t *T, int x, int y, int w, int trace_rows, int map_rows)
{
    const int ci = ds_sel();
    const ds_cap_t *c = ds_cap(ci);
    const bool tall = map_rows >= 2;
    T->trace = (ds_box_t){ x, y, w, trace_rows };
    T->bar = (ds_box_t){ x, y + trace_rows + (tall ? 2 : 1), w, tall ? map_rows : 1 };
    if (!c || w <= 0 || trace_rows <= 0) { T->trace.w = T->bar.w = 0; return; }
    const int kind = ui_prefs()->trace ? ui_prefs()->trace : DS_TR_ENV;
    view_cols = kind == DS_TR_WF ? ds_waterfall_cols(w, ui_prefs()->wf) : w * 2;
    sig_glide();
    uint32_t first, last;
    sig_window(c, &first, &last);
    if (kind == DS_TR_WF) ds_waterfall(x, y, w, trace_rows, ci, first, last, ui_prefs()->wf);
    else ds_trace(x, y, w, trace_rows, ci, first, last, kind, ui_at.msg);
    ds_bit_ruler(x, y + trace_rows, w, ci, first, last, ui_at.msg);
    /* where the window sits in the whole capture, messages marked */
    const uint32_t pairs = cap_pairs(c);
    if (!pairs || w < 4) return;
    if (tall) {
        time_ruler(x, y + trace_rows + 1, w, first, last, c->meta.rate_hz);
        if (ds_shape(x, T->bar.y, w, map_rows, ci, first, last)) return;
    }
    const int by = T->bar.y + T->bar.h - 1;
    const int a = (int)((uint64_t)first * (uint32_t)w / pairs), b = (int)((uint64_t)last * (uint32_t)w / pairs);
    for (int i = 0; i < w; i++) {
        const uint32_t p0 = (uint32_t)((uint64_t)i * pairs / (uint32_t)w);
        const uint32_t p1 = (uint32_t)((uint64_t)(i + 1) * pairs / (uint32_t)w);
        bool msg = false;
        for (int m = 0; m < c->nmsg && !msg; m++) msg = c->msg[m].start_pair < p1 && c->msg[m].end_pair > p0;
        const bool in = i >= a && i <= (b > a ? b - 1 : a);
        lap_put_cell(x + i, by, in ? (msg ? '#' : '=') : (msg ? ':' : '-'),
                     in ? DS_FRAME : msg ? DS_A(ds_mod_ink(c->sig.mod) & 7) : DS_FAINT);
    }
}

uint32_t pane_trace_pair(const pane_trace_t *T, int col)
{
    const ds_cap_t *c = ds_cap(ds_sel());
    if (!c || T->trace.w <= 0) return 0;
    uint32_t first, last;
    sig_window(c, &first, &last);
    if (col < T->trace.x) col = T->trace.x;
    if (col >= T->trace.x + T->trace.w) col = T->trace.x + T->trace.w - 1;
    return first + (uint32_t)((uint64_t)(last - first) * (uint32_t)(col - T->trace.x) / (uint32_t)T->trace.w);
}

int pane_trace_msg(const pane_trace_t *T, int col)
{
    const ds_cap_t *c = ds_cap(ds_sel());
    if (!c) return -1;
    const uint32_t pair = pane_trace_pair(T, col);
    for (int m = 0; m < c->nmsg; m++)
        if (pair >= c->msg[m].start_pair && pair < c->msg[m].end_pair) return m;
    return -1;
}

static const char *trace_name(void)
{
    const uint8_t t = ui_prefs()->trace;
    if (t != DS_TR_WF) return ds_trace_name(t);
    return ui_prefs()->wf == DS_WF_DOTS ? "WATERFALL DOTS" : "WATERFALL HQ";
}

const char *pane_trace_title(void)
{
    static char title[48];
    const ds_cap_t *c = ds_cap(ds_sel());
    if (!c) { snprintf(title, sizeof(title), "%s", trace_name()); return title; }
    uint32_t first, last;
    sig_window(c, &first, &last);
    char in[16] = "";
    sig_zoom_text(in, sizeof(in));
    snprintf(title, sizeof(title), "%s  %s%s%s .. %s", trace_name(), ui_at.zoom_last ? in : "", ui_at.zoom_last ? "  " : "",
             ds_dur(first, c->meta.rate_hz), ds_dur(last, c->meta.rate_hz));
    return title;
}

void pane_signal_title(int x, int y, int w)
{
    const ds_cap_t *c = ds_cap(ds_sel());
    if (!c || w <= 0) return;
    const int x1 = x + w;
    int xx = x;
    /* the given name already carries the number ("433.92 #3") until renamed */
    if (!strchr(c->name, '#')) xx += ds_put(xx, y, w, DS_DIM, "#%lu ", (unsigned long)c->id);
    xx += ds_put(xx, y, x1 - xx, DS_TEXT, "%s ", c->name);
    xx += ds_put(xx, y, x1 - xx, DS_VALUE, "%s ", ds_mhz(c->meta.center_hz + (uint64_t)(int32_t)c->sig.offset_hz));
    if (c->stage == DS_ST_DONE)
        ds_put(xx, y, x1 - xx, DS_A(ds_mod_ink(c->sig.mod)), "%s %s  %lu bits  %u msg", ds_mod_name(c->sig.mod),
               ds_baud(c->sig.baud), (unsigned long)c->nraw, (unsigned)c->nmsg);
    else ds_put(xx, y, x1 - xx, c->stage == DS_ST_FAILED ? DS_WARN : DS_DIM, "%s", ds_stage_name(c->stage));
}

int pane_estimate(const ds_cap_t *c, int x, int y, int w, int h, bool grid)
{
    if (!c || w <= 0 || h <= 0) return 0;
    const ds_proto_t *p = ds_proto(c->proto);
    char v[12][24];
    const char *k[12];
    uint8_t ink[12];
    bool hand[12];
    int n = 0;
#define KV(key, ik, hd, ...) do { if (n < 12) { k[n] = key; ink[n] = ik; hand[n] = hd; snprintf(v[n], sizeof(v[n]), __VA_ARGS__); n++; } } while (0)
    KV("MOD", ds_mod_ink(c->sig.mod), c->over.mod != 0, "%s", ds_mod_name(c->sig.mod));
    if (c->sig.mod == LAP_SIG_CHIRP) {
        KV("SF", LAP_YELLOW | LAP_BRIGHT, false, "%u", (unsigned)c->sig.chirp_sf);
        KV("BW", LAP_YELLOW | LAP_BRIGHT, false, "%s", ds_hzs(c->sig.chirp_bw_hz, false));
        KV("SWEEP", LAP_YELLOW | LAP_BRIGHT, false, "%s", c->sig.chirp_up ? "up" : "down");
    } else {
        KV("RATE", LAP_YELLOW | LAP_BRIGHT, c->over.baud > 0.0f, "%s Bd", ds_baud(c->sig.baud));
        if (c->sig.mod == LAP_SIG_FSK) KV("DEV", LAP_YELLOW | LAP_BRIGHT, false, "%s", ds_hzs(c->sig.deviation_hz, false));
        KV("OFFSET", LAP_YELLOW | LAP_BRIGHT, false, "%s", ds_hzs(c->sig.offset_hz, true));
        KV("GLITCH", LAP_YELLOW | LAP_BRIGHT, c->over.tolerance != 0, "%u", (unsigned)c->sig.tolerance);
        KV("CODING", LAP_CYAN | LAP_BRIGHT, p && p->chain_pick >= 0, "%.10s", p ? p->chain.name : "-");
    }
    KV("SNR", LAP_GREEN | LAP_BRIGHT, false, "%d dB", (int)(c->sig.snr_db + 0.5f));
    const bool clip = (c->meta.flags & LAP_BURST_CLIPPED) != 0;
    KV("PEAK", clip ? (LAP_RED | LAP_BRIGHT) : (LAP_GREEN | LAP_BRIGHT), false, "%s%s", ds_db(c->meta.peak_tenths_dbfs), clip ? " CLIP" : "");
    KV("LONG", LAP_WHITE | LAP_BRIGHT, false, "%s", ds_dur(c->meta.pairs, c->meta.rate_hz));
    KV("PROTO", LAP_CYAN | LAP_BRIGHT, false, "%.15s", p ? p->name : "-");
#undef KV
    int rows = 0;
    if (grid) {
        const int cols = w >= 66 ? 3 : 2, cw = w / cols;
        for (int i = 0; i < n; i++) {
            const int row = i / cols, col = i % cols;
            if (row >= h) break;
            const int xx = x + col * cw;
            const int kw = (int)strlen(k[i]) + 1;
            /* the last item of the grid may run to the end of its row */
            const int iw = i == n - 1 ? x + w - xx : cw - 1;
            ds_put(xx, y + row, iw, DS_DIM, "%s", k[i]);
            ds_put(xx + kw, y + row, iw - kw, DS_A(ink[i]), "%s%s", v[i], hand[i] ? "*" : "");
            rows = row + 1;
        }
        return rows;
    }
    /* flowing: KEY value  KEY value ... wrapping at w */
    int cx = x, row = 0;
    for (int i = 0; i < n; i++) {
        const int iw = (int)strlen(k[i]) + 1 + (int)strlen(v[i]) + (hand[i] ? 1 : 0);
        if (cx > x && cx + iw > x + w) { cx = x; row++; }
        if (row >= h) break;
        cx += ds_put(cx, y + row, x + w - cx, DS_DIM, "%s ", k[i]);
        cx += ds_put(cx, y + row, x + w - cx, DS_A(ink[i]), "%s%s", v[i], hand[i] ? "*" : "");
        cx += 2;
        rows = row + 1;
    }
    return rows;
}

/* The pulses of a capture in microseconds, + high and - low, from where its
   bits start; kept while it stays the same. */
#define PULSES_MAX 1024
static struct { uint32_t id, nraw, rate; float sps; int n; int32_t most, us[PULSES_MAX]; } pulses;

static void pulses_of(const ds_cap_t *c)
{
    if (pulses.id == c->id && pulses.nraw == c->nraw && pulses.rate == c->meta.rate_hz && pulses.sps == c->sig.sps) return;
    pulses.id = c->id; pulses.nraw = c->nraw; pulses.rate = c->meta.rate_hz; pulses.sps = c->sig.sps;
    pulses.n = 0;
    if (!c->raw || !c->raw_pair || !c->meta.rate_hz) return;
    for (int m = 0; m < c->nmsg; m++) {
        const lap_sig_msg_t *g = &c->msg[m];
        const uint32_t end = g->first_bit + g->nbits;
        if (end > c->nraw) break;
        for (uint32_t b = g->first_bit; b < end && pulses.n < PULSES_MAX; ) {
            uint32_t e = b + 1u;
            while (e < end && c->raw[e] == c->raw[b]) e++;
            const uint32_t to = e < end ? c->raw_pair[e] : g->end_pair;
            if (to > c->raw_pair[b]) {
                const int32_t us = (int32_t)((uint64_t)(to - c->raw_pair[b]) * 1000000u / c->meta.rate_hz);
                pulses.us[pulses.n++] = c->raw[b] ? us : -us;
            }
            b = e;
        }
    }
    pulses.most = ds_heaps_span(pulses.us, pulses.n);
}

bool pane_pulses(const ds_cap_t *c, int x, int y, int w, int h)
{
    if (!c || c->stage != DS_ST_DONE || h < 6 || w < 30) return false;
    if (c->sig.mod != LAP_SIG_OOK && c->sig.mod != LAP_SIG_ASK && c->sig.mod != LAP_SIG_FSK) return false;
    pulses_of(c);
    if (pulses.n < 3 || !pulses.most) return false;
    lap_hline(x, y, w, '-', DS_FAINT);
    const int k = ds_put(x + 1, y, w - 2, DS_FRAME, " PULSES ");
    ds_put(x + 1 + k, y, w - 2 - k, DS_DIM, "%d%s ", pulses.n, pulses.n == PULSES_MAX ? "+" : "");
    ds_heaps(x, y + 1, w, h - 1, pulses.us, pulses.n, pulses.most, c->sig.sps * 1.0e6f / (float)c->meta.rate_hz, c->sig.mod != LAP_SIG_FSK);
    return true;
}

void pane_messages(pane_msgs_t *M, const ds_cap_t *c, int x, int y, int w, int h, bool chips)
{
    M->rows = (ds_box_t){ x, y, w, h };
    M->chips = chips;
    M->n = 0;
    if (!c || w <= 0 || h <= 0) return;
    const uint8_t ink = ds_mod_ink(c->sig.mod);
    if (M->of != c->id) { M->of = c->id; M->top = 0; ui_list_stop(&M->drag); }
    if (!chips) {
        const int all = c->nmsg < DS_MSG_MAX ? c->nmsg : DS_MSG_MAX;
        bool moving;
        const int on = ui_list_finger(&M->drag, &M->rows, all, &M->top, false, &moving);
        if (on >= 0) ui_at.msg = on;
        else if (ui_list_follow(&M->drag, ui_at.msg, moving) && ui_at.msg >= 0) {
            if (ui_at.msg < M->top) M->top = ui_at.msg;
            if (ui_at.msg >= M->top + h) M->top = ui_at.msg - h + 1;
        }
        if (M->top > all - h) M->top = all - h;
        if (M->top < 0) M->top = 0;
        for (int k = 0; k < h && M->top + k < all; k++) {
            const int r = M->top + k;
            const lap_sig_msg_t *g = &c->msg[r];
            const bool sel = r == ui_at.msg;
            const int ok = c->crc_ok[r];
            char line[64];
            snprintf(line, sizeof(line), "%2d %8s %5lu raw %4u bits %-3s", r + 1, ds_dur(g->start_pair, c->meta.rate_hz),
                     (unsigned long)g->nbits, (unsigned)c->dlen[r], ok == 1 ? "ok" : ok == 0 ? "BAD" : "");
            const int used = ds_put(x, y + k, w, sel ? LAP_ATTR(LAP_BLACK, ink) : DS_A(ink), "%s", line);
            if (c->same_as[r] != r && used + 12 <= w)
                ds_put(x + used, y + k, w - used, sel ? LAP_ATTR(LAP_BLACK, ink) : DS_FAINT, " same as %d", c->same_as[r] + 1);
            M->cx[r] = (int16_t)x; M->cy[r] = (int16_t)(y + k); M->cw[r] = (int16_t)w;
            M->n = r + 1;
        }
        return;
    }
    /* chips: MSG [1 64b ok] [2 64b ok] [3 =1] ... */
    int cx = x + ds_put(x, y, w, DS_DIM, "MSG "), row = 0;
    for (int m = 0; m < c->nmsg && m < DS_MSG_MAX; m++) {
        char chip[24];
        if (c->same_as[m] != m) snprintf(chip, sizeof(chip), " %d=%d ", m + 1, c->same_as[m] + 1);
        else snprintf(chip, sizeof(chip), " %d %ub%s ", m + 1, (unsigned)c->dlen[m],
                      c->crc_ok[m] == 1 ? " ok" : c->crc_ok[m] == 0 ? " !!" : "");
        const int cw = (int)strlen(chip);
        if (cx + cw > x + w) { cx = x + 4; row++; }
        if (row >= h) break;
        const bool sel = m == ui_at.msg;
        const uint8_t a = sel ? LAP_ATTR(LAP_BLACK, ink) : c->same_as[m] != m ? DS_FAINT
                        : c->crc_ok[m] == 0 ? DS_ALARM : DS_A(ink);
        ds_put(cx, y + row, cw, a, "%s", chip);
        M->cx[m] = (int16_t)cx; M->cy[m] = (int16_t)(y + row); M->cw[m] = (int16_t)cw;
        M->n = m + 1;
        cx += cw + 1;
    }
    int fc, fr;
    if (ui_finger_over(&M->drag, &M->rows, &fc, &fr)) { const int m = pane_messages_hit(M, fc, fr); if (m >= 0) ui_at.msg = m; }
}

int pane_messages_hit(const pane_msgs_t *M, int col, int row)
{
    if (!ds_in(&M->rows, col, row)) return -1;
    for (int m = M->chips ? 0 : M->top; m < M->n; m++)
        if (row == M->cy[m] && col >= M->cx[m] && col < M->cx[m] + M->cw[m]) return m;
    return -1;
}

/* ---- the protocol table ---------------------------------------------------- */

void pane_table_title(int x, int y, int w)
{
    const int p = ui_cap_proto();
    const ds_proto_t *pr = ds_proto(p);
    if (!pr || w <= 0) return;
    const int x1 = x + w;
    int xx = x + ds_put(x, y, w, DS_TEXT, "%s ", pr->name);
    xx += ds_put(xx, y, x1 - xx, DS_A(ds_mod_ink(pr->mod)), "%s %s ", ds_mod_name(pr->mod), ds_baud(pr->baud));
    xx += ds_put(xx, y, x1 - xx, DS_A(LAP_CYAN | LAP_BRIGHT), "%s ", pr->chain.name);
    ds_put(xx, y, x1 - xx, DS_DIM, "%d rows %d fields", ds_proto_rows(p), pr->nfield);
}

static ds_bitview_t bitview(const uint8_t *diff, uint32_t ndiff)
{
    ds_bitview_t v;
    memset(&v, 0, sizeof(v));
    v.view = ui_prefs()->view;
    v.col0 = ui_at.col0;
    v.cursor = ui_at.cursor;
    v.diff = ui_prefs()->diff ? diff : NULL;
    v.ndiff = ndiff;
    v.pick = ui_at.field;
    if (ui_at.anchor >= 0 && ui_at.cursor >= 0) {
        const int bpc = ds_bits_per_cell(v.view);
        v.marking = true;
        v.mark_a = (uint32_t)(ui_at.anchor < ui_at.cursor ? ui_at.anchor : ui_at.cursor);
        v.mark_b = (uint32_t)(ui_at.anchor < ui_at.cursor ? ui_at.cursor : ui_at.anchor) + (uint32_t)bpc - 1u;
    }
    return v;
}

static void keep_cursor_in_view(int cells)
{
    const uint32_t bpc = (uint32_t)ds_bits_per_cell(ui_prefs()->view);
    if (ui_at.cursor < 0 || cells <= 0) return;
    const uint32_t cur = (uint32_t)ui_at.cursor;
    if (cur < ui_at.col0) ui_at.col0 = cur - cur % bpc;
    if (cur >= ui_at.col0 + (uint32_t)cells * bpc) ui_at.col0 = cur - (uint32_t)(cells - 1) * bpc - cur % bpc;
}

void pane_table(pane_table_t *T, int x, int y, int w, int h)
{
    const int p = ui_cap_proto();
    const ds_proto_t *pr = ds_proto(p);
    T->rows.w = T->bits.w = 0;
    T->band_y = -1;
    if (!pr || w < 12 || h < 2) return;
    const int rows = ds_proto_rows(p);
    T->lab = w >= 50 ? 6 : 5;
    const int crcw = 3;
    const int bx = x + T->lab, bw = w - T->lab - crcw;
    T->band_y = y;
    T->rows = (ds_box_t){ x, y + 1, w, h - 1 };
    T->bits = (ds_box_t){ bx, y + 1, bw, h - 1 };
    const int by = y + 1, bh = h - 1;
    if (ui_at.row >= rows) ui_at.row = rows ? rows - 1 : 0;
    const int smax = rows > bh ? rows - bh : 0;
    bool moving;
    const int on = ui_list_finger(&T->drag, &T->rows, rows, &ui_at.top, T->still, &moving);
    if (on >= 0 && on != ui_at.row) tbl_pick(on, -1);
    if (ui_list_follow(&T->drag, ui_at.row, moving)) {
        if (ui_at.row < ui_at.top) ui_at.top = ui_at.row;
        if (ui_at.row >= ui_at.top + bh) ui_at.top = ui_at.row - bh + 1;
    }
    if (ui_at.top > smax) ui_at.top = smax;
    if (ui_at.top < 0) ui_at.top = 0;
    keep_cursor_in_view(bw);
    /* on a wide pane the check (and the time it was heard) follows the
       longest row instead of hugging the far edge */
    const int bpc = ds_bits_per_cell(ui_prefs()->view);
    int cells = 0;
    for (int k = 0; k < rows; k++) {
        int c, m;
        if (!ds_proto_row(p, k, &c, &m)) continue;
        const uint8_t *tmp;
        const uint32_t end = ds_msg_bits(c, m, &tmp) + ds_proto_align(p, k);
        const int cl = end > ui_at.col0 ? (int)((end - ui_at.col0 + (uint32_t)bpc - 1) / (uint32_t)bpc) : 0;
        if (cl > cells) cells = cl;
    }
    int okx = x + w - crcw + 1;
    bool clock = false;
    if (cells + 4 < bw) {
        okx = bx + cells + 2;
        clock = okx + 3 + 9 <= x + w;
    }
    static uint8_t diff[DS_BIT_MAX];
    ds_bitview_t v = bitview(diff, 0);
    ds_field_band(bx, T->band_y, bw, pr, ds_proto_align(p, ui_at.row), &v);
    ds_put(x, T->band_y, T->lab, DS_FAINT, "%s", ui_at.col0 ? "<<" : "");
    for (int r = 0; r < bh && ui_at.top + r < rows; r++) {
        const int k = ui_at.top + r;
        int c, m;
        if (!ds_proto_row(p, k, &c, &m)) continue;
        const ds_cap_t *cp = ds_cap(c);
        const uint8_t *bits;
        const uint32_t n = ds_msg_bits(c, m, &bits);
        const uint32_t nd = ds_proto_diff(p, k, diff, sizeof(diff));
        const bool sel = k == ui_at.row;
        v = bitview(diff, nd);
        if (!sel) { v.cursor = -1; v.marking = false; }
        ds_put(x, by + r, T->lab, sel ? DS_INV(LAP_CYAN | LAP_BRIGHT) : (k == pr->ref ? DS_A(LAP_CYAN) : DS_DIM),
               "%lu.%-*d", (unsigned long)cp->id, T->lab - 3, m + 1);
        const uint32_t al = ds_proto_align(p, k);
        const uint32_t end = ds_bits_row(bx, by + r, bw, bits, n, al, pr, &v);
        if (end < n + al) lap_put_cell(bx + bw - 1, by + r, '>', DS_FAINT);
        const int ok = m < DS_MSG_MAX ? cp->crc_ok[m] : -1;
        if (ok >= 0) ds_put(okx, by + r, 2, ok ? DS_GOOD : DS_ALARM, "%s", ok ? "ok" : "!!");
        if (clock && cp->clock[0]) ds_put(okx + 3, by + r, x + w - okx - 3, DS_FAINT, " %s", cp->clock);
    }
}

int tbl_field_at_cursor(void)
{
    const int p = ui_cap_proto();
    const ds_proto_t *pr = ds_proto(p);
    if (!pr || ui_at.cursor < 0) return -1;
    const int32_t b = ui_at.cursor - (int32_t)ds_proto_align(p, ui_at.row);
    return b >= 0 ? ds_field_at(pr, (uint32_t)b) : -1;
}

void pane_field_line(int x, int y, int w)
{
    const int p = ui_cap_proto();
    const ds_proto_t *pr = ds_proto(p);
    int c, m;
    if (!pr || w <= 0 || !ds_proto_row(p, ui_at.row, &c, &m) || ui_at.cursor < 0) return;
    const int x1 = x + w;
    const int32_t b = ui_at.cursor - (int32_t)ds_proto_align(p, ui_at.row);
    const int f = tbl_field_at_cursor();
    if (ui_at.anchor >= 0) {
        const int32_t n = (ui_at.cursor > ui_at.anchor ? ui_at.cursor - ui_at.anchor : ui_at.anchor - ui_at.cursor) +
                          ds_bits_per_cell(ui_prefs()->view);
        ds_put(x, y, w, DS_A(LAP_MAGENTA | LAP_BRIGHT), "marking %ld bits: move to the end, FIELD again (BACK drops it)", (long)n);
        return;
    }
    if (f < 0) { ds_put(x, y, w, DS_FAINT, "bit %ld: no field here, FIELD marks one", (long)(b >= 0 ? b : 0)); return; }
    const lap_sig_field_t *fd = &pr->field[f];
    const uint64_t val = ds_field_value(p, f, ui_at.row);
    int xx = x + ds_put(x, y, w, DS_A(ds_field_ink(fd->type)), "%s ", ds_field_label(pr, f));
    xx += ds_put(xx, y, x1 - xx, DS_DIM, "bits %u-%u ", (unsigned)fd->start, (unsigned)fd->end - 1);
    if (fd->end - fd->start <= 32) xx += ds_put(xx, y, x1 - xx, DS_VALUE, "= %lu (0x%lx) ", (unsigned long)val, (unsigned long)val);
    if (fd->type == LAP_SIG_F_CHECKSUM && fd->crc >= 0 && fd->crc < LAP_SIG_NCRC)
        ds_put(xx, y, x1 - xx, DS_DIM, "%s", LAP_SIG_CRCS[fd->crc].name);
    else if (pr->manual & (1u << f)) ds_put(xx, y, x1 - xx, DS_FAINT, "set by hand");
}

void field_text(const lap_sig_field_t *fd, const uint8_t *bits, uint32_t n, uint64_t value, char *out, size_t cap)
{
    if (!cap) return;
    out[0] = 0;
    if (!bits || fd->end > n || fd->end <= fd->start) { snprintf(out, cap, "-"); return; }
    const uint32_t w = (uint32_t)(fd->end - fd->start);
    switch (fd->show) {
    case LAP_SIG_SHOW_DEC:
        if (w <= 32) { snprintf(out, cap, "%lu", (unsigned long)value); return; }
        break;
    case LAP_SIG_SHOW_ASCII: lap_sig_ascii(bits + fd->start, w, out, (uint32_t)cap); return;
    case LAP_SIG_SHOW_BIT: {
        size_t i = 0;
        for (; i < w && i + 1 < cap; i++) out[i] = bits[fd->start + i] ? '1' : '0';
        out[i] = 0;
        return;
    }
    default: break;
    }
    lap_sig_hex(bits + fd->start, w, out, (uint32_t)cap);
}

/* where pane_row_fields put its lines */
static ds_box_t rf_box;
static int rf_first;

void pane_row_fields(int x, int y, int w, int h)
{
    const int p = ui_cap_proto();
    const ds_proto_t *pr = ds_proto(p);
    int c, m;
    rf_box = (ds_box_t){ 0, 0, 0, 0 };
    if (!pr || w < 20 || h < 2 || !ds_proto_row(p, ui_at.row, &c, &m)) return;
    const ds_cap_t *cp = ds_cap(c);
    const uint8_t *bits;
    const uint32_t n = ds_msg_bits(c, m, &bits);
    lap_hline(x, y, w, '-', DS_FAINT);
    ds_put(x + 1, y, w - 2, DS_FRAME, " ROW %lu.%d ", cp ? (unsigned long)cp->id : 0ul, m + 1);
    const int rows = h - 1;
    if (!pr->nfield) { ds_put(x + 1, y + 1, w - 2, DS_FAINT, "no fields yet: FIELD marks one"); return; }
    int nw = 6;
    for (int f = 0; f < pr->nfield; f++) { const int l = (int)strlen(ds_field_label(pr, f)); if (l > nw) nw = l; }
    if (nw > 12) nw = 12;
    static ds_drag_t drag;
    const ds_box_t box = { x, y + 1, w, rows };
    bool moving;
    const int on = ui_list_finger(&drag, &box, pr->nfield, &rf_first, false, &moving);
    if (on >= 0) ui_at.field = on;
    else if (ui_list_follow(&drag, ui_at.field, moving) && ui_at.field >= 0) {
        if (ui_at.field < rf_first) rf_first = ui_at.field;
        if (ui_at.field >= rf_first + rows) rf_first = ui_at.field - rows + 1;
    }
    if (rf_first > pr->nfield - rows) rf_first = pr->nfield - rows;
    if (rf_first < 0) rf_first = 0;
    const int vx = x + 2 + nw + 1 + 8;
    int shown = 0;
    for (int i = 0; i < rows && rf_first + i < pr->nfield; i++) {
        const int f = rf_first + i, r = y + 1 + i;
        const lap_sig_field_t *fd = &pr->field[f];
        const uint8_t ink = ds_field_ink(fd->type);
        const bool pick = f == ui_at.field;
        if (pick) lap_hline(x, r, w, ' ', DS_PICKED);
        lap_put_cell(x, r, '|', pick ? LAP_ATTR(ink, LAP_BLUE) : DS_A(ink));
        ds_put(x + 2, r, nw, pick ? LAP_ATTR(LAP_WHITE | LAP_BRIGHT, LAP_BLUE) : DS_A(ink), "%s", ds_field_label(pr, f));
        ds_put(x + 3 + nw, r, 7, pick ? DS_PICKED : DS_DIM, "%u-%u", (unsigned)fd->start, (unsigned)fd->end - 1);
        char val[48];
        field_text(fd, bits, n, ds_field_value(p, f, ui_at.row), val, sizeof(val));
        const int okw = fd->type == LAP_SIG_F_CHECKSUM ? 3 : 0;
        ds_put(vx, r, x + w - vx - okw, pick ? LAP_ATTR(LAP_YELLOW | LAP_BRIGHT, LAP_BLUE) : DS_VALUE, "%s", val);
        if (okw && m < DS_MSG_MAX && cp && cp->crc_ok[m] >= 0)
            ds_put_r(x + w, r, okw, cp->crc_ok[m] ? DS_GOOD : DS_ALARM, " %s", cp->crc_ok[m] ? "ok" : "!!");
        shown = i + 1;
    }
    rf_box = (ds_box_t){ x, y + 1, w, shown };
}

int pane_row_bytes(int x, int y, int w, int h)
{
    const int p = ui_cap_proto();
    const ds_proto_t *pr = ds_proto(p);
    int c, m;
    if (!pr || w < 24 || h < 2 || !ds_proto_row(p, ui_at.row, &c, &m)) return 0;
    const ds_cap_t *cp = ds_cap(c);
    const uint8_t *bits;
    const uint32_t n = ds_msg_bits(c, m, &bits);
    const uint32_t nbytes = (n + 7u) / 8u;
    if (!nbytes) return 0;
    /* "0000 " then "xx " a byte, then a column of what they spell */
    int per = (w - 5) / 4;
    if (per > 16) per = 16;
    lap_hline(x, y, w, '-', DS_FAINT);
    ds_put(x + 1, y, w - 2, DS_FRAME, " ROW %lu.%d AS BYTES ", cp ? (unsigned long)cp->id : 0ul, m + 1);
    ds_put_r(x + w - 1, y, 12, DS_FAINT, " %lu bytes ", (unsigned long)nbytes);
    int r = 1;
    for (uint32_t b0 = 0; b0 < nbytes && r < h; b0 += (uint32_t)per, r++) {
        ds_put(x, y + r, 4, DS_FAINT, "%04lx", (unsigned long)b0);
        const int tx = x + 5 + per * 3;
        for (int k = 0; k < per && b0 + (uint32_t)k < nbytes; k++) {
            const uint32_t at = (b0 + (uint32_t)k) * 8u;
            unsigned v = 0, nb = 0;
            for (uint32_t i = at; i < at + 8u && i < n; i++, nb++) v = (v << 1) | (bits[i] & 1u);
            v <<= 8u - nb;                          /* a short last byte reads from its top bit */
            const int f = ds_field_at(pr, at);
            ds_put(x + 5 + k * 3, y + r, 2, f >= 0 ? DS_A(ds_field_ink(pr->field[f].type)) : DS_TEXT, "%02x", v);
            const bool print = v >= 32u && v < 127u;
            lap_put_cell(tx + k, y + r, print ? (char)v : '.', print ? DS_TEXT : DS_FAINT);
        }
    }
    return r;
}

int pane_row_fields_hit(int col, int row)
{
    if (!ds_in(&rf_box, col, row)) return -1;
    return rf_first + (row - rf_box.y);
}

int32_t pane_table_bit(const pane_table_t *T, int col)
{
    if (T->bits.w <= 0) return -1;
    if (col < T->bits.x) col = T->bits.x;
    if (col >= T->bits.x + T->bits.w) col = T->bits.x + T->bits.w - 1;
    return (int32_t)(ui_at.col0 + (uint32_t)((col - T->bits.x) * ds_bits_per_cell(ui_prefs()->view)));
}

bool pane_table_hit(const pane_table_t *T, int col, int row, int *r, int32_t *bit)
{
    if (!ds_in(&T->rows, col, row)) return false;
    const int k = ui_at.top + (row - T->rows.y);
    *r = k < ds_proto_rows(ui_cap_proto()) ? k : -1;
    *bit = ds_in(&T->bits, col, row) ? pane_table_bit(T, col) : -1;
    return true;
}

int pane_band_hit(const pane_table_t *T, int col, int row)
{
    if (T->band_y < 0 || row != T->band_y || col < T->bits.x || col >= T->bits.x + T->bits.w) return -2;
    const int p = ui_cap_proto();
    const ds_proto_t *pr = ds_proto(p);
    const uint32_t a = (uint32_t)pane_table_bit(T, col);
    const uint32_t al = ds_proto_align(p, ui_at.row);
    return a >= al ? ds_field_at(pr, a - al) : -1;
}

void tbl_move(int drow, int dbits)
{
    const int p = ui_cap_proto();
    if (p < 0) return;
    const int rows = ds_proto_rows(p);
    if (!rows) return;
    ui_at.row += drow;
    if (ui_at.row < 0) ui_at.row = 0;
    if (ui_at.row >= rows) ui_at.row = rows - 1;
    int c, m;
    if (!ds_proto_row(p, ui_at.row, &c, &m)) return;
    const uint8_t *bits;
    const uint32_t n = ds_msg_bits(c, m, &bits) + ds_proto_align(p, ui_at.row);
    if (ui_at.cursor < 0) ui_at.cursor = (int32_t)ds_proto_align(p, ui_at.row);
    ui_at.cursor += dbits;
    if (ui_at.cursor < 0) ui_at.cursor = 0;
    if (n && (uint32_t)ui_at.cursor >= n) ui_at.cursor = (int32_t)n - 1;
    if (drow && c != ds_sel()) ds_select(c);
    ui_at.msg = m;
}

void tbl_pick(int r, int32_t bit)
{
    const int p = ui_cap_proto();
    int c, m;
    if (p < 0 || r < 0 || !ds_proto_row(p, r, &c, &m)) return;
    if (r != ui_at.row) ui_at.anchor = -1;
    ui_at.row = r;
    if (c != ds_sel()) ds_select(c);
    ui_at.msg = m;
    if (bit >= 0) ui_at.cursor = bit;
}

void tbl_make_field(int32_t from, int32_t to)
{
    const int p = ui_cap_proto();
    if (p < 0) return;
    const int32_t al = (int32_t)ds_proto_align(p, ui_at.row);
    int32_t s = (from < to ? from : to) - al;
    int32_t e = (from < to ? to : from) - al + ds_bits_per_cell(ui_prefs()->view);
    if (s < 0) s = 0;
    ui_at.anchor = -1;
    if (e <= s) return;
    const int f = ds_field_add(p, LAP_SIG_F_CUSTOM, (uint16_t)s, (uint16_t)e);
    if (f >= 0) { ui_at.field = f; ui_field_type(p, f); }
}

void tbl_field_key(void)
{
    const int p = ui_cap_proto();
    if (p < 0 || ui_at.cursor < 0) return;
    if (ui_at.anchor >= 0) { tbl_make_field(ui_at.anchor, ui_at.cursor); return; }
    const int f = tbl_field_at_cursor();
    if (f >= 0 && f == ui_at.field) { ui_field_type(p, f); return; }
    if (f >= 0) { ui_at.field = f; return; }
    ui_at.anchor = ui_at.cursor;
}

/* In how many rows each aligned bit differs from the row they are compared
   with; counted again when the table changes, and once a second. */
static struct { int p, rows, ref; uint32_t n, ms; uint16_t moved[DS_BIT_MAX]; } moves;

bool pane_moves(int x, int y, int w, int h)
{
    const int p = ui_cap_proto();
    const ds_proto_t *pr = ds_proto(p);
    const int rows = ds_proto_rows(p);
    if (!pr || rows < 2 || h < 4 || w < 24) return false;
    if (!moves.ms || moves.p != p || moves.rows != rows || moves.ref != pr->ref || lap_millis() - moves.ms > 1000u) {
        static uint8_t mask[DS_BIT_MAX];
        moves.p = p; moves.rows = rows; moves.ref = pr->ref;
        moves.ms = lap_millis() | 1u;
        moves.n = 0;
        memset(moves.moved, 0, sizeof(moves.moved));
        const int most = rows < 200 ? rows : 200;       /* the newest are the ones on show */
        for (int k = 0; k < most; k++) {
            uint32_t n = ds_proto_diff(p, k, mask, sizeof(mask));
            if (n > DS_BIT_MAX) n = DS_BIT_MAX;
            int c, m;
            const uint8_t *bits;
            if (ds_proto_row(p, k, &c, &m)) {
                uint32_t end = ds_msg_bits(c, m, &bits) + ds_proto_align(p, k);
                if (end > DS_BIT_MAX) end = DS_BIT_MAX;
                if (end > moves.n) moves.n = end;
            }
            for (uint32_t b = 0; b < n; b++) moves.moved[b] = (uint16_t)(moves.moved[b] + (mask[b] ? 1u : 0u));
        }
    }
    if (!moves.n) return false;
    uint32_t live = 0;
    int top = 1;
    for (uint32_t b = 0; b < moves.n; b++) { live += moves.moved[b] != 0; if (moves.moved[b] > top) top = moves.moved[b]; }
    lap_hline(x, y, w, '-', DS_FAINT);
    const int k = ds_put(x + 1, y, w - 2, DS_FRAME, " WHAT MOVES ");
    ds_put(x + 1 + k, y, w - 2 - k, DS_DIM, "%lu of %lu bits over %d rows ", (unsigned long)live, (unsigned long)moves.n, rows);
    /* the bars, then the fields they stand over */
    const uint32_t al = ds_proto_align(p, pr->ref >= 0 ? pr->ref : 0);
    ds_moves(x, y + 1, w, h - 2, moves.moved, moves.n, top, pr, al, ui_at.cursor);
    int right = x;
    for (int f = 0; f < pr->nfield; f++) {
        const lap_sig_field_t *fd = &pr->field[f];
        const int a = x + (int)((uint64_t)(fd->start + al) * (uint32_t)w / moves.n);
        const int b = x + (int)((uint64_t)(fd->end + al) * (uint32_t)w / moves.n);
        if (a < right || a >= x + w) continue;
        right = a + ds_put(a, y + h - 1, (b < x + w ? b : x + w) - a, DS_A(ds_field_ink(fd->type)), "|%s", ds_field_label(pr, f));
    }
    return true;
}

/* The capture and message of the picked row, and the pairs around it. */
static bool row_burst(int *c, int *m, uint32_t *a, uint32_t *b)
{
    if (!ds_proto_row(ui_cap_proto(), ui_at.row, c, m)) return false;
    const ds_cap_t *cp = ds_cap(*c);
    if (!cp || *m < 0 || *m >= cp->nmsg) return false;
    const lap_sig_msg_t *g = &cp->msg[*m];
    const uint32_t pad = (g->end_pair - g->start_pair) / 32u + 4u, pairs = cap_pairs(cp);
    *a = g->start_pair > pad ? g->start_pair - pad : 0u;
    *b = g->end_pair + pad < pairs ? g->end_pair + pad : pairs;
    return *a < *b;
}

bool pane_row_signal(int x, int y, int w, int h)
{
    int c, m;
    uint32_t a, b;
    if (h < 5 || w < 24 || !row_burst(&c, &m, &a, &b)) return false;
    const ds_cap_t *cp = ds_cap(c);
    lap_hline(x, y, w, '-', DS_FAINT);
    const int k = ds_put(x + 1, y, w - 2, DS_FRAME, " ROW %d.%d OFF THE AIR ", c + 1, m + 1);
    ds_put(x + 1 + k, y, w - 2 - k, DS_DIM, "%s ", ds_dur(b - a, cp->meta.rate_hz));
    ds_trace(x, y + 1, w, h - 2, c, a, b, cp->sig.mod == LAP_SIG_FSK ? DS_TR_FREQ : DS_TR_ENV, m);
    ds_bit_ruler(x, y + h - 1, w, c, a, b, m);
    return true;
}

void ui_show_row(void)
{
    int c, m;
    uint32_t a, b;
    if (!row_burst(&c, &m, &a, &b)) return;
    ui_select_cap(c);
    ui_at.msg = m;
    if (ds_cap(c)->nmsg > 1) sig_zoom_to(a, b);
}

/* ---- SEND ------------------------------------------------------------------ */

const ds_proto_t *send_proto(void)
{
    const ds_cap_t *c = ds_editing() ? ds_cap(ds_edit_cap()) : NULL;
    return c ? ds_proto(c->proto) : NULL;
}

bool send_numeric(const lap_sig_field_t *f)
{
    return f->end - f->start <= 32 && f->type != LAP_SIG_F_PREAMBLE && f->type != LAP_SIG_F_SYNC &&
           f->type != LAP_SIG_F_CHECKSUM && f->type != LAP_SIG_F_DATA;
}

void send_field_text(const ds_proto_t *p, int f, char *out, size_t cap)
{
    const uint8_t *bits;
    const uint32_t n = ds_edit_bits(&bits);
    field_text(&p->field[f], bits, n, ds_edit_field(f), out, cap);
}

void send_field_step(int f, int d)
{
    const ds_proto_t *p = send_proto();
    if (!p || f < 0 || f >= p->nfield) return;
    if (send_numeric(&p->field[f])) ds_edit_field_step(f, d);
}

bool send_busy(void)
{
    const ds_send_status_t *st = ds_send_status();
    return st && (st->state == DS_TX_ARMING || st->state == DS_TX_SENDING || st->state == DS_TX_HEARING);
}

void send_go(void)
{
    if (send_busy()) { ds_send_cancel(); return; }
    if (ds_editing()) ds_send(ds_edit_cap(), -1);
    else ds_tell(DS_NOTE_WARN, "nothing to send: pick a row on BITS, then EDIT");
}

bool send_edit_row(void)
{
    int c, m;
    const int p = ui_cap_proto();
    if (p >= 0 && ds_proto_row(p, ui_at.row, &c, &m)) return ds_edit_open(c, m) >= 0;
    if (ds_sel() >= 0 && ui_at.msg >= 0) return ds_edit_open(ds_sel(), ui_at.msg) >= 0;
    return false;
}

static uint32_t edit_changed(uint8_t **mask)
{
    static uint8_t changed[DS_BIT_MAX];
    *mask = changed;
    return ds_edit_changed(changed, sizeof(changed));
}

void pane_edit_title(int x, int y, int w)
{
    if (!ds_editing() || w <= 0) return;
    const ds_cap_t *c = ds_cap(ds_edit_cap());
    uint8_t *changed;
    const uint32_t nc = edit_changed(&changed);
    uint32_t nchg = 0;
    for (uint32_t i = 0; i < nc; i++) nchg += changed[i] ? 1u : 0u;
    const int x1 = x + w;
    const int ok = ds_edit_crc_ok();
    /* long words when they fit, short ones when the pane is narrow */
    char head[24], chg[24], sum[32];
    snprintf(head, sizeof(head), "EDIT #%lu.%d ", c ? (unsigned long)c->id : 0ul, ds_edit_msg() + 1);
    snprintf(chg, sizeof(chg), "%lu bit%s changed  ", (unsigned long)nchg, nchg == 1 ? "" : "s");
    snprintf(sum, sizeof(sum), "%s", ok < 0 ? "" : ok ? (ds_send_cfg()->fix_crc ? "checksum good (kept right)" : "checksum good")
                                                     : "checksum WRONG");
    if ((int)(strlen(head) + strlen(chg) + strlen(sum)) > w) {
        snprintf(chg, sizeof(chg), "%lu changed  ", (unsigned long)nchg);
        if (ok >= 0) snprintf(sum, sizeof(sum), "%s", ok ? "crc ok" : "crc WRONG");
    }
    int xx = x + ds_put(x, y, w, DS_TEXT, "%s", head);
    xx += ds_put(xx, y, x1 - xx, nchg ? DS_A(LAP_YELLOW | LAP_BRIGHT) : DS_DIM, "%s", chg);
    if (ok >= 0) ds_put(xx, y, x1 - xx, ok ? DS_GOOD : DS_ALARM, "%s", sum);
}

static int edit_rows(int x, int y, int w, int hmax, int view, const uint8_t *bits, uint32_t n)
{
    ds_bitview_t v;
    memset(&v, 0, sizeof(v));
    uint8_t *changed;
    v.view = view;
    v.cursor = -1;
    v.nchanged = edit_changed(&changed);
    v.changed = changed;
    v.pick = ui_desk() ? ui_at.field : ui_at.card;
    const uint32_t per = (uint32_t)w * (uint32_t)ds_bits_per_cell(view);
    int r = 0;
    for (uint32_t a = 0; a < n && r < hmax; a += per, r++) {
        v.col0 = a;
        ds_bits_row(x, y + r, w, bits, n, 0, send_proto(), &v);
    }
    return r;
}

int pane_edit_bits(int x, int y, int w, int hmax)
{
    if (!ds_editing() || w <= 0 || hmax <= 0) return 0;
    const uint8_t *bits;
    const uint32_t n = ds_edit_bits(&bits);
    const int view = ui_prefs()->view;
    int r = edit_rows(x, y, w, hmax, view, bits, n);
    /* the other way of reading the same bits underneath, when all of it fits */
    const int other = view == DS_VIEW_BIT ? DS_VIEW_HEX : DS_VIEW_BIT;
    const uint32_t per = (uint32_t)w * (uint32_t)ds_bits_per_cell(other);
    const int need = per ? (int)((n + per - 1) / per) : 0;
    if (need && r + 1 + need <= hmax) {
        r++;
        r += edit_rows(x, y + r, w, need, other, bits, n);
    }
    return r;
}

int pane_edit_changes(int x, int y, int w, int hmax)
{
    const ds_proto_t *p = send_proto();
    if (!p || w < 20 || hmax < 2 || !ds_edit_dirty()) return 0;
    uint8_t *changed;
    const uint32_t nc = edit_changed(&changed);
    const uint8_t *now, *was;
    const uint32_t n = ds_edit_bits(&now);
    const int c = ds_edit_cap(), m = ds_edit_msg();
    const uint32_t nw = ds_msg_bits(c, m, &was);
    const int row = ui_row_of(ds_cap(c)->proto, c, m);
    lap_hline(x, y, w, '-', DS_FAINT);
    ds_put(x + 1, y, w - 2, DS_FRAME, " CHANGED ");
    int r = 1;
    for (int f = 0; f < p->nfield && r < hmax; f++) {
        const lap_sig_field_t *fd = &p->field[f];
        bool hit = false;
        for (uint32_t b = fd->start; b < fd->end && b < nc; b++) if (changed[b]) { hit = true; break; }
        if (!hit) continue;
        char a[40], b[40];
        field_text(fd, was, nw, row >= 0 ? ds_field_value(ds_cap(c)->proto, f, row) : 0, a, sizeof(a));
        field_text(fd, now, n, ds_edit_field(f), b, sizeof(b));
        const uint8_t ink = ds_field_ink(fd->type);
        lap_put_cell(x, y + r, '|', DS_A(ink));
        int xx = x + 2 + ds_put(x + 2, y + r, 12, DS_A(ink), "%-11s", ds_field_label(p, f));
        xx += ds_put(xx, y + r, x + w - xx, DS_DIM, "%s", a);
        xx += ds_put(xx, y + r, x + w - xx, DS_FAINT, " -> ");
        xx += ds_put(xx, y + r, x + w - xx, DS_EDITED, "%s", b);
        if (fd->type == LAP_SIG_F_CHECKSUM) ds_put(xx, y + r, x + w - xx, DS_FAINT, "  worked out again");
        r++;
    }
    return r;
}

void pane_tx_line(int x, int y, int w)
{
    if (w <= 0) return;
    if (!ds_editing()) { ds_put(x, y, w, DS_FAINT, "nothing to send yet"); return; }
    /* while our own send is on the air the line keeps saying what it sends */
    const char *why = send_busy() ? NULL : ds_send_blocked(ds_edit_cap(), -1);
    const ds_cap_t *c = ds_cap(ds_edit_cap());
    if (why) { ds_put(x, y, w, DS_WARN, "can't send: %s", why); return; }
    if (!c) return;
    const ds_radio_t *t = ds_radio(ds_tx_radio());
    const ds_send_cfg_t *s = ds_send_cfg();
    const int x1 = x + w;
    int xx = x + ds_put(x, y, w, DS_DIM, "on ");
    xx += ds_put(xx, y, x1 - xx, DS_TEXT, "%s ", t ? t->info.name : "?");
    xx += ds_put(xx, y, x1 - xx, DS_VALUE, "%s ",
                 ds_mhz(c->meta.center_hz + (uint64_t)(int32_t)c->sig.offset_hz + (uint64_t)(int64_t)s->trim_hz));
    xx += ds_put(xx, y, x1 - xx, DS_A(ds_mod_ink(c->sig.mod)), "%s%s %s ", s->bt_tenths && c->sig.mod == LAP_SIG_FSK ? "G" : "",
                 ds_mod_name(c->sig.mod), ds_baud(c->sig.baud));
    if (c->sig.mod == LAP_SIG_FSK) xx += ds_put(xx, y, x1 - xx, DS_DIM, "+-%s ", ds_hzs(c->sig.deviation_hz, false));
    char pw[12];
    snprintf(pw, sizeof(pw), "%d dBm", s->power_dbm);
    if (x1 - xx < (int)strlen(pw)) return;      /* whole or not at all */
    xx += ds_put(xx, y, x1 - xx, DS_DIM, "%s", pw);
    uint16_t copies, gap;
    char many[24];
    if (send_busy() || !ds_send_plan(ds_edit_cap(), -1, &copies, &gap)) return;
    if (copies > 1) snprintf(many, sizeof(many), "  x%u, %u ms apart", (unsigned)copies, (unsigned)gap);
    else snprintf(many, sizeof(many), "  x1");
    if (x1 - xx >= (int)strlen(many)) ds_put(xx, y, x1 - xx, DS_DIM, "%s", many);
}

void pane_verdict(int x, int y, int w, int h)
{
    const ds_send_status_t *st = ds_send_status();
    const ds_radio_t *ck = ds_radio(ds_check_radio());
    const ds_radio_t *t = ds_radio(ds_tx_radio());
    if (h < 3 || w < 8) return;
    lap_box(x, y, w, h, ck ? "HEARD BACK" : "SENT", DS_FRAME);
    const int ix = x + 2, iw = w - 4;
    int r = y + 1;
    if (!st || st->state == DS_TX_IDLE) {
        /* Short lines: ds_put clips, and the handheld pane is ~48 columns. */
        const int last = y + h - 1;
        if (ck && ds_send_cfg()->check) {
            ds_put(ix, r++, iw, DS_DIM, "SEND puts it on %s;", t ? t->info.name : "the radio");
            if (r < last) ds_put(ix, r, iw, DS_DIM, "%s listens and compares every bit.", ck->info.name);
        } else if (ck) ds_put(ix, r, iw, DS_DIM, "HEAR is off: it is sent unchecked.");
        else {
            ds_put(ix, r++, iw, DS_DIM, "One radio sends unchecked.");
            if (r < last) ds_put(ix, r, iw, DS_DIM, "A second LR2021 checks it.");
        }
        return;
    }
    switch (st->state) {
    case DS_TX_ARMING: ds_put(ix, r, iw, DS_WARN, "%s is getting ready to listen", ck ? ck->info.name : "the check radio"); return;
    case DS_TX_SENDING: {
        const uint32_t air = st->bitrate ? (uint32_t)((uint64_t)st->nbits * 1000u / st->bitrate) : 0;
        const uint32_t copies = st->repeat ? st->repeat : 1u;
        const uint32_t total = air * copies + (uint32_t)st->gap_ms * (copies - 1u);
        const uint32_t el = lap_millis() - st->queued_ms;
        ds_put(ix, r, iw, DS_ALARM, "ON THE AIR  %s  %s %s  %lu bits x%u", t ? t->info.name : "",
               ds_mhz(st->frequency_hz), ds_baud((float)st->bitrate), (unsigned long)st->nbits, (unsigned)copies);
        if (r + 1 < y + h - 1 && total) lap_ui_meter(ix, r + 1, iw, el >= total ? 1.0f : (float)el / (float)total, LAP_RED | LAP_BRIGHT);
        return;
    }
    case DS_TX_HEARING: ds_put(ix, r, iw, DS_WARN, "sent; %s is listening for it", ck ? ck->info.name : "the check radio"); return;
    case DS_TX_FAILED: ds_put(ix, r, iw, DS_ALARM, "NOT SENT: %s", st->why); return;
    default: break;
    }
    /* DONE: the verdict, big when there is room */
    const char *word = st->verdict == DS_CHECK_SAME ? "SAME" : st->verdict == DS_CHECK_ERRORS ? "DIFF"
                     : st->verdict == DS_CHECK_SILENT ? "NONE" : st->verdict == DS_CHECK_UNREAD ? "NOISE" : "SENT";
    const uint8_t ink = st->verdict == DS_CHECK_SAME ? (LAP_GREEN | LAP_BRIGHT) : st->verdict == DS_CHECK_NONE ? (LAP_WHITE | LAP_BRIGHT)
                      : st->verdict == DS_CHECK_SILENT ? (LAP_RED | LAP_BRIGHT) : (LAP_YELLOW | LAP_BRIGHT);
    const bool big = h >= 7 && iw >= 40;
    int tx0 = ix;
    if (big) {
        for (int i = 0; word[i]; i++) lap_big_char(ix + i * 4, r, word[i], DS_A(ink));
        tx0 = ix + (int)strlen(word) * 4 + 1;
    } else {
        ds_put(ix, r, iw, DS_A(ink), "%s", word);
        r++;
    }
    const int tw0 = ix + iw - tx0;
    const int last = y + h - 1;
    int rr = big ? y + 1 : r;
    const uint32_t copies = st->repeat ? st->repeat : 1u;
    if (st->verdict == DS_CHECK_NONE) {
        /* One line each: the pane beside the big word is about 30 columns. */
        if (rr < last)
            ds_put(tx0, rr++, tw0, DS_TEXT, "%lu bit%s, %u cop%s", (unsigned long)st->nbits,
                   st->nbits == 1 ? "" : "s", (unsigned)copies, copies > 1 ? "ies" : "y");
        if (rr < last)
            ds_put(tx0, rr++, tw0, DS_DIM, "%s on the air",
                   st->have_result ? ds_dur(st->result.airtime_us, 1000000u) : "?");
        if (rr < last && ds_check_radio() < 0)
            ds_put(tx0, rr++, tw0, DS_DIM, "one radio: not checked");
        return;
    }
    if (st->verdict == DS_CHECK_SILENT) {
        if (rr < last) ds_put(tx0, rr++, tw0, DS_ALARM, "%s heard nothing", ck ? ck->info.name : "");
        if (rr < last && st->next_gain >= 0)
            ds_put(tx0, rr++, tw0, DS_DIM, "had %d dB gain, next has %d dB", st->check_gain / 10, st->next_gain / 10);
        else if (rr < last) ds_put(tx0, rr++, tw0, DS_DIM, "closer, more POWER, or check TRIM");
        return;
    }
    if (rr < last) ds_put(tx0, rr++, tw0, DS_TEXT, "%u/%u copies heard", (unsigned)st->heard, (unsigned)copies);
    if (st->verdict == DS_CHECK_UNREAD) { if (rr < last) ds_put(tx0, rr++, tw0, DS_WARN, "a burst came, it did not slice"); return; }
    if (rr < last)
        ds_put(tx0, rr++, tw0, st->check_errors ? DS_WARN : DS_GOOD, "%lu/%lu bits as sent",
               (unsigned long)(st->check_bits - st->check_errors), (unsigned long)st->check_bits);
    if (rr < last) {
        char a[24], b[32];
        snprintf(a, sizeof(a), "offset %sHz", ds_hzs(st->check_offset_hz, true));
        snprintf(b, sizeof(b), "%s Bd  %s dBFS", ds_baud(st->check_baud), ds_db(st->check_level_tenths_dbfs));
        if ((int)(strlen(a) + 2 + strlen(b)) <= tw0) ds_put(tx0, rr++, tw0, DS_DIM, "%s  %s", a, b);
        else {
            ds_put(tx0, rr++, tw0, DS_DIM, "%s", a);
            if (rr < last) ds_put(tx0, rr++, tw0, DS_DIM, "%s", b);
        }
    }
    if (st->check_errors && st->check_level_tenths_dbfs >= -10 && rr < last)
    {
        if (st->next_gain >= 0) ds_put(tx0, rr++, tw0, DS_WARN, "clipped: next has %d dB gain", st->next_gain / 10);
        else ds_put(tx0, rr++, tw0, DS_WARN, "clipped: less GAIN or POWER");
    }
    if (st->first_error >= 0 && rr < last) {
        const ds_cap_t *c = ds_cap(st->cap);
        const ds_proto_t *p = c ? ds_proto(c->proto) : NULL;
        const int f = ds_field_at(p, (uint32_t)st->first_error);
        ds_put(tx0, rr++, tw0, DS_WARN, "first wrong bit %ld%s%s", (long)st->first_error, f >= 0 ? " in " : "",
               f >= 0 ? ds_field_label(p, f) : "");
    }
}

/* ---- ON THE AIR --------------------------------------------------------------- */

/* bits in no field take the modulation's colour (FSK cyan, OOK amber) */
static uint8_t air_plain = DS_TEXT;

static uint8_t air_ink(const ds_proto_t *p, uint32_t b)
{
    const int f = p ? ds_field_at(p, b) : -1;
    return f >= 0 ? DS_A(ds_field_ink(p->field[f].type)) : air_plain;
}

/* The fields across the message, each in its colour, and their names over it. */
static void air_strip(const ds_proto_t *p, uint32_t n, int x, int y, int w)
{
    for (int k = 0; k < w; k++) {
        const uint32_t b = (uint32_t)((uint64_t)k * n / (uint32_t)w);
        const bool in = p && ds_field_at(p, b) >= 0;
        lap_put_cell(x + k, y + 1, in ? '=' : '-', in ? air_ink(p, b) : DS_FAINT);
    }
    if (!p || !p->nfield) { ds_put(x, y, w, DS_DIM, "%lu bits, no fields marked yet", (unsigned long)n); return; }
    int lx = x;
    for (int f = 0; f < p->nfield; f++) {
        const lap_sig_field_t *fd = &p->field[f];
        if (fd->start >= n) break;
        char t[24];
        snprintf(t, sizeof(t), "%s %u", ds_field_label(p, f), (unsigned)(fd->end - fd->start));
        int col = x + (int)((uint64_t)fd->start * (uint32_t)w / n);
        if (col < lx) col = lx;
        if (col + (int)strlen(t) > x + w) break;
        lx = col + ds_put(col, y, x + w - col, DS_A(ds_field_ink(fd->type)), "%s", t) + 1;
    }
}

/* Bits from `from` on as levels, two columns a bit: high is a 1 (carrier on
   for OOK), '|' where it changes. The next bit after the last one drawn. */
#define AIR_LAB 4
static uint32_t air_trace(const ds_proto_t *p, const uint8_t *bits, uint32_t n, uint32_t from, bool ook,
                          int x, int y, int w, int h)
{
    if (from >= n) return n;
    const int low = y + h - 1;
    ds_put(x, y, AIR_LAB, DS_DIM, "%s", ook ? "on" : "1");
    ds_put(x, low, AIR_LAB, DS_DIM, "%s", ook ? "off" : "0");
    const uint32_t per = (uint32_t)((w - AIR_LAB) / 2);
    const uint32_t to = from + per < n ? from + per : n;
    unsigned prev = bits[from] & 1u;
    for (uint32_t i = from; i < to; i++) {
        const unsigned b = bits[i] & 1u;
        const uint8_t a = air_ink(p, i);
        const int cx = x + AIR_LAB + (int)(i - from) * 2;
        /* a tall high has a body in the plain shade of its field */
        if (b) for (int r = y + 1; r <= low && h > 2; r++) {
            lap_put_cell(cx, r, ':', (uint8_t)(a & ~LAP_BRIGHT));
            lap_put_cell(cx + 1, r, ':', (uint8_t)(a & ~LAP_BRIGHT));
        }
        if (b != prev) {
            for (int r = y + 1; r <= low; r++) lap_put_cell(cx, r, '|', a);
        } else lap_put_cell(cx, b ? y : low, '_', a);
        lap_put_cell(cx + 1, b ? y : low, '_', a);
        prev = b;
    }
    return to;
}

/* Where the trace starts: a few bits before the preamble ends, so it shows
   the preamble giving way to what follows rather than only 1010. */
static uint32_t air_from(const ds_proto_t *p, uint32_t n, uint32_t per)
{
    uint32_t from = 0;
    for (int f = 0; p && f < p->nfield; f++)
        if (p->field[f].type == LAP_SIG_F_PREAMBLE && p->field[f].end > 8u) { from = p->field[f].end - 8u; break; }
    if (from + per > n) from = n > per ? n - per : 0u;
    return from;
}

static void air_caption(const ds_proto_t *p, uint32_t a, uint32_t b, int x, int y, int w)
{
    int xx = x + ds_put(x, y, w, DS_FAINT, "bits %lu-%lu ", (unsigned long)a, (unsigned long)(b ? b - 1u : 0u));
    /* the fields the window crosses, in their colours */
    for (int f = 0; p && f < p->nfield; f++) {
        const lap_sig_field_t *fd = &p->field[f];
        if (fd->end <= a || fd->start >= b) continue;
        if (x + w - xx < 4) break;
        xx += ds_put(xx, y, x + w - xx, DS_A(ds_field_ink(fd->type)), " %s", ds_field_label(p, f));
    }
}

/* A tone drawn as a peak, its top ("/" and "\") at col and col + 1. */
static void air_peak(int y, int col, uint8_t ink)
{
    lap_put_cell(col, y, '/', ink);
    lap_put_cell(col + 1, y, '\\', ink);
    lap_put_cell(col - 1, y + 1, '/', ink);
    lap_put_cell(col, y + 1, ' ', ink);
    lap_put_cell(col + 1, y + 1, ' ', ink);
    lap_put_cell(col + 2, y + 1, '\\', ink);
}

static void air_label(int x, int w, int y, int mid, uint8_t ink, const char *t)
{
    int col = mid - (int)strlen(t) / 2;
    if (col < x) col = x;
    ds_put(col, y, x + w - col, ink, "%s", t);
}

/* FSK: two tones either side of the carrier, their offsets under them; OOK
   and the rest: the carrier, on and off. */
static void air_tones(const ds_cap_t *c, uint64_t hz, int x, int y, int w)
{
    const uint8_t ink = DS_A(ds_mod_ink(c->sig.mod));
    lap_hline(x, y + 1, w, '_', DS_FAINT);
    if (c->sig.mod == LAP_SIG_FSK && c->sig.deviation_hz > 0.0f) {
        const int a = x + w / 4, b = x + w * 3 / 4;
        air_peak(y, a, ink);
        air_peak(y, b, ink);
        char lo[16], hi[16];
        snprintf(lo, sizeof(lo), "-%s", ds_hzs(c->sig.deviation_hz, false));
        snprintf(hi, sizeof(hi), "+%s", ds_hzs(c->sig.deviation_hz, false));
        air_label(x, w, y + 2, a + 1, ink, lo);
        air_label(x, w, y + 2, x + w / 2, DS_VALUE, ds_mhz(hz));
        air_label(x, w, y + 2, b + 1, ink, hi);
    } else {
        const int a = x + w / 2 - 1;
        air_peak(y, a, ink);
        char t[32];
        snprintf(t, sizeof(t), "%s %s", ds_mhz(hz), c->sig.mod == LAP_SIG_OOK ? "on / off" : ds_mod_name(c->sig.mod));
        air_label(x, w, y + 2, a + 1, DS_VALUE, t);
    }
}

void pane_air(int x, int y, int w, int h)
{
    if (!ds_editing() || w < 24 || h < 4) return;
    const ds_cap_t *c = ds_cap(ds_edit_cap());
    const uint8_t *bits;
    const uint32_t n = ds_edit_bits(&bits);
    if (!c || !n) return;
    const ds_proto_t *p = send_proto();
    const ds_send_cfg_t *s = ds_send_cfg();
    const uint32_t bd = c->sig.baud >= 1.0f ? (uint32_t)(c->sig.baud + 0.5f) : 0u;
    air_plain = DS_A(ds_mod_ink(c->sig.mod) | LAP_BRIGHT);
    char title[48];
    if (s->repeat)
        snprintf(title, sizeof(title), "ON THE AIR %s x%u", bd ? ds_dur(n, bd) : "?", (unsigned)s->repeat);
    else
        snprintf(title, sizeof(title), "ON THE AIR %s", bd ? ds_dur(n, bd) : "?");
    lap_box(x, y, w, h, title, DS_FRAME);
    const int ix = x + 2, iw = w - 4;
    /* strip 2, trace 2, tones 3, ruler 1; then a caption over the trace, a
       blank over the tones, more lines of trace, taller lines. Short boxes
       lose them in reverse, then the ruler, the tones, the trace. */
    const int inner = h - 2;
    const bool trace = inner >= 4, tones = inner >= 7, ruler = bd && inner >= 8;
    const int base = 2 + (trace ? 2 : 0) + (tones ? 3 : 0) + (ruler ? 1 : 0);
    const bool caption = trace && inner >= base + 1, gap = tones && inner >= base + 2;
    const int per_line = (iw - AIR_LAB) / 2 > 0 ? (iw - AIR_LAB) / 2 : 1;
    int lines = 1, th = 2;
    if (gap) {
        const int left = inner - (base - 2) - 1, need = (int)((n + (uint32_t)per_line - 1u) / (uint32_t)per_line);
        lines = left / 3 < need ? left / 3 : need;
        if (lines < 1) lines = 1;
        th = left / lines - 1;
        if (th > 6) th = 6;
    }
    const bool ook = c->sig.mod == LAP_SIG_OOK;
    int r = y + 1;
    if (inner >= 2) { air_strip(p, n, ix, r, iw); r += 2; }
    if (ruler) {
        ds_put(ix, r, 2, DS_FAINT, "0");
        const char *mid = ds_dur(n / 2u, bd);
        ds_put(ix + iw / 2 - (int)strlen(mid) / 2, r, iw / 2, DS_FAINT, "%s", mid);
        ds_put_r(ix + iw, r, iw / 3, DS_FAINT, "%s", ds_dur(n, bd));
        r++;
    }
    if (trace) {
        const uint32_t per = (uint32_t)per_line;
        uint32_t from = air_from(p, n, per * (uint32_t)lines);
        for (int k = 0; k < lines && from < n; k++) {
            const uint32_t to = from + per < n ? from + per : n;
            if (caption) air_caption(p, from, to, ix + AIR_LAB, r++, iw - AIR_LAB);
            from = air_trace(p, bits, n, from, ook, ix, r, iw, th);
            r += th;
        }
    }
    if (tones) {
        if (gap) r++;
        const uint64_t hz = c->meta.center_hz + (uint64_t)(int32_t)c->sig.offset_hz + (uint64_t)(int64_t)s->trim_hz;
        air_tones(c, hz, ix, r, iw);
    }
}
