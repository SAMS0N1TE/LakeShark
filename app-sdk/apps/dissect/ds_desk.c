/* DISSECT desk window: everything at once, for a mouse and a keyboard.
 *
 *   menu bar   File Listen Capture Protocol Send View Help     radio, state
 *              (in a window of the board's desktop they are in the window's
 *              own bar, and the row keeps the radio and its state)
 *   left       the radio's glass, the captures
 *   centre     SIGNAL: trace, bits, window, what was measured, messages
 *              PROTOCOL: field band, a row a message, the field in words
 *   right      FIELDS: the protocol's fields and their values
 *              SEND: the edit, the radio's settings, what was heard back
 *   bottom     the note, then the F-keys
 *   whole      FILES: the open project and the others, over the panes
 *
 * A window too narrow for the right column folds FIELDS and SEND into a
 * second tab beside PROTOCOL. Mouse: click picks, double-click opens, drag
 * over bits makes a field, drag on the trace zooms to it, the wheel scrolls
 * or zooms what is under it, the right button opens what can be done
 * there. Keyboard: TAB or 1-5 moves between panes, 6 FILES, F10 or ALT the menus,
 * F-keys the main steps, and the handheld's letters work here too.
 */
#include "ds_pane.h"
#include "ds_files.h"
#include <stdio.h>
#include <string.h>

static int W, H;
static bool three;                      /* room for the FIELDS/SEND column */
static int dock_tab;                    /* two columns: 0 PROTOCOL, 1 FIELDS+SEND */

enum { P_CAPS = 0, P_SIGNAL, P_TABLE, P_FIELDS, P_SEND, P_COUNT };
static int focus = P_CAPS;

/* where the last frame put things */
static ds_box_t b_glass, b_caps, b_signal, b_dock, b_table, b_fields, b_send;
static ds_box_t b_tab[2];
static pane_list_t list;
static pane_trace_t trace;
static pane_msgs_t msgs;
static pane_table_t table;
static ds_box_t f_rows;                 /* FIELDS rows */
static ds_drag_t f_drag;
static ui_strip_t f_keys, t_keys, m_keys;        /* under FIELDS, under the table, beside the messages */
static bool files_on;
static int f_top, f_vx, f_vw, f_aw;    /* f_aw: the < value > slot, kept short so the arrows stay by the value */
static int8_t f_of_row[48];
static bool f_edit;
static lap_btn_t skeys[4];
static bool skeys_drawn;
static char skv[4][24];

/* the pointer */
static int mouse_col = -1, mouse_row = -1;
enum { DRAG_NONE = 0, DRAG_TABLE, DRAG_TRACE, DRAG_HOLD };    /* HOLD: the trace or its map moves with it (sig_grab) */
static int drag, drag_col0, drag_col1;
static int32_t drag_bit0;
static bool drag_moved;
static uint32_t drag_end_ms;
static uint32_t click_ms;
static int click_col = -1, click_row = -1;

/* overlays */
static int help;                        /* 0 none, 1 keys, 2 about */

/* ---- actions -------------------------------------------------------------- */

enum {
    A_NONE = 0,
    A_IMPORT, A_EXPORT, A_STAR, A_RENAME_CAP, A_FORGET, A_CLEAR, A_HANDHELD,
    A_LISTEN, A_RADIO, A_FREQ, A_GAIN, A_PRESET, A_OPTIONS,
    A_OLDER, A_NEWER, A_FOLLOW, A_AUTO, A_REDO, A_MOD, A_BAUD, A_ZOOM, A_WHOLE,
    A_CODING, A_FIND, A_FIELD, A_FIELD_NAME, A_FIELD_TYPE, A_FIELD_DEL, A_FIELD_VALUE, A_REF, A_PRENAME,
    A_EDIT, A_SEND, A_HEAR, A_FIXCRC, A_SENDON, A_POWER, A_COPIES, A_UNDO,
    A_VIEW_HEX, A_VIEW_BITS, A_VIEW_ASC, A_VIEW_NEXT, A_FADE,
    A_TRACE_IQ, A_TRACE_ENV, A_TRACE_FREQ, A_TRACE_SLICED, A_TRACE_WF, A_TRACE_NEXT,
    A_WF_HQ, A_WF_DOTS, A_WF_LOOK, A_LIVE_WF, A_LIVE_SPEC, A_LIVE_FLIP,
    A_HELP, A_ABOUT, A_MENU, A_FILES,
};

static int field_owner(void)
{
    const ds_cap_t *c = ds_editing() ? ds_cap(ds_edit_cap()) : NULL;
    return c ? c->proto : ui_cap_proto();
}

static void focus_on(int p)
{
    focus = p;
    if (!three) {
        if (p == P_TABLE) dock_tab = 0;
        else if (p == P_FIELDS || p == P_SEND) dock_tab = 1;
    }
}

void desk_signal_view(void) { files_on = false; files_leave(); focus_on(P_SIGNAL); }

static void copies_done(double v) { if (v >= 0.0) ds_send_cfg()->repeat = (uint16_t)(v + 0.5); }

static void menu_bar_open(int m);

static bool act_ok(int a)
{
    const int sel = ds_sel();
    const ds_cap_t *c = ds_cap(sel);
    const ds_proto_t *pr = ds_proto(ui_cap_proto());
    const ds_proto_t *fp = ds_proto(field_owner());
    const bool field = fp && ui_at.field >= 0 && ui_at.field < fp->nfield;
    switch (a) {
    case A_STAR: case A_RENAME_CAP: case A_FORGET: case A_REDO: case A_MOD: case A_BAUD: case A_ZOOM: return c != NULL;
    case A_WHOLE: return c && ui_at.zoom_last;
    case A_EXPORT: case A_CODING: case A_FIND: case A_REF: case A_PRENAME: case A_EDIT: return pr != NULL;
    case A_FIELD: return pr && ui_at.cursor >= 0;
    case A_FIELD_NAME: case A_FIELD_TYPE: case A_FIELD_DEL: return field;
    case A_FIELD_VALUE: return field && ds_editing() && fp == send_proto();
    case A_SEND: return send_busy() || (ds_editing() && !ds_send_blocked(ds_edit_cap(), -1));
    case A_UNDO: return ds_editing() && ds_edit_dirty();
    case A_HEAR: return ds_check_radio() >= 0;
    case A_LISTEN: case A_GAIN: return ds_rx_radio() >= 0;
    case A_OLDER: return sel > 0;
    case A_NEWER: return sel >= 0 && sel < ds_caps() - 1;
    case A_CLEAR: return ds_caps() > 0;
    default: return true;
    }
}

/* -1 not a choice, else whether it is the one in force */
static int act_check(int a)
{
    const ui_prefs_t *u = ui_prefs();
    switch (a) {
    case A_FOLLOW: return *ds_follow();
    case A_AUTO: return *ds_auto_analyse();
    case A_HEAR: return ds_send_cfg()->check;
    case A_FIXCRC: return ds_send_cfg()->fix_crc;
    case A_FADE: return u->diff != 0;
    case A_VIEW_HEX: return u->view == DS_VIEW_HEX;
    case A_VIEW_BITS: return u->view == DS_VIEW_BIT;
    case A_VIEW_ASC: return u->view == DS_VIEW_ASC;
    case A_TRACE_IQ: return u->trace == DS_TR_IQ;
    case A_TRACE_ENV: return u->trace == DS_TR_ENV;
    case A_TRACE_FREQ: return u->trace == DS_TR_FREQ;
    case A_TRACE_SLICED: return u->trace == DS_TR_DEMOD;
    case A_TRACE_WF: return u->trace == DS_TR_WF;
    case A_WF_HQ: return u->wf == DS_WF_HQ;
    case A_WF_DOTS: return u->wf == DS_WF_DOTS;
    case A_LIVE_WF: return u->live == UI_LIVE_WATERFALL;
    case A_LIVE_SPEC: return u->live == UI_LIVE_SPECTRUM;
    case A_FILES: return files_on;
    default: return -1;
    }
}

static const char *act_label(int a, const char *label)
{
    const ds_cap_t *c = ds_cap(ds_sel());
    switch (a) {
    case A_LISTEN: return ds_listening() ? "Stop listening" : "Listen";
    case A_SEND: return send_busy() ? "Cancel sending" : "Send";
    case A_STAR: return c && (c->mark & DS_MARK_STAR) ? "Let it go (unkeep)" : "Keep capture";
    case A_EXPORT: return (lap_desktop_features() & 2u) ? "Save table to this PC..." : "Save table to the card";
    default: return label;
    }
}

