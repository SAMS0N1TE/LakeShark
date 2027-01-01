#include "../../ls_hills.h"
#include "../../ls_tui_screen.h"
#include "../../ls_slide.h"
#include "square_key.h"
#include "../../ls_drag_scroll.h"
#include "../../ls_tui_ui.h"
#include "../../ls_deskframe.h"
#include "../../ls_field.h"
#include "../../ls_app.h"
#include "../../ls_labs_limits.h"
#include "../../ls_compass.h"
#include "../../ls_compass_art.h"
#include "../../ls_motion.h"
#include "../../ls_keyboard.h"
#include "../../ls_numpad.h"
#include "../../ls_picker.h"
#include "../../ls_radio_select.h"
#include "../../ls_options.h"
#include "../../ls_freqs.h"
#include "../../ls_lora_watch.h"
#include "ls_lora.h"
#include "labs_modes.h"
#include "esp_attr.h"
#include "esp_timer.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int button_focus=-1, button_slot;
EXT_RAM_BSS_ATTR static ls_field_state_t s;
static int s_setting;
static char s_feedback[72];
static bool s_hold;
static bool s_guide_visible;
static bool s_full_compass;
static bool s_embedded;
static bool s_show_signal = true;
static int64_t s_full_open_us;
static tui_rect s_expand_hit;
static float s_heading = NAN;
static int64_t s_heading_us;
static ls_fresh_t packet_arrival;
EXT_RAM_BSS_ATTR static float s_trace[LS_FIELD_BINS], s_bearing[36];
EXT_RAM_BSS_ATTR static uint16_t s_bearing_count[36];
/* LS_LAB_SPECTRUM is the field worker's sweep, which RF SURVEY and COMPASS's
   LoRa BAND drive. It is not a Labs mode any more: SPECTRUM is the RF LAB
   app, on every radio. Labs only names it when one of those left the
   worker sweeping. */
static const char *const modes[] = {"PACKETS", "SWEEP", "BEARING",
                                    "GFSK", "POCSAG"};
static const char *const settings[] = {"FREQUENCY", "SPREAD FACTOR", "BANDWIDTH", "CODING RATE", "POWER", "PREAMBLE", "SYNC WORD", "CRC", "INVERT IQ"};
static const uint32_t bandwidths[] = {7810, 10420, 15630, 20830, 31250, 41670, 62500, 125000, 250000, 500000};

/* HUNT and ZIGBEE: the LR2021's own modes after the field worker's, each
   drawn and driven by its file (labs_modes.h). The worker lets the radio go
   back to the mesh first; the mode takes it from there. */
enum { X_NONE, X_HUNT, X_ZIGBEE };
static int s_x;
static void x_leave(void)
{
    if (s_x == X_HUNT) labs_hunt_leave();
    else if (s_x == X_ZIGBEE) labs_zb_leave();
    s_x = X_NONE;
}
static void result(bool ok);
static void go_home(void);
static void result(bool ok) { if (ls_tui_is_square()) snprintf(s_feedback, sizeof(s_feedback), "%s", ok ? "" : "The radio refused that; try again"); else snprintf(s_feedback, sizeof(s_feedback), "%s", ok ? "Request queued" : "Not accepted; check value or wait for worker"); }
static void expand_compass(bool open)
{
    if (ls_tui_is_square()) open = false;      /* BEARING is the whole face there */
    s_full_compass = open; s_full_open_us = esp_timer_get_time();
    button_focus = -1; button_slot = 0;
}
static bool labs_frequency_ok(double mhz)
{
    const uint32_t caps = ls_lora_caps();
    return mhz >= 150 && mhz <= 2500 &&
           ls_lora_packet_rx_hz_ok(caps, (uint32_t)llround(mhz * 1e6)) &&
           (mhz <= 959 || mhz >= 1900);
}
static void set_number(double n)
{
    ls_lora_cfg_t cfg = s.config;
    if (!isfinite(n)) { result(false); return; }
    switch (s_setting) {
    case 0: if (!labs_frequency_ok(n)) { result(false); return; } cfg.freq_hz = (uint32_t)llround(n * 1e6); cfg.cal_min_mhz = (uint16_t)(n / 4) * 4; cfg.cal_max_mhz = cfg.cal_min_mhz + 4; break;
    case 1: if (n < 5 || n > 12 || n != floor(n)) { result(false); return; } cfg.sf = (uint8_t)n; break;
    case 3: if (n < 5 || n > 8 || n != floor(n)) { result(false); return; } cfg.cr = (uint8_t)n; break;
    case 4: if (n < -9 || n > 22 || n != floor(n)) { result(false); return; } cfg.power_dbm = (int8_t)n; break;
    case 5: if (n < 1 || n > 65535 || n != floor(n)) { result(false); return; } cfg.preamble = (uint16_t)n; break;
    case 6: if (n < 0 || n > 255 || n != floor(n)) { result(false); return; } cfg.sync_word = (uint8_t)n; break;
    default: return;
    }
    result(ls_field_configure(&cfg));
}
static void set_bw(int i) { if (i < 0 || i >= 10) return; ls_lora_cfg_t cfg = s.config; cfg.bw_hz = bandwidths[i]; result(ls_field_configure(&cfg)); }

/* Somewhere useful to start, per band. This screen tunes ONE frequency, so
   these are points rather than the ranges ls_wf_source.c sweeps for the
   waterfall - the picker's second column carries the exact figure. All of
   them sit inside the 150-959 MHz the numeric entry already enforces. */
static const struct { const char *name; double mhz; } LABS_BANDS[] = {
    { "mesh US",     910.525 },
    { "mesh EU",     869.525 },
    { "US915 low",   902.300 },
    { "US915 mid",   915.000 },
    { "US915 high",  927.500 },
    { "EU868",       868.100 },
    { "433 ISM",     433.175 },
    { "315 remotes", 315.000 },
    /* Reachable because the part tunes down to 150 MHz, and the obvious place
       to point POCSAG mode. Nothing to do with LoRa. */
    { "VHF pager",   152.600 },
};
#define LABS_BAND_N ((int)(sizeof(LABS_BANDS) / sizeof(LABS_BANDS[0])))

/* The same move the numeric entry makes for frequency, including the 4 MHz
   calibration window - a retune with a stale window is what makes the part
   come back deaf. */
static int labs_hf_rows;
static void set_band(int i)
{
    if (i >= LABS_BAND_N && i < LABS_BAND_N + labs_hf_rows) {
        s_setting = 0;
        set_number(i == LABS_BAND_N ? 1900 : 2400);
        return;
    }
    if (i < 0 || i >= LABS_BAND_N) return;
    const double mhz = LABS_BANDS[i].mhz;
    ls_lora_cfg_t cfg = s.config;
    cfg.freq_hz = (uint32_t)llround(mhz * 1e6);
    cfg.cal_min_mhz = (uint16_t)(mhz / 4) * 4;
    cfg.cal_max_mhz = cfg.cal_min_mhz + 4;
    result(ls_field_configure(&cfg));
}

static void open_band_picker(void)
{
    ls_picker_open("LORA BAND", set_band);
    for (int i = 0; i < LABS_BAND_N; i++) {
        char detail[16];
        snprintf(detail, sizeof(detail), "%.4f", LABS_BANDS[i].mhz);
        ls_picker_add(LABS_BANDS[i].name, detail);
    }
    labs_hf_rows = (ls_lora_caps() & LS_LORA_CAP_BAND_1G5_2G5) ? 2 : 0;
    if (labs_hf_rows) {
        ls_picker_add("HF RX 1900-2200 MHz", "1900.0000");
        ls_picker_add("HF RX 2400-2500 MHz", "2400.0000");
    }
}

/* What REC should read. A count rather than "ON", because the question you
   actually have while walking around is whether anything is landing on the
   card. PACKETS mode counts payloads into packets.csv; the other two modes
   produce no packets at all, so they count sample rows instead rather than
   sitting on a permanent zero. */
static const char *rec_face(void)
{
    static char buf[12];
    if (!s.recording) return "OFF";
    if (s.mode == LS_LAB_PACKETS)
        snprintf(buf, sizeof(buf), "%lu PKT", (unsigned long)s.record_packets);
    else
        snprintf(buf, sizeof(buf), "%lu ROW", (unsigned long)s.record_rows);
    return buf;
}

/* Pages are newest first. Keys and touch walk the selection; the complete
   selected message wraps below the list. */
static int s_page_sel, s_page_top;
static ls_slide_pick_t s_sq_drag;
static tui_rect s_page_hit, s_page_nav;
static void page_move(int delta)
{
    s_page_sel += delta;
    if (s_page_sel >= s.page_log_count) s_page_sel = s.page_log_count ? s.page_log_count - 1 : 0;
    if (s_page_sel < 0) s_page_sel = 0;
}

static void pages_list(tui_surface *sf, tui_rect r)
{
    const int count = s.page_log_count;
    if (!count) {
        tui_put_str(sf, r, r.x + 1, r.y + 1,
                    s.direct ? "Listening for pages"
                             : "Enable DIRECT to listen; Mesh will pause",
                    TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK));
        return;
    }
    if (s_page_sel >= count) s_page_sel = count - 1;
    if (s_page_sel < 0) s_page_sel = 0;

    const int text_rows = ((int)sizeof(s.page_log[0].text) - 1 + r.w - 1) / r.w;
    const int nav_h = r.h >= text_rows + 8 ? 3 : 1;     /* a finger needs three rows */
    int rows = r.h - text_rows - 1 - nav_h;
    if (rows > count) rows = count;
    if (rows < 1) rows = 1;
    s_page_hit = tui_rect_make(r.x, r.y, r.w, rows);
    (void)ls_slide_view(&s_sq_drag, s_page_hit, 1, &s_page_top, count, rows, &s_page_sel);
    const int top = s_page_top;
    s_page_nav = tui_rect_make(r.x, r.y + rows, r.w, nav_h);
    for (int i = 0; i < 2; i++) {
        const bool live = i ? s_page_sel < count - 1 : s_page_sel > 0;
        const tui_rect key = i ? tui_rect_make(r.x + r.w / 2, s_page_nav.y, r.w - r.w / 2, nav_h)
                               : tui_rect_make(r.x, s_page_nav.y, r.w / 2 - 1, nav_h);
        ls_fill_dither(sf, key, LS_DITHER_LIGHT, live ? TUI_CYAN : TUI_BLACK);
        ls_dither_label(sf, key, nav_h / 2, i ? "NEXT >" : "< PREVIOUS",
                        live ? TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK) : LS_ATTR_DIM);
    }
    char row[96];
    for (int i = 0; i < rows && top + i < count; i++) {
        const ls_field_page_t *p = &s.page_log[top + i];
        const bool on = top + i == s_page_sel;
        snprintf(row, sizeof(row), "%c %lu  %s", on ? '>' : ' ',
                 (unsigned long)p->address, p->text);
        tui_put_str(sf, r, r.x, r.y + i, row,
                    on ? ls_ink(LS_INK_SELECT, TUI_ATTR(TUI_BLACK, TUI_CYAN)) : LS_ATTR_DIM);
    }
    const ls_field_page_t *sel = &s.page_log[s_page_sel];
    snprintf(row, sizeof(row), "%d of %d | addr %lu | f%u | %u bd",
             s_page_sel + 1, count, (unsigned long)sel->address,
             sel->function, sel->baud);
    tui_put_str(sf, r, r.x, r.y + rows + nav_h, row, LS_ATTR_DIM);
    for (int i = 0; i < text_rows; i++) {
        const size_t offset = (size_t)i * r.w;
        if (offset >= strlen(sel->text)) break;
        snprintf(row, sizeof(row), "%.*s", r.w, sel->text + offset);
        tui_put_str(sf, r, r.x, r.y + rows + nav_h + 1 + i, row,
                    TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
    }
}

/* The preset the radio is sitting on, or the bare frequency when it is
   somewhere the list has no name for. */
static const char *band_now(void)
{
    static char buf[16];
    for (int i = 0; i < LABS_BAND_N; i++)
        if ((uint32_t)llround(LABS_BANDS[i].mhz * 1e6) == s.config.freq_hz)
            return LABS_BANDS[i].name;
    snprintf(buf, sizeof(buf), "%.3f", s.config.freq_hz / 1e6);
    return buf;
}
static void edit_setting(int i)
{
    if (i < 0 || i >= 9) return;
    s_setting = i;
    if (i == 2) {
        ls_picker_open("BANDWIDTH", set_bw);
        for (int k = 0; k < 10; k++) { char label[24]; snprintf(label, sizeof(label), "%.2f kHz", bandwidths[k] / 1000.0); ls_picker_add(label, ""); }
    } else if (i == 7 || i == 8) {
        ls_lora_cfg_t cfg = s.config;
        if (i == 7) cfg.crc_on = !cfg.crc_on; else cfg.invert_iq = !cfg.invert_iq;
        result(ls_field_configure(&cfg));
    } else {
        double values[] = {s.config.freq_hz / 1e6, s.config.sf, 0, s.config.cr, s.config.power_dbm, s.config.preamble, s.config.sync_word};
        ls_numpad_open(settings[i], i == 0 ? "MHz" : i == 4 ? "dBm" : i == 6 ? "decimal" : "", values[i], set_number);
    }
}
static void lora_value(int i, char *value, size_t n)
{
    switch (i) {
    case 0: snprintf(value, n, "%.4f MHz", s.config.freq_hz / 1e6); break;
    case 1: snprintf(value, n, "SF%u", s.config.sf); break;
    case 2: snprintf(value, n, "%.2f kHz", s.config.bw_hz / 1000.0); break;
    case 3: snprintf(value, n, "4/%u", s.config.cr); break;
    case 4: snprintf(value, n, "%d dBm", s.config.power_dbm); break;
    case 5: snprintf(value, n, "%u symbols", s.config.preamble); break;
    case 6: snprintf(value, n, "0x%02X", s.config.sync_word); break;
    case 7: snprintf(value, n, "%s", s.config.crc_on ? "on" : "off"); break;
    default: snprintf(value, n, "%s", s.config.invert_iq ? "on" : "off"); break;
    }
}
static void setup(void)
{
    ls_picker_open("LORA SETTINGS", edit_setting);
    char value[32];
    for (int i = 0; i < 9; i++) {
        lora_value(i, value, sizeof(value));
        ls_picker_add(settings[i], value);
    }
}
/* An FSK mode has its own parameters, so SETUP shows a different list. In
   POCSAG only the first two appear: the rest are pinned by fsk_params in
   ls_field.c, and offering a control that the next retune overwrites is the
   lit-control-that-does-nothing fault. Baud is offered because 1200 and 2400
   are both in use. */
static const char *const fsk_settings[] = {"FREQUENCY", "BITRATE", "DEVIATION",
                                           "BANDWIDTH", "SYNC WORD", "PAYLOAD"};
#define FSK_SETTING_N ((int)(sizeof(fsk_settings) / sizeof(fsk_settings[0])))
static int s_fsk_setting;

static void set_fsk_number(double n)
{
    if (!isfinite(n)) { result(false); return; }
    ls_fsk_cfg_t cfg = s.fsk;
    switch (s_fsk_setting) {
    case 0: {
        /* Frequency lives on the LoRa config, so one BAND choice moves every
           mode rather than each carrying its own. */
        if (!labs_frequency_ok(n)) { result(false); return; }
        ls_lora_cfg_t tuned = s.config;
        tuned.freq_hz = (uint32_t)llround(n * 1e6);
        tuned.cal_min_mhz = (uint16_t)(n / 4) * 4;
        tuned.cal_max_mhz = tuned.cal_min_mhz + 4;
        result(ls_field_configure(&tuned));
        return;
    }
    case 1: case 2: case 3: case 4: case 5:
        if (!ls_labs_fsk_number(n, s_fsk_setting == 5 ? 1 : 4)) { result(false); return; }
        if (s_fsk_setting == 1) cfg.bitrate = (uint32_t)n;
        else if (s_fsk_setting == 2) cfg.deviation_hz = (uint32_t)n;
        else if (s_fsk_setting == 3) cfg.bandwidth_hz = (uint32_t)n;
        else if (s_fsk_setting == 4) cfg.sync_word = (uint32_t)n;
        else cfg.payload_bytes = (uint8_t)n;
        break;
    default: return;
    }
    /* Limits, including that the signal fits the bandwidth, are the
       demodulator's and are checked in ls_field_configure_fsk. */
    result(ls_field_configure_fsk(&cfg));
}

static void set_pager_baud(int i)
{
    ls_fsk_cfg_t cfg = s.fsk;
    cfg.bitrate = i == 2 ? 512 : i == 1 ? 2400 : 1200;
    result(ls_field_configure_fsk(&cfg));
}
static void edit_fsk_setting(int i)
{
    if (i < 0 || i >= FSK_SETTING_N) return;
    s_fsk_setting = i;
    if (s.mode == LS_LAB_POCSAG && i == 1) {
        ls_picker_open("PAGING BAUD", set_pager_baud);
        ls_picker_add("1200", "baud"); ls_picker_add("2400", "baud");
        if (ls_lora_caps() & LS_LORA_CAP_FSK_STREAM) ls_picker_add("512", "baud");
        return;
    }
    const double values[] = { s.config.freq_hz / 1e6, s.fsk.bitrate,
        s.fsk.deviation_hz, s.fsk.bandwidth_hz, s.fsk.sync_word,
        s.fsk.payload_bytes };
    static const char *const units[] = {"MHz", "baud", "Hz", "Hz",
                                        "decimal", "bytes"};
    ls_numpad_open(fsk_settings[i], units[i], values[i], set_fsk_number);
}

static void fsk_value(int i, char *value, size_t n)
{
    switch (i) {
    case 0: snprintf(value, n, "%.4f MHz", s.config.freq_hz / 1e6); break;
    case 1: snprintf(value, n, "%lu baud", (unsigned long)s.fsk.bitrate); break;
    case 2: snprintf(value, n, "%.1f kHz", s.fsk.deviation_hz / 1000.0); break;
    case 3: snprintf(value, n, "%.1f kHz", s.fsk.bandwidth_hz / 1000.0); break;
    case 4: snprintf(value, n, "0x%08lX", (unsigned long)s.fsk.sync_word); break;
    default: snprintf(value, n, "%u bytes", s.fsk.payload_bytes); break;
    }
}
static void setup_fsk(void)
{
    const bool paging = s.mode == LS_LAB_POCSAG;
    const int n = paging ? 2 : FSK_SETTING_N;
    ls_picker_open(paging ? "POCSAG SETTINGS" : "GFSK SETTINGS", edit_fsk_setting);
    char value[32];
    for (int i = 0; i < n; i++) {
        fsk_value(i, value, sizeof(value));
        ls_picker_add(fsk_settings[i], value);
    }
}

/* OPTIONS: SETUP's rows for the mode running, through SETUP's own code, and
   for POCSAG the two things a pager is wrong about when it hears nothing -
   the rate and the polarity - as choices in place. */
