/* EXPERIMENTS: the list of experiments (ls_experiments.h) and the page each
   one opens. What a page shows is its own (experiments/exp_page.h); the keys
   every one of them has - BACK, START, OPTIONS, RADIO, NOTE - the alert, the
   export and the line over the keys are here. */
#include "../../ls_tui_screen.h"
#include "../../ls_slide.h"
#include "../../ls_tui_ui.h"
#include "../../ls_drag_scroll.h"
#include "../../ls_icons.h"
#include "../../ls_radio_select.h"
#include "../../ls_options.h"
#include "../../ls_motion.h"
#include "../../ls_experiments.h"
#include "../../ls_notes.h"
#include "ls_lora.h"
#include "../../ls_notify.h"
#include "../../ls_alert.h"
#include "../../ls_app.h"
#include "../../ls_action.h"
#include "../../ls_map.h"
#include "../../ls_compass_live.h"
#include "../../ls_route_live.h"
#include "../../experiments/lr433_history.h"
#include "../../experiments/exp_page.h"
#include "../../experiments/exp_views.h"
#include "esp_timer.h"
#include "ls_location.h"
#include "core/ls_time.h"
#include "esp_attr.h"
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <direct.h>
#define mkdir(path, mode) _mkdir(path)
#endif
#include "ls_textpack.h"

#define LIVE_MAX 24
#define KEYS_MAX 10
#ifndef LS_EXP_DIR
#define LS_EXP_DIR "/sdcard/experiments"
#endif

/* -1 for the list, else the experiment open. */
static int s_open = -1;
static int s_sel;
static int s_focus = -1, s_slot;
static int s_screen;                 /* this screen, for a notice to open */
/* What the bar drawn last holds, for keys and taps. */
static char s_bar_keys[KEYS_MAX];
static bool s_bar_dim[KEYS_MAX];
static int s_bar_n;
static tui_rect s_rows_hit;
static EXT_RAM_BSS_ATTR char s_live[LIVE_MAX][LS_EXP_LINE];
static EXT_RAM_BSS_ATTR char s_said[96];
static int64_t s_said_us;
static EXT_RAM_BSS_ATTR char s_hint[64];
/* A NOTE press whose write the notes worker has not finished yet. */
static bool s_note_wait;

/* ALERT, for each experiment that can find something: the mode, and how many
   finds have been told of. Kept until the board restarts. */
static uint8_t s_alert[LS_EXP_MAX];
static EXT_RAM_BSS_ATTR uint32_t s_told[LS_EXP_MAX];
/* The newest find of each, for the list: what, and when. */
typedef struct { int64_t us; uint32_t n; char what[40]; } find_t;
static EXT_RAM_BSS_ATTR find_t s_find[LS_EXP_MAX];

/* ------------------------------------------------------- what pages use -- */

static const exp_page_t *const PAGES[] = { &exp_page_offset, &exp_page_radar, &exp_page_aviation, &exp_page_uat, &exp_page_wisun, &exp_page_zwave, &exp_page_loramon, &exp_page_atemos, &exp_page_p25site, &exp_page_survey, &exp_page_rs41, &exp_page_dfm17, &exp_page_pagers, &exp_page_lr433 };

const exp_page_t *exp_page_of(const ls_experiment_t *e)
{
    for (unsigned i = 0; e && i < sizeof(PAGES) / sizeof(PAGES[0]); i++)
        if (!strcmp(PAGES[i]->id, e->id)) return PAGES[i];
    return NULL;
}

void xp_say(const char *f, ...)
{
    va_list v; va_start(v, f); vsnprintf(s_said, sizeof(s_said), f, v); va_end(v);
    s_said_us = esp_timer_get_time();
}

bool xp_here(double *lat, double *lon) { return ls_location_here(lat, lon) != LS_LOC_SRC_NONE; }

void xp_map(double lat, double lon, const char *name)
{
    ls_map_follow_set(false);
    ls_map_center(lat, lon);
    if (!ls_app_open_id("map")) xp_say("MAP would not open for %s", name ? name : "it");
}

void xp_compass(double lat, double lon, const char *name)
{
    ls_route_live_clear();
    ls_compass_set_target(lat, lon, name);
    xp_say("COMPASS now points at %s", name ? name : "it");
}

static bool freq_action(const char *verb, int cap, const char *const *v, int n)
{
    ls_args_t a = { .n = n };
    for (int i = 0; i < n; i++) { a.v[i].kind = LS_VAL_TEXT; a.v[i].s = v[i]; }
    ls_val_t out = { LS_VAL_NONE };
    const ls_act_status_t st = ls_action_call(verb, &a, &out, cap);
    xp_say("%s", out.kind == LS_VAL_TEXT && out.s ? out.s : ls_act_status_str(st));
    return st == LS_ACT_OK;
}

static const char *mhz_text(uint32_t hz)
{
    static char t[16];
    snprintf(t, sizeof(t), "%lu.%06lu", (unsigned long)(hz / 1000000u), (unsigned long)(hz % 1000000u));
    return t;
}