static void act_do(int a)
{
    if (!act_ok(a)) return;
    const int sel = ds_sel(), p = ui_cap_proto();
    ui_prefs_t *u = ui_prefs();
    ds_send_cfg_t *s = ds_send_cfg();
    switch (a) {
    case A_IMPORT: ds_import(); break;
    case A_EXPORT: if ((lap_desktop_features() & 2u) == 0u || ds_export_pc(p) < 0) ds_export(p); break;
    case A_STAR: ds_cap_star(sel, !(ds_cap(sel)->mark & DS_MARK_STAR)); break;
    case A_RENAME_CAP: ui_rename_capture(sel); break;
    case A_FORGET: ds_cap_delete(sel); break;
    case A_CLEAR: ds_clear(); break;
    case A_HANDHELD: u->layout = UI_LAYOUT_HAND; break;
    case A_LISTEN: if (ds_listening()) ds_listen_stop(); else ds_listen_start(); break;
    case A_RADIO: ui_pick_radio(); break;
    case A_FREQ: ui_type_frequency(); break;
    case A_GAIN: ui_type_gain(); break;
    case A_PRESET: ui_pick_preset(); break;
    case A_OPTIONS: ui_options(); break;
    case A_OLDER: ui_step_cap(-1); break;
    case A_NEWER: ui_step_cap(+1); break;
    case A_FOLLOW: *ds_follow() = !*ds_follow(); break;
    case A_AUTO: *ds_auto_analyse() = !*ds_auto_analyse(); break;
    case A_REDO: ds_cap_reanalyse(sel); break;
    case A_MOD: ui_pick_modulation(sel); break;
    case A_BAUD: ui_type_baud(sel); break;
    case A_ZOOM: sig_zoom_step(); break;
    case A_WHOLE: ui_at.zoom_first = ui_at.zoom_last = 0; break;
    case A_CODING: ui_pick_coding(p); break;
    case A_FIND: ds_proto_find_fields(p); break;
    case A_FIELD: focus_on(P_TABLE); tbl_field_key(); break;
    case A_FIELD_NAME: ui_name_field(field_owner(), ui_at.field); break;
    case A_FIELD_TYPE: ui_field_type(field_owner(), ui_at.field); break;
    case A_FIELD_DEL: ds_field_remove(field_owner(), ui_at.field); ui_at.field = -1; break;
    case A_FIELD_VALUE: ui_at.card = ui_at.field; ui_type_field_value(ui_at.field); break;
    case A_REF: ds_proto_ref(p, ui_at.row); break;
    case A_PRENAME: ui_rename_protocol(p); break;
    case A_EDIT: if (send_edit_row()) { ui_at.card = ui_at.field; focus_on(P_SEND); } break;
    case A_SEND: send_go(); break;
    case A_HEAR: s->check = !s->check; break;
    case A_FIXCRC: s->fix_crc = !s->fix_crc; break;
    case A_SENDON: ui_pick_send_radio(); break;
    case A_POWER: ui_pick_power(); break;
    case A_COPIES: if (!ui_modal()) lap_numpad_open("COPIES (0 = AS HEARD)", "", s->repeat, copies_done); break;
    case A_UNDO: ds_edit_revert(); break;
    case A_VIEW_HEX: u->view = DS_VIEW_HEX; ui_at.col0 = 0; break;
    case A_VIEW_BITS: u->view = DS_VIEW_BIT; ui_at.col0 = 0; break;
    case A_VIEW_ASC: u->view = DS_VIEW_ASC; ui_at.col0 = 0; break;
    case A_VIEW_NEXT: u->view = (uint8_t)((u->view + 1) % DS_VIEWS); ui_at.col0 = 0; break;
    case A_FADE: u->diff = !u->diff; break;
    case A_TRACE_IQ: u->trace = DS_TR_IQ; break;
    case A_TRACE_ENV: u->trace = DS_TR_ENV; break;
    case A_TRACE_FREQ: u->trace = DS_TR_FREQ; break;
    case A_TRACE_SLICED: u->trace = DS_TR_DEMOD; break;
    case A_TRACE_WF: u->trace = DS_TR_WF; break;
    case A_TRACE_NEXT: u->trace = (uint8_t)ds_trace_step(u->trace, +1); break;
    case A_WF_HQ: u->wf = DS_WF_HQ; break;
    case A_WF_DOTS: u->wf = DS_WF_DOTS; break;
    case A_WF_LOOK: ui_options(); break;
    case A_LIVE_WF: u->live = UI_LIVE_WATERFALL; break;
    case A_LIVE_SPEC: u->live = UI_LIVE_SPECTRUM; break;
    case A_LIVE_FLIP: u->live = u->live == UI_LIVE_WATERFALL ? UI_LIVE_SPECTRUM : UI_LIVE_WATERFALL; break;
    case A_HELP: help = 1; break;
    case A_ABOUT: help = 2; break;
    case A_MENU: menu_bar_open(0); break;
    case A_FILES: files_on = !files_on; files_leave(); ui_tray_close(); break;
    default: break;
    }
}

/* ---- menus ---------------------------------------------------------------- */

typedef struct { const char *label; const char *key; int act; } mi_t;   /* label NULL: a rule */
typedef struct { const char *name; char hot; const mi_t *items; int n; } menu_t;

static const mi_t m_file[] = {
    { "Project and files", "6", A_FILES },
    { "Open a capture file...", "", A_IMPORT },
    { "Keep capture", "*", A_STAR },
    { "Name capture...", "", A_RENAME_CAP },
    { "Forget capture", "Del", A_FORGET },
    { "Clear what is not kept", "", A_CLEAR },
    { NULL, NULL, 0 },
    { "Save table", "", A_EXPORT },
    { NULL, NULL, 0 },
    { "Handheld layout", "", A_HANDHELD },
};
static const mi_t m_listen[] = {
    { "Listen", "F2", A_LISTEN },
    { "Radio...", "F3", A_RADIO },
    { "Frequency...", "F4", A_FREQ },
    { "Gain...", "g", A_GAIN },
    { "Start from a preset...", "p", A_PRESET },
    { NULL, NULL, 0 },
    { "All settings...", "o", A_OPTIONS },
};
static const mi_t m_capture[] = {
    { "Older", ",", A_OLDER },
    { "Newer", ".", A_NEWER },
    { "Follow the newest", "", A_FOLLOW },
    { "Analyse new ones", "", A_AUTO },
    { NULL, NULL, 0 },
    { "Measure again", "F5", A_REDO },
    { "Modulation is...", "m", A_MOD },
    { "Symbol rate...", "b", A_BAUD },
    { NULL, NULL, 0 },
    { "Zoom in a step", "z", A_ZOOM },
    { "Whole capture", "", A_WHOLE },
};
static const mi_t m_proto[] = {
    { "Coding...", "F6", A_CODING },
    { "Find fields", "", A_FIND },
    { "Pick or mark a field", "F7", A_FIELD },
    { "Name the field...", "", A_FIELD_NAME },
    { "The field is...", "", A_FIELD_TYPE },
    { "Remove the field", "", A_FIELD_DEL },
    { NULL, NULL, 0 },
    { "This row is the reference", "a", A_REF },
    { "Name the protocol...", "", A_PRENAME },
};
static const mi_t m_send[] = {
    { "Edit this row", "F8", A_EDIT },
    { "Send", "F9", A_SEND },
    { "Type the field's value...", "t", A_FIELD_VALUE },
    { "Undo the edits", "u", A_UNDO },
    { NULL, NULL, 0 },
    { "Hear it back", "k", A_HEAR },
    { "Keep the checksum right", "", A_FIXCRC },
    { "Send on...", "", A_SENDON },
    { "Power...", "w", A_POWER },
    { "Copies...", "x", A_COPIES },
};
static const mi_t m_view[] = {
    { "Bits as hex", "h", A_VIEW_HEX },
    { "Bits as bits", "", A_VIEW_BITS },
    { "Bits as text", "", A_VIEW_ASC },
    { "Fade what stays the same", "d", A_FADE },
    { NULL, NULL, 0 },
    { "Signal: I/Q", "", A_TRACE_IQ },
    { "Signal: envelope", "v", A_TRACE_ENV },
    { "Signal: frequency", "", A_TRACE_FREQ },
    { "Signal: demodulated", "", A_TRACE_SLICED },
    { "Signal: waterfall", "", A_TRACE_WF },
    { NULL, NULL, 0 },
    { "Waterfalls in HQ pixels", "q", A_WF_HQ },
    { "Waterfalls in colour dots", "", A_WF_DOTS },
    { "Listening: waterfall", "", A_LIVE_WF },
    { "Listening: spectrum", "", A_LIVE_SPEC },
    { NULL, NULL, 0 },
    { "Handheld layout", "", A_HANDHELD },
};
static const mi_t m_help[] = {
    { "Keys and mouse", "F1", A_HELP },
    { "About DISSECT", "", A_ABOUT },
};
#define MENU(name, hot, t) { name, hot, t, (int)(sizeof(t) / sizeof(t[0])) }
static const menu_t menus[] = {
    MENU("File", 'f', m_file), MENU("Listen", 'l', m_listen), MENU("Capture", 'c', m_capture),
    MENU("Protocol", 'p', m_proto), MENU("Send", 's', m_send), MENU("View", 'v', m_view),
    MENU("Help", 'h', m_help),
};
#define NMENUS ((int)(sizeof(menus) / sizeof(menus[0])))
#define M_CTX NMENUS

static int menu_open = -1;              /* a menu of the bar, M_CTX, or -1 */
static int menu_sel;
static ds_box_t menu_box;
static ds_box_t bar_title[NMENUS];
static ds_box_t bar_radio, bar_freq, bar_state;
static mi_t ctx_items[12];
static int ctx_n, ctx_x, ctx_y;
static uint32_t ctx_ms;                 /* when the right button opened it */

static const mi_t *menu_items(int m, int *n)
{
    if (m == M_CTX) { *n = ctx_n; return ctx_items; }
    if (m < 0 || m >= NMENUS) { *n = 0; return NULL; }
    *n = menus[m].n;
    return menus[m].items;
}

static void menu_first(void)
{
    int n;
    const mi_t *it = menu_items(menu_open, &n);
    menu_sel = 0;
    while (menu_sel < n && (!it[menu_sel].label || !act_ok(it[menu_sel].act))) menu_sel++;
    if (menu_sel >= n) menu_sel = 0;
}

static void menu_bar_open(int m)
{
    menu_open = (m % NMENUS + NMENUS) % NMENUS;
    menu_first();
}

static void menu_close(void) { menu_open = -1; }

static void menu_move(int d)
{
    int n;
    const mi_t *it = menu_items(menu_open, &n);
    if (!n) return;
    for (int i = 0; i < n; i++) {
        menu_sel = (menu_sel + d + n) % n;
        if (it[menu_sel].label && act_ok(it[menu_sel].act)) return;
    }
}

static void menu_run(void)
{
    int n;
    const mi_t *it = menu_items(menu_open, &n);
    if (menu_sel < 0 || menu_sel >= n || !it[menu_sel].label) return;
    const int a = it[menu_sel].act;
    if (!act_ok(a)) return;
    menu_close();
    act_do(a);
}

static void ctx_add(const char *label, const char *key, int act)
{
    if (ctx_n < (int)(sizeof(ctx_items) / sizeof(ctx_items[0]))) ctx_items[ctx_n++] = (mi_t){ label, key, act };
}