static void o_lora(const ls_opt_t *o) { edit_setting(o->arg); }
static void o_lora_show(const ls_opt_t *o, char *out, size_t n) { if (!o->arg) snprintf(out, n, "%.4f", s.config.freq_hz / 1e6); else lora_value(o->arg, out, n); }
static void o_fsk_show(const ls_opt_t *o, char *out, size_t n) { if (!o->arg) snprintf(out, n, "%.4f", s.config.freq_hz / 1e6); else fsk_value(o->arg, out, n); }
static double o_lora_num(const ls_opt_t *o)
{
    const double v[] = { s.config.freq_hz / 1e6, s.config.sf, s.config.bw_hz,
        s.config.cr, s.config.power_dbm, s.config.preamble, s.config.sync_word };
    return v[o->arg];
}
static void o_lora_set(const ls_opt_t *o, double v) { s_setting = o->arg; set_number(v); }
static double o_fsk_num(const ls_opt_t *o)
{
    const double v[] = { s.config.freq_hz / 1e6, s.fsk.bitrate, s.fsk.deviation_hz,
        s.fsk.bandwidth_hz, s.fsk.sync_word, s.fsk.payload_bytes };
    return v[o->arg];
}
static void o_fsk_set(const ls_opt_t *o, double v) { s_fsk_setting = o->arg; set_fsk_number(v); }
static int o_bw(const ls_opt_t *o)
{
    (void)o;
    for (int i = 0; i < 10; i++) if (bandwidths[i] == s.config.bw_hz) return i;
    return 0;
}
static void o_set_bw(const ls_opt_t *o, int v) { (void)o; set_bw(v); }
static const char *const BW_NAMES[] = { "7.81k", "10.42k", "15.63k", "20.83k", "31.25k", "41.67k", "62.5k", "125k", "250k", "500k" };
#define LORA_ROW(i, l) { .label = (l), .kind = LS_OPT_ACTION, .mark = LS_OPT_SWITCHES, .arg = (i), .act = o_lora, .show = o_lora_show }
#define LORA_LEVEL(i, l, low, high, inc) { .label = (l), .kind = LS_OPT_LEVEL, .arg = (i), .num = o_lora_num, .set_num = o_lora_set, .lo = (low), .hi = (high), .step = (inc), .unit = (i) == 0 ? "MHz" : "", .show = o_lora_show }
#define FSK_LEVEL(i, l, low, high, inc) { .label = (l), .kind = LS_OPT_LEVEL, .arg = (i), .num = o_fsk_num, .set_num = o_fsk_set, .lo = (low), .hi = (high), .step = (inc), .unit = (i) == 0 ? "MHz" : (i) == 1 ? "baud" : (i) == 5 ? "bytes" : (i) == 4 ? "decimal" : "Hz", .show = o_fsk_show }
#define FSK_ROW(i, l) FSK_LEVEL(i, l, 150, 2500, .025)

static const char *const PAGER_BAUD[] = { "1200", "2400", "512" };
static int o_pager_baud(const ls_opt_t *o) { (void)o; return s.fsk.bitrate == 512 ? 2 : s.fsk.bitrate == 2400 ? 1 : 0; }
static void o_set_pager_baud(const ls_opt_t *o, int v)
{
    (void)o;
    ls_fsk_cfg_t cfg = s.fsk;
    cfg.bitrate = v == 2 ? 512 : v == 1 ? 2400 : 1200;
    result(ls_field_configure_fsk(&cfg));
}
static const char *const POLARITY[] = { "NORMAL", "INVERTED" };
static int o_polarity(const ls_opt_t *o) { (void)o; return s.config.invert_iq; }
static void o_set_polarity(const ls_opt_t *o, int v)
{
    (void)o;
    ls_lora_cfg_t cfg = s.config;
    cfg.invert_iq = v != 0;
    result(ls_field_configure(&cfg));
}

/* What left the face: the six switches and SEND, MARK and RADIO. Each row
   runs the action its key ran, so D M S B T J E R O and C I P H X K all
   still answer. */
static void action(int i);
static void switch_action(int i);
static void o_action(const ls_opt_t *o) { action(o->arg); }
static void o_switch(const ls_opt_t *o) { switch_action(o->arg); }
static void o_sync_show(const ls_opt_t *o, char *out, size_t n)
{ (void)o; snprintf(out, n, "%s", s.config.sync_word == 0x12 ? "PRIVATE" : s.config.sync_word == 0x34 ? "PUBLIC" : "CUSTOM"); }
static void o_hold_show(const ls_opt_t *o, char *out, size_t n) { (void)o; snprintf(out, n, "%s", s_hold ? "ON" : "OFF"); }
static const char *o_send_why(const ls_opt_t *o)
{
    (void)o;
    if (!s.direct) return "Turn DIRECT on first";
    if (s.transmitting) return "Still sending";
    if (s.mode == LS_LAB_SPECTRUM || LS_LAB_IS_FSK(s.mode)) return "LoRa packet modes only";
    if (s.config.freq_hz >= LS_LORA_RX_NARROW_MAX_HZ) return "Receive only up here";
    return NULL;
}
static const char *o_lora_why(const ls_opt_t *o) { (void)o; return LS_LAB_IS_FSK(s.mode) ? "LoRa modes only" : s.transmitting ? "Still sending" : NULL; }
static const char *o_cal_why(const ls_opt_t *o) { (void)o; return s.sample.imu_valid ? NULL : "No motion sensor"; }
/* SAVE TO FREQS: the frequency the radio is on, in the mode it is in. */
static void o_freqs(const ls_opt_t *o)
{
    (void)o;
    ls_freqs_offer(s.config.freq_hz, s.mode == LS_LAB_POCSAG ? "POCSAG" : LS_LAB_IS_FSK(s.mode) ? "FSK" : "LORA",
                   NULL, "labs", s_feedback, sizeof(s_feedback));
}
static void o_freqs_show(const ls_opt_t *o, char *out, size_t n) { (void)o; snprintf(out, n, "%.4f MHz", s.config.freq_hz / 1e6); }
#define LABS_COMMON \
    { .label = "SYNC PRESET", .kind = LS_OPT_ACTION, .mark = LS_OPT_SETS, .arg = 2, .act = o_switch, .show = o_sync_show, .why_not = o_lora_why }, \
    { .label = "HOLD PLOT", .kind = LS_OPT_ACTION, .mark = LS_OPT_SWITCHES, .arg = 3, .act = o_switch, .show = o_hold_show }, \
    { .label = "CLEAR PLOT", .kind = LS_OPT_ACTION, .mark = LS_OPT_ERASES, .arg = 4, .act = o_switch }, \
    { .label = "SEND ONE PACKET", .kind = LS_OPT_ACTION, .arg = 4, .act = o_action, .leaves = true, .why_not = o_send_why }, \
    { .label = "MARK JOURNAL", .kind = LS_OPT_ACTION, .arg = 5, .act = o_action }, \
    { .label = "CALIBRATE COMPASS", .kind = LS_OPT_ACTION, .mark = LS_OPT_OPENS, .arg = 5, .act = o_switch, .leaves = true, .why_not = o_cal_why }, \
    { .label = "RADIO", .kind = LS_OPT_ACTION, .mark = LS_OPT_OPENS, .arg = 7, .act = o_action, .leaves = true }, \
    { .label = "SAVE TO FREQS", .kind = LS_OPT_ACTION, .act = o_freqs, .show = o_freqs_show }
static const ls_opt_t OPT_LORA[] = {
    LORA_LEVEL(0, "FREQUENCY", 150, 2500, .025), LORA_LEVEL(1, "SPREAD FACTOR", 5, 12, 1), { .label = "BANDWIDTH", .kind = LS_OPT_CYCLE, .names = BW_NAMES, .n = 10, .get = o_bw, .set = o_set_bw, .step = 1 }, LORA_LEVEL(3, "CODING RATE", 5, 8, 1), LORA_LEVEL(4, "POWER", -9, 22, 1),
    LORA_LEVEL(5, "PREAMBLE", 1, 65535, 1), LORA_LEVEL(6, "SYNC WORD", 0, 255, 1), LORA_ROW(7, "CRC"), LORA_ROW(8, "INVERT IQ"), LABS_COMMON };
static const ls_opt_t OPT_GFSK[] = {
    FSK_ROW(0, "FREQUENCY"), FSK_LEVEL(1, "BITRATE", 600, 300000, 100), FSK_LEVEL(2, "DEVIATION", 600, 200000, 100), FSK_LEVEL(3, "BANDWIDTH", 4800, 467000, 100), FSK_LEVEL(4, "SYNC WORD", 0, 4294967295, 1), FSK_LEVEL(5, "PAYLOAD", 1, 255, 1), LABS_COMMON };
static const ls_opt_t OPT_POCSAG[] = {
    FSK_ROW(0, "FREQUENCY"),
    { .label = "BAUD", .kind = LS_OPT_CYCLE, .names = PAGER_BAUD, .n = 2,
      .get = o_pager_baud, .set = o_set_pager_baud },
    { .label = "POLARITY", .kind = LS_OPT_CYCLE, .names = POLARITY, .n = 2,
      .get = o_polarity, .set = o_set_polarity },
    LABS_COMMON,
};
static const ls_opt_t OPT_POCSAG_STREAM[] = {
    FSK_ROW(0, "FREQUENCY"),
    { .label = "BAUD", .kind = LS_OPT_CYCLE, .names = PAGER_BAUD, .n = 3,
      .get = o_pager_baud, .set = o_set_pager_baud },
    { .label = "POLARITY", .kind = LS_OPT_CYCLE, .names = POLARITY, .n = 2,
      .get = o_polarity, .set = o_set_polarity },
    /* The rows that left the face live here in every mode; without them a
       touch-only LR2021 board had no RADIO, MARK or SAVE TO FREQS in POCSAG. */
    LABS_COMMON,
};
#undef LABS_COMMON
#undef LORA_ROW
#undef FSK_ROW
#undef FSK_LEVEL
#undef LORA_LEVEL
static const ls_opt_ctx_t CTX_LABS[] = {
    [LS_LAB_PACKETS]  = { .name = "PACKETS", .job = LS_RSEL_LABS, .radio = LS_RSEL_NONE, LS_OPT_ROWS(OPT_LORA) },
    [LS_LAB_BEARING]  = { .name = "BEARING", .job = LS_RSEL_LABS, .radio = LS_RSEL_NONE, LS_OPT_ROWS(OPT_LORA) },
    [LS_LAB_GFSK]     = { .name = "GFSK", .job = LS_RSEL_LABS, .radio = LS_RSEL_NONE, LS_OPT_ROWS(OPT_GFSK) },
    [LS_LAB_POCSAG]   = { .name = "POCSAG", .job = LS_RSEL_LABS, .radio = LS_RSEL_NONE, LS_OPT_ROWS(OPT_POCSAG) },
};
static const ls_opt_ctx_t CTX_POCSAG_STREAM = {
    .name = "POCSAG", .job = LS_RSEL_LABS, .radio = LS_RSEL_NONE, LS_OPT_ROWS(OPT_POCSAG_STREAM)
};
static const ls_opt_ctx_t *labs_options(void)
{
    if (s.mode == LS_LAB_POCSAG && (ls_lora_caps() & LS_LORA_CAP_FSK_STREAM)) return &CTX_POCSAG_STREAM;
    const int m = s.mode == LS_LAB_SPECTRUM ? LS_LAB_PACKETS : (int)s.mode;
    return m >= 0 && m < (int)(sizeof(CTX_LABS) / sizeof(CTX_LABS[0])) ? &CTX_LABS[m] : NULL;
}

static void send_text(const char *text) { result(ls_field_transmit(text)); }
static void action(int i)
{
    s_feedback[0] = 0;
    if (i == 0) result(ls_field_direct(!(s.direct || s.requested)));
    else if (i == 1) go_home();
    else if (i == 2) { if (LS_LAB_IS_FSK(s.mode)) setup_fsk(); else setup(); }
    else if (i == 3) open_band_picker();
    else if (i == 4) {
        if (!s.direct || s.transmitting || s.mode == LS_LAB_SPECTRUM || LS_LAB_IS_FSK(s.mode) ||
            s.config.freq_hz >= LS_LORA_RX_NARROW_MAX_HZ) { result(false); return; }
        ls_keyboard_open("SEND ONE LORA PACKET", "", 64, send_text);
    } else if (i == 5) { result(ls_field_mark_lora()); if (ls_tui_is_square() && !s_feedback[0]) snprintf(s_feedback, sizeof(s_feedback), "Marked in the journal"); }
    /* The survey log: samples.csv, one row per sample, carrying RSSI, SNR,
       frequency and packet counts alongside GPS and the IMU. It is what
       BEARING is worth keeping - not packet payloads, which
       this writer does not carry. JOURNAL has had this button all along;
       the screen actually doing the measuring did not. */
    else if (i == 6) result(ls_field_record_source(LS_FIELD_LORA, !s.recording));
    /* The same list as every app; Labs works the LoRa chip, and the list
       says so for the others. */
    else if (i == 7) {
        ls_field_snapshot(&s);
        const bool bearing = s.mode == LS_LAB_BEARING && s.direct && s.config.sync_word == 0x34 &&
                             !s.transmitting && !s.recording;
        ls_rsel_open_capture(LS_RSEL_LABS, NULL, bearing ? s.config.freq_hz : 0);
    }
    else if (i == 8) ls_opt_open(labs_options());
}
static void switch_action(int i)
{
    if (LS_LAB_IS_FSK(s.mode) && (i == 0 || i == 2 || (i == 1 && s.mode != LS_LAB_POCSAG))) return;
    ls_lora_cfg_t cfg = s.config;
    if (i == 0) { cfg.crc_on = !cfg.crc_on; result(ls_field_configure(&cfg)); }
    else if (i == 1) { cfg.invert_iq = !cfg.invert_iq; result(ls_field_configure(&cfg)); }
    else if (i == 2) { cfg.sync_word = cfg.sync_word == 0x34 ? 0x12 : 0x34; result(ls_field_configure(&cfg)); }
    else if (i == 3) { s_hold = !s_hold; snprintf(s_feedback, sizeof(s_feedback), "%s", s_hold ? "Plot held; compass and receiver stay live" : "Plot following live samples"); }
    else if (i == 4) { s_hold = false; result(ls_field_clear_plot()); }
    else if (i == 5) { s_guide_visible = ls_field_calibrate(0); result(s_guide_visible); ls_field_mode(LS_LAB_BEARING); }
}

static void cal_center(tui_surface *sf, tui_rect r, int row, const char *text, uint8_t attr)
{
    int x = r.x + (r.w - (int)strlen(text))/2;
    if (x < r.x) x = r.x;
    tui_put_str(sf, r, x, row, text, attr);
}

static void cal_line(tui_surface *sf, tui_rect r, int x0, int y0, int x1, int y1, uint8_t attr)
{
    int steps = abs(x1-x0) > abs(y1-y0) ? abs(x1-x0) : abs(y1-y0);
    char ch = x0 == x1 ? '|' : y0 == y1 ? '=' : (x1-x0)*(y1-y0) > 0 ? '\\' : '/';
    for (int i = 0; i <= steps; i++)
        tui_put_char(sf, r, x0 + (steps ? (x1-x0)*i/steps : 0),
                     y0 + (steps ? (y1-y0)*i/steps : 0), ch, attr);
}

static void cal_board(tui_surface *sf, tui_rect r, int step, int64_t now)
{
    if (r.w < 22 || r.h < 9) return;
    uint8_t ink = TUI_ATTR((s.calibration_aligned ? TUI_GREEN : TUI_CYAN) | TUI_BRIGHT, TUI_BLACK);
    const int cx = r.x + r.w/2, cy = r.y + r.h/2;
    if (step == LS_COMPASS_FACE_STEPS) {
        static const char *const eight[] = {
            "  .--.      .--.  ", " /    \\    /    \\ ", "|      \\  /      |",
            "|       ><       |", "|      /  \\      |", " \\    /    \\    / ", "  '--'      '--'  "};
        for (int j = 0; j < 7; j++) cal_center(sf, r, cy - 3 + j, eight[j], ink);
        cal_center(sf, r, cy - 5, "WAVE IT IN A FIGURE EIGHT", LS_ATTR_DIM);
        cal_center(sf, r, cy + 5, (now/400000)%2 ? "TURN IT OVER" : "AND AROUND", LS_ATTR_DIM);
        return;
    }
    if (step == 0 || step == 5) {
        int half = r.w/2 - 5; if (half > 13) half = 13;
        int x[] = {cx-half, cx+half-3, cx+half, cx-half+3};
        int y[] = {cy-1, cy-1, cy+2, cy+2};
        for (int i = 0; i < 4; i++) cal_line(sf, r, x[i], y[i], x[(i+1)%4], y[(i+1)%4], ink);
        cal_center(sf, r, cy, step == 0 ? "SCREEN" : "BACK OF BOARD", ink);
        cal_center(sf, r, r.y+r.h-1, "SIDE VIEW", LS_ATTR_DIM);
        cal_center(sf, r, cy-5, step == 0 ? "SCREEN FACES UP" : "SCREEN FACES DOWN", LS_ATTR_DIM);
        for (int j = 0; j < 3; j++) {
            int yarrow = step == 0 ? cy-4+j : cy+3+j;
            cal_center(sf,r,yarrow,step==0?"/|\\":"\\|/",
                (s.calibration_aligned || j == (now/220000)%3) ? ink : LS_ATTR_FAINT);
        }
        return;
    }
    int cw=10, ch=17; ls_tui_geometry(NULL, NULL, &cw, &ch);
    if (cw < 1) cw=10;
    if (ch < 1) ch=17;
    float sy = (r.h-6)*.5f, sx = sy*ch/cw;
    if (sx > (r.w-12)*.5f) { sx=(r.w-12)*.5f; sy=sx*cw/ch; }
    const float angle=(step-1)*1.570796327f, co=cosf(angle), si=sinf(angle);
    const float px[]={-.52f,.52f,.52f,-.52f}, py[]={-1,-1,1,1};
    int x[4],y[4];
    for (int i=0;i<4;i++) { x[i]=cx+(int)lroundf(sx*(px[i]*co-py[i]*si)); y[i]=cy+(int)lroundf(sy*(px[i]*si+py[i]*co)); }
    for (int i=0;i<4;i++) cal_line(sf,r,x[i],y[i],x[(i+1)%4],y[(i+1)%4],ink);
    for (int i=0;i<4;i++) tui_put_char(sf,r,x[i],y[i],'+',ink);
    cal_center(sf,r,cy,"SCREEN",ink);
    const int tx=cx+(int)lroundf(sx*.72f*si), ty=cy-(int)lroundf(sy*.72f*co);
    const int ux=cx-(int)lroundf(sx*.72f*si), uy=cy+(int)lroundf(sy*.72f*co);
    tui_put_str(sf,r,tx-1,ty,"TOP",LS_ATTR_DIM);
    tui_put_str(sf,r,ux-1,uy,"USB",TUI_ATTR(TUI_YELLOW|TUI_BRIGHT,TUI_BLACK));
    if(step==1) {
        static const char *const lift[]={"  /|\\"," / | \\","   |"};
        for(int j=0;j<3;j++)tui_put_str(sf,r,r.x+1,r.y+1+j,lift[j],
            (s.calibration_aligned || j==2-(now/220000)%3)?ink:LS_ATTR_FAINT);
        tui_put_str(sf,r,r.x+1,r.y+4," LIFT",LS_ATTR_DIM);
    } else {
        cal_center(sf,r,r.y,"TURN RIGHT",LS_ATTR_DIM);
        for(int j=0;j<3;j++) {
            int xarrow=cx-7+5*j;
            uint8_t attr=(s.calibration_aligned || j==(now/220000)%3)?ink:LS_ATTR_FAINT;
            tui_put_str(sf,r,xarrow,r.y+1,"==>",attr);
        }
        tui_put_str(sf,r,cx+8,r.y+2,"|",ink);
        tui_put_str(sf,r,cx+8,r.y+3,"v",ink);
    }
    cal_center(sf,r,r.y+r.h-1,"v  THIS EDGE TOWARD FLOOR  v",LS_ATTR_DIM);
}