void xp_tune(uint32_t hz, const char *mode, const char *name)
{
    const char *const v[] = { mhz_text(hz), mode, name ? name : "" };
    freq_action("freq.tune", LS_CAP_TUNE, v, 3);
}

void xp_save(uint32_t hz, const char *mode, const char *name, const char *app)
{
    const char *const v[] = { mhz_text(hz), mode, name ? name : "", app ? app : "" };
    freq_action("freq.save", LS_CAP_STORE, v, 4);
}

bool xp_running(const char *id)
{
    const ls_experiment_t *e = ls_exp_running();
    return e && !strcmp(e->id, id);
}

void xp_restart(const char *id)
{
    if (xp_running(id)) ls_exp_start(ls_exp_running());
}

void xp_listened(char *out, size_t n)
{
    char st[80];
    ls_exp_state_line(ls_exp_running(), st, sizeof(st));
    snprintf(out, n, "%s", !strncmp(st, "running ", 8) ? st + 8 : "");
}

/* --------------------------------------------------------------- alerts -- */

/* LR433's own threshold alert, set for a sensor in its options. */
static bool sensor_probe(ls_notice_t *n)
{
    float c;
    char name[SH_NAME];
    if (!lr433_history_alert(name, sizeof(name), &c)) return false;
    snprintf(n->title, sizeof(n->title), "SENSOR ALERT");
    bool f = lr433_history_fahrenheit();
    LS_SNPRINTF(t_scr_experiments_s_1f_c_above, n->body, sizeof(n->body), "%s: %.1f %c above threshold", name, (double)(f ? c * 1.8f + 32 : c), f ? 'F' : 'C');
    n->accent = TUI_YELLOW | TUI_BRIGHT;
    n->haptic_only = true;
    return true;
}

/* Something new on the experiment that runs. */
static bool find_probe(ls_notice_t *n)
{
    const ls_experiment_t *e = ls_exp_running();
    const exp_page_t *p = exp_page_of(e);
    if (!p || !p->finds) return false;
    int i = 0;
    while (i < ls_exp_count() && ls_exp_at(i) != e) i++;
    char name[40] = "";
    const uint32_t now = p->finds(name, sizeof(name));
    const uint32_t was = s_told[i];
    s_told[i] = now;
    if (now > was) {
        s_find[i].us = esp_timer_get_time();
        s_find[i].n = now;
        snprintf(s_find[i].what, sizeof(s_find[i].what), "%s", name[0] ? name : "Something new");
    }
    const int mode = s_alert[i];
    if (now <= was || !mode) return false;
    snprintf(n->title, sizeof(n->title), "%s", e->name);
    snprintf(n->body, sizeof(n->body), "%s", name[0] ? name : "Something new");
    n->screen = s_screen;
    n->hue = p->hue;
    n->accent = p->hue | TUI_BRIGHT;
    n->steady = true;
    n->haptic_only = mode == LS_ALERT_BUZZ || mode == LS_ALERT_BOTH;
    n->quiet = mode == LS_ALERT_BANNER;
    n->notify_visible = true;
    return true;
}

/* -------------------------------------------------------------- options -- */

static const ls_experiment_t *opened(void) { return s_open >= 0 ? ls_exp_at(s_open) : NULL; }

static int o_alert(const ls_opt_t *o) { (void)o; return s_open >= 0 ? s_alert[s_open] : 0; }
static void o_set_alert(const ls_opt_t *o, int v) { (void)o; if (s_open >= 0 && v >= 0 && v < LS_ALERT_N) s_alert[s_open] = (uint8_t)v; }

/* The page's rows to a file of its own: <id>_001.csv and up. */
static void export_csv(const ls_opt_t *o)
{
    (void)o;
    const ls_experiment_t *e = opened();
    const exp_page_t *p = exp_page_of(e);
    if (!p || !p->csv) return;
    ls_opt_close();
    mkdir(LS_EXP_DIR, 0777);
    char path[96];
    struct stat st;
    int k = 1;
    for (; k < 1000; k++) {
        snprintf(path, sizeof(path), LS_EXP_DIR "/%s_%03d.csv", e->id, k);
        if (stat(path, &st)) break;
    }
    FILE *f = k < 1000 ? fopen(path, "w") : NULL;
    if (!f) { xp_say("NOT EXPORTED: no SD card to write to"); return; }
    const int rows = p->csv(f);
    const bool bad = fflush(f) != 0;
    if (fclose(f) || bad) xp_say("NOT EXPORTED: the card would not take it");
    else xp_say("%d row%s in experiments/%s_%03d.csv", rows, rows == 1 ? "" : "s", e->id, k);
}
static void o_csv_show(const ls_opt_t *o, char *out, size_t n) { (void)o; snprintf(out, n, "to the SD card"); }

/* OPTIONS keeps a pointer to its context while its list is up: the
   experiment's own rows, then the ones every page has. */
