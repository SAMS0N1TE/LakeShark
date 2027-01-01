/* FOX HUNT: one receiver, a compass and your body find a transmitter.

     TURN   hold the board out and turn once: the scope fills with what each
            direction heard, and the yellow line is the bearing the whole
            turn points to. TAKE keeps it with the place it was taken.
     HUNT   the bearings from above, where they cross, and the ellipse the
            transmitter is probably inside.
     WALK   the way to go: to the crossing when there is one, else along the
            best bearing, with the level over the last minutes.

   Readings come from the same receivers as COMPASS FIND (ls_dfs, slot 0),
   or from the pretend fox of ls_rfsim. Bearings, the fix and the card log
   are ls_fox_run's. Nothing here waits on a radio or the card. */

#include "../../ls_rf_panel.h"
static const char gain_owner;
#include "../../../../lakeshark/core/ls_mem_plain.h"
#include "../../ls_tui_screen.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "esp_attr.h"
#include "esp_timer.h"

#include "../../ls_app.h"
#include "../../ls_compass_live.h"
#include "../../ls_df.h"
#include "../../ls_df_fit.h"
#include "../../ls_bearing.h"
#include "../../ls_df_sources.h"
#include "../../ls_field.h"
#include "../../ls_fieldkit.h"
#include "../../ls_fox.h"
#include "../../ls_fox_run.h"
#include "../../ls_fox_walk.h"
#include "../../ls_geo.h"
#include "../../ls_map.h"
#include "../../ls_map_marks.h"
#include "../../ls_map_ink.h"
#include "../../ls_motion.h"
#include "../../ls_numpad.h"
#include "../../ls_options.h"
#include "../../ls_radio_panel.h"
#include "../../ls_radio_select.h"
#include "../../ls_rfs_run.h"
#include "../../ls_radio_borrow.h"
#include "radio/radio_endpoint.h"
#include "../../ls_rfsim.h"
#include "../../ls_tui_ui.h"
#include "../../ls_deskui.h"
#include "../../ls_desk_appbar.h"
#include "ls_textpack.h"
#include "ls_tz.h"
#ifdef ESP_PLATFORM
#include "audio/audio_out.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"
#include "ls_task_reap.h"
#endif

#define WHITE   TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK)
#define CYAN    TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK)
#define MAGENTA TUI_ATTR(TUI_MAGENTA | TUI_BRIGHT, TUI_BLACK)
#define YELLOW  TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK)
#define GREEN   TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK)
#define RED     TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK)
#define SIM_SOURCE LS_DFS_COUNT
#define SIM_EVERY_US 80000
#define AGE_US (45 * 1000000LL)          /* a turn older than this is another place */
#define HHIST 48

/* The turn is the shared bearing map's (ls_bearing.h): a level goes in only
   under a heading the board can trust, not while walking unless asked, and
   not while held. */
EXT_RAM_BSS_ATTR static ls_brg_map_t s_bm;
#define s_sw (s_bm.sw)
EXT_RAM_BSS_ATTR static ls_brg_live_t s_live;
static uint16_t s_gest_seen[2];
/* MOTION options, kept as how each differs from its default so a zeroed
   boot reads the defaults: walking kept out, face down holds, a shake does
   not, the bubble on. */
enum { MO_WEIGH = 1, MO_FLIP = 2, MO_SHAKE = 4, MO_BUBBLE = 8 };
#define MO_DEFAULT (MO_WEIGH | MO_FLIP | MO_BUBBLE)
static unsigned s_mo_flip;
static bool mo(unsigned bit) { return ((MO_DEFAULT ^ s_mo_flip) & bit) != 0; }
static ls_df_fit_t s_fit;
static ls_df_estimate_t s_est;
static ls_dfs_t s_src = SIM_SOURCE;
static bool s_src_chosen, s_on, s_tuned;
static uint32_t s_hz = 146565000;        /* the usual two-metre fox frequency */
static int s_method = LS_DF_FIT;
static float s_heading = NAN, s_level = NAN;
static int64_t s_level_us, s_sim_us;
static bool s_true;
static char s_say[96];
static int64_t s_say_us;
static ls_fresh_t s_kept, s_heard;
static uint32_t s_reads;
static tui_rect s_scope;
enum { PG_TURN, PG_HUNT, PG_WALK, PG_N };
static const fk_tab_t TAB[PG_N] = {
    {"TURN", "((-o-))", TUI_YELLOW}, {"HUNT", "\\ x /", TUI_RED}, {"WALK", "- - ->", TUI_GREEN},
};
static int s_page;
static tui_rect s_tab[PG_N];
/* Level over time, whichever way the board faced, and the last time the
   receiver said it was overloaded. */
EXT_RAM_BSS_ATTR static ls_fox_hist_t s_hist;
static int64_t s_over_us;
static bool s_sound;
EXT_RAM_BSS_ATTR static struct { int64_t us; float h; } s_hh[HHIST];
static int s_hh_n, s_hh_at;

static void say(const char *t) { snprintf(s_say, sizeof(s_say), "%s", t); s_say_us = esp_timer_get_time(); }

/* A receiver another app holds: who it is, and a key to RADIOS, where that
   app's STOP is. "R RADIO to listen" picked the same busy radio again. */
void ls_radios_open(void) __attribute__((weak));
EXT_RAM_BSS_ATTR static ls_dfs_status_t s_st;
static tui_rect s_radios_key;
static bool s_key_compass;              /* that key opens COMPASS instead */

/* ------------------------------------------------------------- heading -- */

static void heading_note(int64_t us, float h)
{
    if (!isfinite(h)) return;
    s_hh[s_hh_at].us = us; s_hh[s_hh_at].h = h;
    s_hh_at = (s_hh_at + 1) % HHIST;
    if (s_hh_n < HHIST) s_hh_n++;
}

/* The heading when a level was measured, not when the frame drew it: a
   batch filed at the frame's heading leads the turn by its age. */
static float heading_at(int64_t us)
{
    float best = s_heading; int64_t gap = INT64_MAX;
    for (int i = 0; i < s_hh_n; i++) {
        const int64_t d = s_hh[i].us > us ? s_hh[i].us - us : us - s_hh[i].us;
        if (d < gap) { gap = d; best = s_hh[i].h; }
    }
    /* No trusted heading within half a second of the read: none. */
    return s_hh_n && gap > 500000 ? NAN : best;
}

static void read_heading(int64_t now)
{
    /* The heading as the bearing map judges it. One it cannot use (tilted,
       uncalibrated, a bent field) is none: before, the last good one stayed
       and every level after it was filed under where the board had been. */
    ls_brg_live(&s_live);
    if (ls_brg_gesture(&s_live, s_gest_seen, mo(MO_FLIP), mo(MO_SHAKE))) {
        ls_brg_hold(&s_bm, !s_bm.frozen);
        say(s_bm.frozen ? LS_KEYS("Turn HELD: face down or H again to go on", "Turn HELD: HOLD again to go on") : "Turn going on");
    }
    if (!LS_BRG_HEAD_USABLE(s_live.head.state) || !isfinite(s_live.head.deg)) { s_heading = NAN; return; }
    ls_compass_reading_t r;
    ls_compass_live(&r);
    s_true = r.true_valid;
    const float h = s_live.head.deg;
    s_heading = isfinite(s_heading) ? ls_compass_ease(s_heading, h, 0.5f) : h;
    heading_note(now, s_heading);
}

/* One level into the turn, under heading h. */
static void file(float h, float level, int64_t us)
{
    ls_brg_head_t head = s_live.head;
    head.deg = h;
    if (!isfinite(h)) head.state = LS_BRG_HEAD_NONE;
    (void)ls_brg_add(&s_bm, &head, s_live.motion, mo(MO_WEIGH), level, us);
}

/* --------------------------------------------------------------- source -- */

static const char *src_name(void) { return s_src == SIM_SOURCE ? "SIM FOX" : ls_dfs_name(s_src); }
static bool s_listen_pending;

static void listen(void)
{
    s_on = false;
    s_st.status[0] = 0;
    s_listen_pending = false;
    if (s_src == SIM_SOURCE) {
        (void)ls_rfs_borrow_dfs(1, false);
        ls_radio_borrow_leave(LS_BORROW_FOX);
        s_on = true;
        return;
    }
    const char *why = ls_dfs_unavailable(s_src);
    if (why) { say(why); return; }
    if (!ls_rfs_borrow_dfs(1, true)) { s_listen_pending = true; return; }
    if (s_src == LS_DFS_RTL || s_src == LS_DFS_HACKRF) {
        const ls_borrow_result_t state = ls_radio_borrow(s_src == LS_DFS_RTL ? LS_RADIO_ENDPOINT_RTL_USB :
            LS_RADIO_ENDPOINT_HACKRF_USB, LS_BORROW_FOX, LS_BORROW_DIRECT);
        if (state == LS_BORROW_PENDING) { s_listen_pending = true; return; }
        if (state == LS_BORROW_BUSY) { say(LS_TEXT(t_scr_fox_that_receiver_would_not, "That receiver would not start")); return; }
    } else ls_radio_borrow_leave(LS_BORROW_FOX);
    ls_dfs_set_owner(0, "fox-hunt");
    if (!ls_dfs_select_slot(0, s_src, s_hz)) { say(LS_TEXT(t_scr_fox_that_receiver_would_not, "That receiver would not start")); return; }
    ls_dfs_set_channels(0, &s_hz, 1, 300);
    { ls_dfs_reading_t junk[16]; while (ls_dfs_take(junk, 16) > 0) {} }
    s_on = true;
}