static void calibration_action(int i)
{
    if (i == 0) { result(ls_field_calibrate(2)); s_guide_visible=false; }
    else if (i == 1) { result(ls_field_calibrate(0)); s_guide_visible=true; }
}

/* The words a page keeps on its last row: on the desk they are the window's
   status bar instead (its keys are under Help > Keys). */
static void hint_line(tui_surface *sf, tui_rect a, const char *text, uint8_t attr)
{
    if (ls_tui_compact()) { ls_tui_status_set(text ? text : "", NULL); return; }
    ls_safe_line(sf, a, a.y + a.h - 1, text, attr);
}
/* What the LoRa radio has done since it was started. */
static const char *tally(void)
{
    static char t[80];
    snprintf(t, sizeof(t), "%lu heard, %lu damaged, %lu sent, last at %.0f dBm", (unsigned long)s.rx, (unsigned long)s.bad, (unsigned long)s.tx, (double)s.sample.rssi);
    if (s.pages) snprintf(t, sizeof(t), "%lu page%s, %lu packets, %lu sent", (unsigned long)s.pages, s.pages == 1 ? "" : "s", (unsigned long)s.rx, (unsigned long)s.tx);
    else if (!s.rx && !s.bad) snprintf(t, sizeof(t), "Nothing heard yet, %lu sent", (unsigned long)s.tx);
    return t;
}
static bool key(ls_tk_t k, char ch);
#if LS_TUI_HAS_COMPACT
/* The compass guide and the full compass in a desk window: each its own
   menu bar and toolbar for the keys its handheld bar had. */
static const char *const CAL_MENUS[] = { "Calibrate" };
static void cal_fill(int which, ls_dui_menu_t *m)
{
    (void)which;
    const bool done=!s.calibrating && s.calibration_step==LS_COMPASS_STEPS && !s.calibration_failed;
    ls_dui_menu_item(m, done ? "Done: use the compass" : "Cancel", "Q", 'q', 0);
    ls_dui_menu_item(m, "Restart the guide", "R", 'r', 0);
}
static const ls_df_app_t DESK_CAL = { CAL_MENUS, 1, cal_fill, key, NULL, TUI_CYAN };
static const char *const CMP_MENUS[] = { "Compass" };
static void cmp_fill(int which, ls_dui_menu_t *m)
{
    (void)which;
    ls_dui_menu_item(m, "Back to Labs", "V", 'v', 0);
    ls_dui_menu_rule(m);
    ls_dui_menu_item(m, "Show received signals", "B", 'b', s_show_signal ? LS_DUI_CHECK : 0);
    ls_dui_menu_item(m, "Mark in the journal", "J", 'j', 0);
    ls_dui_menu_item(m, "Calibrate...", "K", 'k', 0);
}
static const ls_df_app_t DESK_CMP = { CMP_MENUS, 1, cmp_fill, key, NULL, TUI_CYAN };
#endif
static void calibration_draw(tui_surface *sf, tui_rect a, int64_t now)
{
    const bool done=!s.calibrating && s.calibration_step==LS_COMPASS_STEPS && !s.calibration_failed;
    tui_rect p;
#if LS_TUI_HAS_COMPACT
    const bool desk = ls_dui_desk() && a.w >= 60 && a.h >= 18;
    if (desk) {
        const tui_rect body = ls_df_begin(sf, a, &DESK_CAL, true);
        ls_df_tool(sf, done ? "Done" : "Cancel", 'q', false, false, done ? TUI_GREEN : TUI_YELLOW);
        ls_df_tool(sf, "Restart", 'r', false, false, TUI_CYAN);
        p = tui_rect_make(body.x + 1, body.y, body.w - 2, body.h);
        ls_dui_group(sf, p, "Compass setup");
    } else
#endif
    {
    ls_btn_t buttons[]={{done?"DONE":"CANCEL",done?"COMPASS":"BACK",'q',false,false},
                       {"RESTART","GUIDE",'r',false,false}};
    int bh=ls_btn_raised_height(a,2);
    ls_btn_bar_raised(sf,tui_rect_make(a.x,a.y,a.w,bh),buttons,2,-1);
    p=tui_rect_make(a.x,a.y+bh,a.w,a.h-bh-(ls_tui_is_square()?0:2));
    ls_panel_box(sf,p,"COMPASS SETUP",TUI_CYAN);
    }
    tui_rect inside=tui_rect_make(p.x+2,p.y+1,p.w-4,p.h-2);
    const uint8_t green=TUI_ATTR(TUI_GREEN|TUI_BRIGHT,TUI_BLACK);
    const uint8_t yellow=TUI_ATTR(TUI_YELLOW|TUI_BRIGHT,TUI_BLACK);
    if (done || s.calibration_failed) {
        int y=inside.y+inside.h/2-3;
        cal_center(sf,inside,y,done?"[ OK ] CALIBRATION COMPLETE":"[ ! ] LET'S TRY AGAIN",done?green:yellow);
        cal_center(sf,inside,y+2,done?(s.calibration_saved?"Saved on SD card":"Active now; not saved on SD yet."):s.compass_status,LS_ATTR_DIM);
        cal_center(sf,inside,y+4,done?"Turn the screen up and hold it flat.":"Move away from metal, then tap RESTART.",LS_ATTR_DIM);
        cal_center(sf,inside,y+6,done?"Tap DONE to use the compass.":"Your previous calibration is still kept.",LS_ATTR_DIM);
    } else {
        static const char *const names[]={"SCREEN UP","USB EDGE DOWN","RIGHT EDGE DOWN","TOP EDGE DOWN","LEFT EDGE DOWN","SCREEN DOWN","FIGURE EIGHT"};
        static const char *const move[]={"Lay it flat, with the screen facing UP.","Stand it upright, like holding a phone.","Turn right; lower the RIGHT edge.","Keep turning until the TOP edge is down.","Keep turning until the LEFT edge is down.","Turn it over, with the screen facing DOWN.","Wave it slowly in a big figure eight."};
        static const char *const detail[]={"Hold it in your hand, away from metal.","The screen faces you; USB edge is down.","The USB edge now points to your left.","The USB edge now points up.","The USB edge now points to your right.","Hold 2 seconds, then turn it back over.","Tip and turn it every way as you go."};
        const unsigned steps=LS_COMPASS_STEPS;
        unsigned step=s.calibration_step<steps?s.calibration_step:steps-1;
        const bool eight=step==LS_COMPASS_FACE_STEPS;
        char line[96]; snprintf(line,sizeof(line),"%u / %u   %s",step+1,steps,names[step]);
        cal_center(sf,inside,inside.y,line,yellow);
        tui_rect picture, words;
        if (inside.w >= 76) {
            picture=tui_rect_make(inside.x,inside.y+2,34,inside.h-3);
            words=tui_rect_make(inside.x+36,inside.y+3,inside.w-36,inside.h-4);
        } else {
            int h=inside.h-(ls_tui_is_square()?10:12); if(h>22)h=22; if(h<0)h=0;
            picture=tui_rect_make(inside.x,inside.y+2,inside.w,h);
            words=tui_rect_make(inside.x,picture.y+picture.h+1,inside.w,inside.h-h-3);
        }
        LS_DF_ART(sf,picture,cal_board(sf,picture,(int)step,now));   /* the board picture on its own glass */
        cal_center(sf,words,words.y,move[step],LS_ATTR_DIM);
        cal_center(sf,words,words.y+2,detail[step],LS_ATTR_DIM);
        if (!s.sample.imu_valid || !s.sample.imu.mag_valid) snprintf(line,sizeof(line),"Waiting for the motion sensor...");
        else if (eight) snprintf(line,sizeof(line),"DIRECTIONS  %u of %u",
                                 (unsigned)s.calibration_cover,(unsigned)LS_COMPASS_COVER_NEEDED);
        else if (s.calibration_hold) snprintf(line,sizeof(line),"HOLD STILL  %.1f seconds",(LS_COMPASS_HOLD_SAMPLES-s.calibration_hold)/10.0);
        else snprintf(line,sizeof(line),"%s",s.calibration_aligned?"Position matched. Hold still.":"Move the board to match the picture.");
        cal_center(sf,words,words.y+4,line,(s.calibration_aligned||eight)?green:yellow);
        char bar[23]="[--------------------]";
        const int filled=eight?s.calibration_cover*20/LS_COMPASS_COVER_NEEDED:s.calibration_hold;
        for(int i=0;i<filled && i<20;i++)bar[i+1]='#';
        cal_center(sf,words,words.y+5,bar,green);
        if(!ls_tui_is_square())cal_center(sf,words,words.y+7,"Next step is automatic. No tapping needed.",LS_ATTR_DIM);
        if(words.h>=22) {
            cal_center(sf,words,words.y+10,"YOUR PROGRESS",LS_ATTR_DIM);
            for(unsigned i=0;i<steps;i++) {
                snprintf(line,sizeof(line),"%u [%s] %-16s",i+1,i<step?"OK":i==step?">>":"  ",names[i]);
                cal_center(sf,words,words.y+12+i,line,i<step?green:i==step?yellow:LS_ATTR_DIM);
            }
        } else {
            char progress[60]; int n=0;
            for(unsigned i=0;i<steps;i++)n+=snprintf(progress+n,sizeof(progress)-n,"%s%u:%s",i?"  ":"",i+1,i<step?"OK":i==step?">>":"--");
            cal_center(sf,words,words.y+(ls_tui_is_square()?6:9),progress,LS_ATTR_DIM);
        }
    }
#if LS_TUI_HAS_COMPACT
    if (desk) {
        ls_tui_status_set(s.direct ? "Mesh paused: Direct is still on" : "Mesh stays active during calibration", NULL);
        ls_df_end(sf);
        return;
    }
#endif
    if(ls_tui_is_square())return;
    ls_safe_line(sf,a,a.y+a.h-2,s.direct?"Mesh paused: DIRECT is still on":"Mesh stays active during calibration",LS_ATTR_DIM);
    hint_line(sf, a, s.compass_status, LS_ATTR_DIM);
}
static void graph(tui_surface *sf, tui_rect r, const float *values)
{
    /* Bars, one column a cell with eighth-block tops, over a thin floor
       line: -140 dBm is the floor and -30 the top, as before. Colour is the
       level - cyan in the grass, green where a packet would decode, yellow
       and red when the chip is close to overload. */
    if (r.w < 4 || r.h < 3) return;
    for (int x = 0; x < r.w; x++) {
        tui_put_char(sf, r, r.x + x, r.y + r.h - 1, LS_TUI_TRACE(1), TUI_ATTR(TUI_CYAN, TUI_BLACK));
        const float dbm = values[x * LS_FIELD_BINS / r.w];
        float v = (dbm + 140) / 110;
        if (!isfinite(v)) continue;
        if (v < 0) v = 0;
        if (v > 1) v = 1;
        const int eighths = (int)(v * (r.h - 1) * 8 + 0.5f);
        const uint8_t hue = dbm >= -60 ? TUI_RED : dbm >= -80 ? TUI_YELLOW : dbm >= -110 ? TUI_GREEN : TUI_CYAN;
        for (int y = 0; y < r.h - 1; y++) {
            const int base = y * 8, top = eighths < base + 8 ? eighths : base + 8;
            if (top <= base) break;
            tui_put_char(sf, r, r.x + x, r.y + r.h - 2 - y, LS_TUI_TRACE(top - base),
                         TUI_ATTR(hue | (top - base == 8 ? 0 : TUI_BRIGHT), TUI_BLACK));
        }
    }
}
static void polar(tui_surface *sf, tui_rect r)
{
    if (r.w < 8 || r.h < 5) return;
    const int cx = r.x + r.w / 2, cy = r.y + r.h / 2;
    int cw = 10, ch = 17;
    ls_tui_geometry(NULL, NULL, &cw, &ch);
    if (cw < 1) cw = 10;
    if (ch < 1) ch = 17;
    float ry = (r.h - 2) * .45f, rx = ry * ch / cw;
    if (rx > (r.w - 4) * .5f) { rx = (r.w - 4) * .5f; ry = rx * cw / ch; }
    if (s_full_compass) {
        float t = fminf(1, (esp_timer_get_time() - s_full_open_us) / 350000.0f);
        float scale = 1 - .15f * (1-t)*(1-t)*(1-t);
        rx *= scale; ry *= scale;
    }
    const bool valid = s.sample.imu_valid && s.sample.imu.mag_valid && isfinite(s_heading);
    const float heading = valid ? s_heading : 0;
    for (int i = 0; i < 72; i++) {
        float angle = ((float)i * 5 - heading) * .0174532925f;
        int x = cx + (int)(sinf(angle) * rx), y = cy - (int)(cosf(angle) * ry);
        tui_put_char(sf, r, x, y, i % 6 ? '.' : '+', valid ? LS_ATTR_DIM : LS_ATTR_FAINT);
        if (!valid || (s_full_compass && !s_show_signal) || i % 2 || !s_bearing_count[i/2]) continue;
        float v = (s_bearing[i/2] + 140) / 110;
        if (v < .1f) v = .1f;
        if (v > 1) v = 1;
        x = cx + (int)(sinf(angle) * rx * v); y = cy - (int)(cosf(angle) * ry * v);
        tui_put_char(sf, r, x, y, '*', TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK));
    }
    if (valid) {
        static const char cardinals[] = "NESW";
        for (int i = 0; i < 4; i++) {
            float angle = (i * 90 - heading) * .0174532925f;
            int x = cx + (int)lroundf(sinf(angle) * rx * .72f);
            int y = cy - (int)lroundf(cosf(angle) * ry * .72f);
            tui_put_char(sf, r, x, y, cardinals[i],
                         TUI_ATTR((i ? TUI_WHITE : TUI_RED) | TUI_BRIGHT, TUI_BLACK));
        }
        if (s_full_compass && r.h >= 22 && r.w >= 34) {
            for (int degrees = 0; degrees < 360; degrees += 30) {
                float angle = (degrees-heading) * .0174532925f;
                char label[4]; snprintf(label,sizeof(label),"%d",degrees);
                int x = cx + (int)lroundf(sinf(angle)*rx*.9f) - (int)strlen(label)/2;
                int y = cy - (int)lroundf(cosf(angle)*ry*.9f);
                tui_put_str(sf,r,x,y,label,LS_ATTR_DIM);
            }
        }
    }
    int marker_y = s_full_compass ? cy - (int)lroundf(ry) - 2 : r.y;
    tui_put_char(sf, r, cx, marker_y, '^', TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK));
    tui_put_char(sf, r, cx, marker_y + 1, '|', TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK));
    tui_put_char(sf, r, cx, cy, '+', LS_ATTR_DIM);
    if (!valid) tui_put_str(sf, r, cx - 4, cy + 1, "NO MAG", LS_ATTR_DIM);
}
static void square_compass(tui_surface *sf, tui_rect a);
static void full_compass_draw(tui_surface *sf, tui_rect a)
{
    if (ls_tui_is_square()) { square_compass(sf, a); return; }
    ls_panel_box(sf,a,"COMPASS / MAGNETIC",TUI_CYAN);
    const bool wide = a.w > a.h * 2;
    tui_rect dial = tui_rect_make(a.x+2,a.y+2,wide ? a.w/2-3 : a.w-4,
                                  wide ? a.h-10 : a.h-21);
    int cw=10,ch=17; ls_tui_geometry(NULL,NULL,&cw,&ch);
    if (!wide && ch>0 && dial.h > dial.w*cw/ch+2) dial.h=dial.w*cw/ch+2;
    if (dial.h < 8) dial.h = 8;
    polar(sf,dial);
    tui_rect detail = wide ? tui_rect_make(a.x+a.w/2,a.y+3,a.w/2-2,a.h-11) :
                             tui_rect_make(a.x+2,dial.y+dial.h+1,a.w-4,12);
    char line[100];
    if (!wide && detail.w>=24 && s.sample.imu_valid && isfinite(s.sample.heading)) {
        static const uint8_t digits[10][5] = {
            {7,5,5,5,7},{2,6,2,2,7},{7,1,7,4,7},{7,1,7,1,7},{5,5,7,1,1},
            {7,4,7,1,7},{7,4,7,5,7},{7,1,1,1,1},{7,5,7,5,7},{7,5,7,1,7}};
        unsigned h=(unsigned)lroundf(s.sample.heading)%360;
        unsigned values[]={h/100,(h/10)%10,h%10};
        int left=detail.x+(detail.w-22)/2;
        for(int digit=0;digit<3;digit++) for(int y=0;y<5;y++) for(int x=0;x<3;x++)
            if(digits[values[digit]][y] & (4>>x)) for(int px=0;px<2;px++)
                tui_put_char(sf,a,left+digit*8+x*2+px,detail.y+y,'#',
                             TUI_ATTR(TUI_YELLOW|TUI_BRIGHT,TUI_BLACK));
        detail.y+=6;
    }
    static const char *const dirs[]={"N","NE","E","SE","S","SW","W","NW"};
    if (s.sample.imu_valid && s.sample.imu.mag_valid && isfinite(s.sample.heading))
        snprintf(line,sizeof(line),"[ %03u  %s ]  MAGNETIC",
                 (unsigned)lroundf(s.sample.heading)%360,
                 dirs[(unsigned)((s.sample.heading+22.5f)/45)%8]);
    else snprintf(line,sizeof(line),"[ --- ]  WAITING FOR HEADING");
    cal_center(sf,detail,detail.y,line,TUI_ATTR(TUI_YELLOW|TUI_BRIGHT,TUI_BLACK));
    cal_center(sf,detail,detail.y+1,s.sample.imu_valid && s.sample.imu.mag_valid ? "IMU live <350ms / orientation held" : "IMU stale or magnetometer unavailable",TUI_ATTR(TUI_CYAN|TUI_BRIGHT,TUI_BLACK));
    cal_center(sf,detail,detail.y+2,"Board top ^ / N magnetic / deg CW",LS_ATTR_DIM);
    snprintf(line,sizeof(line),ls_tui_keyboard_mode()?"%s: %s / K calibrate":"%s: %s",s.calibration_keyboard?"KEYBOARD":"STANDALONE",
             s.calibrated?(s.calibration_saved?"saved":"RAM only"):"UNCALIBRATED");
    cal_center(sf,detail,detail.y+3,line,TUI_ATTR((s.calibrated?TUI_GREEN:TUI_YELLOW)|TUI_BRIGHT,TUI_BLACK));
    if (s_show_signal) {
        cal_center(sf,detail,detail.y+4,"RECEIVED SIGNALS / latest 2",TUI_ATTR(TUI_CYAN|TUI_BRIGHT,TUI_BLACK));
        for(int i=0;i<2;i++) {
            if(i<s.detection_count) {
                const ls_field_detection_t *d=&s.detections[i];
                long age=(long)((esp_timer_get_time()-d->observed_us)/1000000);
                snprintf(line,sizeof(line),"%s %.3f MHz %+.0f dBm %lds",d->mesh?"MESH":"LORA",
                         d->frequency/1e6,d->rssi,age<0?0:age);
            } else snprintf(line,sizeof(line),"%s",i ? "" : "Waiting for a received packet");
            cal_center(sf,detail,detail.y+5+i,line,LS_ATTR_DIM);
        }
        cal_center(sf,detail,detail.y+7,"HEARD MESH PEERS / may be relayed",TUI_ATTR(TUI_CYAN|TUI_BRIGHT,TUI_BLACK));
        for(int i=0;i<3;i++) {
            if(i<s.peer_count)snprintf(line,sizeof(line),"%.19s  %.8s  %+.0f dBm",
                                      s.peers[i].name,s.peers[i].id,s.peers[i].rssi);
            else snprintf(line,sizeof(line),"%s",i ? "" : "No advertised peers heard");
            cal_center(sf,detail,detail.y+8+i,line,LS_ATTR_DIM);
        }
    } else {
    const ls_imu_sample_t *imu=&s.sample.imu;
    if (s.sample.imu_valid && imu->mag_valid)
        snprintf(line,sizeof(line),"FIELD %.1f uT  |  TURN %+.1f dps",
                 sqrtf(imu->mx*imu->mx+imu->my*imu->my+imu->mz*imu->mz),imu->gz);
    else snprintf(line,sizeof(line),"Magnetometer: waiting for live data");
    cal_center(sf,detail,detail.y+4,line,LS_ATTR_DIM);
    if (s.sample.imu_valid)
        snprintf(line,sizeof(line),"TILT %.0f deg  |  SENSOR %.1f C",
                 atan2f(hypotf(imu->ax,imu->ay),fabsf(imu->az))*57.29578f,imu->temp_c);
    else snprintf(line,sizeof(line),"Motion sensor: waiting for live data");
    cal_center(sf,detail,detail.y+5,line,LS_ATTR_DIM);
    if (s.sample.gps_valid) snprintf(line,sizeof(line),"GPS %.5f  %.5f",s.sample.lat,s.sample.lon);
    else snprintf(line,sizeof(line),"GPS: waiting for a fix");
    cal_center(sf,detail,detail.y+7,line,TUI_ATTR(TUI_CYAN|TUI_BRIGHT,TUI_BLACK));
    if (s.sample.gps_valid) snprintf(line,sizeof(line),"ALT %.1f m",s.sample.alt_m);
    else snprintf(line,sizeof(line),"Hold flat for heading");
    cal_center(sf,detail,detail.y+8,line,LS_ATTR_DIM);
    cal_center(sf,detail,detail.y+10,s.calibrated ? "Calibration retained" : "Calibration required",LS_ATTR_DIM);
    }
    cal_center(sf,detail,detail.y+11,s_show_signal ? "Cyan: board heading at RX, not location" : "Signal overlay hidden",LS_ATTR_DIM);
    if (s_embedded) return;
    ls_btn_t buttons[]={{"BACK","LABS",'v',false,false},{"VIEW",s_show_signal?"SIGNALS":"SENSORS",'b',s_show_signal,false},{"MARK","JOURNAL",'j',false,false},{"CAL","SETUP",'k',false,false}};
    ls_btn_bar_raised(sf,tui_rect_make(a.x+3,a.y+a.h-6,a.w-6,4),buttons,4,button_focus);
}

