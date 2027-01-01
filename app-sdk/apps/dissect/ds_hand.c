/* DISSECT handheld: five pages a thumb or a keyboard drives.
 *
 *   LISTEN  the radio's glass (frequency, spectrum, level against the
 *           trigger, the last minute of bursts) and the captures, newest
 *           first.
 *   SIGNAL  the selected capture drawn sample by sample, its bits under it
 *           when zoomed in, and what was measured.
 *   BITS    every message of the capture's protocol, aligned and coloured
 *           by field, with what stays the same faded.
 *   SEND    one message as field cards to change, the send settings, and
 *           what the second radio heard.
 *   FILES   the open project: its captures in groups, its protocols, and
 *           the other projects.
 *
 * Every action is on a key of the bar (its letter on the corner); 1-5 or
 * TAB change page, swipes too; BACK goes up a page and then home. The
 * panes themselves are shared with the desk window (ds_pane.c).
 */
#include "ds_pane.h"
#include "ds_files.h"
#include "lap_tabs.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int W, H, kr, y0, y1;            /* content rows y0 .. y1-1 */
static bool land;
static int tab_h;
static lap_btn_t keys[8];
static int nkeys;

/* where the last frame put things, for taps */
static pane_list_t list;
static ds_box_t glass;
static pane_trace_t trace;
static pane_msgs_t msgs;
static pane_table_t table;
typedef struct { int x, y, w, f; } card_t;
static card_t cards[DS_FIELD_MAX];
static int ncards;

/* a finger on the trace or the table pans it instead of turning the page */
static bool finger_was_down, finger_moved;
static int finger_zone;                 /* 0 page, 1 trace or its map, 2 table */
static int16_t finger_last_x;
static uint32_t finger_up_ms;
/* the zoom keys under the trace, and the last tap on it */
static ui_strip_t msg_keys, row_keys;           /* SIGNAL's messages, BITS' rows and fields */
static ds_box_t zoom_box, act_box, row_box;     /* row_box: BITS, the picked row off the air */
static uint32_t tap_ms;
static int tap_col, tap_row;

static int page(void) { return ui_prefs()->page % PG_COUNT; }
static void go(int p)
{
    ui_prefs()->page = (uint8_t)((p + PG_COUNT) % PG_COUNT);
    ui_list_stop(&list.drag);
    ui_list_stop(&table.drag);
    ui_list_stop(&msgs.drag);
    files_leave();
    ui_tray_close();
    if (ui_prefs()->page == PG_SEND && !ds_editing()) send_edit_row();
}

/* ---- the frame: tabs, status, keys ---------------------------------------- */

/* Each page has its own colour: its tab, and the accents on its panes. */
static const char *const tab_name[PG_COUNT] = { "LISTEN", "SIGNAL", "BITS", "SEND", "FILES" };
static const char *const tab_icon[PG_COUNT] = { "((o))", "/\\/\\", "01", ">>", "[=]" };
static const uint8_t tab_hue[PG_COUNT] = { LAP_GREEN, LAP_CYAN, LAP_MAGENTA, LAP_YELLOW, LAP_BLUE };
static int tab_x0, tab_w0;
static bool shared_tabs;
/* The square board's own tab strip shows four and folds the rest away; five
   faces there, in the colours its strip gives them. */
static bool square;
static ui_strip_t tab_strip;
static const uint8_t square_hue[PG_COUNT] = { LAP_CYAN, LAP_YELLOW, LAP_MAGENTA, LAP_BLUE, LAP_GREEN };

uint8_t hand_hue(void) { return tab_hue[page()]; }

/* Landscape and desktop windows keep their compact framed tabs. */
static int key_h;

static void draw_tab(int x, int w, int h, int i, bool on)
{
    const uint8_t hue = tab_hue[i];
    const uint8_t edge = on ? DS_A(hue | LAP_BRIGHT) : DS_A(hue);
    const int16_t rule = on ? '=' : '-';
    const int bw = w - 1;                       /* one column of gap, as the key bar */
    if (bw < 6 || h < 3) return;
    lap_put_cell(x, 0, '+', edge);
    lap_hline(x + 1, 0, bw - 2, rule, edge);
    lap_put_cell(x + bw - 1, 0, '+', edge);
    lap_put_cell(x, h - 1, '+', edge);
    lap_hline(x + 1, h - 1, bw - 2, rule, edge);
    lap_put_cell(x + bw - 1, h - 1, '+', edge);
    lap_vline(x, 1, h - 2, '|', edge);
    lap_vline(x + bw - 1, 1, h - 2, '|', edge);
    if (on) lap_fill(x + 1, 1, bw - 2, h - 2, ' ', LAP_ATTR(LAP_BLACK, hue));
    else lap_fill(x + 1, 1, bw - 2, h - 2, LAP_SHADE_25, LAP_ATTR(hue, LAP_BLACK));
    lap_put_cell(x + 2, 0, (int16_t)('1' + i), DS_A(LAP_WHITE | LAP_BRIGHT));
    /* name, then the picture, centred in the face like the key bar's label and value */
    const int inner = h - 2, two = inner >= 2;
    const int ly = 1 + (inner - (two ? 2 : 1)) / 2;
    char t[24];
    int n = snprintf(t, sizeof(t), " %.*s ", bw - 4 > 0 ? bw - 4 : 0, tab_name[i]);
    lap_put_str(x + (bw - n) / 2, ly, t, LAP_ATTR(LAP_WHITE | LAP_BRIGHT, LAP_BLACK));
    if (two) {
        n = snprintf(t, sizeof(t), " %.*s ", bw - 4 > 0 ? bw - 4 : 0, tab_icon[i]);
        lap_put_str(x + (bw - n) / 2, ly + 1, t, LAP_ATTR(hue | LAP_BRIGHT, LAP_BLACK));
    }
}