static void other_radio(void) { ls_fox_hist_clear(&s_hist); s_over_us = 0; s_level = NAN; }
static void forget_turn(void) { ls_brg_clear(&s_bm); ls_brg_hold(&s_bm, false); memset(&s_fit, 0, sizeof(s_fit)); memset(&s_est, 0, sizeof(s_est)); }

static void radio_done(ls_rsel_radio_t r)
{
    static const struct { ls_rsel_radio_t r; ls_dfs_t d; } MAP[] = {
        { LS_RSEL_SDR_RTL, LS_DFS_RTL }, { LS_RSEL_SDR_HACKRF, LS_DFS_HACKRF }, { LS_RSEL_LORA, LS_DFS_LORA },
        { LS_RSEL_CC1101, LS_DFS_CC1101 }, { LS_RSEL_NRF24, LS_DFS_NRF24 }, { LS_RSEL_WIFI, LS_DFS_WIFI }, { LS_RSEL_BLE, LS_DFS_BLE },
    };
    for (unsigned i = 0; i < sizeof(MAP) / sizeof(MAP[0]); i++)
        if (MAP[i].r == r) { if (s_on && s_src != SIM_SOURCE) ls_dfs_stop_slot(0); s_src = MAP[i].d; s_src_chosen = true; forget_turn(); other_radio(); listen(); return; }
    say(LS_TEXT(t_scr_fox_that_radio_has_no, "That radio has no level to turn by"));
}

static void radio_sim(int row)
{
    (void)row;
    if (s_on && s_src != SIM_SOURCE) ls_dfs_stop_slot(0);
    s_src = SIM_SOURCE; s_src_chosen = true; forget_turn(); other_radio(); listen();
}

static void open_radio(void)
{
    static const ls_rsel_extra_t X[] = { { "SIMULATED FOX", "test TX" } };
    const bool tuned = s_tuned && s_on &&
                       (s_src == LS_DFS_RTL || s_src == LS_DFS_HACKRF ||
                        s_src == LS_DFS_LORA || s_src == LS_DFS_CC1101) &&
                       ls_dfs_in_range(s_src, s_hz);
    ls_rsel_open_with_capture(LS_RSEL_FIND, radio_done, X, 1, radio_sim, tuned ? s_hz : 0);
}

static void tune_done(double mhz)
{
    const uint32_t hz = (uint32_t)lround(mhz * 1e6);
    if (s_src != SIM_SOURCE && !ls_dfs_in_range(s_src, hz)) { say(LS_TEXT(t_scr_fox_that_radio_does_not, "That radio does not tune there")); return; }
    s_hz = hz; s_tuned = s_src != SIM_SOURCE; forget_turn(); other_radio();
    if (s_on && s_src != SIM_SOURCE) ls_dfs_set_channels(0, &s_hz, 1, 300);
}

static void open_tune(void) { ls_numpad_open("FOX FREQUENCY", "MHz", s_hz / 1e6, tune_done); }

/* ---------------------------------------------------------------- input -- */

static void take(void)
{
    float bearing = NAN, spread = 10;
    if (s_fit.valid) { bearing = s_fit.bearing; spread = 2 * s_fit.sigma; }
    else if (s_est.valid) { bearing = s_est.bearing; spread = s_est.spread; }
    if (!isfinite(bearing)) { say(LS_TEXT(t_scr_fox_turn_a_slow_full, "Turn a full circle")); return; }
    ls_df_bearing_t b = { .bearing = bearing, .spread = spread < 1 ? 1 : spread, .level = s_sw.top, .time_us = esp_timer_get_time() };
    uint16_t fl;
    if (!ls_rf_where(&b.lat, &b.lon, &fl, NULL)) { say(LS_TEXT(t_scr_fox_no_position_wait_for, "No position: wait for GPS (or rfsim here)")); return; }
    snprintf(b.source, sizeof(b.source), "%.6s %.3f", src_name(), s_hz / 1e6);
    ls_fox_keep(&b);
    ls_fresh_bump(&s_kept);
    forget_turn();
    {
        ls_fox_fix_t f;
        char to[24];
        if (ls_fox_fix_now(&f)) { snprintf(s_say, sizeof(s_say), "Bearing kept; they cross %s away", fk_dist(f.range_m, to, sizeof(to))); s_say_us = esp_timer_get_time(); }
        else say(ls_fox_count() < 2 ? "Bearing kept. The next one, from further along, crosses it" : "Bearing kept. No crossing yet: too much alike");
    }
}

static void open_map(void)
{
    ls_fox_fix_t f;
    double lat, lon; uint16_t fl;
    if (ls_fox_fix_now(&f)) { ls_map_follow_set(false); ls_map_center(f.lat, f.lon); }
    else if (ls_rf_where(&lat, &lon, &fl, NULL)) { ls_map_follow_set(false); ls_map_center(lat, lon); }
    /* Street level, where a heat cell or an ellipse is a few cells across. */
    if (ls_map_zoom() < 16) ls_map_zoom_by(16 - ls_map_zoom());
    const ls_app_t *a = ls_app_by_id("map");
    const int i = a ? ls_tui_screen_index_of(a->screen) : -1;
    if (i >= 0) ls_tui_screen_show(i);
}

/* ------------------------------------------------------------- options -- */

static const char *const METHODS[] = { "PEAK", "NULL", "FIT" };
static int get_method(const ls_opt_t *o) { (void)o; return s_method; }
static void set_method(const ls_opt_t *o, int v) { (void)o; s_method = v; }
static void act_forget(const ls_opt_t *o) { (void)o; forget_turn(); }
static void act_undo(const ls_opt_t *o) { (void)o; say(ls_fox_undo() ? "Last bearing taken back" : "No bearings to take back"); }
static void act_new(const ls_opt_t *o) { (void)o; ls_fox_new(); forget_turn(); }
static void act_load(const ls_opt_t *o) { (void)o; ls_fox_reload(); say(LS_TEXT(t_scr_fox_loading_the_newest_hunt, "Loading the newest hunt from the card")); }
static void act_sim(const ls_opt_t *o)
{
    (void)o;
    if (ls_rfsim_mode() != LS_RFSIM_OFF) { ls_rfsim_off(); say(LS_TEXT(t_scr_fox_simulated_position_off_gps, "Simulated position off: GPS again")); return; }
    double lat = 40.7580, lon = -73.9855; uint16_t fl;
    if (!ls_rf_where(&lat, &lon, &fl, NULL)) { lat = 40.7580; lon = -73.9855; }
    ls_rfsim_walk(lat, lon, 90, 2.0f);
    say(LS_TEXT(t_scr_fox_simulated_walk_east_turn, "Simulated walk east: turn the board to hunt the SIM FOX"));
}
static void show_sim(const ls_opt_t *o, char *out, size_t n) { (void)o; snprintf(out, n, "%s", ls_rfsim_mode() == LS_RFSIM_OFF ? "off" : ls_rfsim_mode() == LS_RFSIM_WALK ? "walking" : "standing"); }
static void show_file(const ls_opt_t *o, char *out, size_t n) { (void)o; snprintf(out, n, "%s", ls_fox_file()[0] ? ls_fox_file() : "none yet"); }

static int get_mo(const ls_opt_t *o) { return mo((unsigned)o->arg); }
static void set_mo(const ls_opt_t *o, int v) { if (mo((unsigned)o->arg) != !!v) s_mo_flip ^= (unsigned)o->arg; }
static const ls_opt_t O_MOTION[] = {
    { .label = "WHEN STILL", .kind = LS_OPT_TOGGLE, .arg = MO_WEIGH, .get = get_mo, .set = set_mo },
    { .label = "FLIP HOLD", .kind = LS_OPT_TOGGLE, .arg = MO_FLIP, .get = get_mo, .set = set_mo },
    { .label = "SHAKE HOLD", .kind = LS_OPT_TOGGLE, .arg = MO_SHAKE, .get = get_mo, .set = set_mo },
    { .label = "LEVEL", .kind = LS_OPT_TOGGLE, .arg = MO_BUBBLE, .get = get_mo, .set = set_mo },
};
static const ls_opt_ctx_t C_MOTION = { .name = "MOTION", .job = -1, .radio = LS_RSEL_NONE, LS_OPT_ROWS(O_MOTION) };
static void sound_set(bool on);
static int get_sound(const ls_opt_t *o) { (void)o; return s_sound; }
static void set_sound(const ls_opt_t *o, int v) { (void)o; sound_set(v != 0); }
static const ls_opt_t O_TURN[] = {
    { .label = "AIM BY", .kind = LS_OPT_CYCLE, .names = METHODS, .n = 3, .get = get_method, .set = set_method, .step = 1 },
    { .label = "FORGET THIS TURN", .kind = LS_OPT_ACTION, .mark = LS_OPT_ERASES, .act = act_forget },
};
static const ls_opt_t O_HUNT[] = {
    { .label = "FILE", .kind = LS_OPT_ACTION, .show = show_file },
    { .label = "UNDO LAST BEARING", .kind = LS_OPT_ACTION, .mark = LS_OPT_ERASES, .act = act_undo },
    { .label = "NEW HUNT", .kind = LS_OPT_ACTION, .mark = LS_OPT_ERASES, .act = act_new },
    { .label = "LOAD LAST HUNT", .kind = LS_OPT_ACTION, .act = act_load },
    { .label = "SIMULATED WALK", .kind = LS_OPT_ACTION, .act = act_sim, .show = show_sim },
};
static const ls_opt_ctx_t C_TURN = { .name = "TURN", .job = -1, .radio = LS_RSEL_NONE, LS_OPT_ROWS(O_TURN) };
static const ls_opt_ctx_t C_HUNT = { .name = "HUNT", .job = -1, .radio = LS_RSEL_NONE, LS_OPT_ROWS(O_HUNT) };
static const ls_opt_t O_ROOT[] = {
    { .label = "SOUND RISES WITH LEVEL", .kind = LS_OPT_TOGGLE, .page_key = 'a', .get = get_sound, .set = set_sound },
    { .label = "TURN", .kind = LS_OPT_MENU, .sub = &C_TURN },
    { .label = "HUNT", .kind = LS_OPT_MENU, .sub = &C_HUNT },
    { .label = "MOTION", .kind = LS_OPT_MENU, .sub = &C_MOTION },
};
static const ls_opt_ctx_t C_ROOT = { .name = "FOX HUNT", .job = -1,
                                     .radio = LS_RSEL_NONE, LS_OPT_ROWS(O_ROOT) };

