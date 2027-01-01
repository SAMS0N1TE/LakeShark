/* METERS: the utility meters around you, read off the air.

   Itron ERT meters (SCM, SCM+, IDM) on 902-928 MHz, decoded by rtl_433's
   decoders through rec_ism: on an SDR from REC's stream (rec_ism_listen), on
   the LR2021 by LR433's ERT session. Every meter heard from any radio lands
   in the store (ls_meters_rt.c), WATCH and LR433 included.

   Or, with REGION on EUROPE, Wireless M-Bus meters on 868 MHz through the
   LoRa chip (ls_wmbus.h, drawn by meters_eu.c): who made each, what it
   counts and how loud it is. Those send no reading anybody can use, so the
   register, PIN and NAME are the American side's.

   The look is a meter's own: the selected one's register in stroke figures
   with its last wheel lit, the use per hour as braille bars under it, and a
   row per meter with its mechanical counter. A lamp lights for a moment when
   a reading lands and the screen is still otherwise. */

#include "../../ls_rf_panel.h"
static const char gain_owner;
#include "../../ls_tui_screen.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "../../ls_tui_ui.h"
#include "../../ls_deskui.h"
#include "../../ls_deskframe.h"
#include "../../ls_braille.h"
#include "../../ls_glyph.h"
#include "../../ls_options.h"
#include "../../ls_picker.h"
#include "../../ls_radio_select.h"
#include "../../ls_radio_borrow.h"
#include "../../ls_experiments.h"
#include "../../ls_meters.h"
#include "../../ls_drag_scroll.h"
#include "square_key.h"
#include "scr_sq_kit.h"
#include "rec_state.h"
#include "rec_ism.h"
#include "meters_eu.h"
#include "settings.h"
#include "radio/radio_endpoint.h"
#include "esp_attr.h"
#include "esp_timer.h"
#include "ls_textpack.h"

#define INK(c)  ls_ink_hue(TUI_ATTR((c), TUI_BLACK))
#define CHROME  INK(TUI_CYAN)
#define VALUE   INK(TUI_WHITE | TUI_BRIGHT)
#define NOTE    LS_ATTR_DIM
#define GHOST   LS_ATTR_FAINT
#define WHEEL   INK(TUI_YELLOW | TUI_BRIGHT)
#define LAMP_US 2000000

static EXT_RAM_BSS_ATTR lsm_store_t s_view;
static EXT_RAM_BSS_ATTR float s_use[256];
static uint32_t s_seq = UINT32_MAX;
static uint8_t s_order[LSM_MAX];
static int s_n;
static int64_t s_lamp_until;      /* a reading landed: the lamp is lit */
static int64_t s_last_heard;      /* the newest last_s, to tell a landing */
static uint8_t s_sel_proto;
static char s_sel_id[16];
static char s_hint[96];

/* Which meters: saved, and read once. */
static bool s_eu, s_eu_known;
static void words(void)
{
    snprintf(s_hint, sizeof(s_hint), "%s", s_eu ? "R radio  L listen  M mode  S find size  E region  O options"
                                                : "R radio  L listen  P pin  N name  E region  O options");
}

/* What is listening, and how. */
typedef enum { SRC_NONE, SRC_SDR, SRC_LR } src_t;
static src_t s_src;
static int64_t s_since_us;        /* listening since, 0 when not */
static bool s_listen = true;      /* listening while open, unless paused */
static bool s_sdr_pending;
static char s_why[64];
static char s_holder[20];        /* the app that has the SDR, for the square face */

/* An SDR another app holds: the reason is a key to RADIOS, where that app's
   STOP is ("Stop SUB-GHZ WATCH first" named it and offered no way there). */
bool ls_radios_holder(const char *endpoint_id, char *app, size_t n) __attribute__((weak));
void ls_radios_open(void) __attribute__((weak));
#define RKEY TUI_ATTR(TUI_BLACK, TUI_YELLOW | TUI_BRIGHT)
static tui_rect s_rkey[2];        /* where it is drawn: the header, the idle face */
static bool held(void) { return !strncmp(s_why, " RADIOS: ", 9); }

/* SDR centres: rtlamr's 912.6 first, then the rest of the band in steps a
   256 kS/s capture can see; SCAN visits them all. */
static const uint32_t CENTRES[] = { 912600000u, 911000000u, 914600000u, 916500000u, 919500000u };
#define N_CENTRES ((int)(sizeof(CENTRES) / sizeof(CENTRES[0])))
static const char *const CENTRE_NAMES[N_CENTRES + 1] = { "912.6", "911.0", "914.6", "916.5", "919.5", "SCAN" };
static int s_centre;
static int s_dwell_s = 30;
static int s_show;                /* 0 all, 1 pinned only */

/* ----------------------------------------------------------- receiving -- */

/* METERS keeps its own source. */
static ls_rsel_radio_t s_radio = LS_RSEL_NONE;
static ls_rsel_radio_t radio(void)
{
    if (s_eu) return LS_RSEL_LORA;      /* the one radio with a WM-BUS receiver */
    if (s_radio == LS_RSEL_NONE) {
        const uint32_t stored = settings_get_rec("mtr_src", LS_RSEL_NONE);
        s_radio = stored < LS_RSEL_RADIOS ? (ls_rsel_radio_t)stored :
            !ls_rsel_absent(LS_RSEL_SDR_RTL) ? LS_RSEL_SDR_RTL :
            !ls_rsel_absent(LS_RSEL_SDR_HACKRF) ? LS_RSEL_SDR_HACKRF :
            !ls_rsel_absent(LS_RSEL_LORA) ? LS_RSEL_LORA : LS_RSEL_SDR_RTL;
    }
    return s_radio;
}

/* What the LoRa chip runs for METERS. */
static const ls_experiment_t *session(void) { return s_eu ? &exp_wmbus : ls_exp_find("lr433"); }
/* The LoRa chip's start can fail after it was asked (an SX1262 has no
   OOK or FSK receiver for ERT): then it is not listening, whatever was asked. */
static bool hears(void)
{
    if (s_src == SRC_SDR) { rec_hub_status_t rx; rec_get_hub_status(&rx); return rx.receiver_streaming; }
    return s_src == SRC_LR && (ls_exp_running() == session() || ls_exp_busy());
}

static void stop(void)
{
    if (s_src == SRC_SDR) rec_ism_listen(NULL, 0, 0);
    s_sdr_pending = false;
    ls_radio_borrow_leave(LS_BORROW_METERS);
    if (s_src == SRC_LR) {
        const ls_experiment_t *e = session();
        if (e && (ls_exp_running() == e || ls_exp_wanted() == e)) ls_exp_stop();
    }
    s_src = SRC_NONE;
    s_since_us = 0;
}

static void sdr_start(void)
{
    const char *endpoint = radio() == LS_RSEL_SDR_HACKRF ? LS_RADIO_ENDPOINT_HACKRF_USB : LS_RADIO_ENDPOINT_RTL_USB;
    const ls_borrow_result_t state = ls_radio_borrow(endpoint, LS_BORROW_METERS, LS_BORROW_REC);
    if (state == LS_BORROW_PENDING && esp_timer_get_time() - s_since_us < 5000000) return;
    if (state == LS_BORROW_READY) {
        rec_hub_status_t rx;
        rec_get_hub_status(&rx);
        if (!rx.receiver_streaming) {
            if (esp_timer_get_time() - s_since_us < 5000000) return;
            s_sdr_pending = false;
            ls_radio_borrow_leave(LS_BORROW_METERS);
            snprintf(s_why, sizeof(s_why), "CANNOT LISTEN");
            return;
        }
        const bool scan = s_centre >= N_CENTRES;
        if (rec_ism_listen(scan ? CENTRES : &CENTRES[s_centre], scan ? N_CENTRES : 1, (uint32_t)s_dwell_s * 1000u)) {
            s_src = SRC_SDR;
            s_sdr_pending = false;
            return;
        }
    }
    s_sdr_pending = false;
    ls_radio_borrow_leave(LS_BORROW_METERS);
    char who[20];
    if (!ls_radios_holder || !ls_radios_holder(endpoint, who, sizeof(who)) || !strcmp(who, "REC"))
        snprintf(who, sizeof(who), "SUB-GHZ WATCH");
    snprintf(s_why, sizeof(s_why), " RADIOS: STOP %s  x ", who);
    snprintf(s_holder, sizeof(s_holder), "%s", who);
}

static void start(void)
{
    stop();
    s_why[0] = 0;
    if (!s_listen) return;
    const ls_rsel_radio_t r = radio();
    s_since_us = esp_timer_get_time();
    if (s_eu) {
        ls_exp_start(session());
        s_src = SRC_LR;
    } else if (r == LS_RSEL_SDR_RTL || r == LS_RSEL_SDR_HACKRF) {
        s_sdr_pending = true;
        sdr_start();
    } else if (r == LS_RSEL_LORA) {
        const ls_experiment_t *e = session();
        char arg[] = "ert", *argv[] = { arg };
        char why[64] = "";
        if (e && e->configure && e->configure(1, argv, why, sizeof(why))) { ls_exp_start(e); s_src = SRC_LR; }
        else snprintf(s_why, sizeof(s_why), "%s", why[0] ? why : "LR433 is not in this build");
    } else {
        LS_SNPRINTF(t_scr_meters_s_cannot_hear_ert, s_why, sizeof(s_why), "%s cannot hear ERT; pick an SDR or the LoRa radio", ls_rsel_name(r));
    }
}

/* ------------------------------------------------------------ options -- */

static int o_get_centre(const ls_opt_t *o) { (void)o; return s_centre; }
static void o_set_centre(const ls_opt_t *o, int v) { (void)o; s_centre = v >= 0 && v <= N_CENTRES ? v : 0; start(); }
static double o_dwell(const ls_opt_t *o) { (void)o; return s_dwell_s; }
static void o_set_dwell(const ls_opt_t *o, double v) { (void)o; s_dwell_s = (int)(v + 0.5); if (s_centre >= N_CENTRES) start(); }
static void o_show_dwell(const ls_opt_t *o, char *out, size_t n) { (void)o; snprintf(out, n, "%d s", s_dwell_s); }
static const char *const SHOW_NAMES[] = { "ALL", "PINNED" };
static int o_get_show(const ls_opt_t *o) { (void)o; return s_show; }
static void o_set_show(const ls_opt_t *o, int v) { (void)o; s_show = v ? 1 : 0; s_seq = UINT32_MAX; }
static void o_clear(const ls_opt_t *o) { (void)o; if (s_eu) exp_wmbus_clear(); else ls_meters_clear(); }
static void o_show_clear(const ls_opt_t *o, char *out, size_t n) { (void)o; LS_SNPUTS(t_scr_meters_meters_not_pinned_or, out, n, "meters not pinned or named"); }