static void draw_tabs(void)
{
    const int pg = page();
    tab_x0 = 0;
    tab_strip.n = 0;
    if (square) {
        tab_h = 4;
        tab_strip = (ui_strip_t){ { 0, 0, W, tab_h }, PG_COUNT, PG_COUNT, { '1', '2', '3', '4', '5' } };
        for (int i = 0; i < PG_COUNT; i++) lap_ui_face(0, 0, W, tab_h, PG_COUNT, i, tab_name[i], tab_icon[i], square_hue[i] | LAP_BRIGHT, i == pg);
        return;
    }
    shared_tabs = !land && lap_ui_keys_rows(PG_COUNT) > 0;
    if (shared_tabs) {
        char names[PG_COUNT][16];
        lap_btn_t tabs[PG_COUNT] = {0};
        tab_h = 4;
        for (int i = 0; i < PG_COUNT; ++i) {
            if (W / PG_COUNT >= 13) snprintf(names[i], sizeof(names[i]), "%s [%d]", tab_name[i], i + 1);
            else snprintf(names[i], sizeof(names[i]), "%s", tab_name[i]);
            tabs[i] = (lap_btn_t){ names[i], key_h >= 4 ? tab_icon[i] : NULL, '1' + i, false, false, false };
        }
        lap_ui_tabs(0, tab_h, tabs, PG_COUNT, pg, hand_hue());
        return;
    }
    if (land) {
        ds_mark(0, 1, 24);
        tab_x0 = 25;
    }
    tab_w0 = (W - tab_x0) / PG_COUNT;
    for (int i = 0; i < PG_COUNT; i++) {
        const int x = tab_x0 + i * tab_w0, w = i == PG_COUNT - 1 ? W - x : tab_w0;
        draw_tab(x, w, key_h, i, i == pg);
    }
    tab_h = key_h;
}

/* One key height for the tabs and the key bar: the bar's own rows split the
   way the board splits them, its per-row height brought down to five rows
   in portrait so the two are even. */
static void size_keys(void)
{
    const int kr0 = lap_ui_keys_rows(nkeys);
    int columns = W / 10;
    if (columns < 1) columns = 1;
    int rows = (nkeys + columns - 1) / columns;
    if (rows < 1) rows = 1;
    int per = kr0 > 0 ? kr0 / rows : 3;
    if (per > 5) per = 5;
    if (per < 3) per = 3;
    key_h = per;
    kr = kr0 > 0 ? per * rows : 0;
}

static int tab_hit(int col, int row)
{
    if (row < 0 || row >= tab_h) return -1;
    if (square) return ui_strip_hit(&tab_strip, col, row) - '1';
    if (shared_tabs) return lap_ui_tab_hit(col, W, PG_COUNT);
    if (col < tab_x0 || tab_w0 <= 0) return -1;
    const int i = (col - tab_x0) / tab_w0;
    return i < PG_COUNT ? i : PG_COUNT - 1;
}

/* ---- keys per page --------------------------------------------------------- */

static char kv[8][24];

static void set_key(int i, const char *label, const char *value, char key, bool on, bool dim)
{
    keys[i] = (lap_btn_t){ label, value, key, on, dim, false };
}

