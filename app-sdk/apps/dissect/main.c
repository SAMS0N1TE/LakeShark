/* DISSECT: take a radio burst apart and put it back on the air.
 *
 * Listens for bursts on any radio with burst capture (the LR2021s, the
 * simulator), keeps each one, finds its modulation, symbol rate, coding and
 * fields, lets the owner change a message, and sends it again. On a board
 * with two LR2021s one sends while the other listens, and every send is
 * heard back and compared bit for bit.
 *
 * The analysis follows Universal Radio Hacker (github.com/jopohl/urh,
 * GPL-3) through the SDK's lap_sig library.
 *
 * Two layouts over one core (ds_core.c): the handheld pages (ds_hand.c,
 * thumb keys and every action on a key) and, in a desk window of 90 x 24
 * cells or more, the desk layout (ds_desk.c, panes, menus and the mouse).
 * This file holds what both share: the OPTIONS tree, the RADIO list, the
 * keypads and text boxes, and the status line.
 */
#include "ds_ui.h"
#include "ds_store.h"
#include "lap_dissect.h"
#include <stdio.h>
#include <string.h>
#include "lap_c6_panel.h"

/* A pulse train over a cut line over coloured fields. */
LAP_ICON_PX("....................",
            "..eeee....eeee..ee..",
            "..e..e....e..e..ee..",
            "..e..e....e..e..ee..",
            "..e..e....e..e..ee..",
            "eee..eeeeee..eeeeeee",
            "....................",
            "9.9.9.9.9.9.9.9.9.9.",
            "....................",
            "....................",
            "dddd.bbbbbb.aaa.9999",
            "dddd.bbbbbb.aaa.9999",
            "dddd.bbbbbb.aaa.9999",
            "....................",
            "8888.888888.888.8888",
            "....................",
            "....................",
            "....................");

ui_focus_t ui_at = { -1, 0, -1, -1, 0, 0, 0, 0, 0, -1 };
static bool desk_now;

ui_prefs_t *ui_prefs(void) { return (ui_prefs_t *)ds_ui_prefs(); }
bool ui_desk(void) { return desk_now; }

static void prefs_check(void)
{
    ui_prefs_t *p = ui_prefs();
    if (p->magic != UI_PREFS_MAGIC) {
        memset(p, 0, sizeof(*p));
        p->magic = UI_PREFS_MAGIC;
        p->view = DS_VIEW_HEX;
        p->trace = DS_TR_ENV;
        p->diff = 1;
    }
    /* bytes an older version saved as something else start over */
    if (p->trace < DS_TR_ENV || p->trace > DS_TR_LAST) p->trace = DS_TR_ENV;
    if (p->wf > DS_WF_DOTS) p->wf = DS_WF_HQ;
    if (p->live > UI_LIVE_SPECTRUM) p->live = UI_LIVE_WATERFALL;
    if (p->sort >= PJ_SORTS) p->sort = PJ_BY_TIME;
}

static void pick_layout(void)
{
    const int W = lap_cols(), H = lap_rows();
    const ui_prefs_t *p = ui_prefs();
    if (p->layout == UI_LAYOUT_DESK) desk_now = W >= 70 && H >= 20;
    else if (p->layout == UI_LAYOUT_HAND) desk_now = false;
    else desk_now = W >= 90 && H >= 24;     /* the house rule for a desk window */
}

/* ---- selection ------------------------------------------------------------ */

static void reset_capture_view(void)
{
    ui_at.msg = -1;
    ui_at.zoom_first = ui_at.zoom_last = 0;
    ui_at.card = 0;
    ui_at.anchor = -1;
}

void ui_select_cap(int c)
{
    if (c < 0 || c >= ds_caps()) return;
    if (c != ds_sel()) reset_capture_view();
    ds_select(c);
    const int p = ui_cap_proto();
    const ds_cap_t *k = ds_cap(c);
    if (k && k->nmsg && ui_at.msg < 0) ui_at.msg = 0;
    if (p >= 0 && ui_at.msg >= 0) {
        const int r = ui_row_of(p, c, ui_at.msg);
        if (r >= 0) ui_at.row = r;
    }
}

void ui_step_cap(int d)
{
    const int n = ds_caps();
    if (!n) return;
    int c = ds_sel();
    c = c < 0 ? n - 1 : c + d;
    if (c < 0) c = 0;
    if (c >= n) c = n - 1;
    *ds_follow() = false;
    ui_select_cap(c);
}

int ui_cap_proto(void)
{
    const ds_cap_t *c = ds_cap(ds_sel());
    return c ? c->proto : -1;
}

int ui_row_of(int p, int c, int m)
{
    const int n = ds_proto_rows(p);
    for (int k = 0; k < n; k++) {
        int kc, km;
        if (ds_proto_row(p, k, &kc, &km) && kc == c && km == m) return k;
    }
    return -1;
}

/* ---- modal boxes ---------------------------------------------------------- */

enum { DLG_NONE = 0, DLG_RENAME_CAP, DLG_RENAME_PROTO, DLG_NAME_FIELD, DLG_FIELD_HEX, DLG_ASK, DLG_CONFIRM };
static void (*ask_done)(const char *text);
static void (*confirm_yes)(void);
static int dlg_h, dlg_kind, dlg_a, dlg_b;

static void dialog_open(int h, int kind, int a, int b)
{
    if (h <= 0) { lap_log("dissect dialog %d refused %d", kind, h); return; }
    dlg_h = h; dlg_kind = kind; dlg_a = a; dlg_b = b;
}