static void draw_drop(int x, int y, int m)
{
    int n;
    const mi_t *it = menu_items(m, &n);
    if (!n) return;
    int lw = 0, kw = 0;
    for (int i = 0; i < n; i++) {
        if (!it[i].label) continue;
        const int l = (int)strlen(act_label(it[i].act, it[i].label)), k = (int)strlen(it[i].key);
        if (l > lw) lw = l;
        if (k > kw) kw = k;
    }
    int w = 2 + lw + (kw ? kw + 3 : 1) + 2;
    int h = n + 2;
    if (x + w > W) x = W - w;
    if (x < 0) x = 0;
    if (y + h > H - 1) y = H - 1 - h;
    if (y < 1) y = 1;
    menu_box = (ds_box_t){ x, y, w, h };
    lap_fill(x, y, w, h, ' ', DS_TEXT);
    lap_box(x, y, w, h, NULL, DS_A(LAP_CYAN | LAP_BRIGHT));
    for (int i = 0; i < n; i++) {
        const int r = y + 1 + i;
        if (!it[i].label) { lap_hline(x + 1, r, w - 2, '-', DS_FAINT); continue; }
        const bool ok = act_ok(it[i].act), sel = i == menu_sel;
        const int ck = act_check(it[i].act);
        const uint8_t base = sel ? (ok ? LAP_ATTR(LAP_BLACK, LAP_CYAN | LAP_BRIGHT) : LAP_ATTR(LAP_BLACK, LAP_WHITE))
                           : ok ? DS_TEXT : DS_FAINT;
        lap_hline(x + 1, r, w - 2, ' ', base);
        if (ck == 1) lap_put_cell(x + 1, r, '*', sel ? base : DS_A(LAP_GREEN | LAP_BRIGHT));
        ds_put(x + 3, r, lw, base, "%s", act_label(it[i].act, it[i].label));
        if (it[i].key[0]) ds_put_r(x + w - 2, r, kw, sel ? base : (ok ? DS_A(LAP_YELLOW | LAP_BRIGHT) : DS_FAINT), "%s", it[i].key);
    }
}

static int menu_item_at(int col, int row)
{
    int n;
    const mi_t *it = menu_items(menu_open, &n);
    if (!ds_in(&menu_box, col, row)) return -2;
    const int i = row - menu_box.y - 1;
    if (i < 0 || i >= n || !it[i].label) return -1;
    return i;
}

static int bar_title_at(int col, int row)
{
    for (int m = 0; m < NMENUS; m++) if (ds_in(&bar_title[m], col, row)) return m;
    return -1;
}

/* What can be done where the right button went. */
static void ctx_open(int col, int row)
{
    if (files_on) return;
    ctx_n = 0;
    if (pane_captures_hit(&list, col, row) >= 0) {
        const int i = pane_captures_hit(&list, col, row);
        *ds_follow() = false;
        ui_select_cap(i);
        focus_on(P_CAPS);
        ctx_add("Keep capture", "*", A_STAR);
        ctx_add("Name capture...", "", A_RENAME_CAP);
        ctx_add("Measure again", "F5", A_REDO);
        ctx_add("Modulation is...", "m", A_MOD);
        ctx_add(NULL, NULL, 0);
        ctx_add("Forget capture", "Del", A_FORGET);
    } else if (ds_in(&b_glass, col, row)) {
        ctx_add("Listen", "F2", A_LISTEN);
        ctx_add("Radio...", "F3", A_RADIO);
        ctx_add("Frequency...", "F4", A_FREQ);
        ctx_add("Gain...", "g", A_GAIN);
        ctx_add("Start from a preset...", "p", A_PRESET);
        ctx_add(NULL, NULL, 0);
        ctx_add(ui_prefs()->live == UI_LIVE_WATERFALL ? "Show the spectrum" : "Show the waterfall", "", A_LIVE_FLIP);
        ctx_add(ui_prefs()->wf == DS_WF_HQ ? "Waterfall in colour dots" : "Waterfall in HQ pixels", "q",
                ui_prefs()->wf == DS_WF_HQ ? A_WF_DOTS : A_WF_HQ);
    } else if (ds_in(&b_signal, col, row)) {
        focus_on(P_SIGNAL);
        const int m = trace.trace.w > 0 && ds_in(&trace.trace, col, row) ? pane_trace_msg(&trace, col) : pane_messages_hit(&msgs, col, row);
        if (m >= 0) ui_at.msg = m;
        ctx_add("Zoom in a step", "z", A_ZOOM);
        ctx_add("Whole capture", "", A_WHOLE);
        ctx_add("Next view (I/Q, envelope, freq, demod, waterfall)", "v", A_TRACE_NEXT);
        ctx_add(ui_prefs()->wf == DS_WF_HQ ? "Waterfall in colour dots" : "Waterfall in HQ pixels", "q", ui_prefs()->wf == DS_WF_HQ ? A_WF_DOTS : A_WF_HQ);
        ctx_add(NULL, NULL, 0);
        ctx_add("Measure again", "F5", A_REDO);
        ctx_add("Modulation is...", "m", A_MOD);
        ctx_add("Symbol rate...", "b", A_BAUD);
    } else if (ds_in(&f_rows, col, row) || pane_band_hit(&table, col, row) >= 0) {
        int f = pane_band_hit(&table, col, row);
        if (f < 0) {
            const int i = row - f_rows.y;
            f = i >= 0 && i < (int)sizeof(f_of_row) ? f_of_row[i] : -1;
        }
        if (f < 0) return;
        ui_at.field = ui_at.card = f;
        ctx_add("Name the field...", "", A_FIELD_NAME);
        ctx_add("The field is...", "", A_FIELD_TYPE);
        ctx_add("Type its value...", "t", A_FIELD_VALUE);
        ctx_add(NULL, NULL, 0);
        ctx_add("Remove the field", "", A_FIELD_DEL);
    } else if (ds_in(&table.rows, col, row)) {
        int r;
        int32_t bit;
        if (pane_table_hit(&table, col, row, &r, &bit) && r >= 0) tbl_pick(r, bit);
        focus_on(P_TABLE);
        ctx_add("Edit this row", "F8", A_EDIT);
        ctx_add("Pick or mark a field", "F7", A_FIELD);
        ctx_add("This row is the reference", "a", A_REF);
        ctx_add(NULL, NULL, 0);
        ctx_add("Find fields", "", A_FIND);
        ctx_add("Coding...", "F6", A_CODING);
        ctx_add("Bits as the next kind", "h", A_VIEW_NEXT);
    } else if (ds_in(&b_send, col, row)) {
        focus_on(P_SEND);
        ctx_add("Send", "F9", A_SEND);
        ctx_add("Hear it back", "k", A_HEAR);
        ctx_add("Undo the edits", "u", A_UNDO);
        ctx_add(NULL, NULL, 0);
        ctx_add("Send on...", "", A_SENDON);
        ctx_add("Power...", "w", A_POWER);
        ctx_add("Copies...", "x", A_COPIES);
    }
    if (!ctx_n) return;
    ctx_x = col;
    ctx_y = row + 1;
    ctx_ms = lap_millis();
    menu_open = M_CTX;
    menu_first();
}

/* ---- the bars --------------------------------------------------------------- */

static bool in_window;                  /* the menus are in the desktop window's bar */

static void window_menus(void)
{
    static lap_menu_t row[LAP_MENU_ROWS];
    int n = 0;
    for (int m = 0; m < NMENUS; m++) {
        /* the desktop has a Help of its own: these two rows go under File */
        if (m == NMENUS - 1) break;
        row[n++] = (lap_menu_t){ menus[m].name, NULL, 0, LAP_MENU_TITLE };
        for (int part = 0; part < (m ? 1 : 2); part++) {
            const menu_t *t = part ? &menus[NMENUS - 1] : &menus[m];
            if (part) row[n++] = (lap_menu_t){ NULL, NULL, 0, LAP_MENU_RULE };
            for (int i = 0; i < t->n && n < LAP_MENU_ROWS; i++) {
                const mi_t *it = &t->items[i];
                row[n++] = (lap_menu_t){ it->label ? act_label(it->act, it->label) : NULL, it->key, it->act,
                                         !it->label ? LAP_MENU_RULE : (act_ok(it->act) ? 0 : LAP_MENU_OFF) | (act_check(it->act) == 1 ? LAP_MENU_CHECK : 0) };
            }
        }
    }
    const int pick = lap_menu_bar(row, n);
    in_window = pick >= 0;
    if (in_window && menu_open != M_CTX) menu_close();
    if (pick > 0) act_do(pick);
}

static void draw_menu_bar(void)
{
    lap_hline(0, 0, W, ' ', DS_DIM);
    ds_mark(0, 0, 16);
    int x = 17;
    memset(bar_title, 0, sizeof(bar_title));
    for (int m = 0; m < NMENUS && !in_window; m++) {
        const int w = (int)strlen(menus[m].name) + 2;
        const bool on = menu_open == m;
        bar_title[m] = (ds_box_t){ x, 0, w, 1 };
        ds_put(x, 0, w, on ? LAP_ATTR(LAP_BLACK, LAP_CYAN | LAP_BRIGHT) : DS_TEXT, " %s ", menus[m].name);
        lap_put_cell(x + 1, 0, menus[m].name[0], on ? LAP_ATTR(LAP_BLACK, LAP_CYAN | LAP_BRIGHT) : DS_A(LAP_YELLOW | LAP_BRIGHT));
        x += w;
    }
    /* the radio at the right: name, frequency, state; each opens its setting */
    const ds_radio_t *rx = ds_radio(ds_rx_radio());
    const lap_burst_status_t *st = ds_listen_status();
    const char *state = pane_listen_state();
    const char *name = rx ? rx->info.name : "NO RADIO";
    const char *mhz = ds_mhz(st ? st->center_hz : ds_listen_cfg()->center_hz);
    const int sw = (int)strlen(state), nw = (int)strlen(name), fw = (int)strlen(mhz) + 4;
    int xr = W - 1 - sw;
    bar_state = bar_freq = bar_radio = (ds_box_t){ 0, 0, 0, 0 };
    if (xr - fw - nw - 4 <= x) return;
    const bool live = st && st->state == LAP_BURST_LISTENING;
    ds_put(xr, 0, sw, live ? DS_LIVE : st && st->state == LAP_BURST_PAUSED ? DS_ALARM : DS_DIM, "%s", state);
    bar_state = (ds_box_t){ xr, 0, sw, 1 };
    xr -= fw + 2;
    ds_put(xr, 0, fw, DS_VALUE, "%s MHz", mhz);
    bar_freq = (ds_box_t){ xr, 0, fw, 1 };
    xr -= nw + 2;
    ds_put(xr, 0, nw, rx ? DS_TEXT : DS_WARN, "%s", name);
    bar_radio = (ds_box_t){ xr, 0, nw, 1 };
}