static void build_keys(void)
{
    const ds_radio_t *rx = ds_radio(ds_rx_radio());
    const ds_cap_t *c = ds_cap(ds_sel());
    switch (page()) {
    case PG_LISTEN: {
        const ds_listen_cfg_t *l = ds_listen_cfg();
        snprintf(kv[0], sizeof(kv[0]), "%s", rx ? rx->info.name : "none");
        snprintf(kv[1], sizeof(kv[1]), "%s", ds_mhz(l->center_hz));
        if (l->gain_tenths_db == LAP_GAIN_AUTO) snprintf(kv[4], sizeof(kv[4]), "AUTO");
        else snprintf(kv[4], sizeof(kv[4]), "%s dB", ds_db((int16_t)l->gain_tenths_db));
        set_key(0, "RADIO", kv[0], 'r', false, false);
        set_key(1, "FREQ", kv[1], 'f', false, false);
        set_key(2, ds_listening() ? "STOP" : "LISTEN", ds_listening() ? "on" : "off", 's', ds_listening(), !rx);
        set_key(3, "PRESET", NULL, 'p', false, false);
        set_key(4, "GAIN", kv[4], 'g', false, !rx);
        break;
    }
    case PG_SIGNAL: {
        snprintf(kv[2], sizeof(kv[2]), "%s", ds_trace_name(ui_prefs()->trace));
        snprintf(kv[4], sizeof(kv[4]), "%s%s", c ? ds_mod_name(c->sig.mod) : "-", c && c->over.mod ? "*" : "");
        set_key(0, "OLDER", NULL, ',', false, ds_sel() <= 0);
        set_key(1, "NEWER", NULL, '.', false, ds_sel() < 0 || ds_sel() >= ds_caps() - 1);
        set_key(2, "TRACE", kv[2], 'v', false, !c);
        sig_zoom_text(kv[3], sizeof(kv[3]));
        set_key(3, "ZOOM", kv[3], 'z', ui_at.zoom_last != 0, !c);
        set_key(4, "MOD", kv[4], 'm', c && c->over.mod, !c);
        break;
    }
    case PG_BITS: {
        const ds_proto_t *pr = ds_proto(ui_cap_proto());
        snprintf(kv[0], sizeof(kv[0]), "%s", ds_view_name(ui_prefs()->view));
        snprintf(kv[2], sizeof(kv[2]), "%.10s", pr ? pr->chain.name : "-");
        set_key(0, "SHOW", kv[0], 'h', false, false);
        set_key(1, "FADE", ui_prefs()->diff ? "on" : "off", 'd', ui_prefs()->diff, !pr);
        set_key(2, "CODING", kv[2], 'c', pr && pr->chain_pick >= 0, !pr);
        set_key(3, "FIELD", ui_at.anchor >= 0 ? "mark end" : NULL, 'l', ui_at.anchor >= 0, !pr);
        set_key(4, "EDIT", NULL, 'e', false, !pr);
        break;
    }
    case PG_FILES:
        nkeys = files_bar(keys);
        keys[nkeys++] = (lap_btn_t)LAP_BTN_OPTIONS;
        return;
    default: {
        const ds_send_cfg_t *s = ds_send_cfg();
        const ds_radio_t *t = ds_radio(ds_tx_radio());
        const bool busy = send_busy();
        snprintf(kv[0], sizeof(kv[0]), "%s", t ? t->info.name : "no radio");
        if (s->repeat) snprintf(kv[2], sizeof(kv[2]), "x%u", (unsigned)s->repeat);
        else {
            uint16_t copies = 0, gap;
            if (busy) copies = ds_send_status()->repeat;
            else if (ds_editing()) ds_send_plan(ds_edit_cap(), -1, &copies, &gap);
            if (copies) snprintf(kv[2], sizeof(kv[2]), "x%u auto", (unsigned)copies);
            else snprintf(kv[2], sizeof(kv[2]), "as heard");
        }
        snprintf(kv[3], sizeof(kv[3]), "%d dBm", s->power_dbm);
        set_key(0, busy ? "CANCEL" : "SEND", kv[0], 'n', busy, !ds_editing() || (!busy && ds_send_blocked(ds_edit_cap(), -1)));
        set_key(1, "HEAR", ds_check_radio() < 0 ? "no 2nd" : s->check ? "on" : "off", 'k', s->check && ds_check_radio() >= 0,
                ds_check_radio() < 0);
        set_key(2, "COPIES", kv[2], 'x', false, false);
        set_key(3, "POWER", kv[3], 'w', false, false);
        set_key(4, "UNDO", NULL, 'u', false, !ds_edit_dirty());
        break;
    }
    }
    nkeys = 5;
    keys[nkeys++] = (lap_btn_t)LAP_BTN_OPTIONS;
}

/* ---- pages ----------------------------------------------------------------- */

static void page_listen(void)
{
    const int h = y1 - y0;
    if (land) {
        const int gw = W * 9 / 20;
        glass = (ds_box_t){ 0, y0, gw, h };
        pane_glass(0, y0, gw, h);
        pane_captures(&list, gw, y0, W - gw, h, DS_FRAME, false);
    } else {
        const int gh = h * 11 / 20 < 14 ? (h < 14 ? h : 14) : h * 11 / 20;
        glass = (ds_box_t){ 0, y0, W, gh };
        pane_glass(0, y0, W, gh);
        if (h - gh >= 4) pane_captures(&list, 0, y0 + gh, W, h - gh, DS_FRAME, false);
        else { list.rows.w = list.shape.w = 0; list.keys.n = 0; }
    }
}

/* Out, in, two cells a bit, all of it: under the trace, as wide as it. */
static const char zoom_key[4] = { '-', '+', 'B', '0' };

/* A key on the page itself, with the face of the bar's. */
static void draw_page_key(int x, int y, int w, int h, const char *name, const char *value, bool off, bool on)
{
    lap_box(x, y, w, h, NULL, off ? DS_FAINT : on ? DS_VALUE : DS_FRAME);
    const int ty = y + (h - (value ? 2 : 1)) / 2;
    ds_put(x + (w - (int)strlen(name)) / 2, ty, w - 2, off ? DS_FAINT : DS_TEXT, "%s", name);
    if (value) ds_put(x + (w - (int)strlen(value)) / 2, ty + 1, w - 2, off ? DS_FAINT : DS_VALUE, "%s", value);
}

/* - and + are the ones a finger goes back to: they get most of the row. */
static int zoom_edge(int i, int w)
{
    static const uint8_t at[5] = { 0, 32, 64, 82, 100 };
    return at[i] * w / 100;
}

static void draw_zoom_keys(int x, int y, int w, int h)
{
    static const char *const face[4] = { "ZOOM -", "ZOOM +", "BITS", "ALL" };
    zoom_box = (ds_box_t){ x, y, w, h };
    for (int i = 0; i < 4; i++) {
        const bool off = i == 0 || i == 3 ? !ui_at.zoom_last : i == 1 && sig_zoom_deepest();
        const int bx = zoom_edge(i, w), bw = zoom_edge(i + 1, w) - bx - (i < 3 ? 1 : 0);
        draw_page_key(x + bx, y, bw, h, face[i], NULL, off, false);
    }
}

/* What is done most to a capture, on the page itself: three keys the size of
   the bar's. The rest is in OPTIONS. */
static const char act_key[3] = { 'x', 'b', '*' };

static void draw_act_keys(const ds_cap_t *c, int x, int y, int w, int h)
{
    const bool star = (c->mark & DS_MARK_STAR) != 0, busy = c->stage < DS_ST_DONE;
    char rate[16];
    if (c->sig.baud > 0.0f) snprintf(rate, sizeof(rate), "%d Bd%s", (int)(c->sig.baud + 0.5f), c->over.baud > 0.0f ? "*" : "");
    else snprintf(rate, sizeof(rate), "?");
    const struct { const char *name, *value; bool off, on; } k[3] = {
        { "MEASURE", "again", busy, false }, { "RATE", rate, false, c->over.baud > 0.0f }, { "KEEP", star ? "on" : "off", false, star },
    };
    act_box = (ds_box_t){ x, y, w, h };
    for (int i = 0; i < 3; i++) {
        const int bx = i * w / 3, bw = (i + 1) * w / 3 - bx - (i < 2 ? 1 : 0);
        draw_page_key(x + bx, y, bw, h, k[i].name, k[i].value, k[i].off, k[i].on);
    }
}