/* COMPASS's SIMPLE style is this screen's full compass, drawn by this
   code, without this screen's own buttons. */
#if LS_TUI_HAS_COMPACT
/* The full compass in a desk window: the dial on glass at the left, the
   heading on a VFD and what goes with it in group boxes at the right. */
static void desk_compass(tui_surface *sf, tui_rect a)
{
    const tui_rect body = ls_df_begin(sf, a, &DESK_CMP, true);
    ls_df_tool(sf, "Back to Labs", 'v', false, false, TUI_CYAN);
    ls_df_gap();
    ls_df_tool(sf, "Signals", 'b', s_show_signal, false, TUI_GREEN);
    ls_df_tool(sf, "Mark", 'j', false, false, TUI_YELLOW);
    ls_df_tool(sf, "Calibrate", 'k', false, false, TUI_MAGENTA);
    const int x = body.x + 1, w = body.w - 2;
    int dw = w * 11 / 20;
    if (dw < 30) dw = w;
    tui_rect in = ls_dui_group(sf, tui_rect_make(x, body.y, dw - 1, body.h), "Magnetic compass");
    if (in.h >= 5) { const tui_rect g = ls_dui_glass(sf, tui_rect_make(in.x + 1, in.y, in.w - 2, in.h)); LS_DF_ART(sf, g, polar(sf, g)); }
    char line[100];
    const uint8_t val = ls_ink(LS_INK_STRONG, TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
    const bool mag = s.sample.imu_valid && s.sample.imu.mag_valid && isfinite(s.sample.heading);
    if (dw < w) {
        const int rx = x + dw, rw = w - dw;
        in = ls_dui_group(sf, tui_rect_make(rx, body.y, rw, 10), "Heading");
        static const char *const dirs[] = {"N","NE","E","SE","S","SW","W","NW"};
        if (mag) snprintf(line, sizeof(line), "%03u", (unsigned)lroundf(s.sample.heading) % 360);
        else snprintf(line, sizeof(line), "---");
        ls_dui_vfd(sf, tui_rect_make(in.x + 1, in.y, in.w - 2, 5), line, LS_DUI_VFD_AMBER);
        snprintf(line, sizeof(line), "%s magnetic, board top", mag ? dirs[(unsigned)((s.sample.heading + 22.5f) / 45) % 8] : "waiting:");
        tui_put_str(sf, in, in.x + 1, in.y + 5, line, val);
        snprintf(line, sizeof(line), "%s, %s", s.calibration_keyboard ? "keyboard" : "standalone",
                 s.calibrated ? (s.calibration_saved ? "calibration saved" : "calibration in RAM") : "not calibrated");
        tui_put_str(sf, in, in.x + 1, in.y + 6, line,
                    s.calibrated ? ls_ink(LS_INK_GOOD, TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK)) : ls_ink(LS_INK_WARN, TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK)));
        tui_put_str(sf, in, in.x + 1, in.y + 7, s.sample.imu_valid && s.sample.imu.mag_valid ? "Sensor live" : "Sensor stale or no magnetometer", LS_ATTR_DIM);
        if (body.h > 12) {
            in = ls_dui_group(sf, tui_rect_make(rx, body.y + 10, rw, body.h - 10), s_show_signal ? "Received signals" : "Sensors");
            int y = in.y;
            if (s_show_signal) {
                for (int i = 0; i < 2; i++, y++) {
                    if (i < s.detection_count) {
                        const ls_field_detection_t *d = &s.detections[i];
                        const long age = (long)((esp_timer_get_time() - d->observed_us) / 1000000);
                        snprintf(line, sizeof(line), "%s %.3f MHz %+.0f dBm %lds", d->mesh ? "MESH" : "LORA", d->frequency / 1e6, d->rssi, age < 0 ? 0 : age);
                    } else snprintf(line, sizeof(line), "%s", i ? "" : "Waiting for a received packet");
                    tui_put_str(sf, in, in.x + 1, y, line, i < s.detection_count ? val : LS_ATTR_DIM);
                }
                tui_put_str(sf, in, in.x + 1, ++y, "Mesh peers heard (may be relayed)", ls_ink(LS_INK_ACCENT, TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK)));
                y++;
                for (int i = 0; i < 3; i++, y++) {
                    if (i < s.peer_count) snprintf(line, sizeof(line), "%.19s  %.8s  %+.0f dBm", s.peers[i].name, s.peers[i].id, s.peers[i].rssi);
                    else snprintf(line, sizeof(line), "%s", i ? "" : "No advertised peers heard");
                    tui_put_str(sf, in, in.x + 1, y, line, i < s.peer_count ? val : LS_ATTR_DIM);
                }
            } else {
                const ls_imu_sample_t *imu = &s.sample.imu;
                if (s.sample.imu_valid && imu->mag_valid)
                    snprintf(line, sizeof(line), "Field %.1f uT, turn %+.1f dps", sqrtf(imu->mx * imu->mx + imu->my * imu->my + imu->mz * imu->mz), imu->gz);
                else snprintf(line, sizeof(line), "Magnetometer: waiting for live data");
                tui_put_str(sf, in, in.x + 1, y++, line, val);
                if (s.sample.imu_valid)
                    snprintf(line, sizeof(line), "Tilt %.0f deg, sensor %.1f C", atan2f(hypotf(imu->ax, imu->ay), fabsf(imu->az)) * 57.29578f, imu->temp_c);
                else snprintf(line, sizeof(line), "Motion sensor: waiting for live data");
                tui_put_str(sf, in, in.x + 1, y++, line, val);
                if (s.sample.gps_valid) snprintf(line, sizeof(line), "GPS %.5f %.5f, alt %.1f m", s.sample.lat, s.sample.lon, s.sample.alt_m);
                else snprintf(line, sizeof(line), "GPS: waiting for a fix");
                tui_put_str(sf, in, in.x + 1, y++, line, s.sample.gps_valid ? val : LS_ATTR_DIM);
            }
        }
    }
    ls_tui_status_set(s_show_signal ? "Cyan dots: the board's heading when a packet came in, not where it came from" : "Signal overlay hidden", NULL);
    ls_df_end(sf);
}
#endif
void ls_scr_labs_classic_compass(tui_surface *sf, tui_rect a)
{
    ls_field_snapshot(&s);
    const int64_t now = esp_timer_get_time();
    if (now < s.sample.time_us || now - s.sample.time_us > 350000) s.sample.imu_valid = false;
    const float dt = s_heading_us ? (now - s_heading_us) / 1e6f : 1;
    s_heading = ls_compass_ease(s_heading, s.sample.imu_valid && s.sample.imu.mag_valid ? s.sample.heading : NAN, 1 - expf(-dt / .12f));
    s_heading_us = now;
    memcpy(s_bearing, s.bearing, sizeof(s_bearing)); memcpy(s_bearing_count, s.bearing_count, sizeof(s_bearing_count));
    const bool was = s_full_compass;
    s_full_compass = true; s_embedded = true;
    full_compass_draw(sf, a);
    s_full_compass = was; s_embedded = false;
}
/* Inside the frame, never on it: these notes vary in length with the mode. */
static void panel_note(tui_surface *sf, tui_rect panel, int row, const char *text)
{
    const int w = panel.w - 4;
    if (w < 1) return;
    tui_put_str(sf, tui_rect_make(panel.x + 2, row, w, 1),
                panel.x + 2, row, text, LS_ATTR_DIM);
}

static bool key(ls_tk_t k, char ch);
#if LS_TUI_HAS_COMPACT
/* ------------------------------------------------------------ desk window --
   A menu bar and one toolbar; the radio's settings and the counters as two
   group boxes, the frequency on a VFD, the plot on glass (the pages in a
   well), the last packet under it. */
static const char *const DESK_MENUS[] = { "Lab", "Radio", "View" };
static void desk_fill(int which, ls_dui_menu_t *m)
{
    const bool fsk = LS_LAB_IS_FSK(s.mode);
    if (which == 0) {
        ls_dui_menu_item(m, "Direct (pause the mesh)", "D", 'd', s.direct || s.requested ? LS_DUI_CHECK : 0);
        ls_dui_menu_item(m, "All labs", "M", 'm', 0);
        ls_dui_menu_rule(m);
        ls_dui_menu_item(m, "Record samples", "E", 'e', (s.recording ? LS_DUI_CHECK : 0) | (s.ready ? 0 : LS_DUI_OFF));
        ls_dui_menu_item(m, "Send one packet...", "T", 't', o_send_why(NULL) ? LS_DUI_OFF : 0);
        ls_dui_menu_item(m, "Mark in the journal", "J", 'j', 0);
        ls_dui_menu_rule(m);
        ls_dui_menu_item(m, "Calibrate the compass...", "K", 'k', o_cal_why(NULL) ? LS_DUI_OFF : 0);
        ls_dui_menu_item(m, "Options...", "O", 'o', 0);
    } else if (which == 1) {
        ls_dui_menu_item(m, "Band...", "B", 'b', 0);
        ls_dui_menu_item(m, "Setup...", "S", 's', 0);
        ls_dui_menu_item(m, "Radio...", "R", 'r', 0);
        ls_dui_menu_rule(m);
        ls_dui_menu_item(m, "CRC", "C", 'c', (s.config.crc_on ? LS_DUI_CHECK : 0) | (fsk ? LS_DUI_OFF : 0));
        ls_dui_menu_item(m, "Invert IQ", "I", 'i', (s.config.invert_iq ? LS_DUI_CHECK : 0) | (fsk && s.mode != LS_LAB_POCSAG ? LS_DUI_OFF : 0));
        ls_dui_menu_item(m, s.config.sync_word == 0x12 ? "Sync word: private" : s.config.sync_word == 0x34 ? "Sync word: public" : "Sync word: custom",
                         "P", 'p', fsk ? LS_DUI_OFF : 0);
    } else {
        ls_dui_menu_item(m, "Hold the plot", "H", 'h', s_hold ? LS_DUI_CHECK : 0);
        ls_dui_menu_item(m, "Clear the plot", "X", 'x', 0);
        ls_dui_menu_rule(m);
        ls_dui_menu_item(m, "Compass", "V", 'v', 0);
        if (s.mode == LS_LAB_POCSAG) {
            ls_dui_menu_rule(m);
            ls_dui_menu_item(m, "Newer page", "Up", LS_DF_KEY(LS_TK_UP), 0);
            ls_dui_menu_item(m, "Older page", "Down", LS_DF_KEY(LS_TK_DOWN), 0);
        }
    }
}
static const ls_df_app_t DESK = { DESK_MENUS, 3, desk_fill, key, NULL, TUI_CYAN };

static void desk_draw(tui_surface *sf, tui_rect a)
{
    char line[100], t[40];
    const tui_rect body = ls_df_begin(sf, a, &DESK, true);
    snprintf(t, sizeof(t), "Direct %s", s.direct ? "ON" : s.requested ? "WAIT" : "OFF");
    ls_df_tool(sf, t, 'd', s.direct, false, TUI_YELLOW);
    snprintf(t, sizeof(t), "Mode %s", modes[s.mode]);
    ls_df_tool(sf, t, 'm', false, false, TUI_CYAN);
    snprintf(t, sizeof(t), "Band %s", band_now());
    ls_df_tool(sf, t, 'b', false, false, TUI_CYAN);
    snprintf(t, sizeof(t), "Rec %s", rec_face());
    ls_df_tool(sf, t, 'e', s.recording, !s.ready, TUI_RED);
    ls_df_gap();
    ls_df_tool(sf, "Setup", 's', false, false, TUI_CYAN);
    ls_df_tool(sf, "Send", 't', false, o_send_why(NULL) != NULL, TUI_GREEN);
    ls_df_tool(sf, "Mark", 'j', false, false, TUI_YELLOW);
    ls_df_tool(sf, s_hold ? "Held" : "Hold", 'h', s_hold, false, TUI_CYAN);
    ls_df_gap();
    ls_df_tool(sf, "Options", 'o', false, false, TUI_CYAN);
    ls_tui_status_set(s.calibrating && s.compass_status[0] ? s.compass_status : s_feedback[0] ? s_feedback :
                      s.status[0] ? s.status : "Leaving Labs returns the radio to Mesh", NULL);
    const uint8_t val = ls_ink(LS_INK_STRONG, TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
    const int x = body.x + 1, w = body.w - 2, gh = 6;
    const int lw = w * 3 / 5;
    tui_rect in = ls_dui_group(sf, tui_rect_make(x, body.y, lw - 1, gh), "Radio");
    const int vx = in.x + 12;
    ls_df_kv(sf, in, in.x + 1, in.y, vx, "Frequency", NULL, 0);
    snprintf(line, sizeof(line), "%.4f MHz", s.config.freq_hz / 1e6);
    ls_dui_vfd(sf, tui_rect_make(vx - 1, in.y, (int)strlen(line) + 2, 1), line, LS_DUI_VFD_CYAN | LS_DUI_VFD_SMALL);
    if (s.mode == LS_LAB_POCSAG) {
        snprintf(line, sizeof(line), "%lu bd%s", (unsigned long)s.fsk.bitrate, s.config.invert_iq ? ", inverted" : "");
        ls_df_kv(sf, in, in.x + 1, in.y + 1, vx, "POCSAG", line, val);
    } else if (s.mode == LS_LAB_GFSK) {
        snprintf(line, sizeof(line), "%lu bd, dev %.1fk, bw %.1fk", (unsigned long)s.fsk.bitrate,
                 s.fsk.deviation_hz / 1000.0, s.fsk.bandwidth_hz / 1000.0);
        ls_df_kv(sf, in, in.x + 1, in.y + 1, vx, "GFSK", line, val);
    } else {
        snprintf(line, sizeof(line), "SF%u  %.1f kHz  CR 4/%u", s.config.sf, s.config.bw_hz / 1000.0, s.config.cr);
        ls_df_kv(sf, in, in.x + 1, in.y + 1, vx, "LoRa", line, val);
        snprintf(line, sizeof(line), "%s, IQ %s, sync %02X", s.config.crc_on ? "CRC on" : "CRC off",
                 s.config.invert_iq ? "inverted" : "normal", s.config.sync_word);
        ls_df_kv(sf, in, in.x + 1, in.y + 2, vx, "Packets", line, val);
    }
    ls_df_kv(sf, in, in.x + 1, in.y + 3, vx, "Owner", s.direct || s.busy ? "Labs (mesh paused)" : "Mesh (passive view)",
             s.direct || s.busy ? ls_ink(LS_INK_WARN, TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK)) : ls_ink(LS_INK_GOOD, TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK)));
    in = ls_dui_group(sf, tui_rect_make(x + lw, body.y, w - lw, gh), "Counters");
    const int cx = in.x + 9;
    snprintf(line, sizeof(line), "%lu", (unsigned long)s.rx);
    ls_df_kv(sf, in, in.x + 1, in.y, cx, "Heard", line, val);
    snprintf(line, sizeof(line), "%lu", (unsigned long)s.bad);
    ls_df_kv(sf, in, in.x + 1, in.y + 1, cx, "Bad", line, s.bad ? ls_ink(LS_INK_BAD, TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK)) : val);
    snprintf(line, sizeof(line), "%lu", (unsigned long)s.tx);
    ls_df_kv(sf, in, in.x + 1, in.y + 2, cx, "Sent", line, val);
    if (s.mode == LS_LAB_POCSAG) snprintf(line, sizeof(line), "%lu", (unsigned long)s.pages);
    else snprintf(line, sizeof(line), "%s", s.sample.gps_valid ? "fresh fix" : "no fix");
    ls_df_kv(sf, in, in.x + 1, in.y + 3, cx, s.mode == LS_LAB_POCSAG ? "Pages" : "GPS", line, val);
    /* The plot, then the last packet. */
    const int ph = body.h - gh - (s.mode == LS_LAB_POCSAG ? 0 : 3);
    const char *caption = s.mode == LS_LAB_BEARING ? "Bearing: yellow is the board's top, red N is north" :
        s.mode == LS_LAB_POCSAG ? "Pages" :
        s.direct ? "Channel RSSI, 6.4 s, -140 to -30 dBm" : "Last mesh packet RSSI, -140 to -30 dBm";
    in = ls_dui_group(sf, tui_rect_make(x, body.y + gh, w, ph), caption);
    if (in.h >= 3) {
        if (s.mode == LS_LAB_POCSAG) {
            const tui_rect wl = ls_dui_well(sf, tui_rect_make(in.x + 1, in.y, in.w - 2, in.h), NULL);
            pages_list(sf, tui_rect_make(wl.x + 1, wl.y, wl.w - 2, wl.h));
        } else {
            const tui_rect g = ls_dui_glass(sf, tui_rect_make(in.x + 1, in.y, in.w - 2, in.h));
            if (s.mode == LS_LAB_BEARING) LS_DF_ART(sf, g, polar(sf, g));
            else if (s.mode == LS_LAB_SPECTRUM) {
                tui_put_str(sf, g, g.x + 1, g.y + 1, "The LoRa chip is sweeping for RF SURVEY or COMPASS.", TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK));
                tui_put_str(sf, g, g.x + 1, g.y + 2, "SPECTRUM is the RF LAB app; Mode goes back to PACKETS.", LS_ATTR_DIM);
            } else LS_DF_ART(sf, g, graph(sf, tui_rect_make(g.x + 1, g.y, g.w - 2, g.h), s_trace));
        }
    }
    if (s.mode == LS_LAB_POCSAG) return;
    in = ls_dui_group(sf, tui_rect_make(x, body.y + gh + ph, w, 3), "Last packet");
    int n = s.packet_len < 24 ? s.packet_len : 24, used = 0;
    for (int i = 0; i < n; i++) used += snprintf(line + used, sizeof(line) - (size_t)used, "%02X ", s.packet[i]);
    if (!n) snprintf(line, sizeof(line), "%s", s.mode == LS_LAB_GFSK ? "Waiting for an FSK frame with this sync word" :
                     s.mode == LS_LAB_BEARING && isfinite(s.sample.heading) ? "Turn the board; the plot keeps the strongest bearing" :
                     "Waiting for a matching LoRa packet");
    tui_put_str(sf, in, in.x + 1, in.y, line, n ? ls_ink(LS_INK_STRONG, TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK)) : LS_ATTR_DIM);
}
#endif