static void o_show_clear_eu(const ls_opt_t *o, char *out, size_t n) { (void)o; snprintf(out, n, "the list and its counts"); }
static const char *const REGION_NAMES[] = { "US ERT", "EU WM-BUS" };
static const char *const MODE_NAMES[LAP_METER_PROFILES] = { "S", "T", "C A", "C B" };
static void set_region(bool eu);
static void set_mode(int v)
{
    exp_wmbus_set_profile(v);
    meu_forget();
    settings_set_rec("mtr_wm", (uint32_t)v);
}
static int mode(void) { exp_wmbus_live_t v; exp_wmbus_live(&v); return v.profile; }
static int o_get_region(const ls_opt_t *o) { (void)o; return s_eu; }
static void o_set_region(const ls_opt_t *o, int v) { (void)o; set_region(v == 1); }
static int o_get_mode(const ls_opt_t *o) { (void)o; return mode(); }
static void o_set_mode(const ls_opt_t *o, int v) { (void)o; set_mode(v); }

/* REGION leads both lists, so an open list stays on it as the rest changes. */
#define REGION_ROW { .label = "REGION", .kind = LS_OPT_CYCLE, .names = REGION_NAMES, .n = 2, .get = o_get_region, .set = o_set_region }
static const ls_opt_t OPTS_EU[] = {
    REGION_ROW,
    { .label = "MODE", .kind = LS_OPT_CYCLE, .names = MODE_NAMES, .n = LAP_METER_PROFILES, .get = o_get_mode, .set = o_set_mode },
    { .label = "CLEAR", .kind = LS_OPT_ACTION, .mark = LS_OPT_ERASES, .act = o_clear, .show = o_show_clear_eu },
};
static const ls_opt_t OPTS[] = {
    REGION_ROW,
    { .label = "CENTRE MHz", .kind = LS_OPT_CYCLE, .radios = LS_OPT_SDR, .names = CENTRE_NAMES, .n = N_CENTRES + 1,
      .get = o_get_centre, .set = o_set_centre },
    { .label = "CH TIME", .kind = LS_OPT_LEVEL, .radios = LS_OPT_SDR, .num = o_dwell, .set_num = o_set_dwell,
      .lo = 10, .hi = 300, .step = 10, .unit = "seconds at each centre", .show = o_show_dwell },
    { .label = "SHOW", .kind = LS_OPT_CYCLE, .names = SHOW_NAMES, .n = 2, .get = o_get_show, .set = o_set_show },
    { .label = "CLEAR", .kind = LS_OPT_ACTION, .mark = LS_OPT_ERASES, .act = o_clear, .show = o_show_clear },
};
/* The rows follow METERS' own radio, so .radio is set before each use. */
static bool region_key(const ls_opt_t *o) { return ls_tui_is_square() && o->get == o_get_region; }
static ls_opt_ctx_t CTX = { .page_has = region_key, .name = "METERS", .job = -1, .radio = LS_RSEL_NONE, LS_OPT_ROWS(OPTS) };

static void set_ctx(void)
{
    CTX.opt = s_eu ? OPTS_EU : OPTS;
    CTX.n = (int)(s_eu ? sizeof(OPTS_EU) / sizeof(OPTS_EU[0]) : sizeof(OPTS) / sizeof(OPTS[0]));
    CTX.radio = radio();
    CTX.tag = s_eu ? "EUROPE" : "US";
    words();
}

static void set_region(bool eu)
{
    if (eu == s_eu) return;
    stop();                 /* the session of the side being left */
    s_eu = eu;
    settings_set_rec("mtr_eu", eu);
    set_ctx();
    start();
}

/* ----------------------------------------------------------- the store -- */

static const lsm_meter_t *selected(void)
{
    for (int i = 0; i < s_n; i++) {
        const lsm_meter_t *m = &s_view.m[s_order[i]];
        if (m->proto == s_sel_proto && !strcmp(m->id, s_sel_id)) return m;
    }
    return s_n ? &s_view.m[s_order[0]] : NULL;
}

static void pick(const lsm_meter_t *m)
{
    if (!m) return;
    s_sel_proto = m->proto;
    snprintf(s_sel_id, sizeof(s_sel_id), "%s", m->id);
}

static void refresh(int64_t now_us)
{
    if (!ls_meters_snapshot(&s_view, &s_seq)) return;
    uint8_t all[LSM_MAX];
    const int n = lsm_order(&s_view, all);
    s_n = 0;
    int64_t newest = 0;
    for (int i = 0; i < n; i++) {
        const lsm_meter_t *m = &s_view.m[all[i]];
        if (m->last_s > newest) newest = m->last_s;
        if (!s_show || m->pinned) s_order[s_n++] = all[i];
    }
    if (newest > s_last_heard) {
        if (s_last_heard) s_lamp_until = now_us + LAMP_US;
        s_last_heard = newest;
    }
}

/* Each protocol keeps its hue everywhere it appears. */
static uint8_t proto_hue(uint8_t proto)
{
    return proto == LR433_P_ERT_SCMPLUS ? TUI_CYAN : proto == LR433_P_ERT_IDM ? TUI_MAGENTA : TUI_GREEN;
}

static void fmt_rate(char *out, size_t n, double r)
{
    if (isnan(r)) snprintf(out, n, "--");
    else if (r >= 10000) snprintf(out, n, "+%.0fk", r / 1000);
    else if (r >= 100) snprintf(out, n, "+%.0f", r);
    else snprintf(out, n, "+%.1f", r);
}

static void fmt_ago(char *out, size_t n, int64_t s)
{
    if (s < 0) snprintf(out, n, "--");
    else if (s < 60) snprintf(out, n, "%llds", (long long)s);
    else if (s < 3600) snprintf(out, n, "%lldm", (long long)(s / 60));
    else if (s < 86400) snprintf(out, n, "%lldh", (long long)(s / 3600));
    else snprintf(out, n, "%lldd", (long long)(s / 86400));
}

static const char *title_of(const lsm_meter_t *m) { return m->name[0] ? m->name : "METER"; }

/* --------------------------------------------------------------- parts -- */

static void str(tui_surface *sf, tui_rect clip, int x, int y, int w, const char *s, uint8_t at)
{
    if (w > 0) tui_put_str(sf, tui_rect_intersect(clip, tui_rect_make(x, y, w, 1)), x, y, s, at);
}

static void panel(tui_surface *sf, tui_rect r, const char *chip, uint8_t chip_hue, const char *note, uint8_t note_at)
{
    if (r.w < 8 || r.h < 2) return;
    if (ls_tui_compact()) {
        /* A desk window: an etched group box, the chip is its caption. */
        ls_dui_group(sf, r, NULL);
        if (chip) str(sf, r, r.x + 1, r.y, r.w - 4, chip, ls_ink(LS_INK_TEXT, VALUE));
    } else {
    tui_box(sf, r, NULL, CHROME);
    if (chip) str(sf, r, r.x + 2, r.y, r.w - 4, chip, TUI_ATTR(TUI_BLACK, chip_hue));
    }
    if (note && *note) {
        char t[64];
        snprintf(t, sizeof(t), " %s ", note);
        const int n = (int)strlen(t), room = r.w - 4 - (chip ? (int)strlen(chip) + 2 : 0);
        if (n <= room) str(sf, r, r.x + r.w - 2 - n, r.y, n, t, note_at);
    }
}

/* The mechanical counter: [0|5|6|2|4|5|6], the last wheel lit. */
static int counter(tui_surface *sf, tui_rect clip, int x, int y, int64_t v, int digits, bool fresh)
{
    char d[24];
    if (v < 0) memset(d, '-', (size_t)digits), d[digits] = 0;
    else snprintf(d, sizeof(d), "%0*lld", digits, (long long)v);
    const int n = (int)strlen(d);
    tui_put_char(sf, clip, x, y, '[', CHROME);
    for (int i = 0; i < n; i++) {
        tui_put_char(sf, clip, x + 1 + 2 * i, y, d[i], i == n - 1 ? (fresh ? WHEEL : INK(TUI_YELLOW)) : VALUE);
        tui_put_char(sf, clip, x + 2 + 2 * i, y, i == n - 1 ? ']' : '|', CHROME);
    }
    return 2 * n + 1;
}

/* Use per bucket as braille bars, `rows` tall, two buckets a cell. */
static void usage_bars(tui_surface *sf, tui_rect clip, int x, int y, int w, int rows, const lsm_meter_t *m, uint8_t hue,
                       int64_t *span)
{
    int buckets = w * 2;
    if (buckets > (int)(sizeof(s_use) / sizeof(s_use[0]))) buckets = (int)(sizeof(s_use) / sizeof(s_use[0]));
    *span = lsm_usage(m, buckets, s_use);
    float top = 0;
    for (int b = 0; b < buckets; b++) if (s_use[b] > top) top = s_use[b];
    const int levels = rows * 4;
    for (int c = 0; c < w; c++) {
        for (int r = 0; r < rows; r++) {
            unsigned bits = 0;
            for (int half = 0; half < 2; half++) {
                const int b = c * 2 + half;
                if (b >= buckets || !*span) continue;
                int lv = top > 0 ? (int)ceilf(s_use[b] / top * (float)levels) : 0;
                if (s_use[b] <= 0) lv = 0;
                const int here = lv - (rows - 1 - r) * 4;
                if (here > 0) bits |= ls_braille_column((unsigned)(here > 4 ? 4 : here), half);
            }
            /* An empty stretch keeps a faint floor so the time axis reads. */
            if (!bits && r == rows - 1 && *span) bits = ls_braille_dot(0, 0) | ls_braille_dot(0, 1);
            ls_braille_put(sf, clip, x + c, y + r, bits ? (int16_t)(0x2800 | bits) : ' ',
                           bits == (ls_braille_dot(0, 0) | ls_braille_dot(0, 1)) && r == rows - 1 ? GHOST : INK(hue | TUI_BRIGHT));
        }
    }
}