typedef struct { const char *num; const char *label; int act; } fkey_t;
static ds_box_t fk_box[10];

static void draw_fkeys(int y)
{
    const fkey_t fk[10] = {
        { "1", "Help", A_HELP }, { "2", ds_listening() ? "Stop" : "Listen", A_LISTEN }, { "3", "Radio", A_RADIO },
        { "4", "Freq", A_FREQ }, { "5", "Measure", A_REDO }, { "6", "Coding", A_CODING },
        { "7", ui_at.anchor >= 0 ? "Make" : "Field", A_FIELD }, { "8", "Edit", A_EDIT },
        { "9", send_busy() ? "Cancel" : "Send", A_SEND }, { "10", "Menu", A_MENU },
    };
    lap_hline(0, y, W, ' ', DS_DIM);
    int need = 0;
    const int count = in_window ? 9 : 10;       /* F10 is the desktop's there */
    for (int i = 0; i < 10; i++) fk_box[i] = (ds_box_t){ 0, 0, 0, 0 };
    for (int i = 0; i < count; i++) need += (int)strlen(fk[i].num) + (int)strlen(fk[i].label) + 2;
    const bool tight = need > W;
    int x = 0;
    for (int i = 0; i < count; i++) {
        const int nw = (int)strlen(fk[i].num);
        const int lw = tight ? 4 : (int)strlen(fk[i].label);
        const bool ok = act_ok(fk[i].act);
        if (x + nw + lw + 1 > W) continue;
        fk_box[i] = (ds_box_t){ x, y, nw + lw + 1, 1 };
        ds_put(x, y, nw, DS_TEXT, "%s", fk[i].num);
        ds_put(x + nw, y, lw + 1, ok ? LAP_ATTR(LAP_BLACK, LAP_CYAN) : DS_FAINT, "%-*.*s", lw + 1, lw, fk[i].label);
        x += nw + lw + 2;
    }
}

static int fkey_act(int i)
{
    static const int acts[10] = { A_HELP, A_LISTEN, A_RADIO, A_FREQ, A_REDO, A_CODING, A_FIELD, A_EDIT, A_SEND, A_MENU };
    return i >= 0 && i < 10 ? acts[i] : A_NONE;
}

/* ---- panes ------------------------------------------------------------------ */

static uint8_t frame(int p) { return focus == p ? DS_A(LAP_WHITE | LAP_BRIGHT) : DS_FRAME; }

static void empty_signal(int x, int y, int w, int h)
{
    static const char *const art[] = {
        "   _    _   _      _   ",
        "__| |__| |_| |____| |__",
    };
    if (h >= 6 && w >= 26) {
        const int ax = x + (w - 23) / 2, ay = y + (h - 5) / 2;
        ds_put(ax, ay, 23, DS_A(LAP_YELLOW), "%s", art[0]);
        ds_put(ax, ay + 1, 23, DS_A(LAP_YELLOW | LAP_BRIGHT), "%s", art[1]);
        pane_empty(x, ay + 3, w, 2, "nothing picked", "click a capture on the left");
    } else pane_empty(x, y, w, h, "nothing picked", "click a capture on the left");
}

static void signal_pane(ds_box_t b)
{
    const ds_cap_t *c = ds_cap(ds_sel());
    lap_box(b.x, b.y, b.w, b.h, c ? pane_trace_title() : "SIGNAL", frame(P_SIGNAL));
    const int x = b.x + 1, w = b.w - 2;
    int y = b.y + 1, h = b.h - 2;
    trace.trace.w = trace.bar.w = 0;
    msgs.n = 0;
    msgs.rows.w = 0;
    m_keys.n = 0;
    if (!c) { empty_signal(x, y, w, h); return; }
    pane_signal_title(x, y, w);
    y++; h--;
    const int msg_rows = h >= 16 ? 2 : 1;
    const int kw = (w >= 50 && h >= 9) || w >= 66 ? 10 : 0;     /* OPEN stands right of the readings */
    const int est_rows = kw && h >= 9 ? 3 : 2;
    int trace_rows = h - 2 - est_rows - msg_rows;
    if (trace_rows < 3) trace_rows = 3;
    /* a tall pane gives the capture's map and a time ruler a place */
    const int map_rows = trace_rows >= 14 ? 3 : 1, under = map_rows > 1 ? 2 + map_rows : 2;
    trace_rows -= under - 2;
    pane_trace(&trace, x, y, w, trace_rows, map_rows);
    if (drag == DRAG_TRACE && drag_moved) {
        /* the stretch the drag will zoom to, over the bits */
        const int a = drag_col0 < drag_col1 ? drag_col0 : drag_col1, z = drag_col0 < drag_col1 ? drag_col1 : drag_col0;
        const int ya = y + trace_rows;
        lap_hline(a, ya, z - a + 1, '=', DS_A(LAP_YELLOW | LAP_BRIGHT));
        lap_put_cell(a, ya, '[', DS_A(LAP_YELLOW | LAP_BRIGHT));
        lap_put_cell(z, ya, ']', DS_A(LAP_YELLOW | LAP_BRIGHT));
    }
    y += trace_rows + under;
    h -= trace_rows + under;
    if (h <= 0) return;
    if (c->stage < DS_ST_DECODE) {
        ds_put(x, y, w, c->stage == DS_ST_FAILED ? DS_WARN : DS_DIM, "%s",
               c->stage == DS_ST_FAILED ? "could not measure it: Capture > Modulation is..., or F5" : "measuring ...");
        return;
    }
    if (kw && h >= 3 && c->nmsg) {
        const ui_face_t f = { "OPEN", NULL, '\r', false, ui_cap_proto() < 0 };
        ui_strip(&m_keys, x + w - kw, y, kw, 3, 1, LAP_YELLOW | LAP_BRIGHT, &f, 1);
    }
    const int tw = m_keys.n ? w - kw - 1 : w;
    const int e = pane_estimate(c, x, y, tw, h < est_rows ? h : est_rows, false);
    y += e; h -= e;
    if (h > 0) pane_messages(&msgs, c, x, y, tw, h, true);
}

static void table_pane(ds_box_t b)
{
    const int p = ui_cap_proto();
    const ds_proto_t *pr = ds_proto(p);
    lap_box(b.x, b.y, b.w, b.h, "PROTOCOL", frame(P_TABLE));
    const int x = b.x + 1, y = b.y + 1, w = b.w - 2, h = b.h - 2;
    table.rows.w = table.bits.w = 0;
    table.band_y = -1;
    t_keys.n = 0;
    if (!pr) {
        const ds_cap_t *c = ds_cap(ds_sel());
        pane_empty(x, y, w, h, !c ? "no protocol yet" : c->stage < DS_ST_DONE ? "still measuring" : "no bits in this capture",
                   !c ? "every burst that is sliced joins one" : c->stage < DS_ST_DONE ? ds_stage_name(c->stage) : "it may be a chirp or only noise");
        return;
    }
    if (h < 4) return;
    pane_table_title(x, y, w);
    table.still = true;
    /* room under the rows: which bits change, and how long the pulses are */
    const int kh = h >= 10 ? 3 : 0, all = h - 2 - kh, rows = ds_proto_rows(p) + 1;
    const int gap = all - rows >= 7 ? 1 : 0;
    const int spare = all - rows - gap >= 4 ? all - rows - gap : 0;
    pane_table(&table, x, y + 1, w, spare ? rows : all);
    if (spare) {
        int at = y + 1 + rows + gap, room = spare;
        const int mh = room >= 14 ? room / 2 : room;
        if (pane_moves(x, at, w, mh > 12 ? 12 : mh)) { at += (mh > 12 ? 12 : mh) + 1; room = y + 1 + all - at; }
        if (room >= 6) pane_pulses(ds_cap(ds_sel()), x, at, w, room > 13 ? 13 : room);
    }
    pane_field_line(x, y + h - 1 - kh, w);
    if (kh) {
        const ui_face_t f[4] = {
            { "OPEN", NULL, '\r', false, rows < 2 }, { "EDIT", NULL, 'e', false, !act_ok(A_EDIT) },
            { ui_at.anchor >= 0 ? "MARK END" : "FIELD", NULL, 'l', ui_at.anchor >= 0, !act_ok(A_FIELD) },
            { "REFERENCE", NULL, 'a', pr->ref == ui_at.row, !act_ok(A_REF) },
        };
        ui_strip(&t_keys, x, y + h - kh, w, kh, 4, LAP_MAGENTA | LAP_BRIGHT, f, 4);
    }
}

static void field_value(const ds_proto_t *pr, int p, int f, bool ed, char *out, size_t cap)
{
    out[0] = 0;
    if (ed) { send_field_text(pr, f, out, cap); return; }
    int c, m;
    if (!ds_proto_row(p, ui_at.row, &c, &m)) return;
    const uint8_t *bits;
    const uint32_t n = ds_msg_bits(c, m, &bits);
    field_text(&pr->field[f], bits, n, ds_field_value(p, f, ui_at.row), out, cap);
}