static ls_opt_ctx_t s_ctx;
static EXT_RAM_BSS_ATTR ls_opt_t s_opts[20];
static const ls_opt_ctx_t *options(const ls_experiment_t *e)
{
    static const ls_opt_t ALERT = { .label = "ALERT", .kind = LS_OPT_CYCLE, .names = LS_ALERT_NAMES, .n = LS_ALERT_N,
                                    .get = o_alert, .set = o_set_alert };
    static const ls_opt_t CSV = { .label = "EXPORT CSV", .kind = LS_OPT_ACTION, .act = export_csv, .show = o_csv_show };
    /* Under OPTIONS on the button: the console name, which is short, in
       the button's capitals. */
    static char tag[12];
    if (!e) return NULL;
    const exp_page_t *p = exp_page_of(e);
    const ls_opt_ctx_t *own = p && p->options ? p->options() : NULL;
    if (own) return own;
    int n = 0;
    for (int i = 0; i < e->n_opts && n < 18; i++) s_opts[n++] = e->opts[i];
    if (p && p->finds) s_opts[n++] = ALERT;
    if (p && p->csv) s_opts[n++] = CSV;
    if (!n) return NULL;
    size_t i = 0;
    for (; e->id[i] && i + 1 < sizeof(tag); i++)
        tag[i] = e->id[i] >= 'a' && e->id[i] <= 'z' ? (char)(e->id[i] - 'a' + 'A') : e->id[i];
    tag[i] = 0;
    s_ctx = (ls_opt_ctx_t){ .name = e->name, .job = e->no_radio ? -1 : LS_RSEL_EXPERIMENT,
                            .radio = LS_RSEL_NONE, .opt = s_opts, .n = n, .tag = tag };
    return &s_ctx;
}

/* ---------------------------------------------------------------- notes -- */

/* NOTE: the open experiment's readout, or the running one's from the list,
   saved as a note the way COMPASS and MAP mark one. */
static void save_note(const ls_experiment_t *e)
{
    s_note_wait = false;
    if (!e) { xp_say("Nothing running to save"); return; }
    const char *st = ls_notes_status();
    if (!strncmp(st, "No SD", 5) || !strncmp(st, "SAVE FAILED", 11)) { xp_say("NOTES unavailable: no SD card"); return; }
    EXT_RAM_BSS_ATTR static char lines[LIVE_MAX][LS_EXP_LINE];
    EXT_RAM_BSS_ATTR static char body[1200];
    char title[LS_NOTE_TITLE], stamp[LS_TIME_STAMP_MAX], state[80];
    const int n = ls_exp_read_lines(e, lines, LIVE_MAX);
    ls_exp_state_line(e, state, sizeof(state));
    ls_time_render_stamp(stamp, sizeof(stamp));
    ls_exp_note_text(e, stamp, state, (const char (*)[LS_EXP_LINE])lines, n, title, sizeof(title), body, sizeof(body));
    s_note_wait = ls_notes_mark(title, body);
    xp_say("%s", s_note_wait ? "SAVING TO NOTES..." : "NOTES is busy; try again");
}

/* Settles the message once the notes worker has finished the write. */
static void note_progress(void)
{
    if (!s_note_wait) return;
    const char *st = ls_notes_status();
    if (!strncmp(st, "Saving", 6) || !strncmp(st, "Still saving", 12)) return;
    s_note_wait = false;
    xp_say("%s", !strncmp(st, "SAVE FAILED", 11) || !strncmp(st, "No SD", 5)
                 ? "NOTES unavailable: SAVE FAILED, check SD" : "SAVED TO NOTES");
}

/* ----------------------------------------------------------------- keys -- */

static void open_page(int i)
{
    const exp_page_t *p = exp_page_of(ls_exp_at(i));
    if (!ls_exp_at(i)) return;
    s_open = i;
    s_focus = -1;
    s_said[0] = 0;
    xk_view_first();
    if (p && p->enter) p->enter();
}

static void close_page(void)
{
    s_sel = s_open >= 0 ? s_open : s_sel;
    s_open = -1;
    s_focus = -1;
    s_said[0] = 0;
}

/* Running, or about to be: what START/STOP shows and does. */
static bool is_running_or_starting(const ls_experiment_t *e)
{
    return ls_exp_busy() ? ls_exp_wanted() == e : ls_exp_running() == e;
}

static uint32_t capture_hz(const ls_experiment_t *e)
{
    if (strcmp(e->id, "dfm17") || ls_exp_busy() || ls_exp_running()) return 0;
    exp_dfm_view_t view;
    exp_dfm_view(&view);
    return view.autoscan ? 0 : view.hz;
}