/* The empty register: a meter face with its four dials, still. */
static void face(tui_surface *sf, tui_rect a, const char *line1, const char *line2)
{
    static const char *const ART[] = {
        " .----------------------. ",
        " |  .-.  .-.  .-.  .-.  | ",
        " | ( | )( / )( - )( \\ ) | ",
        " |  '-'  '-'  '-'  '-'  | ",
        " |   [0|0|0|0|0|0|0]    | ",
        " '-----------+----------' ",
        "             |            ",
    };
    const int h = (int)(sizeof(ART) / sizeof(ART[0])), w = (int)strlen(ART[0]);
    int y = a.y + (a.h - h - 4) / 2;
    if (y < a.y) y = a.y;
    const int x = a.x + (a.w - w) / 2;
    for (int i = 0; i < h; i++) {
        str(sf, a, x, y + i, w, ART[i], i == 4 ? INK(TUI_YELLOW) : i >= 1 && i <= 3 ? INK(TUI_GREEN) : CHROME);
    }
    y += h + 1;
    int n = (int)strlen(line1);
    const bool k = held() && !strcmp(line1, s_why) && ls_radios_open;
    str(sf, a, a.x + (a.w - n) / 2, y, n, line1, k ? RKEY : VALUE);
    if (k) s_rkey[1] = tui_rect_make(a.x + (a.w - n) / 2, y, n, 1);
    n = (int)strlen(line2);
    str(sf, a, a.x + (a.w - n) / 2, y + 1, n, line2, NOTE);
}

/* The header: what listens where, and the lamp. */
static void header(tui_surface *sf, tui_rect r, int64_t now_us)
{
    char where[48] = "", state[64];
    uint32_t readings = 0;
    for (int i = 0; i < LSM_MAX; i++) if (s_view.m[i].used) readings += s_view.m[i].heard;
    if (s_src == SRC_SDR) {
        rec_ism_listen_t st;
        rec_ism_listen_status(&st);
        snprintf(where, sizeof(where), "%.3f MHz %s%s", st.hz / 1e6, ls_rsel_name(radio()),
                 st.plan_n > 1 ? " SCAN" : "");
        LS_SNPRINTF(t_scr_meters_lu_bursts_lu_decoded, state, sizeof(state), "%lu bursts  %lu decoded", (unsigned long)st.bursts, (unsigned long)st.decoded);
    } else if (s_src == SRC_LR && s_eu) {
        const exp_wmbus_live_t *v = meu_live();
        snprintf(where, sizeof(where), "%.3f MHz %s WM-BUS %s", lsw_profile_hz(v->profile) / 1e6,
                 ls_rsel_name(LS_RSEL_LORA), lsw_profile_name(v->profile));
        if (!hears()) ls_exp_state_line(session(), state, sizeof(state));
        else if (v->bytes) snprintf(state, sizeof(state), "%u-byte frames  %lu rejected", v->bytes, (unsigned long)v->rejected);
        else snprintf(state, sizeof(state), "%s", meu_state());
    } else if (s_src == SRC_LR) {
        snprintf(where, sizeof(where), "910-920 MHz %s ERT", ls_rsel_name(LS_RSEL_LORA));
        ls_exp_state_line(session(), state, sizeof(state));
    } else {
        snprintf(where, sizeof(where), "%s", ls_rsel_name(radio()));
        snprintf(state, sizeof(state), "%s", s_why[0] ? s_why : "paused");
    }
    /* On the desk the frequency is a VFD (below); the caption names the radio. */
    const char *mhz_end = strstr(where, "MHz ");
    const bool vfd = ls_tui_compact() && mhz_end && r.h >= 4 && r.w >= 70;
    panel(sf, r, s_eu ? " EUROPE " : " READINGS ", TUI_YELLOW | TUI_BRIGHT, vfd ? mhz_end + 4 : where, NOTE);
    if (r.h < 3) return;
    const bool on = hears();
    const bool lit = now_us < s_lamp_until;
    str(sf, r, r.x + 2, r.y + 1, 3, lit ? "(*)" : on ? "(o)" : "( )",
        lit ? WHEEL : on ? INK(TUI_GREEN) : GHOST);
    char line[96];
    LS_SNPRINTF(t_scr_meters_s_d_meter_s, line, sizeof(line), "%s  %d meter%s  %lu reading%s", on ? "LISTENING" : "STOPPED", s_n,
             s_n == 1 ? "" : "s", (unsigned long)readings, readings == 1 ? "" : "s");
    if (s_eu) snprintf(line, sizeof(line), "%s  %d meter%s  %lu valid", on ? "LISTENING" : "STOPPED", meu_live()->count,
                       meu_live()->count == 1 ? "" : "s", (unsigned long)meu_live()->good);
    str(sf, r, r.x + 6, r.y + 1, r.w - 8, line, on ? VALUE : NOTE);
    if (r.h >= 4) {
        const bool k = !on && held() && ls_radios_open;
        str(sf, r, r.x + 6, r.y + 2, r.w - 8, state, k ? RKEY : NOTE);
        if (k) s_rkey[0] = tui_rect_make(r.x + 6, r.y + 2, (int)strlen(state), 1);
    }
    if (vfd) {
        /* A desk window: where it listens is a readout, not a caption note. */
        char mhz[16];
        snprintf(mhz, sizeof(mhz), "%.12s", where);
        char *sp = strchr(mhz, ' ');
        if (sp) snprintf(sp, sizeof(mhz) - (size_t)(sp - mhz), " MHz");
        ls_dui_vfd(sf, tui_rect_make(r.x + r.w - 16, r.y + 1, 14, 2), mhz, LS_DUI_VFD_CYAN | LS_DUI_VFD_SMALL);
    }
}

/* The selected meter at size: register, facts, use. */
static void detail(tui_surface *sf, tui_rect r, const lsm_meter_t *m, int64_t now_s, int64_t now_us)
{
    const uint8_t hue = proto_hue(m->proto);
    char t[64];
    snprintf(t, sizeof(t), " %s%s ", m->pinned ? "* " : "", title_of(m));
    panel(sf, r, t, hue | TUI_BRIGHT, lr433_proto_label(m->proto), INK(hue));
    tui_rect in = tui_rect_make(r.x + 1, r.y + 1, r.w - 2, r.h - 2);
    int y = in.y;
    /* The register behind its window, the last wheel lit for a fresh
       reading: the one big value on the screen. */
    char d[24];
    if (m->value < 0) snprintf(d, sizeof(d), "-------");
    else snprintf(d, sizeof(d), "%07lld", (long long)m->value);
    const int len = (int)strlen(d), gw = len * 4 - 1;
    const bool fresh = now_us < s_lamp_until && m->last_s == s_last_heard;
    if (ls_tui_compact() && in.w >= 40 && in.h >= 14) {
        /* A desk window: the register is a VFD, its figures lit amber. */
        ls_dui_vfd(sf, tui_rect_make(in.x + (in.w - 40) / 2, y, 40, 7), d, LS_DUI_VFD_AMBER);
        y += 8;
    } else if (gw + 4 <= in.w && in.h >= 14) {
        const int gx = in.x + (in.w - gw) / 2, fx = gx - 2, fw = gw + 4;
        tui_put_char(sf, in, fx, y, '.', CHROME);
        tui_hline(sf, in, fx + 1, y, fw - 2, '-', CHROME);
        tui_put_char(sf, in, fx + fw - 1, y, '.', CHROME);
        for (int k = 1; k <= 6; k++) {
            tui_put_char(sf, in, fx, y + k, '|', CHROME);
            tui_put_char(sf, in, fx + fw - 1, y + k, '|', CHROME);
        }
        tui_put_char(sf, in, fx, y + 7, '\'', CHROME);
        tui_hline(sf, in, fx + 1, y + 7, fw - 2, '-', CHROME);
        tui_put_char(sf, in, fx + fw - 1, y + 7, '\'', CHROME);
        for (int i = 0; i < len; i++) {
            const uint8_t at = i == len - 1 ? (fresh ? WHEEL : INK(TUI_YELLOW)) : VALUE;
            if (ls_glyph_has(d[i])) ls_glyph_draw(sf, tui_rect_make(gx + i * 4 - 1, y + 1, 5, 6), d[i], at);
            else tui_put_char(sf, in, gx + i * 4 + 1, y + 4, d[i], at);
        }
        y += 9;
    } else {
        counter(sf, in, in.x + 1, y++, m->value, 7, fresh);
    }
    /* Facts on one line, the rate leading. */
    char rate[16], day[16], ago[12];
    const double rph = lsm_rate_per_hour(m);
    fmt_rate(rate, sizeof(rate), rph);
    fmt_rate(day, sizeof(day), isnan(rph) ? NAN : rph * 24);
    fmt_ago(ago, sizeof(ago), m->last_s ? now_s - m->last_s : -1);
    int x = in.x + 1;
    str(sf, in, x, y, 6, rate, INK(hue | TUI_BRIGHT)); x += (int)strlen(rate) + 1;
    str(sf, in, x, y, 3, "/h", NOTE); x += 4;
    str(sf, in, x, y, 8, day, VALUE); x += (int)strlen(day) + 1;
    str(sf, in, x, y, 5, "/day", NOTE); x += 6;
    snprintf(t, sizeof(t), "ID %s", m->id);
    str(sf, in, x, y, in.x + in.w - x, t, VALUE);
    y++;
    if (y < in.y + in.h) {
        snprintf(t, sizeof(t), "heard %lu  last %s", (unsigned long)m->heard, ago);
        if (m->hz) {
            const size_t k = strlen(t);
            snprintf(t + k, sizeof(t) - k, "  %.3f MHz", m->hz / 1e6);
        }
        str(sf, in, in.x + 1, y++, in.w - 2, t, NOTE);
    }
    /* Use over the history: a scale line, the bars, the time axis. */
    const bool desk = ls_tui_compact();
    int rows = in.y + in.h - y - 3 - (desk ? 2 : 0);
    if (rows > 8) rows = 8;
    if (rows >= 2) {
        y++;
        int64_t span = 0;
        tui_rect bars = tui_rect_make(in.x + 1, y + 1, in.w - 2, rows);
        if (desk) bars = ls_dui_glass(sf, tui_rect_make(in.x, y + 1, in.w, rows + 2));
        usage_bars(sf, in, bars.x, bars.y, bars.w, rows, m, hue, &span);
        if (span) {
            float top = 0;
            const int buckets = (in.w - 2) * 2 < 256 ? (in.w - 2) * 2 : 256;
            for (int b = 0; b < buckets; b++) if (s_use[b] > top) top = s_use[b];
            char per[16];
            fmt_ago(per, sizeof(per), span);
            snprintf(t, sizeof(t), "USE per %s", per);
            str(sf, in, in.x + 1, y, 16, t, INK(hue));
            snprintf(t, sizeof(t), "peak %.0f", (double)top);
            str(sf, in, in.x + in.w - 1 - (int)strlen(t), y, (int)strlen(t), t, NOTE);
            y += rows + 1 + (desk ? 2 : 0);
            char left[16];
            fmt_ago(left, sizeof(left), span * (int64_t)buckets);
            snprintf(t, sizeof(t), "%s ago", left);
            str(sf, in, in.x + 1, y, 12, t, NOTE);
            str(sf, in, in.x + in.w - 4, y, 3, "now", NOTE);
            for (int k = in.x + 2 + (int)strlen(t); k < in.x + in.w - 5; k++) tui_put_char(sf, in, k, y, '-', GHOST);
        } else {
            str(sf, in, in.x + 1, y, in.w - 2, LS_TEXT(t_scr_meters_use_shows_after_two, "USE shows after two readings a minute apart"), NOTE);
        }
    }
}
/* The list: two rows a meter. Remembers which slot each row is. */
static tui_rect s_list;
static int8_t s_row_slot[160];
static ls_slide_pick_t s_sq_drag;
static int s_sq_top;