/* ---------------------------------------------------------------- frame -- */

static void feed(int64_t now)
{
    if (!s_on) return;
    if (s_src == SIM_SOURCE) {
        if (now - s_sim_us < SIM_EVERY_US || !isfinite(s_heading)) return;
        s_sim_us = now;
        double lat, lon; uint16_t fl;
        if (!ls_rf_where(&lat, &lon, &fl, NULL)) {
            /* The pretend fox needs a place to be heard from. */
            ls_rfsim_here(40.7580, -73.9855);
            ls_rf_where(&lat, &lon, &fl, NULL);
        }
        s_level = ls_rfsim_fox_level(lat, lon, s_heading, now);
        s_level_us = now; s_reads++;
        ls_fox_hist_add(&s_hist, s_level, now);
        file(s_heading, s_level, now);
        return;
    }
    ls_dfs_poll_slot(0, &s_st);
    if (!s_st.active || s_st.source != s_src) { s_on = false; say(LS_TEXT(t_scr_fox_another_app_took_the, "Another app took the receiver")); return; }
    /* Static, not on the UI task's stack (see draw). */
    EXT_RAM_BSS_ATTR static ls_dfs_reading_t rd[32];
    const int n = ls_dfs_take(rd, 32);
    for (int i = 0; i < n; i++) {
        if (rd[i].slot != 0 || !isfinite(rd[i].level)) continue;
        file(isfinite(s_heading) ? heading_at(rd[i].us) : NAN, rd[i].level, rd[i].us);
        s_level = rd[i].level; s_level_us = rd[i].us; s_reads++;
        ls_fox_hist_add(&s_hist, s_level, s_level_us);
        if (rd[i].flags & LS_DFS_READ_OVERLOAD) s_over_us = rd[i].us;
    }
}

static void estimate(int64_t now)
{
    if (!s_bm.frozen) ls_df_age(&s_sw, now, AGE_US);     /* held: nothing ages */
    const ls_df_method_t m = (ls_df_method_t)s_method;
    if (!ls_df_fit(&s_sw, m == LS_DF_PEAK ? LS_DF_FIT : m, NULL, &s_fit)) memset(&s_fit, 0, sizeof(s_fit));
    if (!ls_df_estimate(&s_sw, m == LS_DF_FIT ? LS_DF_PEAK : m, &s_est)) memset(&s_est, 0, sizeof(s_est));
    if (m == LS_DF_PEAK) s_fit.valid = false;          /* PEAK aims by the loudest bin alone */
}

/* ---------------------------------------------------------------- sound -- */

#ifdef ESP_PLATFORM
/* The beep: its own small task, so a beep never holds up a frame. It speaks
   only for a level heard in the last second and a half, through the same cue
   path, volume and mute as every other tone. */