static void action(char k)
{
    const ls_experiment_t *e = opened();
    const exp_page_t *p = exp_page_of(e);
    for (int i = 0; i < s_bar_n; i++)
        if (s_bar_keys[i] == k && s_bar_dim[i]) {
            if (k == 'r') xp_say("Stop it to change the radio");
            if (k == 'n') xp_say("Nothing running to save");
            return;
        }
    s_said[0] = 0;
    s_note_wait = false;
    switch (k) {
    case 'n': save_note(e ? e : ls_exp_running()); return;
    case 'b':
        if (p && p->back && p->back()) return;
        if (e) close_page();
        else ls_tui_screen_show(0);
        return;
    case 'x': ls_exp_stop(); return;
    case 's':
        if (!e) return;
        if (is_running_or_starting(e)) ls_exp_stop();
        else ls_exp_start(e);
        return;
    case 'r': if (e && !e->no_radio) ls_rsel_open_capture(LS_RSEL_EXPERIMENT, NULL, capture_hz(e)); return;
    case 'o': ls_opt_open(options(e)); return;
    case 'v': xk_view_next(); return;
    default: if (p && p->act) p->act(k); return;
    }
}

/* The keys along the bottom, where the thumbs are, and the line over them. */
/* The cells ls_safe_line() has in this row, inside the round corners. */
static int line_room(tui_surface *sf, tui_rect a, int row)
{
    const int cols = tui_surface_rect(sf).w, pad = ls_tui_corner_pad(row) + 1;
    const int left = a.x + 1 < pad ? pad : a.x + 1;
    const int right = a.x + a.w - 1 > cols - pad ? cols - pad : a.x + a.w - 1;
    return right > left ? right - left : 0;
}
/* Too long for the row: without the maturity first, which the list shows as
   well, then up to a mark where it can stop, else after a whole word. */
static void fit_line(char *out, size_t cap, const char *line, int room)
{
    const char *what = strstr(line, " / needs ");
    snprintf(out, cap, "%s", (int)strlen(line) > room && what ? what + 3 : line);
    for (const char *stop = ";:,"; (int)strlen(out) > room; stop = " ") {
        for (int i = room; (int)strlen(out) > room && i > 12; i--) if (strchr(stop, out[i])) out[i] = 0;
        if (*stop == ' ') break;
    }
}
static void bottom(tui_surface *sf, tui_rect *a, const ls_btn_t *btn, const uint8_t *hues, int n, const char *line, uint8_t at)
{
    const bool wide = xk_wide(*a);
    const int rows = !wide && n > 4 ? 2 : 1;
    int h = ls_btn_bar_height(rows * (wide ? 4 : a->h >= 48 ? 6 : a->h >= 32 ? 4 : 3));
    if (n > 1 && btn[1].key == 's') h = ls_btn_page_height(h);           /* one trial's page, not the list of them */
    if (h > a->h / 3) h = a->h / 3;
    if (ls_tui_compact()) h = ls_btn_raised_height(*a, n);
    s_bar_n = n < KEYS_MAX ? n : KEYS_MAX;
    /* Keys three rows high have one line: the word alone, not two cut short. */
    ls_btn_t word[KEYS_MAX];
    if (!wide && h == 3 * rows) {
        for (int i = 0; i < s_bar_n; i++) { word[i] = btn[i]; if (word[i].key != 'v') word[i].value = NULL; else { word[i].label = word[i].value; word[i].value = NULL; } }
        btn = word;
    }
    const int y = ls_tui_compact() ? a->y : a->y + a->h - h;      /* a desk window: the toolbar, under the menu bar */
    ls_btn_bar_grid_slot(sf, tui_rect_make(a->x, y, a->w, h), btn, s_bar_n, s_focus, LS_BTN_SLOT_SCREEN, rows, hues);
    for (int i = 0; i < s_bar_n; i++) { s_bar_keys[i] = btn[i].key; s_bar_dim[i] = btn[i].dim; }
    if (ls_tui_compact()) { a->y += h; a->h -= h; ls_tui_status_set(line ? line : "", NULL); return; }
    a->h -= h + 1;
    if (!line) return;
    char fit[128];
    fit_line(fit, sizeof(fit), line, line_room(sf, *a, a->y + a->h));
    ls_safe_line(sf, tui_rect_make(a->x, a->y, a->w, a->h + 1), a->y + a->h, fit, at);
}

/* ------------------------------------------------------------------ list -- */

/* Each trial's glyph, by what it listens to; the maturity is the hue. */
static int exp_icon(const ls_experiment_t *e)
{
    static const struct { const char *id; uint8_t icon; } ICON[] = {
        { "rs41", LS_ICON_SAT }, { "dfm17", LS_ICON_SAT }, { "aviation", LS_ICON_PLANE }, { "uat", LS_ICON_PLANE },
        { "p25site", LS_ICON_TOWER }, { "pagers", LS_ICON_PAGER }, { "radar", LS_ICON_SWEEP }, { "offset", LS_ICON_WAVE },
        { "survey", LS_ICON_HEAT }, { "loramon", LS_ICON_MESH }, { "wisun", LS_ICON_SUBGHZ }, { "zwave", LS_ICON_CHIP },
        { "lr433", LS_ICON_DETECTOR },
    };
    for (unsigned i = 0; i < sizeof(ICON) / sizeof(ICON[0]); i++) if (!strcmp(e->id, ICON[i].id)) return ICON[i].icon;
    return LS_ICON_EXPERIMENT;
}