/* The rows under a finger; the meter chosen now, kept in sight when it was
   chosen some other way. */
static const lsm_meter_t *carry(const lsm_meter_t *sel, int fit)
{
    int at = 0;
    while (at < s_n - 1 && &s_view.m[s_order[at]] != sel) at++;
    if (s_n && ls_slide_view(&s_sq_drag, s_list, 2, &s_sq_top, s_n, fit, &at)) {
        pick(&s_view.m[s_order[at]]);
        sel = selected();
    }
    return sel;
}

static void list(tui_surface *sf, tui_rect r, const lsm_meter_t *sel, int64_t now_s, int64_t now_us)
{
    s_list = r;
    memset(s_row_slot, -1, sizeof(s_row_slot));
    const bool desk = ls_tui_compact();
    if (desk) ls_dui_well(sf, r, s_show ? " Heard (pinned) " : " Heard ");
    else panel(sf, r, " HEARD ", TUI_CYAN, s_show ? "pinned" : NULL, NOTE);
    tui_rect in = tui_rect_make(r.x + 1, r.y + 1, r.w - 2, r.h - 2);
    const int per = 2, fit = in.h / per;
    s_list = tui_rect_make(in.x, in.y, in.w, fit * per);
    sel = carry(sel, fit);
    s_list = r;
    const int first = s_sq_top;
    for (int k = 0; k < fit && first + k < s_n; k++) {
        const lsm_meter_t *m = &s_view.m[s_order[first + k]];
        const int y = in.y + k * per;
        const uint8_t hue = proto_hue(m->proto);
        const bool fresh = now_us < s_lamp_until && m->last_s == s_last_heard;
        /* On the desk the selected meter's first row is a selection bar,
           its words in the bar's colours. */
#if LS_TUI_HAS_COMPACT
        const uint8_t band = m == sel && desk ? ls_dui_line(sf, tui_rect_make(in.x, y, in.w, 1), true, true) : 0;
#else
        const uint8_t band = 0;     /* no desk in this build */
#endif
        if (m == sel && !desk) ls_fill_dither(sf, tui_rect_make(in.x, y, in.w, per), LS_DITHER_LIGHT, hue);
        for (int j = 0; j < per; j++) if (y - r.y + j < (int)sizeof(s_row_slot)) s_row_slot[y - r.y + j] = (int8_t)s_order[first + k];
        /* row one: marker, name, protocol, ID, age */
        tui_put_char(sf, in, in.x, y, m == sel ? '>' : ' ', band ? band : INK(hue | TUI_BRIGHT));
        tui_put_char(sf, in, in.x + 1, y, m->pinned ? '*' : ' ', band ? band : WHEEL);
        str(sf, in, in.x + 3, y, 12, title_of(m), band ? band : m->name[0] ? VALUE : NOTE);
        str(sf, in, in.x + 16, y, 9, lr433_proto_label(m->proto), band ? band : INK(hue | (fresh ? TUI_BRIGHT : 0)));
        str(sf, in, in.x + 26, y, in.w - 32, m->id, band ? band : VALUE);
        char ago[12];
        fmt_ago(ago, sizeof(ago), m->last_s ? now_s - m->last_s : -1);
        str(sf, in, in.x + in.w - 5, y, 5, ago, band ? band : fresh ? WHEEL : NOTE);
        /* row two: the counter, a short use strip, the rate */
        const int cw = counter(sf, in, in.x + 3, y + 1, m->value, m->value > 9999999 ? 10 : 7, fresh);
        char rate[16];
        fmt_rate(rate, sizeof(rate), lsm_rate_per_hour(m));
        const int rw = (int)strlen(rate) + 2;
        const int sx = in.x + 4 + cw, sw = in.w - (sx - in.x) - rw - 2;
        if (sw >= 4) {
            int64_t span;
            usage_bars(sf, in, sx, y + 1, sw > 16 ? 16 : sw, 1, m, hue, &span);
        }
        str(sf, in, in.x + in.w - rw, y + 1, rw, rate, INK(hue));
        str(sf, in, in.x + in.w - 2, y + 1, 2, "/h", NOTE);
    }
    if (!s_n) str(sf, in, in.x + 1, in.y, in.w - 2, s_show ? "No pinned meters" : "None yet", NOTE);
}

/* ---------------------------------------------------------- the street --
   A house a meter heard, drawn oblique: gable end, long wall, the meter on
   the wall in its protocol's hue. The meter lights when its reading lands.
   With none heard yet the street's houses keep their meters dark. 5 rows,
   10 across. */
static void house(tui_surface *sf, tui_rect c, int x, int y, uint8_t meter_at, char meter, bool lit)
{
    const uint8_t roof = INK(TUI_RED), wall = INK(TUI_CYAN), win = INK(TUI_YELLOW);
    tui_hline(sf, c, x + 3, y, 5, '_', roof);
    tui_put_char(sf, c, x + 2, y + 1, '/', roof);
    tui_put_char(sf, c, x + 3, y + 1, '\\', roof);
    tui_put_char(sf, c, x + 8, y + 1, '\\', roof);
    tui_put_char(sf, c, x + 1, y + 2, '/', roof);
    tui_put_char(sf, c, x + 4, y + 2, '\\', roof);
    tui_hline(sf, c, x + 5, y + 2, 4, '_', roof);
    tui_put_char(sf, c, x + 9, y + 2, '\\', roof);
    for (int r = 3; r <= 4; r++) {
        tui_put_char(sf, c, x + 1, y + r, '|', wall);
        tui_put_char(sf, c, x + 4, y + r, '|', wall);
        tui_put_char(sf, c, x + 9, y + r, '|', wall);
    }
    str(sf, c, x + 2, y + 3, 2, "[]", win);
    tui_hline(sf, c, x + 2, y + 4, 2, '_', wall);
    tui_hline(sf, c, x + 5, y + 4, 4, '_', wall);
    tui_put_char(sf, c, x + 6, y + 3, '[', meter_at);
    tui_put_char(sf, c, x + 7, y + 3, meter, meter_at);
    tui_put_char(sf, c, x + 8, y + 3, ']', meter_at);
    if (lit) {
        str(sf, c, x + 10, y + 2, 1, ")", WHEEL);
        str(sf, c, x + 10, y + 3, 2, "))", WHEEL);
    }
}

/* The street: houses, then each one's name and rate. 7 rows. */
static void street(tui_surface *sf, tui_rect r, const lsm_meter_t *sel, int64_t now_us)
{
    const int per = 12, fit = (r.w - 2) / per;
    const int shown = s_n < fit ? s_n : fit;
    const int x0 = r.x + (r.w - shown * per) / 2;
    tui_hline(sf, r, r.x + 1, r.y + 4, r.w - 2, '_', GHOST);     /* the kerb */
    for (int k = 0; k < shown; k++) {
        const lsm_meter_t *m = &s_view.m[s_order[k]];
        const uint8_t hue = proto_hue(m->proto);
        const bool fresh = now_us < s_lamp_until && m->last_s == s_last_heard;
        const int x = x0 + k * per;
        house(sf, r, x, r.y, fresh ? WHEEL : INK(hue | TUI_BRIGHT), fresh ? '*' : 'o', fresh);
        char t[16];
        if (m->name[0]) snprintf(t, sizeof(t), "%.9s", m->name);
        else snprintf(t, sizeof(t), "..%s", m->id + (strlen(m->id) > 4 ? strlen(m->id) - 4 : 0));
        const int n = (int)strlen(t);
        str(sf, r, x + 5 - n / 2, r.y + 5, n, t, m == sel ? INK(hue | TUI_BRIGHT) : VALUE);
        if (m == sel) tui_put_char(sf, r, x + 4 - n / 2, r.y + 5, '>', INK(hue | TUI_BRIGHT));
        fmt_rate(t, sizeof(t), lsm_rate_per_hour(m));
        strncat(t, "/h", sizeof(t) - strlen(t) - 1);
        str(sf, r, x + 5 - (int)strlen(t) / 2, r.y + 6, (int)strlen(t), t, INK(hue));
    }
    if (s_n > shown) {
        char t[12];
        snprintf(t, sizeof(t), "+%d", s_n - shown);
        str(sf, r, r.x + r.w - 1 - (int)strlen(t), r.y + 3, (int)strlen(t), t, NOTE);
    }
}

/* When each meter's kept readings landed, a lane a meter, braille ticks
   on a clock that runs to now; the newest tick lights while the lamp is
   lit. Lanes + 1 rows. */