static int hexval(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

static void dialogs(void)
{
    if (dlg_h <= 0) return;
    static char text[256];
    int v = -1;
    const int r = lap_dialog_poll(dlg_h, text, sizeof(text), &v);
    if (r == 0) return;
    const int kind = dlg_kind;
    dlg_h = 0; dlg_kind = 0;
    if (r != 1) return;
    switch (kind) {
    case DLG_RENAME_CAP: ds_cap_rename(dlg_a, text); break;
    case DLG_RENAME_PROTO: ds_proto_rename(dlg_a, text); break;
    case DLG_NAME_FIELD: ds_field_name(dlg_a, dlg_b, text); break;
    case DLG_FIELD_HEX: {
        /* hex digits, right aligned into the field: a wide field takes its
           value as bits through ds_edit_put */
        const ds_cap_t *c = ds_cap(ds_edit_cap());
        const ds_proto_t *p = c ? ds_proto(c->proto) : NULL;
        if (!p || dlg_a < 0 || dlg_a >= p->nfield) break;
        const lap_sig_field_t *f = &p->field[dlg_a];
        const uint32_t width = (uint32_t)(f->end - f->start);
        static uint8_t bits[LAP_BITS_MAX];
        if (width > sizeof(bits)) break;
        memset(bits, 0, width);
        uint32_t at = width;
        for (int i = (int)strlen(text) - 1; i >= 0 && at > 0; i--) {
            const int h = hexval(text[i]);
            if (h < 0) continue;
            for (int k = 0; k < 4 && at > 0; k++) bits[--at] = (uint8_t)((h >> k) & 1);
        }
        ds_edit_put(f->start, width, bits);
        break;
    }
    case DLG_ASK: if (ask_done) ask_done(text); break;
    case DLG_CONFIRM: if (v == 1 && confirm_yes) confirm_yes(); break;
    default: break;
    }
}

void ui_ask(const char *prompt, const char *now, int max, void (*done)(const char *text))
{
    if (ui_modal()) return;
    ask_done = done;
    dialog_open(lap_text_input(prompt, now, max, 0), DLG_ASK, 0, 0);
}

void ui_confirm(const char *question, void (*yes)(void))
{
    if (ui_modal()) return;
    confirm_yes = yes;
    dialog_open(lap_confirm(question), DLG_CONFIRM, 0, 0);
}

bool ui_modal(void)
{
    return dlg_h > 0 || lap_ui_overlay() || lap_options_showing();
}

void ui_rename_capture(int c)
{
    const ds_cap_t *k = ds_cap(c);
    if (!k || ui_modal()) return;
    dialog_open(lap_text_input("Name this capture", k->name, DS_NAME_LEN - 1, 0), DLG_RENAME_CAP, c, 0);
}

void ui_rename_protocol(int p)
{
    const ds_proto_t *k = ds_proto(p);
    if (!k || ui_modal()) return;
    dialog_open(lap_text_input("Name this protocol", k->name, (int)sizeof(k->name) - 1, 0), DLG_RENAME_PROTO, p, 0);
}

void ui_name_field(int p, int f)
{
    const ds_proto_t *k = ds_proto(p);
    if (!k || f < 0 || f >= k->nfield || ui_modal()) return;
    dialog_open(lap_text_input("Name this field", ds_field_label(k, f), 11, 0), DLG_NAME_FIELD, p, f);
}

/* ---- lists ---------------------------------------------------------------- */

static int pick_map[16];      /* radios, or power levels */
static int pick_n;

static const char *radio_role(int i)
{
    static char s[48];
    const ds_radio_t *r = ds_radio(i);
    if (!r) return "";
    if (!r->info.present) snprintf(s, sizeof(s), "not fitted");
    else if (r->info.why[0] && !r->can_listen) snprintf(s, sizeof(s), "%s", r->info.why);
    else if (!r->can_listen && !r->can_send) snprintf(s, sizeof(s), "no burst capture or raw send");
    else {
        const bool l = i == ds_rx_radio(), t = i == ds_tx_radio();
        snprintf(s, sizeof(s), "%s%s%s%s", l && t ? "listens and sends" : l ? "listens" : t ? "sends" : "ready",
                 r->info.busy ? ", busy" : "", r->can_listen ? "" : ", send only", r->can_send ? "" : ", listen only");
    }
    return s;
}

static void radio_done(int index)
{
    if (index < 0 || index >= pick_n) return;
    if (pick_map[index] == -2) { ui_pick_send_radio(); return; }
    ds_set_rx_radio(pick_map[index]);
}

void ui_pick_radio(void)
{
    if (ui_modal() || !lap_picker_open("RADIO", radio_done)) return;
    pick_n = 0;
    for (int i = 0; i < ds_radios() && pick_n < LAP_RADIOS_MAX; i++) {
        const ds_radio_t *r = ds_radio(i);
        if (!r || !r->can_listen) continue;
        lap_picker_add(r->info.name, radio_role(i));
        pick_map[pick_n++] = i;
    }
    const ds_radio_t *t = ds_radio(ds_tx_radio());
    static char send[40];
    snprintf(send, sizeof(send), "SEND ON: %s", t ? t->info.name : "none");
    lap_picker_add(send, "the radio that transmits");
    pick_map[pick_n++] = -2;
    for (int k = 0; k < pick_n; k++) if (pick_map[k] == ds_rx_radio()) lap_picker_select(k);
}

static void send_radio_done(int index)
{
    if (index >= 0 && index < pick_n) ds_set_tx_radio(pick_map[index]);
}

void ui_pick_send_radio(void)
{
    if (lap_ui_overlay() || !lap_picker_open("SEND ON", send_radio_done)) return;
    pick_n = 0;
    for (int i = 0; i < ds_radios() && pick_n < LAP_RADIOS_MAX; i++) {
        const ds_radio_t *r = ds_radio(i);
        if (!r || !r->can_send) continue;
        lap_picker_add(r->info.name, radio_role(i));
        pick_map[pick_n++] = i;
    }
    for (int k = 0; k < pick_n; k++) if (pick_map[k] == ds_tx_radio()) lap_picker_select(k);
}

/* The board's numpad has no minus, and low power is the usual pick on a
   bench: a list of levels, those the sending radio takes. */
static const struct { int8_t dbm; const char *note; } power_levels[] = {
    { -17, "0.02 mW, next to it" }, { -9, "0.1 mW, bench" }, { -5, "0.3 mW" }, { 0, "1 mW" },
    { 5, "3 mW" }, { 10, "10 mW" }, { 14, "25 mW" }, { 17, "50 mW" }, { 20, "100 mW" }, { 22, "160 mW, the most" },
};

static void power_pick_done(int index)
{
    if (index >= 0 && index < pick_n) ds_send_cfg()->power_dbm = (int8_t)pick_map[index];
}

void ui_pick_power(void)
{
    if (ui_modal() || !lap_picker_open("SEND POWER", power_pick_done)) return;
    const ds_radio_t *r = ds_radio(ds_tx_radio());
    const int lo = r && r->max_dbm > r->min_dbm ? r->min_dbm : -17, hi = r && r->max_dbm > r->min_dbm ? r->max_dbm : 22;
    const int now = ds_send_cfg()->power_dbm;
    int near = 0, best = 1000;
    pick_n = 0;
    for (unsigned i = 0; i < sizeof(power_levels) / sizeof(*power_levels) && pick_n < 16; i++) {
        const int d = power_levels[i].dbm, gap = d > now ? d - now : now - d;
        if (d < lo || d > hi) continue;
        static char label[sizeof(power_levels) / sizeof(*power_levels)][12];
        snprintf(label[i], sizeof(label[i]), "%d dBm", d);
        lap_picker_add(label[i], power_levels[i].note);
        if (gap < best) { best = gap; near = pick_n; }
        pick_map[pick_n++] = d;
    }
    if (pick_n) lap_picker_select(near);
}

static void preset_done(int index) { ds_preset_apply(index); }

void ui_pick_preset(void)
{
    if (ui_modal() || !lap_picker_open("START FROM", preset_done)) return;
    for (int i = 0; i < ds_presets(); i++) {
        const ds_preset_t *p = ds_preset(i);
        lap_picker_add(p->name, p->detail);
    }
}

static void freq_done(double mhz)
{
    if (mhz <= 0.0) return;
    ds_listen_cfg()->center_hz = (uint64_t)(mhz * 1000000.0 + 0.5);
    ds_listen_apply();
}

void ui_type_frequency(void)
{
    if (ui_modal()) return;
    const double mhz = (double)(uint32_t)(ds_listen_cfg()->center_hz / 1000u) / 1000.0;
    lap_numpad_open("LISTEN ON", "MHz", mhz, freq_done);
}

/* A picker, not the numpad: the numpad has no minus key, so "-1 = AUTO"
   could never be typed. Rows follow the LR2021 burst ladder (3.8 dB a
   step); other radios take the nearest step they have. */
#define GAIN_STEP_TENTHS 38
#define GAIN_STEPS 13
static void gain_done(int index)
{
    ds_listen_cfg()->gain_tenths_db = index <= 0 ? LAP_GAIN_AUTO : (index - 1) * GAIN_STEP_TENTHS;
    ds_listen_apply();
}

void ui_type_gain(void)
{
    if (ui_modal() || !lap_picker_open("GAIN", gain_done)) return;
    const int32_t g = ds_listen_cfg()->gain_tenths_db;
    lap_picker_add("AUTO", "down on clipping, up when weak");
    int pick = 0;
    for (int i = 0; i < GAIN_STEPS; i++) {
        const int t = i * GAIN_STEP_TENTHS;
        static char label[GAIN_STEPS][12];
        snprintf(label[i], sizeof(label[i]), "%d.%d dB", t / 10, t % 10);
        lap_picker_add(label[i], i == 0 ? "least: strong or close signals"
                               : i == GAIN_STEPS - 1 ? "most: weak, far signals" : "");
        if (g != LAP_GAIN_AUTO && g >= t - GAIN_STEP_TENTHS / 2) pick = i + 1;
    }
    lap_picker_select(pick);
}

static int field_type_p, field_type_f;
static const uint8_t field_types[] = {
    LAP_SIG_F_PREAMBLE, LAP_SIG_F_SYNC, LAP_SIG_F_LENGTH, LAP_SIG_F_SRC, LAP_SIG_F_DST,
    LAP_SIG_F_SEQ, LAP_SIG_F_TYPE, LAP_SIG_F_DATA, LAP_SIG_F_CHECKSUM, LAP_SIG_F_CUSTOM,
};
static void field_type_done(int index)
{
    const ds_proto_t *p = ds_proto(field_type_p);
    if (!p || index < 0 || index >= (int)sizeof(field_types) || field_type_f >= p->nfield) return;
    lap_sig_field_t f = p->field[field_type_f];
    f.type = field_types[index];
    ds_field_set(field_type_p, field_type_f, &f);
}

void ui_field_type(int p, int f)
{
    const ds_proto_t *k = ds_proto(p);
    if (!k || f < 0 || f >= k->nfield || ui_modal() || !lap_picker_open("FIELD IS", field_type_done)) return;
    field_type_p = p; field_type_f = f;
    static const char *const what[] = {
        "alternating bits that wake the receiver", "the fixed word that starts the frame",
        "how many bytes follow", "who sent it", "who it is for", "counts up each frame",
        "what kind of frame", "the payload", "the checksum over the frame", "something else",
    };
    for (int i = 0; i < (int)sizeof(field_types); i++) lap_picker_add(ds_field_type_name(field_types[i]), what[i]);
    for (int i = 0; i < (int)sizeof(field_types); i++) if (field_types[i] == k->field[f].type) lap_picker_select(i);
}

static int field_value_f;
static void field_value_done(double v)
{
    if (v < 0.0) return;
    ds_edit_field_set(field_value_f, (uint64_t)(v + 0.5));
}

void ui_type_field_value(int f)
{
    const ds_cap_t *c = ds_cap(ds_edit_cap());
    const ds_proto_t *p = c ? ds_proto(c->proto) : NULL;
    if (!p || f < 0 || f >= p->nfield || ui_modal()) return;
    const uint32_t width = (uint32_t)(p->field[f].end - p->field[f].start);
    char title[40];
    snprintf(title, sizeof(title), "%s (%lu BITS)", ds_field_label(p, f), (unsigned long)width);
    if (width <= 32 && p->field[f].show != LAP_SIG_SHOW_HEX) {
        field_value_f = f;
        lap_numpad_open(title, "", (double)(uint32_t)ds_edit_field(f), field_value_done);
        return;
    }
    /* wide or hex fields: typed as hex */
    char now[2 * 64 + 1];
    const uint8_t *bits;
    const uint32_t n = ds_edit_bits(&bits);
    now[0] = 0;
    if (p->field[f].end <= n) lap_sig_hex(bits + p->field[f].start, width, now, sizeof(now));
    dialog_open(lap_text_input(title, now, 128, LAP_TEXT_LOWER), DLG_FIELD_HEX, f, 0);
}

static int coding_p;
static void coding_done(int index) { ds_proto_chain(coding_p, index - 1); }

void ui_pick_coding(int p)
{
    const ds_proto_t *k = ds_proto(p);
    if (!k || ui_modal() || !lap_picker_open("CODING", coding_done)) return;
    coding_p = p;
    lap_picker_add("GUESS", "the coding with the fewest errors");
    static const char *const what[] = {
        "bits as they are", "every bit flipped", "01 is 1, 10 is 0", "10 is 1, 01 is 0", "a change is a 1",
    };
    for (int i = 0; i < LAP_SIG_CHAINS_N; i++) lap_picker_add(LAP_SIG_CHAINS[i].name, what[i]);
    lap_picker_select(k->chain_pick + 1);
}

static int mod_c;
static void mod_done(int index)
{
    const ds_cap_t *c = ds_cap(mod_c);
    if (!c) return;
    ds_override_t o = c->over;
    o.mod = (uint8_t)index;          /* 0 = estimate */
    ds_cap_override(mod_c, &o);
}

void ui_pick_modulation(int ci)
{
    const ds_cap_t *c = ds_cap(ci);
    if (!c || ui_modal() || !lap_picker_open("MODULATION", mod_done)) return;
    mod_c = ci;
    lap_picker_add("ESTIMATE", "measured from the burst");
    lap_picker_add("OOK", "carrier on or off");
    lap_picker_add("ASK", "two levels, both on");
    lap_picker_add("FSK", "two frequencies");
    lap_picker_add("PSK", "two phases");
    lap_picker_select(c->over.mod);
}

static int baud_c;
static void baud_done(double b)
{
    const ds_cap_t *c = ds_cap(baud_c);
    if (!c || b < 0.0) return;
    ds_override_t o = c->over;
    o.baud = (float)b;               /* 0 = estimate */
    ds_cap_override(baud_c, &o);
}

void ui_type_baud(int ci)
{
    const ds_cap_t *c = ds_cap(ci);
    if (!c || ui_modal()) return;
    baud_c = ci;
    lap_numpad_open("RATE (0 = MEASURE)", "Bd", (double)c->sig.baud, baud_done);
}

/* ---- OPTIONS -------------------------------------------------------------- */

enum {
    O_FREQ = 1, O_FILTER, O_GAIN, O_TRIG, O_PRE, O_HANG, O_MAX, O_MIN, O_PRESET,
    O_AUTO, O_FOLLOW, O_MOD, O_BAUD, O_TOL, O_PAUSE, O_REDO,
    O_CODING, O_FIND, O_PRENAME,
    O_POWER, O_REPEAT, O_GAP, O_TRIM, O_BT, O_FIXCRC, O_CHECK, O_KEEP, O_SENDON,
    O_LAYOUT, O_VIEW, O_TRACE, O_DIFF, O_WF, O_LIVE, O_WFLOOK,
    O_BURST, O_STAR, O_RENAME, O_EXPORT, O_IMPORT, O_CLEAR, O_AUTOTRIG, O_NOISE,
};
static bool keep_noise, auto_trig = true;
static int16_t trig_base = -1;          /* the trigger the user set, while AUTO TRIGGER has it lifted */
static int32_t min_base, len_base;
static void trigger_reset(void);
static const char *const n_filter[] = { "WIDEST", "25 kHz", "50 kHz", "100 kHz", "192 kHz" };
static const uint32_t v_filter[] = { 0, 25000, 50000, 100000, 192000 };
static const char *const n_onoff[] = { "OFF", "ON" };
/* HEAR IT BACK (and keeping what it hears) needs a second radio that
   listens; a one-LR board shows why it stays off instead of a toggle that
   does nothing */
static const char *const n_hear[] = { "OFF", "ON", "NO 2ND RADIO" };
#define NOPT(a) ((int)(sizeof(a) / sizeof((a)[0])))
static const char *const n_bt[] = { "FSK", "GFSK 0.3", "GFSK 0.5", "GFSK 0.7", "GFSK 1.0" };
static const uint8_t v_bt[] = { 0, 3, 5, 7, 10 };
static const char *const n_layout[] = { "AUTO", "HANDHELD", "DESK" };
static const char *const n_view[] = { "HEX", "BITS", "ASCII" };
/* SIGNAL rows in the order the 'v' key steps: index i is v_trace[i] */
static const char *const n_trace[] = { "I/Q", "ENVELOPE", "FREQUENCY", "DEMOD", "WATERFALL" };
static const uint8_t v_trace[] = { DS_TR_IQ, DS_TR_ENV, DS_TR_FREQ, DS_TR_DEMOD, DS_TR_WF };
static const char *const n_wf[] = { "HQ PIXELS", "COLOUR DOTS" };
static const char *const n_live[] = { "WATERFALL", "SPECTRUM" };

static int index_of_u32(const uint32_t *v, int n, uint32_t x)
{
    for (int i = 0; i < n; i++) if (v[i] == x) return i;
    return 0;
}

static double opt_get(int id)
{
    const ds_listen_cfg_t *l = ds_listen_cfg();
    const ds_send_cfg_t *s = ds_send_cfg();
    const ui_prefs_t *u = ui_prefs();
    const ds_cap_t *c = ds_cap(ds_sel());
    switch (id) {
    case O_FREQ: return (double)(uint32_t)(l->center_hz / 1000u) / 1000.0;
    case O_FILTER: return index_of_u32(v_filter, 5, l->bandwidth_hz);
    case O_GAIN: return l->gain_tenths_db == LAP_GAIN_AUTO ? -1.0 : (double)l->gain_tenths_db / 10.0;
    case O_TRIG: return (double)(l->trigger_tenths_db ? l->trigger_tenths_db : 30) / 10.0;
    case O_PRE: return l->pre_ms ? l->pre_ms : 10;
    case O_HANG: return l->hang_ms ? l->hang_ms : 12;
    case O_MAX: return l->max_ms ? l->max_ms : 600;
    case O_MIN: return (double)l->min_us;
    case O_AUTO: return *ds_auto_analyse() ? 1 : 0;
    case O_AUTOTRIG: return auto_trig ? 1 : 0;
    case O_NOISE: return keep_noise ? 1 : 0;
    case O_FOLLOW: return *ds_follow() ? 1 : 0;
    case O_BAUD: return c ? (double)c->over.baud : 0.0;
    case O_TOL: return c ? c->over.tolerance : 0;
    case O_PAUSE: return c ? c->over.pause_symbols : 0;
    case O_POWER: return s->power_dbm;
    case O_REPEAT: return s->repeat;
    case O_GAP: return s->gap_ms == 0xFFFF ? -1 : s->gap_ms;
    case O_TRIM: return (double)s->trim_hz;
    case O_BT: for (int i = 0; i < 5; i++) if (v_bt[i] == s->bt_tenths) return i; return 0;
    case O_FIXCRC: return s->fix_crc ? 1 : 0;
    case O_CHECK: return ds_check_radio() < 0 ? 2 : s->check ? 1 : 0;
    case O_KEEP: return ds_check_radio() < 0 ? 2 : s->keep_check ? 1 : 0;
    case O_LAYOUT: return u->layout;
    case O_VIEW: return u->view;
    case O_TRACE: for (int i = 0; i < 5; i++) if (v_trace[i] == u->trace) return i; return 1;
    case O_DIFF: return u->diff ? 1 : 0;
    case O_WF: return u->wf;
    case O_LIVE: return u->live;
    default: return 0;
    }
}

static void opt_set(int id, double v)
{
    ds_listen_cfg_t *l = ds_listen_cfg();
    ds_send_cfg_t *s = ds_send_cfg();
    ui_prefs_t *u = ui_prefs();
    const int sel = ds_sel();
    const ds_cap_t *c = ds_cap(sel);
    const int iv = (int)(v < 0.0 ? v - 0.5 : v + 0.5);
    switch (id) {
    case O_FREQ: if (v > 0.0) { l->center_hz = (uint64_t)(v * 1000000.0 + 0.5); ds_listen_apply(); } break;
    case O_FILTER: if (iv >= 0 && iv < 5) { l->bandwidth_hz = v_filter[iv]; ds_listen_apply(); } break;
    case O_GAIN: l->gain_tenths_db = v < 0.0 ? LAP_GAIN_AUTO : (int32_t)(v * 10.0 + 0.5); ds_listen_apply(); break;
    case O_TRIG: l->trigger_tenths_db = (int16_t)(v * 10.0 + 0.5); trigger_reset(); ds_listen_apply(); break;
    case O_AUTOTRIG:
        auto_trig = iv != 0;
        if (!auto_trig && (trig_base >= 0 || min_base >= 0 || len_base >= 0)) {
            if (trig_base >= 0) l->trigger_tenths_db = trig_base;
            trigger_reset();
            ds_listen_apply();
        }
        break;
    case O_NOISE: keep_noise = iv != 0; break;
    case O_PRE: l->pre_ms = (uint16_t)iv; ds_listen_apply(); break;
    case O_HANG: l->hang_ms = (uint16_t)iv; ds_listen_apply(); break;
    case O_MAX: l->max_ms = (uint16_t)iv; len_base = -1; ds_listen_apply(); break;
    case O_MIN: l->min_us = (uint32_t)iv; min_base = -1; ds_listen_apply(); break;
    case O_PRESET: ui_pick_preset(); break;
    case O_AUTO: *ds_auto_analyse() = iv != 0; break;
    case O_FOLLOW: *ds_follow() = iv != 0; break;
    case O_MOD: ui_pick_modulation(sel); break;
    case O_BAUD: if (c) { ds_override_t o = c->over; o.baud = (float)v; ds_cap_override(sel, &o); } break;
    case O_TOL: if (c) { ds_override_t o = c->over; o.tolerance = (uint16_t)iv; ds_cap_override(sel, &o); } break;
    case O_PAUSE: if (c) { ds_override_t o = c->over; o.pause_symbols = (uint16_t)iv; ds_cap_override(sel, &o); } break;
    case O_REDO: if (sel >= 0) ds_cap_reanalyse(sel); break;
    case O_CODING: ui_pick_coding(ui_cap_proto()); break;
    case O_FIND: if (ui_cap_proto() >= 0) ds_proto_find_fields(ui_cap_proto()); break;
    case O_PRENAME: lap_options_close(); ui_rename_protocol(ui_cap_proto()); break;
    case O_POWER: s->power_dbm = (int8_t)iv; break;
    case O_REPEAT: s->repeat = (uint16_t)iv; break;
    case O_GAP: s->gap_ms = iv < 0 ? 0xFFFF : (uint16_t)iv; break;
    case O_TRIM: s->trim_hz = (int32_t)iv; break;
    case O_BT: if (iv >= 0 && iv < 5) s->bt_tenths = v_bt[iv]; break;
    case O_FIXCRC: s->fix_crc = iv != 0; break;
    case O_CHECK: if (ds_check_radio() >= 0) s->check = iv == 1; break;
    case O_KEEP: if (ds_check_radio() >= 0) s->keep_check = iv == 1; break;
    case O_SENDON: ui_pick_send_radio(); break;
    case O_LAYOUT: if (iv >= 0 && iv < 3) u->layout = (uint8_t)iv; break;
    case O_VIEW: if (iv >= 0 && iv < DS_VIEWS) u->view = (uint8_t)iv; break;
    case O_TRACE: if (iv >= 0 && iv < 5) u->trace = v_trace[iv]; break;
    case O_DIFF: u->diff = iv != 0; break;
    case O_WF: if (iv >= 0 && iv < 2) u->wf = (uint8_t)iv; break;
    case O_LIVE: if (iv >= 0 && iv < 2) u->live = (uint8_t)iv; break;
    /* The note under the glass says kept or why not; close OPTIONS so it shows. */
    case O_BURST: ds_listen_stop(); burst_open(false); break;
    case O_STAR:
        ds_cap_star(sel, !c || !(c->mark & DS_MARK_STAR));
        lap_options_close();
        break;
    case O_RENAME: lap_options_close(); ui_rename_capture(sel); break;     /* the keyboard needs the screen */
    case O_EXPORT: if (ui_cap_proto() >= 0) ds_export(ui_cap_proto()); break;
    case O_IMPORT: ds_import(); break;
    case O_CLEAR: ds_clear(); break;
    default: break;
    }
}

static const lap_opt_t o_listen[] = {
    { "START FROM", LAP_OPT_ACTION, O_PRESET, NULL, 0, 0, 0, LAP_OPT_OPENS, NULL, NULL },
    { "FREQUENCY", LAP_OPT_NUMBER, O_FREQ, NULL, 0, 1.0, 6000.0, 0.0001, "MHz", NULL },
    { "FILTER", LAP_OPT_CYCLE, O_FILTER, n_filter, 5, 0, 0, 0, NULL, NULL },
    { "GAIN", LAP_OPT_NUMBER, O_GAIN, NULL, 0, -1.0, 80.0, 0.5, "dB, -1 auto", NULL },
    { "TRIGGER", LAP_OPT_LEVEL, O_TRIG, NULL, 0, 2.0, 30.0, 0.5, "dB over floor", NULL },
    { "AUTO TRIG", LAP_OPT_TOGGLE, O_AUTOTRIG, n_onoff, 2, 0, 0, 0, NULL, NULL },
    { "KEEP NOISE", LAP_OPT_TOGGLE, O_NOISE, n_onoff, 2, 0, 0, 0, NULL, NULL },
    { "LEAD-IN", LAP_OPT_LEVEL, O_PRE, NULL, 0, 0.0, 50.0, 1.0, "ms", NULL },
    { "END AFTER", LAP_OPT_LEVEL, O_HANG, NULL, 0, 1.0, 1000.0, 1.0, "ms", NULL },
    { "LONGEST", LAP_OPT_LEVEL, O_MAX, NULL, 0, 10.0, 1000.0, 10.0, "ms", NULL },
    { "SHORTEST", LAP_OPT_NUMBER, O_MIN, NULL, 0, 0.0, 100000.0, 1.0, "us", NULL },
};
static const lap_opt_list_t l_listen = { "LISTEN", o_listen, NOPT(o_listen), opt_get, opt_set };

static const lap_opt_t o_analyse[] = {
    { "AUTO READ", LAP_OPT_TOGGLE, O_AUTO, n_onoff, 2, 0, 0, 0, NULL, NULL },
    { "FOLLOW NEW", LAP_OPT_TOGGLE, O_FOLLOW, n_onoff, 2, 0, 0, 0, NULL, NULL },
    { "MODULATION", LAP_OPT_ACTION, O_MOD, NULL, 0, 0, 0, LAP_OPT_OPENS, NULL, NULL },
    { "SYMBOL RATE", LAP_OPT_NUMBER, O_BAUD, NULL, 0, 0.0, 1000000.0, 1.0, "Bd, 0 measures", NULL },
    { "GLITCH", LAP_OPT_LEVEL, O_TOL, NULL, 0, 0.0, 64.0, 1.0, "samples, 0 measures", NULL },
    { "MESSAGE GAP", LAP_OPT_LEVEL, O_PAUSE, NULL, 0, 0.0, 200.0, 1.0, "symbols, 0 = 8", NULL },
    { "MEASURE AGAIN", LAP_OPT_ACTION, O_REDO, NULL, 0, 0, 0, 0, NULL, NULL },
};
static const lap_opt_list_t l_analyse = { "ANALYSE", o_analyse, NOPT(o_analyse), opt_get, opt_set };

static const lap_opt_t o_proto[] = {
    { "CODING", LAP_OPT_ACTION, O_CODING, NULL, 0, 0, 0, LAP_OPT_OPENS, NULL, NULL },
    { "FIND FIELDS", LAP_OPT_ACTION, O_FIND, NULL, 0, 0, 0, 0, NULL, NULL },
    { "RENAME", LAP_OPT_ACTION, O_PRENAME, NULL, 0, 0, 0, 0, NULL, NULL },
    { "EXPORT TABLE", LAP_OPT_ACTION, O_EXPORT, NULL, 0, 0, 0, 0, NULL, NULL },
};
static const lap_opt_list_t l_proto = { "PROTOCOL", o_proto, NOPT(o_proto), opt_get, opt_set };

static const lap_opt_t o_send[] = {
    { "SEND ON", LAP_OPT_ACTION, O_SENDON, NULL, 0, 0, 0, LAP_OPT_OPENS, NULL, NULL },
    { "POWER", LAP_OPT_LEVEL, O_POWER, NULL, 0, -17.0, 22.0, 1.0, "dBm", NULL },
    { "COPIES", LAP_OPT_LEVEL, O_REPEAT, NULL, 0, 0.0, 64.0, 1.0, "times, 0 as heard", NULL },
    { "GAP", LAP_OPT_NUMBER, O_GAP, NULL, 0, -1.0, 10000.0, 1.0, "ms, -1 as heard", NULL },
    { "TRIM", LAP_OPT_NUMBER, O_TRIM, NULL, 0, -100000.0, 100000.0, 1.0, "Hz", NULL },
    { "SHAPE", LAP_OPT_CYCLE, O_BT, n_bt, 5, 0, 0, 0, NULL, NULL },
    { "FIX CRC", LAP_OPT_TOGGLE, O_FIXCRC, n_onoff, 2, 0, 0, 0, NULL, NULL },
    { "HEAR BACK", LAP_OPT_CYCLE, O_CHECK, n_hear, 3, 0, 0, 0, NULL, NULL },
    { "KEEP HEARD", LAP_OPT_CYCLE, O_KEEP, n_hear, 3, 0, 0, 0, NULL, NULL },
};
static const lap_opt_list_t l_send = { "SEND", o_send, NOPT(o_send), opt_get, opt_set };

static const lap_opt_t o_view[] = {
    { "LAYOUT", LAP_OPT_CYCLE, O_LAYOUT, n_layout, 3, 0, 0, 0, NULL, NULL },
    { "BITS AS", LAP_OPT_CYCLE, O_VIEW, n_view, 3, 0, 0, 0, NULL, NULL },
    { "SIGNAL", LAP_OPT_CYCLE, O_TRACE, n_trace, 5, 0, 0, 0, NULL, NULL },
    { "WATERFALL", LAP_OPT_CYCLE, O_WF, n_wf, 2, 0, 0, 0, NULL, NULL },
    { "LIVE VIEW", LAP_OPT_CYCLE, O_LIVE, n_live, 2, 0, 0, 0, NULL, NULL },
    { "WATERFALL LOOK", LAP_OPT_DISPLAY, O_WFLOOK, NULL, 0, 0, 0, 0, NULL, NULL },
    { "FADE SAME", LAP_OPT_TOGGLE, O_DIFF, n_onoff, 2, 0, 0, 0, NULL, NULL },
};
static const lap_opt_list_t l_view = { "VIEW", o_view, NOPT(o_view), opt_get, opt_set };

/* The board copies the tree when it opens: at most 6 lists and 48 rows in
   all (lakeshark_ui.h). A seventh list made it refuse the whole tree, so
   OPTIONS never opened; the capture actions sit in the top list instead. */
static const lap_opt_t o_root[] = {
    { "LISTEN", LAP_OPT_MENU, 0, NULL, 0, 0, 0, 0, NULL, &l_listen },
    { "ANALYSE", LAP_OPT_MENU, 0, NULL, 0, 0, 0, 0, NULL, &l_analyse },
    { "PROTOCOL", LAP_OPT_MENU, 0, NULL, 0, 0, 0, 0, NULL, &l_proto },
    { "SEND", LAP_OPT_MENU, 0, NULL, 0, 0, 0, 0, NULL, &l_send },
    { "VIEW", LAP_OPT_MENU, 0, NULL, 0, 0, 0, 0, NULL, &l_view },
    { "2.4 GHz BURSTS", LAP_OPT_ACTION, O_BURST, NULL, 0, 0, 0, 0, NULL, NULL },
    { "KEEP CAPTURE", LAP_OPT_ACTION, O_STAR, NULL, 0, 0, 0, 0, NULL, NULL },
    { "NAME CAPTURE", LAP_OPT_ACTION, O_RENAME, NULL, 0, 0, 0, 0, NULL, NULL },
    { "OPEN A FILE", LAP_OPT_ACTION, O_IMPORT, NULL, 0, 0, 0, LAP_OPT_OPENS, NULL, NULL },
    { "CLEAR UNKEPT", LAP_OPT_ACTION, O_CLEAR, NULL, 0, 0, 0, LAP_OPT_ERASES, NULL, NULL },
};
static const lap_opt_list_t l_root = { "DISSECT", o_root, NOPT(o_root), opt_get, opt_set };
_Static_assert(NOPT(o_root) + NOPT(o_listen) + NOPT(o_analyse) + NOPT(o_proto) +
               NOPT(o_send) + NOPT(o_view) <= 48, "OPTIONS: the board copies 48 rows at most");

void ui_options(void)
{
    if (!ui_modal()) lap_options_open(&l_root);
}

/* ---- the status line ------------------------------------------------------ */

void ui_status_line(int x, int y, int w)
{
    if (w <= 0) return;
    lap_hline(x, y, w, ' ', DS_DIM);
    const char *busy = st_progress();
    if (busy) { ds_put(x, y, w, DS_A(LAP_CYAN | LAP_BRIGHT), "%s", busy); return; }
    const ds_note_t *n = ds_note();
    if (!n || !n->text[0]) return;
    /* A "radio is busy" way-out note is stale once LISTEN has the radio
       again; notes posted after that (a refused send) still show. */
    static uint32_t listening_since;
    static bool was_listening;
    const lap_burst_status_t *st = ds_listen_status();
    const bool listening = ds_listening() && st && st->state == LAP_BURST_LISTENING;
    if (listening && !was_listening) listening_since = lap_millis();
    was_listening = listening;
    if (listening && n->key == 'r' && (int32_t)(n->at_ms - listening_since) < 0) return;
    const bool old = lap_millis() - n->at_ms > 8000u && n->level < DS_NOTE_WARN;
    int kw = 0;
    if (n->key && n->key_label[0]) {
        kw = (int)strlen(n->key_label) + 5;
        if (kw < w / 2)
            ds_put_r(x + w, y, kw, LAP_ATTR(LAP_BLACK, ds_note_ink(n->level) & 0x0F), " %c %s ", n->key, n->key_label);
        else kw = 0;
    }
    ds_put(x, y, w - kw - 1, old ? DS_FAINT : ds_note_ink(n->level), "%s", n->text);
}

/* ---- noise guard ----------------------------------------------------------- */

/* A trigger sitting on the noise floor (a deaf antenna, a spur, gain at the
   top of the ladder) keeps firing on blips under 3 ms that read as nothing.
   Those leave the list as soon as analysis gives up on them, unless KEEP
   NOISE is on; anything longer is a real sender and always stays; captures from the card, starred, re-measured by hand or picked while
   FOLLOW is off always stay. Three in ten seconds (AUTO TRIGGER) first teach
   the board how long the noise is: while the blips are short (a mismatched
   antenna picks up the board's own clocks as short spikes), SHORTEST rises
   past them and the board drops them itself, which costs no sensitivity.
   Only long noise lifts the trigger, 3 dB a step and 9 dB at most (5 dB in
   all on the LR2021, whose I/Q is level-scaled), so a weak real signal still
   gets through. A new frequency puts back what was set. */
#define NOISE_SKIP_MAX_US 3000u
#define NOISE_LIFT_MAX 90
#define NOISE_LIFT_TOP_LR2021 50
static uint32_t noise_at[3], noise_len[3];
static int noise_n;
static uint32_t raised_at;
static uint64_t raised_center;
static int32_t min_base = -1;           /* SHORTEST the user set, while AUTO TRIGGER has it raised */
static int32_t len_base = -1;           /* LONGEST the user set, while AUTO LENGTH has it raised */

int ui_trigger_lift(void)
{
    const int16_t now = ds_listen_cfg()->trigger_tenths_db ? ds_listen_cfg()->trigger_tenths_db : 30;
    return trig_base < 0 ? 0 : now - (trig_base ? trig_base : 30);
}

uint32_t ui_noise_skip(void) { return min_base >= 0 ? ds_listen_cfg()->min_us : 0; }

/* Shown over the live glass for a while after the guard acts. */
const char *ui_noise_hint(void)
{
    if (trig_base < 0 && min_base < 0) return NULL;
    if (lap_millis() - raised_at > 20000u) return NULL;
    return trig_base >= 0 ? "noisy here, an external antenna helps" : "skipping short noise blips";
}

static void trigger_reset(void)
{
    ds_listen_cfg_t *l = ds_listen_cfg();
    if (min_base >= 0) l->min_us = (uint32_t)min_base;
    if (len_base >= 0) l->max_ms = (uint16_t)len_base;
    trig_base = -1;
    min_base = -1;
    len_base = -1;
    noise_n = 0;
}

/* AUTO LENGTH: a capture that a real signal ran into the LONGEST limit (cut
   off, and not "no signal") doubles LONGEST, up to 1 s, so the next one holds
   the whole packet. The default is 600 ms (720 bits at 1200 Bd); a trigger a
   moment early on noise can still cut a long packet's end off, and it read as
   unreadable or junk. Captures are trimmed to the signal, so a long limit costs
   memory only while one is read. Put back on a new frequency or close. */
#define LEN_AUTO_MAX_MS 1000u
static uint32_t len_seen;

static void length_guard(void)
{
    ds_listen_cfg_t *l = ds_listen_cfg();
    if (!auto_trig) return;
    for (int i = ds_caps() - 1; i >= 0; i--) {
        const ds_cap_t *c = ds_cap(i);
        if (!c || !c->got_ms || c->id <= len_seen) continue;
        if (c->stage != DS_ST_DONE && c->stage != DS_ST_FAILED) continue;   /* still being read */
        len_seen = c->id;
        if (!(c->meta.flags & LAP_BURST_TRUNCATED) || c->err == LAP_SIG_ENOSIGNAL) continue;
        const uint32_t cur = l->max_ms ? l->max_ms : 600u;
        if (cur >= LEN_AUTO_MAX_MS) continue;
        if (len_base < 0) { len_base = (int32_t)l->max_ms; raised_center = l->center_hz; }
        l->max_ms = (uint16_t)(cur * 2u > LEN_AUTO_MAX_MS ? LEN_AUTO_MAX_MS : cur * 2u);
        raised_at = lap_millis();
        ds_listen_apply();
        return;
    }
}

static void noise_guard(void)
{
    ds_listen_cfg_t *l = ds_listen_cfg();
    length_guard();
    if ((trig_base >= 0 || min_base >= 0 || len_base >= 0) && l->center_hz != raised_center) {
        if (trig_base >= 0) l->trigger_tenths_db = trig_base;
        trigger_reset();
        ds_listen_apply();
    }
    const uint32_t now = lap_millis();
    int fresh = 0;
    uint32_t fresh_len[3] = { 0, 0, 0 };
    for (int i = ds_caps() - 1; i >= 0; i--) {
        const ds_cap_t *c = ds_cap(i);
        if (!c || !c->got_ms || (c->mark & DS_MARK_STAR)) continue;
        if (c->stage != DS_ST_FAILED && c->stage != DS_ST_DONE) continue;
        if (c->over.mod || c->over.baud > 0.0f || c->over.tolerance || c->over.pause_symbols) continue;
        if (i == ds_sel() && !*ds_follow()) continue;
        if (now - c->got_ms > 15000u) continue;
        /* the analyser found nothing at all over the noise: noise, whatever
           its length (on the LR's normalised route a false trigger runs to
           LONGEST, so length says nothing there) */
        if (c->stage == DS_ST_FAILED && c->err == LAP_SIG_ENOSIGNAL) {
            lap_log("dissect drop id %lu no signal", (unsigned long)c->id);
            if (!keep_noise) ds_cap_delete(i);
            continue;
        }
        /* a strong one is a real signal the analyser could not read: it stays */
        const int peak = c->meta.peak_tenths_dbfs, floor = c->meta.floor_tenths_dbfs;
        if (peak >= -100 || (floor < 0 && floor > -1200 && peak - floor >= 120)) continue;
        /* how long it was up: from the trigger, less the quiet that ended it */
        const uint32_t rate = c->meta.rate_hz ? c->meta.rate_hz : 1u;
        const uint32_t from_trig = c->meta.pairs > c->meta.trigger_pair ? c->meta.pairs - c->meta.trigger_pair : 0u;
        const uint32_t hang_us = (uint32_t)(l->hang_ms ? l->hang_ms : 12) * 1000u;
        const uint32_t span_us = (uint32_t)((uint64_t)from_trig * 1000000u / rate);
        const uint32_t len_us = span_us > hang_us ? span_us - hang_us : 1u;
        const bool done = c->stage == DS_ST_DONE;
        if (done) {
            /* A weak read clocked at under 3 samples a symbol is the noise's
               own zero crossings: the RTL at TRIG +3 read idle noise as FSK
               100..105 kBd at 250 kHz, 24 "messages" a capture, while a real
               1200 Bd send reads at 208 samples a symbol. Long noise, so it
               also feeds AUTO TRIGGER below. */
            if (!(c->sig.baud > 0.0f && c->sig.baud * 3.0f > (float)rate)) continue;
        } else if (len_us >= NOISE_SKIP_MAX_US) {
            /* only a blip is noise. Anything longer is somebody sending, even when
               the analyser cannot read it (OOK on the LR's normalised route reads
               as nothing, and its level hardly rises over the floor): it stays */
            continue;
        }
        if (keep_noise) {
            static uint32_t counted;
            if (c->id <= counted) continue;
            counted = c->id;
        }
        if (done)
            lap_log("dissect drop id %lu fast noise %d Bd", (unsigned long)c->id, (int)c->sig.baud);
        else
            lap_log("dissect drop id %lu blip %lu us err %d", (unsigned long)c->id,
                    (unsigned long)len_us, (int)c->err);
        if (!keep_noise) ds_cap_delete(i);
        if (fresh < 3) fresh_len[fresh] = len_us;
        fresh++;
    }
    for (int k = 0; k < fresh && k < 3; k++) {
        memmove(noise_at, noise_at + 1, sizeof(noise_at) - sizeof(noise_at[0]));
        memmove(noise_len, noise_len + 1, sizeof(noise_len) - sizeof(noise_len[0]));
        noise_at[2] = now;
        noise_len[2] = fresh_len[k];
        if (noise_n < 3) noise_n++;
    }
    if (!auto_trig || !ds_listening() || noise_n < 3 || now - noise_at[0] > 10000u || now - raised_at < 4000u) return;
    uint32_t longest = 0;
    for (int k = 0; k < 3; k++) if (noise_len[k] > longest) longest = noise_len[k];
    if (trig_base < 0 && min_base < 0) raised_center = l->center_hz;
    /* short blips: the board skips anything that short, half again for margin */
    const uint32_t skip = (longest * 3u / 2u + 199u) / 100u * 100u;
    if (longest > 0 && skip <= NOISE_SKIP_MAX_US && skip > l->min_us) {
        if (min_base < 0) min_base = (int32_t)l->min_us;
        l->min_us = skip;
    } else {
        /* long noise: a little more trigger, never deaf */
        const int16_t base = trig_base >= 0 ? (trig_base ? trig_base : 30) : (l->trigger_tenths_db ? l->trigger_tenths_db : 30);
        const int16_t cur = l->trigger_tenths_db ? l->trigger_tenths_db : 30;
        int16_t top = (int16_t)(base + NOISE_LIFT_MAX > 300 ? 300 : base + NOISE_LIFT_MAX);
        /* The LR2021 scales its own I/Q: a strong burst stands only 6..8 dB
           over the floor (SX sends at -9 and 0 dBm both read +6.5 dB), so a
           lift past 5 dB leaves it deaf. */
        const ds_radio_t *rx = ds_radio(ds_rx_radio());
        if (rx && rx->info.kind == LAP_RADIO_KIND_LR2021 && top > NOISE_LIFT_TOP_LR2021)
            top = base > NOISE_LIFT_TOP_LR2021 ? base : NOISE_LIFT_TOP_LR2021;
        if (cur >= top) { noise_n = 0; return; }
        if (trig_base < 0) trig_base = l->trigger_tenths_db;
        l->trigger_tenths_db = (int16_t)(cur + 30 > top ? top : cur + 30);
    }
    raised_at = now;
    noise_n = 0;
    ds_listen_apply();
}

/* A project was opened: its settings are the user's, nothing is raised yet.
   After that the project hears what the user set, not what the guards did. */
static void project_settings(void)
{
    static uint32_t serial;
    if (serial != ds_project_serial()) {
        serial = ds_project_serial();
        trig_base = -1;
        min_base = len_base = -1;
        noise_n = 0;
        reset_capture_view();
    }
    ds_listen_cfg_t l = *ds_listen_cfg();
    if (trig_base >= 0) l.trigger_tenths_db = trig_base;
    if (min_base >= 0) l.min_us = (uint32_t)min_base;
    if (len_base >= 0) l.max_ms = (uint16_t)len_base;
    ds_own_listen(&l);
}

/* ---- the app -------------------------------------------------------------- */

static void enter(void)
{
    ds_init();
    prefs_check();
}

static void leave(void)
{
    burst_leave();
    /* what AUTO TRIGGER changed is never saved as the owner's setting */
    if (trig_base >= 0) ds_listen_cfg()->trigger_tenths_db = trig_base;
    trigger_reset();
    ds_own_listen(ds_listen_cfg());
    ds_view_free();
    ds_free();
}

static void draw(void)
{
    lap_launch_data_t launch;
    if (lap_launch_data(&launch) > 0) {
        uint32_t hz = lap_dissect_activation(&launch, LAP_DISSECT_CAPTURE_ACTION);
        uint32_t id = lap_dissect_activation(&launch, LAP_DISSECT_OPEN_ACTION);
        if (hz) {
            ui_prefs()->page = PG_LISTEN;
            ds_capture_signal(hz);
        } else if (id) ds_open_saved(id);
    }
    if(burst.active){burst_draw();return;}
    ds_tick();
    project_settings();
    if (!ds_receiving_signal()) noise_guard();
    dialogs();
    pick_layout();
    if (ds_take_signal_view()) {
        reset_capture_view();
        ui_select_cap(ds_sel());
        ui_prefs()->page = PG_SIGNAL;
        if (desk_now) desk_signal_view();
    }
    lap_clear(DS_DIM);
    if (desk_now) desk_draw();
    else hand_draw();
}

static bool key(lap_key_t k, char ch)
{
    if(burst.active)return burst_action(k==LAP_KEY_BACK?'b':k==LAP_KEY_CHAR?(char)(ch|32):0);
    if(k==LAP_KEY_CHAR && (ch|32)=='j'){ds_listen_stop();burst_open(false);return true;}
    if (ui_modal()) return false;
    return desk_now ? desk_key(k, ch) : hand_key(k, ch);
}

static bool touch(int col, int row)
{
    if(burst.active)return burst_touch(col,row);
    if (ui_modal()) return false;
    return desk_now ? desk_touch(col, row) : hand_touch(col, row);
}

LAP_APP(.id = "dissect", .name = "DISSECT", .sub = "take a burst apart and replay",
        .version = "1.3.0", .author = "LakeShark", .icon = LAP_ICON_WAVE, .color = LAP_CYAN,
        .flags = LAP_CAP_RADIO_RX | LAP_CAP_RADIO_TX,
        .enter = enter, .leave = leave, .draw = draw, .key = key, .touch = touch);