static uint8_t page_hue(const ls_experiment_t *e)
{
    const exp_page_t *p = exp_page_of(e);
    return p ? p->hue : e->maturity == LS_EXP_WORKS ? TUI_CYAN : e->maturity == LS_EXP_TRYING ? TUI_YELLOW : TUI_MAGENTA;
}

/* A square panel has no room for tiles that carry a whole name: two columns
   of rows `rh` high, each a key, what it is over how far along it is. */
#define ROW_COLS 2
static EXT_RAM_BSS_ATTR tui_rect s_row_hit[LS_EXP_MAX];
static ls_lora_chip_t radio_in(void) { return ls_lora_present() ? ls_lora_chip() : ls_lora_fitted(); }
/* Under a trial's name: that it runs, else what this board lacks for it, else how far along it is. */
static const char *trial_tag(const ls_experiment_t *e, bool run)
{
    if (run) return "RUNNING";
    if (e->no_radio) return ls_exp_maturity_name(e->maturity);
    const ls_lora_chip_t chip = radio_in();
    if (chip == LS_LORA_CHIP_NONE) return ls_exp_lr_only(e) ? "LR2021 only" : "any LoRa";
    if (ls_exp_lr_only(e) && chip != LS_LORA_CHIP_LR20XX) return "needs LR2021";
    return ls_exp_maturity_name(e->maturity);
}

static bool s_rows_up;
static int s_row_top;
static ls_slide_pick_t s_drag, s_found_drag;
static void draw_rows(tui_surface *sf, tui_rect grid, const ls_experiment_t *run, int rh)
{
    const int count = ls_exp_count(), rows = grid.h / rh, most = rows * ROW_COLS, w = (grid.w - 1) / ROW_COLS;
    int row = s_sel / ROW_COLS;
    if (ls_slide_view(&s_drag, grid, rh, &s_row_top, (count + ROW_COLS - 1) / ROW_COLS, rows, &row)) {
        int sc, sr, c, r;
        ls_tui_touch_held(&sc, &sr, &c, &r);
        s_sel = row * ROW_COLS + (c > grid.x + w);
        if (s_sel >= count) s_sel = count - 1;
    }
    const int page = s_row_top * ROW_COLS;
    memset(s_row_hit, 0, sizeof(s_row_hit));
    for (int i = page; i < count && i < page + most && i < LS_EXP_MAX; i++) {
        const ls_experiment_t *e = ls_exp_at(i);
        const int k = i - page;
        const tui_rect c = tui_rect_make(grid.x + k % ROW_COLS * (w + 1), grid.y + k / ROW_COLS * rh, w, rh);
        const uint8_t hue = e == run ? TUI_GREEN : page_hue(e);
        const bool on = i == s_sel;
        const uint8_t face = ls_ink(LS_INK_SELECT, TUI_ATTR(TUI_BLACK, hue | TUI_BRIGHT));
        s_row_hit[i] = c;
        if (on) tui_fill(sf, tui_rect_make(c.x, c.y, c.w, 2), ' ', face);
        for (int y = 0; y < 2; y++) tui_put_char(sf, c, c.x, c.y + y, '|', on ? face : XB(hue));
        tui_put_str(sf, c, c.x + 2, c.y, e->name, on ? face : XB(hue));
        tui_put_str(sf, c, c.x + 2, c.y + 1, trial_tag(e, e == run), on ? face : LS_ATTR_DIM);
    }
}

/* Under them, where a panel has the rows: what was found last, newest first,
   and by which. A row opens its page. */