static void lanes(tui_surface *sf, tui_rect r, int rows, const lsm_meter_t *sel, int64_t now_s, int64_t now_us)
{
    const int lx = r.x + 7, w = r.x + r.w - 1 - lx;
    if (w < 12 || rows < 1) return;
    /* the window: the oldest kept point shown, to the hour, 1 to 12 hours */
    int64_t oldest = now_s;
    for (int k = 0; k < s_n && k < rows; k++) {
        const lsm_meter_t *m = &s_view.m[s_order[k]];
        if (m->count && lsm_point(m, 0)->t < oldest) oldest = lsm_point(m, 0)->t;
    }
    int hours = (int)((now_s - oldest + 3599) / 3600);
    if (hours < 1) hours = 1;
    if (hours > 12) hours = 12;
    const int64_t span = (int64_t)hours * 3600, t0 = now_s - span;
    for (int k = 0; k < s_n && k < rows; k++) {
        const lsm_meter_t *m = &s_view.m[s_order[k]];
        const uint8_t hue = proto_hue(m->proto);
        const int y = r.y + k;
        char t[8];
        if (m->name[0]) snprintf(t, sizeof(t), "%.5s", m->name);
        else snprintf(t, sizeof(t), "%.5s", m->id + (strlen(m->id) > 5 ? strlen(m->id) - 5 : 0));
        str(sf, r, r.x + 1, y, 5, t, m == sel ? INK(hue | TUI_BRIGHT) : NOTE);
        uint8_t bits[160] = {0};
        const int cells = w < 160 ? w : 160;
        int newest = -1;
        for (int i = 0; i < m->count; i++) {
            const int64_t t = lsm_point(m, i)->t;
            if (t < t0) continue;
            const int px = (int)((t - t0) * (cells * 2 - 1) / span);
            bits[px / 2] |= ls_braille_column(4, px & 1);
            if (px / 2 > newest) newest = px / 2;
        }
        const bool fresh = now_us < s_lamp_until && m->last_s == s_last_heard;
        for (int x = 0; x < cells; x++) {
            if (bits[x]) ls_braille_put(sf, r, lx + x, y, (int16_t)(0x2800 | bits[x]),
                                        x == newest && fresh ? WHEEL : INK(hue | (x == newest ? TUI_BRIGHT : 0)));
            else tui_put_char(sf, r, lx + x, y, x % 2 ? ' ' : '.', GHOST);
        }
    }
    /* the clock under them: an hour a tick */
    const int ay = r.y + (rows < s_n ? rows : s_n);
    for (int x = 0; x < w; x++) tui_put_char(sf, r, lx + x, ay, '-', GHOST);
    for (int h = 0; h <= hours; h++) tui_put_char(sf, r, lx + (int)((int64_t)h * (w - 1) / hours), ay, '+', NOTE);
    char t[16];
    snprintf(t, sizeof(t), "%dh ago", hours);
    str(sf, r, r.x + 1, ay, 6, t, NOTE);
    str(sf, r, r.x + r.w - 4, ay, 3, "now", NOTE);
}

/* ------------------------------------------------------------ the idle --
   Nothing heard yet: the band and where in it this radio listens, the
   street with its meters still dark, the meter face, and how long it has
   listened on a clock with a tick every 30 s (the slowest meters take a
   few minutes). */
static void band(tui_surface *sf, tui_rect a, int y)
{
    const int x0 = a.x + 2, w = a.w - 4;
    const double lo = 902.0, hi = 928.0;
    str(sf, a, x0, y, 8, "902", NOTE);
    str(sf, a, x0 + w / 2 - 1, y, 3, "915", NOTE);
    str(sf, a, x0 + w - 7, y, 7, "928 MHz", NOTE);
    for (int k = 0; k < w; k++) {
        const int mhz0 = (int)(lo + (hi - lo) * k / w), mhz1 = (int)(lo + (hi - lo) * (k + 1) / w);
        tui_put_char(sf, a, x0 + k, y + 1, mhz1 != mhz0 ? (mhz1 % 5 == 0 ? '+' : ':') : '-', mhz1 != mhz0 && mhz1 % 5 == 0 ? NOTE : GHOST);
    }
    double f0 = 0, f1 = 0;
    char t[48] = "";
    if (s_src == SRC_SDR) {
        rec_ism_listen_t st;
        rec_ism_listen_status(&st);
        if (st.plan_n > 1)
            for (int i = 0; i < N_CENTRES; i++) {
                const int x = x0 + (int)((CENTRES[i] / 1e6 - lo) / (hi - lo) * w);
                tui_put_char(sf, a, x, y + 2, '^', INK(TUI_CYAN));
            }
        f0 = st.hz / 1e6 - 0.125;
        f1 = st.hz / 1e6 + 0.125;
        snprintf(t, sizeof(t), "%s hears %.3f-%.3f%s", ls_rsel_name(radio()), f0, f1, st.plan_n > 1 ? ", hopping" : "");
    } else if (s_src == SRC_LR && hears()) {
        f0 = 910;           /* exp_lr433.c: 101 channels, 125 kHz of I/Q for 70 ms each */
        f1 = 920;
        snprintf(t, sizeof(t), "%s hops %.0f-%.0f", ls_rsel_name(LS_RSEL_LORA), f0, f1);
    }
    if (f1 > f0) {
        int a0 = x0 + (int)((f0 - lo) / (hi - lo) * w), a1 = x0 + (int)((f1 - lo) / (hi - lo) * w);
        if (a1 < a0) a1 = a0;
        for (int x = a0; x <= a1; x++) tui_put_char(sf, a, x, y + 1, '=', INK(TUI_GREEN | TUI_BRIGHT));
        tui_put_char(sf, a, (a0 + a1) / 2, y + 2, '^', INK(TUI_GREEN | TUI_BRIGHT));
    } else snprintf(t, sizeof(t), "not listening");
    const int n = (int)strlen(t);
    str(sf, a, a.x + (a.w - n) / 2, y + 3, n, t, f1 > f0 ? INK(TUI_GREEN) : NOTE);
}

static void listen_clock(tui_surface *sf, tui_rect a, int y, int64_t now_us)
{
    const int x0 = a.x + 2, w = a.w - 4;
    const int64_t s = s_since_us && hears() ? (now_us - s_since_us) / 1000000 : -1;
    const int scale = s < 300 ? 300 : s < 900 ? 900 : 3600;     /* 5, 15, 60 minutes */
    char t[48];
    if (s >= 0) snprintf(t, sizeof(t), "listening %lldm %02llds", (long long)(s / 60), (long long)(s % 60));
    else snprintf(t, sizeof(t), "not listening");
    str(sf, a, x0, y, w, t, s >= 0 ? VALUE : NOTE);
    snprintf(t, sizeof(t), "a tick every %s", scale == 300 ? "30 s" : scale == 900 ? "minute" : "5 min");
    str(sf, a, x0 + w - (int)strlen(t), y, (int)strlen(t), t, NOTE);
    const int tick = scale == 300 ? 30 : scale == 900 ? 60 : 300;
    const int fill = s < 0 ? -1 : (int)(s * w / scale);
    for (int k = 0; k < w; k++) {
        const int sec0 = k * scale / w, sec1 = (k + 1) * scale / w;
        const bool mark = sec1 / tick != sec0 / tick;
        char ch = mark ? ':' : '.';
        uint8_t at = GHOST;
        if (k < fill) { ch = mark ? '|' : '='; at = INK(TUI_GREEN | (mark ? TUI_BRIGHT : 0)); }
        else if (k == fill) { ch = '>'; at = INK(TUI_GREEN | TUI_BRIGHT); }
        tui_put_char(sf, a, x0 + k, y + 1, ch, at);
    }
    str(sf, a, x0, y + 2, 2, "0", NOTE);
    snprintf(t, sizeof(t), "%dm", scale / 120);
    str(sf, a, x0 + w / 2 - 1, y + 2, 4, t, NOTE);
    snprintf(t, sizeof(t), "%dm", scale / 60);
    str(sf, a, x0 + w - (int)strlen(t), y + 2, (int)strlen(t), t, NOTE);
}

/* ------------------------------------------------------------- square --
   480x480 and a finger: the picked meter's register and its use, the meters
   heard under it, the keys along the bottom. Sideways is the next meter. */
static square_bar_t s_sq_bar;
static char s_sq_use[96];        /* what the use chart spans, on the line under it */

static bool on_air(void) { return hears(); }

/* What the radio METERS is set to would say if it were here: "RTL-SDR", or
   NULL while it is. Nothing on the page may look live without it. */
static bool s_sq_gone;

/* How loud the channel is, a dot every 100 ms with the newest at the right,
   and a mark over it wherever a burst came in. */
#define SQ_LV 164
EXT_RAM_BSS_ATTR static uint8_t s_sq_lv[SQ_LV];     /* dB over one count of the ADC; the top bit is a burst */
static int s_sq_ln;
static void sq_level(tui_surface *sf, tui_rect r, int64_t now_us)
{
    static int64_t next;
    static uint32_t bursts;
    rec_ism_listen_t st;
    rec_ism_listen_status(&st);
    if (now_us >= next || next - now_us > 1000000) {
        rec_hub_status_t h;
        rec_get_hub_status(&h);
        next = now_us + 100000;
        const int db = h.mag_now > 1 ? (int)lroundf(20 * log10f((float)h.mag_now)) : 0;
        if (s_sq_ln == SQ_LV) memmove(s_sq_lv, s_sq_lv + 1, SQ_LV - 1); else s_sq_ln++;
        s_sq_lv[s_sq_ln - 1] = (uint8_t)((db > 63 ? 63 : db) | (s_sq_ln > 1 && st.bursts > bursts ? 0x80 : 0));
        bursts = st.bursts;
    }
    const tui_rect g = tui_rect_make(r.x, r.y + 1, r.w, r.h - 1);
    int lo = 63, hi = 0;
    for (int i = 0; i < s_sq_ln; i++) { const int v = s_sq_lv[i] & 63; if (v < lo) lo = v; if (v > hi) hi = v; }
    if (hi - lo < 24) hi = lo + 24;
    const int n = s_sq_ln < g.w * 2 ? s_sq_ln : g.w * 2;
    for (int k = 0, last = -1; k < n; k++) {
        const uint8_t v = s_sq_lv[s_sq_ln - n + k];
        const int dx = g.w * 2 - n + k, y = (int)((1 - ((v & 63) - lo) / (float)(hi - lo)) * (g.h * 4 - 1) + .5f);
        const uint8_t at = v & 0x80 ? WHEEL : INK((v & 63) - lo > 9 ? TUI_YELLOW | TUI_BRIGHT : TUI_GREEN | TUI_BRIGHT);
        sq_stem(sf, g, dx, last < 0 ? y : last, y, at);
        if (v & 0x80) tui_put_char(sf, r, r.x + dx / 2, r.y, 'v', WHEEL);
        last = y;
    }
}

