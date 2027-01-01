/* RF SURVEY: walk, and watch the band's heat build on the ground under you.

   HEAT is the ground: every cell walked, in the colour of its level, drawn
   as large as lets the walk fill the pane, with an estimate in sparse dots
   between cells that are near each other; the walk through it, you, and the
   loudest cell. Beside it the ground covered and the plan's channels as
   bars. CHANNELS is every channel in figures: level now, floor, how often it
   was busy, where it was loudest, and the passes one after another. SAVED is
   the card: each survey with its walk and numbers, to open, export, or lay
   under the one on screen and see what changed.

   Live figures come from ls_rfs_run's snapshot; the radio and the running
   file are worked on the direction-finding task. Reading saved surveys is a
   short task of this app's own. */

#include "../../ls_rf_panel.h"
static const char gain_owner;
#include "../../ls_tui_screen.h"
#include "../../../../lakeshark/core/ls_mem_plain.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdatomic.h>
#include <string.h>
#include <time.h>

#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"

#include "../../ls_app.h"
#include "ls_gps.h"
#include "../../ls_braille.h"
#include "../../ls_desk_appbar.h"
#include "../../ls_field.h"
#include "../../ls_map.h"
#include "../../ls_map_ink.h"
#include "../../ls_motion.h"
#include "../../ls_numpad.h"
#include "../../ls_options.h"
#include "../../ls_picker.h"
#include "../../ls_radio_panel.h"
#include "../../ls_radio_select.h"
#include "../../ls_rfmap.h"
#include "../../ls_rfs.h"
#include "../../ls_rfs_run.h"
#include "../../ls_rfs_look.h"
#include "../../ls_fieldkit.h"
#include "../../ls_geo.h"
#include "../../ls_rfsim.h"
#include "../../ls_tui_ui.h"
#include "../../ls_drag_scroll.h"
#include "ls_textpack.h"
#include "ls_tz.h"
#ifdef ESP_PLATFORM
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"
#include "ls_task_reap.h"
#endif
#ifndef LS_RFS_DIR
#define LS_RFS_DIR "/sdcard/lakeshark/rfsurvey"
#endif

#define WHITE   TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK)
#define CYAN    TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK)
#define MAGENTA TUI_ATTR(TUI_MAGENTA | TUI_BRIGHT, TUI_BLACK)
#define YELLOW  TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK)
#define GREEN   TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK)
#define BLUE    TUI_ATTR(TUI_BLUE | TUI_BRIGHT, TUI_BLACK)
#define RED     TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK)
#define M_PER_DEG_LAT 111132.0

EXT_RAM_BSS_ATTR static ls_rfs_settings_t s_set;
EXT_RAM_BSS_ATTR static ls_rfs_view_t s_v;
EXT_RAM_BSS_ATTR static ls_rfs_plan_t s_card[LS_RFS_CARD_PLANS];
static bool s_set_ready;
static int s_plan_pick;                 /* presets, then card plans, then CUSTOM */
static double s_lo_mhz = 902, s_hi_mhz = 928, s_cells = 16;
static ls_fresh_t s_row_fresh, s_pass_fresh;
static tui_rect s_heat, s_strip;
static int s_strip_x0, s_strip_pitch;

enum { PG_HEAT, PG_CH, PG_SAVED, PG_N };
static const fk_tab_t TAB[PG_N] = {
    { "HEAT", ".:+*#", TUI_MAGENTA }, { "CHANNELS", "|.|:|", TUI_CYAN }, { "SAVED", "[ = ]", TUI_GREEN },
};
static int s_page;
static tui_rect s_tab[PG_N];
static bool s_between = true;           /* estimate the ground between cells */
static char s_say[80];
static int64_t s_say_us;
static void say(const char *t) { snprintf(s_say, sizeof(s_say), "%s", t); s_say_us = esp_timer_get_time(); }

static void settings_ready(void)
{
    if (s_set_ready) return;
    ls_rfs_settings_default(&s_set);
    /* Start on a radio that is here: the LoRa chip, else an SDR, else SIM. */
    static const ls_rfs_src_t TRY[] = { LS_RFS_SRC_LORA, LS_RFS_SRC_RTL, LS_RFS_SRC_HACKRF, LS_RFS_SRC_SIM };
    for (unsigned i = 0; i < sizeof(TRY) / sizeof(TRY[0]); i++)
        if (!ls_rfs_src_unavailable(TRY[i])) { s_set.src = TRY[i]; break; }
    s_set_ready = true;
}

static bool live(void) { return s_v.running || s_v.replaying; }
static const char *idle_why(const ls_opt_t *o) { (void)o; return live() ? "Stop the survey to change this" : NULL; }

/* ------------------------------------------------------------- pickers -- */

static void radio_extra(int row)
{
    static const ls_rfs_src_t X[] = { LS_RFS_SRC_SWEEP, LS_RFS_SRC_LR_IQ, LS_RFS_SRC_SIM };
    const char *why = ls_rfs_src_unavailable(X[row]);
    if (why) { ls_tui_status_set(why, NULL); return; }
    s_set.src = X[row];
}

static void radio_done(ls_rsel_radio_t r)
{
    ls_rfs_src_t src = LS_RFS_SRCS;
    if (r == LS_RSEL_SDR_RTL) src = LS_RFS_SRC_RTL;
    else if (r == LS_RSEL_SDR_HACKRF) src = LS_RFS_SRC_HACKRF;
    else if (r == LS_RSEL_LORA) src = LS_RFS_SRC_LORA;
    else if (r == LS_RSEL_CC1101) src = LS_RFS_SRC_CC1101;
    if (src == LS_RFS_SRCS) { ls_tui_status_set(LS_TEXT(t_scr_rfsurvey_that_radio_cannot_measure, "That radio cannot measure a channel list"), NULL); return; }
    s_set.src = src;
}

static uint32_t capture_hz(void)
{
    int ch;
    ls_rfs_shown(&ch, NULL);
    if (s_page == PG_SAVED || s_v.busy || s_v.replay_total || s_set.src == LS_RFS_SRC_SIM ||
        ch < 0 || ch >= s_set.plan.n)
        return 0;
    /* The built-in ISM plans describe energy cells. Other plans can describe
       traffic channels, and card/custom plans have no known purpose. */
    if (s_plan_pick >= ls_rfs_preset_count() ||
        (strcmp(s_set.plan.name, "ISM 433") && strcmp(s_set.plan.name, "ISM 915")))
        return 0;
    const uint32_t hz = s_set.plan.ch[ch].hz;
    if (s_v.passes && (s_v.src == LS_RFS_SRC_SIM || ch >= s_v.nch ||
                       strcmp(s_v.plan, s_set.plan.name) || s_v.ch[ch].hz != hz))
        return 0;
    return hz;
}

static void open_radio(void)
{
    ls_rfs_view(&s_v);
    if (live()) { ls_tui_status_set(LS_TEXT(t_scr_rfsurvey_stop_the_survey_to, "Stop the survey to change the radio"), NULL); return; }
    static ls_rsel_extra_t extra[3];
    extra[0] = (ls_rsel_extra_t){ "LORA SWEEP", ls_rfs_src_unavailable(LS_RFS_SRC_SWEEP) ? ls_rfs_src_unavailable(LS_RFS_SRC_SWEEP) : ls_rfs_src_detail(LS_RFS_SRC_SWEEP) };
    extra[1] = (ls_rsel_extra_t){ ls_rfs_src_name(LS_RFS_SRC_LR_IQ), ls_rfs_src_unavailable(LS_RFS_SRC_LR_IQ) ? ls_rfs_src_unavailable(LS_RFS_SRC_LR_IQ) : ls_rfs_src_detail(LS_RFS_SRC_LR_IQ) };
    extra[2] = (ls_rsel_extra_t){ "SIMULATED", ls_rfs_src_detail(LS_RFS_SRC_SIM) };
    ls_rsel_open_with_capture(LS_RSEL_FIND, radio_done, extra, 3, radio_extra, capture_hz());
}

static int card_count(void) { return ls_rfs_card_plans(s_card, LS_RFS_CARD_PLANS); }

static void custom_plan(void)
{
    if (!ls_rfs_plan_range(&s_set.plan, "CUSTOM", (uint32_t)(s_lo_mhz * 1e6), (uint32_t)(s_hi_mhz * 1e6), (int)s_cells))
        ls_tui_status_set(LS_TEXT(t_scr_rfsurvey_custom_range_lo_below, "CUSTOM range: LO below HI, 1 to 32 cells"), NULL);
}

static void band_done(int i)
{
    const int np = ls_rfs_preset_count(), nc = card_count();
    if (i < np) ls_rfs_preset(i, &s_set.plan);
    else if (i < np + nc) s_set.plan = s_card[i - np];
    else custom_plan();
    s_plan_pick = i;
    ls_rfs_show(-1, LS_RFS_MAX);
}

static void open_band(void)
{
    if (live()) { ls_tui_status_set(LS_TEXT(t_scr_rfsurvey_stop_the_survey_to_2, "Stop the survey to change the band"), NULL); return; }
    ls_picker_open("BAND", band_done);
    char detail[96];
    for (int i = 0; i < ls_rfs_preset_count(); i++) {
        ls_rfs_plan_t p; ls_rfs_preset(i, &p);
        snprintf(detail, sizeof(detail), "%d %s", p.n, p.range ? "cells" : "ch");
        ls_picker_add(p.name, detail);
    }
    const int nc = card_count();
    for (int i = 0; i < nc; i++) {
        snprintf(detail, sizeof(detail), "%d %s", s_card[i].n, s_card[i].range ? "cells" : "ch");
        ls_picker_add(s_card[i].name, detail);
    }
    snprintf(detail, sizeof(detail), "%d cells", (int)s_cells);
    ls_picker_add("CUSTOM", detail);
    if (!nc && ls_rfs_card_plans_why()) {
        char note[96]; snprintf(note, sizeof(note), "Card plans: %s", ls_rfs_card_plans_why());
        ls_picker_note(note);
    }
    ls_picker_select(s_plan_pick);
}

static void open_map(void)
{
    if (s_v.where_ok) { ls_map_follow_set(false); ls_map_center(s_v.lat, s_v.lon); }
    /* Street level, where a heat cell or an ellipse is a few cells across. */
    if (ls_map_zoom() < 16) ls_map_zoom_by(16 - ls_map_zoom());
    const ls_app_t *a = ls_app_by_id("map");
    const int i = a ? ls_tui_screen_index_of(a->screen) : -1;
    if (i >= 0) ls_tui_screen_show(i);
}

/* ------------------------------------------------------------- options -- */

static double num(const ls_opt_t *o)
{
    switch (o->arg) {
    case 0: return ls_units_imperial() ? round(s_set.step_m * 3.28084) : s_set.step_m;
    case 1: return ls_units_imperial() ? round(s_set.cell_m * 3.28084) : s_set.cell_m;
    case 2: return s_set.threshold_db;
    case 3: return s_set.dwell_ms;
    case 4: return s_lo_mhz;
    case 5: return s_hi_mhz;
    default: return s_cells;
    }
}
static void set_num(const ls_opt_t *o, double v)
{
    switch (o->arg) {
    case 0: s_set.step_m = (float)(ls_units_imperial() ? v / 3.28084 : v); break;
    case 1: s_set.cell_m = (float)(ls_units_imperial() ? v / 3.28084 : v); break;
    case 2: s_set.threshold_db = (float)v; break;
    case 3: s_set.dwell_ms = (uint16_t)v; break;
    case 4: s_lo_mhz = v; break;
    case 5: s_hi_mhz = v; break;
    default: s_cells = v; break;
    }
}
static int get_wide(const ls_opt_t *o) { (void)o; return s_set.wide; }
static void set_wide(const ls_opt_t *o, int v) { (void)o; s_set.wide = v; }
static const char *wide_why(const ls_opt_t *o) { return ls_rsel_sx_iq() ? "LR2021 only" : idle_why(o); }
static int get_metric(const ls_opt_t *o) { (void)o; ls_rfs_metric_t m; ls_rfs_shown(NULL, &m); return m; }
static void set_metric(const ls_opt_t *o, int v) { (void)o; int ch; ls_rfs_shown(&ch, NULL); ls_rfs_show(ch, (ls_rfs_metric_t)v); }
static const char *const METRICS[] = { "PEAK", "MEAN", "BUSY %", "OVER FLOOR" };
static int get_between(const ls_opt_t *o) { (void)o; return s_between; }
static void set_between(const ls_opt_t *o, int v) { (void)o; s_between = v != 0; }

static void act_custom(const ls_opt_t *o) { (void)o; custom_plan(); s_plan_pick = ls_rfs_preset_count() + card_count(); }
static void act_replay(const ls_opt_t *o) { if (!ls_rfs_replay(NULL, o->arg)) ls_tui_status_set(LS_TEXT(t_scr_rfsurvey_busy_stop_the_survey, "Busy: stop the survey first"), NULL); }
static void act_export(const ls_opt_t *o) { (void)o; if (!ls_rfs_export(NULL)) ls_tui_status_set(LS_TEXT(t_scr_rfsurvey_nothing_to_export_yet, "Nothing to export yet"), NULL); }
static void act_clear(const ls_opt_t *o) { (void)o; ls_rfs_clear(); }
static void act_channel(const ls_opt_t *o) { (void)o; ls_rfmap_pick(); }
static void show_channel(const ls_opt_t *o, char *out, size_t n)
{
    (void)o;
    int ch; ls_rfs_shown(&ch, NULL);
    snprintf(out, n, "%s", ch >= 0 && ch < s_v.nch ? s_v.ch[ch].label : "all");
}