static void fields_pane(ds_box_t b)
{
    const int p = field_owner();
    const ds_proto_t *pr = ds_proto(p);
    const bool ed = ds_editing() && pr && pr == send_proto();
    char title[40];
    int c = -1, m = -1;
    if (ed) snprintf(title, sizeof(title), "FIELDS  EDIT %lu.%d", (unsigned long)(ds_cap(ds_edit_cap()) ? ds_cap(ds_edit_cap())->id : 0), ds_edit_msg() + 1);
    else if (pr && ds_proto_row(p, ui_at.row, &c, &m)) snprintf(title, sizeof(title), "FIELDS  ROW %lu.%d", (unsigned long)ds_cap(c)->id, m + 1);
    else snprintf(title, sizeof(title), "FIELDS");
    lap_box(b.x, b.y, b.w, b.h, title, frame(P_FIELDS));
    const int x = b.x + 1, y = b.y + 1, w = b.w - 2, h = b.h - 2;
    f_rows = (ds_box_t){ x, y, w, 0 };
    f_edit = ed;
    f_keys.n = 0;
    if (!pr) { pane_empty(x, y, w, h, "no protocol yet", "pick a capture"); return; }
    if (!pr->nfield) { pane_empty(x, y, w, h, "no fields yet", "drag over bits, or Find fields"); return; }
    int nw = 6;
    for (int f = 0; f < pr->nfield; f++) { const int l = (int)strlen(ds_field_label(pr, f)); if (l > nw) nw = l; }
    if (nw > 12) nw = 12;
    const int bwid = 8;
    f_vx = x + 3 + nw + 1 + bwid;      /* a space off the border, the swatch, the name */
    f_vw = x + w - f_vx;
    f_aw = f_vw < 14 ? f_vw : 14;
    const int kh = h >= 6 ? 3 : 0, rows = h - kh;
    const ds_box_t box = { x, y, w, rows };
    bool moving;
    const int on = ui_list_finger(&f_drag, &box, pr->nfield, &f_top, false, &moving);
    if (on >= 0) ui_at.field = ui_at.card = on;
    if (ui_list_follow(&f_drag, ui_at.field, moving) && ui_at.field >= 0) {
        if (ui_at.field < f_top) f_top = ui_at.field;
        if (ui_at.field >= f_top + rows) f_top = ui_at.field - rows + 1;
    }
    if (f_top > pr->nfield - rows) f_top = pr->nfield - rows;
    if (f_top < 0) f_top = 0;
    static uint8_t changed[DS_BIT_MAX];
    const uint32_t nc = ed ? ds_edit_changed(changed, sizeof(changed)) : 0;
    int shown = 0;
    for (int i = 0; i < rows && i < (int)sizeof(f_of_row); i++) f_of_row[i] = -1;
    for (int i = 0; i < rows && f_top + i < pr->nfield && i < (int)sizeof(f_of_row); i++) {
        const int f = f_top + i, r = y + i;
        const lap_sig_field_t *fd = &pr->field[f];
        const uint8_t ink = ds_field_ink(fd->type);
        const bool pick = f == ui_at.field;
        f_of_row[i] = (int8_t)f;
        if (pick) lap_hline(x, r, w, ' ', DS_PICKED);
        lap_put_cell(x + 1, r, '|', pick ? LAP_ATTR(ink, LAP_BLUE) : DS_A(ink));
        ds_put(x + 3, r, nw, pick ? LAP_ATTR(LAP_WHITE | LAP_BRIGHT, LAP_BLUE) : DS_A(ink), "%s", ds_field_label(pr, f));
        ds_put(x + 4 + nw, r, bwid - 1, pick ? DS_PICKED : DS_DIM, "%u-%u", (unsigned)fd->start, (unsigned)fd->end - 1);
        char val[40];
        field_value(pr, p, f, ed, val, sizeof(val));
        bool edited = false;
        for (uint32_t k = fd->start; k < fd->end && k < nc; k++) if (changed[k]) edited = true;
        const uint8_t va = edited ? DS_EDITED : pick ? LAP_ATTR(LAP_YELLOW | LAP_BRIGHT, LAP_BLUE) : DS_VALUE;
        if (ed && send_numeric(fd) && f_vw >= 6) {
            lap_put_cell(f_vx, r, '<', pick ? LAP_ATTR(LAP_CYAN | LAP_BRIGHT, LAP_BLUE) : DS_A(LAP_CYAN));
            ds_put(f_vx + 2, r, f_aw - 4, va, "%s", val);
            lap_put_cell(f_vx + f_aw - 1, r, '>', pick ? LAP_ATTR(LAP_CYAN | LAP_BRIGHT, LAP_BLUE) : DS_A(LAP_CYAN));
        } else ds_put(f_vx, r, f_vw, va, "%s", val);
        if (fd->type == LAP_SIG_F_CHECKSUM) {
            const int ok = ed ? ds_edit_crc_ok() : (c >= 0 && m >= 0 && m < DS_MSG_MAX ? ds_cap(c)->crc_ok[m] : -1);
            if (ok >= 0) ds_put_r(x + w, r, 3, ok ? DS_GOOD : DS_ALARM, " %s", ok ? "ok" : "!!");
        }
        shown = i + 1;
    }
    f_rows.h = shown;
    if (kh) {
        const bool none = !act_ok(A_FIELD_NAME);
        const ui_face_t f[4] = {
            { "OPEN", NULL, '\r', false, none }, { "NAME", NULL, 'n', false, none },
            { "TYPE", NULL, 'y', false, none }, { "ERASE", NULL, 'x', false, none },
        };
        ui_strip(&f_keys, x, y + h - kh, w, kh, 4, LAP_CYAN | LAP_BRIGHT, f, 4);
    }
}

static void build_send_keys(void)
{
    const ds_send_cfg_t *s = ds_send_cfg();
    const ds_radio_t *t = ds_radio(ds_tx_radio());
    const bool busy = send_busy();
    snprintf(skv[0], sizeof(skv[0]), "%s", t ? t->info.name : "no radio");
    snprintf(skv[2], sizeof(skv[2]), "%d dBm", s->power_dbm);
    skeys[0] = (lap_btn_t){ busy ? "CANCEL" : "SEND", skv[0], 'n', busy, !act_ok(A_SEND), false };
    skeys[1] = (lap_btn_t){ "HEAR", ds_check_radio() < 0 ? "no 2nd" : s->check ? "on" : "off", 'k',
                            s->check && ds_check_radio() >= 0, ds_check_radio() < 0, false };
    skeys[2] = (lap_btn_t){ "POWER", skv[2], 'w', false, false, false };
    skeys[3] = (lap_btn_t){ "UNDO", NULL, 'u', false, !act_ok(A_UNDO), false };
}

/* The send keys as one row of buttons (two when narrow): the word on a
   lit plate, its setting after it. Returns rows used. */
static ds_box_t sk_box[4];
static int send_buttons(int x, int y, int w, int hmax)
{
    build_send_keys();
    int cx = x, cy = y;
    for (int i = 0; i < 4; i++) {
        const lap_btn_t *k = &skeys[i];
        const int lw = (int)strlen(k->label) + 2, vw = k->value ? (int)strlen(k->value) + 1 : 0;
        int bw = lw + vw;
        if (cx > x && cx + bw > x + w) { cx = x; cy++; }
        if (cy >= y + hmax || bw > w) { sk_box[i] = (ds_box_t){ 0, 0, 0, 0 }; continue; }
        const uint8_t plate = k->dim ? DS_FAINT : k->on ? LAP_ATTR(LAP_BLACK, LAP_GREEN | LAP_BRIGHT) : LAP_ATTR(LAP_BLACK, LAP_CYAN);
        ds_put(cx, cy, lw, plate, " %s ", k->label);
        if (vw) ds_put(cx + lw, cy, vw, k->dim ? DS_FAINT : DS_VALUE, " %s", k->value);
        sk_box[i] = (ds_box_t){ cx, cy, bw, 1 };
        cx += bw + 2;
    }
    skeys_drawn = true;
    return cy - y + 1;
}

static void send_pane(ds_box_t b)
{
    lap_box(b.x, b.y, b.w, b.h, "SEND", frame(P_SEND));
    const int x = b.x + 1, y = b.y + 1, w = b.w - 2, h = b.h - 2;
    int r = y;
    for (int i = 0; i < 4; i++) sk_box[i] = (ds_box_t){ 0, 0, 0, 0 };
    if (ds_editing()) {
        pane_edit_title(x, r++, w);
        /* the bits, then where they go and the buttons; the verdict keeps 6 rows */
        const int room = h - 1 - 1 - 2 - 6;
        const int bits_rows = room < 2 ? 2 : room > 8 ? 8 : room;
        r += pane_edit_bits(x, r, w, bits_rows);
        r++;
        pane_tx_line(x, r++, w);
    } else {
        ds_put(x, r++, w, DS_TEXT, "nothing to send yet");
        ds_put(x, r++, w, DS_DIM, "pick a row, F8 edits it");
        r++;
    }
    if (r < y + h) r += send_buttons(x, r, w, 2) + 1;
    if (y + h - r >= 3) pane_verdict(x, r, w, y + h - r);
}

/* Two columns: the tabs sit on the dock's top border, where its pane titles would be. */
static void dock_tabs(int x, int y, int w)
{
    static const char *const name[2] = { "PROTOCOL", "FIELDS + SEND" };
    int xx = x + 2;
    for (int i = 0; i < 2; i++) {
        const int tw = (int)strlen(name[i]) + 2;
        const bool on = dock_tab == i;
        ds_put(xx, y, tw, on ? LAP_ATTR(LAP_BLACK, LAP_CYAN | LAP_BRIGHT) : DS_DIM, " %s ", name[i]);
        b_tab[i] = (ds_box_t){ xx, y, tw, 1 };
        xx += tw + 1;
    }
    if (ds_editing() && dock_tab == 0) ds_put(xx + 1, y, x + w - xx - 1, DS_A(LAP_YELLOW | LAP_BRIGHT), "editing %d.%d", (int)(ds_cap(ds_edit_cap()) ? ds_cap(ds_edit_cap())->id : 0), ds_edit_msg() + 1);
}