static volatile bool s_snd_run, s_snd_live;
static void beeper(void *arg)
{
    (void)arg;
    enum { CAP = 1024 };
    int16_t *pcm = ls_mem_plain(heap_caps_malloc(CAP * sizeof(int16_t), MALLOC_CAP_SPIRAM));
    while (pcm && s_snd_run) {
        const float span = s_sw.top - s_sw.floor > 6 ? s_sw.top - s_sw.floor : 6;
        const float f = (s_level - s_sw.floor) / span;
        if (!isfinite(f) || esp_timer_get_time() - s_level_us > 1500000 || audio_is_muted() || audio_volume_get() <= 0) {
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }
        const ls_fox_beep_t b = ls_fox_beep(f);
        const size_t n = ls_fox_beep_pcm(&b, 16000, 2400, pcm, CAP);
        audio_out_play_now();
        audio_write_cue(pcm, (int)n);
        vTaskDelay(pdMS_TO_TICKS(b.ms + b.gap_ms));
    }
    free(pcm);
    s_snd_live = false;
    ls_task_retire_self();
}
static void sound_step(void)
{
    s_snd_run = s_sound && s_on;
    if (s_snd_run && !s_snd_live) {
        s_snd_live = true;
        if (xTaskCreateWithCaps(beeper, "fox_beep", 3072, NULL, 3, NULL, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) { s_snd_live = false; s_sound = false; say("No memory for the sound"); }
    }
}
static void sound_stop(void) { s_snd_run = false; }
static bool speaker_off(void) { return audio_is_muted() || audio_volume_get() <= 0; }
#else
static void sound_step(void) {}
static void sound_stop(void) {}
static bool speaker_off(void) { return false; }
#endif
static void sound_set(bool on)
{
    s_sound = on;
    say(!on ? "Sound off" : speaker_off() ? "Sound on, but the speaker is muted" : "Sound on: higher and quicker is nearer");
}

/* --------------------------------------------------------------- drawing -- */

static void put(tui_surface *sf, tui_rect c, int x, int y, const char *s, uint8_t at) { tui_put_str(sf, c, x, y, s, at); }

static int covered(void)
{
    int n = 0;
    for (int i = 0; i < LS_DF_BINS; i++) n += s_sw.count[i] > 0;
    return n * 360 / LS_DF_BINS;
}
static bool dbm(void) { return s_src == SIM_SOURCE || (s_src != LS_DFS_RTL && s_src != LS_DFS_HACKRF); }
static bool fresh(void) { return isfinite(s_level) && esp_timer_get_time() - s_level_us < 2000000; }
static float level01(float v)
{
    const float span = s_sw.top - s_sw.floor > 6 ? s_sw.top - s_sw.floor : 6;
    const float f = (v - s_sw.floor) / span;
    return !isfinite(f) ? 0 : f < 0 ? 0 : f > 1 ? 1 : f;
}
/* The bearing the turn points to, and how far either side it may be. */
static bool aim(float *brg, float *spread)
{
    if (s_fit.valid) { *brg = s_fit.bearing; *spread = 2 * s_fit.sigma; return true; }
    if (s_est.valid) { *brg = s_est.bearing; *spread = s_est.spread; return true; }
    return false;
}
/* What a strong signal does to a receiver, said when it is happening. */
static const char *too_strong(void)
{
    if (s_over_us && esp_timer_get_time() - s_over_us < 3000000)
        return strstr(s_st.status, "OVERLOADED") ? "TOO STRONG even at no gain: a smaller antenna, or none" : "TOO STRONG: turning the receiver down";
    if (fresh() && dbm() && s_level > -35) return "VERY STRONG: directions blur; take the antenna off";
    return NULL;
}

static void polar(int cx, int cy, float r, float ry_k, float brg, int *x, int *y)
{
    const float t = brg * 0.0174533f;
    *x = cx + (int)lrintf(r * sinf(t));
    *y = cy - (int)lrintf(r * ry_k * cosf(t));
}

/* Who listens, on what, and whether the compass and the position hold. */
static void head(tui_surface *sf, tui_rect a)
{
    char t[64];
    int x = a.x + 1 + fk_put(sf, a, a.x + 1, a.y, s_on ? CYAN : LS_ATTR_DIM, "%.10s", src_name()) + 2;
    x += fk_put(sf, a, x, a.y, WHITE, a.w >= 50 ? "%.4f MHz" : "%.3f", s_hz / 1e6) + 2;
    const bool hot = ls_fresh(&s_heard, s_reads, 400) > 100;
    fk_put(sf, a, x, a.y, hot ? GREEN : LS_ATTR_DIM, "%s", !s_on ? "idle" : hot ? "(((" : fresh() ? "((" : "silent");
    const ls_brg_head_t *hd = &s_live.head;
    const char *why = hd->why && hd->why[0] ? hd->why : "NO HEADING";
    uint8_t at = hd->state == LS_BRG_HEAD_OK ? CYAN : hd->state == LS_BRG_HEAD_SIM ? MAGENTA : LS_BRG_HEAD_USABLE(hd->state) ? YELLOW : RED;
    if (isfinite(s_heading)) snprintf(t, sizeof(t), "%03.0f %s", s_heading, hd->state == LS_BRG_HEAD_OK ? s_true ? "true" : "magnetic" : why);
    else snprintf(t, sizeof(t), "%s", why);
    if (s_bm.frozen) { snprintf(t, sizeof(t), "HELD"); at = MAGENTA; }
    fk_right(sf, a, a.x + a.w - 1, a.y, at, t);
}

static void scope_body(tui_surface *sf, tui_rect a, bool fill);
/* The scope is art: black, in its own colours, in any scheme. */
static void scope(tui_surface *sf, tui_rect a)
{
    scope_body(sf, a, true);
    ls_dab_art_end();
}

static void scope_body(tui_surface *sf, tui_rect a, bool fill)
{
    const tui_rect in = fk_glass(sf, a, a.w < 32 ? " HEARD " : " WHAT EACH WAY HEARD ");
    if (ls_dui_desk()) ls_dab_art_strip(sf, in);
    else ls_ink_keep(in);
    s_scope = in;
    s_radios_key = tui_rect_make(0, 0, 0, 0);
    if (in.w < 10 || in.h < 6) return;
    const float k = 1 / fk_dot_aspect() > 0 ? fk_dot_aspect() : 1;
    const int cx = in.w, cy = in.h * 2;
    float R = (float)(in.w - 6);
    if (R * k > cy - 6) R = (cy - 6) / k;
    if (!ls_ink_begin_braille(in)) return;
    ls_ink_set_tint(0);
    ls_ink_ellipse(cx, cy, (int)R, (int)(R * k), FK_A(TUI_CYAN), 1, 0);
    for (int q = 1; q < 3; q++) ls_ink_ellipse(cx, cy, (int)(R * q / 3), (int)(R * k * q / 3), FK_A(TUI_BLUE), 1, -3);
    for (int d = 0; d < 360; d += 30) {
        int x0, y0, x1, y1;
        polar(cx, cy, R * 0.94f, k, d, &x0, &y0);
        polar(cx, cy, R, k, d, &x1, &y1);
        ls_ink_line(x0, y0, x1, y1, FK_A(TUI_CYAN), 1, 0);
    }
    /* Each direction heard is a wedge as long and as warm as its level; a
       direction not turned through stays empty. */
    float rad[LS_DF_BINS];
    for (int i = 0; i < LS_DF_BINS; i++) {
        const float v = ls_df_typical(&s_sw, i);
        rad[i] = isfinite(v) ? R * (0.16f + 0.78f * level01(v)) : 0;
        if (!rad[i] || !fill) continue;
        const uint8_t hue = FK_A(fk_heat(level01(v)));
        for (float d = 0.25f; d < 5; d += 0.5f) {
            int x0, y0, x1, y1;
            polar(cx, cy, R * 0.12f, k, i * 5 + d, &x0, &y0);
            polar(cx, cy, rad[i], k, i * 5 + d, &x1, &y1);
            ls_ink_line(x0, y0, x1, y1, hue, 2, 0);
        }
    }
    for (int i = 0; i < LS_DF_BINS; i++) {
        const int j = (i + 1) % LS_DF_BINS;
        int x0, y0, x1, y1;
        if (!rad[i]) continue;
        polar(cx, cy, rad[i], k, i * 5 + 2.5f, &x0, &y0);
        if (rad[j]) polar(cx, cy, rad[j], k, j * 5 + 2.5f, &x1, &y1);
        else polar(cx, cy, rad[i], k, i * 5 + 5, &x1, &y1);
        ls_ink_line(x0, y0, x1, y1, FK_B(fk_heat(rad[i] / R)), 4, 0);
    }
    /* The bearing, with its spread on the rim. */
    float brg = NAN, spread = 0;
    if (aim(&brg, &spread)) {
        for (float d = -spread; d <= spread; d += 1) {
            int x, y;
            polar(cx, cy, R - 1, k, brg + d, &x, &y);
            ls_ink_dot(x, y, YELLOW, 6);
            polar(cx, cy, R - 2, k, brg + d, &x, &y);
            ls_ink_dot(x, y, YELLOW, 6);
        }
        int x, y;
        polar(cx, cy, R + 2, k, brg, &x, &y);
        ls_ink_line(cx, cy, x, y, YELLOW, 7, 0);
        ls_ink_line(cx + 1, cy, x + 1, y, YELLOW, 7, 0);
    }
    /* Where the board points: moves only with the compass. */
    if (isfinite(s_heading)) {
        int x, y;
        polar(cx, cy, R * 0.98f, k, s_heading, &x, &y);
        const uint8_t st = s_live.head.state;
        ls_ink_line(cx, cy, x, y, st == LS_BRG_HEAD_ROUGH ? YELLOW : WHITE, 8, st == LS_BRG_HEAD_ROUGH ? 3 : -3);
    }
    /* The level bubble: off the middle by the tilt, a ring's radius at 30
       degrees; green under 5, yellow under 15. */
    const bool bubble = mo(MO_BUBBLE) && s_live.imu;
    if (bubble) {
        const float r0 = R * 0.10f > 3 ? R * 0.10f : 3;
        const float tx = fmaxf(-1, fminf(1, s_live.roll / 30.0f)), ty = fmaxf(-1, fminf(1, s_live.pitch / 30.0f));
        const float tilt = sqrtf(s_live.roll * s_live.roll + s_live.pitch * s_live.pitch);
        ls_ink_ellipse(cx, cy, (int)r0, (int)(r0 * k), LS_ATTR_DIM, 2, -2);
        const int bx = cx - (int)lrintf(tx * r0), by = cy - (int)lrintf(ty * r0 * k);
        ls_ink_ellipse(bx, by, 1, 1, tilt < 5 ? GREEN : tilt < 15 ? YELLOW : RED, 9, 0);
    }
    /* A bearing kept: one ring out from the centre. */
    const uint8_t kept = ls_fresh_level(&s_kept, 900);
    if (kept) {
        ls_ink_pulse(true);
        const float r = R * (1.0f - kept / 255.0f) + 2;
        ls_ink_ellipse(cx, cy, (int)r, (int)(r * k), MAGENTA, 9, 0);
        ls_ink_pulse(false);
    }
    ls_ink_flush(sf, tui_rect_make(0, -1, 0, 0));
    static const char *const CARD[4] = { "N", "E", "S", "W" };
    for (int c = 0; c < 4; c++) {
        int x, y;
        polar(cx, cy, R + 3, k, c * 90.0f, &x, &y);
        put(sf, in, in.x + (x > cx * 2 - 2 ? in.w - 1 : x / 2), in.y + (y / 4 < in.h ? y / 4 : in.h - 1), CARD[c], c ? CYAN : RED);
    }
    if (isfinite(brg)) {
        char t[8];
        snprintf(t, sizeof(t), " %03.0f ", fmodf(brg + 360, 360));
        int x, y;
        polar(cx, cy, R * 0.60f, k, brg, &x, &y);
        put(sf, in, in.x + x / 2 - 2, in.y + y / 4, t, TUI_ATTR(TUI_BLACK, TUI_YELLOW | TUI_BRIGHT));
    }
    char t[40] = "";
    s_key_compass = false;
    /* RF SURVEY on the receiver, or an SDR another app holds: who, and a key
       to where it is stopped. A compass nobody set up: a key to it. */
    const char *held = s_on ? strstr(s_st.status, " has the SDR") : NULL;
    const int hl = held ? (int)(held - s_st.status) : 0;
    if (hl && ls_radios_open && !s_sw.samples) snprintf(t, sizeof(t), "RADIOS: STOP %.*s", hl > 12 ? 12 : hl, held ? s_st.status : "RF SURVEY");
    else if (s_live.head.state == LS_BRG_HEAD_NOCAL && ls_app_by_id("compass")) { snprintf(t, sizeof(t), "SET UP THE COMPASS"); s_key_compass = true; }
    if (t[0]) {
        const int w = (int)strlen(t) + 4;
        s_radios_key = tui_rect_make(in.x + (in.w - w) / 2, in.y + in.h * 3 / 4 - 1, w, 3);
        tui_fill(sf, s_radios_key, ' ', TUI_ATTR(TUI_BLACK, TUI_YELLOW | TUI_BRIGHT));
        put(sf, in, s_radios_key.x + 2, s_radios_key.y + 1, t, TUI_ATTR(TUI_BLACK, TUI_YELLOW | TUI_BRIGHT));
    }
    if (!LS_BRG_HEAD_USABLE(s_live.head.state)) {
        if (!s_key_compass) {
            snprintf(t, sizeof(t), " %s ", s_live.head.why && s_live.head.why[0] ? s_live.head.why : "NO HEADING");
            put(sf, in, in.x + (in.w - (int)strlen(t)) / 2, in.y + in.h / 4, t,
                TUI_ATTR(TUI_BLACK, (s_live.head.state == LS_BRG_HEAD_BENT ? TUI_RED : TUI_YELLOW) | TUI_BRIGHT));
        }
        if (!hl && !(s_key_compass && in.h < 22)) fk_mid(sf, in, in.y + in.h / 2 + (in.h > 16 ? 3 : 2), LS_ATTR_DIM, ls_fit(in.w - 2, "no heading, so no directions yet", "no heading yet"));
    } else if (!s_sw.samples && !hl)
        fk_mid(sf, in, in.y + in.h / 2 + (in.h > 16 ? 3 : 2), LS_ATTR_DIM, s_on ? ls_fit(in.w - 2, "no direction heard yet", "nothing yet") : ls_fit(in.w - 2, "no receiver is listening", "no receiver"));
}

/* ---- numbers ------------------------------------------------------------ */

static void level_pane(tui_surface *sf, tui_rect a)
{
    const tui_rect in = fk_glass(sf, a, a.w < 22 ? " LEVEL " : " LEVEL NOW ");
    char t[40];
    const bool f = fresh();
    if (f) snprintf(t, sizeof(t), "%.0f", s_level);
    else snprintf(t, sizeof(t), "--");
    const uint8_t hue = fk_heat(level01(s_level));
    const int x = fk_big(sf, in, in.x, in.y, t, f ? FK_B(hue) : LS_ATTR_DIM) + 1;
    put(sf, in, x, in.y + 2, dbm() ? "dBm" : "dB", LS_ATTR_DIM);
    if (in.h > 3) ls_meter_ascii(sf, in, in.x, in.y + 3, in.w, f && s_sw.samples ? level01(s_level) : 0, hue);
    if (in.h > 4 && s_sw.samples) fk_put(sf, in, in.x, in.y + 4, LS_ATTR_DIM, "%.0f to %.0f", s_sw.floor, s_sw.top);
}
static int confidence(void)
{
    ls_brg_fix_t f;
    ls_brg_map_t *m = &s_bm;
    if (!s_sw.samples) return 0;
    ls_brg_fix(m, s_method == LS_DF_NULL ? LS_BRG_NULL : LS_BRG_PEAK, esp_timer_get_time(), AGE_US, &f);
    return f.confidence;
}
static void best_pane(tui_surface *sf, tui_rect a)
{
    const tui_rect in = fk_glass(sf, a, " BEST WAY ");
    char t[40];
    float b = NAN, sp = 0;
    if (aim(&b, &sp)) {
        b = fmodf(b + 360, 360);
        snprintf(t, sizeof(t), "%03.0f", b);
        const int x = fk_big(sf, in, in.x, in.y, t, YELLOW) + 1;
        put(sf, in, x, in.y, ls_geo_compass(b), YELLOW);
        if (in.w >= 20) fk_put(sf, in, x, in.y + 1, LS_ATTR_DIM, "+/- %.0f", sp);
        const float turn = ls_fox_turn(s_heading, b);
        if (isfinite(turn) && in.w >= 20) fk_put(sf, in, x, in.y + 2, fabsf(turn) < 8 ? GREEN : WHITE, fabsf(turn) < 8 ? "ahead" : turn > 0 ? "%.0f >" : "< %.0f", fabsf(turn));
    } else {
        snprintf(t, sizeof(t), "%d", covered());
        const int x = fk_big(sf, in, in.x, in.y, t, WHITE) + 1;
        put(sf, in, x, in.y + 1, "of 360", LS_ATTR_DIM);
        put(sf, in, x, in.y + 2, "turned", LS_ATTR_DIM);
    }
    const int c = confidence();
    if (in.h > 3) ls_meter_ascii(sf, in, in.x, in.y + 3, in.w, c / 100.0f, c > 66 ? TUI_GREEN : c > 33 ? TUI_YELLOW : TUI_RED);
    const float turn = isfinite(b) ? ls_fox_turn(s_heading, b) : NAN;
    if (in.h > 4 && in.w < 20 && isfinite(turn))
        fk_put(sf, in, in.x, in.y + 4, fabsf(turn) < 8 ? GREEN : WHITE, fabsf(turn) < 8 ? "straight ahead" : turn > 0 ? "turn right %.0f" : "turn left %.0f", fabsf(turn));
    else if (in.h > 4) fk_put(sf, in, in.x, in.y + 4, LS_ATTR_DIM, in.w < 24 ? "%d%% sure" : "%d%% sure  %.0f dB deep", c, s_fit.valid ? s_fit.depth : s_est.contrast);
}
static bool hist_get(void *p, int i, float *v)
{
    const int n = *(const int *)p;
    return ls_fox_hist_at(&s_hist, esp_timer_get_time(), n - 1 - i, v);
}
static void history(tui_surface *sf, tui_rect a, const char *title)
{
    const tui_rect in = fk_glass(sf, a, title);
    if (in.h < 1) return;
    int n = in.w * 2;
    if (n > LS_FOX_HIST) n = LS_FOX_HIST;
    float lo = INFINITY, hi = -INFINITY, v;
    for (int i = 0; i < n; i++) if (hist_get(&n, i, &v)) { if (v < lo) lo = v; if (v > hi) hi = v; }
    if (!isfinite(lo)) { fk_put(sf, in, in.x, in.y, LS_ATTR_DIM, "%s", s_on ? in.w < 17 ? "nothing yet" : "nothing heard yet" : in.w < 24 ? "not listening" : "no receiver is listening"); return; }
    if (hi - lo < 12) lo = hi - 12;
    const int rows = in.h > 3 ? in.h - 1 : in.h;
    fk_hills(sf, tui_rect_make(in.x, in.y, in.w, rows), hist_get, &n, n, lo - 1, hi, 0);
    if (rows < in.h) {
        char t[32], sp[16];
        fk_put(sf, in, in.x, in.y + rows, LS_ATTR_DIM, in.w >= 34 ? "%.0f to %.0f %s" : "%.0f to %.0f", lo, hi, dbm() ? "dBm" : "dB");
        snprintf(t, sizeof(t), "the last %s", fk_span((uint32_t)n, sp, sizeof(sp)));
        if (in.w >= 34) fk_right(sf, in, in.x + in.w, in.y + rows, LS_ATTR_DIM, t);
    }
}

/* ---- HUNT: from above ----------------------------------------------------- */

static bool me_at(double *lat, double *lon) { uint16_t fl; return ls_rf_where(lat, lon, &fl, NULL); }

/* Where each bearing was taken and its line, the crossing and its two-sigma
   ellipse, and you; north up, scaled to fit. */
static void plan(tui_surface *sf, tui_rect a, const ls_fox_hunt_t *h)
{
    const tui_rect in = fk_glass(sf, a, " FROM ABOVE ");
    if (in.w < 12 || in.h < 5) return;
    ls_ink_keep(in);
    ls_fox_fix_t fix;
    double mla, mlo;
    const bool have = ls_fox_fix_now(&fix), me = me_at(&mla, &mlo);
    if (!h->n && !me) {
        fk_mid(sf, in, in.y + in.h / 2, WHITE, "No bearings kept, and no position yet");
        return;
    }
    const double lat0 = have ? fix.lat : h->n ? h->b[h->n - 1].lat : mla, lon0 = have ? fix.lon : h->n ? h->b[h->n - 1].lon : mlo;
    const double klat = 111132.0, klon = klat * cos(lat0 * M_PI / 180);
    double w = have ? -2.2 * fix.major_m : -60, e = -w, s = w, n = e;
    #define GROW(la, lo) do { const double x_ = ((lo) - lon0) * klon, y_ = ((la) - lat0) * klat; \
        w = fmin(w, x_); e = fmax(e, x_); s = fmin(s, y_); n = fmax(n, y_); } while (0)
    for (int i = 0; i < h->n; i++) GROW(h->b[i].lat, h->b[i].lon);
    if (me) GROW(mla, mlo);
    #undef GROW
    const float k = fk_dot_aspect();
    const int W = in.w * 2, H = (in.h - 1) * 4;
    double per = (e - w) * 1.12 / W, pv = (n - s) * 1.12 * k / H;      /* metres a dot across */
    if (pv > per) per = pv;
    const double mx = (e + w) / 2, my = (n + s) / 2;
    #define PX(x_) (W / 2 + (int)lround(((x_) - mx) / per))
    #define PY(y_) (H / 2 - (int)lround(((y_) - my) / per * k))
    if (!ls_ink_begin_braille(tui_rect_make(in.x, in.y, in.w, in.h - 1))) return;
    ls_ink_set_tint(0);
    if (have) {
        /* Filled, denser toward the middle: where it probably is. */
        const double ta = fix.major_deg * M_PI / 180;
        for (int ring = 1; ring <= 8; ring++) {
            int px = 0, py = 0;
            for (int j = 0; j <= 60; j++) {
                const double u = j * 2 * M_PI / 60, q = ring / 8.0, p = 2 * q * fix.major_m * cos(u), r = 2 * q * fix.minor_m * sin(u);
                const int x = PX(p * sin(ta) + r * cos(ta)), y = PY(p * cos(ta) - r * sin(ta));
                if (j) ls_ink_line(px, py, x, y, ring == 8 ? RED : FK_A(TUI_RED), ring == 8 ? 6 : 2, ring == 8 ? 0 : -1 - ring / 2);
                px = x; py = y;
            }
        }
    }
    const double far = hypot(e - w, n - s) * 2;
    for (int i = 0; i < h->n; i++) {
        const ls_df_bearing_t *b = &h->b[i];
        const double x = (b->lon - lon0) * klon, y = (b->lat - lat0) * klat;
        const bool newest = i == h->n - 1;
        for (int side = -1; side <= 1; side++) {
            const double t = (b->bearing + side * b->spread / 2) * M_PI / 180;
            if (side && !newest) continue;
            ls_ink_line(PX(x), PY(y), PX(x + far * sin(t)), PY(y + far * cos(t)), side ? FK_A(TUI_YELLOW) : newest ? YELLOW : FK_A(TUI_YELLOW), side ? 3 : 5, side ? 4 : 0);
        }
    }
    ls_ink_flush(sf, tui_rect_make(0, -1, 0, 0));
    for (int i = 0; i < h->n; i++) {
        const int x = PX((h->b[i].lon - lon0) * klon) / 2, y = PY((h->b[i].lat - lat0) * klat) / 4;
        char t[4];
        snprintf(t, sizeof(t), "%d", i + 1);
        if (x >= 0 && x < in.w && y >= 0 && y < in.h - 1) put(sf, in, in.x + x, in.y + y, t, TUI_ATTR(TUI_BLACK, TUI_YELLOW | (i == h->n - 1 ? TUI_BRIGHT : 0)));
    }
    if (have) put(sf, in, in.x + PX(0) / 2, in.y + PY(0) / 4, "X", TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_RED));
    if (me) put(sf, in, in.x + PX((mlo - lon0) * klon) / 2, in.y + PY((mla - lat0) * klat) / 4, "@", WHITE);
    #undef PX
    #undef PY
    put(sf, in, in.x + in.w - 3, in.y, "N ^", RED);
    fk_scale(sf, in, in.x, in.y + in.h - 1, in.w / 3, per * 2, FK_A(TUI_CYAN));
    if (!h->n) fk_mid(sf, in, in.y, YELLOW, "No bearings kept yet");
}
/* The crossing in figures and every bearing, newest first. */
static void spot(tui_surface *sf, tui_rect a, const ls_fox_hunt_t *h)
{
    char t[96], u[24], v[24];
    ls_fox_fix_t fix;
    double la, lo;
    const bool have = ls_fox_fix_now(&fix);
    const tui_rect in = fk_glass(sf, a, a.w < 26 ? have ? " HERE " : " KEPT " : have ? " PROBABLY HERE " : " BEARINGS ");
    int y = in.y;
    if (have) {
        double brg = fix.bearing, m = fix.range_m;
        if (me_at(&la, &lo)) ls_geo_bearing_range(la, lo, fix.lat, fix.lon, &brg, &m);
        fk_dist(m, t, sizeof(t));
        char *unit = strchr(t, ' ');
        if (unit) *unit++ = 0;
        const int x = fk_big(sf, in, in.x, y, t, RED) + 1;
        put(sf, in, x, y + 2, unit ? unit : "", RED);
        snprintf(t, sizeof(t), "%03.0f %s", brg, ls_geo_compass(brg));
        if (in.w >= 34) {
            fk_right(sf, in, in.x + in.w, y, WHITE, t);
            snprintf(t, sizeof(t), "inside %s x %s", fk_len(4 * fix.major_m, u, sizeof(u)), fk_len(4 * fix.minor_m, v, sizeof(v)));
            fk_right(sf, in, in.x + in.w, y + 1, LS_ATTR_DIM, t);
            snprintf(t, sizeof(t), "%d lines cross%s", fix.used, fix.behind ? ", some do not" : "");
            fk_right(sf, in, in.x + in.w, y + 2, fix.behind ? YELLOW : LS_ATTR_DIM, t);
            y += 4;
        } else {
            put(sf, in, in.x, y + 3, t, WHITE);
            fk_put(sf, in, in.x, y + 4, LS_ATTR_DIM, "+/- %s", fk_len(2 * fix.major_m, u, sizeof(u)));
            y += 6;
        }
    } else {
        fk_put(sf, in, in.x, y, YELLOW, "%s", h->n > 1 ? ls_fit(in.w, "These do not cross", "No crossing") : h->n ? ls_fit(in.w, "One line, no crossing yet", "One line") : ls_fit(in.w, "Two that cross give a spot", "None kept"));
        y += 2;
    }
    for (int i = h->n - 1; i >= 0 && y < in.y + in.h; i--, y++) {
        const ls_df_bearing_t *b = &h->b[i];
        const uint8_t at = i == h->n - 1 ? YELLOW : FK_A(TUI_YELLOW);
        const int x = in.x + fk_put(sf, in, in.x, y, at, "%2d  %03.0f %-3s", i + 1, b->bearing, ls_geo_compass(b->bearing)) + 1;
        if (in.w < 34) continue;
        fk_put(sf, in, x, y, LS_ATTR_DIM, "+/-%2.0f", b->spread / 2);
        fk_put(sf, in, x + 8, y, FK_A(fk_heat(level01(b->level))), "%4.0f", b->level);
        double brg, m;
        if (me_at(&la, &lo)) {
            ls_geo_bearing_range(la, lo, b->lat, b->lon, &brg, &m);
            if (m < 5) snprintf(t, sizeof(t), "here");
            else snprintf(t, sizeof(t), "from %s %s", fk_dist(m, u, sizeof(u)), ls_geo_compass(brg));
        } else snprintf(t, sizeof(t), "%.5f, %.5f", b->lat, b->lon);
        fk_right(sf, in, in.x + in.w, y, LS_ATTR_DIM, t);
    }
    if (y < in.y + in.h && in.w >= 34 && ls_fox_file()[0]) fk_put(sf, in, in.x, in.y + in.h - 1, LS_ATTR_DIM, "%.*s", in.w, ls_fox_status());
}