static bool zoom_do(char k)
{
    switch (k) {
    case '+': case '=': sig_zoom_mid(2.0f); return true;
    case '-': sig_zoom_mid(0.5f); return true;
    case 'B': sig_zoom_bits(trace.trace.w); return true;
    case '0': sig_zoom_all(); return true;
    default: return false;
    }
}

/* OPEN and EDIT for the picked message. */
static void draw_msg_keys(int x, int y, int w, int h, int cols)
{
    const int p = ui_cap_proto(), r = p >= 0 ? ui_row_of(p, ds_sel(), ui_at.msg < 0 ? 0 : ui_at.msg) : -1;
    const ui_face_t f[2] = { { "OPEN", NULL, '\r', false, r < 0 }, { "EDIT", NULL, 'e', false, r < 0 } };
    ui_strip(&msg_keys, x, y, w, h, cols, hand_hue() | LAP_BRIGHT, f, cols);
}

static void page_signal(void)
{
    const ds_cap_t *c = ds_cap(ds_sel());
    trace.trace.w = trace.bar.w = 0;
    zoom_box.w = act_box.w = 0;
    msgs.n = 0;
    msgs.rows.w = 0;
    msg_keys.n = 0;
    if (!c) { pane_empty_art(0, y0, W, y1 - y0, 0, "nothing selected", "pick a capture on LISTEN"); return; }
    pane_signal_title(0, y0, W);
    const int rows = y1 - y0 - 1;
    const int est_rows = land ? 3 : 5;
    /* tall enough: the time ruler, the capture as a map, the zoom keys, and
       the pulses at the bottom; the trace takes the rest */
    const bool tall = !land && rows >= 30;
    const int map_rows = !tall ? 1 : rows >= 40 ? 4 : 3, zoom_h = !tall ? 0 : rows >= 45 ? 5 : 3;
    const int act_h = tall && rows >= 45 ? 5 : 0;
    const int nm = c->nmsg < 1 ? 1 : c->nmsg > 4 ? 4 : c->nmsg, mk = 4;
    int trace_rows, pulse_h = 0;
    if (tall) {
        const int left = rows - 2 - 2 - map_rows - zoom_h - act_h - est_rows - 1 - nm - mk;
        pulse_h = left * 2 / 5 > 13 ? 13 : left * 2 / 5;
        if (pulse_h < 7) pulse_h = 0;
        trace_rows = left - pulse_h;
    } else trace_rows = land ? rows - est_rows - 4 : rows * 2 / 5;
    if (trace_rows < 3) trace_rows = 3;
    const int box_h = tall ? trace_rows + 4 + map_rows : trace_rows + 3;
    lap_box(0, y0 + 1, W, box_h, pane_trace_title(), DS_FRAME);
    pane_trace(&trace, 1, y0 + 2, W - 2, trace_rows, map_rows);
    int r = y0 + 1 + box_h;
    if (zoom_h) { draw_zoom_keys(0, r, W, zoom_h); r += zoom_h; }
    if (act_h) { draw_act_keys(c, 0, r, W, act_h); r += act_h; }
    if (c->stage < DS_ST_DECODE) {
        ds_put(1, r, W - 2, DS_DIM, "%s", c->stage == DS_ST_FAILED ? "could not measure it: try MOD or RATE" : "measuring ...");
        return;
    }
    const int left = y1 - r;
    r += pane_estimate(c, 1, r, W - 2, left < est_rows ? left : est_rows, true);
    if (y1 - r - pulse_h >= 2) {
        if (pulse_h && pane_pulses(c, 0, y1 - pulse_h, W, pulse_h)) y1 -= pulse_h;
        lap_hline(0, r, W, '-', DS_FAINT);
        ds_put(1, r, W - 2, DS_FRAME, " MESSAGES ");
        const int room = y1 - r - 1;
        if (tall) {
            pane_messages(&msgs, c, 1, r + 1, W - 2, room - mk, false);
            draw_msg_keys(0, r + 1 + room - mk, W, mk, 2);
        } else if (room >= 3) {
            pane_messages(&msgs, c, 1, r + 1, W - 12, room, false);
            draw_msg_keys(W - 10, r + 1, 10, 3, 1);
        } else pane_messages(&msgs, c, 1, r + 1, W - 2, room, false);
    }
}

/* The picked row's OPEN, and what can be done to the picked field. */
static void draw_row_keys(int p, int y, int h)
{
    const bool none = ui_at.field < 0 || ui_at.field >= ds_proto(p)->nfield;
    const ui_face_t f[4] = {
        { "OPEN", NULL, '\r', false, ds_proto_rows(p) <= 0 }, { "TYPE", NULL, 'y', false, none },
        { "NAME", NULL, 'n', false, none }, { "REMOVE", NULL, 'x', false, none },
    };
    ui_strip(&row_keys, 0, y, W, h, 4, hand_hue() | LAP_BRIGHT, f, 4);
}