#define SQ_REGION { "REGION", s_eu ? "Europe" : "US", TUI_CYAN, 2, 'e', false }
static void sq_keys(tui_surface *sf, tui_rect r, const lsm_meter_t *sel)
{
    if (s_sq_gone) {
        char t[32];
        snprintf(t, sizeof(t), "no %s here", ls_rsel_name(radio()));
        const square_btn_t b[] = { { "PICK RADIO", t, TUI_YELLOW, 1, 'r', true }, SQ_REGION };
        square_grid(sf, r, b, 2, &s_sq_bar);
        return;
    }
    const bool on = on_air(), stuck = !on && s_why[0];
    if (stuck && held() && ls_radios_open) {
        char t[32];
        snprintf(t, sizeof(t), "stop %s", s_holder);
        const square_btn_t b[] = { { "RADIOS", t, TUI_YELLOW, 3, 'x', true },
                                   { "RADIO", ls_rsel_name(radio()), TUI_CYAN, 2, 'r', false } };
        square_grid(sf, r, b, 2, &s_sq_bar);
        return;
    }
    if (s_eu) {
        char size[8] = "auto";
        if (meu_live()->bytes) snprintf(size, sizeof(size), "%u B", meu_live()->bytes);
        const square_btn_t b[] = {
            { "LISTEN", on ? "on" : "off", on ? TUI_GREEN : TUI_WHITE, 4, 'l', on },
            { "RADIO", ls_rsel_name(radio()), TUI_CYAN, 3, 'r', false },
            { "MODE", lsw_profile_name(meu_live()->profile), TUI_YELLOW, 3, 'm', false },
            { "SIZE", size, TUI_MAGENTA, 3, 's', false },
            SQ_REGION,
        };
        square_grid(sf, r, b, 5, &s_sq_bar);
        return;
    }
    const square_btn_t b[] = {
        { "LISTEN", on ? "on" : "off", on ? TUI_GREEN : TUI_WHITE, 4, 'l', on },
        { "RADIO", ls_rsel_name(radio()), stuck ? TUI_YELLOW : TUI_CYAN, 3, 'r', stuck },
        { sel && sel->pinned ? "UNPIN" : "PIN", !sel ? "none" : sel->pinned ? "pinned" : "to top", sel ? TUI_YELLOW : TUI_BLACK, 3, sel ? 'p' : 0, sel && sel->pinned },
        { "NAME", !sel ? "none" : sel->name[0] ? sel->name : "none", sel ? TUI_MAGENTA : TUI_BLACK, 3, sel ? 'n' : 0, false },
        SQ_REGION,
    };
    square_grid(sf, r, b, 5, &s_sq_bar);
}

/* What listens, on the frame's line; the lamp lights as a reading lands. */
static void sq_state(tui_surface *sf, tui_rect r, int64_t now_us)
{
    char t[48];
    const bool on = on_air() && !s_sq_gone;
    if (s_sq_gone) snprintf(t, sizeof(t), "NO %s", radio() == LS_RSEL_LORA ? "LORA RADIO" : ls_rsel_name(radio()));
    else if (s_src == SRC_SDR) {
        rec_ism_listen_t st;
        rec_ism_listen_status(&st);
        snprintf(t, sizeof(t), "%s %.3f MHz", now_us < s_lamp_until ? "(*)" : "(o)", st.hz / 1e6);
    } else if (on && s_eu) snprintf(t, sizeof(t), "%s %.3f MHz", now_us < s_lamp_until ? "(*)" : "(o)", lsw_profile_hz(meu_live()->profile) / 1e6);
    else if (on) snprintf(t, sizeof(t), "%s 910-920 MHz", now_us < s_lamp_until ? "(*)" : "(o)");
    else snprintf(t, sizeof(t), s_why[0] || s_src == SRC_LR ? "CANNOT LISTEN" : "NOT LISTENING");
    square_edge(sf, r, r.y, true, t, s_sq_gone ? INK(TUI_RED | TUI_BRIGHT) : now_us < s_lamp_until ? WHEEL : on ? INK(TUI_GREEN | TUI_BRIGHT) : INK(TUI_YELLOW | TUI_BRIGHT));
}

static void sq_meter(tui_surface *sf, tui_rect r, const lsm_meter_t *m, int64_t now_s, int64_t now_us)
{
    char t[64], a[16], b[16];
    const uint8_t hue = proto_hue(m->proto);
    const bool fresh = now_us < s_lamp_until && m->last_s == s_last_heard;
    ls_rframe(sf, r, r, '-', INK(hue));
    snprintf(t, sizeof(t), "%s%s", m->pinned ? "* " : "", m->name[0] ? m->name : m->id);
    square_edge(sf, r, r.y, false, t, INK(hue | TUI_BRIGHT));
    sq_state(sf, r, now_us);
    if (m->value < 0) snprintf(t, sizeof(t), "-------");
    else snprintf(t, sizeof(t), "%07lld", (long long)m->value);
    const int len = (int)strlen(t), w = len > 7 ? 3 : 5, x = r.x + (r.w - len * (w + 1) + 1) / 2;
    char last[2] = { t[len - 1], 0 };
    t[len - 1] = 0;
    const int at = square_figures(sf, r, x, r.y + 1, w, 5, t, s_sq_gone ? LS_ATTR_DIM : VALUE);
    square_figures(sf, r, x + at, r.y + 1, w, 5, last, s_sq_gone ? LS_ATTR_DIM : fresh ? WHEEL : INK(TUI_YELLOW));
    const double rph = lsm_rate_per_hour(m);
    fmt_rate(a, sizeof(a), rph);
    fmt_rate(b, sizeof(b), isnan(rph) ? NAN : rph * 24);
    snprintf(t, sizeof(t), "%s an hour", a);
    str(sf, r, r.x + 2, r.y + 6, 18, t, INK(hue | TUI_BRIGHT));
    snprintf(t, sizeof(t), "%s a day", b);
    str(sf, r, r.x + 20, r.y + 6, 14, t, VALUE);
    fmt_ago(a, sizeof(a), m->last_s ? now_s - m->last_s : -1);
    snprintf(t, sizeof(t), "%s ago", a);
    str(sf, r, r.x + r.w - 2 - (int)strlen(t), r.y + 6, 9, t, fresh ? WHEEL : NOTE);
    const int bw = r.w - 4, rows = r.h - 8;
    int64_t span = 0;
    usage_bars(sf, r, r.x + 2, r.y + 7, bw, rows, m, hue, &span);
    if (span) {
        fmt_ago(a, sizeof(a), span * bw * 2);
        float top = 0;
        for (int i = 0; i < bw * 2; i++) if (s_use[i] > top) top = s_use[i];
        fmt_ago(b, sizeof(b), span);
        snprintf(s_sq_use, sizeof(s_sq_use), "last %s, most %.0f in %s", a, (double)top, b);
    } else {
        s_sq_use[0] = 0;
        snprintf(t, sizeof(t), "heard %lu time%s, %s, ID %s", (unsigned long)m->heard, m->heard == 1 ? "" : "s", lr433_proto_label(m->proto), m->id);
        str(sf, r, r.x + 2, r.y + 8, r.w - 4, t, NOTE);
    }
}

static void sq_list(tui_surface *sf, tui_rect r, const lsm_meter_t *sel, int64_t now_s, int64_t now_us)
{
    char t[48];
    const int fit = (r.h - 2) / 2;
    s_list = tui_rect_make(r.x + 1, r.y + 1, r.w - 2, fit * 2);
    memset(s_row_slot, -1, sizeof(s_row_slot));
    sel = carry(sel, fit);
    ls_rframe(sf, r, r, '-', CHROME);
    snprintf(t, sizeof(t), "%d METER%s%s", s_n, s_n == 1 ? "" : "S", s_show ? " PINNED" : "");
    square_edge(sf, r, r.y, false, t, CHROME);
    if (s_n > fit) { snprintf(t, sizeof(t), "%d-%d", s_sq_top + 1, s_sq_top + fit); square_edge(sf, r, r.y + r.h - 1, true, t, NOTE); }
    if (s_sq_use[0]) square_edge(sf, r, r.y, true, s_sq_use, INK(proto_hue(sel->proto)));
    for (int k = 0; k < fit && s_sq_top + k < s_n; k++) {
        const int slot = s_order[s_sq_top + k], y = s_list.y + k * 2;
        const lsm_meter_t *m = &s_view.m[slot];
        const uint8_t hue = proto_hue(m->proto);
        const bool fresh = now_us < s_lamp_until && m->last_s == s_last_heard;
        s_row_slot[k * 2] = s_row_slot[k * 2 + 1] = (int8_t)slot;
        tui_put_char(sf, r, r.x + 1, y, m == sel ? '>' : ' ', WHEEL);
        tui_put_char(sf, r, r.x + 2, y, m->pinned ? '*' : ' ', WHEEL);
        str(sf, r, r.x + 4, y, 13, m->name[0] ? m->name : m->id, m == sel ? WHEEL : VALUE);
        str(sf, r, r.x + 18, y, 9, lr433_proto_label(m->proto), INK(hue));
        fmt_rate(t, sizeof(t), lsm_rate_per_hour(m));
        str(sf, r, r.x + 28, y, 8, t, INK(hue | TUI_BRIGHT));
        str(sf, r, r.x + 28 + (int)strlen(t), y, 2, "/h", NOTE);
        fmt_ago(t, sizeof(t), m->last_s ? now_s - m->last_s : -1);
        str(sf, r, r.x + r.w - 2 - (int)strlen(t), y, 5, t, fresh ? WHEEL : NOTE);
        const int cw = counter(sf, r, r.x + 4, y + 1, m->value, m->value > 9999999 ? 10 : 7, fresh);
        int64_t span;
        const int sx = r.x + 5 + cw;
        usage_bars(sf, r, sx, y + 1, r.x + r.w - 2 - sx, 1, m, hue, &span);
    }
}

/* Europe, everything but the header and the keys: the frame, and in it the
   meters or the channel (meters_eu.c). */
static void eu_body(tui_surface *sf, tui_rect a, int64_t now_us)
{
    const bool square = ls_tui_is_square(), on = hears() && !(square && s_sq_gone);
    const tui_rect in = tui_rect_make(a.x + 1, a.y + 1, a.w - 2, a.h - 2);
    char t[64], why[64];
    if (s_src == SRC_LR) ls_exp_state_line(session(), why, sizeof(why));
    else snprintf(why, sizeof(why), "PAUSED. LISTEN starts it");
    meu_title(t, sizeof(t), in.h);
    if (square) {
        ls_rframe(sf, a, a, '-', CHROME);
        square_edge(sf, a, a.y, false, t, INK(TUI_CYAN | TUI_BRIGHT));
        sq_state(sf, a, now_us);
        const exp_wmbus_live_t *v = meu_live();
        if (on) square_edge(sf, a, a.y + a.h - 1, false, meu_state(), v->open && !v->too_long ? NOTE : INK(TUI_YELLOW | TUI_BRIGHT));
        snprintf(t, sizeof(t), "%lu valid, %lu rejected", (unsigned long)v->good, (unsigned long)v->rejected);
        square_edge(sf, a, a.y + a.h - 1, true, t, NOTE);
    } else {
        char chip[40];
        snprintf(chip, sizeof(chip), " %.36s ", t);
        panel(sf, a, chip, TUI_CYAN, NULL, NOTE);
    }
    meu_draw(sf, in, on, why, now_us);
}