/* ------------------------------------------------------------------ LABS --
   Every lab on one page. HUNT and ZIGBEE sat behind five presses of MODE and
   nobody found them, so LORA LABS opens here: each lab is a large card with
   its own picture and what it hears or heard last. LABS (M) or BACK in
   a lab comes back to this page. */
enum { C_PACKETS, C_GFSK, C_POCSAG, C_BEARING, C_HUNT, C_ZIGBEE, C_N };
typedef struct { const char *name; const char *art[3]; uint8_t hue; bool lr; } lab_card_t;
static const lab_card_t CARDS[C_N] = {
    { "PACKETS",
      { " /| /| /| ", "/ |/ |/ | ", "~~~~~~~~~~" }, TUI_CYAN, false },
    { "GFSK",
      { " _   _   _", "| |_| |_| ", "0 1 0 1 0 " }, TUI_GREEN, false },
    { "POCSAG",
      { ".--------.", "|[ 1234 ]|", "'-o----o-'" }, TUI_YELLOW, false },
    { "BEARING",
      { "    N     ", " W--+--E> ", "    S     " }, TUI_MAGENTA, false },
    { "HUNT",
      { " |  ||   |", " || |||| |", "_||_||||_|" }, TUI_RED, true },
    { "ZIGBEE",
      { " o---o    ", "  \\ / \\   ", "   o---o  " }, TUI_BLUE, true },
};
static bool s_home = true;
static int s_sq_top;                        /* the square face's list */
static bool s_sq_packet;                    /* and one packet filling the page */
static int s_card;
static tui_rect s_card_hit[C_N];

/* HUNT goes through its channels one by one on an SX1262. */
static bool card_lr(int c) { return CARDS[c].lr && !(c == C_HUNT && ls_lora_fitted() == LS_LORA_CHIP_SX126X); }
static bool card_ok(int c) { return !card_lr(c) || ls_lora_chip() == LS_LORA_CHIP_LR20XX; }
static int card_now(void)
{
    if (s_x == X_HUNT) return C_HUNT;
    if (s_x == X_ZIGBEE) return C_ZIGBEE;
    return s.mode == LS_LAB_GFSK ? C_GFSK : s.mode == LS_LAB_POCSAG ? C_POCSAG :
           s.mode == LS_LAB_BEARING ? C_BEARING : C_PACKETS;
}

/* The packets PACKETS and GFSK caught this visit, newest first. The worker
   keeps one packet and the last eight detections; this keeps the bytes of
   the last 32 next to the RSSI and SNR they arrived with. */
#define PLOG 32
typedef struct { int64_t us; float rssi, snr; uint32_t hz; uint8_t kind, len; uint8_t b[64]; } plog_t;
EXT_RAM_BSS_ATTR static plog_t s_plog[PLOG];
static int s_plog_n, s_plog_head, s_plog_sel, s_plog_top;
static uint32_t s_plog_rx;
static tui_rect s_plog_hit;
static const plog_t *plog_at(int i) { return &s_plog[(s_plog_head - 1 - i + 2 * PLOG) % PLOG]; }
static void plog_clear(void) { s_plog_n = s_plog_head = s_plog_sel = s_plog_top = 0; }
static void plog_pump(void)
{
    if (s.rx == s_plog_rx) return;
    const bool take = s.rx > s_plog_rx && s.direct && s.packet_len > 0 &&
                      (s.mode == LS_LAB_PACKETS || s.mode == LS_LAB_GFSK);
    s_plog_rx = s.rx;
    if (!take) return;
    plog_t *p = &s_plog[s_plog_head];
    s_plog_head = (s_plog_head + 1) % PLOG;
    if (s_plog_n < PLOG) s_plog_n++;
    const bool d = s.detection_count > 0;
    p->us = d ? s.detections[0].observed_us : esp_timer_get_time();
    p->rssi = d ? s.detections[0].rssi : NAN;
    p->snr = d ? s.detections[0].snr : NAN;
    p->hz = s.config.freq_hz;
    p->kind = (uint8_t)s.mode;
    p->len = (uint8_t)(s.packet_len < 64 ? s.packet_len : 64);
    memcpy(p->b, s.packet, p->len);
    if (s_plog_sel || s_sq_packet) s_plog_sel = s_plog_sel + 1 < s_plog_n ? s_plog_sel + 1 : s_plog_n - 1;  /* stay on the one picked */
}
static void plog_move(int d)
{
    s_plog_sel += d;
    if (s_plog_sel >= s_plog_n) s_plog_sel = s_plog_n - 1;
    if (s_plog_sel < 0) s_plog_sel = 0;
}
static void age(char *out, size_t n, int64_t us, int64_t now)
{
    const long sec = us && now > us ? (long)((now - us) / 1000000) : 0;
    if (sec < 100) snprintf(out, n, "%lds", sec);
    else if (sec < 6000) snprintf(out, n, "%ldm", sec / 60);
    else snprintf(out, n, "%ldh", sec / 3600);
}

static void open_card(int c)
{
    if (c < 0 || c >= C_N) return;
    s_card = c;
    if (!card_ok(c)) { snprintf(s_feedback, sizeof(s_feedback), "%s needs the LR2021 radio", CARDS[c].name); return; }
    s_home = false; s_sq_packet = false; s_sq_top = 0; s_feedback[0] = 0; button_focus = -1; button_slot = 0;
    if (c == C_HUNT || c == C_ZIGBEE) {
        const int want = c == C_HUNT ? X_HUNT : X_ZIGBEE;
        if (s_x == want) return;
        x_leave();
        ls_field_direct(false);   /* the mesh gets the radio back first; the lab takes it from there */
        s_x = want;
        if (want == X_HUNT) labs_hunt_enter(); else labs_zb_enter();
        return;
    }
    x_leave();
    static const ls_lab_mode_t M[] = { LS_LAB_PACKETS, LS_LAB_GFSK, LS_LAB_POCSAG, LS_LAB_BEARING };
    if (M[c] != s.mode) plog_clear();
    if (!ls_field_mode(M[c])) result(false);
}
/* HUNT and ZIGBEE stop on the way out: their packets come through this
   screen's frames, and the cards keep what they found. */
static void go_home(void)
{
    x_leave();
    s_home = true;
    s_card = card_now();
    button_focus = -1;
    s_feedback[0] = 0;
}

static int put_wrapped(tui_surface *sf, tui_rect clip, int x, int y, int w, int lines, const char *t, uint8_t at)
{
    int line = 0;
    for (; line < lines && *t; line++) {
        while (*t == ' ') t++;
        int take = (int)strlen(t);
        if (take > w) { take = w; while (take > 0 && t[take] != ' ') take--; if (!take) take = w; }
        char buf[96];
        snprintf(buf, sizeof(buf), "%.*s", take, t);
        tui_put_str(sf, clip, x, y + line, buf, at);
        t += take;
    }
    return line;
}

/* What a card says it has: real figures from that lab, never a placeholder. */
static bool card_live(int c, char *out, size_t n)
{
    const int64_t now = esp_timer_get_time();
    char t[12];
    switch (c) {
    case C_PACKETS: case C_GFSK: {
        const ls_lab_mode_t m = c == C_GFSK ? LS_LAB_GFSK : LS_LAB_PACKETS;
        int got = 0;
        for (int i = 0; i < s_plog_n; i++) got += plog_at(i)->kind == m;
        if (got) {
            age(t, sizeof(t), plog_at(0)->us, now);
            snprintf(out, n, "%d caught, last %s ago", got, t);
            return true;
        }
        if (c == C_GFSK) snprintf(out, n, "%.3f MHz  %lu bd", s.config.freq_hz / 1e6, (unsigned long)s.fsk.bitrate);
        else snprintf(out, n, "%.3f MHz  SF%u  %.0fk", s.config.freq_hz / 1e6, s.config.sf, s.config.bw_hz / 1000.0);
        return false;
    }
    case C_POCSAG:
        if (s.page_log_count) {
            age(t, sizeof(t), s.page_log[0].ts_us, now);
            snprintf(out, n, "%lu page%s, last %s ago", (unsigned long)s.pages, s.pages == 1 ? "" : "s", t);
            return true;
        }
        snprintf(out, n, "%.4f MHz, no pages yet", s.config.freq_hz / 1e6);
        return false;
    case C_BEARING: {
        static const char *const dirs[] = {"N","NE","E","SE","S","SW","W","NW"};
        if (!s.sample.imu_valid || !isfinite(s.sample.heading)) { snprintf(out, n, "Waiting for the compass"); return false; }
        snprintf(out, n, "Facing %03u %s%s", (unsigned)lroundf(s.sample.heading) % 360,
                 dirs[(unsigned)((s.sample.heading + 22.5f) / 45) % 8], s.calibrated ? "" : ", not calibrated");
        return s.calibrated;
    }
    case C_HUNT: labs_hunt_summary(out, n); return card_ok(c) && strstr(out, "packet");
    default: labs_zb_summary(out, n); return card_ok(c) && strstr(out, "network");
    }
}

/* The level on the channel the chip sits on, as it was read last. */
static bool card_level(tui_surface *sf, tui_rect r)
{
    float top = -140;
    for (int i = 0; i < LS_FIELD_BINS; i++) if (isfinite(s.trace[i]) && s.trace[i] > top) top = s.trace[i];
    if (top <= -139) return false;
    char t[24];
    const int k = snprintf(t, sizeof(t), "%.0f dBm", s.trace[LS_FIELD_BINS - 1]);
    ls_hills(sf, tui_rect_make(r.x, r.y, r.w - k - 1, r.h), s.trace, NULL, LS_FIELD_BINS, -140, top > -70 ? top + 5 : -65, 0);
    tui_put_str(sf, r, r.x + r.w - k, r.y + r.h - 1, t, TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
    return true;
}
/* What it listens with: the two tones inside the filter, to scale. */
static bool card_tones(tui_surface *sf, tui_rect r)
{
    if (!s.fsk.bandwidth_hz || r.h < 2) return false;
    const int mid = r.x + r.w / 2, half = r.w / 2 - 1;
    int off = (int)((uint64_t)s.fsk.deviation_hz * 2u * (unsigned)half / s.fsk.bandwidth_hz);
    if (off > half) off = half;
    for (int x = mid - half; x <= mid + half; x++) tui_put_char(sf, r, x, r.y + 1, x == mid - half ? '[' : x == mid + half ? ']' : '_', TUI_ATTR(TUI_GREEN, TUI_BLACK));
    for (int k = -1; k <= 1; k += 2) for (int y = 0; y < 2; y++) tui_put_char(sf, r, mid + k * off, r.y + y, '|', TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK));
    tui_put_char(sf, r, mid, r.y + 1, '+', TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
    char t[48];
    snprintf(t, sizeof(t), "+-%.1f kHz in %.0f kHz", s.fsk.deviation_hz / 1000.0, s.fsk.bandwidth_hz / 1000.0);
    if (r.h > 2) tui_put_str(sf, r, mid - (int)strlen(t) / 2, r.y + 2, t, LS_ATTR_DIM);
    return true;
}

/* What the lab heard, drawn in the card: its packets by level with the
   newest at the right, the last frame's bits, the last pages, the compass
   and where it was loudest, the channels. Before that, what the radio reads
   on its channel now. */
static bool card_picture(tui_surface *sf, tui_rect r, int c)
{
    char t[96];
    const uint8_t hue = TUI_ATTR(CARDS[c].hue | TUI_BRIGHT, TUI_BLACK);
    if (r.h < 2 || r.w < 16) return false;
    switch (c) {
    case C_PACKETS: {
        int k = 0;
        for (int i = 0; i < s_plog_n && k * 2 < r.w; i++) {
            const plog_t *p = plog_at(i);
            if (p->kind != LS_LAB_PACKETS || !isfinite(p->rssi)) continue;
            float f = (p->rssi + 130) / 90;
            f = f < 0 ? 0 : f > 1 ? 1 : f;
            const int h = 1 + (int)(f * (r.h - 1) + 0.5f), x = r.x + r.w - 1 - k++ * 2;
            for (int y = 0; y < h; y++) tui_put_char(sf, r, x, r.y + r.h - 1 - y, y == h - 1 ? 'o' : '|', y == h - 1 ? TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK) : hue);
        }
        for (int i = 0; !s_plog_n && i < s.detection_count && k * 2 < r.w; i++) {      /* none here: what the mesh heard on this radio */
            float f = (s.detections[i].rssi + 130) / 90;
            f = f < 0 ? 0 : f > 1 ? 1 : f;
            const int h = 1 + (int)(f * (r.h - 1) + 0.5f), x = r.x + r.w - 1 - k++ * 2;
            for (int y = 0; y < h; y++) tui_put_char(sf, r, x, r.y + r.h - 1 - y, y == h - 1 ? 'o' : ':', TUI_ATTR(TUI_CYAN, TUI_BLACK));
        }
        return k > 0 || card_level(sf, r);
    }
    case C_GFSK: {
        const plog_t *p = NULL;
        for (int i = 0; i < s_plog_n && !p; i++) if (plog_at(i)->kind == LS_LAB_GFSK) p = plog_at(i);
        if (!p) return card_tones(sf, r);
        for (int x = 0; x < r.w && x < p->len * 8; x++) {
            const bool b = p->b[x / 8] >> (7 - x % 8) & 1, was = x ? p->b[(x - 1) / 8] >> (7 - (x - 1) % 8) & 1 : b;
            tui_put_char(sf, r, r.x + x, b ? r.y : r.y + 1, b != was ? '|' : b ? '-' : '_', hue);
        }
        for (int i = 0, x = r.x; i < p->len && r.h > 2 && x + 2 < r.x + r.w; i++, x += 3) { snprintf(t, sizeof(t), "%02X", p->b[i]); tui_put_str(sf, r, x, r.y + 2, t, TUI_ATTR(TUI_WHITE, TUI_BLACK)); }
        return true;
    }
    case C_POCSAG:
        for (int i = 0, y = 0; i < s.page_log_count && y < r.h; i++) {      /* whole pages, as many as fit */
            const char *p = s.page_log[i].text[0] ? s.page_log[i].text : "(tone)";
            const int w = r.w - 9, need = ((int)strlen(p) + w - 1) / w + ((int)strlen(p) > w);
            if (y && y + need > r.h) break;
            snprintf(t, sizeof(t), "%7lu", (unsigned long)s.page_log[i].address);
            tui_put_str(sf, r, r.x, r.y + y, t, hue);
            y += put_wrapped(sf, r, r.x + 9, r.y + y, w, r.h - y, p, TUI_ATTR(TUI_WHITE, TUI_BLACK));
        }
        return s.page_log_count > 0 || card_level(sf, r);
    case C_BEARING: {
        if (!s.sample.imu_valid || !isfinite(s.sample.heading)) return false;
        static const char *const W[8] = { "N", "NE", "E", "SE", "S", "SW", "W", "NW" };
        const int mid = r.x + r.w / 2;
        float lo = 0, hi = -200;
        for (int i = 0; i < 36; i++) if (s.bearing_count[i]) { if (s.bearing[i] < lo) lo = s.bearing[i]; if (s.bearing[i] > hi) hi = s.bearing[i]; }
        for (int x = r.x; x < r.x + r.w; x++) {              /* a tape of the horizon, 180 degrees wide */
            const float at = s.sample.heading + (x - mid) * 180.0f / r.w;
            const int d = ((int)lroundf(at) % 360 + 360) % 360, b = d / 10 % 36;
            if (s.bearing_count[b] && r.h > 2) {
                const int h = hi > lo + 1 ? (int)((s.bearing[b] - lo) / (hi - lo) * (r.h - 2) + 0.5f) : 0;
                for (int y = 0; y <= h; y++) tui_put_char(sf, r, x, r.y + r.h - 2 - y, '|', s.bearing[b] >= hi - 0.5f ? TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK) : hue);
            } else tui_put_char(sf, r, x, r.y + r.h - 2, d % 45 < 180 / r.w + 1 ? '+' : '-', TUI_ATTR(TUI_MAGENTA, TUI_BLACK));
        }
        for (int i = 0; i < 8; i++) {
            float off = i * 45 - s.sample.heading;
            while (off > 180) off -= 360;
            while (off < -180) off += 360;
            const int x = mid + (int)lroundf(off * r.w / 180.0f) - (int)strlen(W[i]) / 2;
            if (x > r.x && x + (int)strlen(W[i]) < r.x + r.w) tui_put_str(sf, r, x, r.y + r.h - 1, W[i], TUI_ATTR(TUI_WHITE | (i % 2 ? 0 : TUI_BRIGHT), TUI_BLACK));
        }
        tui_put_char(sf, r, mid, r.y, 'v', TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
        return true;
    }
    case C_HUNT: return labs_hunt_mini(sf, r);
    default: return labs_zb_mini(sf, r);
    }
}

static void deck_missing(tui_surface *sf, tui_rect r)
{
    for (int c = 0, y = r.y; c < C_N && y < r.y + r.h; c++) {
        if (card_ok(c)) continue;
        s_card_hit[c] = tui_rect_make(r.x, y, r.w, 1);
        tui_put_str(sf, r, r.x + 2, y, CARDS[c].name, c == s_card ? ls_ink(LS_INK_SELECT, TUI_ATTR(TUI_BLACK, TUI_CYAN)) : LS_ATTR_DIM);
        tui_put_str(sf, r, r.x + 14, y++, "needs the LR2021 radio", TUI_ATTR(TUI_YELLOW, TUI_BLACK));
    }
}
/* ---------------------------------------------------------- the square face -- */
static square_bar_t s_sq_bar;
static tui_rect s_sq_head, s_sq_list, s_sq_none;
#define SQ_INK(h) TUI_ATTR((h) | TUI_BRIGHT, TUI_BLACK)
#define SQ_WHITE  TUI_ATTR(TUI_WHITE, TUI_BLACK)