static void page_bits(void)
{
    const int p = ui_cap_proto();
    table.rows.w = table.bits.w = 0;
    table.band_y = -1;
    row_box.w = 0;
    row_keys.n = 0;
    if (!ds_proto(p)) {
        const ds_cap_t *c = ds_cap(ds_sel());
        pane_empty_art(0, y0, W, y1 - y0, 1, !c ? "nothing selected" : c->stage < DS_ST_DONE ? "still measuring" : "no bits in this capture",
                       !c ? "pick a capture on LISTEN" : c->stage < DS_ST_DONE ? ds_stage_name(c->stage) : "it may be a chirp or only noise");
        return;
    }
    pane_table_title(0, y0, W);
    /* the table as tall as its rows; what is left shows the picked row's fields */
    const int all = y1 - y0 - 2, kh = all < 10 ? 0 : all >= 44 ? 4 : 3, gap = all < 22 ? 0 : 1;
    const int avail = all - kh;
    const int want = ds_proto_rows(p) + 1;
    const int nf = ds_proto(p)->nfield;
    int th = avail;
    if (avail - want >= 4) th = want;
    else if (avail >= 14 && nf) th = avail - (nf + 1 < avail / 3 ? nf + 1 : avail / 3);
    pane_table(&table, 0, y0 + 1, W, th);
    if (avail - th >= 2 + gap) {
        const int fy = y0 + 1 + th + gap, fh = avail - th - gap;
        pane_row_fields(0, fy, W, fh);
        /* under the fields, the row as bytes and the text they spell */
        const int used = 1 + (nf ? (nf < fh - 1 ? nf : fh - 1) : 1);
        int at = fy + used + gap;
        if (fh - used >= (gap ? 4 : 2)) at += pane_row_bytes(0, at, W, fh - used - gap) + gap;
        /* and under those, the bits that change from row to row */
        const int room = fy + fh - at;
        const int mh = room >= 20 ? room / 2 : room > 14 ? 14 : room;
        if (room >= 6 && pane_moves(0, at, W, mh)) at += mh + 1;
        /* then the picked row as it came off the air */
        const int air = fy + fh - at;
        if (air >= 7) { row_box = (ds_box_t){ 0, at, W, air }; pane_row_signal(0, at, W, air); }
    } else pane_row_fields(0, 0, 0, 0);     /* forget the last lines */
    if (kh) draw_row_keys(p, y1 - 1 - kh, kh);
    pane_field_line(0, y1 - 1, W);
}

static int draw_cards(const ds_proto_t *p, int x, int y, int w, int hmax)
{
    ncards = 0;
    int cx = x, cy = y;
    static uint8_t changed[DS_BIT_MAX];
    const uint32_t nc = ds_edit_changed(changed, sizeof(changed));
    for (int f = 0; f < p->nfield && ncards < DS_FIELD_MAX; f++) {
        char val[40];
        send_field_text(p, f, val, sizeof(val));
        const lap_sig_field_t *fd = &p->field[f];
        const bool num = send_numeric(fd);
        const bool sum = fd->type == LAP_SIG_F_CHECKSUM;
        const char *lab = ds_field_label(p, f);
        /* the value with room for < > or the checksum's ok; the title as "+- NAME -+" */
        int cw = (int)strlen(val) + (num ? 6 : 2) + (sum ? 3 : 0);
        const int lw0 = (int)strlen(lab) + 6;
        if (cw < lw0) cw = lw0;
        if (cw < 9) cw = 9;
        if (cw > w) cw = w;
        if (cx + cw > x + w) { cx = x; cy += 3; }
        if (cy + 3 > y + hmax) break;
        bool edited = false;
        for (uint32_t b = fd->start; b < fd->end && b < nc; b++) if (changed[b]) edited = true;
        const uint8_t ink = ds_field_ink(fd->type);
        const bool pick = f == ui_at.card;
        const uint8_t hi = pick ? (LAP_WHITE | LAP_BRIGHT) : LAP_CYAN;
        lap_box(cx, cy, cw, 3, lab, DS_A(pick ? (LAP_WHITE | LAP_BRIGHT) : ink));
        const uint8_t va = pick ? LAP_ATTR(LAP_BLACK, ink) : edited ? DS_EDITED : DS_A(ink);
        if (num) {
            lap_put_cell(cx + 1, cy + 1, '<', DS_A(hi));
            lap_put_cell(cx + cw - 2, cy + 1, '>', DS_A(hi));
            const int vw = cw - 6, vl = (int)strlen(val) > vw ? vw : (int)strlen(val);
            ds_put(cx + 3 + (vw - vl) / 2, cy + 1, vw, va, "%s", val);
        } else {
            ds_put(cx + 1, cy + 1, cw - 2 - (sum ? 3 : 0), va, "%s", val);
        }
        if (sum) {
            const int ok = ds_edit_crc_ok();
            if (ok >= 0) ds_put(cx + cw - 3, cy + 1, 2, ok ? DS_GOOD : DS_ALARM, "%s", ok ? "ok" : "!!");
        }
        cards[ncards++] = (card_t){ cx, cy, cw, f };
        cx += cw + 1;
    }
    return ncards ? cy + 3 - y : 0;
}

static void page_send(void)
{
    ncards = 0;
    if (!ds_editing()) { pane_empty_art(0, y0, W, y1 - y0, 2, "no message picked", "pick a row on BITS, then EDIT"); return; }
    pane_edit_title(0, y0, W);
    const ds_proto_t *p = send_proto();
    int r = y0 + 1;
    const int avail = y1 - r;
    const int ver_h = land ? (avail >= 12 ? 5 : 4) : (avail >= 24 ? 8 : 6);
    if (p) r += draw_cards(p, 0, r, W, avail - ver_h - 2 > 3 ? avail - ver_h - 2 : 3);
    const int bits_end = y1 - ver_h - 1;
    if (r + 2 < bits_end) r++;
    if (r < bits_end) r += pane_edit_bits(0, r, W, bits_end - r);
    if (r + 4 < bits_end) {
        const int k = pane_edit_changes(0, r + 1, W, bits_end - r - 1);
        if (k) r += 1 + k;
    }
    /* what goes on the air fills the room left, right over the radio line */
    const int room = bits_end - r - 1;
    if (room >= 6) {
        const int ah = room > 28 ? 28 : room;
        pane_air(0, bits_end - ah, W, ah);
    }
    pane_tx_line(0, y1 - ver_h - 1, W);
    pane_verdict(0, y1 - ver_h, W, ver_h);
}