/* ---- WALK: the way to go -------------------------------------------------- */

typedef enum { TO_NOTHING, TO_SPOT, TO_BEST, TO_KEPT, TO_SIDE } to_t;
static to_t target(const ls_fox_hunt_t *h, float *brg, double *m)
{
    ls_fox_fix_t fix;
    double la, lo, b, sp = 0;
    float f, s;
    (void)sp;
    if (ls_fox_fix_now(&fix) && me_at(&la, &lo)) { ls_geo_bearing_range(la, lo, fix.lat, fix.lon, &b, m); *brg = (float)b; return TO_SPOT; }
    *m = 0;
    if (h->n) {
        /* One line is not a place: a second one from the side makes it one. */
        *brg = ls_fox_sideways(h->b[h->n - 1].bearing, s_heading);
        return TO_SIDE;
    }
    if (aim(&f, &s)) { *brg = f; return TO_BEST; }
    return TO_NOTHING;
}
static void arrow(tui_surface *sf, tui_rect in, float brg, uint8_t at)
{
    const float up = isfinite(s_heading) ? s_heading : 0, k = fk_dot_aspect();
    const int cx = in.w, cy = in.h * 2;
    float R = (float)(in.w - 4);
    if (R * k > cy - 4) R = (cy - 4) / k;
    if (R < 6 || !ls_ink_begin_braille(in)) return;
    ls_ink_set_tint(0);
    ls_ink_ellipse(cx, cy, (int)R, (int)(R * k), FK_A(TUI_CYAN), 1, 0);
    for (int d = 0; d < 360; d += 15) {
        int x0, y0, x1, y1;
        polar(cx, cy, R * (d % 90 ? 0.95f : 0.88f), k, d - up, &x0, &y0);
        polar(cx, cy, R, k, d - up, &x1, &y1);
        ls_ink_line(x0, y0, x1, y1, d ? FK_A(TUI_CYAN) : RED, 1, 0);
    }
    if (isfinite(brg)) {
        /* Straight up is straight ahead when the compass holds, else north. */
        const float a = brg - up;
        for (float w = -7; w <= 7; w += 0.7f) {
            int x0, y0, x1, y1;
            const float t = a * 0.0174533f, r = w / 100 * R;
            polar(cx, cy, R * 0.55f, k, a + 180, &x0, &y0);
            polar(cx, cy, R * 0.35f, k, a, &x1, &y1);
            const int ox = (int)lrintf(r * cosf(t)), oy = (int)lrintf(r * k * sinf(t));
            ls_ink_line(x0 + ox, y0 + oy, x1 + ox, y1 + oy, at, 4, 0);
        }
        int tx, ty, xl, yl, xr, yr;
        polar(cx, cy, R * 0.86f, k, a, &tx, &ty);
        polar(cx, cy, R * 0.45f, k, a - 42, &xl, &yl);
        polar(cx, cy, R * 0.45f, k, a + 42, &xr, &yr);
        for (int i = 0; i <= 80; i++) ls_ink_line(tx, ty, xl + (xr - xl) * i / 80, yl + (yr - yl) * i / 80, at, 5, 0);
    }
    ls_ink_flush(sf, tui_rect_make(0, -1, 0, 0));
    int x, y;
    polar(cx, cy, R * 0.80f, k, -up, &x, &y);
    put(sf, in, in.x + x / 2, in.y + y / 4, "N", RED);
}
static void walk_words(tui_surface *sf, tui_rect a, const ls_fox_hunt_t *h, to_t to, float brg, double m)
{
    static const char *const T[] = { " THE WAY ", " TO THE SPOT ", " STRONGEST THIS WAY ", " STRONGEST THIS WAY ", " TO THE SIDE, FOR A CROSSING " };
    const tui_rect in = fk_glass(sf, a, T[to]);
    char t[80], u[24];
    int y = in.y;
    if (to == TO_NOTHING) {
        const int c = covered();
        snprintf(t, sizeof(t), "%d", c);
        const int x = fk_big(sf, in, in.x, y, t, WHITE) + 1;
        const bool thin = in.x + in.w - x < 21;
        put(sf, in, x, y + 1, thin ? "of 360" : "of 360 turned", LS_ATTR_DIM);
        put(sf, in, x, y + 2, thin ? "no way yet" : c ? "no way stands out yet" : "no way known yet", YELLOW);
        y += 4;
    } else {
        if (to == TO_SPOT) {
            fk_dist(m, t, sizeof(t));
            char *unit = strchr(t, ' ');
            if (unit) *unit++ = 0;
            const int x = fk_big(sf, in, in.x, y, t, GREEN) + 1;
            put(sf, in, x, y + 2, unit ? unit : "", GREEN);
        } else {
            snprintf(t, sizeof(t), "%03.0f", fmodf(brg + 360, 360));
            const int x = fk_big(sf, in, in.x, y, t, to == TO_SIDE ? MAGENTA : YELLOW) + 1;
            put(sf, in, x, y + 2, ls_geo_compass(brg), to == TO_SIDE ? MAGENTA : YELLOW);
        }
        const float turn = ls_fox_turn(s_heading, brg);
        if (!isfinite(turn)) snprintf(t, sizeof(t), "north is up");
        else if (fabsf(turn) < 8) snprintf(t, sizeof(t), "straight ahead");
        else snprintf(t, sizeof(t), "turn %s %.0f", turn > 0 ? "right" : "left", fabsf(turn));
        const int ty = in.w >= 34 ? y : y + 3;
        if (in.w >= 34) fk_right(sf, in, in.x + in.w, ty, isfinite(turn) && fabsf(turn) < 8 ? GREEN : WHITE, t);
        else put(sf, in, in.x, ty, t, isfinite(turn) && fabsf(turn) < 8 ? GREEN : WHITE);
        if (to == TO_SPOT) {
            snprintf(t, sizeof(t), "%03.0f %s", brg, ls_geo_compass(brg));
            if (in.w >= 34) fk_right(sf, in, in.x + in.w, y + 1, LS_ATTR_DIM, t);
        }
        y += in.w >= 34 ? 4 : 5;
    }
    /* Hotter or colder: the last second and a half against the last eight. */
    float heat = 0;
    const int tr = ls_brg_trend(&s_bm, esp_timer_get_time(), &heat);
    if (y < in.y + in.h) {
        fk_put(sf, in, in.x, y, TUI_ATTR(TUI_BLACK, tr > 0 ? TUI_RED | TUI_BRIGHT : tr < 0 ? TUI_CYAN : TUI_WHITE), " %s %+.0f dB ", tr > 0 ? "HOTTER" : tr < 0 ? "COLDER" : "STEADY", heat);
        if (in.w >= 34) fk_right(sf, in, in.x + in.w, y, LS_ATTR_DIM, ls_brg_motion_name(s_live.motion));
        y++;
    }
    /* Against the last bearing kept: what the level alone says of distance. */
    if (h->n && fresh() && y < in.y + in.h) {
        const ls_df_bearing_t *b = &h->b[h->n - 1];
        float now = NAN, v;
        for (int i = 0; i < 6; i++) if (ls_fox_hist_at(&s_hist, esp_timer_get_time(), i, &v) && !(v < now)) now = v;
        const float d = now - b->level;
        char name[16];
        snprintf(name, sizeof(name), "%.6s %.3f", src_name(), s_hz / 1e6);
        if (isfinite(d) && !strcmp(name, b->source)) {
            snprintf(u, sizeof(u), "%+.0f dB since #%d", d, h->n);
            if (fabsf(d) < 3 || in.w < 34) snprintf(t, sizeof(t), "%s", u);
            else snprintf(t, sizeof(t), "%s: in the open, %.1fx as %s", u, d > 0 ? 1 / ls_fox_nearer(d) : ls_fox_nearer(d), d > 0 ? "near" : "far");
            put(sf, in, in.x, y, t, d > 0 ? YELLOW : LS_ATTR_DIM);
        }
    }
}