#define FOUND_MAX 12
static tui_rect s_found_hit[FOUND_MAX];
static int8_t s_found_of[FOUND_MAX];
static void draw_found(tui_surface *sf, tui_rect r)
{
    int order[LS_EXP_MAX], n = 0;
    for (int i = 0; i < ls_exp_count() && i < LS_EXP_MAX; i++) {
        if (!s_find[i].us) continue;
        int at = n++;
        for (; at > 0 && s_find[order[at - 1]].us < s_find[i].us; at--) order[at] = order[at - 1];
        order[at] = i;
    }
    tui_rect in = xk_plate(sf, r, TUI_YELLOW, "FOUND LAST", NULL, 0);
    if (in.h < 1) return;
    if (!n) { xk_put(sf, in, in.x, in.y, LS_ATTR_DIM, "Nothing found since the board started"); return; }
    if (!s_rows_up) ls_open_key(sf, &in, "OPEN", TUI_GREEN);
    /* Two rows each while there is room: a target for a finger. */
    const int each = in.h >= 2 * n ? 2 : 1;
    const int64_t now = esp_timer_get_time();
    int top = 0, at = -1;
    const int fit = in.h / each < n ? in.h / each : n;
    if (fit && ls_slide_view(&s_found_drag, tui_rect_make(in.x, in.y, in.w, fit * each), each, &top, fit, fit, &at)) s_sel = order[at];
    for (int k = 0; k < n && k < FOUND_MAX && (k + 1) * each <= in.h; k++) {
        const ls_experiment_t *e = ls_exp_at(order[k]);
        const uint8_t hi = order[k] == s_sel ? ls_ink(LS_INK_SELECT, TUI_ATTR(TUI_BLACK, page_hue(e) | TUI_BRIGHT)) : XB(page_hue(e));
        const find_t *f = &s_find[order[k]];
        const tui_rect c = tui_rect_make(in.x, in.y + k * each, in.w, each);
        char age[12];
        xk_age(age, sizeof(age), now - f->us);
        const int w = (int)strlen(age);
        xk_put_r(sf, c, c.x + c.w, c.y, LS_ATTR_DIM, "%s", age);
        if (each > 1) {
            xk_put(sf, c, c.x, c.y, hi, "%s", e->name);
            xk_put(sf, c, c.x + 2, c.y + 1, XA(TUI_WHITE), "%s", f->what);
        } else {
            const int x = xk_put(sf, c, c.x, c.y, hi, "%.*s", c.w / 3, e->name) + 1;
            xk_put(sf, tui_rect_make(x, c.y, c.x + c.w - w - 1 - x, 1), x, c.y, XA(TUI_WHITE), "%s", f->what);
        }
        s_found_hit[k] = c;
        s_found_of[k] = (int8_t)order[k];
    }
}

/* The trials as tiles, the way HOME shows its apps: a glyph, the name, how
   far along it is, lit while it runs. A tap opens one; arrows walk them. */
static void draw_list(tui_surface *sf, tui_rect a)
{
    const ls_experiment_t *run = ls_exp_running();
    const ls_btn_t btn[] = {
        { "BACK", "HOME", 'b', false, false },
        { "STOP", run ? run->name : NULL, 'x', run != NULL, run == NULL },
        { "NOTE", run ? "SAVE" : NULL, 'n', false, run == NULL },
    };
    static const uint8_t HUES[] = { TUI_CYAN, TUI_GREEN, TUI_YELLOW };
    const int count = ls_exp_count();
    if (s_sel >= count) s_sel = count ? count - 1 : 0;
    const ls_experiment_t *sel = ls_exp_at(s_sel);
    bottom(sf, &a, btn, HUES, 3, s_said[0] ? s_said : sel && sel->sub ? sel->sub : "", s_said[0] ? XB(TUI_YELLOW) : LS_ATTR_DIM);
    const bool deaf = !run && radio_in() == LS_LORA_CHIP_NONE;        /* said once, not under every name */
    ls_panel_box(sf, a, run ? run->name : deaf ? "NO LORA RADIO ON THIS BOARD" : NULL, run ? TUI_GREEN : deaf ? TUI_YELLOW : TUI_CYAN);
    ls_motion_busy(sf, a, run != NULL);
    tui_rect grid = tui_rect_make(a.x + 1, a.y + 1, a.w - 2, a.h - 2);
    s_rows_hit = grid;
    if (grid.w < 8 || grid.h < 4) return;
    if (!count) {
        tui_put_str(sf, grid, grid.x + 1, grid.y, "No experiments in this build", LS_ATTR_DIM);
        return;
    }
    s_rows_up = grid.w < 50 && grid.h < 24;
    memset(s_found_hit, 0, sizeof(s_found_hit));
    if (s_rows_up) {
        /* Until something is found its room is the fingers'. */
        bool found = false;
        for (int i = 0; i < count && i < LS_EXP_MAX; i++) found |= s_find[i].us != 0;
        const int lines = (count + ROW_COLS - 1) / ROW_COLS, rh = !found && lines * 3 <= grid.h ? 3 : 2, used = lines * rh;
        if (rh < 3) ls_open_key(sf, &grid, "OPEN", TUI_GREEN);
        draw_rows(sf, tui_rect_make(grid.x, grid.y, grid.w, used < grid.h ? used : grid.h), run, rh);
        if (grid.h - used >= 3) draw_found(sf, tui_rect_make(grid.x, grid.y + used, grid.w, grid.h - used));
        return;
    }
    static EXT_RAM_BSS_ATTR ls_tile_t tiles[LS_EXP_MAX];
    int n = 0;
    for (int i = 0; i < count && n < LS_EXP_MAX; i++) {
        const ls_experiment_t *e = ls_exp_at(i);
        tiles[n++] = (ls_tile_t){ .name = e->name, .sub = trial_tag(e, false),
                                  .icon = exp_icon(e), .hue = e == run ? TUI_GREEN : page_hue(e), .live = e == run };
    }
    ls_tile_grid(sf, grid, tiles, n, s_sel);
    int low = grid.y + grid.h - 1;
    while (low > grid.y && ls_tile_hit(grid.x + grid.w / 6, low) < 0) low--;
    const int left = grid.y + grid.h - low - 2;
    if (left >= 5) draw_found(sf, tui_rect_make(grid.x, low + 2, grid.w, left));
}