static void copies_done(double v) { if (v >= 0.0) ds_send_cfg()->repeat = (uint16_t)(v + 0.5); }

/* ---- draw ------------------------------------------------------------------ */

static void follow_finger(void)
{
    lap_touch_t t;
    int cw = 1, ch = 1;
    lap_cell_px(&cw, &ch);
    if (cw <= 0) cw = 1;
    if (ch <= 0) ch = 1;
    const bool down = lap_touch(&t) && t.down;
    if (down && !finger_was_down) {
        const int col = t.x0 / cw, row = t.y0 / ch;
        finger_zone = page() == PG_SIGNAL && sig_grab(&trace, t.x0, t.y0, cw, ch) ? 1
                    : page() == PG_BITS && ds_in(&table.bits, col, row) ? 2 : 0;
        finger_last_x = t.x;
        finger_moved = false;
    }
    if (ui_picking()) { finger_last_x = t.x; finger_was_down = down; (void)lap_swipe(); return; }    /* the list has it */
    if (down && finger_zone == 1) {
        if (!sig_drag(t.x, t.y)) finger_zone = 0;
        else finger_moved = sig_moved();
    }
    if (down && finger_zone == 2) {
        const int dcol = (finger_last_x - t.x) / cw;
        if (dcol) {
            const int bpc = ds_bits_per_cell(ui_prefs()->view);
            const int64_t c0 = (int64_t)ui_at.col0 + (int64_t)dcol * bpc;
            ui_at.col0 = c0 < 0 ? 0 : (uint32_t)c0;
            if (ui_at.cursor >= 0 && (uint32_t)ui_at.cursor < ui_at.col0) ui_at.cursor = (int32_t)ui_at.col0;
            finger_last_x = (int16_t)(finger_last_x - dcol * cw);
            finger_moved = true;
        }
    }
    if (!down && finger_was_down) {
        if (finger_zone == 1) finger_moved = sig_drop();
        finger_up_ms = lap_millis();
    }
    finger_was_down = down;
    const int sw = lap_swipe();
    if (finger_zone == 0) {
        if (sw == LAP_SWIPE_LEFT) go(page() + 1);
        else if (sw == LAP_SWIPE_RIGHT) go(page() - 1);
    }
    if (!down && sw) finger_zone = 0;
}

void hand_draw(void)
{
    W = lap_cols();
    H = lap_rows();
    land = W >= H * 2;
    int cw = 1, ch = 1;
    lap_cell_px(&cw, &ch);
    square = W * cw < H * ch + 2 * ch && H * ch < W * cw + 2 * ch;
    follow_finger();
    build_keys();
    size_keys();
    draw_tabs();
    y0 = tab_h;
    y1 = H - kr - 1;
    switch (page()) {
    case PG_LISTEN: page_listen(); break;
    case PG_SIGNAL: page_signal(); break;
    case PG_BITS: page_bits(); break;
    case PG_FILES: files_draw(0, y0, W, y1 - y0, false); break;
    default: page_send(); break;
    }
    ui_status_line(0, H - kr - 1, W);
    lap_ui_keys(0, H - kr, W, kr, keys, nkeys, -1);
    ui_tray_draw(0, W, H - kr, hand_hue() | LAP_BRIGHT);
}

/* ---- keys ------------------------------------------------------------------ */