/* ---- the frame ------------------------------------------------------------- */

static void open_mark(void)
{
    ls_fox_fix_t f;
    if (!ls_fox_fix_now(&f)) { say("Nothing to mark until two bearings cross"); return; }
    char name[24];
    snprintf(name, sizeof(name), "FOX %.3f", s_hz / 1e6);
    ls_marks_load();
    if (ls_marks_add(f.lat, f.lon, LS_MARK_STAR, name) < 0) { say("The map has no room for another marker"); return; }
    say(ls_marks_save() ? "The spot is marked on the map" : "Marked; the card did not take it");
}

#define KEYS 5
static int page_keys(ls_btn_t b[KEYS], const ls_fox_hunt_t *h)
{
    static char src[16];
    snprintf(src, sizeof(src), "%.10s", src_name());
    const bool aimed = s_fit.valid || s_est.valid, crossed = h->n > 1;
    ls_fox_fix_t f;
    int n = 0;
    const ls_btn_t take_k = { "TAKE", aimed ? "bearing" : "turn", 'k', aimed, !aimed, false };
    const ls_btn_t snd = { "SOUND", s_sound ? "on" : "off", 'a', s_sound, false, false };
    if (s_page == PG_TURN) {
        b[n++] = take_k;
        b[n++] = (ls_btn_t){ "RADIO", src, 'r', s_on, false, false };
        b[n++] = (ls_btn_t){ "TUNE", "MHz", 't', false, s_src == SIM_SOURCE, false };
        b[n++] = snd;
    } else if (s_page == PG_HUNT) {
        b[n++] = (ls_btn_t){ "MAP", "show it", 'm', false, false, crossed };
        b[n++] = (ls_btn_t){ "MARK", "the spot", 'p', false, !ls_fox_fix_now(&f), false };
        b[n++] = (ls_btn_t){ "UNDO", "last", 'u', false, !h->n, false };
        b[n++] = (ls_btn_t){ "NEW", "hunt", 'n', false, !h->n, false };
    } else {
        b[n++] = take_k;
        b[n++] = snd;
        b[n++] = (ls_btn_t){ "MAP", "show it", 'm', false, false, false };
    }
    b[n++] = ls_opt_button(&C_ROOT);
    return n;
}