/* ---- layout ----------------------------------------------------------------- */

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

/* Neighbouring panes share their border line: each box starts on the last
   column (row) of the one before it. */
static void layout(void)
{
    const int top = 1, ch = H - 3;
    const int lw = clampi(W * 28 / 100, 30, 40);
    three = W >= 118;
    const int rw = three ? clampi(W * 27 / 100, 30, 38) : 0;
    const int cw = W - lw - rw;
    int gh = clampi(ch * 2 / 5, 10, 15);
    if (gh > ch - 5) gh = ch - 5;
    b_glass = (ds_box_t){ 0, top, lw, gh };
    b_caps = (ds_box_t){ 0, top + gh - 1, lw, ch - gh + 1 };
    const int sh = clampi(ch * 45 / 100, 10, 18);
    b_signal = (ds_box_t){ lw - 1, top, cw + 1, sh };
    b_dock = (ds_box_t){ lw - 1, top + sh - 1, cw + 1, ch - sh + 1 };
    b_tab[0] = b_tab[1] = (ds_box_t){ 0, 0, 0, 0 };
    if (three) {
        const int fh = clampi(ch * 2 / 5, 8, 16);
        b_table = b_dock;
        b_fields = (ds_box_t){ lw + cw - 1, top, rw + 1, fh };
        b_send = (ds_box_t){ lw + cw - 1, top + fh - 1, rw + 1, ch - fh + 1 };
        return;
    }
    const ds_box_t none = { 0, 0, 0, 0 };
    if (dock_tab == 0) { b_table = b_dock; b_fields = b_send = none; }
    else {
        const int fw = clampi(b_dock.w * 42 / 100, 26, 40);
        b_table = none;
        b_fields = (ds_box_t){ b_dock.x, b_dock.y, fw, b_dock.h };
        b_send = (ds_box_t){ b_dock.x + fw - 1, b_dock.y, b_dock.w - fw + 1, b_dock.h };
    }
}

/* One pane by its focus index (the glass has none). */
static void draw_pane(int p)
{
    switch (p) {
    case P_CAPS: pane_captures(&list, b_caps.x, b_caps.y, b_caps.w, b_caps.h, frame(P_CAPS), true); break;
    case P_SIGNAL: signal_pane(b_signal); break;
    case P_TABLE: if (b_table.w > 0) table_pane(b_table); break;
    case P_FIELDS: if (b_fields.w > 0) fields_pane(b_fields); break;
    case P_SEND: if (b_send.w > 0) send_pane(b_send); break;
    default: break;
    }
}

/* ---- overlays --------------------------------------------------------------- */

typedef struct { const char *k, *v; } help_t;
static const help_t help_keys[] = {
    { "F2", "listen, stop" }, { "F3", "radio" }, { "F4", "frequency" }, { "F5", "measure again" },
    { "F6", "coding" }, { "F7", "field: pick, mark, make" }, { "F8", "edit the row" }, { "F9", "send, cancel" },
    { "F10 ALT", "menus" }, { "TAB 1-5", "the next pane" }, { "6", "project and files" }, { ", .", "older, newer" }, { "h", "hex, bits, text" },
    { "d", "fade what stays the same" }, { "v V", "signal view" }, { "q", "HQ or dots" }, { "z + - 0", "zoom, all" }, { "*", "keep it" },
    { "o", "all settings" }, { "BACK", "drop a mark, zoom out" },
};
static const help_t help_mouse[] = {
    { "click", "pick" }, { "double-click", "open; a row edits it" }, { "drag on bits", "make a field" },
    { "drag on trace", "zoom to it, then move it" }, { "wheel", "scroll; zoom the trace" }, { "right button", "what can be done there" },
};

static void help_rows(const help_t *t, int n, int kw, int x, int y, int w, int hmax)
{
    for (int i = 0; i < n && i < hmax; i++) {
        ds_put(x, y + i, kw, DS_A(LAP_YELLOW | LAP_BRIGHT), "%s", t[i].k);
        ds_put(x + kw + 1, y + i, w - kw - 1, DS_DIM, "%s", t[i].v);
    }
}

static void draw_keys_help(void)
{
    const int nk = (int)(sizeof(help_keys) / sizeof(help_keys[0])), nm = (int)(sizeof(help_mouse) / sizeof(help_mouse[0]));
    const bool two = W >= 84;
    int w = two ? 80 : 44, h = two ? nk + 4 : nk + nm + 6;
    if (w > W - 2) w = W - 2;
    if (h > H - 2) h = H - 2;
    const int x = (W - w) / 2, y = (H - h) / 2;
    lap_fill(x, y, w, h, ' ', DS_TEXT);
    lap_box(x, y, w, h, "KEYS AND MOUSE", DS_A(LAP_CYAN | LAP_BRIGHT));
    const int inner = h - 3;
    ds_put(x + 3, y + 1, 12, DS_TEXT, "KEYS");
    help_rows(help_keys, nk, 8, x + 3, y + 2, two ? 36 : w - 6, inner - 1);
    if (two) {
        ds_put(x + 42, y + 1, 12, DS_TEXT, "MOUSE");
        help_rows(help_mouse, nm, 14, x + 42, y + 2, w - 45, inner - 1);
    } else if (nk + 3 < inner) {
        ds_put(x + 3, y + 3 + nk, 12, DS_TEXT, "MOUSE");
        help_rows(help_mouse, nm, 14, x + 3, y + 4 + nk, w - 6, inner - nk - 3);
    }
    ds_put(x + 3, y + h - 2, w - 6, DS_FAINT, "any key or click closes this");
}

static void draw_help(void)
{
    if (help == 1) { draw_keys_help(); return; }
    static const char *const about[] = {
        "DISSECT 1.3.0",
        "takes a burst apart and sends it back",
        "",
        "Its ways of measuring, slicing, decoding and",
        "labelling come from Universal Radio Hacker",
        "by Johannes Pohl and Andreas Noack (GPL-3).",
        "",
        "Listens on an LR2021, sends on the second one",
        "and checks what it heard against what it sent.",
    };
    const int n = (int)(sizeof(about) / sizeof(about[0]));
    int lw = 0;
    for (int i = 0; i < n; i++) { const int l = (int)strlen(about[i]); if (l > lw) lw = l; }
    int w = lw + 6, h = n + 4;
    if (w > W - 2) w = W - 2;
    if (h > H - 2) h = H - 2;
    const int x = (W - w) / 2, y = (H - h) / 2;
    lap_fill(x, y, w, h, ' ', DS_TEXT);
    lap_box(x, y, w, h, "ABOUT", DS_A(LAP_CYAN | LAP_BRIGHT));
    for (int i = 0; i < n && 1 + i < h - 2; i++)
        ds_put(x + 3, y + 1 + i, w - 6, i == 0 ? DS_A(LAP_CYAN | LAP_BRIGHT) : i == 1 ? DS_TEXT : DS_DIM, "%s", about[i]);
    ds_put(x + 3, y + h - 2, w - 6, DS_FAINT, "any key or click closes this");
}

/* ---- the pointer -------------------------------------------------------------- */

static void drag_begin(int px, int py, int cw, int ch)
{
    const int col = px / cw, row = py / ch;
    drag = DRAG_NONE;
    drag_moved = false;
    drag_col0 = drag_col1 = col;
    if (help || menu_open >= 0 || files_on || ui_tray_up()) return;
    if (ds_in(&table.bits, col, row)) {
        int r;
        int32_t bit;
        if (pane_table_hit(&table, col, row, &r, &bit) && r >= 0 && bit >= 0) { drag = DRAG_TABLE; drag_bit0 = bit; }
    } else if (ds_in(&trace.trace, col, row) && !ui_at.zoom_last) drag = DRAG_TRACE;
    else if (sig_grab(&trace, px, py, cw, ch)) drag = DRAG_HOLD;
}

static void drag_move(int col, int row)
{
    (void)row;
    if (drag == DRAG_TABLE && ui_picking()) {     /* up or down: it picks rows, and marks nothing */
        if (drag_moved) ui_at.anchor = -1;
        drag = DRAG_NONE;
        drag_moved = false;
    }
    if (drag == DRAG_NONE || col == drag_col1) return;
    drag_col1 = col;
    if (col != drag_col0) drag_moved = true;
    switch (drag) {
    case DRAG_TABLE: {
        const int32_t bit = pane_table_bit(&table, col);
        if (bit != drag_bit0) { ui_at.anchor = drag_bit0; ui_at.cursor = bit; focus_on(P_TABLE); }
        break;
    }
    case DRAG_TRACE:
        if (col < trace.trace.x) drag_col1 = trace.trace.x;
        if (col >= trace.trace.x + trace.trace.w) drag_col1 = trace.trace.x + trace.trace.w - 1;
        break;
    default: break;
    }
}

static void drag_end(int col, int row)
{
    drag_move(col, row);
    if (drag != DRAG_NONE && drag_moved) {
        drag_end_ms = lap_millis();
        if (drag == DRAG_TABLE) {
            const int bpc = ds_bits_per_cell(ui_prefs()->view);
            const int32_t span = ui_at.cursor > drag_bit0 ? ui_at.cursor - drag_bit0 : drag_bit0 - ui_at.cursor;
            if (ui_at.anchor >= 0 && span >= bpc) tbl_make_field(ui_at.anchor, ui_at.cursor);
            else ui_at.anchor = -1;
        } else if (drag == DRAG_TRACE) {
            const int a = drag_col0 < drag_col1 ? drag_col0 : drag_col1, z = drag_col0 < drag_col1 ? drag_col1 : drag_col0;
            if (z - a >= 2) { focus_on(P_SIGNAL); sig_zoom_to(pane_trace_pair(&trace, a), pane_trace_pair(&trace, z + 1)); }
        }
    }
    drag = DRAG_NONE;
    drag_moved = false;
}