static bool page_key(char k)
{
    const int pg = page();
    const int sel = ds_sel();
    if (pg == PG_FILES && files_key(LAP_KEY_CHAR, k)) return true;
    switch (k) {
    case 'o': ui_options(); return true;
    case 'r': ui_pick_radio(); return true;
    case '*': if (sel >= 0) ds_cap_star(sel, !(ds_cap(sel)->mark & DS_MARK_STAR)); return true;
    case '1': case '2': case '3': case '4': case '5': go(k - '1'); return true;
    default: break;
    }
    if (pg == PG_LISTEN) {
        switch (k) {
        case 'f': ui_type_frequency(); return true;
        case 's': if (ds_listening()) ds_listen_stop(); else ds_listen_start(); return true;
        case 'p': ui_pick_preset(); return true;
        case 'g': ui_type_gain(); return true;
        case 'n': if (sel >= 0) ui_rename_capture(sel); return true;
        case 'v': ui_prefs()->live = ui_prefs()->live == UI_LIVE_WATERFALL ? UI_LIVE_SPECTRUM : UI_LIVE_WATERFALL; return true;
        case 'q': ui_prefs()->wf = ui_prefs()->wf == DS_WF_HQ ? DS_WF_DOTS : DS_WF_HQ; return true;
        default: return false;
        }
    }
    if (pg == PG_SIGNAL) {
        switch (k) {
        case ',': ui_step_cap(-1); return true;
        case '.': ui_step_cap(+1); return true;
        case 'v': { ui_prefs_t *u = ui_prefs(); u->trace = (uint8_t)ds_trace_step(u->trace, +1); return true; }
        case 'V': { ui_prefs_t *u = ui_prefs(); u->trace = (uint8_t)ds_trace_step(u->trace, -1); return true; }
        case 'q': ui_prefs()->wf = ui_prefs()->wf == DS_WF_HQ ? DS_WF_DOTS : DS_WF_HQ; return true;
        case 'z': sig_zoom_step(); return true;
        case '+': case '=': case '-': case '0': return zoom_do(k);
        case 'm': ui_pick_modulation(sel); return true;
        case 'b': ui_type_baud(sel); return true;
        case 'x': if (sel >= 0) ds_cap_reanalyse(sel); return true;
        case 'n': if (sel >= 0) ui_rename_capture(sel); return true;
        default: return false;
        }
    }
    if (pg == PG_BITS) {
        const int p = ui_cap_proto();
        switch (k) {
        case 'h': { ui_prefs_t *u = ui_prefs(); u->view = (uint8_t)((u->view + 1) % DS_VIEWS); ui_at.col0 = 0; return true; }
        case 'd': ui_prefs()->diff = !ui_prefs()->diff; return true;
        case 'c': ui_pick_coding(p); return true;
        case 'l': tbl_field_key(); return true;
        case 'e': if (send_edit_row()) go(PG_SEND); return true;
        case 'f': if (p >= 0) ds_proto_find_fields(p); return true;
        case 'n': if (ui_at.field >= 0) ui_name_field(p, ui_at.field); return true;
        case 'x': if (ui_at.field >= 0) { ds_field_remove(p, ui_at.field); ui_at.field = -1; } return true;
        case 'a': ds_proto_ref(p, ui_at.row); return true;
        case 'y': if (ui_at.field >= 0) ui_field_type(p, ui_at.field); return true;
        default: return false;
        }
    }
    if (pg == PG_FILES) return false;
    switch (k) {      /* SEND */
    case 'n': send_go(); return true;
    case 'k': if (ds_check_radio() >= 0) ds_send_cfg()->check = !ds_send_cfg()->check; return true;
    case 'x': if (!ui_modal()) lap_numpad_open("COPIES (0 = AS HEARD)", "", ds_send_cfg()->repeat, copies_done); return true;
    case 'w': ui_pick_power(); return true;
    case 'u': ds_edit_revert(); return true;
    case 't': ui_type_field_value(ui_at.card); return true;
    case '+': case '=': send_field_step(ui_at.card, +1); return true;
    case '-': send_field_step(ui_at.card, -1); return true;
    default: return false;
    }
}

bool hand_key(lap_key_t key, char ch)
{
    const int pg = page();
    if (ui_tray_key(key, ch)) return true;
    if (key == LAP_KEY_CHAR) return page_key(ch >= 'A' && ch <= 'Z' ? (char)(ch - 'A' + 'a') : ch);
    if (key == LAP_KEY_TAB) { go(pg + 1); return true; }
    if (key == LAP_KEY_F1 || key == LAP_KEY_MENU) { ui_options(); return true; }
    const int bpc = ds_bits_per_cell(ui_prefs()->view);
    switch (pg) {
    case PG_FILES: return files_key(key, 0);
    case PG_LISTEN:
        if (key == LAP_KEY_UP) { ui_step_cap(+1); return true; }        /* the list is newest first */
        if (key == LAP_KEY_DOWN) { ui_step_cap(-1); return true; }
        if (key == LAP_KEY_ENTER) { if (ds_sel() >= 0) go(PG_SIGNAL); return true; }
        break;
    case PG_SIGNAL: {
        const ds_cap_t *c = ds_cap(ds_sel());
        if (key == LAP_KEY_LEFT || key == LAP_KEY_RIGHT) {
            if (ui_at.zoom_last) sig_pan(key == LAP_KEY_LEFT ? -trace.trace.w / 4 : trace.trace.w / 4, trace.trace.w);
            else ui_step_cap(key == LAP_KEY_LEFT ? -1 : +1);
            return true;
        }
        if ((key == LAP_KEY_UP || key == LAP_KEY_DOWN) && c && c->nmsg) {
            ui_at.msg += key == LAP_KEY_UP ? -1 : 1;
            if (ui_at.msg < 0) ui_at.msg = 0;
            if (ui_at.msg >= c->nmsg) ui_at.msg = c->nmsg - 1;
            return true;
        }
        if (key == LAP_KEY_ENTER) {
            const int p = ui_cap_proto();
            const int r = p >= 0 && ui_at.msg >= 0 ? ui_row_of(p, ds_sel(), ui_at.msg) : -1;
            if (r >= 0) ui_at.row = r;
            go(PG_BITS);
            return true;
        }
        break;
    }
    case PG_BITS:
        if (key == LAP_KEY_UP) { tbl_move(-1, 0); return true; }
        if (key == LAP_KEY_DOWN) { tbl_move(+1, 0); return true; }
        if (key == LAP_KEY_LEFT) { tbl_move(0, -bpc); return true; }
        if (key == LAP_KEY_RIGHT) { tbl_move(0, +bpc); return true; }
        if (key == LAP_KEY_HOME) { ui_at.cursor = 0; ui_at.col0 = 0; return true; }
        if (key == LAP_KEY_PGUP) { tbl_move(-table.rows.h, 0); return true; }
        if (key == LAP_KEY_PGDN) { tbl_move(+table.rows.h, 0); return true; }
        if (key == LAP_KEY_ENTER) { page_key('e'); return true; }
        break;
    default:
        if (key == LAP_KEY_LEFT || key == LAP_KEY_UP) { if (ui_at.card > 0) ui_at.card--; return true; }
        if (key == LAP_KEY_RIGHT || key == LAP_KEY_DOWN) { if (ui_at.card < ncards - 1) ui_at.card++; return true; }
        if (key == LAP_KEY_ENTER) { send_go(); return true; }
        break;
    }
    return false;
}

/* ---- taps ------------------------------------------------------------------ */