static void sq_draw(tui_surface *sf, tui_rect a, const lsm_meter_t *sel, int64_t now_s, int64_t now_us)
{
    tui_fill(sf, a, ' ', NOTE);
    s_sq_gone = ls_rsel_absent(radio()) != NULL;
    sq_keys(sf, tui_rect_make(a.x, a.y + a.h - 4, a.w, 4), sel);
    a.h -= 4;
    s_list.h = 0;
    if (s_eu) { eu_body(sf, a, now_us); return; }
    if (sel) {
        sq_meter(sf, tui_rect_make(a.x, a.y, a.w, 13), sel, now_s, now_us);
        sq_list(sf, tui_rect_make(a.x, a.y + 12, a.w, a.h - 12), sel, now_s, now_us);
        if (s_sq_gone) {                        /* what was read, in the dark: nothing here is now */
            for (int y = a.y; y < a.y + a.h; y++) for (int x = a.x; x < a.x + a.w; x++) {
                tui_cell *c = &sf->back[y * sf->w + x];
                if ((c->attr & 0x0F) > 8) c->attr &= (uint8_t)~TUI_BRIGHT;
            }
            sq_state(sf, tui_rect_make(a.x, a.y, a.w, 13), now_us);
        }
        return;
    }
    ls_rframe(sf, a, a, '-', CHROME);
    square_edge(sf, a, a.y, false, "NO METER YET", INK(TUI_CYAN | TUI_BRIGHT));
    sq_state(sf, a, now_us);
    const tui_rect in = tui_rect_make(a.x + 1, a.y + 1, a.w - 2, a.h - 2);
    char t[64];
    if (!on_air() || s_sq_gone) {
        /* the band the meters use, and the places in it METERS listens */
        for (int i = 0; i < N_CENTRES; i++) {
            const int y = in.y + 1 + i * (in.h - 2) / N_CENTRES;
            snprintf(t, sizeof(t), "%.3f MHz", CENTRES[i] / 1e6);
            str(sf, in, in.x + 1, y, 12, t, NOTE);
            tui_hline(sf, in, in.x + 14, y, in.w - 15, '-', GHOST);
            tui_put_char(sf, in, in.x + 14 + (int)((CENTRES[i] / 1e6 - 902) / 26 * (in.w - 16)), y, 'o', INK(TUI_CYAN));
        }
        square_edge(sf, a, a.y + a.h - 1, false, "902 to 928 MHz", NOTE);
        if (s_sq_gone) return;
        if (s_src == SRC_LR) ls_exp_state_line(session(), t, sizeof(t));
        else if (held()) snprintf(t, sizeof(t), "%s has it", s_holder);
        else snprintf(t, sizeof(t), "%s", s_why[0] ? s_why : "paused");
        square_edge(sf, a, a.y + a.h - 1, true, t, INK(TUI_YELLOW | TUI_BRIGHT));
        return;
    }
    if (on_air() && s_src == SRC_SDR) {
        rec_ism_listen_t st;
        rec_ism_listen_status(&st);
        snprintf(t, sizeof(t), "%lu", (unsigned long)st.bursts);
        int x = in.x + 2 + square_figures(sf, in, in.x + 2, in.y + 1, 4, 5, t, VALUE);
        str(sf, in, x, in.y + 5, 6, "bursts", NOTE);
        snprintf(t, sizeof(t), "%lu", (unsigned long)st.decoded);
        x = in.x + in.w / 2 + 6;
        x += square_figures(sf, in, x, in.y + 1, 4, 5, t, INK(TUI_CYAN | TUI_BRIGHT));
        str(sf, in, x, in.y + 5, 4, "read", NOTE);
        sq_level(sf, tui_rect_make(in.x + 1, in.y + 7, in.w - 2, in.h - 8), now_us);
        const int64_t s = s_since_us ? (now_us - s_since_us) / 1000000 : 0;
        snprintf(t, sizeof(t), "%lld:%02lld", (long long)(s / 60), (long long)(s % 60));
        square_edge(sf, a, a.y + a.h - 1, true, t, INK(TUI_GREEN | TUI_BRIGHT));
        square_edge(sf, a, a.y + a.h - 1, false, "LEVEL, 8 s", NOTE);
        return;
    }
    band(sf, in, in.y + 1);
    listen_clock(sf, in, in.y + 11, now_us);
}

/* ---------------------------------------------------------------- draw -- */

static bool key(ls_tk_t k, char c);
#if LS_TUI_HAS_COMPACT
static const char *const DESK_MENUS[] = { "Meters", "View" };
static void desk_fill(int which, ls_dui_menu_t *m)
{
    const lsm_meter_t *sel = selected();
    if (which == 0) {
        ls_dui_menu_item(m, "Listen", "L", 'l', s_src != SRC_NONE ? LS_DUI_CHECK : 0);
        ls_dui_menu_item(m, "Radio...", "R", 'r', 0);
        ls_dui_menu_rule(m);
        if (s_eu) {
            ls_dui_menu_item(m, "Next mode", "M", 'm', 0);
            ls_dui_menu_item(m, "Find frame size", "S", 's', 0);
        } else {
        ls_dui_menu_item(m, "Pin this meter", "P", 'p', (sel && sel->pinned ? LS_DUI_CHECK : 0) | (sel ? 0 : LS_DUI_OFF));
        ls_dui_menu_item(m, "Name this meter...", "N", 'n', sel ? 0 : LS_DUI_OFF);
        }
        ls_dui_menu_rule(m);
        ls_dui_menu_item(m, "Europe (WM-BUS)", "E", 'e', s_eu ? LS_DUI_CHECK : 0);
        ls_dui_menu_item(m, "Options...", "O", 'o', 0);
    } else if (s_eu) {
        ls_dui_menu_item(m, "Page up", "PgUp", LS_DF_KEY(LS_TK_PGUP), 0);
        ls_dui_menu_item(m, "Page down", "PgDn", LS_DF_KEY(LS_TK_PGDN), 0);
    } else {
        ls_dui_menu_item(m, "Previous meter", "Up", LS_DF_KEY(LS_TK_UP), s_n > 1 ? 0 : LS_DUI_OFF);
        ls_dui_menu_item(m, "Next meter", "Down", LS_DF_KEY(LS_TK_DOWN), s_n > 1 ? 0 : LS_DUI_OFF);
    }
}
static const ls_df_app_t DESK = { DESK_MENUS, 2, desk_fill, key, NULL, TUI_YELLOW };
#endif
static void draw_inner(tui_surface *sf, tui_rect a);
static void draw_content(tui_surface *sf, tui_rect area);
static void draw(tui_surface *sf, tui_rect area)
{
    if (s_sdr_pending) sdr_start();
    tui_rect body=ls_rf_aux_begin(area,s_src==SRC_SDR ? LS_RSEL_SUBGHZ_READ : -1,&gain_owner);
    draw_content(sf,body);
    ls_rf_aux_draw(sf,area);
}