/* ------------------------------------------------------------------ page -- */

/* An experiment with no page of its own: its readout in a panel. */
static void draw_plain(tui_surface *sf, tui_rect a, const ls_experiment_t *e, bool running)
{
    const tui_rect in = xk_plate(sf, a, TUI_CYAN, e->name, ls_exp_maturity_name(e->maturity), TUI_YELLOW);
    if (in.w < 4 || in.h < 2) return;
    int y = in.y;
    y += xk_wrap(sf, in, y, 2, LS_ATTR_DIM, e->sub ? e->sub : "") + 1;
    int room = in.y + in.h - y;
    if (room > LIVE_MAX) room = LIVE_MAX;
    const int got = ls_exp_read_lines(e, s_live, room);
    for (int i = 0; i < got; i++) tui_put_str(sf, in, in.x, y + i, s_live[i], running ? XB(TUI_CYAN) : LS_ATTR_DIM);
}

static void draw_page(tui_surface *sf, tui_rect a, const ls_experiment_t *e)
{
    const exp_page_t *p = exp_page_of(e);
    const bool running = ls_exp_running() == e;
    const bool live = is_running_or_starting(e);
    const ls_opt_ctx_t *ctx = options(e);
    static EXT_RAM_BSS_ATTR ls_btn_t btn[KEYS_MAX];         /* the UI task has 8 KB of stack */
    static EXT_RAM_BSS_ATTR char state[80], line[128];
    uint8_t hue[KEYS_MAX];
    int n = 0;
    const uint8_t own = page_hue(e);
#define KEY(h, ...) do { if (n < KEYS_MAX) { hue[n] = (h); btn[n++] = (ls_btn_t)__VA_ARGS__; } } while (0)
    KEY(TUI_CYAN, { "BACK", "LIST", 'b', false, false });
    KEY(live ? TUI_RED : TUI_GREEN, { live ? "STOP" : "START", running ? "RUNNING" : live ? "WAIT" : "STOPPED", 's', live, false });
    static char turn[28];
    if (p && xk_views() > 1) {
        const bool sq = ls_tui_is_square();          /* MORE is the sheet there */
        snprintf(turn, sizeof(turn), sq ? "%d of %d" : "VIEW %d/%d", xk_view() + 1, xk_views());
        KEY(TUI_WHITE, { sq ? "VIEW" : "MORE", turn, 'v', false, false });
    }
    if (p && p->keys) n += p->keys(btn + n, hue + n, 4);
    if (ls_opt_count(ctx)) KEY(own, ls_opt_button(ctx));
    KEY(TUI_YELLOW, { "NOTE", "SAVE", 'n', false, false });
    /* Ten keys are too many for a square panel; OPTIONS has the radio too. */
    if (!e->no_radio && n < (a.h < 32 && !xk_wide(a) ? 8 : KEYS_MAX)) {
        hue[n] = TUI_MAGENTA;
        btn[n] = ls_rsel_button(LS_RSEL_EXPERIMENT);
        btn[n++].dim = live;
    }
#undef KEY
    ls_exp_state_line(e, state, sizeof(state));
    const bool failed = !live && strcmp(state, "stopped") != 0;
    if (s_said[0] && esp_timer_get_time() - s_said_us > 12000000 && !s_note_wait) s_said[0] = 0;
    if (s_said[0]) snprintf(line, sizeof(line), "%s", s_said);
    else if (failed) snprintf(line, sizeof(line), "CANNOT START: %s", state);
    else if (live) snprintf(line, sizeof(line), "%c %s", ls_motion_pip(running), state);
    else if (e->needs) snprintf(line, sizeof(line), "%s / needs %s", ls_exp_maturity_name(e->maturity), e->needs);
    else snprintf(line, sizeof(line), "%s / %s", ls_exp_maturity_name(e->maturity), e->sub ? e->sub : "");
    bottom(sf, &a, btn, hue, n, line, s_said[0] || failed ? XB(TUI_YELLOW) : live ? XB(TUI_GREEN) : LS_ATTR_DIM);
    if (p) p->draw(sf, a, running);
    else draw_plain(sf, a, e, running);
}

/* ------------------------------------------------------------ the screen */

static void enter(void)
{
    ls_exp_register_builtin();
    ls_notify_add_probe(sensor_probe);
    ls_notify_add_probe(find_probe);
    ls_exp_hw_wake();
    s_focus = -1;
    s_slot = 0;
    s_said[0] = 0;
    s_note_wait = false;
    ls_notes_start();
    /* Coming back to a running experiment, or from an app a page opened,
       lands on its page. */
    const ls_experiment_t *run = ls_exp_running();
    if (!run) return;
    for (int i = 0; i < ls_exp_count(); i++) if (ls_exp_at(i) == run) open_page(i);
}