static void pointer(void)
{
    lap_input_event_t ev;
    int cw = 8, ch = 16;
    lap_cell_px(&cw, &ch);
    if (cw <= 0 || ch <= 0) return;
    for (int guard = 0; guard < 64 && lap_input_next(&ev) == 1; guard++) {
        const int col = ev.x / cw, row = ev.y / ch;
        switch (ev.kind) {
        case LAP_INPUT_POINTER_MOVE:
            mouse_col = col; mouse_row = row;
            if (menu_open >= 0) {
                const int i = menu_item_at(col, row);
                if (i >= 0) menu_sel = i;
                const int m = bar_title_at(col, row);
                if (m >= 0 && menu_open != M_CTX && m != menu_open) menu_bar_open(m);
            }
            if (!(ev.buttons & LAP_BUTTON_LEFT)) break;
            if (drag == DRAG_HOLD) (void)sig_drag(ev.x, ev.y);
            else drag_move(col, row);
            break;
        case LAP_INPUT_POINTER_DOWN:
            mouse_col = col; mouse_row = row;
            if (ev.button == 2) { if (!help) { menu_close(); ctx_open(col, row); } }
            else if (ev.button == 0) drag_begin(ev.x, ev.y, cw, ch);
            break;
        case LAP_INPUT_POINTER_UP:
            if (ev.button != 0) break;
            if (drag == DRAG_HOLD) {
                if (sig_drop()) { drag_end_ms = lap_millis(); focus_on(P_SIGNAL); }
                drag = DRAG_NONE;
            } else drag_end(col, row);
            break;
        case LAP_INPUT_FOCUS_LOST:
        case LAP_INPUT_RELEASE_ALL:
            if (drag == DRAG_HOLD) (void)sig_drop();
            if (drag == DRAG_TABLE && drag_moved) ui_at.anchor = -1;   /* a drag cut short makes nothing */
            drag = DRAG_NONE;
            drag_moved = false;
            break;
        default: break;
        }
    }
}

/* ---- draw ------------------------------------------------------------------- */

void desk_draw(void)
{
    W = lap_cols();
    H = lap_rows();
    pointer();
    layout();
    skeys_drawn = false;
    window_menus();
    draw_menu_bar();
    if (files_take_close()) files_on = false;
    if (files_on) {
        files_draw(0, 1, W, H - 3, true);
        ui_status_line(0, H - 2, W);
        draw_fkeys(H - 1);
        ui_tray_draw(W / 6, W - W / 6 * 2, H - 2, LAP_BLUE);
        if (menu_open >= 0) draw_drop(bar_title[menu_open].x, 1, menu_open);
        if (help) draw_help();
        return;
    }
    if (b_table.w <= 0) { table.rows.w = table.bits.w = 0; table.band_y = -1; }
    if (b_fields.w <= 0) f_rows = (ds_box_t){ 0, 0, 0, 0 };
    pane_glass(b_glass.x, b_glass.y, b_glass.w, b_glass.h);
    /* the focused pane last, so its lit border wins the shared lines */
    for (int p = 0; p < P_COUNT; p++)
        if (p != focus) draw_pane(p);
    draw_pane(focus);
    if (!three) dock_tabs(b_dock.x, b_dock.y, b_dock.w);
    ui_status_line(0, H - 2, W);
    draw_fkeys(H - 1);
    ui_tray_draw(0, W / 2, H - 2, LAP_CYAN);
    if (menu_open == M_CTX) draw_drop(ctx_x, ctx_y, M_CTX);
    else if (menu_open >= 0) draw_drop(bar_title[menu_open].x, 1, menu_open);
    if (help) draw_help();
}

/* ---- keys ------------------------------------------------------------------- */

/* TAB walks every pane; in two columns it turns the tab on the way */
static void focus_step(int d) { focus_on((focus + d + P_COUNT) % P_COUNT); }

static bool letter(char k)
{
    switch (k) {
    case 'o': act_do(A_OPTIONS); return true;
    case 'r': act_do(A_RADIO); return true;
    case 'f': act_do(A_FREQ); return true;
    case 's': act_do(A_LISTEN); return true;
    case 'p': act_do(A_PRESET); return true;
    case 'g': act_do(A_GAIN); return true;
    case ',': act_do(A_OLDER); return true;
    case '.': act_do(A_NEWER); return true;
    case 'v': act_do(A_TRACE_NEXT); return true;
    case 'V': ui_prefs()->trace = (uint8_t)ds_trace_step(ui_prefs()->trace, -1); return true;
    case 'q': act_do(ui_prefs()->wf == DS_WF_HQ ? A_WF_DOTS : A_WF_HQ); return true;
    case 'z': act_do(A_ZOOM); return true;
    case 'm': act_do(A_MOD); return true;
    case 'b': act_do(A_BAUD); return true;
    case 'h': act_do(A_VIEW_NEXT); return true;
    case 'd': act_do(A_FADE); return true;
    case 'c': act_do(A_CODING); return true;
    case 'l': act_do(A_FIELD); return true;
    case 'a': act_do(A_REF); return true;
    case 'e': act_do(A_EDIT); return true;
    case 'n': act_do(A_SEND); return true;
    case 'k': act_do(A_HEAR); return true;
    case 'u': act_do(A_UNDO); return true;
    case 'w': act_do(A_POWER); return true;
    case 'x': act_do(A_COPIES); return true;
    case 't': act_do(A_FIELD_VALUE); return true;
    case '*': act_do(A_STAR); return true;
    case '1': case '2': case '3': case '4': case '5': if (files_on) act_do(A_FILES); focus_on(k - '1'); return true;
    case '6': act_do(A_FILES); return true;
    case 'y': act_do(A_FIELD_TYPE); return true;
    case '0': sig_zoom_all(); return true;
    case '+': case '=': case '-': {
        const int d = k == '-' ? -1 : +1;
        if (focus == P_SIGNAL) sig_zoom_mid(d > 0 ? 2.0f : 0.5f);
        else if (ui_at.field >= 0 && ds_editing()) send_field_step(ui_at.field, d);
        return true;
    }
    default: return false;
    }
}

static bool menu_key(lap_key_t key, char ch)
{
    switch (key) {
    case LAP_KEY_UP: case LAP_KEY_WHEEL_UP: menu_move(-1); return true;
    case LAP_KEY_DOWN: case LAP_KEY_WHEEL_DOWN: menu_move(+1); return true;
    case LAP_KEY_LEFT: if (menu_open != M_CTX) menu_bar_open(menu_open - 1); return true;
    case LAP_KEY_RIGHT: if (menu_open != M_CTX) menu_bar_open(menu_open + 1); return true;
    case LAP_KEY_ENTER: menu_run(); return true;
    case LAP_KEY_BACK: case LAP_KEY_F10: case LAP_KEY_ALT: case LAP_KEY_MENU: menu_close(); return true;
    case LAP_KEY_CHAR: {
        const char k = ch >= 'A' && ch <= 'Z' ? (char)(ch - 'A' + 'a') : ch;
        if (menu_open != M_CTX)
            for (int m = 0; m < NMENUS; m++) if (menus[m].hot == k) { menu_bar_open(m); return true; }
        return true;
    }
    default: return true;
    }
}

static void wheel(int d)
{
    int p = focus;
    if (mouse_col >= 0) {
        if (ds_in(&b_caps, mouse_col, mouse_row)) p = P_CAPS;
        else if (ds_in(&b_signal, mouse_col, mouse_row)) p = P_SIGNAL;
        else if (ds_in(&b_table, mouse_col, mouse_row)) p = P_TABLE;
        else if (ds_in(&b_fields, mouse_col, mouse_row)) p = P_FIELDS;
    }
    switch (p) {
    case P_CAPS: ui_step_cap(-d); break;          /* the list is newest first */
    case P_SIGNAL:
        if (ds_in(&trace.trace, mouse_col, mouse_row)) sig_zoom_wheel(pane_trace_pair(&trace, mouse_col), d);
        else { const ds_cap_t *c = ds_cap(ds_sel()); if (c && c->nmsg) { ui_at.msg += d; if (ui_at.msg < 0) ui_at.msg = 0; if (ui_at.msg >= c->nmsg) ui_at.msg = c->nmsg - 1; } }
        break;
    case P_TABLE: tbl_move(d * 3, 0); break;
    case P_FIELDS: {
        const ds_proto_t *pr = ds_proto(field_owner());
        if (!pr || !pr->nfield) break;
        ui_at.field += d;
        if (ui_at.field < 0) ui_at.field = 0;
        if (ui_at.field >= pr->nfield) ui_at.field = pr->nfield - 1;
        ui_at.card = ui_at.field;
        break;
    }
    default: break;
    }
}