static void draw_content(tui_surface *sf, tui_rect a)
{
    draw_inner(sf, a);
#if LS_TUI_HAS_COMPACT
    if (ls_dui_desk() && a.w >= 60) ls_df_end(sf);
#endif
}
static void draw_inner(tui_surface *sf, tui_rect a)
{
    const int64_t now_us = esp_timer_get_time(), now_s = ls_meters_now_s();
    refresh(now_us);
    memset(s_rkey, 0, sizeof(s_rkey));
    if (s_eu && meu_refresh(now_us)) s_lamp_until = now_us + LAMP_US;
    CTX.radio = radio();
    const lsm_meter_t *sel = s_eu ? NULL : selected();
    if (a.w < 30 || a.h < 16) { ls_panel_notice(sf, a, NULL, LS_TEXT(t_scr_meters_more_screen_space_needed, "More screen space needed"), "Use a smaller font"); return; }
    if (ls_tui_is_square()) { sq_draw(sf, a, sel, now_s, now_us); return; }

    char size[8] = "AUTO";
    if (s_eu && meu_live()->bytes) snprintf(size, sizeof(size), "%u B", meu_live()->bytes);
    ls_btn_t b[] = {
        { "RADIO", ls_rsel_name(radio()), 'r', false, false, false },
        /* PAUSED only when L paused it; a start the radio refused is LISTEN OFF. */
        { s_src || s_listen ? "LISTEN" : "PAUSED", hears() ? "ON" : "OFF", 'l', hears(), false, false },
        { sel && sel->pinned ? "UNPIN" : "PIN", "METER", 'p', sel && sel->pinned, !sel, false },
        { "NAME", sel && sel->name[0] ? sel->name : "METER", 'n', false, !sel, false },
        ls_opt_button(&CTX),
    };
    if (s_eu) {
        b[2] = (ls_btn_t){ "MODE", lsw_profile_name(meu_live()->profile), 'm', false, false, false };
        b[3] = (ls_btn_t){ "SIZE", size, 's', false, false, false };
    }
#if LS_TUI_HAS_COMPACT
    if (ls_dui_desk() && a.w >= 60) {
        /* A desk window: a menu bar and one toolbar of the same keys. */
        a = ls_df_begin(sf, a, &DESK, true);
        char t[40];
        snprintf(t, sizeof(t), "RADIO %s", ls_rsel_name(radio()));
        ls_df_tool(sf, t, 'r', false, false, TUI_CYAN);
        ls_df_tool(sf, s_src ? "LISTEN ON" : s_listen ? "LISTEN OFF" : "PAUSED", 'l', s_src != SRC_NONE, false, TUI_GREEN);
        ls_df_gap();
        if (s_eu) {
            snprintf(t, sizeof(t), "MODE %s", lsw_profile_name(meu_live()->profile));
            ls_df_tool(sf, t, 'm', false, false, TUI_YELLOW);
            ls_df_tool(sf, "FIND SIZE", 's', false, false, TUI_CYAN);
        } else {
        ls_df_tool(sf, sel && sel->pinned ? "UNPIN" : "PIN", 'p', sel && sel->pinned, !sel, TUI_YELLOW);
        ls_df_tool(sf, "NAME...", 'n', false, !sel, TUI_CYAN);
        }
        ls_df_gap();
        ls_df_tool(sf, "OPTIONS", 'o', false, false, TUI_CYAN);
        a = tui_rect_make(a.x + 1, a.y, a.w - 2, a.h);
    } else
#endif
    {
    const int bh = ls_btn_raised_height(a, 5);
    ls_btn_bar_radio(sf, tui_rect_make(a.x, a.y, a.w, bh), b, 5, -1, LS_BTN_SLOT_SCREEN,
                     LS_BTN_RADIO_RAISED, 0, NULL);
    a.y += bh;
    a.h -= bh;
    }

    const int hh = 4;
    header(sf, tui_rect_make(a.x, a.y, a.w, hh), now_us);
    a.y += hh;
    a.h -= hh;
    if (s_eu) { eu_body(sf, a, now_us); return; }
    if (!s_n) {
        char l1[64], l2[80];
        if (s_src == SRC_SDR) {
            rec_ism_listen_t st;
            rec_ism_listen_status(&st);
            LS_SNPRINTF(t_scr_meters_listening_at_3f_mhz, l1, sizeof(l1), "Listening at %.3f MHz", st.hz / 1e6);
            LS_SNPUTS(t_scr_meters_sdr_sees_0_25, l2, sizeof(l2), "SDR sees 0.25 MHz of 902-928; meters hop");
        } else if (s_src == SRC_LR && (ls_exp_running() == session() || ls_exp_busy())) {
            LS_SNPUTS(t_scr_meters_listening_at_912_600, l1, sizeof(l1), "Hopping 910-920 MHz, 14 channels a second");
            LS_SNPUTS(t_scr_meters_meters_send_every_30, l2, sizeof(l2), "Meters send every 30 s to a few minutes");
        } else if (s_src == SRC_LR) {          /* asked, and the chip said no: its reason, and the way on */
            ls_exp_state_line(session(), l1, sizeof(l1));
            LS_SNPUTS(t_scr_meters_listen_starts_it_radio, l2, sizeof(l2), "LISTEN starts it; RADIO picks SDR or LoRa");
        } else {
            snprintf(l1, sizeof(l1), "%s", s_why[0] ? s_why : "Paused");
            LS_SNPUTS(t_scr_meters_listen_starts_it_radio, l2, sizeof(l2), "LISTEN starts it; RADIO picks SDR or LoRa");
        }
        if (ls_tui_compact() || a.h < 34 || a.w < 44) { face(sf, a, l1, l2); return; }
        int y = a.y + (a.h - 31) / 2;
        band(sf, a, y);
        y += 6;
        /* the street, its meters dark until one is heard */
        const int per = 12, fit = (a.w - 2) / per, x0 = a.x + (a.w - fit * per) / 2;
        tui_hline(sf, a, a.x + 1, y + 4, a.w - 2, '_', GHOST);
        for (int k = 0; k < fit; k++) house(sf, a, x0 + k * per, y, GHOST, 'o', false);
        str(sf, a, a.x + (a.w - 22) / 2, y + 5, 22, "meters on the street", NOTE);
        y += 8;
        face(sf, tui_rect_make(a.x, y, a.w, 11), l1, l2);
        y += 11;
        listen_clock(sf, a, y, now_us);
        return;
    }
    const bool wide = a.w >= 2 * a.h + 10 && a.w >= 90;
    if (wide) {
        const int dw = a.w * 11 / 20;
        list(sf, tui_rect_make(a.x, a.y, a.w - dw - (ls_dui_desk() ? 1 : 0), a.h), sel, now_s, now_us);
        detail(sf, tui_rect_make(a.x + a.w - dw, a.y, dw, a.h), sel, now_s, now_us);
    } else {
        /* The list takes what its meters need, the register the rest. */
        const int need = 2 + 2 * (s_n < 4 ? 4 : s_n);
        int dh = a.h - need;
        if (dh > 24) dh = 24;   /* all the register panel draws */
        if (dh < 14) dh = a.h >= 24 ? 14 : a.h >= 18 ? 9 : 0;
        if (dh) detail(sf, tui_rect_make(a.x, a.y, a.w, dh), sel, now_s, now_us);
        /* What the list leaves: the street, and when each was heard. */
        int lh = a.h - dh, sh = 0;
        const int spare = lh - need, nl = s_n < 6 ? s_n : 6;
        if (!ls_tui_compact() && a.w >= 40 && spare >= 9) {
            sh = spare >= 12 + nl ? 12 + nl : 9;
            lh -= sh;
        }
        list(sf, tui_rect_make(a.x, a.y + dh, a.w, lh), sel, now_s, now_us);
        if (sh) {
            const tui_rect sr = tui_rect_make(a.x, a.y + dh + lh, a.w, sh);
            panel(sf, sr, " STREET ", TUI_RED | TUI_BRIGHT, sh > 9 ? "heard, by the hour" : NULL, NOTE);
            const tui_rect in = tui_rect_make(sr.x + 1, sr.y + 1, sr.w - 2, sr.h - 2);
            street(sf, in, sel, now_us);
            if (sh > 9) lanes(sf, tui_rect_make(in.x, in.y + 8, in.w, in.h - 8), nl, sel, now_s, now_us);
        }
    }
}

/* ------------------------------------------------------------- control -- */

static const char *const NAMES[] = { "HOUSE", "NEIGHBOUR", "GARAGE", "SHOP", "WATER", "GAS", "POWER", "(none)" };
#define N_NAMES ((int)(sizeof(NAMES) / sizeof(NAMES[0])))

static void named(int i)
{
    if (i < 0 || i >= N_NAMES) return;
    ls_meters_name(s_sel_proto, s_sel_id, i == N_NAMES - 1 ? "" : NAMES[i]);
}

static void move(int dir)
{
    if (!s_n) return;
    int at = 0;
    const lsm_meter_t *sel = selected();
    for (int i = 0; i < s_n; i++) if (&s_view.m[s_order[i]] == sel) at = i;
    pick(&s_view.m[s_order[(at + dir + s_n) % s_n]]);
}

static void radio_picked(ls_rsel_radio_t r) { s_radio = r; settings_set_rec("mtr_src", r); start(); }
static void eu_radio_picked(ls_rsel_radio_t r) { (void)r; start(); }

static bool eu_key(ls_tk_t k, char c)
{
    switch (k) {
    case LS_TK_UP: meu_scroll(-1); return true;
    case LS_TK_DOWN: meu_scroll(1); return true;
    case LS_TK_PGUP: meu_scroll(-MEU_PAGE); return true;
    case LS_TK_PGDN: meu_scroll(MEU_PAGE); return true;
    default: break;
    }
    if (c == 'r' || c == 'R') { ls_rsel_open_fixed(LS_RSEL_LORA, eu_radio_picked); return true; }
    if (c == 'm' || c == 'M') { set_mode((mode() + 1) % LAP_METER_PROFILES); return true; }
    if (c == 's' || c == 'S') { exp_wmbus_find_size(); return true; }
    return false;
}

static bool key(ls_tk_t k, char c)
{
    if (ls_rf_aux_key(&gain_owner,k,c)) return true;
#if LS_TUI_HAS_COMPACT
    if (ls_df_on(&DESK) && ls_df_key(k, c)) return true;
#endif
    if (ls_opt_key(&CTX, c)) return true;
    if (c == 'e' || c == 'E') { set_region(!s_eu); return true; }
    if (c == 'l' || c == 'L') { s_listen = !s_src && !s_sdr_pending; if (s_listen) start(); else stop(); return true; }
    if (s_eu) return eu_key(k, c);
    if (k == LS_TK_UP || c == '[') { move(-1); return true; }
    if (k == LS_TK_DOWN || c == ']') { move(1); return true; }
    if (c == 'r' || c == 'R') { ls_rsel_open_current(LS_RSEL_SUBGHZ_READ, radio(), radio_picked, 0); return true; }
    if ((c == 'x' || c == 'X') && !s_src && held() && ls_radios_open) { ls_radios_open(); return true; }
    const lsm_meter_t *sel = selected();
    if (!sel) return false;
    pick(sel);
    if (c == 'p' || c == 'P') { ls_meters_pin(sel->proto, sel->id, !sel->pinned); return true; }
    if (c == 'n' || c == 'N') {
        ls_picker_open("NAME THIS METER", named);
        for (int i = 0; i < N_NAMES; i++) ls_picker_add(NAMES[i], i == N_NAMES - 1 ? "back to its ID" : "");
        return true;
    }
    return false;
}

static bool touch(int col, int row)
{
    if (ls_rf_aux_touch(&gain_owner,col,row)) return true;
#if LS_TUI_HAS_COMPACT
    if (ls_df_on(&DESK) && ls_df_touch(col, row)) return true;
#endif
    if (ls_tui_is_square()) {
        const char k = square_bar_hit(&s_sq_bar, col, row);
        if (k) return key(LS_TK_CHAR, k);
    }
    if (ls_slide_pick_tap_is_lift(&s_sq_drag)) return true;
    if (s_eu && meu_tap_is_drag()) return true;
    int b = ls_btn_hit(col, row);
#if LS_TUI_HAS_COMPACT
    if (ls_df_on(&DESK)) b = -1;     /* no handheld bar in a desk window */
#endif
    if (b >= 0 && b < 4) return key(LS_TK_CHAR, (s_eu ? "rlms" : "rlpn")[b]);
    if (b == 4) { ls_opt_open(&CTX); return true; }
    if (s_eu) return false;
    for (int i = 0; i < 2; i++) if (s_rkey[i].w && tui_rect_contains(s_rkey[i], col, row)) return key(LS_TK_CHAR, 'x');
    const int r = row - s_list.y;
    if (col >= s_list.x && col < s_list.x + s_list.w && r >= 0 && r < (int)sizeof(s_row_slot) && s_row_slot[r] >= 0) {
        pick(&s_view.m[s_row_slot[r]]);
        return true;
    }
    return false;
}

/* Sideways: the next meter, or the one before. */
static bool swipe(int dx, int dy, int col, int row)
{
    (void)dy; (void)col; (void)row;
    if (!dx || s_eu) return false;
    move(dx < 0 ? 1 : -1);
    for (int i = 0; i < s_n; i++) {         /* and the list keeps it in sight */
        if (&s_view.m[s_order[i]] != selected()) continue;
        if (i < s_sq_top) s_sq_top = i;
        if (i >= s_sq_top + 4) s_sq_top = i - 3;
    }
    return true;
}

static void enter(void)
{
    ls_meters_begin();
    if (!s_eu_known) {
        s_eu_known = true;
        s_eu = settings_get_rec("mtr_eu", 0) == 1;
        const uint32_t saved = settings_get_rec("mtr_wm", LAP_METER_T);
        exp_wmbus_set_profile(saved < LAP_METER_PROFILES ? (int)saved : LAP_METER_T);
    }
    set_ctx();
    s_seq = UINT32_MAX;
    start();
}

/* The European list holds whole addresses, so it ends with the visit. */
static void leave(void)
{
    stop();
    exp_wmbus_clear();
    meu_forget();
}

const ls_tui_screen_t ls_scr_meters = {
    .name = "METERS",
    .hint = s_hint,
    .enter = enter,
    .leave = leave,
    .draw = draw,
    .key = key,
    .touch = touch,
    .swipe = swipe,
};