/* A message's row in the protocol table, picked there. */
static void message_row(int m)
{
    const int r = ui_row_of(ui_cap_proto(), ds_sel(), m);
    if (r >= 0) ui_at.row = r;
}

bool hand_touch(int col, int row)
{
    if (ui_picking()) return true;          /* the end of a slide through a list */
    if (ui_tray_touch(col, row)) return true;
    const int t = tab_hit(col, row);
    if (t >= 0) { go(t); return true; }
    const int k = lap_ui_key_hit(col, row);
    if (k >= 0 && k < nkeys) { page_key(keys[k].key); return true; }
    if (finger_moved && (finger_was_down || lap_millis() - finger_up_ms < 150u)) return true;   /* the end of a drag */
    switch (page()) {
    case PG_LISTEN: {
        const char lk = pane_captures_key(&list, col, row);
        if (lk) { if (lk == '\r') go(PG_SIGNAL); return true; }
        if (list.shape.w > 0 && ds_in(&list.shape, col, row)) { go(PG_SIGNAL); return true; }
        const int i = pane_captures_hit(&list, col, row);
        if (i >= 0) {
            if (i == ds_sel()) go(PG_SIGNAL);
            else { *ds_follow() = false; ui_select_cap(i); }
            return true;
        }
        if (i == -1) return true;
        if (pane_glass_live_hit(col, row)) {     /* the waterfall or spectrum: the other one */
            ui_prefs()->live = ui_prefs()->live == UI_LIVE_WATERFALL ? UI_LIVE_SPECTRUM : UI_LIVE_WATERFALL;
            return true;
        }
        if (ds_in(&glass, col, row)) { ui_type_frequency(); return true; }
        break;
    }
    case PG_SIGNAL: {
        if (ds_in(&trace.trace, col, row) || (trace.trace.w > 0 && row == trace.trace.y + trace.trace.h)) {
            const uint32_t now = lap_millis();
            const bool twice = now - tap_ms < 450u && abs(col - tap_col) <= 4 && abs(row - tap_row) <= 3;
            tap_ms = twice ? 0u : now;
            tap_col = col; tap_row = row;
            const int m = pane_trace_msg(&trace, col);
            if (m >= 0) ui_at.msg = m;
            if (twice) {                    /* in, four times, right there; at the end of it, all again */
                if (sig_zoom_deepest()) sig_zoom_all();
                else sig_zoom_at(pane_trace_pair(&trace, col), 4.0f);
            }
            return true;
        }
        if (zoom_box.w > 0 && ds_in(&zoom_box, col, row)) {
            int i = 0;
            while (i < 3 && col - zoom_box.x >= zoom_edge(i + 1, zoom_box.w)) i++;
            return zoom_do(zoom_key[i]);
        }
        if (act_box.w > 0 && ds_in(&act_box, col, row)) {
            const int i = (col - act_box.x) * 3 / act_box.w;
            return page_key(act_key[i > 2 ? 2 : i]);
        }
        if (ds_in(&trace.bar, col, row)) return true;   /* sig_grab already brought the window there */
        const char mk = ui_strip_hit(&msg_keys, col, row);
        if (mk) {
            if (mk == ' ') return true;
            message_row(ui_at.msg < 0 ? 0 : ui_at.msg);
            if (mk == '\r') go(PG_BITS);
            else if (send_edit_row()) go(PG_SEND);
            return true;
        }
        const int m = pane_messages_hit(&msgs, col, row);
        if (m >= 0) {
            if (m == ui_at.msg) {
                message_row(m);
                go(PG_BITS);
            } else ui_at.msg = m;
            return true;
        }
        break;
    }
    case PG_BITS: {
        const int p = ui_cap_proto();
        if (!ds_proto(p)) break;
        const int f = pane_band_hit(&table, col, row);
        if (f != -2) {
            if (f >= 0 && f == ui_at.field) ui_field_type(p, f);
            else ui_at.field = f;
            return true;
        }
        const char rk = ui_strip_hit(&row_keys, col, row);
        if (rk) {
            if (rk == '\r') { ui_show_row(); go(PG_SIGNAL); }
            else if (rk != ' ') page_key(rk);
            return true;
        }
        int r;
        int32_t bit;
        if (pane_table_hit(&table, col, row, &r, &bit)) {
            if (r < 0) return true;
            const bool same = r == ui_at.row && bit >= 0 && bit == ui_at.cursor;
            tbl_pick(r, bit);
            if (same) tbl_field_key();
            return true;
        }
        if (row_box.w > 0 && ds_in(&row_box, col, row)) { ui_show_row(); go(PG_SIGNAL); return true; }
        const int rf = pane_row_fields_hit(col, row);
        if (rf >= 0) {
            /* a second tap on the picked field names it */
            if (rf == ui_at.field) ui_name_field(p, rf);
            else ui_at.field = rf;
            return true;
        }
        break;
    }
    case PG_FILES: return files_touch(col, row);
    default:
        for (int i = 0; i < ncards; i++) {
            const card_t *cd = &cards[i];
            if (col < cd->x || col >= cd->x + cd->w || row < cd->y || row >= cd->y + 3) continue;
            const ds_proto_t *p = send_proto();
            const bool num = p && send_numeric(&p->field[cd->f]);
            if (num && col == cd->x + 1) { ui_at.card = cd->f; send_field_step(cd->f, -1); }
            else if (num && col == cd->x + cd->w - 2) { ui_at.card = cd->f; send_field_step(cd->f, +1); }
            else if (ui_at.card == cd->f) ui_type_field_value(cd->f);
            else ui_at.card = cd->f;
            return true;
        }
        break;
    }
    return false;
}