bool desk_key(lap_key_t key, char ch)
{
    if (help) { help = 0; return true; }
    if (menu_open >= 0) return menu_key(key, ch);
    if (ui_tray_key(key, ch)) return true;
    if (files_on) {
        const char k = ch >= 'A' && ch <= 'Z' ? (char)(ch - 'A' + 'a') : ch;
        if (files_key(key, k)) return true;
        if (key == LAP_KEY_BACK) { act_do(A_FILES); return true; }
        if (key == LAP_KEY_CHAR && !(k && strchr("or123456", k))) return true;
        if (key == LAP_KEY_TAB || key == LAP_KEY_LEFT || key == LAP_KEY_RIGHT) return true;
    }
    switch (key) {
    case LAP_KEY_F1: act_do(A_HELP); return true;
    case LAP_KEY_F2: act_do(A_LISTEN); return true;
    case LAP_KEY_F3: act_do(A_RADIO); return true;
    case LAP_KEY_F4: act_do(A_FREQ); return true;
    case LAP_KEY_F5: act_do(A_REDO); return true;
    case LAP_KEY_F6: act_do(A_CODING); return true;
    case LAP_KEY_F7: act_do(A_FIELD); return true;
    case LAP_KEY_F8: act_do(A_EDIT); return true;
    case LAP_KEY_F9: act_do(A_SEND); return true;
    case LAP_KEY_F10: case LAP_KEY_ALT: case LAP_KEY_MENU: menu_bar_open(0); return true;
    case LAP_KEY_TAB: focus_step(+1); return true;
    case LAP_KEY_WHEEL_UP: wheel(-1); return true;
    case LAP_KEY_WHEEL_DOWN: wheel(+1); return true;
    case LAP_KEY_BACK:
        if (ui_at.anchor >= 0) { ui_at.anchor = -1; return true; }
        if (ui_at.zoom_last && focus == P_SIGNAL) { ui_at.zoom_first = ui_at.zoom_last = 0; return true; }
        return false;                           /* home */
    case LAP_KEY_CHAR: return letter(ch >= 'A' && ch <= 'Z' ? (char)(ch - 'A' + 'a') : ch);
    default: break;
    }
    const int bpc = ds_bits_per_cell(ui_prefs()->view);
    switch (focus) {
    case P_CAPS:
        if (key == LAP_KEY_UP) { ui_step_cap(+1); return true; }
        if (key == LAP_KEY_DOWN) { ui_step_cap(-1); return true; }
        if (key == LAP_KEY_ENTER) { if (ds_sel() >= 0) focus_on(P_SIGNAL); return true; }
        if (key == LAP_KEY_DELETE) { act_do(A_FORGET); return true; }
        break;
    case P_SIGNAL: {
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
            focus_on(P_TABLE);
            return true;
        }
        break;
    }
    case P_TABLE:
        if (key == LAP_KEY_UP) { tbl_move(-1, 0); return true; }
        if (key == LAP_KEY_DOWN) { tbl_move(+1, 0); return true; }
        if (key == LAP_KEY_LEFT) { tbl_move(0, -bpc); return true; }
        if (key == LAP_KEY_RIGHT) { tbl_move(0, +bpc); return true; }
        if (key == LAP_KEY_HOME) { ui_at.cursor = 0; ui_at.col0 = 0; return true; }
        if (key == LAP_KEY_PGUP) { tbl_move(-(table.rows.h > 1 ? table.rows.h - 1 : 1), 0); return true; }
        if (key == LAP_KEY_PGDN) { tbl_move(table.rows.h > 1 ? table.rows.h - 1 : 1, 0); return true; }
        if (key == LAP_KEY_ENTER) { act_do(A_EDIT); return true; }
        if (key == LAP_KEY_DELETE) { act_do(A_FIELD_DEL); return true; }
        break;
    case P_FIELDS:
        if (key == LAP_KEY_UP) { wheel(-1); return true; }
        if (key == LAP_KEY_DOWN) { wheel(+1); return true; }
        if (key == LAP_KEY_LEFT || key == LAP_KEY_RIGHT) { if (ds_editing()) send_field_step(ui_at.field, key == LAP_KEY_LEFT ? -1 : +1); return true; }
        if (key == LAP_KEY_ENTER) { act_do(ds_editing() ? A_FIELD_VALUE : A_FIELD_TYPE); return true; }
        if (key == LAP_KEY_DELETE) { act_do(A_FIELD_DEL); return true; }
        break;
    default:
        if (key == LAP_KEY_ENTER) { act_do(A_SEND); return true; }
        break;
    }
    return false;
}

/* ---- clicks ----------------------------------------------------------------- */

/* The picked message's row, shown in the table. */
static void open_message(int m)
{
    const int r = ui_row_of(ui_cap_proto(), ds_sel(), m);
    if (r >= 0) { ui_at.row = r; focus_on(P_TABLE); }
}

/* The keys drawn in the panes. */
static bool pane_keys(int col, int row)
{
    char k = pane_captures_key(&list, col, row);
    if (k) {
        focus_on(k == '\r' ? P_TABLE : P_CAPS);
        if (k == '6') act_do(A_FILES);
        return true;
    }
    if ((k = ui_strip_hit(&m_keys, col, row)) != 0) { if (k == '\r') open_message(ui_at.msg < 0 ? 0 : ui_at.msg); return true; }
    if (b_table.w > 0 && (k = ui_strip_hit(&t_keys, col, row)) != 0) {
        focus_on(P_TABLE);
        if (k == '\r') { ui_show_row(); focus_on(P_SIGNAL); }
        else if (k != ' ') (void)letter(k);
        return true;
    }
    if (b_fields.w > 0 && (k = ui_strip_hit(&f_keys, col, row)) != 0) {
        focus_on(P_FIELDS);
        if (k == '\r') act_do(f_edit ? A_FIELD_VALUE : A_EDIT);
        else if (k != ' ') act_do(k == 'n' ? A_FIELD_NAME : k == 'y' ? A_FIELD_TYPE : A_FIELD_DEL);
        return true;
    }
    return false;
}

bool desk_touch(int col, int row)
{
    if (ui_picking()) return true;                          /* the end of a slide through a list */
    if (help) { help = 0; return true; }
    if (lap_millis() - drag_end_ms < 250u) return true;     /* the end of a drag, not a click */
    const uint32_t now = lap_millis();
    const bool dbl = col == click_col && row == click_row && now - click_ms < 400u;
    click_ms = now; click_col = col; click_row = row;
    if (menu_open == M_CTX && now - ctx_ms < 200u && col == ctx_x && row == ctx_y - 1) return true;  /* the right button's own press */
    if (menu_open >= 0) {
        const int i = menu_item_at(col, row);
        if (i >= 0) { menu_sel = i; menu_run(); return true; }
        const int m = bar_title_at(col, row);
        if (m >= 0 && m != menu_open) { menu_bar_open(m); return true; }
        menu_close();
        return true;
    }
    if (ui_tray_touch(col, row)) return true;
    if (row == 0) {
        const int m = bar_title_at(col, row);
        if (m >= 0) { menu_bar_open(m); return true; }
        if (ds_in(&bar_radio, col, row)) { act_do(A_RADIO); return true; }
        if (ds_in(&bar_freq, col, row)) { act_do(A_FREQ); return true; }
        if (ds_in(&bar_state, col, row)) { act_do(A_LISTEN); return true; }
        return true;
    }
    if (row == H - 1) {
        for (int i = 0; i < 10; i++) if (ds_in(&fk_box[i], col, row)) { act_do(fkey_act(i)); return true; }
        return true;
    }
    if (row == H - 2) {
        const ds_note_t *n = ds_note();
        if (n && n->key) letter(n->key);
        return true;
    }
    if (files_on) return files_touch(col, row);
    if (pane_keys(col, row)) return true;
    for (int i = 0; i < 2; i++) if (ds_in(&b_tab[i], col, row)) { dock_tab = i; focus_on(i ? P_FIELDS : P_TABLE); return true; }
    /* the captures */
    const int ci = pane_captures_hit(&list, col, row);
    if (ci >= 0) {
        focus_on(P_CAPS);
        *ds_follow() = false;
        ui_select_cap(ci);
        if (dbl) focus_on(P_TABLE);
        return true;
    }
    if (ci == -1 || ds_in(&b_caps, col, row)) { focus_on(P_CAPS); return true; }
    if (ds_in(&b_glass, col, row)) { act_do(A_FREQ); return true; }
    /* the signal */
    if (ds_in(&b_signal, col, row)) {
        focus_on(P_SIGNAL);
        if (ds_in(&trace.trace, col, row) || (trace.trace.w > 0 && row == trace.trace.y + trace.trace.h)) {
            const int m = pane_trace_msg(&trace, col);
            if (dbl) { if (sig_zoom_deepest()) sig_zoom_all(); else sig_zoom_at(pane_trace_pair(&trace, col), 4.0f); }
            else if (m >= 0) ui_at.msg = m;
            return true;
        }
        if (ds_in(&trace.bar, col, row)) return true;       /* sig_grab already brought the window there */
        const int m = pane_messages_hit(&msgs, col, row);
        if (m >= 0) {
            ui_at.msg = m;
            if (dbl) open_message(m);
        }
        return true;
    }
    /* the table */
    if (b_table.w > 0 && ds_in(&b_table, col, row)) {
        focus_on(P_TABLE);
        const int p = ui_cap_proto();
        const int f = pane_band_hit(&table, col, row);
        if (f != -2) {
            if (f >= 0 && (f == ui_at.field || dbl)) ui_field_type(p, f);
            else ui_at.field = ui_at.card = f;
            return true;
        }
        int r;
        int32_t bit;
        if (pane_table_hit(&table, col, row, &r, &bit) && r >= 0) {
            if (dbl) { tbl_pick(r, bit); act_do(A_EDIT); return true; }
            const bool same = r == ui_at.row && bit >= 0 && bit == ui_at.cursor;
            tbl_pick(r, bit);
            if (same) tbl_field_key();
            else if (bit >= 0) { const int ff = tbl_field_at_cursor(); if (ff >= 0) ui_at.field = ui_at.card = ff; }
        }
        return true;
    }
    /* the fields */
    if (b_fields.w > 0 && ds_in(&b_fields, col, row)) {
        focus_on(P_FIELDS);
        const int i = row - f_rows.y;
        if (!ds_in(&f_rows, col, row) || i < 0 || i >= (int)sizeof(f_of_row) || f_of_row[i] < 0) return true;
        const int f = f_of_row[i];
        const ds_proto_t *pr = ds_proto(field_owner());
        const bool num = pr && f < pr->nfield && send_numeric(&pr->field[f]);
        const bool was = f == ui_at.field;
        ui_at.field = ui_at.card = f;
        if (f_edit && col >= f_vx) {
            if (num && col == f_vx) send_field_step(f, -1);
            else if (num && col == f_vx + f_aw - 1) send_field_step(f, +1);
            else if (was || dbl) ui_type_field_value(f);
        } else if (dbl) ui_name_field(field_owner(), f);
        return true;
    }
    /* sending */
    if (b_send.w > 0 && ds_in(&b_send, col, row)) {
        focus_on(P_SEND);
        if (skeys_drawn)
            for (int k = 0; k < 4; k++)
                if (ds_in(&sk_box[k], col, row)) { if (!skeys[k].dim) letter(skeys[k].key); break; }
        return true;
    }
    return false;
}