static void body(tui_surface *sf, tui_rect r, const ls_fox_hunt_t *h)
{
    const bool wide = r.w >= 90, side = wide || r.h < 30;
    head(sf, tui_rect_make(r.x, r.y, r.w, 1));
    r.y++; r.h--;
    /* Side by side, the round instrument takes the width of its circle. */
    int w = side ? (int)((4 * (r.h - 2) - 6) / fk_dot_aspect() / 2) + 8 : r.w;
    if (side && w > r.w - (wide ? 40 : 19)) w = r.w - (wide ? 40 : 19);
    if (s_page == PG_TURN) {
        if (wide) {
            scope(sf, tui_rect_make(r.x, r.y, w, r.h));
            const tui_rect q = tui_rect_make(r.x + w, r.y, r.w - w, r.h);
            const int nh = q.h >= 14 ? 7 : 5;
            level_pane(sf, tui_rect_make(q.x, q.y, q.w / 2, nh));
            best_pane(sf, tui_rect_make(q.x + q.w / 2, q.y, q.w - q.w / 2, nh));
            history(sf, tui_rect_make(q.x, q.y + nh, q.w, q.h - nh), " LEVEL OVER TIME ");
        } else if (side) {
            scope(sf, tui_rect_make(r.x, r.y, w, r.h));
            const tui_rect q = tui_rect_make(r.x + w, r.y, r.w - w, r.h);
            const int nh = q.h >= 14 ? 7 : q.h / 2;
            best_pane(sf, tui_rect_make(q.x, q.y, q.w, nh));
            level_pane(sf, tui_rect_make(q.x, q.y + nh, q.w, q.h - nh > 7 ? 7 : q.h - nh));
            if (q.h - nh - 7 > 4) history(sf, tui_rect_make(q.x, q.y + nh + 7, q.w, q.h - nh - 7), " HISTORY ");
        } else {
            int sh = (int)(((r.w - 4) * 2 - 2) * fk_dot_aspect() + 6) / 4 + 3;
            if (sh > r.h - 14) sh = r.h - 14;
            scope(sf, tui_rect_make(r.x, r.y, r.w, sh));
            const tui_rect q = tui_rect_make(r.x, r.y + sh, r.w, r.h - sh);
            level_pane(sf, tui_rect_make(q.x, q.y, q.w / 2, 7));
            best_pane(sf, tui_rect_make(q.x + q.w / 2, q.y, q.w - q.w / 2, 7));
            history(sf, tui_rect_make(q.x, q.y + 7, q.w, q.h - 7), " LEVEL OVER TIME ");
        }
    } else if (s_page == PG_HUNT) {
        if (side) {
            const int pw = wide ? r.w - 46 : r.w - 20;
            plan(sf, tui_rect_make(r.x, r.y, pw, r.h), h);
            spot(sf, tui_rect_make(r.x + pw, r.y, r.w - pw, r.h), h);
        } else {
            int sh = 8 + h->n;
            if (sh > r.h / 3) sh = r.h / 3;
            plan(sf, tui_rect_make(r.x, r.y, r.w, r.h - sh), h);
            spot(sf, tui_rect_make(r.x, r.y + r.h - sh, r.w, sh), h);
        }
    } else {
        float brg = NAN;
        double m = 0;
        const to_t to = target(h, &brg, &m);
        const uint8_t at = to == TO_SPOT ? GREEN : to == TO_SIDE ? MAGENTA : YELLOW;
        if (side) {
            const tui_rect g = tui_rect_make(r.x, r.y, w, r.h), q = tui_rect_make(r.x + w, r.y, r.w - w, r.h);
            const tui_rect in = fk_glass(sf, g, isfinite(s_heading) ? " UP IS AHEAD " : " NORTH IS UP ");
            ls_ink_keep(in);
            arrow(sf, in, brg, at);
            const int nh = q.h >= 14 ? 9 : q.h;
            walk_words(sf, tui_rect_make(q.x, q.y, q.w, nh), h, to, brg, m);
            if (q.h - nh > 3) history(sf, tui_rect_make(q.x, q.y + nh, q.w, q.h - nh), wide ? " LEVEL OVER TIME " : " LEVEL ");
        } else {
            const int nh = 9, hh = r.h > 44 ? 11 : 8, gh = r.h - nh - hh;
            const tui_rect in = fk_glass(sf, tui_rect_make(r.x, r.y, r.w, gh), isfinite(s_heading) ? " UP IS AHEAD " : " NORTH IS UP ");
            ls_ink_keep(in);
            arrow(sf, in, brg, at);
            walk_words(sf, tui_rect_make(r.x, r.y + gh, r.w, nh), h, to, brg, m);
            history(sf, tui_rect_make(r.x, r.y + gh + nh, r.w, hh), " LEVEL OVER TIME ");
        }
    }
}
static const char *news(uint8_t *at)
{
    static char t[96];
    const char *w = too_strong();
    if (w) { *at = TUI_ATTR(TUI_BLACK, TUI_RED | TUI_BRIGHT); return w; }
    if (s_say[0] && esp_timer_get_time() - s_say_us < 6000000) { *at = WHITE; return s_say; }
    *at = LS_ATTR_DIM;
    if (s_bm.frozen) { *at = MAGENTA; return "The turn is held: nothing goes in or fades"; }
    if (s_on && s_bm.why_out == 2) { *at = YELLOW; return "Walking: levels move HOTTER and COLDER only"; }
    if (s_on && s_bm.why_out == 1 && s_bm.kept_out) { *at = YELLOW; return "Levels wait for a heading"; }
    const int n = ls_fox_count();
    if (ls_fox_file()[0]) snprintf(t, sizeof(t), "%d bearing%s in %s", n, n == 1 ? "" : "s", ls_fox_file());
    else if (n) snprintf(t, sizeof(t), "%d bearing%s kept, not on the card yet", n, n == 1 ? "" : "s");
    else snprintf(t, sizeof(t), "No bearings kept in this hunt");
    return t;
}