static const ls_opt_t O_SURVEY[] = {
    { .label = "READ EVERY", .kind = LS_OPT_LEVEL, .arg = 0, .num = num, .set_num = set_num, .lo = 0, .hi = 500, .step = 5, .unit = "metres, 0 for every pass", .why_not = idle_why },
    { .label = "HEAT CELL", .kind = LS_OPT_LEVEL, .arg = 1, .num = num, .set_num = set_num, .lo = 5, .hi = 1000, .step = 5, .unit = "metres a side", .why_not = idle_why },
    { .label = "BUSY LEVEL", .kind = LS_OPT_LEVEL, .arg = 2, .num = num, .set_num = set_num, .lo = 3, .hi = 40, .step = 1, .unit = "dB", .why_not = idle_why },
    { .label = "CH TIME", .kind = LS_OPT_LEVEL, .arg = 3, .num = num, .set_num = set_num, .lo = 150, .hi = 2000, .step = 50, .unit = "ms per retune (SDR, LoRa, CC1101)", .why_not = idle_why },
    { .label = "LR2021 WIDE IQ", .kind = LS_OPT_TOGGLE, .get = get_wide, .set = set_wide, .why_not = wide_why },
};
static const ls_opt_t O_BAND[] = {
    { .label = "CUSTOM LOW", .kind = LS_OPT_NUMBER, .arg = 4, .num = num, .set_num = set_num, .lo = 1, .hi = 4294, .unit = "MHz", .why_not = idle_why },
    { .label = "CUSTOM HIGH", .kind = LS_OPT_NUMBER, .arg = 5, .num = num, .set_num = set_num, .lo = 1, .hi = 4294, .unit = "MHz", .why_not = idle_why },
    { .label = "CUSTOM CELLS", .kind = LS_OPT_LEVEL, .arg = 6, .num = num, .set_num = set_num, .lo = 1, .hi = 32, .step = 1, .unit = "channels", .why_not = idle_why },
    { .label = "USE CUSTOM", .kind = LS_OPT_ACTION, .act = act_custom, .why_not = idle_why },
};
static const ls_opt_t O_HEAT[] = {
    { .label = "SHOW", .kind = LS_OPT_CYCLE, .page_key = 'v', .names = METRICS, .n = 4, .get = get_metric, .set = set_metric, .step = 1 },
    { .label = "CHANNEL", .kind = LS_OPT_ACTION, .mark = LS_OPT_SETS, .act = act_channel, .show = show_channel, .leaves = true },
    { .label = "FILL GAPS", .kind = LS_OPT_TOGGLE, .get = get_between, .set = set_between },
    { .label = "REPLAY AS WALKED", .kind = LS_OPT_ACTION, .arg = 20, .act = act_replay, .leaves = true },
    { .label = "CLEAR HEAT", .kind = LS_OPT_ACTION, .mark = LS_OPT_ERASES, .act = act_clear, .why_not = idle_why },
};
/* One list: what the heat shows, then the survey's numbers and the custom
   band; the tables above stay the owners of their rows and are copied into
   it on entry, the lengths in feet where the board is set so. */
#define ROOT_ROWS (sizeof(O_HEAT) / sizeof(O_HEAT[0]) + sizeof(O_SURVEY) / sizeof(O_SURVEY[0]) + sizeof(O_BAND) / sizeof(O_BAND[0]))
static EXT_RAM_BSS_ATTR ls_opt_t s_root[ROOT_ROWS];
static ls_opt_ctx_t C_ROOT = { .name = "RF SURVEY", .job = -1,
                               .radio = LS_RSEL_NONE, .opt = s_root, .n = 0 };
static void flatten_options(void)
{
    int n = 0;
#define ADD(t) for (unsigned i = 0; i < sizeof(t) / sizeof(t[0]); i++) s_root[n++] = t[i]
    ADD(O_HEAT); ADD(O_SURVEY); ADD(O_BAND);
#undef ADD
    if (ls_units_imperial())
        for (int i = 0; i < n; i++) {
            if (s_root[i].num != num || s_root[i].arg > 1) continue;
            s_root[i].hi = s_root[i].arg ? 3280 : 1640;
            if (s_root[i].arg) s_root[i].lo = 16;
            s_root[i].step = 10;
            s_root[i].unit = s_root[i].arg ? "feet a side" : "feet, 0 for every pass";
        }
    C_ROOT.n = n;
}

/* ------------------------------------------------------------ the card -- */

#define SAVED  16
#define SKETCH 96
typedef struct {
    char file[40];
    atomic_bool read;
    bool bad;
    char source[LS_RFS_NAME + 1], plan[LS_RFS_NAME + 1], top_ch[LS_RFS_LABEL + 1];
    uint32_t rows, start, secs;
    int nch, cell_m, npt;
    float dist_m, top;                              /* the loudest level, and its channel */
    float x[SKETCH], y[SKETCH], over[SKETCH];       /* metres from the first row; the row's most over the floor */
} saved_t;
EXT_RAM_BSS_ATTR static saved_t s_saved[SAVED], s_next[SAVED];
EXT_RAM_BSS_ATTR static char s_names[SAVED][40];
static int s_nsaved, s_sel, s_top;

/* The survey laid under the one on screen. Its grid is most of half a
   megabyte, so it is there only while it is in use. */
EXT_RAM_BSS_ATTR static struct {
    bool want;
    atomic_bool ready, failed;
    char file[40];
    ls_rfs_header_t hdr;
    ls_rfs_grid_t *g;
} s_then;
EXT_RAM_BSS_ATTR static float s_delta[LS_RFS_CELLS];
static ls_rfs_change_t s_change;
static bool s_change_ok;

typedef enum { JOB_READ, JOB_THEN, JOB_DELETE } job_t;
static atomic_bool s_busy;
static char s_job_file[40];
EXT_RAM_BSS_ATTR static uint8_t s_io[LS_RFS_HEADER + LS_RFS_CH_BYTES * LS_RFS_CH_MAX];