static const char *sq_owner(uint8_t *ink)
{
    *ink = SQ_INK(s.direct ? TUI_GREEN : s.requested ? TUI_YELLOW : TUI_CYAN);
    return s.transmitting ? "SENDING" : s.direct ? "LISTENING" : s.requested ? "TAKING THE RADIO" : "MESH HAS THE RADIO";
}
static void sq_settings(char *out, size_t n)
{
    if (s.mode == LS_LAB_POCSAG) snprintf(out, n, "%lu bd%s", (unsigned long)s.fsk.bitrate, s.config.invert_iq ? " inverted" : "");
    else if (s.mode == LS_LAB_GFSK) snprintf(out, n, "%lu bd dev %.1fk", (unsigned long)s.fsk.bitrate, s.fsk.deviation_hz / 1000.0);
    else snprintf(out, n, "SF%u %.4gk 4/%u", s.config.sf, s.config.bw_hz / 1000.0, s.config.cr);
}
/* The labs: the channel and its level over them, three rows a lab. A lab the
   fitted chip cannot run is one line at the end, and the others get its rows
   for a picture of what they heard. */
static void square_deck(tui_surface *sf, tui_rect a)
{
    char line[100];
    uint8_t ink;
    const bool none = square_no_lora();
    const char *who = none ? "NO LORA RADIO" : sq_owner(&ink);
    const tui_rect h = s_sq_head = tui_rect_make(a.x, a.y, a.w, 8);
    ls_panel_box(sf, h, NULL, none ? TUI_RED : s.direct ? TUI_GREEN : TUI_CYAN);
    square_edge(sf, h, h.y, false, who, none ? SQ_INK(TUI_RED) : ink);
    if (!none) square_edge(sf, h, h.y, true, ls_rsel_name(LS_RSEL_LORA), SQ_WHITE);
    snprintf(line, sizeof(line), "%.3f", s.config.freq_hz / 1e6);
    const int x = h.x + 2 + square_figures(sf, h, h.x + 2, h.y + 1, 3, 3, line, none ? LS_ATTR_DIM : SQ_INK(TUI_CYAN));
    tui_put_str(sf, h, x, h.y + 3, "MHz", SQ_WHITE);
    s_sq_none = none ? tui_rect_make(h.x + h.w - 17, h.y + 2, 16, SQUARE_KEY_H) : tui_rect_make(0, 0, 0, 0);
    if (none) square_key(sf, s_sq_none, "RADIOS", "plugged in", TUI_YELLOW, true);
    else tui_put_str(sf, h, x + 5, h.y + 1, band_now(), SQ_INK(TUI_YELLOW));
    if (!none) graph(sf, tui_rect_make(h.x + 2, h.y + 4, h.w - 4, 3), s_trace);
    sq_settings(line, sizeof(line));
    square_edge(sf, h, h.y + 7, false, s_feedback[0] ? s_feedback : line, s_feedback[0] ? SQ_INK(TUI_YELLOW) : SQ_WHITE);
    if (!s_feedback[0] && !none) {
        snprintf(line, sizeof(line), "%.0f dBm, %lu heard", (double)s_trace[LS_FIELD_BINS - 1], (unsigned long)s.rx);
        square_edge(sf, h, h.y + 7, true, line, SQ_INK(TUI_GREEN));
    }
    int live = 0, y = h.y + h.h;
    for (int c = 0; c < C_N; c++) live += none || card_ok(c);
    int each = (a.y + a.h - y - (C_N - live)) / live;
    each = each < 3 || none ? 3 : each > 6 ? 6 : each;
    for (int c = 0; c < C_N; c++) {
        if (!none && !card_ok(c)) continue;
        const tui_rect r = s_card_hit[c] = tui_rect_make(a.x, y, a.w, each);
        y += each;
        const bool has = card_live(c, line, sizeof(line)), ok = none ? has || c == C_BEARING : true;
        const uint8_t hue = CARDS[c].hue, on = TUI_ATTR(hue | (ok ? TUI_BRIGHT : 0), TUI_BLACK);
        for (int i = 0; i < 3; i++) tui_put_str(sf, r, r.x + 1, r.y + i, CARDS[c].art[i], on);
        tui_put_str(sf, r, r.x + 14, r.y, CARDS[c].name, on);
        for (int k = r.x + 15 + (int)strlen(CARDS[c].name); k < r.x + r.w - 1; k++) tui_put_char(sf, r, k, r.y, '-', TUI_ATTR(hue, TUI_BLACK));
        const bool pic = each >= 4 && card_picture(sf, tui_rect_make(r.x + 14, r.y + 1, r.w - 15, each - 2), c);
        put_wrapped(sf, r, r.x + 14, r.y + (pic ? each - 1 : 1), r.w - 15, pic ? 1 : 2, line, !ok ? LS_ATTR_DIM : has ? SQ_INK(TUI_GREEN) : SQ_WHITE);
    }
    if (live < C_N) deck_missing(sf, tui_rect_make(a.x, y, a.w, a.y + a.h - y));
}
static void deck_draw(tui_surface *sf, tui_rect a)
{
    const bool lr = ls_lora_chip() == LS_LORA_CHIP_LR20XX;
    const uint8_t cyan = TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK);
    char line[100];
    if (ls_tui_is_square() && a.h >= 26) { square_deck(sf, a); return; }
    /* The header: an antenna, the radio, who has it. */
    static const char *const ant[3] = { "\\ | /", " \\|/ ", "  |  " };
    for (int i = 0; i < 3; i++) tui_put_str(sf, a, a.x + 1, a.y + i, ant[i], TUI_ATTR(TUI_CYAN, TUI_BLACK));
    tui_put_str(sf, a, a.x + 8, a.y, "LORA LABS", cyan);
    snprintf(line, sizeof(line), "%s", lr ? "LR2021" : "SX1262");
    tui_put_str(sf, a, a.x + a.w - 1 - (int)strlen(line), a.y, line, TUI_ATTR(TUI_WHITE, TUI_BLACK));
    snprintf(line, sizeof(line), "%.4f MHz  %s", s.config.freq_hz / 1e6,
             s.direct ? "DIRECT: Mesh paused" : "Mesh has the radio");
    tui_put_str(sf, a, a.x + 8, a.y + 1, line, TUI_ATTR(s.direct ? TUI_YELLOW : TUI_GREEN, TUI_BLACK));

    const int top = a.y + 4, bottom = a.y + a.h - 2;
    /* A lab this board has no radio for is one line under the others. */
    int live = 0;
    for (int c = 0; c < C_N; c++) live += card_ok(c);
    const int dead = C_N - live;
    const int cols = a.w >= 96 ? 2 : 1, rows = (live + cols - 1) / cols;
    if (ls_tui_is_square() && (bottom + 1 - top - dead) / rows >= 3) {
        /* Its picture, its name, what it hears and what it has. */
        int each = (bottom + 1 - top - dead) / rows;
        if (each > 6) each = 6;
        for (int c = 0, k = 0; c < C_N; c++) {
            if (!card_ok(c)) continue;
            const tui_rect r = tui_rect_make(a.x, top + k++ * each, a.w, each);
            s_card_hit[c] = r;
            const bool sel = c == s_card, ok = card_ok(c);
            const uint8_t hue = ok ? CARDS[c].hue : TUI_BLUE;
            const uint8_t ink = TUI_ATTR(hue | (ok ? TUI_BRIGHT : 0), TUI_BLACK);
            for (int i = 0; i < 3; i++) {
                tui_put_char(sf, r, r.x, r.y + i, sel ? '|' : ':', TUI_ATTR(hue | (sel ? TUI_BRIGHT : 0), TUI_BLACK));
                tui_put_str(sf, r, r.x + 2, r.y + i, CARDS[c].art[i], ink);
            }
            const bool has = card_live(c, line, sizeof(line));
            tui_put_str(sf, r, r.x + 14, r.y, CARDS[c].name, ink);
            for (int x = r.x + 15 + (int)strlen(CARDS[c].name); x < r.x + r.w - 1; x++)
                tui_put_char(sf, r, x, r.y, '-', TUI_ATTR(hue, TUI_BLACK));
            if (each >= 4) card_picture(sf, tui_rect_make(r.x + 14, r.y + 1, r.w - 15, each - 2), c);
            tui_put_str(sf, r, r.x + 14, r.y + (each >= 4 ? each - 1 : 1), line,
                        !ok ? TUI_ATTR(TUI_YELLOW, TUI_BLACK) : has ? TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK) : TUI_ATTR(TUI_WHITE, TUI_BLACK));
        }
        deck_missing(sf, tui_rect_make(a.x, top + live * each, a.w, dead));
        if (s_feedback[0]) hint_line(sf, a, s_feedback, LS_ATTR_DIM);
        return;
    }
    if ((bottom - top - dead) / rows < 5 || a.w < 40) {
        /* A small pane: one row a lab, its name and what it has. */
        for (int c = 0; c < C_N && top + c < bottom; c++) {
            const tui_rect r = tui_rect_make(a.x, top + c, a.w, 1);
            s_card_hit[c] = r;
            const bool sel = c == s_card, ok = card_ok(c);
            card_live(c, line, sizeof(line));
            char row[120];
            snprintf(row, sizeof(row), "%c %-8s %s", sel ? '>' : ' ', CARDS[c].name, line);
            tui_put_str(sf, r, r.x + 1, r.y, row, sel ? ls_ink(LS_INK_SELECT, TUI_ATTR(TUI_BLACK, TUI_CYAN))
                                                     : TUI_ATTR((ok ? CARDS[c].hue : TUI_BLUE) | TUI_BRIGHT, TUI_BLACK));
        }
        hint_line(sf, a, s_feedback[0] ? s_feedback : tally(), LS_ATTR_DIM);
        return;
    }
    int ch = (bottom - top - dead) / rows;
    if (ch > 13) ch = 13;
    if (ch < 5) ch = 5;
    const int cw = a.w / cols;
    for (int c = 0, k = 0; c < C_N; c++) {
        if (!card_ok(c)) continue;
        const tui_rect r = tui_rect_make(a.x + (k % cols) * cw, top + (k / cols) * ch, cw - (cols > 1), ch - 1);
        k++;
        s_card_hit[c] = r;
        const bool sel = c == s_card, ok = card_ok(c);
        const uint8_t hue = ok ? CARDS[c].hue : TUI_BLUE;
        ls_rframe(sf, a, r, sel ? '=' : '-', TUI_ATTR(hue | (sel ? TUI_BRIGHT : 0), TUI_BLACK));
        const int inner = r.h - 2;
        const int art_y = r.y + 1 + (inner > 3 ? (inner - 3) / 2 : 0);
        for (int i = 0; i < 3 && i < inner; i++)
            tui_put_str(sf, a, r.x + 2, art_y + i, CARDS[c].art[i], TUI_ATTR(hue | (ok ? TUI_BRIGHT : 0), TUI_BLACK));
        const int x1 = r.x + 14, tw = r.x + r.w - 2 - x1;
        if (tw < 8) continue;
        const tui_rect tc = tui_rect_make(x1, r.y + 1, tw, inner);
        tui_put_str(sf, tc, x1, r.y + 1, CARDS[c].name, TUI_ATTR((ok ? hue : TUI_WHITE) | TUI_BRIGHT, TUI_BLACK));
        if (card_lr(c)) tui_put_str(sf, tc, x1 + tw - 6, r.y + 1, "LR2021", ok ? LS_ATTR_DIM : TUI_ATTR(TUI_YELLOW, TUI_BLACK));
        card_picture(sf, tui_rect_make(x1, r.y + 2, tw, inner - 2 > 8 ? 8 : inner - 2), c);
        const bool has = card_live(c, line, sizeof(line));
        tui_put_str(sf, tc, x1, r.y + r.h - 2, line,
                    !ok ? TUI_ATTR(TUI_YELLOW, TUI_BLACK) : has ? TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK) : LS_ATTR_DIM);
    }
    deck_missing(sf, tui_rect_make(a.x, top + rows * ch, a.w, dead));
    hint_line(sf, a, s_feedback[0] ? s_feedback : tally(), LS_ATTR_DIM);
}

/* PACKETS and GFSK under the level strip: the log, then the picked packet
   byte by byte. */
static void packets_body(tui_surface *sf, tui_rect area)
{
    s_plog_hit = tui_rect_make(0, 0, 0, 0);
    if (area.h < 4) return;
    const bool fsk = s.mode == LS_LAB_GFSK;
    char line[100], t[12];
    if (!s_plog_n) {
        const uint8_t y = TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK);
        snprintf(line, sizeof(line), s.direct ? "Listening on %.4f MHz" : "DIRECT is off: the mesh has %.4f MHz", s.config.freq_hz / 1e6);
        tui_put_str(sf, area, area.x + 1, area.y + 1, line, y);
        /* What a packet has to be to land here. */
        char v[6][40];
        const char *n[6] = { "SPREADING", "WIDTH", "SYNC", "CODING", "50 BYTES", "FAINTEST" };
        if (fsk) {
            n[0] = "RATE"; n[1] = "DEVIATION"; n[4] = "64 BYTES"; n[3] = "LENGTH"; n[5] = "TONES";
            snprintf(v[0], sizeof(v[0]), "%lu bits a second", (unsigned long)s.fsk.bitrate);
            snprintf(v[1], sizeof(v[1]), "%.1f kHz in %.1f kHz", s.fsk.deviation_hz / 1000.0, s.fsk.bandwidth_hz / 1000.0);
            snprintf(v[2], sizeof(v[2]), "%08lX", (unsigned long)s.fsk.sync_word);
            snprintf(v[3], sizeof(v[3]), "%u bytes", (unsigned)s.fsk.payload_bytes);
            snprintf(v[4], sizeof(v[4]), "%.0f ms on air", s.fsk.bitrate ? 64 * 8000.0 / s.fsk.bitrate : 0.0);
            snprintf(v[5], sizeof(v[5]), "index %.2f", s.fsk.bitrate ? 2.0 * s.fsk.deviation_hz / s.fsk.bitrate : 0.0);
        } else {
            const float bw = s.config.bw_hz ? s.config.bw_hz : 125000;
            snprintf(v[0], sizeof(v[0]), "SF%u", s.config.sf);
            snprintf(v[1], sizeof(v[1]), "%.1f kHz", s.config.bw_hz / 1000.0);
            snprintf(v[2], sizeof(v[2]), "%02X", s.config.sync_word);
            snprintf(v[3], sizeof(v[3]), "4/%u, preamble %u", s.config.cr, s.config.preamble);
            snprintf(v[4], sizeof(v[4]), "%.0f ms on air", ls_lw_air_us(s.config.sf, s.config.bw_hz, s.config.cr - 4, s.config.preamble, 50) / 1000.0);
            snprintf(v[5], sizeof(v[5]), "about %.0f dBm", (double)(-174 + 10 * log10f(bw) + 6 + ls_lw_snr_floor(s.config.sf)));
        }
        for (int i = 0; i < 6 && 3 + i < area.h; i++) {
            tui_put_str(sf, area, area.x + 1, area.y + 3 + i, n[i], LS_ATTR_DIM);
            tui_put_str(sf, area, area.x + 12, area.y + 3 + i, v[i], TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
        }
        return;
    }
    const int64_t now = esp_timer_get_time();
    int list_rows = (area.h - 4) / 2;
    if (list_rows > 12) list_rows = 12;
    if (list_rows > s_plog_n) list_rows = s_plog_n;
    if (list_rows < 2) list_rows = 2;
    snprintf(line, sizeof(line), "CAUGHT %d", s_plog_n);
    const tui_rect box = tui_rect_make(area.x, area.y, area.w, list_rows + 2);
    ls_panel_box(sf, box, line, fsk ? TUI_GREEN : TUI_CYAN);
    if (s_plog_sel >= s_plog_n) s_plog_sel = s_plog_n - 1;
    s_plog_hit = tui_rect_make(box.x + 1, box.y + 1, box.w - 2, list_rows);
    (void)ls_slide_view(&s_sq_drag, s_plog_hit, 1, &s_plog_top, s_plog_n, list_rows, &s_plog_sel);
    for (int i = 0; i < list_rows && s_plog_top + i < s_plog_n; i++) {
        const plog_t *p = plog_at(s_plog_top + i);
        const bool on = s_plog_top + i == s_plog_sel;
        age(t, sizeof(t), p->us, now);
        int u = snprintf(line, sizeof(line), "%c%4s %3uB %4.0f ", on ? '>' : ' ', t, p->len, p->rssi);
        u += isfinite(p->snr) ? snprintf(line + u, sizeof(line) - u, "%+5.1f ", p->snr) : snprintf(line + u, sizeof(line) - u, "   -- ");
        for (int b = 0; b < p->len && b < 6 && u < (int)sizeof(line) - 4; b++) u += snprintf(line + u, sizeof(line) - u, " %02X", p->b[b]);
        const uint8_t ink = on ? ls_ink(LS_INK_SELECT, TUI_ATTR(TUI_BLACK, TUI_CYAN))
                               : p->rssi >= -80 ? TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK)
                               : p->rssi >= -110 ? TUI_ATTR(TUI_WHITE, TUI_BLACK) : LS_ATTR_DIM;
        tui_put_str(sf, s_plog_hit, s_plog_hit.x, s_plog_hit.y + i, line, ink);
    }
    /* The picked one, every byte, hex beside text. */
    const plog_t *p = plog_at(s_plog_sel);
    const tui_rect ib = tui_rect_make(area.x, box.y + box.h, area.w, area.h - box.h);
    if (ib.h < 4) return;
    int text = 0;
    for (int b = 0; b < p->len; b++) text += p->b[b] >= 32 && p->b[b] < 127;
    snprintf(line, sizeof(line), "PACKET %d OF %d", s_plog_sel + 1, s_plog_n);
    ls_panel_box(sf, ib, line, fsk ? TUI_GREEN : TUI_CYAN);
    const tui_rect in = tui_rect_make(ib.x + 2, ib.y + 1, ib.w - 4, ib.h - 2);
    age(t, sizeof(t), p->us, now);
    if (isfinite(p->snr))
        snprintf(line, sizeof(line), "%u bytes  %.0f dBm  SNR %+.1f  %s ago", p->len, p->rssi, p->snr, t);
    else
        snprintf(line, sizeof(line), "%u bytes  %.0f dBm  %s ago", p->len, p->rssi, t);
    tui_put_str(sf, in, in.x, in.y, line, TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
    snprintf(line, sizeof(line), "%.4f MHz  %d%% printable%s", p->hz / 1e6, p->len ? text * 100 / p->len : 0,
             p->len == 64 ? "  (first 64 bytes)" : "");
    tui_put_str(sf, in, in.x, in.y + 1, line, LS_ATTR_DIM);
    for (int row = 0; row * 8 < p->len && 3 + row < in.h; row++) {
        int u = snprintf(line, sizeof(line), "%02X ", row * 8);
        for (int b = row * 8; b < row * 8 + 8; b++)
            u += b < p->len ? snprintf(line + u, sizeof(line) - u, " %02X", p->b[b]) : snprintf(line + u, sizeof(line) - u, "   ");
        u += snprintf(line + u, sizeof(line) - u, "  ");
        for (int b = row * 8; b < row * 8 + 8 && b < p->len; b++)
            line[u++] = p->b[b] >= 32 && p->b[b] < 127 ? (char)p->b[b] : '.';
        line[u] = 0;
        tui_put_str(sf, in, in.x, in.y + 3 + row, line, TUI_ATTR(fsk ? TUI_GREEN : TUI_CYAN, TUI_BLACK));
    }
}