#if LS_TUI_HAS_COMPACT
/* The desk window: Hunt and Radio menus over one toolbar of the same keys. */
static bool key(ls_tk_t k, char ch);
static const char *const DESK_MENUS[] = { "Hunt", "View", "Radio" };
static void desk_fill(int menu, ls_dui_menu_t *m)
{
    const bool aimed = s_fit.valid || s_est.valid;
    if (menu == 0) {
        ls_dui_menu_item(m, "Take a bearing", "K", LS_DAB_CH('k'), aimed ? 0 : LS_DUI_OFF);
        ls_dui_menu_item(m, "Forget this turn", "F", LS_DAB_CH('f'), 0);
        ls_dui_menu_item(m, "Undo last bearing", "U", LS_DAB_CH('u'), ls_fox_count() ? 0 : LS_DUI_OFF);
        ls_dui_menu_rule(m);
        ls_dui_menu_item(m, "Mark the spot", "P", LS_DAB_CH('p'), 0);
        ls_dui_menu_item(m, "Bearings on MAP", "M", LS_DAB_CH('m'), 0);
        ls_dui_menu_item(m, "New hunt", "N", LS_DAB_CH('n'), 0);
        ls_dui_menu_rule(m);
        ls_dui_menu_item(m, "Options...", "O", LS_DAB_CH('o'), 0);
    } else if (menu == 1) {
        for (int i = 0; i < PG_N; i++) { const char d[2] = {(char)('1' + i), 0}; ls_dui_menu_item(m, TAB[i].name, d, LS_DAB_CH('1' + i), s_page == i ? LS_DUI_CHECK : 0); }
    } else {
        ls_dui_menu_item(m, "Receiver...", "R", LS_DAB_CH('r'), 0);
        ls_dui_menu_item(m, "Tune...", "T", LS_DAB_CH('t'), s_src == SIM_SOURCE ? LS_DUI_OFF : 0);
        ls_dui_menu_item(m, "Sound", "A", LS_DAB_CH('a'), s_sound ? LS_DUI_CHECK : 0);
    }
}
static const ls_dab_t DAB = { DESK_MENUS, 3, desk_fill, key, NULL, TUI_RED };
#endif

static void draw_content(tui_surface *sf, tui_rect area);
static void draw(tui_surface *sf, tui_rect area)
{
    if (s_listen_pending) listen();
    tui_rect body=ls_rf_aux_begin(area,LS_GAIN_FOX,&gain_owner);
    draw_content(sf,body);
    ls_rf_aux_draw(sf,area);
}

static void draw_content(tui_surface *sf, tui_rect area)
{
    const int64_t now = esp_timer_get_time();
    read_heading(now);
    feed(now);
    estimate(now);
    sound_step();
    /* Static: the hunt's copy is most of a kilobyte and the UI task's stack
       overflowed on it once. Only the UI task draws. */
    EXT_RAM_BSS_ATTR static ls_fox_hunt_t h;
    ls_fox_get(&h);
    if (area.w < 36 || area.h < 16) { ls_panel_notice(sf, area, NULL, "Enlarge the pane", NULL); return; }
    ls_btn_t b[KEYS];
    const int nb = page_keys(b, &h);
    uint8_t at;
    const char *say_now = news(&at);
#if LS_TUI_HAS_COMPACT
    if (ls_dui_desk()) {
        char right[24];
        snprintf(right, sizeof(right), "%d bearing%s", h.n, h.n == 1 ? "" : "s");
        body(sf, tui_rect_make(area.x + 1, area.y + 2, area.w - 2, area.h - 3), &h);
        ls_tui_status_set(say_now, NULL);
        ls_dab_frame(sf, area, &DAB, b, nb, right);
        ls_dab_end(sf, area, &DAB);
        return;
    }
#endif
    const bool low = area.w >= 90 || area.h < 34;
    const int th = low ? 3 : 5, kh = ls_btn_page_height(low ? 4 : 6);
    fk_tabs(sf, tui_rect_make(area.x, area.y, area.w, th), TAB, PG_N, s_page, s_tab);
    body(sf, tui_rect_make(area.x, area.y + th, area.w, area.h - th - kh - 1), &h);
    ls_safe_line(sf, area, area.y + area.h - kh - 1, say_now, at);
    uint8_t hues[KEYS];
    for (int i = 0; i < nb; i++) hues[i] = i == nb - 1 ? TUI_CYAN : TAB[s_page].hue;
    if (kh) ls_btn_bar_radio(sf, tui_rect_make(area.x, area.y + area.h - kh, area.w, kh), b, nb, -1, 0,
                             LS_BTN_RADIO_RAISED, 1, hues);
    else ls_btn_bar_raised_slot(sf, tui_rect_make(area.x, area.y, area.w, 0), b, nb, -1, LS_BTN_SLOT_SCREEN);
}

static bool key(ls_tk_t k, char ch)
{
    if (ls_rf_aux_key(&gain_owner,k,ch)) return true;
#if LS_TUI_HAS_COMPACT
    if (ls_tui_compact() && ls_dab_key(&DAB, k, ch)) return true;
#endif
    if (k == LS_TK_TAB || k == LS_TK_RIGHT) { s_page = (s_page + 1) % PG_N; return true; }
    if (k == LS_TK_LEFT) { s_page = (s_page + PG_N - 1) % PG_N; return true; }
    if (k == LS_TK_ENTER) { take(); return true; }
    if (k != LS_TK_CHAR) return false;
    if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
    if (ch >= '1' && ch < '1' + PG_N) { s_page = ch - '1'; return true; }
    switch (ch) {
    case 'r': open_radio(); return true;
    case 't': if (s_src != SIM_SOURCE) open_tune(); return true;
    case 'k': case ' ': take(); return true;
    case 'm': open_map(); return true;
    case 'p': open_mark(); return true;
    case 'u': act_undo(NULL); return true;
    case 'n': act_new(NULL); say("A new hunt; the old one stays on the card"); return true;
    case 'a': sound_set(!s_sound); return true;
    case 'f': forget_turn(); return true;
    case 'h': ls_brg_hold(&s_bm, !s_bm.frozen); say(s_bm.frozen ? "Turn held" : "Turn going on"); return true;
    case 'x': {
        if (!s_radios_key.w) return false;
        const ls_app_t *a = ls_app_by_id("compass");
        const int i = s_key_compass && a ? ls_tui_screen_index_of(a->screen) : -1;
        if (i >= 0) ls_tui_screen_show(i);
        else if (!s_key_compass) ls_radios_open();
        return true;
    }
    default: return ls_opt_key(&C_ROOT, ch);
    }
}

static bool touch(int col, int row)
{
    if (ls_rf_aux_touch(&gain_owner,col,row)) return true;
#if LS_TUI_HAS_COMPACT
    if (ls_tui_compact() && ls_dab_touch(&DAB, col, row)) return true;
#endif
    if (s_page == PG_TURN && s_radios_key.w && tui_rect_contains(s_radios_key, col, row)) return key(LS_TK_CHAR, 'x');
    const int t = fk_tab_at(s_tab, PG_N, col, row);
    if (t >= 0) { s_page = t; return true; }
    const int b = ls_btn_hit(col, row);
    if (b >= 0) {
        EXT_RAM_BSS_ATTR static ls_fox_hunt_t h;
        ls_fox_get(&h);
        ls_btn_t k[KEYS];
        if (b < page_keys(k, &h)) return key(LS_TK_CHAR, k[b].key);
    }
    return true;
}

static void enter(void)
{
    ls_brg_live_begin();
    if (!s_src_chosen) {
        /* The receiver COMPASS FIND would use, else the pretend fox. */
        const ls_rsel_radio_t r = ls_rsel_effective(LS_RSEL_FIND);
        s_src = r == LS_RSEL_SDR_RTL ? LS_DFS_RTL : r == LS_RSEL_SDR_HACKRF ? LS_DFS_HACKRF :
                r == LS_RSEL_LORA ? LS_DFS_LORA : r == LS_RSEL_CC1101 ? LS_DFS_CC1101 : SIM_SOURCE;
        if (s_src != SIM_SOURCE && ls_dfs_unavailable(s_src)) s_src = SIM_SOURCE;
        /* A simulated position set on the console means a simulated hunt. */
        if (ls_rfsim_mode() != LS_RFSIM_OFF) s_src = SIM_SOURCE;
        if (s_src == LS_DFS_LORA && !ls_dfs_in_range(s_src, s_hz)) {
            s_hz = 433920000;
            s_tuned = false;
        }
    }
    listen();
}

static void leave(void)
{
    s_listen_pending = false;
    ls_radio_borrow_leave(LS_BORROW_FOX);
    (void)ls_rfs_borrow_dfs(1, false);
    sound_stop();
    if (s_on && s_src != SIM_SOURCE) ls_dfs_stop_slot(0);
    s_on = false;
    ls_brg_live_end();
}

/* Sideways on the square glass: the next page. */
static bool swipe(int dx, int dy, int col, int row) { (void)dy; (void)col; (void)row; return dx && key(dx < 0 ? LS_TK_RIGHT : LS_TK_LEFT, 0); }

const ls_tui_screen_t ls_scr_fox = {
    .name = "FOX HUNT",
    .enter = enter,
    .leave = leave,
    .draw = draw,
    .key = key,
    .touch = touch,
    .swipe = swipe,
    .hold_auto_rotation = true,
};