static FILE *open_survey(const char *name, ls_rfs_header_t *h)
{
    char path[160];
    snprintf(path, sizeof(path), "%s/%s", LS_RFS_DIR, name);
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    const size_t n = ls_rfs_header_unpack(s_io, fread(s_io, 1, sizeof(s_io), f), h);
    if (!n || fseek(f, (long)n, SEEK_SET)) { fclose(f); return NULL; }
    return f;
}
static bool next_row(FILE *f, const ls_rfs_header_t *h, ls_rfs_row_t *r, uint32_t n)
{
#ifdef ESP_PLATFORM
    if (n % 64 == 63) vTaskDelay(1);                /* a survey may be writing to this card */
#else
    (void)n;
#endif
    return fread(s_io, 1, h->row_bytes, f) == h->row_bytes && ls_rfs_row_unpack(h, s_io, h->row_bytes, r);
}
static void read_saved(saved_t *t)
{
    EXT_RAM_BSS_ATTR static ls_rfs_header_t h;
    EXT_RAM_BSS_ATTR static ls_rfs_row_t r;
    FILE *f = open_survey(t->file, &h);
    if (!f) { t->bad = true; t->read = true; return; }
    snprintf(t->source, sizeof(t->source), "%s", h.source);
    snprintf(t->plan, sizeof(t->plan), "%s", h.plan);
    t->nch = h.nch; t->cell_m = h.cell_m; t->start = h.start_utc;
    t->rows = 0; t->npt = 0; t->dist_m = 0; t->top = -INFINITY;
    double la0 = 0, lo0 = 0, la = 0, lo = 0;
    int step = 1;
    while (next_row(f, &h, &r, t->rows)) {
        if (!t->rows) { la0 = la = r.lat; lo0 = lo = r.lon; }
        const double d = ls_rfs_distance_m(la, lo, r.lat, r.lon);
        if (d < 500) t->dist_m += (float)d;
        la = r.lat; lo = r.lon;
        float over = 0;
        for (int i = 0; i < h.nch; i++) {
            if (r.level[i] == LS_RFS_NO_LEVEL) continue;
            const float v = r.level[i] / 100.0f;
            if (v > t->top) { t->top = v; snprintf(t->top_ch, sizeof(t->top_ch), "%s", h.ch[i].label); }
            if (r.floor[i] != LS_RFS_NO_LEVEL && v - r.floor[i] / 100.0f > over) over = v - r.floor[i] / 100.0f;
        }
        if (t->rows % (uint32_t)step == 0) {
            if (t->npt == SKETCH) {                 /* full: every other one, and half as often from here */
                for (int i = 0; i < SKETCH / 2; i++) { t->x[i] = t->x[2 * i]; t->y[i] = t->y[2 * i]; t->over[i] = fmaxf(t->over[2 * i], t->over[2 * i + 1]); }
                t->npt = SKETCH / 2;
                step *= 2;
            }
            t->x[t->npt] = (float)((r.lon - lo0) * 111132.0 * cos(la0 * M_PI / 180));
            t->y[t->npt] = (float)((r.lat - la0) * 111132.0);
            t->over[t->npt++] = over;
        } else if (t->npt && over > t->over[t->npt - 1]) t->over[t->npt - 1] = over;
        t->rows++;
        t->secs = r.t_ms / 1000;
    }
    fclose(f);
    t->bad = !t->rows;
    t->read = true;
}
static void read_then(void)
{
    EXT_RAM_BSS_ATTR static ls_rfs_row_t r;
    if (!s_then.g) s_then.g = ls_mem_plain(heap_caps_malloc(sizeof(ls_rfs_grid_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    FILE *f = s_then.g ? open_survey(s_then.file, &s_then.hdr) : NULL;
    if (!f) { s_then.failed = true; return; }
    ls_rfs_grid_reset(s_then.g, s_then.hdr.cell_m ? s_then.hdr.cell_m : 25, s_then.hdr.nch);
    uint32_t n = 0;
    while (next_row(f, &s_then.hdr, &r, n++)) ls_rfs_grid_add(s_then.g, &r);
    fclose(f);
    s_then.ready = true;
}
static void run_job(job_t job)
{
    if (job == JOB_READ) { for (int i = 0; i < s_nsaved; i++) if (!s_saved[i].read) read_saved(&s_saved[i]); }
    else if (job == JOB_THEN) read_then();
    else {
        char path[160];
        const int stem = (int)strlen(s_job_file) - 5;
        snprintf(path, sizeof(path), "%s/%s", LS_RFS_DIR, s_job_file);
        const bool gone = !remove(path);
        /* what was exported from it goes with it */
        snprintf(path, sizeof(path), "%s/%.*s.csv", LS_RFS_DIR, stem, s_job_file); (void)remove(path);
        snprintf(path, sizeof(path), "%s/%.*s.geojson", LS_RFS_DIR, stem, s_job_file); (void)remove(path);
        snprintf(path, sizeof(path), gone ? "%s deleted" : "%s could not be deleted", s_job_file);
        say(path);
        ls_rfs_files_refresh();
    }
    s_busy = false;
}
#ifdef ESP_PLATFORM
static void worker(void *arg)
{
    run_job((job_t)(intptr_t)arg);
    ls_task_retire_self();
}
#endif
static bool work(job_t job)
{
    if (s_busy) return false;
    s_busy = true;
#ifdef ESP_PLATFORM
    if (xTaskCreateWithCaps(worker, "rfs_card", 6144, (void *)(intptr_t)job, 3, NULL, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        s_busy = false;
        say("No memory to work on the card");
        return false;
    }
#else
    run_job(job);
#endif
    return true;
}
static void then_end(void)
{
    s_then.want = s_then.ready = s_then.failed = false;
    s_then.file[0] = 0;
    s_change_ok = false;
}
/* The card's list as the survey's worker last saw it, and a task to read
   what is new on it; the memory of a comparison nobody wants given back. */
static void card_step(bool reading)
{
    if (s_busy) return;
    if (s_then.failed) { say("That survey could not be read"); then_end(); }
    if (!s_then.want && s_then.g) { heap_caps_free(s_then.g); s_then.g = NULL; }
    if (s_then.want && !s_then.ready) { (void)work(JOB_THEN); return; }
    const int n = ls_rfs_files(s_names, SAVED);
    bool same = n == s_nsaved;
    for (int i = 0; same && i < n; i++) same = !strcmp(s_names[i], s_saved[i].file);
    if (!same) {
        char chosen[40] = "";
        if (s_sel < s_nsaved) snprintf(chosen, sizeof(chosen), "%s", s_saved[s_sel].file);
        s_sel = 0;
        for (int i = 0; i < n; i++) {
            memset(&s_next[i], 0, sizeof(s_next[i]));
            snprintf(s_next[i].file, sizeof(s_next[i].file), "%s", s_names[i]);
            for (int k = 0; k < s_nsaved; k++) if (s_saved[k].read && !strcmp(s_saved[k].file, s_names[i])) memcpy(&s_next[i], &s_saved[k], sizeof(saved_t));
            if (!strcmp(chosen, s_names[i])) s_sel = i;
        }
        memcpy(s_saved, s_next, sizeof(s_saved));
        s_nsaved = n;
    }
    /* The file being written is read again once it is closed. */
    static bool was_live;
    if (was_live && !live()) for (int i = 0; i < s_nsaved; i++) if (!strcmp(s_saved[i].file, s_v.file)) s_saved[i].read = false;
    was_live = live();
    if (reading && !live()) for (int i = 0; i < s_nsaved; i++) if (!s_saved[i].read) { (void)work(JOB_READ); break; }
}

/* What each pass heard while this app looked on: levels to a dB and how far
   over the floor. A gap is a stretch it did not see. */
#define PASSES 160
#define NOTHING INT8_MIN
EXT_RAM_BSS_ATTR static int8_t s_ps[PASSES][LS_RFS_CH_MAX], s_po[PASSES][LS_RFS_CH_MAX];
static int s_pn, s_pat;
static uint32_t s_pserial;
static void pass_put(bool gap)
{
    for (int i = 0; i < LS_RFS_CH_MAX; i++) {
        const float v = gap || i >= s_v.nch ? NAN : s_v.level[i], f = gap || i >= s_v.nch ? NAN : s_v.floor[i];
        s_ps[s_pat][i] = isfinite(v) ? (int8_t)fmaxf(-127, fminf(127, roundf(v))) : NOTHING;
        s_po[s_pat][i] = isfinite(v) && isfinite(f) ? (int8_t)fmaxf(0, fminf(127, roundf(v - f))) : NOTHING;
    }
    s_pat = (s_pat + 1) % PASSES;
    if (s_pn < PASSES) s_pn++;
}
static void passes_step(void)
{
    if (s_v.pass_serial == s_pserial) return;
    if (s_v.pass_serial < s_pserial) s_pn = s_pat = 0;               /* another survey */
    else if (s_pn && s_v.pass_serial > s_pserial + 4) pass_put(true);
    s_pserial = s_v.pass_serial;
    if (live()) pass_put(false);
}

/* --------------------------------------------------------------- drawing -- */

static void put(tui_surface *sf, tui_rect clip, int x, int y, const char *s, uint8_t at) { tui_put_str(sf, clip, x, y, s, at); }
/* How much of a walked cell's dots are lit: a quiet cell is loose, the loudest is
   solid, so the heat reads without colour too. An ordered dither; the ground
   between the walked cells stays sparser than any of them. */
static bool stipple(int x, int y, int step)
{
    static const uint8_t BAYER[4][4] = { { 0, 8, 2, 10 }, { 12, 4, 14, 6 }, { 3, 11, 1, 9 }, { 15, 7, 13, 5 } };
    static const uint8_t LIT[6] = { 6, 8, 10, 12, 14, 16 };
    return BAYER[y & 3][x & 3] < LIT[step < 0 ? 0 : step > 5 ? 5 : step];
}
static uint8_t heat(int step) { return TUI_ATTR(ls_rfmap_hue(step), TUI_BLACK); }
static bool me_at(double *lat, double *lon) { uint16_t fl; return ls_rf_where(lat, lon, &fl, NULL); }
static const char *unit(ls_rfs_metric_t m) { return m == LS_RFS_OCC ? "%" : m == LS_RFS_OVER ? "dB" : s_v.unit[0] ? s_v.unit : "dBm"; }
static bool measured(void) { return live() || s_v.passes > 0; }
static int chan_count(void) { return measured() ? s_v.nch : s_set.plan.n; }
static const ls_rfs_ch_t *chans(void) { return measured() ? s_v.ch : s_set.plan.ch; }
static void day_text(uint32_t utc, char *out, size_t n)
{
    static const char MON[] = "JanFebMarAprMayJunJulAugSepOctNovDec";
    struct tm tm;
    char c[12];
    if (!utc || !ls_tz_local((time_t)utc, &tm)) { snprintf(out, n, "no date"); return; }
    snprintf(out, n, "%.3s %d %s", MON + tm.tm_mon * 3, tm.tm_mday, fk_clock((time_t)utc, c, sizeof(c)));
}
/* "340 ft NE" from where you stand; false when that is not known. */
static bool from_me(double lat, double lon, char *out, size_t n)
{
    double a, b, brg, m;
    char d[24];
    if (!me_at(&a, &b)) return false;
    ls_geo_bearing_range(a, b, lat, lon, &brg, &m);
    snprintf(out, n, "%s %s", fk_dist(m, d, sizeof(d)), ls_geo_compass((float)brg));
    return true;
}

static void head(tui_surface *sf, tui_rect a)
{
    char t[64];
    const bool heard = ls_fresh(&s_pass_fresh, s_v.pass_serial, 700) > 128;
    int x = a.x + 1 + fk_put(sf, a, a.x + 1, a.y, live() ? CYAN : WHITE, "%.12s", live() ? s_v.src_name : ls_rfs_src_name(s_set.src)) + 2;
    x += fk_put(sf, a, x, a.y, WHITE, "%.12s", measured() ? s_v.plan : s_set.plan.name) + 2;
    if (s_v.replaying) fk_put(sf, a, x, a.y, MAGENTA, "%lu/%lu", (unsigned long)s_v.replay_done, (unsigned long)s_v.replay_total);
    else fk_put(sf, a, x, a.y, s_v.running ? heard ? GREEN : RED : LS_ATTR_DIM, "%s", s_v.busy ? "wait" : s_v.running ? heard ? "REC (((" : "REC" : a.w >= 50 ? "stopped" : "");
    uint8_t at = GREEN;
    const uint16_t fl = s_v.where_flags;
    double la, lo;
    uint16_t now = 0;
    const bool here = live() ? s_v.where_ok : ls_rf_where(&la, &lo, &now, NULL);
    if (!here) { snprintf(t, sizeof(t), "no position"); at = YELLOW; }
    else if ((live() ? fl : now) & LS_RFS_ROW_SIM) { snprintf(t, sizeof(t), "SIM POSITION"); at = MAGENTA; }
    else snprintf(t, sizeof(t), "GPS FIX");
    fk_right(sf, a, a.x + a.w - 1, a.y, at, t);
}

/* A survey waiting on an SDR another app holds: who it is, and a key to
   RADIOS, where that app's STOP is; or on a position: a key to GPS. */
bool ls_radios_holder(const char *endpoint_id, char *app, size_t n) __attribute__((weak));
void ls_radios_open(void) __attribute__((weak));
static tui_rect s_way;
static bool s_way_gps;
static bool held_sdr(char *app, size_t n)
{
    static const char *const ids[2] = { "rtl-sdr.usb", "hackrf.usb" };
    if (!ls_radios_holder || !ls_radios_open || !s_v.running || !strstr(s_v.status, "SDR")) return false;
    for (int i = 0; i < 2; i++)
        if (ls_radios_holder(ids[i], app, n) && strcmp(app, "RF SURVEY")) return true;
    return false;
}
static void way_out(void)
{
    if (!s_way_gps) { ls_radios_open(); return; }
    for (int i = 0; ls_app_at(i); i++)
        if (ls_app_at(i)->id && !strcmp(ls_app_at(i)->id, "gps")) { ls_app_open(i); return; }
}
static void way_key(tui_surface *sf, tui_rect in, int y, const char *t, bool gps)
{
    const int w = (int)strlen(t) + 4;
    s_way = tui_rect_make(in.x + (in.w - w) / 2, y, w, 3);
    s_way_gps = gps;
    tui_fill(sf, s_way, ' ', TUI_ATTR(TUI_BLACK, TUI_YELLOW | TUI_BRIGHT));
    put(sf, in, s_way.x + 2, y + 1, t, TUI_ATTR(TUI_BLACK, TUI_YELLOW | TUI_BRIGHT));
}

/* A walk of points, coloured by how loud each was, fitted to the pane. */
static void sketch(tui_surface *sf, tui_rect in, const saved_t *k)
{
    if (k->npt < 1 || in.w < 8 || in.h < 4) return;
    float w = k->x[0], e = w, s = k->y[0], n = s;
    for (int i = 1; i < k->npt; i++) { w = fminf(w, k->x[i]); e = fmaxf(e, k->x[i]); s = fminf(s, k->y[i]); n = fmaxf(n, k->y[i]); }
    const float asp = fk_dot_aspect();
    const int W = in.w * 2, H = (in.h - 1) * 4;
    float per = (e - w) * 1.08f / W, pv = (n - s) * 1.08f * asp / H;
    if (pv > per) per = pv;
    if (per < 0.3f) per = 0.3f;
    #define PX(i) (W / 2 + (int)lroundf((k->x[i] - (e + w) / 2) / per))
    #define PY(i) (H / 2 - (int)lroundf((k->y[i] - (n + s) / 2) / per * asp))
    ls_ink_keep(in);
    if (!ls_ink_begin_braille(tui_rect_make(in.x, in.y, in.w, in.h - 1))) return;
    ls_ink_set_tint(0);
    for (int i = 0; i < k->npt; i++) {
        const int step = (int)(k->over[i] / 8);
        const uint8_t at = heat(step);
        const int j = i ? i - 1 : i;
        for (int d = 0; d < 2; d++) ls_ink_line(PX(j) + d, PY(j), PX(i) + d, PY(i), at, 2 + (step > 4 ? 4 : step), 0);
    }
    ls_ink_flush(sf, tui_rect_make(0, -1, 0, 0));
    put(sf, in, in.x + PX(0) / 2, in.y + PY(0) / 4, "o", WHITE);
    #undef PX
    #undef PY
    fk_right(sf, in, in.x + in.w, in.y, RED, "N ^");
    fk_scale(sf, in, in.x, in.y + in.h - 1, in.w / 3, per * 2, FK_A(TUI_CYAN));
}

/* Nothing walked yet: the last survey on the card, else the ground round
   you as the cells it would be cut into. */
static void rest(tui_surface *sf, tui_rect in)
{
    char t[80], a[24], b[24];
    const saved_t *k = NULL;
    for (int i = 0; i < s_nsaved && !k; i++) if (s_saved[i].read && !s_saved[i].bad) k = &s_saved[i];
    if (k) {
        sketch(sf, tui_rect_make(in.x, in.y + 2, in.w, in.h - 2), k);
        day_text(k->start, a, sizeof(a));
        fk_put(sf, in, in.x, in.y, WHITE, "LAST SURVEY  %s", a);
        snprintf(t, sizeof(t), "%s", k->plan);
        if (in.w >= 44) fk_right(sf, in, in.x + in.w, in.y, CYAN, t);
        fk_put(sf, in, in.x, in.y + 1, LS_ATTR_DIM, in.w < 30 ? "%s  %s" : "%s  %s  %lu rows", fk_dist(k->dist_m, a, sizeof(a)), fk_span(k->secs, b, sizeof(b)), (unsigned long)k->rows);
        return;
    }
    const float asp = fk_dot_aspect();
    const int W = in.w * 2, H = (in.h - 1) * 4, cell = 12;
    ls_ink_keep(in);
    if (ls_ink_begin_braille(tui_rect_make(in.x, in.y, in.w, in.h - 1))) {
        ls_ink_set_tint(0);
        for (int i = -W / cell; i <= W / cell; i++) ls_ink_line(W / 2 + cell / 2 + i * cell, 0, W / 2 + cell / 2 + i * cell, H, LS_ATTR_FAINT, 1, -2);
        const float cy = cell * asp;
        for (int i = -(int)(H / cy); i <= (int)(H / cy); i++) { const int y = H / 2 + (int)((i + 0.5f) * cy); ls_ink_line(0, y, W, y, LS_ATTR_FAINT, 1, -2); }
        ls_ink_flush(sf, tui_rect_make(0, -1, 0, 0));
    }
    double la, lo;
    const bool here = me_at(&la, &lo);
    put(sf, in, in.x + in.w / 2, in.y + in.h / 2, "@", here ? WHITE : LS_ATTR_DIM);
    if (here) snprintf(t, sizeof(t), in.w < 25 ? "%.4f %c %.4f %c" : " %.5f %c  %.5f %c ", fabs(la), la < 0 ? 'S' : 'N', fabs(lo), lo < 0 ? 'W' : 'E');
    else {
        EXT_RAM_BSS_ATTR static ls_gps_state_t gs;
        ls_gps_get(&gs);
        snprintf(t, sizeof(t), gs.alive ? " no position, %u satellites " : in.w < 26 ? " no GPS data " : " no position, no GPS data ", (unsigned)gs.sats_tracked);
    }
    fk_mid(sf, in, in.y + in.h / 2 + 2, here ? GREEN : YELLOW, t);
    snprintf(t, sizeof(t), " no surveys saved ");
    fk_mid(sf, in, in.y + in.h / 2 - 2, WHITE, t);
    fk_scale(sf, in, in.x, in.y + in.h - 1, in.w / 3, s_set.cell_m * 2 / cell, FK_A(TUI_CYAN));
    snprintf(t, sizeof(t), "cells of %s", fk_len(s_set.cell_m, a, sizeof(a)));
    fk_right(sf, in, in.x + in.w, in.y + in.h - 1, LS_ATTR_DIM, t);
}

#define WX 72
#define WY 64
#define REACH 3
EXT_RAM_BSS_ATTR static float s_wv[WX * WY], s_ww[WX * WY];
EXT_RAM_BSS_ATTR static uint8_t s_wn[WX * WY];

static uint8_t change_hue(float d)
{
    return d >= 12 ? RED : d >= LS_RFS_CHANGE_DB ? YELLOW : d <= -12 ? BLUE : d <= -LS_RFS_CHANGE_DB ? CYAN : LS_ATTR_DIM;
}

/* The two surveys' difference, worked out again when either has changed.
   The grid is locked. */
static void change_step(const ls_rfs_grid_t *g, int ch, ls_rfs_metric_t m)
{
    static uint32_t serial; static int was_ch, was_m; static char was[40];
    if (!s_then.want || !s_then.ready) { s_change_ok = false; was[0] = 0; return; }
    if (!strcmp(was, s_then.file) && serial == g->serial && was_ch == ch && was_m == (int)m) return;
    int map[LS_RFS_CH_MAX];
    for (int i = 0; i < LS_RFS_CH_MAX; i++) map[i] = i < g->nch ? ls_rfs_look_same_channel(&s_v.ch[i], s_then.hdr.ch, s_then.hdr.nch) : -1;
    s_change_ok = ls_rfs_look_change(g, s_then.g, map, ch, m, s_delta, &s_change);
    serial = g->serial; was_ch = ch; was_m = m;
    snprintf(was, sizeof(was), "%s", s_then.file);
}

static void field(tui_surface *sf, tui_rect a)
{
    char t[80], u[24];
    int ch; ls_rfs_metric_t m; ls_rfs_shown(&ch, &m);
    const ls_rfs_grid_t *g = ls_rfs_grid_lock();
    change_step(g, ch, m);
    const bool cmp = s_then.want && s_then.ready;
    const char *lab = ch >= 0 && ch < chan_count() ? chans()[ch].label : "EVERY CHANNEL";
    if (cmp) snprintf(t, sizeof(t), a.w < 40 ? " CHANGE " : " WHAT CHANGED  %.12s ", lab);
    else snprintf(t, sizeof(t), a.w < 40 ? " %s %.8s " : " %s  %s ", METRICS[m], a.w < 40 && ch < 0 ? "ALL" : lab);
    const tui_rect in = fk_glass(sf, a, t);
    s_heat = in;
    s_way = tui_rect_make(0, 0, 0, 0);
    if (in.w < 10 || in.h < 5) { ls_rfs_grid_unlock(); return; }
    char app[24];
    const bool held = held_sdr(app, sizeof(app));
    if (!g->count) {
        ls_rfs_grid_unlock();
        if (!live()) { rest(sf, in); return; }
        rest(sf, in);
        const int y = in.y + in.h * 2 / 3;
        if (held) { snprintf(t, sizeof(t), "RADIOS: STOP %.10s", app); way_key(sf, in, y, t, false); }
        else if (!s_v.where_ok) way_key(sf, in, y, "GPS: WATCH THE FIX", true);
        return;
    }
    float lo = 0, hi = 0;
    const bool any = ls_rfs_grid_range(g, ch, m, &lo, &hi);
    if (m == LS_RFS_OCC) { lo = 0; hi = 100; }
    else if (hi - lo < 12) lo = hi - 12;
    ls_rfs_cover_t cv;
    ls_rfs_look_cover(g, &cv);
    double mla, mlo;
    int px = 0, py = 0;
    const bool me = me_at(&mla, &mlo) && ls_rfs_look_cell(g, mla, mlo, &px, &py);
    /* You are kept in the picture when you are near the walk, not from a mile off. */
    const bool near = me && px >= cv.x0 - 12 && px <= cv.x1 + 12 && py >= cv.y0 - 12 && py <= cv.y1 + 12;
    int bx0 = cv.x0, bx1 = cv.x1, by0 = cv.y0, by1 = cv.y1;
    if (near) { if (px < bx0) bx0 = px; if (px > bx1) bx1 = px; if (py < by0) by0 = py; if (py > by1) by1 = py; }
    const float asp = fk_dot_aspect();
    const int W = in.w * 2, H = (in.h - 1) * 4;
    float kx = fminf(W / (bx1 - bx0 + 1.8f), H / ((by1 - by0 + 1.8f) * asp));
    float cx = (bx0 + bx1 + 1) / 2.0f, cy = (by0 + by1 + 1) / 2.0f;
    if (kx > 30) kx = 30;
    if (kx < 3) { kx = 3; if (near) { cx = px + 0.5f; cy = py + 0.5f; } }
    const float ky = kx * asp;
    #define DX(fx) ((int)floorf(((fx) - cx) * kx + W / 2.0f))
    #define DY(fy) ((int)floorf((cy - (fy)) * ky + H / 2.0f))
    int cols = (int)(W / kx) + 2, rows = (int)(H / ky) + 2;
    if (cols > WX) cols = WX;
    if (rows > WY) rows = WY;
    const int x0 = (int)floorf(cx - W / 2.0f / kx), y0 = (int)floorf(cy - H / 2.0f / ky);
    static uint32_t w_serial; static int w_key[6]; static bool w_any;
    const int key[6] = { x0, y0, cols, rows, ch, (int)m };
    if (!w_any || w_serial != g->serial || memcmp(key, w_key, sizeof(key))) {
        ls_rfs_look_window(g, x0, y0, cols, rows, ch, m, REACH, s_wv, s_ww, s_wn);
        w_any = true; w_serial = g->serial; memcpy(w_key, key, sizeof(key));
    }
    double tl[1], tn[1];
    int nx = 0, ny = 0;
    const bool fresh = live() && ls_rfs_track(tl, tn, 1) > 0 && ls_fresh(&s_row_fresh, s_v.rows, 900) > 96 && ls_rfs_look_cell(g, tl[0], tn[0], &nx, &ny);
    ls_ink_keep(in);
    if (!ls_ink_begin_braille(tui_rect_make(in.x, in.y, in.w, in.h - 1))) { ls_rfs_grid_unlock(); return; }
    ls_ink_set_tint(0);
    const int gap = kx >= 7 ? 1 : 0;
    for (int r = 0; r < rows; r++)
        for (int c = 0; c < cols; c++) {
            const int i = r * cols + c, X0 = DX(x0 + c), X1 = DX(x0 + c + 1) - gap, Y0 = DY(y0 + r + 1), Y1 = DY(y0 + r) - gap;
            const int n = s_wn[i];
            uint8_t at;
            int lit = 5;
            bool solid = n == LS_RFS_WALKED;
            if (cmp) {
                const int k = ls_rfs_grid_find(g, x0 + c, y0 + r);
                if (k < 0) continue;
                solid = s_change_ok && isfinite(s_delta[k]);
                at = solid ? change_hue(s_delta[k]) : LS_ATTR_FAINT;
            } else {
                if (!any || (!solid && (n < 2 || !s_between))) continue;
                const int step = ls_rfmap_step(s_wv[i], lo, hi);
                if (solid) lit = step;
                at = solid ? fresh && x0 + c == nx && y0 + r == ny ? WHITE : heat(step) : FK_A(ls_rfmap_hue(step) & 7);
            }
            for (int y = Y0 < 0 ? 0 : Y0; y < Y1 && y < H; y++)
                for (int x = X0 < 0 ? 0 : X0; x < X1 && x < W; x++)
                    if (solid ? stipple(x, y, lit) : !(x & 1) && !(y & 1)) ls_ink_dot(x, y, at, solid ? 2 : 1);
        }
    /* The walk, and the loudest cell. */
    EXT_RAM_BSS_ATTR static double lat[LS_RFS_TRACK], lon[LS_RFS_TRACK];
    const int n = ls_rfs_track(lat, lon, LS_RFS_TRACK);
    const double cell = g->cell_m, mlon = g->m_per_deg_lon, la0 = g->lat0, lo0 = g->lon0;
    float top = 0;
    const int best = cmp ? s_change_ok ? fabsf(s_change.most) >= fabsf(s_change.least) ? s_change.most_cell : s_change.least_cell : -1
                         : ls_rfs_look_best(g, ch, m, &top);
    int bx = 0, by = 0;
    if (best >= 0) { bx = g->cell[best].ix; by = g->cell[best].iy; }
    ls_rfs_grid_unlock();
    int lx = 0, ly = 0;
    /* Where cells are small the walk would cover their colour; the cells show it. */
    for (int i = 0; i < n && ky >= 10; i++) {
        const int x = DX((float)((lon[i] - lo0) * mlon / cell)), y = DY((float)((lat[i] - la0) * M_PER_DEG_LAT / cell));
        if (i && (x != lx || y != ly)) ls_ink_line(lx, ly, x, y, MAGENTA, 3, -2);
        lx = x; ly = y;
    }
    ls_ink_flush(sf, tui_rect_make(0, -1, 0, 0));
    if (best >= 0) {
        const int x = DX(bx + 0.5f) / 2, y = DY(by + 0.5f) / 4;
        if (cmp) snprintf(t, sizeof(t), "%+.0f", s_delta[best]);
        else snprintf(t, sizeof(t), "%.0f", top);
        const int w = (int)strlen(t);
        if (x >= 0 && x < in.w && y >= 0 && y < in.h - 1) put(sf, in, in.x + (x + w > in.w ? in.w - w : x), in.y + y, t, TUI_ATTR(TUI_BLACK, TUI_WHITE | TUI_BRIGHT));
    }
    if (near) {
        const int x = DX(px + 0.5f) / 2, y = DY(py + 0.5f) / 4;
        if (x >= 0 && x < in.w && y >= 0 && y < in.h - 1) put(sf, in, in.x + x, in.y + y, "@", TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_MAGENTA));
    }
    #undef DX
    #undef DY
    fk_right(sf, in, in.x + in.w, in.y, RED, "N ^");
    const int foot = in.y + in.h - 1;
    /* On the square glass the colours keep the row's right end: the scale stays short of them. */
    const bool tight = in.w < 30;
    fk_scale(sf, in, in.x, foot, tight ? in.w - 17 : in.w / 4 < 8 ? 8 : in.w / 4, cell / kx * 2, FK_A(TUI_CYAN));
    if (cmp) {
        int x = in.x + in.w - (in.w >= 40 ? 21 : 9);
        if (in.w >= 40) x += fk_put(sf, in, x, foot, LS_ATTR_DIM, "quieter ");
        static const float D[5] = { -20, -8, 0, 8, 20 };
        for (int i = 0; i < 5; i++) tui_put_char(sf, in, x++, foot, "#+.+#"[i], change_hue(D[i]));
        if (in.w >= 40) put(sf, in, x, foot, " louder", LS_ATTR_DIM);
    } else {
        if (tight) t[0] = 0; else snprintf(t, sizeof(t), "%.0f", lo);
        snprintf(u, sizeof(u), in.w >= 40 ? " %.0f %s" : " %.0f", hi, unit(m));
        int x = in.x + in.w - (int)strlen(t) - (int)strlen(u) - 6;
        put(sf, in, x, foot, t, LS_ATTR_DIM);
        x += (int)strlen(t) + 1;
        for (int i = 0; i < 5; i++) tui_put_char(sf, in, x++, foot, ls_rfmap_glyph(i), heat(i));
        put(sf, in, x, foot, u, LS_ATTR_DIM);
    }
    if (held) { snprintf(t, sizeof(t), "RADIOS: STOP %.10s", app); way_key(sf, in, in.y + in.h * 2 / 3, t, false); }
}

/* What one pass of the plan will be, before there has been one. */
static void pass_facts(tui_surface *sf, tui_rect in, int y)
{
    char b[24];
    const ls_rfs_plan_t *p = &s_set.plan;
    if (p->n < 1) return;
    const bool wide = in.w >= 30;
    struct { const char *k; char v[32]; } f[5] = { { "PLAN", "" }, { "SPAN", "" }, { "ON EACH", "" }, { "BUSY AT", "" }, { "READING", "" } };
    snprintf(f[0].v, sizeof(f[0].v), wide ? "%d channels" : "%d ch", p->n);
    snprintf(f[1].v, sizeof(f[1].v), wide ? "%.4f to %.4f MHz" : "%.0f-%.0f", p->ch[0].hz / 1e6, p->ch[p->n - 1].hz / 1e6);
    snprintf(f[2].v, sizeof(f[2].v), "%u ms", (unsigned)s_set.dwell_ms);
    snprintf(f[3].v, sizeof(f[3].v), wide ? "%.0f dB over its floor" : "+%.0f dB", s_set.threshold_db);
    if (s_set.step_m > 0) snprintf(f[4].v, sizeof(f[4].v), wide ? "every %s walked" : "%s", fk_len(s_set.step_m, b, sizeof(b)));
    else snprintf(f[4].v, sizeof(f[4].v), "every pass");
    for (int i = 0; i < 5 && y + i < in.y + in.h; i++) {
        fk_put(sf, in, in.x, y + i, LS_ATTR_DIM, "%s", f[i].k);
        fk_put(sf, in, in.x + 8, y + i, i == 1 ? CYAN : WHITE, "%s", f[i].v);
    }
}

/* The ground in figures; with two surveys, what changed between them. */
static void ground(tui_surface *sf, tui_rect a)
{
    char t[80], b[32], c[32];
    int ch; ls_rfs_metric_t m; ls_rfs_shown(&ch, &m);
    ls_rfs_cover_t cv;
    const ls_rfs_grid_t *g = ls_rfs_grid_lock();
    const bool have = ls_rfs_look_cover(g, &cv), cmp = s_then.want && s_then.ready;
    const float cell = g->cell_m;
    float top = 0;
    const int best = have ? ls_rfs_look_best(g, ch, m, &top) : -1;
    double la = NAN, lo = NAN, qa = NAN, qo = NAN;
    if (best >= 0) ls_rfs_grid_centre(g, best, &la, &lo);
    if (cmp && s_change_ok) { ls_rfs_grid_centre(g, s_change.most_cell, &la, &lo); ls_rfs_grid_centre(g, s_change.least_cell, &qa, &qo); }
    char lab[LS_RFS_LABEL + 1] = "";
    if (best >= 0 && ch < 0) {
        float v;
        for (int i = 0; i < g->nch; i++) if (ls_rfs_grid_value(g, best, i, m, &v) && v >= top) { snprintf(lab, sizeof(lab), "%s", s_v.ch[i].label); break; }
    }
    ls_rfs_grid_unlock();
    const tui_rect in = fk_glass(sf, a, cmp ? a.w < 34 ? " CHANGE " : " SINCE THE SAVED SURVEY " : a.w < 26 ? " GROUND " : " GROUND COVERED ");
    if (cmp) {
        if (!s_change_ok) { fk_put(sf, in, in.x, in.y, WHITE, "%s", ls_fit(in.w, "No cell was walked in both", "none in both")); fk_put(sf, in, in.x, in.y + 1, LS_ATTR_DIM, "%.*s", in.w, s_then.file); return; }
        snprintf(t, sizeof(t), "%+.1f", s_change.mean);
        const uint8_t at = change_hue(s_change.mean) == LS_ATTR_DIM ? WHITE : change_hue(s_change.mean);
        const int x = fk_big(sf, in, in.x, in.y, t, at) + 1;
        fk_put(sf, in, x, in.y + 2, LS_ATTR_DIM, "dB");
        const int col = in.w >= 40 ? x + 5 : in.x, y = in.w >= 40 ? in.y : in.y + 3;
        fk_put(sf, in, col, y, WHITE, "%d cell%s in both", s_change.common, s_change.common == 1 ? "" : "s");
        fk_put(sf, in, col, y + 1, YELLOW, "%d louder", s_change.louder);
        fk_put(sf, in, col, y + 2, CYAN, "%d quieter", s_change.quieter);
        for (int k = 0; k < 2; k++) {
            const float d = k ? s_change.least : s_change.most;
            const bool w = from_me(k ? qa : la, k ? qo : lo, b, sizeof(b));
            fk_put(sf, in, in.x, y + (in.w >= 40 ? 4 : 3) + k, change_hue(d) == LS_ATTR_DIM ? WHITE : change_hue(d), "%+.0f dB  %s", d, w ? b : "");
        }
        return;
    }
    const bool imp = ls_units_imperial();
    const double big = have ? imp ? cv.area_m2 / 4046.86 : cv.area_m2 / 10000 : 0;
    snprintf(t, sizeof(t), big < 10 ? "%.2f" : big < 100 ? "%.1f" : "%.0f", big);
    const int x = fk_big(sf, in, in.x, in.y, t, have ? GREEN : LS_ATTR_DIM) + 1;
    fk_put(sf, in, x, in.y + 2, LS_ATTR_DIM, imp ? "acres" : "ha");
    const bool roomy = in.w >= 40;
    const int col = roomy ? in.x + in.w / 2 : in.x;
    int y = roomy ? in.y : in.y + 3;
    fk_put(sf, in, col, y, WHITE, roomy ? "%s walked" : "%s", fk_dist(s_v.walked_m, b, sizeof(b)));
    if (roomy) fk_right(sf, in, in.x + in.w, y, CYAN, fk_span(s_v.elapsed_s, c, sizeof(c)));
    else if (in.w >= 16) fk_right(sf, in, in.x + in.w, y, CYAN, fk_span(s_v.elapsed_s, c, sizeof(c)));
    if (have) {
        fk_put(sf, in, col, y + 1, LS_ATTR_DIM, roomy ? "%d cells of %s" : "%d cells", cv.cells, fk_len(cell, b, sizeof(b)));
        fk_put(sf, in, col, y + 2, LS_ATTR_DIM, roomy ? "%d%% of the box walked" : "%d%% of box", cv.percent);
    }
    y = roomy ? in.y + 4 : y + 4;
    if (!have && !live()) {
        if (roomy) {
            fk_put(sf, in, col, in.y + 1, LS_ATTR_DIM, "cells of %s", fk_len(s_set.cell_m, b, sizeof(b)));
            fk_put(sf, in, col, in.y + 2, LS_ATTR_DIM, s_set.step_m > 0 ? "a reading every %s" : "a reading every pass%.0s", fk_len(s_set.step_m, b, sizeof(b)));
            fk_put(sf, in, in.x, y, LS_ATTR_DIM, "busy is %.0f dB over a channel's floor", s_set.threshold_db);
            fk_put(sf, in, in.x, y + 1, LS_ATTR_DIM, "%u ms on each of %d channels", (unsigned)s_set.dwell_ms, s_set.plan.n);
        } else {
            fk_put(sf, in, in.x, y - 2, LS_ATTR_DIM, "%s cells", fk_len(s_set.cell_m, b, sizeof(b)));
            pass_facts(sf, in, y);
        }
        return;
    }
    if (best >= 0) {
        fk_put(sf, in, in.x, y, YELLOW, roomy ? "%s %.0f %s %s" : "%.0s%.0f %s %s", m == LS_RFS_OCC ? "BUSIEST" : "LOUDEST", top, unit(m), lab);
        if (from_me(la, lo, b, sizeof(b))) { if (roomy) fk_right(sf, in, in.x + in.w, y, WHITE, b); else fk_put(sf, in, in.x, y + 1, WHITE, "%s", b); }
    }
    uint64_t hits = 0, all = 0;
    for (int i = 0; i < s_v.nch; i++) if (ch < 0 || i == ch) { hits += s_v.busy_hits[i]; all += s_v.valid_samples[i]; }
    if (all && roomy) {
        fk_put(sf, in, in.x, y + 1, LS_ATTR_DIM, "busy %.1f%% of %llu looks", 100.0 * hits / all, (unsigned long long)all);
        if (s_v.waiting) { snprintf(t, sizeof(t), "%lu with no position", (unsigned long)s_v.waiting); fk_right(sf, in, in.x + in.w, y + 1, LS_ATTR_DIM, t); }
    } else if (all) fk_put(sf, in, in.x, y + 2, LS_ATTR_DIM, "busy %.0f%%", 100.0 * hits / all);
}

/* The scale the channels are drawn on: the quietest floor to the loudest. */
static void span(float *lo, float *hi)
{
    *lo = INFINITY; *hi = -INFINITY;
    for (int i = 0; i < s_v.nch && measured(); i++) {
        if (isfinite(s_v.floor[i]) && s_v.floor[i] < *lo) *lo = s_v.floor[i];
        if (isfinite(s_v.level[i]) && s_v.level[i] > *hi) *hi = s_v.level[i];
    }
    if (!isfinite(*lo) || !isfinite(*hi)) { *lo = -120; *hi = -40; }
    *lo -= 3;
    if (*hi - *lo < 30) *hi = *lo + 30;
}

/* A channel whose name says more than its frequency. */
static bool named(const ls_rfs_ch_t *c)
{
    return fabs(strtod(c->label, NULL) - c->hz / 1e6) > 0.0011;
}

/* Every channel as a column: dim up to its floor, in heat above it. Before a
   pass, the plan as it will be listened to. */
static void strip(tui_surface *sf, tui_rect a)
{
    int ch; ls_rfs_metric_t m; ls_rfs_shown(&ch, &m);
    const int nch = chan_count();
    const ls_rfs_ch_t *cs = chans();
    char t[64];
    if (ch >= 0 && ch < nch) { if (named(&cs[ch])) snprintf(t, sizeof(t), " %s  %.4f MHz ", cs[ch].label, cs[ch].hz / 1e6); else snprintf(t, sizeof(t), " %.4f MHz ", cs[ch].hz / 1e6); }
    else snprintf(t, sizeof(t), a.w < 34 ? " %d CHANNELS " : measured() ? " %d CHANNELS, LEVEL NOW " : " %d CHANNELS TO LISTEN TO ", nch);
    const tui_rect in = fk_glass(sf, a, t);
    s_strip = in;
    s_strip_pitch = 0;
    if (nch < 1 || in.h < 3) return;
    if (!measured()) {
        /* what it will listen to: each channel, how wide, and where in the plan's span it lies */
        const int wide = nch > in.h && in.w >= 44 ? 2 : 1, per = in.h, cw = in.w / wide;
        const double f0 = cs[0].hz, f1 = cs[nch - 1].hz;
        for (int i = 0; i < nch && i < wide * per; i++) {
            const int x = in.x + (i / per) * cw, y = in.y + i % per;
            int e = x + fk_put(sf, in, x, y, WHITE, named(&cs[i]) && cw >= 30 ? "%-8s %.4f" : "%.0s%.4f", cs[i].label, cs[i].hz / 1e6) + 2;
            if (cw >= 22) e += fk_put(sf, in, e, y, LS_ATTR_DIM, "%5.1f kHz", cs[i].bw_hz / 1e3) + 2;
            const int rw = x + cw - e - (wide > 1);
            if (rw < 8) continue;
            tui_hline(sf, in, e, y, rw, '-', LS_ATTR_FAINT);
            tui_put_char(sf, in, e + (f1 > f0 ? (int)((cs[i].hz - f0) / (f1 - f0) * (rw - 1)) : rw / 2), y, 'o', CYAN);
        }
        return;
    }
    const int bars = in.h - 1;
    s_strip_pitch = in.w / nch > 9 ? 9 : in.w / nch < 1 ? 1 : in.w / nch;
    s_strip_x0 = in.x + (in.w - s_strip_pitch * nch) / 2;
    float lo, hi;
    span(&lo, &hi);
    ls_ink_keep(in);
    for (int i = 0; i < nch; i++) {
        const int x = s_strip_x0 + i * s_strip_pitch, w = s_strip_pitch > 2 ? s_strip_pitch - 1 : 1;
        const float lv = s_v.level[i], fl = s_v.floor[i];
        const int up = isfinite(lv) ? 1 + (int)((lv - lo) / (hi - lo) * (bars * 4 - 1)) : 0;
        const int fd = isfinite(fl) ? 1 + (int)((fl - lo) / (hi - lo) * (bars * 4 - 1)) : 0;
        const bool busy = (s_v.occ >> i) & 1;
        for (int r = 0; r < bars; r++) {
            const int base = (bars - 1 - r) * 4, k = up - base;
            if (k <= 0) continue;
            const uint8_t bits = (uint8_t)(ls_braille_column(k > 4 ? 4u : (unsigned)k, 0) | ls_braille_column(k > 4 ? 4u : (unsigned)k, 1));
            const uint8_t at = base + 2 <= fd ? FK_A(TUI_CYAN) : busy ? heat((int)((lv - fl) / 8)) : CYAN;
            for (int c = 0; c < w; c++) ls_braille_put(sf, in, x + c, in.y + r, (int16_t)(0x2800 | bits), at);
        }
        if (s_strip_pitch >= 4) snprintf(t, sizeof(t), "%.*s", s_strip_pitch - 1, cs[i].label);
        else snprintf(t, sizeof(t), "%c", i < 10 ? '0' + i : 'A' + i - 10);
        put(sf, in, x, in.y + bars, t, i == ch ? TUI_ATTR(TUI_BLACK, TUI_CYAN | TUI_BRIGHT) : busy ? WHITE : LS_ATTR_DIM);
    }
    if (ch >= 0 && ch < nch && isfinite(s_v.level[ch])) snprintf(t, sizeof(t), "%.0f %s", s_v.level[ch], s_v.unit);
    else snprintf(t, sizeof(t), "%.0f", hi);
    fk_right(sf, in, in.x + in.w, in.y, WHITE, t);
}

/* ---- CHANNELS -------------------------------------------------------------- */

static tui_rect s_list;
static int s_list_top, s_list_fit;
static ls_slide_pick_t s_list_drag, s_saved_drag;
static void list(tui_surface *sf, tui_rect a)
{
    int ch; ls_rfs_metric_t m; ls_rfs_shown(&ch, &m);
    const int nch = chan_count();
    const ls_rfs_ch_t *cs = chans();
    const tui_rect in = fk_glass(sf, a, a.w < 34 ? " CHANNELS " : " LEVEL NOW, FLOOR AND WHERE IT WAS LOUDEST ");
    s_list = tui_rect_make(in.x, in.y + 1, in.w, in.h - 1);
    s_list_fit = (in.h - 1) / 2;
    if (ls_slide_view(&s_list_drag, tui_rect_make(in.x, in.y + 1, in.w, s_list_fit * 2), 2, &s_list_top, nch, s_list_fit, &ch)) ls_rfs_show(ch, m);
    float lo, hi;
    span(&lo, &hi);
    char t[64], b[32];
    fk_put(sf, in, in.x, in.y, ch < 0 ? TUI_ATTR(TUI_BLACK, TUI_CYAN | TUI_BRIGHT) : CYAN, " EVERY CHANNEL ");
    if (in.w >= 40) { snprintf(t, sizeof(t), "%.0f to %.0f %s", lo, hi, unit(LS_RFS_MAX)); if (measured()) fk_right(sf, in, in.x + in.w, in.y, LS_ATTR_DIM, t); }
    ls_ink_keep(tui_rect_make(in.x, in.y + 1, in.w, in.h - 1));
    for (int r = 0; r < s_list_fit && s_list_top + r < nch; r++) {
        const int i = s_list_top + r, y = in.y + 1 + r * 2;
        const bool on = i == ch, data = measured() && isfinite(s_v.level[i]), busy = data && ((s_v.occ >> i) & 1);
        if (on) tui_fill(sf, tui_rect_make(in.x, y, in.w, 1), ' ', TUI_ATTR(TUI_BLACK, TUI_CYAN));
        const uint8_t hi_at = on ? TUI_ATTR(TUI_BLACK, TUI_CYAN) : WHITE, lo_at = on ? hi_at : LS_ATTR_DIM;
        fk_put(sf, in, in.x + 1, y, hi_at, "%-8s", cs[i].label);
        if (in.w >= 34 && named(&cs[i])) fk_put(sf, in, in.x + 10, y, lo_at, "%.4f", cs[i].hz / 1e6);
        else if (in.w >= 34) fk_put(sf, in, in.x + 10, y, lo_at, "%.1f kHz", cs[i].bw_hz / 1e3);
        if (data) snprintf(t, sizeof(t), "%.0f", s_v.level[i]);
        else snprintf(t, sizeof(t), in.w >= 34 ? "%.1f kHz wide" : "%.1f kHz", cs[i].bw_hz / 1e3);
        const uint32_t looks = data ? s_v.valid_samples[i] : 0;
        if (looks && in.w >= 34) { snprintf(b, sizeof(b), "%.0f%% busy", 100.0 * s_v.busy_hits[i] / looks); fk_right(sf, in, in.x + in.w - 1, y, lo_at, b); fk_right(sf, in, in.x + in.w - 12, y, on ? hi_at : busy ? RED : WHITE, t); }
        else fk_right(sf, in, in.x + in.w - 1, y, on ? hi_at : busy ? RED : data ? WHITE : LS_ATTR_DIM, t);
        /* the meter: the floor in dots, what stands over it in heat, the most it ever was as a mark */
        float top = 0;
        double la = 0, lon = 0;
        const ls_rfs_grid_t *g = ls_rfs_grid_lock();
        const int best = measured() ? ls_rfs_look_best(g, i, LS_RFS_MAX, &top) : -1;
        if (best >= 0) ls_rfs_grid_centre(g, best, &la, &lon);
        ls_rfs_grid_unlock();
        const int mw = in.w >= 34 ? in.w - 20 : in.w - 1;
        if (data) {
            const int f = (int)((s_v.floor[i] - lo) / (hi - lo) * mw), l = (int)((s_v.level[i] - lo) / (hi - lo) * mw), p = (int)((top - lo) / (hi - lo) * mw);
            for (int c = 0; c < mw; c++)
                tui_put_char(sf, in, in.x + 1 + c, y + 1, best >= 0 && c == (p >= mw ? mw - 1 : p) ? '|' : c < f && c <= l ? ':' : c <= l ? '=' : '-',
                             best >= 0 && c == (p >= mw ? mw - 1 : p) ? WHITE : c < f && c <= l ? FK_A(TUI_CYAN) : c <= l ? heat((int)((s_v.level[i] - s_v.floor[i]) / 8)) : LS_ATTR_FAINT);
        } else tui_hline(sf, in, in.x + 1, y + 1, mw, '-', LS_ATTR_FAINT);
        if (best >= 0 && in.w >= 34) { if (from_me(la, lon, b, sizeof(b))) snprintf(t, sizeof(t), "%.0f %s", top, b); else snprintf(t, sizeof(t), "%.0f at most", top); fk_right(sf, in, in.x + in.w - 1, y + 1, YELLOW, t); }
    }
    if (s_list_top > 0) fk_right(sf, a, a.x + a.w - 3, a.y, CYAN, " ^ ");
    if (s_list_top + s_list_fit < nch) { snprintf(t, sizeof(t), " %d more v ", nch - s_list_top - s_list_fit); fk_right(sf, a, a.x + a.w - 3, a.y + a.h - 1, CYAN, t); }
}

static int s_hist_ch;
static bool pass_get(void *p, int i, float *v)
{
    const int n = *(const int *)p, k = n - i;                    /* k passes back, 1 the newest */
    if (k > s_pn || k < 1) return false;
    const int8_t x = s_ps[(s_pat + PASSES - k) % PASSES][s_hist_ch];
    if (x == NOTHING) return false;
    *v = x;
    return true;
}
static uint16_t s_bin[64];

/* A walk that is over: the ground's level at each step of it. */
EXT_RAM_BSS_ATTR static struct { int n, ch; ls_rfs_metric_t m; uint32_t rows; float lo, hi, v[LS_RFS_TRACK]; } s_steps;
static bool step_get(void *p, int i, float *v)
{
    const int n = *(const int *)p, k = i * s_steps.n / n;
    *v = s_steps.v[k];
    return isfinite(*v);
}
static bool steps_read(int ch, ls_rfs_metric_t m)
{
    EXT_RAM_BSS_ATTR static double lat[LS_RFS_TRACK], lon[LS_RFS_TRACK];
    if (s_steps.n > 1 && s_steps.rows == s_v.rows && s_steps.ch == ch && s_steps.m == m) return true;
    const int n = ls_rfs_track(lat, lon, LS_RFS_TRACK);
    int got = 0;
    s_steps.n = n; s_steps.ch = ch; s_steps.m = m; s_steps.rows = s_v.rows; s_steps.lo = INFINITY; s_steps.hi = -INFINITY;
    const ls_rfs_grid_t *g = ls_rfs_grid_lock();
    for (int i = 0; i < n; i++) {
        int x, y;
        float v = NAN;
        const int c = ls_rfs_look_cell(g, lat[i], lon[i], &x, &y) ? ls_rfs_grid_find(g, x, y) : -1;
        if (c < 0 || !ls_rfs_grid_value(g, c, ch, m, &v)) v = NAN;
        s_steps.v[i] = v;
        if (isfinite(v)) { got++; if (v < s_steps.lo) s_steps.lo = v; if (v > s_steps.hi) s_steps.hi = v; }
    }
    ls_rfs_grid_unlock();
    if (got < 2) s_steps.n = 0;
    return got > 1;
}

/* The passes one after another: the chosen channel's level as a graph, or
   all of them as a waterfall, the newest on top. */
static void passes(tui_surface *sf, tui_rect a)
{
    int ch; ls_rfs_metric_t m; ls_rfs_shown(&ch, &m);
    const int nch = chan_count();
    char t[64], b[24];
    if (!live() && s_v.cells && steps_read(ch, m)) {
        const tui_rect in = fk_glass(sf, a, a.w < 26 ? " THE WALK " : " LEVEL ALONG THE WALK ");
        if (in.h < 2) return;
        int n = in.w * 2 < s_steps.n ? in.w * 2 : s_steps.n;
        const float lo = s_steps.hi - s_steps.lo < 12 ? s_steps.hi - 12 : s_steps.lo;
        fk_hills(sf, tui_rect_make(in.x, in.y, in.w, in.h - 1), step_get, &n, n, lo - 1, s_steps.hi, 0);
        fk_put(sf, in, in.x, in.y + in.h - 1, LS_ATTR_DIM, "%.0f to %.0f %s", s_steps.lo, s_steps.hi, unit(m));
        snprintf(t, sizeof(t), "start to end, %s", fk_dist(s_v.walked_m, b, sizeof(b)));
        if (in.w >= 38) fk_right(sf, in, in.x + in.w, in.y + in.h - 1, LS_ATTR_DIM, t);
        return;
    }
    const tui_rect in = fk_glass(sf, a, a.w < 26 ? " PASSES " : ch >= 0 ? " LEVEL, PASS BY PASS " : " OVER THE FLOOR, PASS BY PASS ");
    if (in.h < 2) return;
    if (s_pn < 1) {
        fk_put(sf, in, in.x, in.y, WHITE, "%s", ls_fit(in.w, "no pass seen since the app opened", "none seen yet"));
        pass_facts(sf, in, in.y + (in.h > 8 ? 2 : 1));
        return;
    }
    if (ch >= 0 && ch < nch) {
        int n = in.w * 2 > PASSES ? PASSES : in.w * 2;
        s_hist_ch = ch;
        float lo = INFINITY, hi = -INFINITY, v;
        for (int i = 0; i < n; i++) if (pass_get(&n, i, &v)) { if (v < lo) lo = v; if (v > hi) hi = v; }
        if (!isfinite(lo)) { fk_put(sf, in, in.x, in.y, LS_ATTR_DIM, "not reached yet"); return; }
        if (hi - lo < 12) lo = hi - 12;
        fk_hills(sf, tui_rect_make(in.x, in.y, in.w, in.h - 1), pass_get, &n, n, lo - 1, hi, 0);
        fk_put(sf, in, in.x, in.y + in.h - 1, LS_ATTR_DIM, "%.0f to %.0f %s", lo, hi, unit(LS_RFS_MAX));
        snprintf(t, sizeof(t), "%d pass%s", s_pn < n ? s_pn : n, s_pn == 1 ? "" : "es");
        if (in.w >= 34) fk_right(sf, in, in.x + in.w, in.y + in.h - 1, LS_ATTR_DIM, t);
        return;
    }
    const int rows = in.h - 1, pitch = in.w / (nch < 1 ? 1 : nch) < 1 ? 1 : in.w / (nch < 1 ? 1 : nch);
    const int x0 = in.x + (in.w - pitch * nch) / 2, w = pitch > 2 ? pitch - 1 : 1;
    for (int r = 0; r < rows && r < s_pn; r++)
        for (int i = 0; i < nch; i++) {
            const int8_t o = s_po[(s_pat + PASSES - 1 - r) % PASSES][i];
            if (o == NOTHING) continue;
            const int step = o < 3 ? -1 : o / 8;
            for (int c = 0; c < w; c++) tui_put_char(sf, in, x0 + i * pitch + c, in.y + r, step < 0 ? '.' : ls_rfmap_glyph(step), step < 0 ? LS_ATTR_FAINT : heat(step));
        }
    for (int i = 0; i < nch; i++) {
        if (pitch >= 4) snprintf(t, sizeof(t), "%.*s", pitch - 1, chans()[i].label);
        else snprintf(t, sizeof(t), "%c", i < 10 ? '0' + i : 'A' + i - 10);
        put(sf, in, x0 + i * pitch, in.y + rows, t, LS_ATTR_DIM);
    }
}
/* How the ground splits by level: how many cells stand at each. */
static void spread(tui_surface *sf, tui_rect a)
{
    int ch; ls_rfs_metric_t m; ls_rfs_shown(&ch, &m);
    char t[64];
    const tui_rect in = fk_glass(sf, a, a.w < 30 ? " THE GROUND " : " HOW MUCH GROUND AT EACH LEVEL ");
    if (in.h < 3) return;
    int n = in.w / 2;
    if (n > 64) n = 64;
    float lo = 0, hi = 0;
    const ls_rfs_grid_t *g = ls_rfs_grid_lock();
    const bool any = ls_rfs_grid_range(g, ch, m, &lo, &hi);
    if (m == LS_RFS_OCC) { lo = 0; hi = 100; } else if (hi - lo < 12) lo = hi - 12;
    const int cells = any ? ls_rfs_look_spread(g, ch, m, lo, hi, s_bin, n) : 0;
    ls_rfs_grid_unlock();
    if (!cells) {
        /* What the receiver is about to be asked for. */
        const int nch = chan_count();
        const ls_rfs_ch_t *cs = chans();
        const double f0 = (cs[0].hz - cs[0].bw_hz / 2.0) / 1e6, f1 = (cs[nch - 1].hz + cs[nch - 1].bw_hz / 2.0) / 1e6;
        fk_put(sf, in, in.x, in.y, WHITE, in.w >= 34 ? "%.3f to %.3f MHz" : "%.1f-%.1f", f0, f1);
        const int y = in.y + in.h / 2;
        tui_hline(sf, in, in.x, y + 1, in.w, '-', LS_ATTR_DIM);
        for (int i = 0; i < nch; i++) {
            const int x = in.x + (int)((cs[i].hz / 1e6 - f0) / (f1 - f0) * (in.w - 1));
            tui_put_char(sf, in, x, y, '|', CYAN);
            tui_put_char(sf, in, x, y + 1, '+', CYAN);
        }
        fk_put(sf, in, in.x, in.y + in.h - 1, LS_ATTR_DIM, "%d x %.1f kHz", nch, cs[0].bw_hz / 1e3);
        return;
    }
    int most = 1;
    for (int i = 0; i < n; i++) if (s_bin[i] > most) most = s_bin[i];
    const tui_rect r = tui_rect_make(in.x, in.y, in.w, in.h - 1);
    ls_ink_keep(r);
    for (int i = 0; i < n; i++) {
        const int up = s_bin[i] ? 1 + s_bin[i] * (r.h * 4 - 1) / most : 0;
        const uint8_t at = heat(i * 5 / n);
        for (int y = 0; y < r.h; y++) {
            const int k = up - (r.h - 1 - y) * 4;
            if (k <= 0) continue;
            const unsigned d = k > 4 ? 4u : (unsigned)k;
            for (int c = 0; c < 2; c++) ls_braille_put(sf, r, r.x + i * 2 + c, r.y + y, (int16_t)(0x2800 | ls_braille_column(d, 0) | (c ? 0 : ls_braille_column(d, 1))), at);
        }
    }
    fk_put(sf, in, in.x, in.y + in.h - 1, LS_ATTR_DIM, "%.0f", lo);
    snprintf(t, sizeof(t), "%.0f %s", hi, unit(m));
    fk_right(sf, in, in.x + in.w, in.y + in.h - 1, LS_ATTR_DIM, t);
    snprintf(t, sizeof(t), "most in one step: %d", most);
    if (in.w >= 44) fk_mid(sf, in, in.y + in.h - 1, LS_ATTR_DIM, t);
}

/* ---- SAVED ------------------------------------------------------------------- */

static tui_rect s_rows;
static int s_fit;
static const saved_t *chosen(void) { return s_sel >= 0 && s_sel < s_nsaved ? &s_saved[s_sel] : NULL; }
static bool usable(const saved_t *k) { return k && k->read && !k->bad; }
static void saved_list(tui_surface *sf, tui_rect a)
{
    char t[64], b[32], c[24];
    const tui_rect in = fk_glass(sf, a, " ON THE CARD ");
    s_fit = (in.h - 1) / 2;
    s_rows = tui_rect_make(in.x, in.y + 1, in.w, s_fit * 2);
    (void)ls_slide_view(&s_saved_drag, s_rows, 2, &s_top, s_nsaved, s_fit, &s_sel);
    float all = 0; uint32_t rows = 0;
    for (int i = 0; i < s_nsaved; i++) if (usable(&s_saved[i])) { all += s_saved[i].dist_m; rows += s_saved[i].rows; }
    if (s_nsaved) fk_put(sf, in, in.x, in.y, CYAN, in.w < 34 ? "%d  %s" : "%d survey%s  %s  %lu rows", s_nsaved, in.w < 34 ? fk_dist(all, b, sizeof(b)) : s_nsaved == 1 ? "" : "s", in.w < 34 ? "" : fk_dist(all, b, sizeof(b)), (unsigned long)rows);
    else {
        fk_put(sf, in, in.x, in.y, WHITE, "%s", ls_fit(in.w, "No saved surveys on the card yet", "none saved yet"));
        fk_put(sf, in, in.x, in.y + 1, LS_ATTR_DIM, "%lu rows on screen now", (unsigned long)s_v.rows);
    }
    for (int r = 0; r < s_fit && s_top + r < s_nsaved; r++) {
        const saved_t *k = &s_saved[s_top + r];
        const bool on = s_top + r == s_sel, under = s_then.want && !strcmp(s_then.file, k->file), shown = !strcmp(s_v.file, k->file);
        const tui_rect q = tui_rect_make(in.x, in.y + 1 + r * 2, in.w, 2);
        if (on) tui_fill(sf, q, ' ', TUI_ATTR(TUI_BLACK, TUI_GREEN));
        const uint8_t hi = on ? TUI_ATTR(TUI_BLACK, TUI_GREEN) : WHITE, lo = on ? hi : FK_A(TUI_CYAN);
        day_text(k->start, b, sizeof(b));
        fk_put(sf, q, q.x + 1, q.y, hi, "%s", k->read && !k->bad && k->start ? b : k->file);
        const char *flag = under ? "COMPARED" : shown ? live() ? "RECORDING" : "ON SCREEN" : "";
        if (q.w >= 30) fk_right(sf, q, q.x + q.w - 1, q.y, on ? hi : under ? YELLOW : GREEN, flag);
        if (!k->read) fk_put(sf, q, q.x + 1, q.y + 1, lo, live() ? "read once this survey stops" : "reading");
        else if (k->bad) fk_put(sf, q, q.x + 1, q.y + 1, lo, q.w < 21 ? "empty file" : "no rows in this file");
        else {
            fk_put(sf, q, q.x + 1, q.y + 1, lo, q.w >= 34 ? "%-12.12s  %s  %s" : "%.7s %s", k->plan, fk_dist(k->dist_m, b, sizeof(b)), fk_span(k->secs, c, sizeof(c)));
            snprintf(t, sizeof(t), "%.0f", k->top);
            if (q.w >= 34) fk_right(sf, q, q.x + q.w - 1, q.y + 1, on ? hi : YELLOW, t);
        }
    }
    if (s_top + s_fit < s_nsaved) { snprintf(t, sizeof(t), " %d more v ", s_nsaved - s_top - s_fit); fk_right(sf, a, a.x + a.w - 3, a.y + a.h - 1, GREEN, t); }
}
static void saved_one(tui_surface *sf, tui_rect a)
{
    char t[64], b[32];
    const saved_t *k = chosen();
    snprintf(t, sizeof(t), " %.30s ", k ? k->file : "NOTHING CHOSEN");
    const tui_rect in = fk_glass(sf, a, t);
    if (!usable(k)) { if (k) fk_mid(sf, in, in.y + in.h / 2, LS_ATTR_DIM, k->bad ? in.w < 20 ? "empty file" : "no rows in this file" : "not read yet"); return; }
    const int num = in.h >= 12 ? in.w >= 40 ? 6 : 5 : 0;
    sketch(sf, tui_rect_make(in.x, in.y, in.w, in.h - num), k);
    if (!num) return;
    const int y = in.y + in.h - num + 1, w = in.w / 3;
    if (in.w < 40) {
        fk_put(sf, in, in.x, y, CYAN, "%.*s", in.w, k->source);
        fk_put(sf, in, in.x, y + 1, WHITE, "%lu rows", (unsigned long)k->rows);
        fk_put(sf, in, in.x, y + 2, LS_ATTR_DIM, "%d channels", k->nch);
        fk_put(sf, in, in.x, y + 3, YELLOW, "%.0f %s", k->top, k->top_ch);
        return;
    }
    fk_value(sf, in, in.x, y, "RECEIVER", k->source, CYAN);
    snprintf(t, sizeof(t), "%d", k->nch); fk_value(sf, in, in.x + w, y, "CHANNELS", t, WHITE);
    snprintf(t, sizeof(t), "%lu", (unsigned long)k->rows); fk_value(sf, in, in.x + 2 * w, y, "ROWS", t, WHITE);
    snprintf(t, sizeof(t), "%.0f %s", k->top, k->top_ch); fk_value(sf, in, in.x, y + 3, "LOUDEST", t, YELLOW);
    fk_value(sf, in, in.x + w, y + 3, "CELLS OF", fk_len(k->cell_m, b, sizeof(b)), WHITE);
    snprintf(t, sizeof(t), "%.1f %s", k->secs ? fk_speed(k->dist_m / k->secs) : 0, fk_speed_unit()); fk_value(sf, in, in.x + 2 * w, y + 3, "PACE", t, GREEN);
}

/* ---- the frame --------------------------------------------------------------- */

#define KEYS 5
static bool s_narrow;                    /* keys too thin for their full words */
static int page_keys(ls_btn_t b[KEYS])
{
    static char src[16], plan[16];
    snprintf(src, sizeof(src), "%.9s", live() ? s_v.src_name : ls_rfs_src_name(s_set.src));
    snprintf(plan, sizeof(plan), "%.9s", live() ? s_v.plan : s_set.plan.name);
    ls_rfs_metric_t m; ls_rfs_shown(NULL, &m);
    int n = 0;
    if (s_page == PG_SAVED) {
        const saved_t *k = chosen();
        const bool ok = usable(k) && !s_v.busy, under = s_then.want;
        b[n++] = (ls_btn_t){ "OPEN", s_narrow ? "HEAT" : "on HEAT", 'e', false, !ok || live(), ok };
        b[n++] = (ls_btn_t){ s_narrow ? "DIFF" : "COMPARE", under ? "end" : s_narrow ? "now" : "with now", 'c', under, !under && (!ok || !s_v.cells || !strcmp(k->file, s_v.file)), false };
        b[n++] = (ls_btn_t){ "EXPORT", s_narrow ? "csv" : "csv, map", 'x', false, !ok || live(), false };
        b[n++] = (ls_btn_t){ "DELETE", NULL, 'd', false, !k || live() || s_busy, false };
    } else {
        b[n++] = (ls_btn_t){ s_v.busy ? "WAIT" : live() ? "STOP" : "START", s_v.replaying ? "replay" : "walk", 's', live(), s_v.busy, !live() };
        b[n++] = (ls_btn_t){ "RADIO", src, 'r', false, live(), false };
        b[n++] = (ls_btn_t){ "BAND", plan, 'b', false, live(), false };
        if (s_page == PG_HEAT) b[n++] = (ls_btn_t){ "MAP", "show it", 'm', false, false, false };
        else b[n++] = (ls_btn_t){ "SHOW", METRICS[m], 'v', false, false, false };
    }
    b[n++] = ls_opt_button(&C_ROOT);
    return n;
}

static void body(tui_surface *sf, tui_rect r)
{
    const bool wide = r.w >= 90, side = wide || r.h < 30;
    head(sf, tui_rect_make(r.x, r.y, r.w, 1));
    r.y++; r.h--;
    s_strip = s_list = s_rows = tui_rect_make(0, 0, 0, 0);
    s_way = s_heat = s_strip;
    if (s_page == PG_HEAT) {
        if (side) {
            const int w = wide ? r.w * 11 / 20 : r.w - 19;
            field(sf, tui_rect_make(r.x, r.y, w, r.h));
            const tui_rect q = tui_rect_make(r.x + w, r.y, r.w - w, r.h);
            const int gh = wide ? 8 : q.h >= 18 ? 12 : q.h;
            ground(sf, tui_rect_make(q.x, q.y, q.w, gh));
            if (q.h - gh > 4) strip(sf, tui_rect_make(q.x, q.y + gh, q.w, q.h - gh));
        } else {
            const int sh = r.h > 50 ? 11 : 8, gh = 8;
            field(sf, tui_rect_make(r.x, r.y, r.w, r.h - gh - sh));
            ground(sf, tui_rect_make(r.x, r.y + r.h - gh - sh, r.w, gh));
            strip(sf, tui_rect_make(r.x, r.y + r.h - sh, r.w, sh));
        }
    } else if (s_page == PG_CH) {
        const int nch = chan_count();
        if (side) {
            const int w = wide ? r.w / 2 : r.w - 19;
            list(sf, tui_rect_make(r.x, r.y, w, r.h));
            const tui_rect q = tui_rect_make(r.x + w, r.y, r.w - w, r.h);
            passes(sf, tui_rect_make(q.x, q.y, q.w, q.h / 2));
            spread(sf, tui_rect_make(q.x, q.y + q.h / 2, q.w, q.h - q.h / 2));
        } else {
            int lh = nch * 2 + 3;
            if (lh > r.h * 3 / 5) lh = r.h * 3 / 5;
            const int rest_h = r.h - lh;
            list(sf, tui_rect_make(r.x, r.y, r.w, lh));
            passes(sf, tui_rect_make(r.x, r.y + lh, r.w, rest_h / 2));
            spread(sf, tui_rect_make(r.x, r.y + lh + rest_h / 2, r.w, rest_h - rest_h / 2));
        }
    } else {
        if (side) {
            const int w = wide ? r.w * 9 / 20 : r.w / 2 + 2;
            saved_list(sf, tui_rect_make(r.x, r.y, w, r.h));
            saved_one(sf, tui_rect_make(r.x + w, r.y, r.w - w, r.h));
        } else {
            int lh = s_nsaved * 2 + 3;
            if (lh > r.h / 2) lh = r.h / 2;
            if (lh < 7) lh = 7;
            saved_list(sf, tui_rect_make(r.x, r.y, r.w, lh));
            saved_one(sf, tui_rect_make(r.x, r.y + lh, r.w, r.h - lh));
        }
    }
}
static const char *news(uint8_t *at)
{
    static char t[96];
    if (s_say[0] && esp_timer_get_time() - s_say_us < 6000000) { *at = WHITE; return s_say; }
    if (s_then.want && !s_then.ready) { *at = YELLOW; return "Reading the survey to compare with"; }
    if (s_v.status[0]) { *at = s_v.running ? GREEN : YELLOW; return s_v.status; }
    *at = LS_ATTR_DIM;
    if (s_v.file[0]) { snprintf(t, sizeof(t), "%lu rows in %s", (unsigned long)s_v.rows, s_v.file); return t; }
    snprintf(t, sizeof(t), "%s", ls_rfs_src_unavailable(s_set.src) ? ls_rfs_src_unavailable(s_set.src) : ls_rfs_src_detail(s_set.src));
    return t;
}

#if LS_TUI_HAS_COMPACT
/* The desk window: Survey, View and Saved menus over one toolbar of the same keys. */
static bool key(ls_tk_t k, char ch);
static const char *const DESK_MENUS[] = { "Survey", "View", "Saved" };
static void desk_fill(int menu, ls_dui_menu_t *m)
{
    if (menu == 0) {
        ls_dui_menu_item(m, live() ? "Stop the survey" : "Start the survey", "S", LS_DAB_CH('s'), s_v.busy ? LS_DUI_OFF : 0);
        ls_dui_menu_rule(m);
        ls_dui_menu_item(m, "Receiver...", "R", LS_DAB_CH('r'), live() ? LS_DUI_OFF : 0);
        ls_dui_menu_item(m, "Band...", "B", LS_DAB_CH('b'), live() ? LS_DUI_OFF : 0);
        ls_dui_menu_rule(m);
        ls_dui_menu_item(m, "Options...", "O", LS_DAB_CH('o'), 0);
    } else if (menu == 1) {
        for (int i = 0; i < PG_N; i++) { const char d[2] = {(char)('1' + i), 0}; ls_dui_menu_item(m, TAB[i].name, d, LS_DAB_CH('1' + i), s_page == i ? LS_DUI_CHECK : 0); }
        ls_dui_menu_rule(m);
        ls_dui_menu_item(m, "Pick a channel...", "P", LS_DAB_CH('p'), 0);
        ls_dui_menu_item(m, "Peak, mean, busy, over floor", "V", LS_DAB_CH('v'), 0);
        ls_dui_menu_item(m, "Heat on MAP", "M", LS_DAB_CH('m'), 0);
    } else {
        ls_dui_menu_item(m, "Open", "E", LS_DAB_CH('e'), usable(chosen()) && !live() ? 0 : LS_DUI_OFF);
        ls_dui_menu_item(m, s_then.want ? "End the comparison" : "Compare with the one on screen", "C", LS_DAB_CH('c'), 0);
        ls_dui_menu_item(m, "Export", "X", LS_DAB_CH('x'), usable(chosen()) && !live() ? 0 : LS_DUI_OFF);
        ls_dui_menu_item(m, "Delete...", "D", LS_DAB_CH('d'), chosen() && !live() ? 0 : LS_DUI_OFF);
    }
}
static const ls_dab_t DAB = { DESK_MENUS, 3, desk_fill, key, NULL, TUI_MAGENTA };
#endif

static void draw_content(tui_surface *sf, tui_rect area);
static void draw(tui_surface *sf, tui_rect area)
{
    tui_rect body=ls_rf_aux_begin(area,s_v.running && s_v.src==LS_RFS_SRC_LR_IQ ? LS_GAIN_SURVEY_LR : LS_GAIN_SURVEY,&gain_owner);
    draw_content(sf,body);
    ls_rf_aux_draw(sf,area);
}

static void draw_content(tui_surface *sf, tui_rect area)
{
    settings_ready();
    ls_rfs_view(&s_v);
    s_narrow = area.w < 50;
    passes_step();
    card_step(s_page == PG_SAVED || !s_v.cells);
    if (area.w < 36 || area.h < 16) { ls_panel_notice(sf, area, NULL, "Enlarge the pane", NULL); return; }
    ls_btn_t b[KEYS];
    const int nb = page_keys(b);
    uint8_t at;
    const char *say_now = news(&at);
#if LS_TUI_HAS_COMPACT
    if (ls_dui_desk()) {
        char right[24];
        snprintf(right, sizeof(right), "%s", s_v.busy ? "busy" : s_v.running ? "surveying" : s_v.replaying ? "replay" : "ready");
        body(sf, tui_rect_make(area.x + 1, area.y + 2, area.w - 2, area.h - 3));
        ls_tui_status_set(say_now, NULL);
        ls_dab_frame(sf, area, &DAB, b, nb, right);
        ls_dab_end(sf, area, &DAB);
        return;
    }
#endif
    const bool low = area.w >= 90 || area.h < 34;
    const int th = low ? 3 : 5, kh = ls_btn_page_height(low ? 4 : 6);
    fk_tabs(sf, tui_rect_make(area.x, area.y, area.w, th), TAB, PG_N, s_page, s_tab);
    body(sf, tui_rect_make(area.x, area.y + th, area.w, area.h - th - kh - 1));
    ls_safe_line(sf, area, area.y + area.h - kh - 1, say_now, at);
    uint8_t hues[KEYS];
    for (int i = 0; i < nb; i++) hues[i] = i == nb - 1 ? TUI_CYAN : b[i].key == 's' ? live() ? TUI_RED : TUI_GREEN : TAB[s_page].hue;
    if (kh) ls_btn_bar_radio(sf, tui_rect_make(area.x, area.y + area.h - kh, area.w, kh), b, nb, -1, 0,
                             LS_BTN_RADIO_RAISED, 1, hues);
    else ls_btn_bar_raised_slot(sf, tui_rect_make(area.x, area.y, area.w, 0), b, nb, -1, LS_BTN_SLOT_SCREEN);
}

/* ---------------------------------------------------------------- input -- */

static void start_stop(void)
{
    if (s_v.busy) return;
    if (live()) { ls_rfs_stop(); return; }
    if (!ls_rfs_start(&s_set)) { ls_rfs_view(&s_v); say(s_v.status[0] ? s_v.status : "Could not start"); return; }
    s_page = PG_HEAT;
}
static void open_saved(void)
{
    const saved_t *k = chosen();
    if (!usable(k)) return;
    if (!strcmp(k->file, s_then.file)) then_end();
    if (!ls_rfs_replay(k->file, 0)) { say(LS_TEXT(t_scr_rfsurvey_busy_stop_the_survey, "Busy: stop the survey first")); return; }
    s_page = PG_HEAT;
}
static void compare(void)
{
    if (s_then.want) { then_end(); say("The comparison is over"); return; }
    const saved_t *k = chosen();
    if (!usable(k)) return;
    if (!s_v.cells) { say("Nothing on HEAT to compare it with"); return; }
    if (!strcmp(k->file, s_v.file)) { say("That is the one on HEAT"); return; }
    snprintf(s_then.file, sizeof(s_then.file), "%s", k->file);
    s_then.want = true;
    s_page = PG_HEAT;
}
static void delete_done(int i)
{
    if (i) return;
    if (!strcmp(s_then.file, s_job_file)) then_end();
    if (!work(JOB_DELETE)) say("Still working on the card");
}
static void delete_ask(void)
{
    const saved_t *k = chosen();
    if (!k || live()) return;
    snprintf(s_job_file, sizeof(s_job_file), "%s", k->file);
    ls_picker_open("DELETE THIS SURVEY?", delete_done);
    ls_picker_note(s_job_file);
    ls_picker_add("YES, DELETE", "and what was exported from it"); ls_picker_as(LS_PICK_ERASE);
    ls_picker_add("KEEP IT", ""); ls_picker_as(LS_PICK_DO);
    ls_picker_select(1);
}
static void step_channel(int d)
{
    int ch; ls_rfs_metric_t m; ls_rfs_shown(&ch, &m);
    ch += d;
    const int n = chan_count();
    if (ch < -1) ch = n - 1;
    if (ch >= n) ch = -1;
    ls_rfs_show(ch, m);
}

static bool key(ls_tk_t k, char ch)
{
    if (ls_rf_aux_key(&gain_owner,k,ch)) return true;
#if LS_TUI_HAS_COMPACT
    if (ls_tui_compact() && ls_dab_key(&DAB, k, ch)) return true;
#endif
    if (k == LS_TK_TAB || k == LS_TK_RIGHT) { s_page = (s_page + 1) % PG_N; return true; }
    if (k == LS_TK_LEFT) { s_page = (s_page + PG_N - 1) % PG_N; return true; }
    if (k == LS_TK_UP || k == LS_TK_DOWN) {
        const int d = k == LS_TK_DOWN ? 1 : -1;
        if (s_page != PG_SAVED) step_channel(d);
        else if (s_sel + d >= 0 && s_sel + d < s_nsaved) s_sel += d;
        return true;
    }
    if (k == LS_TK_ENTER) { if (s_page == PG_SAVED) { if (!live()) open_saved(); } else start_stop(); return true; }
    if (k != LS_TK_CHAR) return false;
    if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
    if (ch >= '1' && ch < '1' + PG_N) { s_page = ch - '1'; return true; }
    switch (ch) {
    case 's': start_stop(); return true;
    case 'r': open_radio(); return true;
    case 'b': open_band(); return true;
    case 'm': open_map(); return true;
    case 'p': ls_rfmap_pick(); return true;
    case 'v': { int c; ls_rfs_metric_t m; ls_rfs_shown(&c, &m); ls_rfs_show(c, (ls_rfs_metric_t)((m + 1) % LS_RFS_METRICS)); return true; }
    case 'e': if (!live()) open_saved(); return true;
    case 'c': compare(); return true;
    case 'd': delete_ask(); return true;
    case 'x':
        if (s_way.w) { way_out(); return true; }
        if (!live() && usable(chosen()) && !ls_rfs_export(chosen()->file)) say(LS_TEXT(t_scr_rfsurvey_nothing_to_export_yet, "Nothing to export yet"));
        return true;
    default: return ls_opt_key(&C_ROOT, ch);
    }
}

static bool touch(int col, int row)
{
    if (ls_rf_aux_touch(&gain_owner,col,row)) return true;
#if LS_TUI_HAS_COMPACT
    if (ls_tui_compact() && ls_dab_touch(&DAB, col, row)) return true;
#endif
    if (s_way.w && tui_rect_contains(s_way, col, row)) { way_out(); return true; }
    const int t = fk_tab_at(s_tab, PG_N, col, row);
    if (t >= 0) { s_page = t; return true; }
    const int b = ls_btn_hit(col, row);
    if (b >= 0) {
        ls_btn_t k[KEYS];
        if (b < page_keys(k)) return key(LS_TK_CHAR, k[b].key);
    }
    if (ls_slide_pick_tap_is_lift(&s_list_drag) || ls_slide_pick_tap_is_lift(&s_saved_drag)) return true;
    int cur; ls_rfs_metric_t m; ls_rfs_shown(&cur, &m);
    if (s_strip.w && tui_rect_contains(s_strip, col, row) && s_strip_pitch > 0) {
        const int i = (col - s_strip_x0) / s_strip_pitch;
        if (col >= s_strip_x0 && i >= 0 && i < chan_count()) ls_rfs_show(cur == i ? -1 : i, m);
        return true;
    }
    if (s_list.w && row >= s_list.y - 2 && col >= s_list.x && col < s_list.x + s_list.w && row <= s_list.y + s_list.h) {
        const int i = row < s_list.y ? -1 : (row - s_list.y) / 2;
        if (row == s_list.y - 2 || (i >= s_list_fit && s_list_top + s_list_fit < chan_count())) {      /* the frame's ^ and "more" */
            s_list_top += row < s_list.y ? -s_list_fit : s_list_fit;
            if (cur >= 0) ls_rfs_show(-1, m);
        } else if (i < 0) ls_rfs_show(-1, m);
        else if (i < s_list_fit && s_list_top + i < chan_count()) ls_rfs_show(cur == s_list_top + i ? -1 : s_list_top + i, m);
        return true;
    }
    if (s_rows.w && col >= s_rows.x && col < s_rows.x + s_rows.w && row >= s_rows.y - 1 && row <= s_rows.y + s_rows.h) {
        const int i = row < s_rows.y ? -1 : (row - s_rows.y) / 2;
        if (i < 0) { if (s_top > 0) s_sel = s_top - 1; }
        else if (i < s_fit && s_top + i < s_nsaved) s_sel = s_top + i;
        else if (s_top + s_fit < s_nsaved) s_sel = s_top + s_fit;
        return true;
    }
    if (s_heat.w && tui_rect_contains(s_heat, col, row)) { ls_rfmap_pick(); return true; }
    return true;
}

static void enter(void)
{
    flatten_options();
    settings_ready();
    ls_field_start();
    ls_rfs_files_refresh();
}

/* A survey on the LoRa chip (LORA, LORA SWEEP, LR2021 IQ) holds it in the
   foreground, so it ends with the screen: left running it kept the chip
   from every other app and from the mesh. RTL, HackRF, CC1101 and SIM
   surveys walk on in the background. */
static void leave(void)
{
    EXT_RAM_BSS_ATTR static ls_rfs_view_t v;
    /* The compared survey is read again on the way back: its grid is too
       large to hold while MAP or another app is up. */
    s_then.ready = false;
    if (!s_busy && s_then.g) { heap_caps_free(s_then.g); s_then.g = NULL; }
    if (!ls_rfs_running()) return;
    ls_rfs_view(&v);
    if (v.src == LS_RFS_SRC_LORA || v.src == LS_RFS_SRC_SWEEP || v.src == LS_RFS_SRC_LR_IQ)
        ls_rfs_stop();
}

/* Sideways on the square glass: the next page. */
static bool swipe(int dx, int dy, int col, int row) { (void)dy; (void)col; (void)row; return dx && key(dx < 0 ? LS_TK_RIGHT : LS_TK_LEFT, 0); }

const ls_tui_screen_t ls_scr_rfsurvey = {
    .name = "RF SURVEY",
    .enter = enter,
    .leave = leave,
    .draw = draw,
    .key = key,
    .touch = touch,
    .swipe = swipe,
};

/* Before the module leaves memory (ls_mod.c); false: a survey is being read. */
bool ls_rfsurvey_release(void);
bool ls_rfsurvey_release(void)
{
    if (s_busy) return false;
#ifdef ESP_PLATFORM
    if (s_then.g) heap_caps_free(s_then.g);
    s_then.g = NULL;
    s_then.ready = false;
#endif
    return true;
}