static void draw(tui_surface *sf, tui_rect a)
{
    const ls_experiment_t *e = opened();
    s_screen = ls_tui_screen_current();
    snprintf(s_hint, sizeof(s_hint), "%s", e && e->sub ? e->sub : "");
    note_progress();
    if (a.w < 24 || a.h < 12) {
        s_bar_n = 0;
        s_rows_hit = tui_rect_make(0, 0, 0, 0);
        ls_panel_notice(sf, a, NULL, "Enlarge the pane", LS_TEXT(t_scr_experiments_a_running_one_keeps, "A running one keeps going"));
        return;
    }
    if (e) draw_page(sf, a, e);
    else draw_list(sf, a);
}

static bool key(ls_tk_t k, char ch)
{
    if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
    const ls_experiment_t *e = opened();
    const exp_page_t *p = exp_page_of(e);
    if (k == LS_TK_TAB || ((k == LS_TK_LEFT || k == LS_TK_RIGHT) && s_focus >= 0))
        return ls_btn_navigate(k, &s_slot, &s_focus, false);
    if (k == LS_TK_ENTER && s_focus >= 0 && s_focus < s_bar_n) {
        action(s_bar_keys[s_focus]);
        return true;
    }
    if (e) {
        if (k == LS_TK_ESC || k == LS_TK_BACKSPACE) { action('b'); return true; }
        if (p && p->key && p->key(k, ch)) { s_focus = -1; return true; }
        if (k == LS_TK_LEFT || k == LS_TK_RIGHT) return ls_btn_navigate(k, &s_slot, &s_focus, false);
        if (k == LS_TK_ENTER) { action('s'); return true; }
        if (k != LS_TK_CHAR || !ch) return false;
        for (int i = 0; i < s_bar_n; i++) if (s_bar_keys[i] == ch) { action(ch); return true; }
        return ls_opt_key(options(e), ch);
    }
    const int count = ls_exp_count();
    if (k == LS_TK_UP || k == LS_TK_DOWN || k == LS_TK_LEFT || k == LS_TK_RIGHT) s_focus = -1;
    int cols = ROW_COLS, rows_ = 1;
    if (!s_rows_up) ls_tile_shape(&cols, &rows_);
    if (cols < 1) cols = 1;
    if (k == LS_TK_LEFT)  { if (s_sel > 0) s_sel--; return true; }
    if (k == LS_TK_RIGHT) { if (s_sel + 1 < count) s_sel++; return true; }
    if (k == LS_TK_UP)    { if (s_sel >= cols) s_sel -= cols; return true; }
    if (k == LS_TK_DOWN)  { if (s_sel + cols < count) s_sel += cols; else if (s_sel + 1 < count) s_sel = count - 1; return true; }
    if (k == LS_TK_ENTER) { open_page(s_sel); return true; }
    if (k != LS_TK_CHAR || !ch) return false;
    if (ch == 'b' || ch == 'x' || ch == 'n') { action(ch); return true; }
    return false;
}

static bool touch(int x, int y)
{
    const int i = ls_btn_hit(x, y);
    if (i >= 0 && i < s_bar_n) { action(s_bar_keys[i]); return true; }
    const exp_page_t *p = exp_page_of(opened());
    if (p && p->touch && p->touch(x, y)) { s_focus = -1; return true; }
    if (s_open < 0 && ls_open_key_hit(x, y)) { open_page(s_sel); return true; }
    if (s_open < 0 && (ls_slide_pick_tap_is_lift(&s_drag) || ls_slide_pick_tap_is_lift(&s_found_drag))) return true;
    if (s_open < 0 && s_rows_hit.w > 0 && tui_rect_contains(s_rows_hit, x, y)) {
        int t = s_rows_up ? -1 : ls_tile_hit(x, y);
        for (int k = 0; s_rows_up && k < LS_EXP_MAX; k++) if (s_row_hit[k].w && tui_rect_contains(s_row_hit[k], x, y)) t = k;
        for (int k = 0; k < FOUND_MAX; k++) if (s_found_hit[k].w && tui_rect_contains(s_found_hit[k], x, y)) t = s_found_of[k];
        if (t >= 0 && t < ls_exp_count()) open_page(t);
    }
    return true;
}

/* An experiment on the LoRa chip holds it in the foreground (it takes the
   socket from MeshCore), so it ends with the screen: left running it kept
   the chip from every other app and from the mesh. One that does not use
   the chip (no_radio) carries on. */
static void leave(void)
{
    const ls_experiment_t *e = ls_exp_wanted();
    if (e && !e->no_radio) ls_exp_stop();
}

const ls_tui_screen_t ls_scr_experiments = {
    .name = "EXPERIMENTS", .hint = s_hint, .enter = enter, .leave = leave, .draw = draw, .key = key, .touch = touch,
};

void ls_exp_screen_end(void)
{
    ls_notify_drop_probe(sensor_probe);
    ls_notify_drop_probe(find_probe);
}