static void sq_packet_page(tui_surface *sf, tui_rect r, uint8_t hue)
{
    const plog_t *p = plog_at(s_plog_sel);
    char line[96], t[12];
    ls_panel_box(sf, r, NULL, hue);
    snprintf(line, sizeof(line), "PACKET %d OF %d", s_plog_sel + 1, s_plog_n);
    square_edge(sf, r, r.y, false, line, SQ_INK(hue));
    age(t, sizeof(t), p->us, esp_timer_get_time());
    snprintf(line, sizeof(line), "%s ago", t);
    square_edge(sf, r, r.y, true, line, SQ_WHITE);
    snprintf(line, sizeof(line), "%.0f", (double)p->rssi);
    int x = r.x + 2 + square_figures(sf, r, r.x + 2, r.y + 1, 3, 3, line, SQ_INK(p->rssi >= -80 ? TUI_YELLOW : p->rssi >= -110 ? TUI_GREEN : TUI_CYAN));
    tui_put_str(sf, r, x, r.y + 3, "dBm", SQ_WHITE);
    x += 6;
    snprintf(line, sizeof(line), "%.4f MHz", p->hz / 1e6);
    tui_put_str(sf, r, x, r.y + 1, line, SQ_INK(TUI_WHITE));
    if (isfinite(p->snr)) { snprintf(line, sizeof(line), "SNR %+.1f dB", (double)p->snr); tui_put_str(sf, r, x, r.y + 2, line, SQ_INK(TUI_GREEN)); }
    snprintf(line, sizeof(line), "%u bytes%s", p->len, p->len == 64 ? ", the first" : "");
    tui_put_str(sf, r, x, r.y + 3, line, SQ_WHITE);
    /* Up to four rows of eight stand broad, what a byte says under it. */
    const bool broad = p->len <= 32;
    for (int b = 0; broad && b < p->len; b++) {
        const bool text = p->b[b] >= 32 && p->b[b] < 127;
        const int x0 = r.x + 3 + b % 8 * 5, y = r.y + 5 + b / 8 * 3;
        snprintf(line, sizeof(line), "%02X", p->b[b]);
        tui_put_str(sf, r, x0, y, line, text ? SQ_INK(hue) : SQ_WHITE);
        if (text) { snprintf(line, sizeof(line), p->b[b] == 32 ? "sp" : "%c", p->b[b]); tui_put_str(sf, r, x0, y + 1, line, p->b[b] == 32 ? LS_ATTR_DIM : SQ_INK(TUI_YELLOW)); }
        else { snprintf(line, sizeof(line), "%u", p->b[b]); tui_put_str(sf, r, x0, y + 1, line, TUI_ATTR(TUI_BLUE | TUI_BRIGHT, TUI_BLACK)); }
    }
    for (int b = 0; !broad && b < p->len; b++) {
        const int y = r.y + 5 + b / 8, k = b % 8;
        if (y >= r.y + r.h - 1) break;
        const bool text = p->b[b] >= 32 && p->b[b] < 127;
        if (!k) { snprintf(line, sizeof(line), "%02X", b); tui_put_str(sf, r, r.x + 2, y, line, TUI_ATTR(TUI_BLUE | TUI_BRIGHT, TUI_BLACK)); }
        snprintf(line, sizeof(line), "%02X", p->b[b]);
        tui_put_str(sf, r, r.x + 6 + k * 3, y, line, text ? SQ_INK(hue) : SQ_WHITE);
        tui_put_char(sf, r, r.x + 32 + k, y, text ? (char)p->b[b] : '.', text ? SQ_INK(TUI_YELLOW) : LS_ATTR_DIM);
    }
    /* every packet caught here, this one marked: how loud, newest right */
    const int top = r.y + (broad ? 5 + (p->len + 7) / 8 * 3 : 6 + (p->len + 7) / 8), foot = r.y + r.h - 3;
    if (foot - top < 3) return;
    int step = (r.w - 5) / (s_plog_n < 1 ? 1 : s_plog_n);
    if (step > 3) step = 3;
    if (step < 1) step = 1;
    for (int i = 0; i < s_plog_n; i++) {
        const plog_t *q = plog_at(i);
        const int cx = r.x + r.w - 3 - i * step, tall = (int)((q->rssi + 140) / 110 * (foot - top) + .5f);
        const uint8_t at = i == s_plog_sel ? SQ_INK(TUI_WHITE) : TUI_ATTR(q->rssi >= -80 ? TUI_YELLOW : q->rssi >= -110 ? TUI_GREEN : TUI_CYAN, TUI_BLACK);
        for (int k = 0; k < tall && k <= foot - top; k++) tui_put_char(sf, r, cx, foot - k, '|', at);
        if (i == s_plog_sel) tui_put_char(sf, r, cx, foot + 1, '^', SQ_INK(TUI_YELLOW));
    }
    tui_put_str(sf, r, r.x + 2, foot + 1, "CAUGHT", LS_ATTR_DIM);
}
/* What this lab caught: packets two rows each, pages three. */
static void sq_list(tui_surface *sf, tui_rect r, uint8_t hue)
{
    const bool pages = s.mode == LS_LAB_POCSAG;
    const int n = pages ? s.page_log_count : s_plog_n, rows = pages ? 3 : 2;
    if (!pages) ls_open_key(sf, &r, "OPEN", hue);
    const int seen = (r.h - 2) / rows;
    const int64_t now = esp_timer_get_time();
    char line[96], t[12];
    ls_panel_box(sf, r, NULL, hue);
    snprintf(line, sizeof(line), pages ? "%lu PAGES" : "%lu CAUGHT", (unsigned long)(pages ? s.pages : (uint32_t)n));
    square_edge(sf, r, r.y, false, line, SQ_INK(hue));
    s_sq_list = tui_rect_make(r.x + 1, r.y + 1, r.w - 2, seen * rows);
    int none = 0;
    (void)ls_slide_view(&s_sq_drag, s_sq_list, rows, &s_sq_top, n, seen, pages ? &none : &s_plog_sel);
    if (n > seen) { snprintf(line, sizeof(line), "%d-%d of %d", s_sq_top + 1, s_sq_top + seen, n); square_edge(sf, r, r.y, true, line, SQ_WHITE); }
    for (int i = 0; i < seen && s_sq_top + i < n; i++) {
        const int y = s_sq_list.y + i * rows, x = s_sq_list.x + 1;
        if (pages) {
            const ls_field_page_t *p = &s.page_log[s_sq_top + i];
            snprintf(line, sizeof(line), "%07lu", (unsigned long)p->address);
            tui_put_str(sf, r, x, y, line, SQ_INK(TUI_YELLOW));
            snprintf(line, sizeof(line), "f%u  %u bd", p->function, p->baud);
            tui_put_str(sf, r, x + 9, y, line, SQ_WHITE);
            if (p->ts_us) { age(t, sizeof(t), p->ts_us, now); tui_put_str(sf, r, r.x + r.w - 2 - (int)strlen(t), y, t, SQ_WHITE); }
            put_wrapped(sf, r, x, y + 1, r.w - 4, 2, p->text, SQ_INK(TUI_GREEN));
            continue;
        }
        const plog_t *p = plog_at(s_sq_top + i);
        for (int k = 0; k < 2 && s_sq_top + i == s_plog_sel; k++) tui_put_char(sf, r, x - 1, y + k, LS_TUI_BLOCK_FULL, SQ_WHITE);
        const uint8_t at = SQ_INK(p->rssi >= -80 ? TUI_YELLOW : p->rssi >= -110 ? TUI_GREEN : TUI_CYAN);
        const int lit = (int)((p->rssi + 140) / 110 * 20 + .5f);
        for (int k = 0; k < lit && k < 20; k++) tui_put_char(sf, r, x + k, y, '=', at);
        snprintf(line, sizeof(line), "%.0f", (double)p->rssi);
        tui_put_str(sf, r, x + 21, y, line, at);
        snprintf(line, sizeof(line), "%uB", p->len);
        tui_put_str(sf, r, x + 27, y, line, SQ_WHITE);
        age(t, sizeof(t), p->us, now);
        tui_put_str(sf, r, r.x + r.w - 2 - (int)strlen(t), y, t, SQ_WHITE);
        int u = 0;
        for (int b = 0; b < p->len && b < 9; b++) u += snprintf(line + u, sizeof(line) - (size_t)u, "%02X ", p->b[b]);
        tui_put_str(sf, r, x + 1, y + 1, line, TUI_ATTR(hue, TUI_BLACK));
        for (int b = 0; b < p->len && b < 13; b++) {
            const bool text = p->b[b] >= 32 && p->b[b] < 127;
            tui_put_char(sf, r, x + 28 + b, y + 1, text ? (char)p->b[b] : '.', text ? SQ_INK(TUI_WHITE) : LS_ATTR_DIM);
        }
    }
}
static void sq_bearing(tui_surface *sf, tui_rect r)
{
    char line[64];
    const bool ok = s.sample.imu_valid && isfinite(s.sample.heading);
    int best = -1;
    for (int i = 0; i < 36; i++) if (s_bearing_count[i] && (best < 0 || s_bearing[i] > s_bearing[best])) best = i;
    /* COMPASS's own dial, how loud each way lying on the card */
    EXT_RAM_BSS_ATTR static float lobe[72];
    float low = INFINITY;
    for (int i = 0; i < 36; i++) if (s_bearing_count[i] && s_bearing[i] < low) low = s_bearing[i];
    for (int i = 0; i < 72; i++) {
        const int b = i / 2;
        const float span = best < 0 ? 0 : fmaxf(s_bearing[best] - low, 6);
        lobe[i] = s_bearing_count[b] ? .15f + .85f * (s_bearing[b] - low) / span : 0;
    }
    const ls_compass_scene_t sc = { .valid = ok && isfinite(s_heading), .heading = isfinite(s_heading) ? s_heading : 0,
        .degraded = !s.calibrated, .target = NAN, .sun = NAN, .lock = NAN, .df = best < 0 ? NAN : best * 10, .df_spread = 5,
        .lobe = best < 0 ? NULL : lobe, .seconds = esp_timer_get_time() / 1e6f, .simple = r.h > 22 };
    ls_compass_art_draw(sf, tui_rect_make(r.x + 1, r.y + 1, r.w - 2, r.h - 5), &sc);
    if (ok) {
        snprintf(line, sizeof(line), "%03u", (unsigned)lroundf(s.sample.heading) % 360);
        square_figures(sf, r, r.x + 2, r.y + r.h - 4, 3, 3, line, SQ_INK(TUI_YELLOW));
    }
    if (best >= 0) {
        tui_put_str(sf, r, r.x + r.w - 9, r.y + r.h - 4, "LOUDEST", SQ_INK(TUI_CYAN));
        snprintf(line, sizeof(line), "%d deg", best * 10);
        tui_put_str(sf, r, r.x + r.w - 2 - (int)strlen(line), r.y + r.h - 3, line, SQ_INK(TUI_WHITE));
        snprintf(line, sizeof(line), "%.0f dBm", (double)s_bearing[best]);
        tui_put_str(sf, r, r.x + r.w - 2 - (int)strlen(line), r.y + r.h - 2, line, SQ_WHITE);
    }
}
/* The compass on its own, as COMPASS draws it. */
static void square_compass(tui_surface *sf, tui_rect a)
{
    ls_panel_box(sf, a, NULL, TUI_MAGENTA);
    square_edge(sf, a, a.y, false, "MAGNETIC NORTH", SQ_INK(TUI_MAGENTA));
    square_edge(sf, a, a.y, true, s.calibrated ? "calibrated" : "not calibrated", SQ_INK(s.calibrated ? TUI_GREEN : TUI_YELLOW));
    sq_bearing(sf, a);
}
static void square_lab(tui_surface *sf, tui_rect a)
{
    static const uint8_t hues[] = { [LS_LAB_PACKETS] = TUI_CYAN, [LS_LAB_BEARING] = TUI_MAGENTA, [LS_LAB_GFSK] = TUI_GREEN, [LS_LAB_POCSAG] = TUI_YELLOW };
    const bool bearing = s.mode == LS_LAB_BEARING, pages = s.mode == LS_LAB_POCSAG, none = square_no_lora();
    const uint8_t hue = (unsigned)s.mode < sizeof(hues) && hues[s.mode] ? hues[s.mode] : TUI_CYAN;
    const int n = pages ? s.page_log_count : bearing ? 0 : s_plog_n;
    tui_rect r = tui_rect_make(a.x, a.y, a.w, a.h - SQUARE_KEY_H);
    char line[64], set[40];
    uint8_t ink;
    s_sq_list = tui_rect_make(0, 0, 0, 0);
    square_btn_t b[3] = { { "BAND", band_now(), TUI_YELLOW, 13, 'b', false },
                          { s.recording ? "SAVING" : "SAVE", s.recording ? rec_face() : "to card", TUI_RED, 10, s.ready ? 'e' : 0, s.recording },
                          { s.direct || s.requested ? "STOP" : "LISTEN", s.direct ? "mesh is paused" : s.requested ? "waiting for it" : "pauses mesh", TUI_GREEN, 20, 'd', s.direct } };
    if (bearing) {
        b[0] = (square_btn_t){ "CALIBRATE", s.calibrated ? "done" : "needed", s.calibrated ? TUI_CYAN : TUI_YELLOW, 13, 'k', false };
        b[1] = (square_btn_t){ "MARK", "journal", TUI_MAGENTA, 11, 'j', false };
    }
    if (none) b[bearing ? 2 : 0] = (square_btn_t){ "RADIOS", "what is plugged in", TUI_YELLOW, 20, 'N', true };
    square_grid(sf, tui_rect_make(a.x, r.y + r.h, a.w, SQUARE_KEY_H), b, none && !bearing ? 1 : 3, &s_sq_bar);
    if (s_sq_packet && n && !pages) { sq_packet_page(sf, r, hue); return; }
    if (n) r.h = 7;
    ls_panel_box(sf, r, NULL, hue);
    snprintf(line, sizeof(line), "%s", modes[s.mode]);
    square_edge(sf, r, r.y, false, line, SQ_INK(hue));
    const char *who = sq_owner(&ink);
    if (none) { who = "NO LORA RADIO"; ink = SQ_INK(TUI_RED); }
    tui_put_str(sf, r, r.x + 3 + (int)strlen(line), r.y, who, ink);
    snprintf(line, sizeof(line), "%.4f", s.config.freq_hz / 1e6);
    square_edge(sf, r, r.y, true, line, SQ_INK(TUI_WHITE));
    if (bearing) sq_bearing(sf, r);
    else if (none) {
        snprintf(line, sizeof(line), "%.3f", s.config.freq_hz / 1e6);
        const int y = r.y + (r.h - 5) / 2, x = r.x + 5 + square_figures(sf, r, r.x + 5, y, n ? 3 : 4, n ? 3 : 5, line, LS_ATTR_DIM);
        tui_put_str(sf, r, x, y + (n ? 2 : 4), "MHz", LS_ATTR_DIM);
    } else graph(sf, tui_rect_make(r.x + 1, r.y + 1, r.w - 2, r.h - 2), s_trace);
    sq_settings(set, sizeof(set));
    snprintf(line, sizeof(line), "%s  %lu ok %lu bad", set, (unsigned long)s.rx, (unsigned long)s.bad);
    square_edge(sf, r, r.y + r.h - 1, false, s_feedback[0] ? s_feedback : line, s_feedback[0] ? SQ_INK(TUI_YELLOW) : SQ_WHITE);
    if (!s_feedback[0] && !none) {
        snprintf(line, sizeof(line), "%.0f dBm", (double)s_trace[LS_FIELD_BINS - 1]);
        square_edge(sf, r, r.y + r.h - 1, true, line, SQ_INK(TUI_GREEN));
    }
    if (n) sq_list(sf, tui_rect_make(a.x, r.y + r.h, a.w, a.h - SQUARE_KEY_H - r.h), hue);
}
static bool sq_on(void) { return ls_tui_is_square() && !s_home && !s_x && !s.calibrating && !s_guide_visible && !s_full_compass; }
static bool sq_touch(int col, int row)
{
    const char c = square_bar_hit(&s_sq_bar, col, row);
    if (c == 'N') { square_radios(LS_RSEL_LABS); return true; }
    if (c) { key(LS_TK_CHAR, c); return true; }
    if (s_sq_packet) { s_sq_packet = false; return true; }
    if (ls_open_key_hit(col, row)) { s_sq_packet = s_plog_n > 0; return true; }
    if (s.mode != LS_LAB_POCSAG && tui_rect_contains(s_sq_list, col, row) && !ls_slide_pick_tap_is_lift(&s_sq_drag)) {
        const int i = s_sq_top + (row - s_sq_list.y) / 2;
        if (i < s_plog_n) { s_plog_sel = i; s_sq_packet = true; }
    }
    return true;
}
/* Sideways: the next packet while one is open, else the next lab. */
static bool swipe(int dx, int dy, int col, int row)
{
    (void)dy; (void)col; (void)row;
    if (!dx || s_home) return false;
    const int d = dx < 0 ? 1 : -1;
    if (s_x) return (s_x == X_HUNT ? labs_hunt_key : labs_zb_key)(d > 0 ? LS_TK_RIGHT : LS_TK_LEFT, 0);
    if (!sq_on()) return false;
    if (s_sq_packet) { plog_move(d); return true; }
    s_sq_top = 0;
    open_card((card_now() + d + C_HUNT) % C_HUNT);
    return true;
}
static void draw(tui_surface *sf, tui_rect a)
{
    if (a.h < 14 || a.w < 24) {
        ls_panel_box(sf, a, NULL, TUI_CYAN);
        tui_put_str(sf, a, a.x + 1, a.y + 1, "Enlarge the pane", LS_ATTR_DIM);
        return;
    }
    if (s_home) {
        ls_field_snapshot(&s);
        plog_pump();
        if (ls_tui_is_square()) memcpy(s_trace, s.trace, sizeof(s_trace));
        deck_draw(sf, a);
        return;
    }
    if (s_x == X_HUNT) { labs_hunt_draw(sf, a); return; }
    if (s_x == X_ZIGBEE) { labs_zb_draw(sf, a); return; }
    ls_field_snapshot(&s);
    plog_pump();
    s_expand_hit = tui_rect_make(0,0,0,0);
    s_page_hit = s_page_nav = tui_rect_make(0,0,0,0);
    const int64_t now = esp_timer_get_time();
    if (s.calibrating || s_guide_visible) { calibration_draw(sf,a,now); return; }
    if(now<s.sample.time_us || now-s.sample.time_us>350000) s.sample.imu_valid=false;
    float dt = s_heading_us ? (now - s_heading_us) / 1e6f : 1;
    s_heading = ls_compass_ease(s_heading, s.sample.imu_valid && s.sample.imu.mag_valid ? s.sample.heading : NAN, 1 - expf(-dt / .12f));
    s_heading_us = now;
    if (!s_hold) {
        memcpy(s_trace, s.trace, sizeof(s_trace));
        memcpy(s_bearing, s.bearing, sizeof(s_bearing)); memcpy(s_bearing_count, s.bearing_count, sizeof(s_bearing_count));
    }
#if LS_TUI_HAS_COMPACT
    if (s_full_compass && ls_dui_desk() && a.w >= 60 && a.h >= 18) { desk_compass(sf, a); return; }
#endif
    if (s_full_compass) { full_compass_draw(sf,a); return; }
    if (ls_tui_is_square() && s.mode != LS_LAB_SPECTRUM && a.h >= 20) { square_lab(sf, a); return; }
#if LS_TUI_HAS_COMPACT
    if (ls_dui_desk() && a.w >= 60 && a.h >= 18) { desk_draw(sf, a); ls_df_end(sf); return; }
#endif
    /* Fifteen keys were on this face. These five are what a hunt touches;
       the switches (CRC, IQ, SYNC, HOLD, CLEAR, CAL), SEND, MARK and RADIO
       are OPTIONS rows and still answer their letters; SETUP is on S. */
    ls_btn_t buttons[] = {{"DIRECT", s.direct ? "ON" : s.requested ? "WAIT" : "OFF", 'd', s.direct, false},
        {"LABS", "ALL", 'm', false, false},
        {"BAND", band_now(), 'b', false, false},
        /* REC is E: R is RADIO, as in every app. */
        {"REC", rec_face(), 'e', s.recording, !s.ready},
        ls_opt_button(labs_options())};
    int bar_h = ls_btn_raised_height(a, 5);
    if (ls_tui_is_square()) {
        /* DIRECT is what makes a lab listen: under the thumb, not in the
           sheet. OPTIONS is there. */
        static const uint8_t hue[4] = { TUI_GREEN, TUI_CYAN, TUI_YELLOW, TUI_RED };
        for (int i = 0; i < 4; i++) if (i == 1 || i == 2) buttons[i].value = NULL;
        a.h -= 3;
        bar_h = 0;
        ls_btn_bar_grid_slot(sf, tui_rect_make(a.x, a.y + a.h, a.w, 3), buttons, 4, -1, LS_BTN_SLOT_SCREEN, 1, hue);
    } else
    ls_btn_bar_raised(sf, tui_rect_make(a.x, a.y, a.w, bar_h), buttons, 5, button_slot==0?button_focus:-1);
    const int top = bar_h;
    tui_rect panel = tui_rect_make(a.x, a.y + top, a.w, a.h - top - 2);
    ls_panel_box(sf, panel, modes[s.mode], TUI_CYAN);
    ls_motion_busy(sf,panel,s.busy || s.transmitting || (s.requested && !s.direct));
    char line[100];
    /* Spreading factor and coding rate are LoRa's and mean nothing to the FSK
       demodulator, so an FSK mode reports what it is actually listening
       with. Showing SF7 while running GFSK is a quiet lie about the radio. */
    if (s.mode == LS_LAB_POCSAG)
        /* Deviation, bandwidth and sync are pinned for paging, so only the
           two that a user can move are worth the width. */
        snprintf(line, sizeof(line), "%.4f MHz  %lu bd  POCSAG%s",
                 s.config.freq_hz / 1e6, (unsigned long)s.fsk.bitrate,
                 s.config.invert_iq ? "  INVERTED" : "");
    else if (s.mode == LS_LAB_GFSK)
        snprintf(line, sizeof(line), "%.4f MHz  %lu bd  dev %.1fk  bw %.1fk",
                 s.config.freq_hz / 1e6, (unsigned long)s.fsk.bitrate,
                 s.fsk.deviation_hz / 1000.0, s.fsk.bandwidth_hz / 1000.0);
    else
        snprintf(line, sizeof(line), "%.4f MHz  SF%u  %.1fk  4/%u", s.config.freq_hz / 1e6, s.config.sf, s.config.bw_hz / 1000.0, s.config.cr);
    tui_put_str(sf, panel, panel.x + 2, panel.y + 1, line, LS_ATTR_DIM);
    snprintf(line, sizeof(line), "%s | RX %lu BAD %lu TX %lu", s.direct || s.busy ? "MESH PAUSED" : "MESH CONTROL", (unsigned long)s.rx, (unsigned long)s.bad, (unsigned long)s.tx);
    uint8_t fresh=ls_fresh(&packet_arrival,s.rx+s.tx+s.bad,600);
    tui_put_str(sf, panel, panel.x + 2, panel.y + 2, line,
                ls_fresh_attr(fresh,TUI_WHITE|TUI_BRIGHT,(s.direct || s.busy ? TUI_YELLOW : TUI_GREEN)|TUI_BRIGHT,TUI_BLACK));
    int plot_h = panel.h - 9;
    if (plot_h > 18) plot_h = 18;
    const int expand_y = a.y + a.h - 6;
    if (s.mode == LS_LAB_BEARING && !ls_tui_is_square()) {
        /* Leave the plot caption and calibration status above EXPAND COMPASS. */
        const int max_plot_h = expand_y - (panel.y + 4) - 3;
        if (plot_h > max_plot_h) plot_h = max_plot_h;
    }
    const bool pkt_lab = s.mode == LS_LAB_PACKETS || s.mode == LS_LAB_GFSK;
    /* the log and the bytes get the room; until there are any, the channel's level does */
    if (pkt_lab && s_plog_n && plot_h > 8) plot_h = 8;
    else if (pkt_lab && !s_plog_n) { plot_h = panel.h - 18; if (plot_h < 5) plot_h = panel.h - 9 < 5 ? panel.h - 9 : 5; }
    tui_rect plot = tui_rect_make(panel.x + 2, panel.y + 4, panel.w - 4, plot_h);
    if (s.mode == LS_LAB_BEARING) polar(sf, plot);
    else if (s.mode == LS_LAB_SPECTRUM) {
        /* RF SURVEY or COMPASS left the worker sweeping. */
        tui_put_str(sf, plot, plot.x + 1, plot.y + 1, "SPECTRUM is the RF LAB app (HOME > USER)", TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK));
        tui_put_str(sf, plot, plot.x + 1, plot.y + 3, "The LoRa chip is sweeping for RF SURVEY", LS_ATTR_DIM);
        tui_put_str(sf, plot, plot.x + 1, plot.y + 4, "or COMPASS. LABS picks another lab.", LS_ATTR_DIM);
    } else if (s.mode == LS_LAB_POCSAG) pages_list(sf, plot);
    else graph(sf, plot, s_trace);
    const char *caption = s.mode == LS_LAB_BEARING ? "Yellow: board top | Red N: north" :
        s.mode == LS_LAB_POCSAG ? s.page_log_count ? "Newest first" : "The last 6.4 seconds of the channel" :
        s.direct ? "6.4 seconds | channel RSSI -140..-30 dBm" : "Last mesh packet RSSI | -140..-30 dBm";
    panel_note(sf, panel, plot.y + plot.h + 1, caption);
    if (s.mode == LS_LAB_BEARING) {
        static const char *const directions[] = {"N","NE","E","SE","S","SW","W","NW"};
        if (isfinite(s.sample.heading)) snprintf(line, sizeof(line), "[%03u %s MAG] %s", (unsigned)lroundf(s.sample.heading) % 360,
            directions[(unsigned)((s.sample.heading + 22.5f) / 45) % 8],
            s.calibrated ? s.calibration_saved ? "calibration saved on SD" : "calibration in RAM" : "NOT CALIBRATED: OPTIONS or K");
        else snprintf(line, sizeof(line), "Waiting for a valid magnetic reading");
        tui_put_str(sf, panel, panel.x + 2, plot.y + plot.h + 2, line, TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK));
    }
    if (panel.h > 36 && !pkt_lab) {
        tui_rect info = tui_rect_make(panel.x + 1, plot.y + plot.h + 3, panel.w - 2, panel.h - plot.h - 11);
        ls_panel_box(sf, info, "LIVE CONTEXT", TUI_CYAN);
        snprintf(line, sizeof(line), "%s", s.direct ? "DIRECT / mesh paused" : "MESH / passive view");
        if (info.h > 3) ls_kv(sf, info, 2, "OWNER", line, LS_ATTR_DIM);
        snprintf(line, sizeof(line), "%.1f dBm", s.trace[LS_FIELD_BINS - 1]);
        if (info.h > 5) ls_kv(sf, info, 4, "RSSI", line, TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK));
        snprintf(line, sizeof(line), "%s", s.sample.gps_valid ? "fresh fix" : "waiting for fix");
        if (info.h > 7) ls_kv(sf, info, 6, "GPS", line, LS_ATTR_DIM);
        if (s.sample.imu_valid && s.sample.imu.mag_valid && isfinite(s.sample.heading)) snprintf(line, sizeof(line), "%.0f magnetic", s.sample.heading);
        else snprintf(line, sizeof(line), "unavailable");
        if (info.h > 9) ls_kv(sf, info, 8, "HEADING", line, LS_ATTR_DIM);
        snprintf(line, sizeof(line), "%s", s.config.crc_on ? "CRC on" : "CRC off");
        if (info.h > 11) ls_kv(sf, info, 10, "PACKETS", line, LS_ATTR_DIM);
        if (info.h > 13) ls_kv(sf, info, 12, "JOURNAL", "MARK attaches this observation", LS_ATTR_DIM);
    }
    if (s.mode == LS_LAB_POCSAG) {
        /* The list above carries the messages; this is the running total,
           which is what tells you the decoder is alive on a quiet channel. */
        snprintf(line, sizeof(line), "%lu page%s decoded this session",
                 (unsigned long)s.pages, s.pages == 1 ? "" : "s");
        panel_note(sf, panel, panel.y + panel.h - 3, line);
    } else if (pkt_lab) {
        const int y0 = plot.y + plot.h + 2;
        packets_body(sf, tui_rect_make(panel.x + 1, y0, panel.w - 2, panel.y + panel.h - 1 - y0));
    }
    ls_safe_line(sf, a, a.y + a.h - 2, s.status, LS_ATTR_DIM);
    hint_line(sf, a, s.calibrating && s.compass_status[0] ? s.compass_status : s_feedback[0] ? s_feedback : tally(), LS_ATTR_DIM);
    if (s.mode == LS_LAB_BEARING) {
        s_expand_hit=tui_rect_make(a.x+3,expand_y,a.w-6,4);
        ls_btn_t expand={"EXPAND","COMPASS",'v',false,false};
        if (ls_tui_is_square()) {   /* beside the rose, clear of its words */
            s_expand_hit = tui_rect_make(panel.x + panel.w - 11, panel.y + 4, 10, 3);
            expand.value = NULL;
            ls_btn_bar_grid_slot(sf,s_expand_hit,&expand,1,-1,LS_BTN_SLOT_QUICK,1,NULL);
        } else
        ls_btn_bar_raised_slot(sf,s_expand_hit,&expand,1,-1,LS_BTN_SLOT_QUICK);
    }
}
/* COMPASS asks for the calibration guide and then opens this screen. */
static bool s_calibrate_on_enter;
void ls_scr_labs_request_calibration(void) { s_calibrate_on_enter = true; }
static void enter_guide(void) { if (s_calibrate_on_enter) { s_home = false; s_calibrate_on_enter = false; s_guide_visible = ls_field_calibrate(0); } }
static uint32_t s_marker_hz;
bool ls_scr_labs_tune_marker(uint32_t hz)
{
    if (!labs_frequency_ok(hz / 1e6) || !ls_field_start()) return false;
    for (int i = 0; i < ls_app_count(); i++) {
        const ls_app_t *app = ls_app_at(i);
        if (app->id && !strcmp(app->id, "labs")) {
            s_marker_hz = hz;
            ls_app_open(i);
            return true;
        }
    }
    return false;
}
static void enter_marker(void)
{
    if (!s_marker_hz) return;
    s_home = false;
    ls_field_snapshot(&s);
    ls_lora_cfg_t cfg = s.config;
    cfg.freq_hz = s_marker_hz;
    cfg.cal_min_mhz = (uint16_t)(s_marker_hz / 1000000u / 4) * 4;
    cfg.cal_max_mhz = cfg.cal_min_mhz + 4;
    s_marker_hz = 0;
    result(ls_field_configure(&cfg) && ls_field_mode(LS_LAB_PACKETS) && ls_field_direct(true));
}
static void enter(void) { s_home = true; s_card = card_now(); expand_compass(false); button_focus=-1;button_slot=0; s_guide_visible = false; s_hold = false; s_heading = NAN; s_heading_us = 0; s_feedback[0] = 0; if (!ls_field_start()) snprintf(s_feedback, sizeof(s_feedback), "Field worker could not start"); ls_field_watch(true); enter_guide(); enter_marker(); }
static void leave(void) { x_leave(); s_sq_packet = false; s_guide_visible = false; ls_field_direct(false); ls_field_calibrate(2); ls_field_watch(false); }
static const int BAR_ACT[5] = { 0, 1, 3, 6, 8 };
static bool in_rect(tui_rect r, int col, int row) { return col >= r.x && col < r.x + r.w && row >= r.y && row < r.y + r.h; }
static bool touch(int col, int row) {
    if (s_home) {
        if (ls_tui_is_square() && s_sq_none.w && in_rect(s_sq_none, col, row)) { square_radios(LS_RSEL_LABS); return true; }
        if (ls_tui_is_square() && in_rect(s_sq_head, col, row)) { open_band_picker(); return true; }
        for (int c = 0; c < C_N; c++) if (in_rect(s_card_hit[c], col, row)) { open_card(c); break; }
        return true;
    }
    if (s_x) {
        const char c = s_x == X_HUNT ? labs_hunt_touch(col, row) : labs_zb_touch(col, row);
        if (c == 'm') go_home();
        else if (c) { if (s_x == X_HUNT) labs_hunt_key(LS_TK_CHAR, c); else labs_zb_key(LS_TK_CHAR, c); }
        return true;
    }
    int i = ls_btn_hit(col,row);
#if LS_TUI_HAS_COMPACT
    if ((s.calibrating || s_guide_visible) && ls_df_on(&DESK_CAL)) { ls_df_touch(col, row); return true; }
    if (s_full_compass && ls_df_on(&DESK_CMP)) { ls_df_touch(col, row); return true; }
#endif
    if (s.calibrating || s_guide_visible) { if(i>=0)calibration_action(i); return true; }
#if LS_TUI_HAS_COMPACT
    if (!s_full_compass && ls_df_on(&DESK)) {
        if (ls_df_touch(col, row)) return true;
        i = -1;     /* no handheld bar in a desk window */
    }
#endif
    if (sq_on() && s.mode != LS_LAB_SPECTRUM) return sq_touch(col, row);
    if (s_full_compass) { if(i==0)expand_compass(false);else if(i==1)s_show_signal=!s_show_signal;else if(i==2)action(5);else if(i==3){expand_compass(false);switch_action(5);}return true; }
    if (col>=s_expand_hit.x && col<s_expand_hit.x+s_expand_hit.w &&
        row>=s_expand_hit.y && row<s_expand_hit.y+s_expand_hit.h) { expand_compass(true);return true; }
    if (ls_slide_pick_tap_is_lift(&s_sq_drag)) return true;
    if (s.mode == LS_LAB_POCSAG) {
        if (col >= s_page_hit.x && col < s_page_hit.x + s_page_hit.w &&
            row >= s_page_hit.y && row < s_page_hit.y + s_page_hit.h) {
            s_page_sel = s_page_top + row - s_page_hit.y; return true;
        }
        if (in_rect(s_page_nav, col, row)) {
            page_move(col < s_page_nav.x + s_page_nav.w / 2 ? -1 : 1); return true;
        }
    }
    if ((s.mode == LS_LAB_PACKETS || s.mode == LS_LAB_GFSK) && in_rect(s_plog_hit, col, row)) {
        s_plog_sel = s_plog_top + row - s_plog_hit.y;
        plog_move(0);
        return true;
    }
    if(i>=0 && i<5)action(BAR_ACT[i]);
    return true;
}
static bool key(ls_tk_t k, char ch) {
    if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
    if (s_home) {
        if (k == LS_TK_UP || k == LS_TK_LEFT) { s_card = (s_card + C_N - 1) % C_N; return true; }
        if (k == LS_TK_DOWN || k == LS_TK_RIGHT) { s_card = (s_card + 1) % C_N; return true; }
        if (k == LS_TK_ENTER) { open_card(s_card); return true; }
        if (k == LS_TK_CHAR && ch >= '1' && ch < '1' + C_N) { open_card(ch - '1'); return true; }
        if (k != LS_TK_CHAR || !ch) return false;
        /* Any other letter is the lab's own (K calibrate, D direct...): open
           the lab it belongs to and let it run, as before this page. */
        s_home = false;
    }
#if LS_TUI_HAS_COMPACT
    if ((s.calibrating || s_guide_visible) && ls_df_on(&DESK_CAL) && ls_df_key(k, ch)) return true;
    if (s_full_compass && ls_df_on(&DESK_CMP) && ls_df_key(k, ch)) return true;
#endif
    if (s_x) {
        if (ls_tui_is_square() && (k == LS_TK_ESC || k == LS_TK_BACKSPACE) && (s_x == X_HUNT ? labs_hunt_key(k, ch) : labs_zb_key(k, ch))) return true;
        if ((k == LS_TK_CHAR && ch == 'm') || k == LS_TK_ESC || k == LS_TK_BACKSPACE) { go_home(); return true; }
        return s_x == X_HUNT ? labs_hunt_key(k, ch) : labs_zb_key(k, ch);
    }
    if (s.calibrating || s_guide_visible) {
        if(k==LS_TK_ESC || k==LS_TK_BACKSPACE || (k==LS_TK_CHAR && ch=='q')) calibration_action(0);
        else if(k==LS_TK_CHAR && ch=='r') calibration_action(1);
        return k==LS_TK_CHAR || k==LS_TK_ESC || k==LS_TK_BACKSPACE;
    }
#if LS_TUI_HAS_COMPACT
    if (!s_full_compass && ls_df_on(&DESK) && ls_df_key(k, ch)) return true;
#endif
    if (s_full_compass) {
        if (k==LS_TK_CHAR && ch=='k') { expand_compass(false);switch_action(5);return true; }
        if (k==LS_TK_ESC || k==LS_TK_BACKSPACE || (k==LS_TK_CHAR && (ch=='v' || ch=='q'))) { expand_compass(false);return true; }
        if (k==LS_TK_CHAR && ch=='j') { action(5);return true; }
        if (k==LS_TK_CHAR && ch=='b') { s_show_signal=!s_show_signal;return true; }
        if (ls_btn_navigate(k,&button_slot,&button_focus,false)) return true;
        if (k==LS_TK_ENTER) { if(button_focus==0)expand_compass(false);else if(button_focus==1)s_show_signal=!s_show_signal;else if(button_focus==2)action(5);else if(button_focus==3){expand_compass(false);switch_action(5);}return true; }
        return false;
    }
    if (k == LS_TK_ESC || k == LS_TK_BACKSPACE) {
        if (s_sq_packet) s_sq_packet = false; else go_home();
        return true;
    }
    if ((s.mode == LS_LAB_PACKETS || s.mode == LS_LAB_GFSK) && s_plog_n && (k == LS_TK_UP || k == LS_TK_DOWN)) {
        plog_move(k == LS_TK_DOWN ? 1 : -1);
        return true;
    }
    if (k==LS_TK_CHAR && ch=='v') { expand_compass(true);return true; }
    /* The page list owns UP/DOWN while it is the view, the way the FM pager
       does. Buttons stay reachable by letter and by thumb. */
    if (s.mode == LS_LAB_POCSAG && (k == LS_TK_UP || k == LS_TK_DOWN)) {
        page_move(k == LS_TK_DOWN ? 1 : -1);
        return true;
    }
    if (ls_btn_navigate(k,&button_slot,&button_focus,false)) return true;
    if (k==LS_TK_ENTER) { if(button_focus>=0 && button_focus<5 && ls_btn_enabled(0,button_focus)) action(BAR_ACT[button_focus]); return true; }
    if (k != LS_TK_CHAR || !ch) return false;
    const char *p = strchr("dmsbtjero", ch); if (p) { action((int)(p - "dmsbtjero")); return true; }
    p = strchr("ciphxk", ch); if (!p) return false; switch_action((int)(p - "ciphxk")); return true;
}
const ls_tui_screen_t ls_scr_labs = {.name="LORA LABS", .enter=enter, .leave=leave, .draw=draw, .key=key, .touch=touch, .swipe=swipe, .hold_auto_rotation=true};
