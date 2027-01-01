#include "core/ls_mem_plain.h"
#include "core/ls_base64.h"
#include "core/ls_static_task.h"
#include "tui/apps/example_app.h"
#include "adsb_app.h"
#include "tui/ls_sweep_ui.h"
#include "tui/ls_sweep_app.h"
#include "tui/ls_lap_pins.h"
#include "tui/ls_rid_ui.h"
#include "tui/ls_drone_watch.h"
#include "digi_engine.h"
#include "tui/ls_compass_live.h"
#include "tui/ls_tmach_decode.h"
#include "core/ls_tmach.h"
/* T-Display: the TUI shell, the panel it owns, and its console commands. */
#include "compact_ui.h"
#include "ls_board.h"
#include "ls_profile.h"
#include "ls_textpack.h"
#include "ls_errlog.h"
#if LS_HAS_COMPACT_UI
#include "ls_panel.h"
#if LS_HAS_LAKE_TV
/* LAKE TV (board/lr2021_tv.inc, scr_tv.c): the receiver runs on this loop
   while it plays, and its picture can be refreshed between full frames. */
extern "C" bool tv_service(void);
extern "C" unsigned tv_menu_ms(void);
extern "C" bool tv_refresh_video(uint32_t);
extern "C" void ls_tui_tv_video(bool);
extern "C" void tv_panel_presented(uint32_t,uint32_t,uint32_t,uint32_t,uint32_t);
extern "C" int tv_wait_ms(int);
extern "C" bool ls_tv_running(void);
#else
static inline bool tv_service(void) { return false; }
static inline unsigned tv_menu_ms(void) { return 0; }
static inline bool tv_refresh_video(uint32_t) { return false; }
static inline void ls_tui_tv_video(bool) {}
static inline void tv_panel_presented(uint32_t,uint32_t,uint32_t,uint32_t,uint32_t) {}
static inline int tv_wait_ms(int ms) { return ms; }
#endif
extern "C" bool ls_lap_sound_playing(void) __attribute__((weak));
#include "ls_panel_ws.h"
#include "tui/ls_rterm.h"
#include "ls_cast.h"
#include "ls_netcon.h"
#include "tui/ls_input_ev.h"
#include "tui/ls_slide_ui.h"
#if LS_HAS_SLIDES
#include "driver/gpio.h"
#endif
#if LS_HAS_DESK
#include "tui/desk/ls_desk.h"
#define LS_DESK_BUILD 1
#else
#define LS_DESK_BUILD 0
static inline bool ls_desk_focused(void) { return false; }
#endif
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "soc/assist_debug_reg.h"
#include "soc/soc.h"
#include "ls_keypad.h"
#include "tui/ls_map.h"
#include "tui/ls_rffe_ui.h"
#include "tui/ls_cartocore_map.h"
#include "ls_keymap.h"
#include "ls_spi.h"
#include "ls_mixrf.h"
#include "ls_lora.h"
#include "ls_lora_port.h"
#include "ls_lora_lr20xx.h"
/* Only in builds that probe for an LR20xx (ls_lora_lr20xx.c). */
extern "C" void lr20xx_tx_grid_for(uint32_t hz, int32_t ppb, lr20xx_tx_grid_t *out) __attribute__((weak));
#include "lr2021_survey.h"
#include "ls_tx_unlock.h"
#include "lr_wf_session.h"
#include "ls_sigid_lr.h"
extern "C" {
#include "lr_iq_spectrum.h"   /* a C header without its own guards */
}
#include "lr_ddc.h"
#include <math.h>
#include "adsb_app.h"
#include "tui/ls_field.h"
#include "tui/ls_experiments.h"
#include "tui/ls_meters.h"
#include "rec_watch.h"
#include "sx1262_console.h"
#if defined(__has_include)
#  if __has_include("private_console.h")
#    include "private_console.h"
#  endif
#endif
#include "ls_gps.h"
#include "ls_rtc.h"
#include "ls_gauge.h"
/* The nine-axis sensor, for auto-rotate. */
#include "ls_imu.h"
#include "ls_imu_pose_policy.h"
#include "ui_stall.h"
#include "ls_safe_mode.h"
#include "ls_vitals.h"
#include "ls_nodes.h"
/* Whether the wall clock is real yet, for the status row's clock. */
#include "ls_time.h"
#include "ls_tz.h"
#if LS_HAS_SLIDES
#include "w16_tv.h"
#endif
#include "ls_haptic.h"
#include "ls_mesh.h"
#include "tui/ls_tui.h"
#include "tui/ls_tui_idle.h"
#include "tui/ls_ui_perf.h"
#include "panic_crumb.h"
#include "tui/ls_theme.h"
#include "tui/ls_i18n.h"
#include "tui/ls_tui_screen.h"
#include "tui/ls_lock.h"
/* Notices from apps that are not the one on screen. */
#include "tui/ls_notify.h"

extern "C" bool ls_scr_mesh_notice(ls_notice_t *out);
extern "C" bool rec_watch_notify(const char *peer, const char *text)
{ return ls_mesh_queue_dm(peer, text); }
extern "C" void ls_scr_fm_show_page(int page);
extern "C" void ls_cell_publish(void);
/* FREQS (ls_freqs.h): its action, the UI task's share and the console. */
extern "C" void ls_freqs_register(void);
extern "C" void ls_freqs_tick(void);
/* MUSIC: a close that had to wait keeps the speaker until it is retried. */
extern "C" void ls_freqs_console_register(void);
/* LSX, the LakeShark link: home base and field unit sync (ls_lsx_svc.h). */
extern "C" void ls_lsx_console_register(void);
extern "C" void ls_nodes_console_register(void);
extern "C" void ls_inbox_console_register(void);
extern "C" void ls_bridge_console_register(void);
/* WARDRIVE (a module): its session runs on after the app is left. */
extern "C" bool ls_wardrive_running(void);
extern "C" bool ls_party_running(void);
extern "C" bool ls_rtltcp_running(void);
extern "C" bool ls_learn_poll(ls_notice_t *out);     /* learn/ln_run.c */
extern "C" bool ls_routines_running(void);
extern "C" void ls_rterm_picture_tx(uint32_t *bytes, uint32_t *lines, uint32_t *captures) __attribute__((weak));
extern "C" void ls_carto_boot_reads_done(void) __attribute__((weak));
extern "C" bool cell_report_transport_known(const char *peer)
{return ls_mesh_peer_known(peer);}
extern "C" bool cell_report_transport_send(const char *peer,const char *text)
{return ls_mesh_queue_dm(peer,text);}
extern "C" int cell_report_transport_state(const char *peer,const char *text)
{return ls_mesh_dm_state(peer,text);}
#include "tui/ls_tui_touch.h"
#include "tui/ls_back_path.h"
#include "tui/ls_touch_mailbox.h"
#include <limits.h>
#include <algorithm>
#include "tui/ls_pull.h"
#include "tui/ls_keyboard.h"
#include "tui/ls_numpad.h"
#include "tui/ls_tui_png.h"
#include "tui/ls_app.h"
#include "tui/ls_app_docs.h"
#include "tui/bridge/ls_bridge_run.h"
#include "tui/ls_rfs_run.h"
#include "tui/ls_icons.h"
#include "audio_player.h"
#include "tui/ls_splash.h"
#include "esp_app_desc.h"
#include "tui/ls_tui_density.h"
/* For the waterfall's own numbers in 'tui cost'. */
#include "tui/ls_waterfall.h"
#include "tui/ls_wf_source.h"
#include "tui/ls_value.h"
#include "tui/ls_action.h"
#include "tui/ls_userapp.h"
#include "tui/ls_lap.h"
#include "tui/ls_store.h"
#include "tui/ls_mod.h"
#include "tui/ls_psram_room.h"
#include "tui/ls_netui.h"
#include "ls_touch.h"
#include "esp_timer.h"
#include "soc/soc.h"
#include "esp_cpu.h"
#include "esp_rom_sys.h"
#include "esp_memory_utils.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_console.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"
#include "driver/uart.h"
#include "esp_heap_caps.h"
#include "esp_attr.h"
#include "ls_flash_task.h"
#include "nvs.h"
#include "ls_wifi.h"
#include "ls_ota.h"
#include "ls_packs.h"
#include "ls_c6_update.h"
#include "tui/ls_wireless.h"
/* No LVGL shell headers: see compact_ui_start. */
extern "C" {
#include "ls_sdcard.h"
#include "ls_chandb_board.h"
#include "cell_performance.h"
#include "settings.h"
#include "display_ctl.h"
#include "touch_lat.h"
#include "tui/ls_power.h"
#include "tui/ls_saver.h"
#include "ls_log_line.h"
#include "ls_nvs_safe.h"
#include "app_registry.h"
/* The audio diagnostic and the test tone: the console is where the
   speaker chain gets tested, because it is the only place that can report
   what every link is set to. */
#include "ls_audio_hw.h"
#include "tone.h"
#include "audio_out.h"
}
#include <dirent.h>
#include <sys/stat.h>
#include <fcntl.h>
#include "esp_rom_crc.h"
#include <unistd.h>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#if LS_HAS_USB_DIAG
#include "tab5_diag.h"
#endif

/* Single writer: the TUI owns the rings. The console's existing command lock
 * serializes requests; release/acquire transfers ownership of the snapshot.
 * No new lock, allocation, sorting or waiting on the frame path. */
static EXT_RAM_BSS_ATTR ls_ui_perf_t s_perf;
static EXT_RAM_BSS_ATTR ls_ui_perf_snapshot_t s_perf_snapshot;
static EXT_RAM_BSS_ATTR char s_perf_screen[64];
static unsigned s_perf_request; /* 0 idle, 1 snapshot, 2 reset, 3 live, 4 fast */
static bool s_tray_fast = true;
static bool s_tray_fast_snapshot;
struct TrayPerf {
    ls_ui_perf_ring_t frame;
    ls_tui_tray_cost_t cost;
    uint32_t count, max_us, app_us, resume_max_us;
    int screen;
    bool was_frozen;
};
static EXT_RAM_BSS_ATTR TrayPerf s_tray_perf, s_tray_snapshot;

static void tui_tray_frame(const ls_tui_tray_cost_t &cost, uint32_t total, uint32_t draw)
{
    if (s_tray_perf.was_frozen && !cost.frozen && total > s_tray_perf.resume_max_us)
        s_tray_perf.resume_max_us = total;
    s_tray_perf.was_frozen = cost.frozen;
    if (!cost.moving || !cost.present_us) return;
    ls_ui_perf_sample(&s_tray_perf.frame, total);
    if (++s_tray_perf.count == 1 || total > s_tray_perf.max_us) {
        s_tray_perf.max_us = total;
        s_tray_perf.app_us = draw > cost.tray_us ? draw - cost.tray_us : 0;
        s_tray_perf.cost = cost;
        s_tray_perf.screen = ls_tui_screen_current();
    }
}

/* Frames that took longer than a tenth of a second, with the phase that held
 * them and the screen they were on. Each frame is timed whole, keys and taps
 * included: a key handler waiting on a radio used to fall outside the timed
 * part, so `perf` read clean while an app froze in front of you. */
#define TUI_SLOW_US 100000
#define TUI_SLOW_LOG_US 250000
#define TUI_SLOW_N 8
/* Split input where it can wait. Keep just the longest interval, with
 * literal names so an unloaded app can never leave a dangling pointer. */
struct TuiInputCost {
    int64_t last;
    int64_t us;
    const char *step;
    void mark(const char *name, int64_t now = esp_timer_get_time())
    {
        if (now - last > us) { us = now - last; step = name; }
        last = now;
    }
};
struct TuiSlow {
    uint32_t at_ms, ms, flash_ms, step_ms;
    uint8_t phase;
    char screen[14];
    const char *step;
};
static const char *const TUI_PHASE[4] = { "input", "poll", "draw", "present" };
static EXT_RAM_BSS_ATTR TuiSlow s_slow[TUI_SLOW_N], s_slow_snap[TUI_SLOW_N];
static unsigned s_slow_count, s_slow_snap_count;
static int64_t s_slow_logged_us;
/* flash_us: of the frame, the time spent in the flash worker's queue and
 * work (ls_nvs_time_take_us): a slow frame that was waiting on storage. */
static void tui_slow_frame(int64_t start, int64_t draw, int64_t polled, int64_t present, int64_t end,
                           uint32_t flash_us, const TuiInputCost &input)
{
    if (end - start < TUI_SLOW_US) return;
    const int64_t part[4] = { draw - start, polled - draw, present - polled, end - present };
    uint8_t phase = 0;
    for (uint8_t i = 1; i < 4; i++) if (part[i] > part[phase]) phase = i;
    TuiSlow &e = s_slow[s_slow_count % TUI_SLOW_N];
    e.at_ms = (uint32_t)(end / 1000);
    e.ms = (uint32_t)((end - start) / 1000);
    e.phase = phase;
    e.flash_ms = flash_us / 1000;
    e.step = phase ? TUI_PHASE[phase] : input.step;
    e.step_ms = (uint32_t)((phase ? part[phase] : input.us) / 1000);
    const char *name = ls_tui_screen_name(ls_tui_screen_current());
    snprintf(e.screen, sizeof(e.screen), "%s", name ? name : "none");
    for (char *c = e.screen; *c; ++c) if ((unsigned char)*c <= ' ' || *c == '=') *c = '_';
    s_slow_count++;
    /* Long enough to feel: say so in the log, once a second at most. */
    if (end - start >= TUI_SLOW_LOG_US && end - s_slow_logged_us >= 1000000) {
        s_slow_logged_us = end;
        ESP_LOGW("tui", "slow frame: %lu ms in %s (%s, storage %lu ms, %s %lu ms)", (unsigned long)e.ms,
                 e.screen, TUI_PHASE[phase], (unsigned long)e.flash_ms, e.step, (unsigned long)e.step_ms);
    }
}

/* The first frames of a screen: which was the longest, where it spent its
   time and who had the cores. A line by itself when it could be seen, and
   `perf` has the last one. */
#define TUI_OPEN_SAY_US 33000
static EXT_RAM_BSS_ATTR ls_ui_open_t s_open, s_open_snap;
static uint32_t s_open_frame;
static void tui_open_say(const ls_ui_open_t *o)
{
    static EXT_RAM_BSS_ATTR char text[2][340];          /* the UI and the console, each its own */
    LS_PLAIN_STATIC(text);
    char *const line = text[o == &s_open];
    const char *name = ls_tui_screen_name(o->screen);
    ls_ui_open_line(o, name ? name : "none", line, sizeof(text[0]));
    printf("%s\n", line);
}
static void tui_open_frame(int64_t start, int64_t draw, int64_t polled, int64_t present, int64_t end)
{
    const uint32_t part[4] = { (uint32_t)(draw - start), (uint32_t)(polled - draw),
                               (uint32_t)(present - polled), (uint32_t)(end - present) };
    if (ls_ui_open_frame(&s_open, ls_tui_screen_current(), part, panic_crumb_who(), s_open_frame) &&
        s_open.us >= TUI_OPEN_SAY_US) tui_open_say(&s_open);
}

static void tui_perf_service()
{
    const unsigned request = __atomic_load_n(&s_perf_request, __ATOMIC_ACQUIRE);
    if (!request) return;
    ls_ui_perf_snapshot(&s_perf, esp_timer_get_time(), &s_perf_snapshot);
    s_slow_snap_count = s_slow_count;
    memcpy(s_slow_snap, s_slow, sizeof(s_slow));
    s_open_snap = s_open;
    s_tray_snapshot = s_tray_perf;
    if (request >= 3) {
        s_tray_fast = request == 4;
        ls_tui_tray_fast(s_tray_fast);
        s_tray_perf = s_tray_snapshot = {};
    }
    s_tray_fast_snapshot = s_tray_fast;
    if (request == 2) {
        ls_ui_perf_reset(&s_perf);
        s_slow_count = 0;
        s_tray_perf = {};
    }
    const char *name = ls_tui_screen_name(ls_tui_screen_current());
    snprintf(s_perf_screen, sizeof(s_perf_screen), "%s", name ? name : "none");
    for (char *c = s_perf_screen; *c; ++c)
        if ((unsigned char)*c <= ' ' || *c == '=') *c = '_';
    __atomic_store_n(&s_perf_request, 0, __ATOMIC_RELEASE);
}

/* A board can start landscape (the Tab5 is held sideways); a saved turn wins. */
#ifndef LS_BOARD_DEFAULT_ROTATION
#define LS_BOARD_DEFAULT_ROTATION 0
#endif
static int s_rotation = LS_BOARD_DEFAULT_ROTATION;
/* How the drawn picture lies in its buffer: a live turn only turns the glass. */
#if defined(LS_BOARD_LIVE_TURN)
#define PICTURE_ROTATION 0
#else
#define PICTURE_ROTATION s_rotation
#endif
static bool s_touch_ok;
#define TOUCH_TASK_STACK_BYTES 3072
/* USB/Wi-Fi startup leaves enough internal RAM in aggregate but not always a
   contiguous 3 KB heap block.  Touch is permanent and fixed-size, so reserve
   its stack/TCB at link time instead of making input depend on boot-time heap
   fragmentation. */
static RTC_NOINIT_ATTR StackType_t
    s_touch_stack[TOUCH_TASK_STACK_BYTES / sizeof(StackType_t)]
    __attribute__((aligned(16)));
static StaticTask_t s_touch_tcb;
struct TouchSample { uint16_t x,y; bool pressed; int64_t received; bool probe; ls_touch_motion_t motion; };
static TouchSample s_touch={};
static bool s_touch_reserved;
static unsigned s_last_back_px;
static uint32_t s_last_back_dispatch_us;
static portMUX_TYPE s_touch_lock=portMUX_INITIALIZER_UNLOCKED;
static TouchSample touch_snapshot()
{
    portENTER_CRITICAL(&s_touch_lock);
    TouchSample sample=s_touch;
    portEXIT_CRITICAL(&s_touch_lock);
    return sample;
}
/* Every press and release the sampler saw, in order.

   The TUI reads touch once a frame, and a frame is 30-60 ms. A quick tap, or
   the short lift between two taps on the same key, fits inside one frame and
   was lost when the TUI only saw the latest sample - repeated taps on DEL
   merged into one. The sampler runs every 10 ms and queues each edge, and
   the TUI replays them in order. */
#define TOUCH_EDGES 16
static ls_touch_mailbox_t<TouchSample, TOUCH_EDGES> s_touch_events;
static struct {
    const ls_app_t *app;
    int screen, turn, w, h, edge;
    bool enabled;
    unsigned generation;
    unsigned cue;
} s_back_input;

/* The small side cue uses the scan buffer only during a pixel transfer.
   The screen builds the app's frame without this lock, so a long app draw
   cannot keep the sampler from presenting the cue. */
static StaticSemaphore_t s_cue_lock_mem;
static SemaphoreHandle_t s_cue_lock;
static struct {
    ls_panel_fb_t fb;
    unsigned shown;
} s_back_cue;
static EXT_RAM_BSS_ATTR uint16_t s_back_saved[LS_BACK_SWELL_SAVE][LS_BACK_SWELL_DEPTH];

static ls_back_paint_t touch_back_swell(unsigned cue)
{
    const auto shape = ls_back_swell(cue);
    return {shape, {
        ls_tui_ink565(TUI_BLACK),
        ls_tui_ink565(ls_slide_bar_colour(TUI_YELLOW, shape.lit, false)),
        ls_tui_ink565(ls_slide_bar_colour(TUI_YELLOW, shape.lit, true)),
    }};
}

static void touch_back_pixels(const ls_panel_fb_t &fb, const ls_back_paint_t &self,
                              const ls_back_paint_t &other, bool paint, int &low, int &high)
{
    ls_back_pixels(fb.pixels, fb.width, fb.height, &self, &other, s_back_saved, paint, &low, &high);
}

/* Rows the cue was lifted off for a frame, not on the glass yet. */
static int s_back_low = INT_MAX, s_back_high;

/* Off, before the grid draws its frame. The app's black over the cue's looks
   like the cue: lifted afterwards, it would put back what the app had there
   before, the last app's words on HOME. And a waterfall that moves its own
   pixels would take the cue along. */
static void touch_back_lift()
{
    const unsigned shown = __atomic_load_n(&s_back_cue.shown, __ATOMIC_RELAXED);
    ls_panel_fb_t fb;
    if (!shown || !ls_panel_fb(&fb)) return;
    if (fb.pixels == s_back_cue.fb.pixels && fb.width == s_back_cue.fb.width && fb.height == s_back_cue.fb.height)
        touch_back_pixels(fb, touch_back_swell(shown), touch_back_swell(0), false, s_back_low, s_back_high);
    __atomic_store_n(&s_back_cue.shown, 0u, __ATOMIC_RELAXED);
}

static void touch_back_paint(unsigned cue, bool refresh = false)
{
    const unsigned shown = __atomic_load_n(&s_back_cue.shown, __ATOMIC_RELAXED);
    if (shown == cue && !refresh) return;
    ls_panel_fb_t fb;
    if (!ls_panel_fb(&fb)) return;
    const bool same = fb.pixels == s_back_cue.fb.pixels &&
                      fb.width == s_back_cue.fb.width && fb.height == s_back_cue.fb.height;
    const auto old = touch_back_swell(same ? shown : 0);
    const auto next = touch_back_swell(cue);
    int low = s_back_low, high = s_back_high;
    s_back_low = INT_MAX; s_back_high = 0;
    /* Restore only the pixels leaving the swell. Overlap keeps its saved
       background and receives at most one write before the row present. */
    if (shown != cue) touch_back_pixels(fb, old, next, false, low, high);
    touch_back_pixels(fb, next, old, true, low, high);
    s_back_cue.fb = fb;
    __atomic_store_n(&s_back_cue.shown, cue, __ATOMIC_RELAXED);
    if (low < high) ls_panel_fb_present_rows(low, high);
}

static int tui_present_with_back()
{
    if (!s_cue_lock) return ls_tui_present();
    xSemaphoreTake(s_cue_lock, portMAX_DELAY);
    touch_back_lift();
    const int drawn = ls_tui_present();
    touch_back_paint(__atomic_load_n(&s_back_input.cue, __ATOMIC_ACQUIRE), true);
    xSemaphoreGive(s_cue_lock);
    return drawn;
}
/* Given with each injected key or tap, and each touch edge, so the UI loop
   takes it now rather than at the end of its 40 ms sleep; not the task
   notification, which starts sessions. */
static SemaphoreHandle_t s_tui_wake;
static uint32_t s_tui_beat;      /* one per session loop pass; the stall check reads it */
static ls_idle_t s_idle;   /* idle cadence state and counters, `tui idle` */
/* Why a frame was held at full rate, one counter each (`tui idle why`). */
enum { IDLE_B_DESK, IDLE_B_FULL, IDLE_B_RTERM, IDLE_B_REC, IDLE_B_WF, IDLE_B_TOUCH, IDLE_B_EDGE, IDLE_B_N };
static const char *const IDLE_B_NAME[IDLE_B_N] = { "desk build", "full-screen app", "remote terminal", "recorder",
                                                   "waterfall source", "touch held", "touch edge" };
static uint32_t s_idle_busy_n[IDLE_B_N];
static uint32_t s_idle_busy_last;
/* LS-1246: a touch controller gone quiet on its bus behind a dark screen
   looked exactly like nobody touching it. Bus errors and bad reports (not
   idle polls, which read false too) are timed for `display`, and a run of
   them past a second is logged once, with how long it lasted. */
static volatile uint32_t s_touch_run_max_ms;
static volatile int64_t s_touch_last_ok_us;
/* `touch` and the gate's per-app sweep: the sampler's gaps between reads, and
   probes from a marked edge to the end of the frame that took it (touch_lat.h).
   Under s_touch_lock. s_probe_taken is when the UI took a probe, 0 when none
   waits for its frame to end; s_probe_done counts answered probes. */
static touch_lat_t s_tlat;
static int64_t s_probe_taken_from;
static volatile uint32_t s_probe_done;
#if LS_HAS_TOUCH_RECOVER
/* Touch is the board's only input: a controller missing at start is probed
   again every 2 s, and one that stops answering for 1 s is reopened. */
#define TOUCH_RECOVER 1
#endif
#if LS_HAS_SLIDES
/* The controller pulses its line for each new report: read then, not at the
   next 10 ms tick. The tick stays, as the lift and the missing-part checks
   need it. A line that never pulses costs nothing. */
static uint32_t s_touch_pulses;
/* From a finger landing on an edge to its sheet coming to rest, this task
   moves the sheet itself, straight after the read: it outranks the UI task,
   so a TV picture being decoded there (34 ms) cannot hold a slide up. The UI
   task hands over with s_lead and does no drawing until it is false again. */
static ls_slide_ring_t s_slide_lat, s_slide_blit, s_slide_gap, s_slide_first;
static volatile bool s_lead, s_lead_lifted;
static void slide_lead(const TouchSample &s)
{
    static int64_t last;
    static uint16_t x, y;
    if (s_lead_lifted) {                        /* let go: gliding to its end */
        if (s.pressed || !ls_slide_glide()) s_lead = false;
        return;
    }
    if (!s.pressed) {
        last = 0;
        s_lead_lifted = ls_slide_lift(s.received);
        if (!s_lead_lifted || !ls_slide_glide()) s_lead = false;
        return;
    }
    const bool moved = s.x != x || s.y != y;
    x = s.x; y = s.y;
    const int64_t t0 = esp_timer_get_time();
#if defined(LS_SWIPE_TRIAL)
    ls_big_sample(s.received);
#endif
    const ls_sg_t r = ls_slide_follow(s.x, s.y, s.received);
    if (r == LS_SG_DRAG && moved) {
        const int64_t t1 = esp_timer_get_time();
        ls_slide_ring_add(&s_slide_lat, t1 - s.received);
        ls_slide_ring_add(&s_slide_blit, t1 - t0);
        if (last) ls_slide_ring_add(&s_slide_gap, t1 - last);
        last = t1;
    }
    if (r != LS_SG_WAIT && r != LS_SG_DRAG) { last = 0; s_lead = false; }
}
/* `slide test`: this task draws a finger in place of the controller's, at
   its own pace and after the same read. */
static struct { int x0, y0, x1, y1, steps; volatile int left; volatile bool stay; } s_fake;
#if defined(LS_SWIPE_TRIAL)
/* A finger by the clock: where it is does not depend on how often it is read. */
static struct { int64_t t0; int ms; volatile bool on, hold; } s_stroke;   /* hold: stays down at the end until `slide let` */
static bool slide_stroke_next(TouchSample *s, int64_t now)
{
    if (!s_stroke.on) return false;
    if (!s_stroke.t0) s_stroke.t0 = now;
    const int64_t t = now - s_stroke.t0, all = (int64_t)s_stroke.ms * 1000;
    const int64_t k = t > all ? all : t;
    int x = s_fake.x0 + (int)((s_fake.x1 - s_fake.x0) * k / all), y = s_fake.y0 + (int)((s_fake.y1 - s_fake.y0) * k / all);
    ls_slide_raw(&x, &y);
    s->x = (uint16_t)x; s->y = (uint16_t)y;
    s->pressed = t <= all || s_stroke.hold;
    if (!s->pressed) s_stroke.on = false;
    return true;
}
#endif
static bool slide_fake_next(TouchSample *s)
{
    const int left = s_fake.left;
    if (left <= 0) return false;
    const int at = s_fake.steps + 2 - left;     /* 0..steps held, then the lift */
    const int k = at > s_fake.steps ? s_fake.steps : at;
    s->x = (uint16_t)(s_fake.x0 + (s_fake.x1 - s_fake.x0) * k / s_fake.steps);
    s->y = (uint16_t)(s_fake.y0 + (s_fake.y1 - s_fake.y0) * k / s_fake.steps);
    s->pressed = left > 1;
    if (!s_fake.stay || at < s_fake.steps) s_fake.left = left - 1;       /* stay: the finger rests at the end */
    return true;
}
#if !defined(LS_BOARD_TOUCH_INT_GPIO)
/* The line is on the I/O expander: read by the clock. */
static inline void touch_line_start() {}
static void touch_wait()
{
    if (s_lead && ls_big_pace()) return;
    vTaskDelay(pdMS_TO_TICKS(s_lead ? ls_big_mode.poll_ms : 10));
}
#else
static void IRAM_ATTR touch_isr(void *)
{
    BaseType_t woke=pdFALSE;
    s_touch_pulses++;
    vTaskNotifyGiveFromISR((TaskHandle_t)&s_touch_tcb,&woke);
    if(woke) portYIELD_FROM_ISR();
}
static void touch_line_start()
{
    const gpio_num_t pin=(gpio_num_t)LS_BOARD_TOUCH_INT_GPIO;
    gpio_set_direction(pin,GPIO_MODE_INPUT);
    gpio_pullup_en(pin);
    const esp_err_t e=gpio_install_isr_service(0);
    if(e!=ESP_OK && e!=ESP_ERR_INVALID_STATE) return;
    gpio_set_intr_type(pin,GPIO_INTR_NEGEDGE);
    if(gpio_isr_handler_add(pin,touch_isr,nullptr)==ESP_OK) gpio_intr_enable(pin);
}
static void touch_wait()
{
    vTaskDelay(pdMS_TO_TICKS(2));                 /* never more than 500 reads a second */
    (void)ulTaskNotifyTake(pdTRUE,pdMS_TO_TICKS(8));
}
#endif
#else
static inline void touch_line_start() {}
static inline void touch_wait() { vTaskDelay(pdMS_TO_TICKS(10)); }
#endif
static void touch_task(void *)
{
    touch_line_start();
    TouchSample sample={};
    bool was=false;
    ls_back_path_t back_path = {};
    TouchSample back_start = {};
    unsigned back_generation = 0;
    bool back_discard = false;
    uint16_t last_x=0,last_y=0;
    int64_t last_ok=0;
    unsigned missed=0;                            /* failed reads in a row */
    int64_t run_from=0;
    bool run_logged=false;
    int64_t last_read=0;
#ifdef TOUCH_RECOVER
    int64_t last_probe=0;
    unsigned fails=0, reopens=0;
#endif
    for(;;) {
        const int64_t now=esp_timer_get_time();
        if(last_read){
            const int64_t gap=now-last_read;
            portENTER_CRITICAL(&s_touch_lock);
            touch_lat_gap(&s_tlat,gap>0xFFFFFFFFll?0xFFFFFFFFu:(uint32_t)gap);
            portEXIT_CRITICAL(&s_touch_lock);
        }
        last_read=now;
#ifdef TOUCH_RECOVER
        if(!s_touch_ok) {
            if(now-last_probe>=2000000) {
                last_probe=now;
                if(ls_touch_init()==ESP_OK) {
                    s_touch_ok=true;
                    ESP_LOGI("tdp_ui","touch: found at %d s",(int)(now/1000000));
                }
            }
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
#endif
        const unsigned errors=ls_touch_bus_errors();
        bool ok=ls_touch_read(&sample.x,&sample.y,&sample.pressed);
        if(ls_touch_bus_errors()==errors) {
            if(run_from) {
                const uint32_t ms=(uint32_t)((now-run_from)/1000);
                if(ms>s_touch_run_max_ms) s_touch_run_max_ms=ms;
                if(run_logged) ESP_LOGW("touch","bus back after %lu ms of errors",(unsigned long)ms);
                run_from=0; run_logged=false;
            }
            s_touch_last_ok_us=now;
        } else {
            if(!run_from) run_from=now;
            if(!run_logged && now-run_from>1000000) {
                ESP_LOGW("touch","bus errors for 1 s (screen %s)",display_ctl_off()?"off":"on");
                run_logged=true;
            }
        }
#ifdef TOUCH_RECOVER
        if(ok) fails=0;
        else if(++fails>=100) {
            fails=0;
            if(reopens<1000) reopens++;
            if(reopens<=5 || reopens%100==0)
                ESP_LOGW("tdp_ui","touch: no answer for 1 s, reopening (%u)",reopens);
            ls_touch_close();
            s_touch_ok=false;
            last_probe=now;
        }
#endif
        if(ok) { last_ok=now; missed=0; }
        else sample.pressed=touch_hold(was,++missed,now-last_ok);
#if LS_HAS_SLIDES
#if defined(LS_SWIPE_TRIAL)
        const bool simulated = slide_stroke_next(&sample, now) || slide_fake_next(&sample);
#else
        const bool simulated = slide_fake_next(&sample);
#endif
        if (simulated) { ok=true; missed=0; }
#endif
        sample.received=now;
        sample.probe=false;
        if(sample.pressed){last_x=sample.x;last_y=sample.y;}
        else {sample.x=last_x;sample.y=last_y;}
        static ls_touch_path_t path;
        if (was || sample.pressed) {
            ls_touch_track(&path,!was,sample.x,sample.y,now);
            if (!ok && missed && !sample.pressed && was) path.motion.cancelled=true;
            sample.motion=path.motion;
        }
#if LS_HAS_SLIDES
        const bool slide_owns = s_lead;
#else
        const bool slide_owns = false;
#endif
        const bool invalid = sample.motion.cancelled ||
            (was && !sample.pressed && ls_touch_cancel_take()) ||
            ls_tui_touch_fingers() > 1;
        if (invalid) {
            path.motion.cancelled = true;
            sample.motion.cancelled = true;
        }

        bool queued = false;
        portENTER_CRITICAL(&s_touch_lock);
        const bool first = sample.pressed && !was;
        if (first) {
            back_start = sample;
            back_generation = s_back_input.generation;
            back_discard = false;
        }
        int x = sample.x, y = sample.y;
        ls_back_upright(s_back_input.turn, s_back_input.w, s_back_input.h, &x, &y);
        /* The top and bottom corners stay with the pull-down and tray. */
        /* A dimmed screen is still read: the swipe lights it and goes back. */
        const bool eligible = s_back_input.enabled && !display_ctl_off() && !slide_owns &&
            s_back_input.generation == back_generation &&
            (!first || (y >= LS_BACK_EDGE && y < s_back_input.h - LS_BACK_EDGE));
        const ls_back_result_t result = ls_back_path_zone(&back_path, s_back_input.edge, first, sample.pressed,
            eligible, invalid, x, y, now);
        if (result == LS_BACK_ACCEPT) {
            /* Presses waiting for a previous view must never hit its successor. */
            s_last_back_px = (unsigned)back_path.x;
            s_touch_events.recognize(now, back_generation);
            queued = true;
        } else if (result == LS_BACK_CANCEL) {
            back_discard = true;
        } else if (result == LS_BACK_GIVE) {
            queued = s_touch_events.push(back_start);
            if (!sample.pressed) queued = s_touch_events.push(sample) || queued;
        } else if (result == LS_BACK_PASS && !back_discard && sample.pressed != was) {
            queued = s_touch_events.push(sample);
        }
        const bool hidden = result == LS_BACK_HOLD || back_discard;
        const bool moved = sample.pressed && !hidden && was &&
                           (sample.x != s_touch.x || sample.y != s_touch.y);
        s_touch = sample;
        s_touch_reserved = hidden;
        unsigned cue = 0;
        if (s_touch_events.back.at || (result == LS_BACK_HOLD && back_path.forward))
            cue = ls_back_cue(y, s_back_input.turn, back_path.drag,
                              s_touch_events.back.at || back_path.far);
        if (s_touch_events.back.at && result != LS_BACK_ACCEPT)
            cue = __atomic_load_n(&s_back_input.cue, __ATOMIC_RELAXED);
        __atomic_store_n(&s_back_input.cue, cue, __ATOMIC_RELEASE);
        portEXIT_CRITICAL(&s_touch_lock);
        if (!slide_owns && s_cue_lock && (cue || __atomic_load_n(&s_back_cue.shown, __ATOMIC_RELAXED)) &&
            xSemaphoreTake(s_cue_lock, 0) == pdTRUE) {
            touch_back_paint(__atomic_load_n(&s_back_input.cue, __ATOMIC_ACQUIRE));
            xSemaphoreGive(s_cue_lock);
        }
#if LS_HAS_SLIDES
        const bool led=s_lead;
        if(led) slide_lead(sample);
        if ((queued || (led ? !s_lead : moved || (first && hidden))) && s_tui_wake) xSemaphoreGive(s_tui_wake);
#else
        if ((queued || moved || (first && hidden)) && s_tui_wake) xSemaphoreGive(s_tui_wake);
#endif
        was=sample.pressed;
        touch_wait();
    }
}
#if LS_HAS_SLIDES
/* A finger the slides gave back: the app sees it from where it landed. */
static TouchSample s_replay[2];
static unsigned s_replay_n, s_replay_at;
#endif
static bool touch_edge_pending()
{
#if LS_HAS_SLIDES
    if (s_replay_at < s_replay_n) return true;
#endif
    portENTER_CRITICAL(&s_touch_lock);
    const bool any=s_touch_events.back.at || !s_touch_events.empty();
    portEXIT_CRITICAL(&s_touch_lock);
    return any;
}
/* The TUI takes its touch from the task that already owns the controller, instead of reading it a second time. */

static bool tui_touch_source(int *x, int *y, bool *pressed)
{
    TouchSample sample;
    bool edge;
    portENTER_CRITICAL(&s_touch_lock);
    edge = !s_touch_events.empty();
#if LS_HAS_SLIDES
    if (s_replay_at < s_replay_n) { sample = s_replay[s_replay_at++]; edge = true; }
    else
#endif
    if (edge) { sample = s_touch_events.front(); s_touch_events.pop(); }
    else { sample = s_touch; if (s_touch_reserved) sample.pressed = false; }
    const bool edge_held = s_touch_reserved && s_touch.pressed;
    /* A probe from `touch probe`: taken here like a real tap, then answered
       when this frame ends; it changes nothing on the screen. */
    if (edge && sample.probe) {
        if (!s_probe_taken_from) s_probe_taken_from = sample.received;
        sample = s_touch;
        if (s_touch_reserved) sample.pressed = false;
        edge = false;
    }
    portEXIT_CRITICAL(&s_touch_lock);
    static TouchSample previous = {};
    if (edge || (sample.pressed &&
                 (sample.x != previous.x || sample.y != previous.y)))
        ls_ui_perf_input(&s_perf, sample.received);
    previous = sample;
    ls_tui_touch_motion(sample.motion);
    *x = sample.x; *y = sample.y;
    /* A finger on the glass is the auto-dim clock's input. On a dark or a
       dimmed screen it only lights it: the press is held back until the
       finger lifts, so a blind tap cannot change whatever was under it. */
    static bool s_wake_press;
    if (sample.pressed && (display_ctl_off() || display_ctl_dimmed())) s_wake_press = true;
    if (sample.pressed || edge_held) display_ctl_activity();
    if (s_wake_press) {
        if (!sample.pressed) s_wake_press = false;
        *pressed = false;
        return true;
    }
    *pressed = sample.pressed;
    return true;
}

/* The M5's 480 px are twice as coarse as a T-Display's glass. */
static int touch_back_edge(int w, int h)
{
    return w == h ? LS_BACK_EDGE : LS_BACK_EDGE_FINE;
}

/* Publish UI ownership at the frame boundary. The sampler only reads this
   snapshot, including its orientation, and never calls an app or the router. */
static void touch_back_publish(bool running)
{
    const int screen = ls_tui_screen_current();
    const ls_app_t *app = ls_app_current();
    int w = 0, h = 0, turn = 0;
#if LS_HAS_SLIDES
    turn = ls_tui_turned(&w, &h);
    const bool enabled = running && ls_tui_screen_direct_back();
#else
    ls_panel_fb_t fb;
    turn = PICTURE_ROTATION == 1 ? 1 : PICTURE_ROTATION == 3 ? 2 : 0;
    if (ls_panel_fb(&fb)) {
        w = turn ? fb.height : fb.width;
        h = turn ? fb.width : fb.height;
    }
    const bool enabled = running && ls_tui_screen_direct_back();
#endif
    portENTER_CRITICAL(&s_touch_lock);
    if (!running) {
        (void)s_touch_events.take_back();
        __atomic_store_n(&s_back_input.cue, 0u, __ATOMIC_RELEASE);
    }
    if (app != s_back_input.app || screen != s_back_input.screen || turn != s_back_input.turn ||
        w != s_back_input.w || h != s_back_input.h || enabled != s_back_input.enabled) {
        s_back_input.generation++;
        s_back_input.app = app;
        s_back_input.screen = screen;
        s_back_input.turn = turn;
        s_back_input.w = w;
        s_back_input.h = h;
        s_back_input.edge = touch_back_edge(w, h);
        s_back_input.enabled = enabled;
    }
    portEXIT_CRITICAL(&s_touch_lock);
}

#if LS_HAS_SLIDES
static bool slide_key(ls_tk_t k);
#endif
static bool touch_back_take()
{
    portENTER_CRITICAL(&s_touch_lock);
    const auto back = s_touch_events.take_back();
    if (back.at) __atomic_store_n(&s_back_input.cue, 0u, __ATOMIC_RELEASE);
    const bool valid = back.generation == s_back_input.generation;
    portEXIT_CRITICAL(&s_touch_lock);
    if (!back.at) return false;
#if LS_HAS_SLIDES
    s_replay_at = s_replay_n;
#endif
    ls_tui_touch_discard();
    if (valid && ls_tui_screen_direct_back()) {
        ls_ui_perf_input(&s_perf, back.at);
        __atomic_store_n(&s_last_back_dispatch_us, (uint32_t)(esp_timer_get_time() - back.at), __ATOMIC_RELAXED);
        display_ctl_activity();
#if LS_HAS_SLIDES
        if (!slide_key(LS_TK_ESC))
#endif
            ls_tui_router_key(LS_TK_ESC, 0);
        touch_back_publish(true);
    }
    return true;
}

static esp_err_t save_font(void *ctx)
{
    nvs_handle_t h;
    esp_err_t e=nvs_open("compact_ui",NVS_READWRITE,&h);
    if (e!=ESP_OK) return e;
    e=nvs_set_u8(h,"font",*(uint8_t *)ctx);
    if (e==ESP_OK) e=nvs_commit(h);
    nvs_close(h); return e;
}

static uint8_t load_font_index(void)
{
    nvs_handle_t h;
    uint8_t v = 0;
    if (nvs_open("compact_ui",NVS_READONLY,&h)==ESP_OK) {
        if (nvs_get_u8(h,"font",&v)!=ESP_OK) v = 0;
        nvs_close(h);
    }
    return v;
}

static esp_err_t save_rotation(void *ctx)
{
    nvs_handle_t h;
    esp_err_t e=nvs_open("compact_ui",NVS_READWRITE,&h);
    if (e!=ESP_OK) return e;
    e=nvs_set_u8(h,"rotation",*(int *)ctx);
    if (e==ESP_OK) e=nvs_commit(h);
    nvs_close(h); return e;
}
/* Reading the matrix by hand is the only way to know a key works
   before anything is bound to it, so the probe and the watch live here rather
   than inside whatever consumes the events later. */
/* The TUI proof. It takes the LVGL port lock for its whole run so the
   two never paint at once, draws a screen shaped like a real LakeShark page,
   then reports two numbers that settle the argument: the cost of painting
   every cell, and the cost of a typical edit. LVGL's own figures for the same
   panel are 23 ms of rasterising in portrait and 41 ms in landscape. */
/* Matrix position to router key.

   The keymap gives a key identity; the router wants its own small vocabulary
   so screens never see hardware. Modifier state lives here because it is a
   property of the keyboard, not of any screen, and because a screen that
   tracked shift itself would get it wrong the moment focus moved. */
static ls_keymap_modifier_t s_shift, s_fn;
static bool s_caps;

static ls_tk_t tui_key_from_matrix(const ls_keymap_entry_t *k, bool shift,
                                    bool fn, char *out_ch)
{
    *out_ch = 0;
    if (!k) return LS_TK_NONE;
    switch (k->key) {
    case LS_KEY_UP:        return LS_TK_UP;
    case LS_KEY_DOWN:      return LS_TK_DOWN;
    case LS_KEY_LEFT:      return LS_TK_LEFT;
    case LS_KEY_RIGHT:     return LS_TK_RIGHT;
    case LS_KEY_ENTER:     return LS_TK_ENTER;
    case LS_KEY_ESC:       return LS_TK_ESC;
    case LS_KEY_TAB:       return LS_TK_TAB;
    case LS_KEY_BACKSPACE: return LS_TK_BACKSPACE;

    case LS_KEY_ALT:       return LS_TK_ALT;
    case LS_KEY_CTRL:      return LS_TK_CTRL;
    case LS_KEY_META:      return LS_TK_META;
    case LS_KEY_RECORD:    return LS_TK_MIC;
    case LS_KEY_F1:  return LS_TK_F1;   case LS_KEY_F2:  return LS_TK_F2;
    case LS_KEY_F3:  return LS_TK_F3;   case LS_KEY_F4:  return LS_TK_F4;
    case LS_KEY_F5:  return LS_TK_F5;   case LS_KEY_F6:  return LS_TK_F6;
    case LS_KEY_F7:  return LS_TK_F7;   case LS_KEY_F8:  return LS_TK_F8;
    case LS_KEY_F9:  return LS_TK_F9;   case LS_KEY_F10: return LS_TK_F10;
    case LS_KEY_F11: return LS_TK_F11;
    case LS_KEY_CHAR: {
        char c = ls_keymap_char(k, shift, s_caps, fn);
        if (!c) return LS_TK_NONE;
        *out_ch = c;
        return LS_TK_CHAR;
    }
    default: return LS_TK_NONE;
    }
}

#define SPLASH_MS       1500
#define SPLASH_STEP_MS    16
#define SPLASH_HOLD_MS   320
#define SPLASH_FRAMES   (SPLASH_MS / SPLASH_STEP_MS)

/* The wordmark fades up instead of appearing.

   Sixteen colours have no alpha, but they do have a brightness ladder, and
   walking it IS a fade: everything starts deep blue and each row climbs
   until it reaches its own final colour - so the mark blooms from the bottom
   up over the first half of the run and settles into the ramp. Costs
   nothing, because the attribute byte is already in every cell. */
static bool tui_live_from(const char *path)
{
    ls_val_t v;
    const char *unit = nullptr;
    if (!ls_value_read(path, &v, &unit)) return false;
    switch (v.kind) {
    case LS_VAL_BOOL:
    case LS_VAL_INT:   return v.i != 0;
    case LS_VAL_FLOAT: return v.f > 0.0f;
    default:           return false;
    }
}

static bool tui_live_claim(const char *mode)
{
    const char *now = ls_tui_radio_claimed();
    return now && mode && strcmp(now, mode) == 0;
}
static bool tui_live_p25(void)  { return tui_live_claim("P25"); }
static bool tui_live_fm(void)   { return tui_live_claim("FM"); }
/* A drone link heard right now. */
static bool tui_live_drones(void) { return ls_drone_watch_count() > 0; }
/* DIGI is listening (it keeps decoding and logging in the background). */
static bool tui_live_digi(void) { return digi_running(); }
extern "C" const ls_tui_screen_t ls_scr_digi;
#if defined(CONFIG_LS_RX_HEAD) && CONFIG_LS_RX_HEAD
extern "C" const ls_tui_screen_t ls_scr_radio;
extern "C" const ls_app_doc_t ls_doc_radio;
#endif
extern "C" const ls_app_doc_t ls_doc_digi;
static bool tui_live_adsb(void) { return tui_live_claim("ADS-B"); }
static bool tui_live_rec(void)  { return tui_live_claim("REC"); }
/* Listening, or the recorder armed: SUB-GHZ is doing something. */
static bool tui_live_subghz(void) { return rec_watch_enabled() || tui_live_rec(); }
/* The directory tile's live lamp. mesh.up is a bool published by
   ls_value, so this is the same one-line reader as the others and the tile
   lights whenever the stack is running - which is exactly what "live" means
   for a node that spends most of its time listening. */
static bool tui_live_mesh(void)  { return tui_live_from("mesh.up"); }
/* Lock-free: HOME draws this on the UI task and the update check polls it on
   the esp_timer task, and the sweep mutex is held across SD reads. */
static bool tui_live_sweep(void) { return ls_sweep_running(); }
/* TIME MACHINE is live while it is keeping samples. Its status only try-locks,
   and the recorder holds that lock for much of every frame while it runs, so a
   busy lock keeps the last answer instead of reading as "not live". */
static bool tui_live_tmach(void)
{
    static bool last;
    ls_tm_status_t st;
    if (ls_tm_status(&st)) last = st.recording;
    return last;
}
/* Lit when there is a fix, not when the receiver is merely talking: the tile is a glance and a fix is the thing worth glancing at. */

static bool tui_live_gps(void)   { return tui_live_from("gps.on"); }
static bool tui_live_exp(void)   { return ls_exp_running() != nullptr; }

/* The TUI holds the screen until it is told to stop. */

static TaskHandle_t     s_tui_task;
#if defined(CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS) && \
    CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS && \
    defined(CONFIG_FREERTOS_RUN_TIME_STATS_USING_ESP_TIMER)
/* A low-frequency, on-demand measure of time actually scheduled for the TUI.
   Runtime stats are charged at task switches, so this is intended for windows
   of seconds, not individual frame timing. */
static void tui_print_runtime_share(void)
{
    static TaskHandle_t s_sample_task;
    static uint32_t s_sample_runtime;
    static int64_t s_sample_wall_us;
    static bool s_have_sample;

    const TaskHandle_t task = s_tui_task;
    if (!task) {
        fputs(LS_TEXT(msg_compact_ui_tui_task_runtime_unavailable, "tui: task runtime unavailable (not running)\n"), stdout);
        s_have_sample = false;
        return;
    }

    TaskStatus_t status;
    vTaskGetInfo(task, &status, pdFALSE, eInvalid);
    const int64_t now_us = esp_timer_get_time();
    if (s_have_sample && s_sample_task == task &&
        now_us > s_sample_wall_us) {
        const uint64_t elapsed_us = (uint64_t)(now_us - s_sample_wall_us);
        /* ESP Timer's 32-bit runtime clock wraps after about 71 minutes.
           Limit the interval so unsigned subtraction is unambiguous. */
        if (elapsed_us <= UINT64_C(4290000000)) {
            const uint32_t runtime_delta =
                (uint32_t)status.ulRunTimeCounter - s_sample_runtime;
            const uint64_t pct = (uint64_t)runtime_delta * 100u / elapsed_us;
            LS_PRINTF(fmt_compact_ui_tui_task_ran_one, "tui: task ran %lu%% of one core over %lu.%03lu s\n",
                   (unsigned long)(pct > 100u ? 100u : pct),
                   (unsigned long)(elapsed_us / 1000000u),
                   (unsigned long)((elapsed_us / 1000u) % 1000u));
        } else {
            fputs(LS_TEXT(msg_compact_ui_tui_runtime_sample_interval, "tui: runtime sample interval exceeded ESP Timer wrap window; baseline reset\n"), stdout);
        }
    } else {
        fputs(LS_TEXT(msg_compact_ui_tui_runtime_baseline_captured, "tui: runtime baseline captured; run tui cost again in a few seconds\n"), stdout);
    }

    s_sample_task = task;
    s_sample_runtime = (uint32_t)status.ulRunTimeCounter;
    s_sample_wall_us = now_us;
    s_have_sample = true;
}
#endif
static volatile bool    s_tui_stop;
static volatile int     s_tui_lock_req = -1;
/* A rotation the running session has been asked for. The session cannot turn
   the screen itself - it holds the LVGL port lock and takes its grid size at
   begin - so it retires and hands the request to its own exit path. */
static volatile int     s_tui_rotate_req = -1;

static bool             s_imu_ok;

/* A ring, not one slot. s_tui_inject was a single int, so two keys
   sent inside one 40 ms frame silently overwrote each other - and a console
   preset sends four in a row. Eight is enough for any preset and costs 8
   bytes. Written by the console task, read by the TUI task; single producer,
   single consumer, so the indices need no lock. */
static int64_t s_mic_down_us;   /* when MIC went down */

#define TUI_INJECT_N 32   /* a remote terminal can paste, or type faster than a frame */
/* The ring carries the CHARACTER too, not just the key code.
   Screens bind their controls to letters - the mesh screen is S/T/A, the
   waterfall is V/H - and `tui key` could only ever send F-keys and arrows.
   So the console, which is the only way to drive this board when the
   detachable keyboard is not attached, could reach none of them. */
typedef struct { ls_tk_t k; char ch; int64_t at_us; } tui_inject_t;   /* at_us: when it was sent, for `perf` */
static volatile tui_inject_t s_tui_inject[TUI_INJECT_N];
static volatile uint8_t s_tui_inject_w = 0;
static volatile uint8_t s_tui_inject_r = 0;

/* A tap, from the console, at a named cell. */

/* Only the copy belongs on the UI task. Printing 52 x 70 cells on the
   console takes 360 ms. The console can time out even during the copy. */
enum { SHOT_IDLE, SHOT_WANTED, SHOT_COPYING, SHOT_READY };
static unsigned s_tui_shot_req;
static ls_tui_shot_t *s_tui_shot;

/*'tui png': the pixels, copied between frames for the same reason
   the text dump is taken there. The console task allocates the snapshot and
   waits; this task fills it and says so by clearing the request. */
static volatile bool      s_tui_png_req = false;
/* tui open ID: the screen task opens the app (index into ls_app_at), -1 none. */
static volatile int       s_tui_open_req = -1;
static uint16_t *volatile s_tui_png_buf = nullptr;
static volatile uint32_t s_tui_png_wh;      /* w << 16 | h that s_tui_png_buf is for; 0 when the copy was refused */

static bool tui_png_snapshot()
{
    if (!s_tui_png_req) return false;
    ls_panel_fb_t fb;
    /* On term, borrow the exact-size snapshot for an on-demand paint. */
    const bool off = ls_tui_pixels_off();
    bool borrowed = false;
    if (off && s_tui_png_buf) {
        borrowed = ls_panel_ws_term_pixels(s_tui_png_buf,
            (int)(s_tui_png_wh >> 16), (int)(s_tui_png_wh & 65535));
        if (borrowed) { ls_tui_set_pixels_off(false); ls_tui_present(); }
    }
    if (s_tui_png_buf && ls_panel_fb(&fb) && fb.pixels &&
        ((uint32_t)fb.width << 16 | (uint32_t)fb.height) == s_tui_png_wh) {
        if (fb.pixels != s_tui_png_buf)
            memcpy(s_tui_png_buf, fb.pixels, (size_t)fb.width * fb.height * sizeof(uint16_t));
    } else s_tui_png_wh = 0;
    if (off) {
        ls_tui_set_pixels_off(true);
        if (borrowed) ls_panel_ws_term_pixels(nullptr, 0, 0);
    }
    s_tui_png_req = false;
    return true;
}

/* 'tui rec': the grid as a video. A PNG is 30 to 55 KB and the console
   moves about 11 KB a second, so pixels cannot be sent at 24 frames a
   second; the cells can. Between frames this task copies the grid as it is
   on the glass, every frame it paces at 40 ms; a task of its own sends
   only the cells that changed, as hex, on lines starting '~', while the
   console runs at a faster rate for the length of the recording. tools/ls_record.py turns the
   stream back into frames through the same renderer (lssim play). A copy
   that finds the sender still busy is skipped, and the time stamp on each
   frame keeps the video's timing right. Console commands typed during a
   recording run when it ends. */
static volatile bool    s_rec_on = false;
static volatile bool    s_rec_ready = false;     /* snapshot waiting to be sent */
static tui_cell        *s_rec_snap = nullptr;    /* PSRAM */
static tui_cell        *s_rec_last = nullptr;
static int              s_rec_cols, s_rec_rows, s_rec_baud;
static int64_t          s_rec_start_us, s_rec_until_us, s_rec_snap_us, s_rec_last_cap_us;
static volatile uint32_t s_rec_frames, s_rec_skipped;
static TaskHandle_t     s_rec_task = nullptr;
static volatile bool    s_rec_busy = false;      /* a recording from command to its last line */
#define REC_FRAME_US 35000          /* under the TUI's 40 ms frame, so every frame is a candidate */

/* The picture behind image cells (the map, a pixel waterfall) travels too:
   when it changes, at most every REC_IMAGE_US, and between changes as
   blocks that mend the receiver's copy, in run-length or base64 pixels. The
   glass marks that let cells show over it go with every frame that has a
   picture. Both are copied by the TUI task with the cells, while the sender
   is idle. */
#define REC_IMAGE_US   66000
/* A picture that codes to more than this does not go at once: the receiver
   gets one of the ground colour and blocks mend it over the next frames. A
   full SMOOTH waterfall, nearly every pixel its own colour, is ~750 KB as
   base64, five seconds of the line; a PIXEL one has gone whole at ~300 KB. */
#define REC_IMAGE_BYTES 360000
/* What one frame may carry in mending blocks, so the cells keep their pace
   while a busy picture fills in. */
#define REC_PATCH_BYTES 8000
/* Rows a frame compares with the receiver's copy, from where the last
   frame stopped: the whole of a 561-row picture each frame, in PSRAM, took
   the sender longer than the frame. A change is found within ~6 frames. */
#define REC_SCAN_ROWS 96
/* Rows sent again whatever the copy says, so a line lost on the way is
   mended within ~20 s; about one row of a waterfall, on a frame whose
   picture took less than that. A scrolling one replaces its rows anyway,
   and a frame that ran over the TUI's 40 ms halved the take's rate. */
#define REC_REFRESH_BYTES 1500
static uint16_t        *s_rec_img = nullptr;     /* PSRAM copy */
static size_t           s_rec_img_cap;
static tui_rect         s_rec_img_rect;
static int              s_rec_img_w, s_rec_img_h;
static int              s_rec_img_x0, s_rec_img_y0;   /* where the ring started, at capture */
/* The receiver's picture, pixel for pixel: a waterfall that has only
   scrolled since goes as the shift and its new strip, and what still
   differs from the picture now as blocks, not the whole picture again. */
static uint16_t        *s_rec_sent = nullptr;
static size_t           s_rec_sent_cap;
static tui_rect         s_rec_sent_rect;
static int              s_rec_sent_w, s_rec_sent_h, s_rec_sent_x0, s_rec_sent_y0;
static bool             s_rec_sent_ok;
static int              s_rec_patch_y;           /* where the next frame's compare starts */
static int              s_rec_fresh_y;           /* and the next row sent again */
static const uint16_t  *s_rec_img_src;
static uint32_t         s_rec_img_serial;
static bool             s_rec_img_on, s_rec_img_new;
static int64_t          s_rec_img_us;
static uint8_t         *s_rec_glass = nullptr, *s_rec_glass_last = nullptr;
static size_t           s_rec_glass_n;

/* The encode runs on a task of its own with a 16 kB stack in PSRAM. */

struct TuiPngJob {
    const uint16_t *snap;
    int             w, h;
    bool            wide;
    size_t          n;
    uint32_t        crc;
    TaskHandle_t    waiter;
    char            name[64];
};

static void tui_png_task(void *arg)
{
    TuiPngJob *j = (TuiPngJob *)arg;
    /* Lock each framed record; encoding never holds the logging FILE lock. */
    flockfile(stdout);
    printf("tui: png begin %s %dx%d\n",j->name,j->wide?j->h:j->w,j->wide?j->w:j->h);
    fflush(stdout); funlockfile(stdout);
    j->n = ls_tui_png_emit(j->snap, j->w, j->h, j->wide,
        [](const char *line, void *) { flockfile(stdout); printf("~%s\n", line); fflush(stdout); funlockfile(stdout); },
        nullptr, &j->crc);
    flockfile(stdout);
    printf("tui: png end %s %u bytes crc %08lx\n",j->name,(unsigned)j->n,(unsigned long)j->crc);
    fflush(stdout);
    funlockfile(stdout);
    xTaskNotifyGive(j->waiter);

    vTaskSuspend(nullptr);
}

/* 'tui rec' sender. A frame is "~F <ms>", then a line per run of changed
   cells, "~<row> <col> <hex>", four hex digits a cell (character, then
   attribute), then "~E". Every REC_WHOLE_EVERY frames, the first included,
   every cell is sent, so a line lost on the way is mended within two seconds.
   Runs close up over gaps of two cells, which costs less than a new line.
   A row that is nearer the last frame's row above or below it than to its
   own (a waterfall scrolling) is sent as "~C <row> <from>", a copy of that
   row as it was, and then only what still differs from it. */
#define REC_WHOLE_EVERY 48
static vprintf_like_t s_rec_prev_vprintf = vprintf;
/* Log output while recording: errors only. Lines start with their level
   letter (no log colours in this build). */
static ls_log_line_t s_rec_log_line;
static int rec_log_vprintf(const char *fmt, va_list ap)
{
    return ls_log_line_level(&s_rec_log_line, fmt, ap) == 'E' ? s_rec_prev_vprintf(fmt, ap) : 0;
}
static int rec_row_diff(const tui_cell *a, const tui_cell *b, int cols)
{
    int n = 0;
    for (int c = 0; c < cols; c++) n += a[c].ch != b[c].ch || a[c].attr != b[c].attr;
    return n;
}
/* A frame goes to the UART driver in one write: through stdio, byte by
   byte, a waterfall frame of 7 KB took 140 ms, a quarter of the line rate. */
static void rec_out(const char *buf, size_t n)
{
    if (uart_write_bytes((uart_port_t)CONFIG_ESP_CONSOLE_UART_NUM, buf, n) < 0)
        fwrite(buf, 1, n, stdout);
}
static const char REC_HEX[] = "0123456789abcdef";

/* "~P" lines of runs over a block of a picture as wide as the one captured,
   row by row: six hex digits a run (count 1-255, then the RGB565 value). */
static void rec_send_runs(char *chunk, size_t chunk_cap, const uint16_t *src, int x0, int y0, int w, int h)
{
    size_t n = 3;
    memcpy(chunk, "~P ", 3);
    const size_t total = (size_t)w * h;
    auto at = [&](size_t i) { return src[(size_t)(y0 + i / w) * s_rec_img_w + x0 + i % w]; };
    for (size_t i = 0; i < total;) {
        const uint16_t v = at(i);
        size_t k = i + 1;
        while (k < total && k - i < 255 && at(k) == v) k++;
        const unsigned cnt = (unsigned)(k - i);
        chunk[n++] = REC_HEX[cnt >> 4];       chunk[n++] = REC_HEX[cnt & 15];
        chunk[n++] = REC_HEX[(v >> 12) & 15]; chunk[n++] = REC_HEX[(v >> 8) & 15];
        chunk[n++] = REC_HEX[(v >> 4) & 15];  chunk[n++] = REC_HEX[v & 15];
        i = k;
        if (n + 16 > chunk_cap || i == total) {
            chunk[n++] = '\n';
            rec_out(chunk, n);
            n = 0;
            if (i < total) { memcpy(chunk, "~P ", 3); n = 3; }
        }
    }
}

/* What a block of the picture costs as runs, counted no further than past
   `limit`, and as base64. */
static size_t rec_runs_bytes(int x0, int y0, int w, int h, size_t limit)
{
    const size_t total = (size_t)w * h;
    auto at = [&](size_t i) { return s_rec_img[(size_t)(y0 + i / w) * s_rec_img_w + x0 + i % w]; };
    size_t bytes = 0;
    for (size_t i = 0; i < total && bytes <= limit; bytes += 6) {
        size_t k = i + 1;
        while (k < total && k - i < 255 && at(k) == at(i)) k++;
        i = k;
    }
    return bytes;
}
static size_t rec_b64_bytes(int w, int h) { return ((size_t)w * h * 2 + 2) / 3 * 4; }

/* "~B" lines of a block of the picture as it is, RGB565 little-endian in
   base64: under three characters a pixel against a run's six, for pictures
   with few repeats (a SMOOTH waterfall). Each line holds whole groups. */
static void rec_send_b64(char *chunk, size_t chunk_cap, int x0, int y0, int w, int h)
{
    static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t n = 3;
    memcpy(chunk, "~B ", 3);
    const size_t total = (size_t)w * h * 2;
    uint32_t acc = 0;
    int got = 0;
    for (size_t b = 0; b < total; b++) {
        const size_t i = b / 2;
        const uint16_t v = s_rec_img[(size_t)(y0 + i / w) * s_rec_img_w + x0 + i % w];
        acc = acc << 8 | (b & 1 ? v >> 8 : v & 255);
        if (++got < 3 && b + 1 < total) continue;
        const int pad = 3 - got;
        acc <<= 8 * pad;
        chunk[n++] = B64[acc >> 18 & 63];
        chunk[n++] = B64[acc >> 12 & 63];
        chunk[n++] = pad > 1 ? '=' : B64[acc >> 6 & 63];
        chunk[n++] = pad > 0 ? '=' : B64[acc & 63];
        acc = 0;
        got = 0;
        if (n + 8 > chunk_cap || b + 1 == total) {
            chunk[n++] = '\n';
            rec_out(chunk, n);
            n = 0;
            if (b + 1 < total) { memcpy(chunk, "~B ", 3); n = 3; }
        }
    }
}

/* The receiver's copy is a ring like a waterfall's own picture, so a scroll
   moves where it starts and not its pixels (a 561 KB memmove in PSRAM, a
   frame's worth of the sender's time). Its pixel (x, y) is at row
   (y + s_rec_my) % h, column (x + s_rec_mx) % w. */
static int s_rec_mx, s_rec_my;
static inline uint16_t *rec_mrow(int y)
{
    return s_rec_sent + (size_t)(((y + s_rec_my) % s_rec_img_h + s_rec_img_h) % s_rec_img_h) * s_rec_img_w;
}

/* Pixels x0..x0+n-1 of row y of the picture now into the copy. */
static void rec_mirror_put(int x0, int y, int n)
{
    const int w = s_rec_img_w, at = (x0 + s_rec_mx) % w, first = n < w - at ? n : w - at;
    uint16_t *row = rec_mrow(y);
    const uint16_t *src = s_rec_img + (size_t)y * w + x0;
    memcpy(row + at, src, (size_t)first * sizeof(uint16_t));
    if (n > first) memcpy(row, src + first, (size_t)(n - first) * sizeof(uint16_t));
}

/* Whether columns lo..hi-1 of row y of the picture now are the copy's
   pixels ex columns and ey rows on. */
static bool rec_same(int y, int ey, int lo, int hi, int ex)
{
    const int w = s_rec_img_w;
    const uint16_t *a = s_rec_img + (size_t)y * w, *b = rec_mrow(y + ey);
    for (int x = lo; x < hi;) {
        const int at = ((x + ex + s_rec_mx) % w + w) % w, n = hi - x < w - at ? hi - x : w - at;
        if (memcmp(a + x, b + at, (size_t)n * sizeof(uint16_t))) return false;
        x += n;
    }
    return true;
}

/* A block of the picture in whichever form is shorter; returns its cost.
   The receiver's copy takes it too. */
static size_t rec_send_block(char *chunk, size_t chunk_cap, int x0, int y0, int w, int h)
{
    const size_t raw = rec_b64_bytes(w, h), runs = rec_runs_bytes(x0, y0, w, h, raw);
    if (runs <= raw) rec_send_runs(chunk, chunk_cap, s_rec_img, x0, y0, w, h);
    else             rec_send_b64(chunk, chunk_cap, x0, y0, w, h);
    if (s_rec_sent_ok)
        for (int r = 0; r < h; r++) rec_mirror_put(x0, y0 + r, w);
    return runs <= raw ? runs : raw;
}

/* Room for the receiver's copy of a picture the size of the one captured,
   placed where it is. */
static bool rec_mirror_fit(void)
{
    const size_t bytes = (size_t)s_rec_img_w * s_rec_img_h * sizeof(uint16_t);
    if (bytes > s_rec_sent_cap) {
        heap_caps_free(s_rec_sent);
        s_rec_sent = (uint16_t *)ls_mem_plain(heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM));
        s_rec_sent_cap = s_rec_sent ? bytes : 0;
    }
    s_rec_sent_ok = s_rec_sent != nullptr;
    if (s_rec_sent_ok) {
        s_rec_sent_rect = s_rec_img_rect;
        s_rec_sent_w = s_rec_img_w; s_rec_sent_h = s_rec_img_h;
        s_rec_mx = s_rec_my = 0;
    }
    return s_rec_sent_ok;
}

/* Whether the receiver's copy, moved by s (positive: left or up), is the
   picture now outside the strip the move brings in, on every 16th row:
   enough to tell the way it went. */
static bool rec_moved_matches(bool across, int s)
{
    const int w = s_rec_img_w, h = s_rec_img_h;
    for (int y = 0; y < h; y += 16) {
        if (across) {
            if (!rec_same(y, 0, s > 0 ? 0 : -s, s > 0 ? w - s : w, s)) return false;
        } else if (y + s >= 0 && y + s < h && !rec_same(y, s, 0, w, 0)) return false;
    }
    return true;
}

/* A waterfall moves its ring and adds lines at one edge. The ring offsets
   say how far; the way it went is the one under which the receiver's copy
   matches the picture now, or else the shorter. "~H <columns>" (positive:
   moved left, new columns at the right; negative: moved right) or "~V
   <rows>" likewise, then the strip; the copy moves the same. What the move
   does not explain (a redraw, a change of colours) the blocks mend.
   Returns what the strip cost. */
static size_t rec_send_strip(char *chunk, size_t chunk_cap)
{
    const int w = s_rec_img_w, h = s_rec_img_h;
    const int dx = ((s_rec_img_x0 - s_rec_sent_x0) % w + w) % w, dy = ((s_rec_img_y0 - s_rec_sent_y0) % h + h) % h;
    s_rec_sent_x0 = s_rec_img_x0; s_rec_sent_y0 = s_rec_img_y0;
    if ((dx != 0) == (dy != 0)) return 0;               /* no move, or both */
    const bool across = dx != 0;
    const int n = across ? w : h, d = across ? dx : dy;
    int s = d <= n - d ? d : d - n;
    if (rec_moved_matches(across, d)) s = d;
    else if (rec_moved_matches(across, d - n)) s = d - n;
    const int m = s > 0 ? s : -s;
    char head[24];
    rec_out(head, (size_t)snprintf(head, sizeof(head), across ? "~H %d\n" : "~V %d\n", s));
    if (across) {
        s_rec_mx = ((s_rec_mx + s) % w + w) % w;
        return rec_send_block(chunk, chunk_cap, s > 0 ? w - m : 0, 0, m, h);
    }
    s_rec_my = ((s_rec_my + s) % h + h) % h;
    return rec_send_block(chunk, chunk_cap, 0, s > 0 ? h - m : 0, w, m);
}

/* Blocks of what the receiver's copy still has wrong: bands of rows that
   differ, each as wide as its differences, over the frame's share of rows
   from where the last frame stopped, until its share of the line is used.
   Then, when the frame's picture (`spent` so far) was light, a row or so
   sent again whatever the copy says. */
static void rec_send_patches(char *chunk, size_t chunk_cap, size_t spent)
{
    const int w = s_rec_img_w, h = s_rec_img_h;
    size_t budget = REC_PATCH_BYTES;
    int y = s_rec_patch_y < h ? s_rec_patch_y : 0;
    for (int seen = 0; seen < h && seen < REC_SCAN_ROWS;) {
        if (rec_same(y, 0, 0, w, 0)) {
            seen++;
            y = (y + 1) % h;
            continue;
        }
        if (!budget) break;
        int x0 = w, x1 = -1, y1 = y;
        for (; y1 < h && seen + (y1 - y) < h && seen + (y1 - y) < REC_SCAN_ROWS; y1++) {
            if (y1 > y && rec_same(y1, 0, 0, w, 0)) break;
            const uint16_t *a = s_rec_img + (size_t)y1 * w, *b = rec_mrow(y1);
            auto at = [&](int x) { const int i = x + s_rec_mx; return b[i < w ? i : i - w]; };
            int l = 0, r = w - 1;
            while (a[l] == at(l)) l++;
            while (a[r] == at(r)) r--;
            const int nx0 = l < x0 ? l : x0, nx1 = r > x1 ? r : x1;
            if (y1 > y && rec_b64_bytes(nx1 - nx0 + 1, y1 - y + 1) > budget) break;
            x0 = nx0; x1 = nx1;
        }
        const int bh = y1 - y;
        char head[48];
        rec_out(head, (size_t)snprintf(head, sizeof(head), "~R %d %d %d %d\n", x0, y, x1 - x0 + 1, bh));
        const size_t cost = rec_send_block(chunk, chunk_cap, x0, y, x1 - x0 + 1, bh);
        budget = cost < budget ? budget - cost : 0;
        spent += cost;
        seen += bh;
        y = (y + bh) % h;
    }
    s_rec_patch_y = y;
    if (spent >= REC_REFRESH_BYTES) return;
    const int y0 = s_rec_fresh_y < h ? s_rec_fresh_y : 0;
    int n = (int)(REC_REFRESH_BYTES / rec_b64_bytes(w, 1));
    n = n < 1 ? 1 : n > h - y0 ? h - y0 : n;
    char head[48];
    rec_out(head, (size_t)snprintf(head, sizeof(head), "~R 0 %d %d %d\n", y0, w, n));
    rec_send_block(chunk, chunk_cap, 0, y0, w, n);
    s_rec_fresh_y = (y0 + n) % h;
}

/* The picture as "~I <x> <y> <w> <h> <pixels wide> <high>" and its pixels,
   or a strip after "~H"/"~V" when it has only scrolled, then "~R" blocks
   for what still differs; "~N" when there is none. A new picture too busy
   to go at once goes as the ground colour, and the blocks fill it in. */
static void rec_send_image(char *chunk, size_t chunk_cap)
{
    if (!s_rec_img_on) { s_rec_sent_ok = false; rec_out("~N\n", 3); return; }
    const int w = s_rec_img_w, h = s_rec_img_h;
    size_t spent = 0;
    if (s_rec_img_new) {
        char head[64];
        const int hn = snprintf(head, sizeof(head), "~I %d %d %d %d %d %d\n", s_rec_img_rect.x, s_rec_img_rect.y,
                                s_rec_img_rect.w, s_rec_img_rect.h, w, h);
        if (s_rec_sent_ok && w == s_rec_sent_w && h == s_rec_sent_h &&
            !memcmp(&s_rec_img_rect, &s_rec_sent_rect, sizeof(tui_rect))) {
            spent = rec_send_strip(chunk, chunk_cap);
        } else if (rec_runs_bytes(0, 0, w, h, REC_IMAGE_BYTES) <= REC_IMAGE_BYTES ||
                   rec_b64_bytes(w, h) <= REC_IMAGE_BYTES) {
            rec_out(head, (size_t)hn);
            s_rec_sent_ok = false;
            rec_send_block(chunk, chunk_cap, 0, 0, w, h);
            if (rec_mirror_fit()) memcpy(s_rec_sent, s_rec_img, (size_t)w * h * sizeof(uint16_t));
            s_rec_sent_x0 = s_rec_img_x0; s_rec_sent_y0 = s_rec_img_y0;
            return;
        } else if (rec_mirror_fit()) {
            const uint16_t g = ls_tui_active_theme()->palette[TUI_BLACK];
            for (size_t i = 0; i < (size_t)w * h; i++) s_rec_sent[i] = g;
            rec_out(head, (size_t)hn);
            rec_send_runs(chunk, chunk_cap, s_rec_sent, 0, 0, w, h);
            s_rec_sent_x0 = s_rec_img_x0; s_rec_sent_y0 = s_rec_img_y0;
            s_rec_patch_y = 0;
        } else { rec_out("~N\n", 3); return; }
    }
    if (s_rec_sent_ok) rec_send_patches(chunk, chunk_cap, spent);
}

static void tui_rec_run(void)
{
    const int cols = s_rec_cols, rows = s_rec_rows;
    /* Worst case a row: a copy line, and a run of up to 12 bytes of header
       every fourth cell besides four hex digits a cell, the same again with two
       digits a cell; then the glass line. */
    const size_t cap = (size_t)rows * ((size_t)cols * 13 + 64) + 64 + 2 * s_rec_glass_n + 16;
    char *buf = (char *)heap_caps_malloc(cap, MALLOC_CAP_SPIRAM);
    char *chunk = (char *)heap_caps_malloc(4096, MALLOC_CAP_SPIRAM);
    /* The receiver changes its own rate after it reads the begin line. */
    vTaskDelay(pdMS_TO_TICKS(300));
    fflush(stdout);
    uint32_t sent = 0;
    while (buf && s_rec_on && esp_timer_get_time() < s_rec_until_us) {
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(100));
        if (!s_rec_ready) continue;
        const bool whole = sent++ % REC_WHOLE_EVERY == 0;
        size_t n = (size_t)snprintf(buf, 32, "~F %lu\n", (unsigned long)((s_rec_snap_us - s_rec_start_us) / 1000));
        for (int r = 0; r < rows; r++) {
            const tui_cell *now = s_rec_snap + (size_t)r * cols, *was = s_rec_last + (size_t)r * cols;
            if (!whole) {
                int best = rec_row_diff(now, was, cols);
                for (int d = -1; d <= 1 && best > 4; d += 2) {
                    const int k = r + d;
                    if (k < 0 || k >= rows) continue;
                    const tui_cell *cand = s_rec_last + (size_t)k * cols;
                    const int diff = rec_row_diff(now, cand, cols);
                    if (diff + 4 < best) { best = diff; was = cand; }
                }
                if (was != s_rec_last + (size_t)r * cols)
                    n += (size_t)snprintf(buf + n, 24, "~C %d %d\n", r, (int)((was - s_rec_last) / cols));
            }
            int c = 0;
            while (c < cols) {
                if (!whole && now[c].ch == was[c].ch && now[c].attr == was[c].attr) { c++; continue; }
                int end = c + 1, quiet = 0;
                for (int k = end; k < cols && quiet <= 2; k++) {
                    if (whole || now[k].ch != was[k].ch || now[k].attr != was[k].attr) { end = k + 1; quiet = 0; }
                    else quiet++;
                }
                n += (size_t)snprintf(buf + n, 24, "~%d %d ", r, c);
                for (int k = c; k < end; k++) {
                    const uint8_t ch = (uint8_t)now[k].ch, at = now[k].attr;
                    buf[n++] = REC_HEX[ch >> 4]; buf[n++] = REC_HEX[ch & 15];
                    buf[n++] = REC_HEX[at >> 4]; buf[n++] = REC_HEX[at & 15];
                }
                buf[n++] = '\n';
                /* Dots and box lines have codes over 255: their upper halves, for the same cells. */
                int over = 0;
                for (int k = c; k < end; k++) over |= (uint16_t)now[k].ch >> 8;
                if (over) {
                    n += (size_t)snprintf(buf + n, 24, "~U %d %d ", r, c);
                    for (int k = c; k < end; k++) { const uint8_t hi = (uint8_t)((uint16_t)now[k].ch >> 8); buf[n++] = REC_HEX[hi >> 4]; buf[n++] = REC_HEX[hi & 15]; }
                    buf[n++] = '\n';
                }
                c = end;
            }
        }
        if (chunk && (s_rec_img_new || sent == 1 || s_rec_sent_ok)) {
            rec_out(buf, n);
            n = 0;
            rec_send_image(chunk, 4096);
            s_rec_img_new = false;
        }
        if (s_rec_img_on && s_rec_glass &&
            (whole || memcmp(s_rec_glass, s_rec_glass_last, s_rec_glass_n))) {
            memcpy(buf + n, "~G ", 3); n += 3;
            for (size_t i = 0; i < s_rec_glass_n; i++) {
                buf[n++] = REC_HEX[s_rec_glass[i] >> 4];
                buf[n++] = REC_HEX[s_rec_glass[i] & 15];
            }
            buf[n++] = '\n';
            memcpy(s_rec_glass_last, s_rec_glass, s_rec_glass_n);
        }
        memcpy(buf + n, "~E\n", 3); n += 3;
        rec_out(buf, n);
        memcpy(s_rec_last, s_rec_snap, (size_t)cols * rows * sizeof(tui_cell));
        s_rec_frames++;
        s_rec_ready = false;
    }
    s_rec_on = false;
    esp_log_set_vprintf(s_rec_prev_vprintf);
    printf("tui: rec end %lu frames %lu skipped\n", (unsigned long)s_rec_frames, (unsigned long)s_rec_skipped);
    fflush(stdout);
    uart_wait_tx_done((uart_port_t)CONFIG_ESP_CONSOLE_UART_NUM, pdMS_TO_TICKS(500));
    /* Back to the rate everything else expects, only after the last line is out. */
    uart_set_baudrate((uart_port_t)CONFIG_ESP_CONSOLE_UART_NUM, CONFIG_ESP_CONSOLE_UART_BAUDRATE);
    heap_caps_free(buf);
    heap_caps_free(chunk);
    heap_caps_free(s_rec_snap); s_rec_snap = nullptr;
    heap_caps_free(s_rec_last); s_rec_last = nullptr;
    heap_caps_free(s_rec_glass); s_rec_glass = nullptr;
    heap_caps_free(s_rec_glass_last); s_rec_glass_last = nullptr;
    heap_caps_free(s_rec_img); s_rec_img = nullptr; s_rec_img_cap = 0;
    heap_caps_free(s_rec_sent); s_rec_sent = nullptr; s_rec_sent_cap = 0; s_rec_sent_ok = false;
    s_rec_busy = false;
}

/* One sender for every recording, started by the first. A task that
   deletes itself WithCaps has IDF create a helper task in internal RAM to
   free it, which with the radios running can be more than is left. */
static void tui_rec_task(void *)
{
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        if (s_rec_busy) tui_rec_run();
    }
}

/* 'tui rec <seconds> [baud]' and 'tui rec stop'. */
static int tui_rec_cmd(int argc, char **argv)
{
    if (argc >= 3 && !strcmp(argv[2], "stop")) {
        s_rec_on = false;
        if (s_rec_task) xTaskNotifyGive(s_rec_task);
        return 0;
    }
    if (s_rec_busy) { printf("tui: rec is already running\n"); return 1; }
    tui_surface *sf = ls_tui_surface();
    if (!s_tui_task || !sf) { fputs(LS_TEXT(msg_compact_ui_tui_not_running_nothing, "tui: not running - nothing on the glass\n"), stdout); return 1; }
    const int seconds = argc >= 3 ? atoi(argv[2]) : 20;
    const int baud = argc >= 4 ? atoi(argv[3]) : 2000000;
    if (seconds < 1 || seconds > 600 || baud < 115200 || baud > 2500000) {
        fputs(LS_TEXT(msg_compact_ui_tui_rec_1_600, "tui: rec <1-600 seconds> [115200-2500000 baud]\n"), stdout);
        return 1;
    }
    s_rec_cols = sf->w; s_rec_rows = sf->h;
    const size_t bytes = (size_t)s_rec_cols * s_rec_rows * sizeof(tui_cell);
    s_rec_snap = (tui_cell *)ls_mem_plain(heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM));
    s_rec_last = (tui_cell *)ls_mem_plain(heap_caps_calloc(1, bytes, MALLOC_CAP_SPIRAM));
    if (!s_rec_snap || !s_rec_last) {
        heap_caps_free(s_rec_snap); heap_caps_free(s_rec_last); s_rec_snap = s_rec_last = nullptr;
        printf("tui: no PSRAM for the recording\n");
        return 1;
    }
    size_t glass_n = 0;
    ls_tui_glass_now(&glass_n);
    s_rec_glass = (uint8_t *)heap_caps_calloc(1, glass_n, MALLOC_CAP_SPIRAM);
    s_rec_glass_last = (uint8_t *)heap_caps_calloc(1, glass_n, MALLOC_CAP_SPIRAM);
    if (!s_rec_glass || !s_rec_glass_last) {
        heap_caps_free(s_rec_glass); heap_caps_free(s_rec_glass_last);
        s_rec_glass = s_rec_glass_last = nullptr;
        glass_n = 0;
    }
    s_rec_glass_n = glass_n;
    s_rec_img_on = false;
    s_rec_img_new = true;
    s_rec_img_src = nullptr;
    s_rec_img_us = 0;
    s_rec_sent_ok = false;
    s_rec_patch_y = s_rec_fresh_y = 0;
    if (!s_rec_task) {
        /* Control block in TCM, which DMA cannot use, so the recorder takes
           nothing from the DMA memory the radios' SPI transfers need. */
        StaticTask_t *tcb = (StaticTask_t *)heap_caps_malloc(sizeof(StaticTask_t), MALLOC_CAP_TCM);
        if (!tcb) tcb = (StaticTask_t *)heap_caps_malloc(sizeof(StaticTask_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        StackType_t *stack = (StackType_t *)heap_caps_malloc(4096, MALLOC_CAP_SPIRAM);
        if (tcb && stack)
            s_rec_task = xTaskCreateStaticPinnedToCore(tui_rec_task, "tui_rec", 4096, nullptr, 1,
                                                       stack, tcb, tskNO_AFFINITY);
        if (!s_rec_task) { heap_caps_free(tcb); heap_caps_free(stack); }
    }
    if (!s_rec_task) {
        heap_caps_free(s_rec_snap); heap_caps_free(s_rec_last); s_rec_snap = s_rec_last = nullptr;
        printf("tui: could not start the recorder\n");
        return 1;
    }
    int cw = 0, ch = 0;
    ls_tui_geometry(nullptr, nullptr, &cw, &ch);
    const ls_tui_theme_t *theme = ls_tui_get_theme();
    LS_PRINTF(fmt_compact_ui_tui_rec_begin_cols, "tui: rec begin cols %d rows %d cw %d ch %d font %d theme %s daylight %d rotation %d seconds %d baud %d\n",
           s_rec_cols, s_rec_rows, cw, ch, ls_tui_font_index(), theme && theme->name ? theme->name : "-",
           ls_tui_daylight() ? 1 : 0, PICTURE_ROTATION, seconds, baud);
    fflush(stdout);
    uart_wait_tx_done((uart_port_t)CONFIG_ESP_CONSOLE_UART_NUM, pdMS_TO_TICKS(500));
    s_rec_baud = baud;
    /* A log line written in pieces by another task lands inside a frame
       line and spoils it; only errors while recording. The SDR and P25
       throughput warnings come every second. Filtered at the output, not
       by level: setting "*" wipes every tag's own level, and NimBLE, ADSB
       and P25 would stay loud after the recording. */
    s_rec_prev_vprintf = esp_log_set_vprintf(rec_log_vprintf);
    uart_set_baudrate((uart_port_t)CONFIG_ESP_CONSOLE_UART_NUM, (uint32_t)baud);
    s_rec_frames = s_rec_skipped = 0;
    s_rec_ready = false;
    s_rec_start_us = esp_timer_get_time();
    s_rec_until_us = s_rec_start_us + (int64_t)seconds * 1000000;
    s_rec_last_cap_us = 0;
    s_rec_busy = true;
    s_rec_on = true;
    xTaskNotifyGive(s_rec_task);
    return 0;
}

typedef struct { int16_t col, row; } tui_tap_t;
static volatile tui_tap_t s_tui_tap[TUI_INJECT_N];
static volatile uint8_t   s_tui_tap_w = 0;
static volatile uint8_t   s_tui_tap_r = 0;

/* The console and the remote terminal (ls_term, its own task) both fill the
   two rings; the UI task empties them. One writer at a time. */
static portMUX_TYPE s_inject_mux = portMUX_INITIALIZER_UNLOCKED;
extern "C" void ls_input_wake(void)
{
    if (s_tui_wake) xSemaphoreGive(s_tui_wake);
}

static bool tui_push_key(ls_tk_t k, char ch)
{
    taskENTER_CRITICAL(&s_inject_mux);
    const uint8_t next = (uint8_t)((s_tui_inject_w + 1) % TUI_INJECT_N);
    const bool room = next != s_tui_inject_r;
    if (room) {
        s_tui_inject[s_tui_inject_w].k  = k;
        s_tui_inject[s_tui_inject_w].ch = ch;
        s_tui_inject[s_tui_inject_w].at_us = esp_timer_get_time();
        s_tui_inject_w = next;
    }
    taskEXIT_CRITICAL(&s_inject_mux);
    if (room && s_tui_wake) xSemaphoreGive(s_tui_wake);
    return room;
}

extern "C" bool compact_ui_inject_key(uint16_t key, char ch)
{
    return tui_push_key((ls_tk_t)key, ch);
}

static bool tui_push_tap(int c, int r)
{
    taskENTER_CRITICAL(&s_inject_mux);
    const uint8_t next = (uint8_t)((s_tui_tap_w + 1) % TUI_INJECT_N);
    const bool room = next != s_tui_tap_r;
    if (room) {
        s_tui_tap[s_tui_tap_w].col = (int16_t)c;
        s_tui_tap[s_tui_tap_w].row = (int16_t)r;
        s_tui_tap_w = next;
    }
    taskEXIT_CRITICAL(&s_inject_mux);
    if (room && s_tui_wake) xSemaphoreGive(s_tui_wake);
    return room;
}

/* One frame of the interface: the desk when it is on (a Nano serving its
   screen to a PC), else the router as always. */
#if LS_HAS_SLIDES
/* ------------------------------------------------------- slide controls */
/* The UI task's side of a slide. While the touch task leads (s_lead) no app
   draws and no storage or radio is asked for anything here, but a TV receiver
   is kept drained. */
static uint32_t s_slide_n, s_slide_given;

static bool slide_pop(TouchSample *out)
{
    portENTER_CRITICAL(&s_touch_lock);
    while (!s_touch_events.empty() && s_touch_events.front().probe) s_touch_events.pop();
    const bool edge = !s_touch_events.empty();
    *out = edge ? s_touch_events.front() : s_touch;
    if (edge) s_touch_events.pop();
    else if (s_touch_reserved) out->pressed = false;
    portEXIT_CRITICAL(&s_touch_lock);
    return edge;
}

static void slide_settle()
{
    while (ls_slide_step()) {
        __atomic_add_fetch(&s_tui_beat, 1, __ATOMIC_RELAXED);
        /* A finger landing again takes it from here. */
        if (touch_edge_pending()) break;
        vTaskDelay(pdMS_TO_TICKS(8));
    }
}

/* With a sheet out the keys are the sheet's: ESC shuts it, a key that goes
   somewhere shuts it and goes, the rest stay out of the app behind. */
static bool slide_key(ls_tk_t k)
{
    if (!ls_slide_on() || ls_slide_side() < 0 || k >= LS_TK_CAPS_LOCK) return false;    /* volume, music */
    const bool goes = (k >= LS_TK_F1 && k <= LS_TK_F11) || k == LS_TK_F12;
    if (k != LS_TK_ESC && !goes) return true;
    ls_slide_go(LS_SLIDE_NONE);
    slide_settle();
    return !goes;
}

/* Hand the finger back to the app, from where it landed. */
static void slide_give(const TouchSample &start, bool lifted)
{
    s_slide_given++;
    s_replay[0] = s_replay[1] = start;
    s_replay[1].pressed = false;
    s_replay_at = 0;
    s_replay_n = lifted ? 2 : 1;
}

/* True when it had a finger; the app may still be owed it (s_replay). */
static bool slide_finger()
{
    if (!ls_slide_on() || s_replay_at < s_replay_n || display_ctl_off() || display_ctl_dimmed()) return false;
    TouchSample s;
    portENTER_CRITICAL(&s_touch_lock);
    const bool press = !s_touch_events.empty() && s_touch_events.front().pressed &&
                       !s_touch_events.front().probe;
    s = s_touch_events.front();
    portEXIT_CRITICAL(&s_touch_lock);
    if (!press) return false;
    if (!ls_slide_down(s.x, s.y, s.received)) return false;
    (void)slide_pop(&s);
    ls_ui_perf_input(&s_perf, s.received);
    display_ctl_activity();
    ls_slide_ring_add(&s_slide_first, esp_timer_get_time() - s.received);
    s_slide_n++;
    const TouchSample start = s;
    s_lead_lifted = false;
    /* Lifted already, while this task was busy: nothing to follow. */
    portENTER_CRITICAL(&s_touch_lock);
    s_lead = s_touch_events.empty();
    portEXIT_CRITICAL(&s_touch_lock);
    for (;;) {
        /* The slide owns the glass until lift. A snapshot can still copy
           the last complete frame while the finger rests. */
        (void)tui_png_snapshot();
        if (s_lead && ls_slide_more()) {          /* the rest of the sheet, while the finger pulls what there is */
            __atomic_add_fetch(&s_tui_beat, 1, __ATOMIC_RELAXED);
            (void)tv_service();
            continue;
        }
        if (s_lead) {
            if (s_tui_wake) xSemaphoreTake(s_tui_wake, pdMS_TO_TICKS(10));
            else vTaskDelay(1);
        }
        __atomic_add_fetch(&s_tui_beat, 1, __ATOMIC_RELAXED);
        if (s_lead) { (void)tv_service(); continue; }
        if (s_lead_lifted) {                      /* the sheet is home, or caught */
            portENTER_CRITICAL(&s_touch_lock);
            if (!s_touch_events.empty() && !s_touch_events.front().pressed) s_touch_events.pop();
            portEXIT_CRITICAL(&s_touch_lock);
            break;
        }
        (void)slide_pop(&s);
        if (!s.pressed || s_tui_stop) {
            if (ls_slide_up(s.received) == LS_SG_APP) slide_give(start, true);
            break;
        }
        if (ls_slide_move(s.x, s.y, s.received) == LS_SG_APP) {
            slide_give(start, false);
            break;
        }
        if (s_tui_wake) xSemaphoreTake(s_tui_wake, pdMS_TO_TICKS(10));      /* a level under the finger */
        else vTaskDelay(1);
    }
    slide_settle();
    return true;
}

static void slide_fake_drag(int x0, int y0, int x1, int y1, int steps)
{
    s_fake.x0 = x0; s_fake.y0 = y0; s_fake.x1 = x1; s_fake.y1 = y1;
    s_fake.steps = steps;
    s_fake.left = steps + 2;
    /* The touch task draws it; one that has stopped must not take the console too. */
    for (int i = 0; s_fake.left > (s_fake.stay ? 2 : 0) && i < 300; i++) vTaskDelay(pdMS_TO_TICKS(10));
    if (s_fake.stay) return;
    if (s_fake.left > 0) { s_fake.left = 0; puts("slide: the touch task is not running"); }
}
#if defined(LS_SWIPE_TRIAL)
static void slide_stroke(int x0, int y0, int x1, int y1, int ms)
{
    s_fake.x0 = x0; s_fake.y0 = y0; s_fake.x1 = x1; s_fake.y1 = y1;
    s_stroke.t0 = 0; s_stroke.ms = ms > 10 ? ms : 10;
    s_stroke.on = true;
    if (s_stroke.hold) { vTaskDelay(pdMS_TO_TICKS(ms + 300)); return; }
    while (s_stroke.on) vTaskDelay(pdMS_TO_TICKS(5));
    vTaskDelay(pdMS_TO_TICKS(400));
}
/* slide on|off, slide mode ppa|cpu straight|flip slide|reveal pollN,
   slide drop [n] [ms], slide page [n] [ms], slide back [n] [ms];
   -1: not one of these */
static int slide_trial(int argc, char **argv)
{
    if (argc < 2) return -1;
    int w, h;
    (void)ls_tui_turned(&w, &h);
    if (!strcmp(argv[1], "on") || !strcmp(argv[1], "off")) {
        ls_slide_wanted = argv[1][1] == 'n';
        for (int i = 0; i < 40 && ls_slide_on() != ls_slide_wanted; i++) vTaskDelay(pdMS_TO_TICKS(50));
    } else if (!strcmp(argv[1], "mode")) {
        for (int i = 2; i < argc; i++) {
            const char *a = argv[i];
            if (!strcmp(a, "ppa")) ls_big_mode.engine = ls_big_mode.LS_BIG_PPA;
            else if (!strcmp(a, "dma")) ls_big_mode.engine = ls_big_mode.LS_BIG_DMA;
            else if (!strcmp(a, "cpu")) ls_big_mode.engine = ls_big_mode.LS_BIG_CPU;
            else if (!strcmp(a, "straight")) ls_big_mode.flip = false;
            else if (!strcmp(a, "flip")) ls_big_mode.flip = true;
            else if (!strncmp(a, "poll", 4)) ls_big_mode.poll_ms = atoi(a + 4) > 0 ? atoi(a + 4) : 10;
        }
    } else if (!strcmp(argv[1], "drop") || !strcmp(argv[1], "page") || !strcmp(argv[1], "pull")) {
        const int n = argc > 2 ? atoi(argv[2]) : 5, ms = argc > 3 ? atoi(argv[3]) : 300;
        const int e = ls_slide_extent(LS_SLIDE_TOP) - 20;
        if (argv[1][1] == 'u') slide_stroke(w / 2, 4, w / 2, e, ms);      /* and leave it */
        else for (int i = 0; i < n && i < 50; i++) {
            if (argv[1][0] == 'd') { slide_stroke(w / 2, 4, w / 2, e, ms); slide_stroke(w / 2, e, w / 2, 4, ms); }
            else { slide_stroke(w * 6 / 10, h * 4 / 10, w / 20, h * 4 / 10, ms); slide_stroke(w / 20, h * 4 / 10, w * 6 / 10, h * 4 / 10, ms); }
        }
    } else if (!strcmp(argv[1], "back")) {                   /* the left edge: each one goes back a level */
        const int n = argc > 2 ? atoi(argv[2]) : 1, ms = argc > 3 ? atoi(argv[3]) : 300;
        for (int i = 0; i < n && i < 50; i++) slide_stroke(6, h / 2, 170, h / 2, ms);
    } else if (!strcmp(argv[1], "hold") && argc > 3) {       /* slide hold drop|page|back PERCENT: a picture of the middle of a drag */
        const int pc = atoi(argv[3]), e = ls_slide_extent(LS_SLIDE_TOP);
        s_stroke.hold = true;
        if (argv[2][0] == 'd') slide_stroke(w / 2, 4, w / 2, 4 + e * pc / 100, 300);
        else if (argv[2][0] == 'b') slide_stroke(6, h / 2, 6 + 200 * pc / 100, h / 2, 300);
        else slide_stroke(w * 9 / 10, h * 4 / 10, w * 9 / 10 - w * pc / 100, h * 4 / 10, 300);
    } else return -1;
    return 0;
}
#endif
static int slide_cmd(int argc, char **argv)
{
    static const char *const SIDE[LS_SLIDE_SIDES] = { "top", "bottom", "left", "right" };
    const int w = 480, h = 480;
    int side = -1;
#if defined(LS_SWIPE_TRIAL)
    if (argc >= 2 && !strcmp(argv[1], "reset")) ls_big_reset();
    if (slide_trial(argc, argv) == 0) argc = 1;
#endif
    for (int i = 0; argc >= 3 && i < LS_SLIDE_SIDES; i++) if (!strcmp(argv[2], SIDE[i])) side = i;
    if (argc >= 2 && !strcmp(argv[1], "reset")) {
        memset(&s_slide_lat, 0, sizeof(s_slide_lat));
        memset(&s_slide_blit, 0, sizeof(s_slide_blit));
        memset(&s_slide_gap, 0, sizeof(s_slide_gap));
        memset(&s_slide_first, 0, sizeof(s_slide_first));
        s_slide_n = s_slide_given = 0;
    } else if (argc >= 3 && side >= 0 && (!strcmp(argv[1], "test") || !strcmp(argv[1], "open"))) {
        const bool stay = argv[1][0] == 'o';
        const int n = stay || argc < 4 ? 1 : atoi(argv[3]);
        for (int i = 0; i < n && i < 50; i++) {
            /* a page is followed nearly all the way over */
            const int e = ls_slide_extent(side) > 400 ? 400 : ls_slide_extent(side) - 20;
            const int ax = side == LS_SLIDE_LEFT ? 4 : side == LS_SLIDE_RIGHT ? w - 5 : w / 2;
            const int ay = side == LS_SLIDE_TOP ? 4 : side == LS_SLIDE_BOTTOM ? h - 5 : h / 2;
            const int bx = side == LS_SLIDE_LEFT ? e : side == LS_SLIDE_RIGHT ? w - e : ax;
            const int by = side == LS_SLIDE_TOP ? e : side == LS_SLIDE_BOTTOM ? h - e : ay;
            slide_fake_drag(ax, ay, bx, by, 25);
            vTaskDelay(pdMS_TO_TICKS(250));
            /* A side has done its job and gone; a sheet is still out. */
            if (stay || side == LS_SLIDE_LEFT || side == LS_SLIDE_RIGHT) continue;
            slide_fake_drag(bx, by, ax, ay, 25);
            vTaskDelay(pdMS_TO_TICKS(250));
        }
    } else if (argc == 4 && !strcmp(argv[1], "tap")) {
        const int x = atoi(argv[2]), y = atoi(argv[3]);
        slide_fake_drag(x, y, x, y, 6);
    } else if ((argc == 6 || argc == 7) && !strcmp(argv[1], "drag")) {
        const int steps = argc == 7 ? atoi(argv[6]) : 0;
        s_fake.stay = argc == 7 && steps == 0;
        slide_fake_drag(atoi(argv[2]), atoi(argv[3]), atoi(argv[4]), atoi(argv[5]),
                        steps < 2 ? 25 : steps > 80 ? 80 : steps);
    } else if (argc == 2 && !strcmp(argv[1], "let")) {
        s_fake.stay = false;
#if defined(LS_SWIPE_TRIAL)
        s_stroke.hold = false;
        vTaskDelay(pdMS_TO_TICKS(400));
#else
        /* Let the sampler consume the lift before the next drag replaces it. */
        for (int i = 0; i < 40 && s_fake.left > 0; i++) vTaskDelay(pdMS_TO_TICKS(10));
#endif
    } else if (argc != 1) {
        printf("slide [reset | test SIDE [n] | open SIDE | tap X Y | drag X Y X2 Y2 [hold|samples] | let]   SIDE: top bottom left right\n");
        return 1;
    }
    const struct { const char *name; const ls_slide_ring_t *r; } ROW[] = {
        { "finger to glass", &s_slide_lat }, { "copy", &s_slide_blit }, { "between moves", &s_slide_gap }, { "first touch", &s_slide_first } };
    printf("slide: %s out=%s slides=%lu given back=%lu int=%lu stack=%u\n", ls_slide_on() ? "on" : "off",
           ls_slide_side() >= 0 ? SIDE[ls_slide_side()] : "none", (unsigned long)s_slide_n, (unsigned long)s_slide_given, (unsigned long)s_touch_pulses, (unsigned)uxTaskGetStackHighWaterMark((TaskHandle_t)&s_touch_tcb));
    for (const auto &r : ROW)
        printf("slide: %-16s n=%u p50=%lu p95=%lu max=%lu us\n", r.name, r.r->n, (unsigned long)ls_slide_ring_pct(r.r, 50),
               (unsigned long)ls_slide_ring_pct(r.r, 95), (unsigned long)r.r->max);
#if defined(LS_SWIPE_TRIAL)
    ls_big_print();
#endif
    return 0;
}
#else
static inline bool slide_finger() { return false; }
#endif

static inline void tui_draw_frame(tui_surface *sf)
{
#if LS_DESK_BUILD
    ls_desk_draw(sf);               /* the router itself while the desk is off */
    return;
#endif
    ls_tui_router_draw(sf);
}
static inline bool tui_desk_on(void)
{
#if LS_DESK_BUILD
    return ls_desk_enabled();
#else
    return false;
#endif
}
static bool tui_pelican_panel(void)
{
#if LS_DESK_BUILD && defined(LS_BOARD_PANEL_RUNTIME)
    const char *panel = ls_panel_ws_name();
    return panel && !strcmp(panel, "6.25b");
#else
    return false;
#endif
}
static void term_key(int k, char ch) { tui_push_key((ls_tk_t)k, ch); }
static void term_tap(int c, int r) { tui_push_tap(c, r); }
/* A viewer's window size: a terminal-only screen takes it as its grid. */
static void tui_request_regrid(void);
static bool term_resize(int c, int r, const char *font)
{
    int fi = ls_tui_font_index();
    if (font && *font) {
        for (fi = 0; fi < ls_tui_font_count(); fi++)
            if (!strcmp(font, ls_tui_font_label(fi))) break;
        if (fi == ls_tui_font_count()) return false;
    }
    const ls_font_t *face = ls_tui_font_at(fi);
    const char *panel = ls_panel_ws_name();
    if (!panel || strcmp(panel, "term") || c < 40 || r < 12 || c > 384 || r > 112 ||
        (size_t)c * r * face->cell_w * face->cell_h > LS_TERM_PIXEL_MAX) return false;
    if (!ls_rterm_prepare_grid(c, r)) return false;
    if (!ls_panel_ws_term_resize(c, r, face->cell_w, face->cell_h)) return false;
    ls_tui_set_font_index(fi);
    tui_request_regrid();
    return true;
}
/* The screen feed goes back down the console that asked for it: the UART,
   or the network console (ls_netcon). 'term serial' calls wait and baud in
   the asking task before the feed starts; the feed's worker calls them again
   at the end, and that call keeps the choice. */
static void term_uart_write(const char *b, size_t n)
{
    if (ls_netcon_term_write(b, n)) return;
    uart_write_bytes((uart_port_t)CONFIG_ESP_CONSOLE_UART_NUM, b, n);
}
static void term_uart_wait(void)
{
    if (!ls_rterm_is_worker()) ls_netcon_term_claim();
    if (ls_netcon_term_owned()) return;
    uart_wait_tx_done((uart_port_t)CONFIG_ESP_CONSOLE_UART_NUM, pdMS_TO_TICKS(500));
}
static void term_uart_baud(int baud)
{
    if (!ls_rterm_is_worker()) ls_netcon_term_claim();
    if (ls_netcon_term_owned()) return;
    uart_set_baudrate((uart_port_t)CONFIG_ESP_CONSOLE_UART_NUM, (uint32_t)baud);
}

/* A font change is a grid change, and the grid is settled at
   ls_tui_begin. So it is the rotation dance without the rotation: stop the
   session, and the exit path starts a fresh one that reads the new size. */
static volatile bool s_tui_regrid_req = false;
static bool s_context_regrid;
static int s_preferred_font, s_session_font;

static void tui_request_regrid(void)
{
    s_tui_regrid_req = true;
    s_tui_stop = true;
}

/* `tui splash [frame]`: the next session plays the splash again, silently,
   and stops on `frame` for a few seconds so it can be looked at. */
static volatile int s_splash_replay = -1;

/* A manual rotate costs TWO session rebuilds and then loses. */

static ls_imu_pose_t s_manual_pose = LS_IMU_FLAT;
static bool          s_manual_held = false;
static bool s_keyboard_known, s_keyboard_present, s_keyboard_pose_pending;

/* What a rotation actually costs, kept so the next report is a measurement. */

static int64_t s_rebuild_started;

/* Is this session a REBUILD of the last one, or a cold start? */

static volatile bool s_tui_rebuilding;

/* 'display pose N' stands in for turning the board on the bench; -1 reads the sensor. */
static int s_bench_pose = -1;
static ls_imu_pose_t tui_pose(void)
{
    return s_bench_pose >= 0 ? (ls_imu_pose_t)s_bench_pose : ls_imu_pose();
}

static void tui_manual_rotation_taken(void)
{
    s_keyboard_pose_pending = false;
    s_manual_pose = s_imu_ok ? tui_pose() : LS_IMU_FLAT;
    s_manual_held = true;
}

/* The sensor turns the picture only for somebody looking at it: a dark or a
   locked screen stays as it was left, and turns when it is lit and unlocked. */
static bool tui_sensor_may_turn(void)
{
    return s_imu_ok && settings_get_auto_rotate() && !display_ctl_off() && !ls_tui_locked() &&
           !ls_tui_pocket_locked() && !ls_field_calibrating() && !ls_tui_screen_holds_rotation();
}

/* Console calls queue screen changes; only the UI runs lifecycle hooks. */
static int s_tui_screen_req = -1;
/* Flipper mode selection changed the receiver but left HOME on
 * the P4. Resolve the requested app on the UI task, after registration.
 * Keep this separate from radio reconciliation: FALLS may request FM
 * without asking to leave the spectrum screen. */
static int s_tui_mode_req = -1;
static const struct { const char *mode; const char *app; int page; } TUI_MODES[] = {
    { "P25", "p25", -1 }, { "ADS-B", "adsb", -1 },
    { "FM", "fm", -1 }, { "REC", "rec", -1 }, { "POCSAG", "fm", 1 },
};
static bool tui_defer_screen(int index)
{
    if (xTaskGetCurrentTaskHandle() == s_tui_task) return false;
    __atomic_store_n(&s_tui_screen_req, index, __ATOMIC_RELEASE);
    return true;
}

#if defined(LS_BOARD_LIVE_TURN)
/* A square screen: the picture and the touch turn together under a session
   that never knows. A turn chosen by hand is saved; the sensor's is not. */
static volatile int s_turn_req = -1;
static uint32_t s_turns, s_turn_us;

static bool tui_turn_to(int quarter)
{
    static const int8_t UP[4][2] = { {0, 1}, {-1, 0}, {0, -1}, {1, 0} };
    const int64_t t0 = esp_timer_get_time();
    if (ls_panel_ws_turn(quarter) != ESP_OK) return false;
    s_turn_us = (uint32_t)(esp_timer_get_time() - t0);
    s_rotation = quarter & 3;
    ls_compass_set_view_up(UP[s_rotation][0], UP[s_rotation][1]);
    return true;
}

/* Before the start-up picture's first frame, on a dark glass: the way the
   board is held now, or the saved way if it lies flat or will not say in
   200 ms. The picture then stays that way up until the first screen. The
   settings are not loaded this early, so the switch is read from flash. */
static bool s_turned_first;
static bool s_first_by_sensor = true;
static void tui_turn_first(void)
{
    int want = -1;
    ls_imu_pose_t last = LS_IMU_FLAT;
    for (int i = 0; s_imu_ok && s_first_by_sensor && want < 0 && i < 10; i++) {
        ls_imu_sample_t s;
        const ls_imu_pose_t pose = ls_imu_read(&s) ? ls_imu_classify_pose(&s) : LS_IMU_FLAT;
        if (pose != LS_IMU_FLAT && pose == last) want = ls_imu_pose_quarter(pose, false);
        last = pose;
        if (want < 0) vTaskDelay(pdMS_TO_TICKS(20));
    }
    s_turned_first = want >= 0 && tui_turn_to(want);
    if (!s_turned_first) s_turned_first = tui_turn_to(s_rotation);
}

/* UI task. Not while a finger is down: it would land somewhere else. */
static void tui_turn_tick(void)
{
    static int64_t s_read_us;
    const bool held = touch_snapshot().pressed;
    const int req = held ? -1 : __atomic_exchange_n(&s_turn_req, -1, __ATOMIC_ACQ_REL);
    if (req >= 0 && tui_turn_to(req)) {
        s_turns++;
        ls_nvs_call(save_rotation, &s_rotation, 0);
    }
    const int64_t now = esp_timer_get_time();
    if (now - s_read_us < 28000 || !tui_sensor_may_turn()) return;
    s_read_us = now;
    const ls_imu_pose_t pose = tui_pose();
    if (s_manual_held && pose != s_manual_pose && pose != LS_IMU_FLAT) s_manual_held = false;
    const int want = ls_imu_pose_quarter(pose, false);
    if (held || s_manual_held || want < 0 || want == s_rotation || !tui_turn_to(want)) return;
    s_turns++;
    display_ctl_activity();
}
#endif

/* F8 from anywhere: the same step SET > POWER > Keyboard light takes. Only
   with the keyboard fitted, so the saved choice never flips without one. */
static void tui_toggle_keyboard_light(void)
{
    if (!ls_keypad_present()) return;
    const bool on = !settings_get_keyboard_light();
    if (ls_keypad_backlight(on) == ESP_OK) settings_set_keyboard_light(on);
}

static void tui_request_rotate(void)
{
    tui_manual_rotation_taken();
#if defined(LS_BOARD_LIVE_TURN)
    s_turn_req = (s_rotation + 1) % 4;
    return;
#endif
    s_tui_rotate_req = (s_rotation + 1) % 4;
    s_tui_stop = true;
}

/* A rotation is a number now. It was an LVGL display rotation and a
   resize of the old shell as well, under the port lock, and those two calls
   are what repainted the retired interface on every turn. */
static bool tui_apply_rotation(int quarter)
{
    s_rotation = quarter & 3;
    ls_nvs_call(save_rotation, &s_rotation, 0);
    return true;
}

/* The logical size the grid is built against: the panel's own
   native size, turned by the rotation - which is what lv_disp_get_hor_res
   answered for a software-rotated display, asked of the thing that knows. */
static bool s_term_only;     /* the screen is a terminal: no glass to draw pixels on */
static bool tui_logical_size(int *w, int *h)
{
    ls_panel_fb_t fb;
    const bool wide = (s_rotation & 1) != 0;
    s_term_only = false;
    /* A terminal-only screen has a size for each way up and is never turned:
       an odd quarter is its portrait. */
    if (ls_panel_ws_term_view(wide)) {
        s_term_only = true;
        ls_tui_set_corner_radius(0); /* exact remote cell counts, no glass corners */
        ls_tui_set_edge(0, 0);
        if (!ls_panel_fb(&fb)) return false;
        *w = fb.width;
        *h = fb.height;
        return true;
    }
    if (!ls_panel_fb(&fb)) return false;
    *w = wide ? fb.height : fb.width;
    *h = wide ? fb.width : fb.height;
    return true;
}

static bool tui_start_session(void);

static int64_t  s_loop_last_us;
static uint32_t s_loop_avg_us;

/* Where a frame's time goes, one smoothed number per phase. */

static uint32_t s_ph_capture_us;   /* of present: the remote screen's capture */
static uint32_t s_ph_input_us, s_ph_imu_us, s_ph_draw_us, s_ph_present_us,
                s_ph_sleep_us;
static uint32_t s_ph_core_frames[2];
static bool s_tui_stall_test;    /* 'tui stalltest' */

static inline uint32_t ph_avg(uint32_t avg, int64_t dt)
{
    const uint32_t d = dt > 0 ? (uint32_t)dt : 0u;
    return avg ? (avg * 7u + d) / 8u : d;
}

/* The splash while app_main is still working: the globe closes in and the
   progress line fills as boot really gets through its stages, and both reach
   the end together when compact_ui_start hands over. Drawn on the UI's own
   worker before its first session, so nothing else draws meanwhile. */
#define BOOT_SPLASH_STEP_MS 25
static volatile int s_boot_pct;
static const char *volatile s_boot_label;
static volatile bool s_boot_splash_wanted, s_boot_splash_shown, s_boot_splash_handed;

/* One writer until READY hands the screen to the UI task. */
static struct { const char *label; uint32_t ms; } s_boot_times[20];
static unsigned s_boot_count;
static void boot_stamp(const char *label)
{
    const unsigned i = __atomic_load_n(&s_boot_count, __ATOMIC_ACQUIRE);
    if (i >= sizeof(s_boot_times) / sizeof(s_boot_times[0]) ||
        (i && !strcmp(s_boot_times[i-1].label, "FIRST FRAME"))) return;
    s_boot_times[i] = {label, (uint32_t)(esp_timer_get_time()/1000)};
    __atomic_store_n(&s_boot_count, i+1, __ATOMIC_RELEASE);
}

void compact_ui_boot_progress(int pct, const char *label)
{
    if (label) boot_stamp(label);
    if (pct > 100) pct = 100;
    if (pct > s_boot_pct) s_boot_pct = pct;
    if (label) s_boot_label = label;
}

/* The glass that answered at boot, or the board's: its camera hole, how round
   its corners are and, when they are square, the air beside its text. */
static void glass_shape(void)
{
    const ls_panel_desc_t *glass = ls_profile_panel();
    if (glass && glass->cutout_r) {
        ls_tui_set_rotation_cw(s_rotation != 3);
        ls_tui_set_cutout(glass->cutout_cx, glass->cutout_cy, glass->cutout_r);
    }
    ls_tui_set_corner_radius(glass ? glass->corner_r : LS_BOARD_LCD_CORNER_R);
    ls_tui_set_edge(LS_TUI_EDGE_X, LS_TUI_EDGE_Y);
    ls_tui_set_dpi(glass ? glass->dpi : ls_panel_ws_dpi());
}

static void boot_splash_run(void)
{
    ls_tui_set_font_index(tui_pelican_panel() ? 2 : ls_tui_font_for_view(load_font_index(),
                          ls_tui_screen_name(ls_tui_screen_current()), false));
    glass_shape();
    const ls_font_t *boot_face = ls_tui_font_at(ls_tui_font_index());
    ls_panel_ws_term_refont(boot_face->cell_w, boot_face->cell_h);
    int lw = 0, lh = 0;
    if (!tui_logical_size(&lw, &lh) || !ls_tui_begin(lw, lh)) {
        s_boot_splash_wanted = false;       /* the first session animates as before */
        return;
    }
    ls_tui_set_pixels_off(s_term_only);
#if defined(LS_BOARD_LIVE_TURN)
    s_imu_ok = ls_imu_start() == ESP_OK && ls_imu_present();
    tui_turn_first();
#endif
    int cols, rows, cw, ch;
    ls_tui_geometry(&cols, &rows, &cw, &ch);
    tui_surface *sf = ls_tui_surface();
    ls_splash_set_caption(esp_app_get_description()->version);
    const int64_t t0 = esp_timer_get_time();
    float shown = 0;
    for (bool lit = false;; ) {
        /* A boot that never reaches the UI must not leave the globe turning
           over a dead board: after 30 s it finishes anyway. */
        const int target = esp_timer_get_time() - t0 > 30000000 ? 100 : s_boot_pct;
        /* Toward what boot has reached, quickly over a big step and never
           past it, except a slow creep into the next few percent while one
           stage takes its time, so the globe never stands still. */
        const float reach = target >= 100 ? 100.0f : (float)(target + 6 > 99 ? 99 : target + 6);
        float step = (target - shown) * 0.15f;
        if (step < 0.12f) step = 0.12f;
        if (shown + step > reach) step = reach > shown ? reach - shown : 0;
        if (target >= 100 && 100.0f - shown < 0.5f) shown = 100.0f;
        else shown += step;
        ls_splash_set_status(s_boot_label);
        ls_splash_draw(sf, cols, rows, (int)(shown * SPLASH_FRAMES / 100.0f), SPLASH_FRAMES);
        ls_tui_present();
        __atomic_add_fetch(&s_tui_beat, 1, __ATOMIC_RELAXED);   /* alive, for the stall check */
        if (!lit) { display_ctl_reapply(); lit = true; }
        if (shown >= 100.0f) break;
        vTaskDelay(pdMS_TO_TICKS(BOOT_SPLASH_STEP_MS));
    }
    boot_stamp("SPLASH END");
    s_boot_splash_shown = true;
    printf("tui: boot splash %lld ms\n", (esp_timer_get_time() - t0) / 1000);
}

/* `wf cpu MS top` (ls_ctl.c): frames drawn and the longest frame's work since the last call. */
static volatile uint32_t s_diag_frames;
static volatile int64_t s_diag_max_us;
static int64_t s_diag_ph[4];            /* longest input, lap+mod poll, draw, present */
/* Key to screen: from a key's arrival (sent, or read from the keypad) to the
   end of the frame that shows it. s_diag_key_at: the oldest one this frame. */
static int64_t s_diag_key_at, s_diag_key_max_us, s_diag_key_sum_us;
static uint32_t s_diag_keys;
#if LS_DESK_BUILD
static bool s_desk_default_done;
#endif
#include "bench_ui.inc"

static bool tui_session(void)
{
    const bool pelican = tui_pelican_panel();
#if LS_DESK_BUILD
    ls_desk_set_touch_layout(pelican);
#endif
    /* The compass draws its dial on this screen, so it takes its heading
       from the edge that is up on it (portrait top or a landscape side). */
    ls_tui_set_orientation_listener(ls_compass_set_view_up);
    /* Before begin, because begin is where the cell size becomes the
       grid and nothing may change it afterwards. */
    if(!cell_performance_active() && !s_tui_rebuilding) {
        ls_tui_set_font_index(load_font_index());
        s_preferred_font = ls_tui_font_index();
#if LS_DESK_BUILD
        const bool large_desk = pelican && (!s_desk_default_done || tui_desk_on());
#else
        const bool large_desk = false;
#endif
        ls_tui_set_font_index(large_desk ? 2 : ls_tui_font_for_view(s_preferred_font,
                             ls_tui_screen_name(ls_tui_screen_current()), false));
    }
    else if(!s_tui_rebuilding){ls_tui_set_font_index(2);ls_tui_set_daylight(true);ls_tui_set_crisp_text(false);}
    s_session_font = ls_tui_font_index();
    const ls_font_t *remote_face = ls_tui_font_at(s_session_font);
    ls_panel_ws_term_refont(remote_face->cell_w, remote_face->cell_h);
    /* The TUI knows nothing about LVGL now, so hand it the logical size. */
    /* The glass's corner radius, before the grid is laid out against
       it. Board fact in, layout arithmetic inside. */
    glass_shape();

    static bool s_look_restored;
    if (!s_look_restored) {
        s_look_restored = true;
        ls_tui_set_theme(ls_tui_theme_at(settings_get_theme()));
        ls_tui_set_daylight(cell_performance_active()?true:settings_get_daylight());
        /* The language, read at settings_init; a change in Settings > Device
           goes back through the setting (no flash write on this path). */
        ls_i18n_load(settings_get_ui_lang());
        ls_i18n_set_saver(settings_set_ui_lang);
    }
    int lw = 0, lh = 0;
    if (!tui_logical_size(&lw, &lh)) return false;
    while (!ls_tui_begin(lw, lh)) {
        /* Feed admission succeeded but app/grid storage can still exhaust the
           heap during rebuild. Retry a smaller term grid instead of losing UI. */
        int c = lw / remote_face->cell_w, r = lh / remote_face->cell_h;
        if (!s_term_only || (c <= 40 && r <= 12)) {
            printf("tui: could not start\n");
            return false;
        }
        c = c * 3 / 4; if (c < 40) c = 40;
        r = r * 3 / 4; if (r < 12) r = 12;
        ls_panel_ws_term_resize(c, r, remote_face->cell_w, remote_face->cell_h);
        ls_rterm_prepare_grid(c, r);
        const int old_w = lw, old_h = lh;
        if (!tui_logical_size(&lw, &lh) || (lw == old_w && lh == old_h)) return false;
    }
    ls_tui_set_pixels_off(s_term_only);
#if defined(LS_BOARD_LIVE_TURN)
    tui_turn_to(s_rotation);            /* starting the session told the compass "upright" */
#endif
#if LS_HAS_SLIDES
    if (!ls_slide_start()) printf("tui: no slide controls (room or memory)\n");
#endif

    int cols, rows, cw, ch;
    ls_tui_geometry(&cols, &rows, &cw, &ch);
    tui_surface *sf = ls_tui_surface();
    uint32_t us = 0; int drawn = 0;

    /* Registration order is the F-key order and the tab order, and
       HOME is first because boot lands on it. The directory reads the same
       table, so an app cannot be on the tab strip and missing from the
       launcher, or the other way round. */

    if (s_rebuild_started) {
        const uint32_t ms =
            (uint32_t)((esp_timer_get_time() - s_rebuild_started) / 1000);
        s_rebuild_started = 0;
        ls_tui_rebuild_note(ms);
        printf("tui: rebuild %u took %u ms\n",
               (unsigned)ls_tui_rebuild_count(), (unsigned)ms);
    }

    ls_tui_screen_set_dispatch_cb(tui_defer_screen);
    ls_tui_screen_set_rotate_cb(tui_request_rotate);
    ls_tui_screen_set_keylight_cb(tui_toggle_keyboard_light);
    ls_tui_screen_set_regrid_cb(tui_request_regrid);
    /* What a consumed tap feels like. TICK is deliberately at the
       edge of perceptible - it fires on every control in the interface, and
       a tick you notice becomes a tick you resent. */
    ls_tui_set_tap_cb([] { ls_haptic_play(LS_HAPTIC_TICK); });
#if LS_HAS_SLIDES
    ls_slide_sampler_back(true);
#endif
#ifdef TOUCH_RECOVER
    ls_tui_touch_set_source(tui_touch_source);   /* touch may come up later */
#else
    ls_tui_touch_set_source(s_touch_ok ? tui_touch_source : nullptr);
#endif
    /* Front-end warnings (bias-T on, amp forced) as banners. */
    ls_rffe_ui_init();

    extern const ls_tui_screen_t ls_scr_home, ls_scr_p25, ls_scr_fm,
                                 ls_scr_adsb, ls_scr_falls, ls_scr_mesh,
                                 ls_scr_rec, ls_scr_diag, ls_scr_settings,
                                 ls_scr_map, ls_scr_tiles, ls_scr_gps, ls_scr_radios, ls_scr_wireless,
                                 ls_scr_labs, ls_scr_lorasniff, ls_scr_zigbee, ls_scr_dect, ls_scr_subghz, ls_scr_mixrf, ls_scr_cell,
                                 ls_scr_notes, ls_scr_compass, ls_scr_music, ls_scr_rfsurvey, ls_scr_fox,
                                 ls_scr_files, ls_scr_experiments, ls_scr_terminal,
                                 ls_scr_update, ls_scr_tmach, ls_scr_meters, ls_scr_freqs;
    extern const ls_app_doc_t ls_doc_tiles;
    if (ls_app_count() == 0) {
        ls_wireless_set_active(false);
        /* Publish the named values before anything can read them: a user app
           off the card is registered below and draws on the next frame. */
        ls_value_publish_builtin();
        /* ...and the actions beside them: ls_value is what the firmware
           knows, ls_action is what it can be asked to do. A user app binds
           to both by name and to neither by symbol. */
        ls_action_register_builtin();
        ls_freqs_register();
        ls_cell_publish();
        ls_ota_publish();
        ls_services_start();

        static const ls_app_t APPS[] = {
            { "home", "HOME", "directory", LS_ICON_SHARK, TUI_CYAN,
              LS_APP_MAIN, &ls_scr_home, nullptr, &ls_doc_home },
            { "p25",  "P25",  "trunking",  LS_ICON_TOWER, TUI_GREEN,
              LS_APP_MAIN, &ls_scr_p25, tui_live_p25, &ls_doc_p25 },
            { "fm",   "RECEIVER", "AM FM SSB CW", LS_ICON_WAVE, TUI_YELLOW,
              LS_APP_MAIN, &ls_scr_fm, tui_live_fm, &ls_doc_fm },
            { "adsb", "ADSB", "aircraft",  LS_ICON_PLANE, TUI_MAGENTA,
              LS_APP_MAIN, &ls_scr_adsb, tui_live_adsb, &ls_doc_adsb },
            { "falls","FALLS","spectrum",  LS_ICON_FALLS, TUI_BLUE,
              LS_APP_EXTRA, &ls_scr_falls, nullptr, &ls_doc_falls },
            { "freqs","FREQS","frequency list", LS_ICON_FREQS, TUI_YELLOW,
              LS_APP_EXTRA, &ls_scr_freqs, nullptr, &ls_doc_freqs },
#if !LS_LR_EDITION_BUILD
            { "cell", "CELL WATCH", "cell survey", LS_ICON_CELL, TUI_CYAN,
              LS_APP_EXTRA, &ls_scr_cell, nullptr, &ls_doc_cell },
#endif
            { "mesh", "MESH", "meshcore",  LS_ICON_MESH,  TUI_CYAN,
              LS_APP_EXTRA, &ls_scr_mesh, tui_live_mesh, &ls_doc_mesh },

            { "labs", "LORA LABS", "experiments", LS_ICON_LABS, TUI_CYAN,
              LS_APP_EXTRA, &ls_scr_labs, nullptr, &ls_doc_labs },
            { "lorasniff", "LORA SNIFF", "packets", LS_ICON_LORASNIFF, TUI_MAGENTA,
              LS_APP_EXTRA, &ls_scr_lorasniff, nullptr, &ls_doc_lorasniff },
#if LS_HAS_LORA_LR20XX_PROBE
            { "zigbee", "ZIGBEE", "802.15.4", LS_ICON_ZIGBEE, TUI_GREEN,
              LS_APP_EXTRA, &ls_scr_zigbee, nullptr, &ls_doc_zigbee },
            { "dect", "DECT", "cordless phones", LS_ICON_DECT, TUI_GREEN,
              LS_APP_EXTRA, &ls_scr_dect, nullptr, &ls_doc_dect },
#endif
            { "experiments", "EXPERIMENTS", "RF trials", LS_ICON_EXPERIMENT, TUI_MAGENTA,
              LS_APP_EXTRA, &ls_scr_experiments, tui_live_exp, &ls_doc_experiments },
            { "notes", "NOTES", "field notes", LS_ICON_JOURNAL, TUI_GREEN,
              LS_APP_EXTRA, &ls_scr_notes, nullptr, &ls_doc_notes },
            { "compass", "COMPASS", "bearings", LS_ICON_COMPASS, TUI_YELLOW,
              LS_APP_EXTRA, &ls_scr_compass, nullptr, &ls_doc_compass },
            { "rfsurvey", "RF SURVEY", "heat map", LS_ICON_HEAT, TUI_MAGENTA,
              LS_APP_EXTRA, &ls_scr_rfsurvey, ls_rfs_running, &ls_doc_rfsurvey },
            { "fox", "FOX HUNT", "find a TX", LS_ICON_FOX, TUI_YELLOW,
              LS_APP_EXTRA, &ls_scr_fox, nullptr, &ls_doc_fox },

            /* REC was a second tile for this one: it hosted SUB-GHZ's own
               screen for the capture radios, and its CSV and GPS track
               recorders are NOTES' and GPS's. One app, one tile. */
            { "subghz", "SUB-GHZ", "rec + replay", LS_ICON_SUBGHZ, TUI_GREEN,
              LS_APP_EXTRA, &ls_scr_subghz, tui_live_subghz, &ls_doc_subghz },
            { "files", "FILES", "the SD card", LS_ICON_FILES, TUI_YELLOW,
              LS_APP_EXTRA, &ls_scr_files, nullptr, &ls_doc_files },
            { "music", "MUSIC", "audio player", LS_ICON_MUSIC, TUI_MAGENTA,
              LS_APP_EXTRA, &ls_scr_music, nullptr, &ls_doc_music },
            /* PAGER, not CHIP: CHIP is documented as system and health and
               DIAG owns it. Two tiles with one picture says they do the
               same thing - which is exactly what happened, DIAG was
               opened instead of this. A body with a stub aerial is a
               small radio, which is what the keyboard board carries. */
            { "mixrf", "MIX-RF", "keyboard RF", LS_ICON_PAGER, TUI_CYAN,
              LS_APP_EXTRA, &ls_scr_mixrf, nullptr, &ls_doc_mixrf },
            { "diag", "DIAG", "health",    LS_ICON_CHIP,  TUI_WHITE,
              LS_APP_EXTRA, &ls_scr_diag, nullptr, &ls_doc_diag },
            { "terminal", "TERMINAL", "console", LS_ICON_TERMINAL, TUI_GREEN,
              LS_APP_EXTRA, &ls_scr_terminal, nullptr, &ls_doc_terminal },
            { "update", "UPDATE", "firmware", LS_ICON_UPDATE, TUI_CYAN,
              LS_APP_EXTRA, &ls_scr_update, nullptr, &ls_doc_update },
            { "set",  "SET",  "display",   LS_ICON_GEAR,  TUI_BLUE,
              LS_APP_EXTRA, &ls_scr_settings, nullptr, &ls_doc_settings },

            { "map",  "MAP",  "vector tiles", LS_ICON_MAP, TUI_GREEN,
              LS_APP_EXTRA, &ls_scr_map, nullptr, &ls_doc_map },
#if LS_HAS_CARTOCORE
            { "tiles", "TILES", "map regions", LS_ICON_TILES, TUI_CYAN,
              LS_APP_EXTRA, &ls_scr_tiles, nullptr, &ls_doc_tiles },
#endif
            { "gps",  "GPS",  "position",  LS_ICON_SAT,   TUI_YELLOW,
              LS_APP_EXTRA, &ls_scr_gps, tui_live_gps, &ls_doc_gps },

            { "radios", "RADIOS", "power",  LS_ICON_POWER, TUI_RED,
              LS_APP_EXTRA, &ls_scr_radios, nullptr, &ls_doc_radios },
            { "link", "LINK", "Wi-Fi + BLE", LS_ICON_WIRELESS, TUI_CYAN,
              LS_APP_EXTRA, &ls_scr_wireless, nullptr, &ls_doc_link },
            { "drones", "DRONES", "early warning", LS_ICON_DRONE, TUI_CYAN,
              LS_APP_EXTRA, &ls_scr_drones, tui_live_drones, &ls_doc_drones },
            { "digi", "DIGI", "FT8 FT4 WSPR", LS_ICON_DIGI, TUI_GREEN,
              LS_APP_EXTRA, &ls_scr_digi, tui_live_digi, &ls_doc_digi },
            { "sweep", "SWEEP", "passive nearby signals", LS_ICON_SWEEP, TUI_GREEN,
              LS_APP_EXTRA, &ls_scr_sweep, tui_live_sweep, &ls_doc_sweep },
            { "tmach", "TIME MACHINE", "rewind the air", LS_ICON_TMACH, TUI_MAGENTA,
              LS_APP_EXTRA, &ls_scr_tmach, tui_live_tmach, &ls_doc_tmach, NULL, 0, 84, 0 },  /* desk: opens where its toolbar labels fit */
#if defined(CONFIG_LS_RX_HEAD) && CONFIG_LS_RX_HEAD
            { "radio", "RADIO", "receiver + decoders", LS_ICON_RADIO, TUI_GREEN,
              LS_APP_EXTRA, &ls_scr_radio, nullptr, &ls_doc_radio },
#endif
#if defined(CONFIG_LS_EXAMPLE_APP) && CONFIG_LS_EXAMPLE_APP
            LS_EXAMPLE_APP_ENTRY,
#endif
        };
        /* LINK was the thirteenth app, beyond the router's old
           twelve-screen limit, and vanished without a startup error. */
        static_assert(sizeof(APPS) / sizeof(APPS[0]) <= LS_TUI_MAX_SCREENS,
                      "Built-in apps exceed the screen registry capacity");
        for (unsigned i = 0; i < sizeof(APPS) / sizeof(APPS[0]); i++) {
            if(cell_performance_active() && strcmp(APPS[i].id,"cell"))continue;
#if !CONFIG_LS_C6_SDR
            /* A C6 survey can run even when the USB receiver is off. */
            if(LS_LR_EDITION && !strcmp(APPS[i].id,"cell"))continue;
#endif
            const int rc = ls_app_register(&APPS[i]);
            if (rc < 0)
                ESP_LOGE("tdp_ui", "could not register app %s: %s",
                         APPS[i].id, ls_app_register_why(rc));
        }
        /* METERS: its tile is a meter's register over its dial. */
        if (!cell_performance_active()) {
            const ls_app_t meters = { "meters", "METERS", "utility meters",
                LS_ICON_METER, TUI_YELLOW,
                LS_APP_EXTRA, &ls_scr_meters, nullptr, &ls_doc_meters };
            const int rc = ls_app_register(&meters);
            if (rc < 0) ESP_LOGE("tdp_ui", "could not register app meters: %s", ls_app_register_why(rc));
        }
        /* PINS: the user pin map on every board (add-ons by role, pins.txt),
           and on boards with runtime pins (the Nano) the board's own add-on
           wiring as its first page. Its tile is a pin header and its jumper
           wires. */
        if (!cell_performance_active()) {
            extern const ls_tui_screen_t ls_scr_upins;
            const ls_tui_screen_t *pins_screen = &ls_scr_upins;
            const ls_app_t pins = { "pins", "PINS", "add-ons by role",
                LS_ICON_PINS, TUI_GREEN,
                LS_APP_EXTRA, pins_screen, nullptr, &ls_doc_pins };
            const int rc = ls_app_register(&pins);
            if (rc < 0) ESP_LOGE("tdp_ui", "could not register app pins: %s", ls_app_register_why(rc));
        }
        /* STORE: signed apps from terminalbay.com. Its tile is a crate. */
        if (!cell_performance_active()) {
            extern const ls_tui_screen_t ls_scr_store;
            const ls_app_t store = { "store", "STORE", "apps",
                LS_ICON_STORE, TUI_CYAN,
                LS_APP_EXTRA, &ls_scr_store, nullptr, &ls_doc_store };
            const int rc = ls_app_register(&store);
            if (rc < 0) ESP_LOGE("tdp_ui", "could not register app store: %s", ls_app_register_why(rc));
#if LS_HAS_NATIVE_GUESTS
            ls_ota_register_game();
#endif
            ls_netui_register();            /* CHAT and the after-crash report offer */
        }
        /* PACKS: the frequency data packs on the card. A globe over a list. */
        if (!cell_performance_active()) {
            extern const ls_tui_screen_t ls_scr_packs;
            const ls_app_t packs = { "packs", "PACKS", "frequency data",
                LS_ICON_PACKS, TUI_CYAN,
                LS_APP_EXTRA, &ls_scr_packs, nullptr, &ls_doc_packs };
            const int rc = ls_app_register(&packs);
            if (rc < 0) ESP_LOGE("tdp_ui", "could not register app packs: %s", ls_app_register_why(rc));
        }
        /* WARDRIVE: Wi-Fi, Bluetooth, cells and drones logged with GPS. A
           car with its aerial; the app itself is a module (modules.json). */
        if (!cell_performance_active()) {
            extern const ls_tui_screen_t ls_scr_wardrive;
            const ls_app_t wardrive = { "wardrive", "WARDRIVE", "wifi bt cell gps",
                LS_ICON_WARDRIVE, TUI_YELLOW,
                LS_APP_EXTRA, &ls_scr_wardrive, ls_wardrive_running, &ls_doc_wardrive, NULL, 0, 88, 0 };  /* desk: opens where its toolbar labels fit */
            const int rc = ls_app_register(&wardrive);
            if (rc < 0) ESP_LOGE("tdp_ui", "could not register app wardrive: %s", ls_app_register_why(rc));
        }
        /* PARTY: LakeShark users together, finds pinged between them. A
           campfire with two of them by it; the app is a module. */
        if (!cell_performance_active()) {
            extern const ls_tui_screen_t ls_scr_party;
            const ls_app_t party = { "party", "PARTY", "sync finds + map",
                LS_ICON_PARTY, TUI_MAGENTA,
                LS_APP_EXTRA, &ls_scr_party, ls_party_running, &ls_doc_party };
            const int rc = ls_app_register(&party);
            if (rc < 0) ESP_LOGE("tdp_ui", "could not register app party: %s", ls_app_register_why(rc));
        }
        if (!cell_performance_active()) {
            extern const ls_tui_screen_t ls_scr_rtltcp;
            const ls_app_t rtltcp = { "rtltcp", "RTL_TCP", "network SDR",
                LS_ICON_RTLTCP, TUI_CYAN,
                LS_APP_EXTRA, &ls_scr_rtltcp, ls_rtltcp_running, &ls_doc_rtltcp };
            ls_app_register(&rtltcp);
            extern const ls_tui_screen_t ls_scr_routines;
            const ls_app_t routines = { "routines", "ROUTINES", "when this, do that",
                LS_ICON_ROUTINES, TUI_CYAN,
                LS_APP_EXTRA, &ls_scr_routines, ls_routines_running, &ls_doc_routines };
            ls_app_register(&routines);
            extern const ls_tui_screen_t ls_scr_bridge;
            const ls_app_t bridge = { "bridge", "BRIDGE", "two meshes, one talk",
                LS_ICON_BRIDGE, TUI_MAGENTA,
                LS_APP_EXTRA, &ls_scr_bridge, ls_bridge_running, &ls_doc_bridge };
            ls_app_register(&bridge);
            extern const ls_tui_screen_t ls_scr_xlate;
            const ls_app_t xlate = { "xlate", "XLATE", "other languages",
                LS_ICON_XLATE, TUI_CYAN,
                LS_APP_EXTRA, &ls_scr_xlate, nullptr, &ls_doc_xlate };
            ls_app_register(&xlate);
            extern const ls_tui_screen_t ls_scr_learn;
            const ls_app_t learn = { "learn", "LEARN", "found by the 1W",
                LS_ICON_LEARN, TUI_CYAN,
                LS_APP_EXTRA, &ls_scr_learn, nullptr, &ls_doc_learn };
            ls_app_register(&learn);
        }
#if LS_HAS_LAKE_TV
        if (!cell_performance_active()) {
            extern const ls_tui_screen_t ls_scr_tv;
            const ls_app_t tv = { "tv", "LAKE TV", "FLRC television",
                LS_ICON_TV, TUI_CYAN,
                LS_APP_EXTRA, &ls_scr_tv, ls_tv_running, &ls_doc_tv };
            const int rc = ls_app_register(&tv);
            if (rc < 0) ESP_LOGE("tdp_ui", "could not register app tv: %s", ls_app_register_why(rc));
        }
#endif

        {
            static const char *const TABS[] = { "home", "mesh", "radios", "set" };
            int idx[4], n = 0;
            for (unsigned i = 0; i < sizeof(TABS) / sizeof(TABS[0]); i++) {
                const ls_app_t *a = ls_app_by_id(TABS[i]);
                if (!a || !a->screen) continue;
                const int si = ls_tui_screen_index_of(a->screen);
                if (si >= 0) idx[n++] = si;
            }
            if (n) ls_tui_screen_set_tabs(idx, n);
        }
        /* The lock page, and the lock at boot when a PIN asks for it. Once:
           a rotation rebuilds the session, not the unit. */
        {
            static bool s_lock_ready;
            if (!s_lock_ready) { s_lock_ready = true; ls_lock_init(); }
        }

        /* What each app tells the rest of the unit while it is not
           the one on screen. Installed here because this is the one place
           that already knows which apps this build has - see ls_notify.h. */
        ls_notify_add_probe(ls_scr_mesh_notice);
        ls_notify_add_probe(ls_rid_notice);
        ls_notify_add_probe(ls_learn_poll);
        ls_sweep_init();

        /* And what a notice is allowed to DO when one arrives.

           ls_notify keeps ring/vibe in its own statics because the hook reads
           them on the draw path and must not touch NVS there. Nothing loaded
           them until now, so the stored preference was read by nobody and the
           firmware alerted however it was compiled. */
        ls_notify_set_alerts(settings_get_alert_ring(),
                             settings_get_alert_vibe());

        /* User apps last, so they land after the built-ins in the directory
           and can never displace one. A missing card is not an error. */
        boot_stamp("INTERNAL APPS");
        if (!cell_performance_active()) ls_lap_scan_internal();
        boot_stamp("SD APPS");
        const int user = cell_performance_active()?0:ls_userapp_load_dir("/sdcard/apps");
        boot_stamp("PINS");
        if (user) printf("tui: %d user app(s) from /sdcard/apps\n", user);
        ls_lap_pins_boot();             /* the user pin map, /sdcard/lakeshark/pins.txt */
        if (ls_userapp_last_error())
            printf("tui: user app rejected - %s\n", ls_userapp_last_error());
        /* The boot reads of the card are done: the map worker's scans may start. */
        if (ls_carto_boot_reads_done) ls_carto_boot_reads_done();
        /* The first registered screen is already current, so screen_show(0)
         * intentionally skips its enter hook. A focused session starts it here. */
#if !LS_LR_EDITION_BUILD
        if(cell_performance_active() && ls_scr_cell.enter)ls_scr_cell.enter();
#endif
    }

    ls_tui_invalidate();

    /* A rebuilt session goes straight to the screen.

       Read and cleared here so exactly one session skips it: whatever put
       this task back is done being special, and the next cold start gets its
       splash. The panel still has to be lit - that was the first frame's
       job and it is not part of the animation - and it is lit from the same
       stored brightness either way. */
    const int replay = s_splash_replay;
    s_splash_replay = -1;
    const bool rebuilt = s_tui_rebuilding && replay < 0;
    s_tui_rebuilding = false;
#if LS_DESK_BUILD
    /* The desk is on by default where the screen is the PC's: the virtual
       'term' panel. Once per boot; 'desk off' sticks across regrids. */
    if (!s_desk_default_done) {
        s_desk_default_done = true;
        const char *pn = ls_panel_ws_name();
        if (pelican || (pn && !strcmp(pn, "term"))) ls_desk_set_enabled(true);
    }
#endif
    if (rebuilt) {
        const int64_t start = esp_timer_get_time();
        tui_draw_frame(sf);
        ls_tui_present();
        ls_ui_perf_frame(&s_perf, start, esp_timer_get_time());
        tui_perf_service();
        display_ctl_reapply();
    }

    ls_splash_set_caption(esp_app_get_description()->version);
    const int last_frame = replay >= 0 && replay < SPLASH_FRAMES ? replay : SPLASH_FRAMES;
    /* The boot splash already played the animation through: this session
       draws only its last frame, the picture already on the glass, and the
       chime and buzz go with it as they always did. */
    const bool handed = s_boot_splash_shown && !s_boot_splash_handed && replay < 0;
    if (handed) s_boot_splash_handed = true;
    else ls_splash_set_status(nullptr);
    const int first_frame = handed ? last_frame : 0;
    for (int frame = first_frame; !rebuilt && frame <= last_frame; frame++) {
        const int64_t start = esp_timer_get_time();
        ls_splash_draw(sf, cols, rows, frame, SPLASH_FRAMES);
        ls_tui_present();
        ls_ui_perf_frame(&s_perf, start, esp_timer_get_time());
        tui_perf_service();
        /* First frame is on the glass; safe to light it now. */
        if (frame == first_frame) display_ctl_reapply();
        if (frame == last_frame && replay < 0) {
            /* The chime and the buzz with the splash's last frame, not its
               first: on the first the amplifier had only just come up and
               the radios were starting beside it, and the chime played
               distorted. */

            /* NOT AFTER A BOOT THAT DID NOT FINISH. */

            /* WHAT ACTUALLY WENT DOWN, found by capturing the panic. */

            const ls_safe_boot_t *sb = ls_safe_boot_result();
            if (sb && sb->faults > 0) {
                LS_PRINTF(fmt_compact_ui_tui_last_boot_failed, "tui: last boot failed at '%s' - starting silent\n",
                       ls_safe_stage_name((ls_safe_stage_t)sb->prev_stage));
            } else {
                if(!cell_performance_active())snd_boot_start(settings_get_boot_sound());
            }
            /* Vibration follows the vibrate preference, not the sound one -
               somebody who silences a device in a pocket has not asked for
               it to stop buzzing, and the reverse is just as true. */
            if (settings_get_alert_vibe()) ls_haptic_play(LS_HAPTIC_CONFIRM);
        }
        vTaskDelay(pdMS_TO_TICKS(SPLASH_STEP_MS));
    }
    if (replay >= 0) ls_tui_dump();
    if (!rebuilt) vTaskDelay(pdMS_TO_TICKS(replay >= 0 ? 6000 : SPLASH_HOLD_MS));
    ls_splash_end();
    ls_splash_set_status(nullptr);

    ls_tui_invalidate();
    touch_back_publish(true);
    const int64_t first_start = esp_timer_get_time();
    tui_draw_frame(sf);
    int full = ls_tui_present();
    boot_stamp("FIRST FRAME");
    ls_ui_perf_frame(&s_perf, first_start, esp_timer_get_time());
    tui_perf_service();
    ls_tui_last_cost(&us, &drawn);
    printf("tui: %dx%d cells at %dx%d px\n", cols, rows, cw, ch);
    printf("tui: first paint  %d cells  %lu us\n", full, (unsigned long)us);

    s_imu_ok = (ls_imu_start() == ESP_OK) && ls_imu_present();
    LS_PRINTF(fmt_compact_ui_tui_holding_the_screen, "tui: holding the screen - %s to rotate, 'tui off' to exit\n",
           s_imu_ok ? "turn it over or press F11" : "press F11");

    ls_keypad_backlight(settings_get_keyboard_light());
    ls_power_init();
    /* A new session starts its own count: the gap since the last one
       is a rebuild, not a frame. */
    s_loop_last_us = 0;
    s_loop_avg_us = 0;
    s_ph_input_us = s_ph_imu_us = s_ph_draw_us = s_ph_present_us = 0;
    s_ph_sleep_us = 0;
    s_ph_core_frames[0] = s_ph_core_frames[1] = 0;
    int64_t tv_ui_time = 0;     /* LAKE TV: start of the last full frame */
    bool tv_input = false;      /* LAKE TV: input woke the last video wait */
    while (!s_tui_stop) {
        /* LAKE TV playing: drain the receiver, keep the screen awake and,
           within tv_menu_ms() of a full frame and with no input waiting,
           refresh only the picture and skip the rest of the frame. */
        const int64_t tv_before = esp_timer_get_time();
        const bool tv_active = tv_service();
        ls_tui_tv_video(tv_active);
        if (tv_active && !display_ctl_off()) display_ctl_activity();
        if (tv_active && !tv_input && tv_ui_time &&
            tv_before - tv_ui_time < 1000 * (int64_t)tv_menu_ms() && !display_ctl_off() && !ls_power_dark() &&
            !touch_edge_pending() && !(ls_keypad_present() && ls_keypad_pending()) &&
            tv_refresh_video((uint32_t)(esp_timer_get_time() - tv_before))) {
            const int ms = tv_wait_ms(14);
            if (s_tui_wake) tv_input = xSemaphoreTake(s_tui_wake, pdMS_TO_TICKS(ms)) == pdTRUE;
            else vTaskDelay(pdMS_TO_TICKS(ms));
            continue;
        }
        tv_input = false;
        tv_ui_time = 0;
        tui_perf_service();
        (void)ls_nvs_time_take_us();    /* this frame's storage time starts here */
        /* The frame's start, for the phase split. */
        const int64_t ph_start = esp_timer_get_time();
        if (!++s_open_frame) s_open_frame = 1;
        panic_crumb_who_frame(s_open_frame);
        TuiInputCost input{ph_start, 0, "input"};
        {
            const int64_t now = ph_start;
            if (s_loop_last_us) {
                const uint32_t dt = (uint32_t)(now - s_loop_last_us);
                s_loop_avg_us = s_loop_avg_us ? (s_loop_avg_us * 7u + dt) / 8u
                                              : dt;
            }
            s_loop_last_us = now;
        }

        ls_vitals_tick(esp_timer_get_time());
        input.mark("vitals");

        /* The auto-dim clock; it gates itself to five ticks a second. */
        display_ctl_tick();
        input.mark("display");
        /* The screen went dark: a PIN set to lock then locks now, so the
           tap that lights it again lands on the lock page. */
        /* Where it never goes dark by itself (the Nano: no auto-dim, no
           screen-off), the dim stands in, or with no dim either the idle
           time a dim would wait. */
        {
            static bool s_was_due;
            const bool due = display_ctl_off() ||
                             (!display_ctl_off_armed() &&
                              (display_ctl_dimmed() ||
                               display_ctl_idle_s() >= (unsigned)display_ctl_autodim_timeout()));
            if (due && !s_was_due) ls_lock_dark();
            if (!due && s_was_due) ls_tui_pocket_say();
            s_was_due = due;
        }
        input.mark("lock");
        /* WATCH parks and restores around the dark (ls_power.h). */
        ls_power_tick();
        input.mark("power");
        /* The screensaver: opens from an idle HOME, ends at the dark. */
        ls_saver_tick();
        input.mark("saver");
        /* FREQS: a save's banner, a console tune. */
        ls_freqs_tick();
        input.mark("freqs");

        /* Attachment selects landscape once, including a keyboard present at
           boot. Keep this state across session rebuilds so turning the board
           does not repeatedly reapply the attachment orientation. */
        ls_keypad_tick();
        bool kbd_now = ls_keypad_present();
        if (!ls_tui_screen_holds_rotation() && (!s_keyboard_known || kbd_now != s_keyboard_present)) {
            bool detached = s_keyboard_known && !kbd_now;
            s_keyboard_known = true;
            s_keyboard_present = kbd_now;
            if (kbd_now) {
                tui_manual_rotation_taken();
                s_keyboard_pose_pending = s_manual_pose == LS_IMU_FLAT;
                if (s_rotation != 1) { s_tui_rotate_req = 1; s_tui_stop = true; }
            } else if (detached) {
                s_manual_held = s_keyboard_pose_pending = false;
                if (s_rotation != 0) { s_tui_rotate_req = 0; s_tui_stop = true; }
            }
        }

        input.mark("keypad");
        /* TURN THE SCREEN TO MATCH THE HAND HOLDING IT. */

#if defined(LS_BOARD_LIVE_TURN)
        {
            const int64_t from = esp_timer_get_time();
            tui_turn_tick();
            s_ph_imu_us = ph_avg(s_ph_imu_us, esp_timer_get_time() - from);
        }
        if (false)
#else
        if (!s_tui_stop && tui_sensor_may_turn())
#endif
        {
            const int64_t ph_imu = esp_timer_get_time();
            /* A pose is only adopted after it has held for half a second, so
               reading it every frame bought nothing and cost an I2C
               transaction - 1.5 to 5 ms - out of every 40 ms frame. Ten
               samples a second still sees a turn well inside that hold. */
            static int64_t s_imu_read_us;
            static ls_imu_pose_t s_imu_last = LS_IMU_FLAT;
            if (ph_imu - s_imu_read_us >= 100000) {
                s_imu_read_us = ph_imu;
                s_imu_last = tui_pose();
            }
            const ls_imu_pose_t pose = s_imu_last;
            if (s_keyboard_pose_pending && pose != LS_IMU_FLAT) {
                s_manual_pose = pose;
                s_keyboard_pose_pending = false;
            }
            s_ph_imu_us = ph_avg(s_ph_imu_us, esp_timer_get_time() - ph_imu);

            /* A manual rotate stands until the board is moved.

               Without this the block below undoes it on the next pass and
               charges a second teardown for the privilege. The latch clears
               the moment the pose actually changes, so picking the unit up
               and turning it still works immediately - what it will not do
               is argue with a deliberate press. */
            if (s_manual_held && pose != s_manual_pose && pose != LS_IMU_FLAT)
                s_manual_held = false;

            /* FLAT: -1, leave it where it is. The TFT glass found at boot
               swaps the two landscapes (#31); the AMOLED keeps its mapping. */
            const ls_panel_desc_t *glass = ls_profile_panel();
            const int want = ls_imu_pose_quarter(pose, glass && glass->kind == LS_PANEL_KIND_HI8561);
            if (!s_manual_held && want >= 0 && want != s_rotation) {
                /* Turning the board over is using it. */
                display_ctl_activity();
                s_tui_rotate_req = want;
                s_tui_stop = true;
            }
        }

        input.mark("imu");
        if (s_tui_lock_req >= 0) {
            ls_tui_set_locked(s_tui_lock_req != 0);
            s_tui_lock_req = -1;
        }
        ls_keypad_event_t ev;
        while (ls_keypad_read(&ev)) {
            /* The hardware FIFO has no timestamps: first software receipt. */
            ls_ui_perf_input(&s_perf, esp_timer_get_time());
            if (!s_diag_key_at) s_diag_key_at = esp_timer_get_time();
            /* A key on a dark or dimmed screen lights it and does nothing else. */
            const bool was_dark = display_ctl_off() || display_ctl_dimmed();
            display_ctl_activity();
            const ls_keymap_entry_t *k = ls_keymap_lookup(ev.row, ev.col);
            if (!k) continue;
            /* Modifiers keep their bookkeeping even then: a SHIFT held into the
               dark and let go to wake it would otherwise stay held. */
            if (was_dark && k->key != LS_KEY_SHIFT && k->key != LS_KEY_FN) continue;
            if (k->key == LS_KEY_SHIFT || k->key == LS_KEY_FN) {
                ls_keymap_modifier_t *mod = k->key == LS_KEY_SHIFT ? &s_shift : &s_fn;
                ls_keymap_modifier_t *other = k->key == LS_KEY_SHIFT ? &s_fn : &s_shift;
                if (ev.pressed) (void)ls_keymap_modifier_use(other);
                ls_keymap_modifier_event(mod, (uint8_t)(1u << ev.col), ev.pressed);
                continue;
            }

            /* Consume on the next press, including navigation, CAPS, REC,
               or an Fn key with no symbol. Releases never spend a tap. */
            const bool shift = ev.pressed && ls_keymap_modifier_use(&s_shift);
            const bool fn = ev.pressed && ls_keymap_modifier_use(&s_fn);

            if (k->key == LS_KEY_RECORD) {
                if (ev.pressed) {
                    s_mic_down_us = esp_timer_get_time();
                } else if (s_mic_down_us) {
                    const int64_t held = esp_timer_get_time() - s_mic_down_us;
                    s_mic_down_us = 0;
                    ls_tui_router_key(held > 500000 ? LS_TK_MIC_HOLD : LS_TK_MIC, 0);
                }
                continue;
            }

            if (!ev.pressed) continue;
            if (k->key == LS_KEY_CAPS) { s_caps = !s_caps; continue; }
            char ch = 0;
            ls_tk_t tk = tui_key_from_matrix(k, shift, fn, &ch);
#if LS_HAS_SLIDES
            if (tk != LS_TK_NONE && slide_key(tk)) continue;
#endif
            if (tk != LS_TK_NONE) ls_tui_router_key(tk, ch);
        }
        /* Touch is polled beside the keyboard and lands in the same router,
           so a screen cannot tell which drove it. */
        input.mark("keys");
        ls_tui_touch_t tap;
        bool slid = false;
        touch_back_publish(true);
        for (int i = 0; i < TOUCH_EDGES; i++) {
            if (touch_back_take()) break;
            if (slide_finger()) { slid = true; break; }
            const bool tapped = ls_tui_touch_poll(&tap);
            if (touch_back_take()) break;
            if (tapped) ls_tui_router_touch(tap.col, tap.row);
#if LS_HAS_SLIDES
            static uint32_t s_drags_seen;
            int x0, y0, x1, y1;
            const uint32_t drags = ls_tui_touch_drags(&x0, &y0, &x1, &y1);
            if (drags != s_drags_seen) { s_drags_seen = drags; (void)ls_tui_router_drag(x0, y0, x1, y1); }
#endif
            if (!touch_edge_pending()) break;
        }
        if (slid) {                 /* held as long as the finger was: not a frame */
            s_loop_last_us = tv_ui_time = 0;
            continue;
        }

        input.mark("touch");
        if (__atomic_load_n(&bench_state, __ATOMIC_ACQUIRE) == QUEUED_BENCH) bench_begin();
        if (s_tui_open_req >= 0) {
            ls_app_open(s_tui_open_req);
            s_tui_open_req = -1;
            input.mark("open");
        }
        /* Between frames, where the grid is one whole frame. */
        if (__atomic_load_n(&s_tui_shot_req, __ATOMIC_ACQUIRE) == SHOT_WANTED) {
            unsigned state = SHOT_WANTED;
            if (__atomic_compare_exchange_n(&s_tui_shot_req, &state, SHOT_COPYING, false,
                                            __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
                s_tui_shot = ls_tui_shot_copy();
                state = SHOT_COPYING;
                if (!__atomic_compare_exchange_n(&s_tui_shot_req, &state, SHOT_READY, false,
                                                 __ATOMIC_RELEASE, __ATOMIC_RELAXED))
                    free(s_tui_shot); /* console gave up */
            }
            input.mark("shot");
        }
        /* The last presented frame is on the glass whole here. */
        if (tui_png_snapshot()) input.mark("png");
        /* 'tui rec': the grid as it is on the glass, when the sender is free. */
        if (s_rec_on) {
            const int64_t now = esp_timer_get_time();
            if (now - s_rec_last_cap_us >= REC_FRAME_US) {
                tui_surface *sf = ls_tui_surface();
                if (s_rec_ready) s_rec_skipped++;
                else if (sf && sf->w == s_rec_cols && sf->h == s_rec_rows) {
                    memcpy(s_rec_snap, sf->front, (size_t)s_rec_cols * s_rec_rows * sizeof(tui_cell));
                    size_t gn = 0;
                    const uint8_t *glass = ls_tui_glass_now(&gn);
                    if (s_rec_glass && glass && gn == s_rec_glass_n) memcpy(s_rec_glass, glass, gn);
                    tui_rect ir;
                    const uint16_t *isrc = nullptr;
                    int iw = 0, ih = 0;
                    uint32_t iser = 0;
                    const bool has = ls_tui_image_now(&ir, &isrc, &iw, &ih, &iser);
                    const bool changed = has != s_rec_img_on ||
                        (has && (isrc != s_rec_img_src || iser != s_rec_img_serial || iw != s_rec_img_w ||
                                 ih != s_rec_img_h || memcmp(&ir, &s_rec_img_rect, sizeof(ir))));
                    if (changed && (s_rec_img_new || now - s_rec_img_us >= REC_IMAGE_US)) {
                        const size_t bytes = (size_t)iw * ih * sizeof(uint16_t);
                        if (has && bytes > s_rec_img_cap) {
                            heap_caps_free(s_rec_img);
                            s_rec_img = (uint16_t *)ls_mem_plain(heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM));
                            s_rec_img_cap = s_rec_img ? bytes : 0;
                        }
                        s_rec_img_on = has && s_rec_img;
                        if (s_rec_img_on) {
                            /* A ring picture (a waterfall) is copied in the
                               order it is seen, from where it starts. */
                            int rx0 = 0, ry0 = 0;
                            ls_tui_image_ring_offset(&rx0, &ry0);
                            if (!rx0 && !ry0) memcpy(s_rec_img, isrc, bytes);
                            else for (int y = 0; y < ih; y++) {
                                const uint16_t *line = isrc + (size_t)((y + ry0) % ih) * iw;
                                uint16_t *out = s_rec_img + (size_t)y * iw;
                                memcpy(out, line + rx0, (size_t)(iw - rx0) * sizeof(uint16_t));
                                memcpy(out + iw - rx0, line, (size_t)rx0 * sizeof(uint16_t));
                            }
                            s_rec_img_rect = ir;
                            s_rec_img_w = iw; s_rec_img_h = ih;
                            s_rec_img_x0 = rx0; s_rec_img_y0 = ry0;
                            s_rec_img_src = isrc; s_rec_img_serial = iser;
                        }
                        s_rec_img_new = true;
                        s_rec_img_us = now;
                    }
                    s_rec_snap_us = now;
                    s_rec_ready = true;
                    if (s_rec_task) xTaskNotifyGive(s_rec_task);
                } else s_rec_on = false;          /* turned: the grid changed shape */
                s_rec_last_cap_us = now;
            }
        }

        input.mark("recorder");
        const int screen = __atomic_exchange_n(&s_tui_screen_req, -1, __ATOMIC_ACQ_REL);
        if (screen >= 0) ls_tui_screen_show(screen);
        const int mode = __atomic_exchange_n(&s_tui_mode_req, -1, __ATOMIC_ACQ_REL);
        if (mode >= 0) {
            const ls_app_t *app = ls_app_by_id(TUI_MODES[mode].app);
            if (app && app->screen) {
                display_ctl_nudge();     /* from a console or a remote terminal: a dark screen stays dark */
                ls_tui_screen_show(ls_tui_screen_index_of(app->screen));
                if (TUI_MODES[mode].page >= 0)
                    ls_scr_fm_show_page(TUI_MODES[mode].page);
            }
        }

        input.mark("screen");
        /* Injected taps go through the same router entry as real ones, so a
           console tap and a thumb cannot disagree about what a cell does. */
        while (s_tui_tap_r != s_tui_tap_w) {
            ls_ui_perf_input(&s_perf, esp_timer_get_time());
            display_ctl_nudge();
            const int c = s_tui_tap[s_tui_tap_r].col;
            const int r = s_tui_tap[s_tui_tap_r].row;
            s_tui_tap_r = (uint8_t)((s_tui_tap_r + 1) % TUI_INJECT_N);
            ls_tui_router_touch(c, r);
            input.mark("tap");
        }

        while (s_tui_inject_r != s_tui_inject_w) {
            /* From the send, so `perf` counts the wait for this loop too. */
            ls_ui_perf_input(&s_perf, (uint64_t)s_tui_inject[s_tui_inject_r].at_us);
            if (!s_diag_key_at) s_diag_key_at = s_tui_inject[s_tui_inject_r].at_us;
            display_ctl_nudge();
            ls_tk_t k  = s_tui_inject[s_tui_inject_r].k;
            char    ch = s_tui_inject[s_tui_inject_r].ch;
            s_tui_inject_r = (uint8_t)((s_tui_inject_r + 1) % TUI_INJECT_N);
#if LS_HAS_SLIDES
            if (slide_key(k)) continue;
#endif
            ls_tui_router_key(k, ch);
            input.mark("key");
        }

        if (ls_input_drain()) display_ctl_nudge();
        input.mark("drain");

        /* One status update per frame, from where the truth lives - the router does not go looking for it. */

        char right[48];
        /* Under Daylight the field says so and names the theme it
           will hand back to. F9 steps that theme without changing a pixel of
           the white screen, and this is where the step shows. Portrait keeps
           its single field, for the reason above. */
        if (ls_tui_is_wide() && ls_tui_daylight())
            snprintf(right, sizeof(right), "%sDaylight (%s)",
                     ls_keypad_present() ? "KBD " : "",
                     ls_tui_get_theme()->name);
#if LS_HAS_SLIDES
        else if (ls_tui_is_square()) {
            /* No room for the theme's name: what is plugged in, and the sound. */
#if LS_TV_RX_USB
            const char *rx = ls_w16_present() ? "W16 " : "";
#else
            const char *rx = "";
#endif
            if (audio_is_muted()) snprintf(right, sizeof(right), "%sMUTE", rx);
            else snprintf(right, sizeof(right), "%sVOL %d", rx, audio_volume_get());
        }
#endif
        else if (ls_tui_is_wide())
            snprintf(right, sizeof(right), "%s%s",
                     ls_keypad_present() ? "KBD " : "",
                     ls_tui_get_theme()->name);
        else
            snprintf(right, sizeof(right), "%s",
                     ls_keypad_present() ? "KBD" : "");
        ls_tui_status_set(NULL, right);

        {
            /* Local time in the zone SET picked (AUTO: from the last fix),
               "--:--" until something has set the clock. */
            char clk[12];
            ls_tz_tick();
            ls_tz_status_clock(clk, sizeof(clk));
#if LS_HAS_SLIDES
            if (ls_tui_is_square() && !ls_time_is_synced()) {     /* no clock yet: how long it has been on */
                const unsigned m = (unsigned)(esp_timer_get_time() / 60000000);
                if (m < 100) snprintf(clk, sizeof(clk), "up %um", m); else snprintf(clk, sizeof(clk), "up %uh", m / 60);
            }
#endif
            ls_tui_status_set_clock(clk);
        }

        /* Known dense instruments change grid before their first draw. Full
           waterfalls embedded in FM/P25 are detected by the draw below. */
        if (pelican && !s_tui_stop && tui_desk_on() && ls_tui_font_index() != 2) {
            s_context_regrid = true;
            ls_tui_set_font_index(2);
            tui_request_regrid();
            continue;
        }
        if (!cell_performance_active() && !s_tui_stop && !tui_desk_on() && ls_tui_font_index() != 0 &&
            ls_tui_font_for_view(s_preferred_font,
                ls_tui_screen_name(ls_tui_screen_current()), false) == 0) {
            s_context_regrid = true;
            ls_tui_set_font_index(0);
            tui_request_regrid();
            continue;
        }
        const int64_t ph_draw = esp_timer_get_time();
        input.mark("status", ph_draw);
        s_ph_input_us = ph_avg(s_ph_input_us, ph_draw - ph_start);
        const uint32_t wf_before = ls_wf_full_draw_sequence();
        static int64_t last_tray_services;
        touch_back_publish(true);
        const bool tray_first=ls_tui_tray_priority();
        const auto poll_services=[]() {
            ls_lap_poll();
            ls_mod_poll();
            ls_psram_poll();
        };
        if (!tray_first) poll_services();
        const int64_t ph_polled = esp_timer_get_time();
        tui_draw_frame(sf);
        if (!cell_performance_active() && !s_tui_stop && !tui_desk_on()) {
            const int wanted = ls_tui_font_for_view(s_preferred_font,
                ls_tui_screen_name(ls_tui_screen_current()),
                wf_before != ls_wf_full_draw_sequence());
            if (wanted != ls_tui_font_index()) {
                s_context_regrid = true;
                ls_tui_set_font_index(wanted);
                tui_request_regrid();
                continue;
            }
        }
        const bool measured = __atomic_load_n(&bench_state, __ATOMIC_ACQUIRE) == RUNNING_BENCH && !ls_anim_pending();
        const int64_t ph_present = esp_timer_get_time();
        s_ph_draw_us = ph_avg(s_ph_draw_us, ph_present - ph_draw);
        /* A dark WATCH panel shows nothing: the frame is not sent to it. */
        bool frame_clean = false;
        ls_tui_tray_cost_t tray_cost = {};
        const bool panel_on = !ls_power_dark();
        if (panel_on) {
            tui_present_with_back();
            tray_cost = ls_tui_tray_cost();
            frame_clean = ls_tui_present_clean();
            if (tv_active && !display_ctl_off()) {
                uint32_t serial = 0;
                if (ls_tui_image_now(nullptr, nullptr, nullptr, nullptr, &serial)) {
                    tv_panel_presented(serial, (uint32_t)(ph_start - tv_before), (uint32_t)(ph_draw - ph_start),
                                       (uint32_t)(ph_present - ph_draw), (uint32_t)(esp_timer_get_time() - ph_present));
                    tv_ui_time = ph_start;
                }
            }
        }
        /* A remote terminal watching: the grid just presented, when its last
           frame has gone. Here rather than before the input, so a key's
           result goes out this frame and not after the next sleep. */
        ls_lap_presented();
        const int64_t ph_capture = esp_timer_get_time();
        if (ph_draw - ph_start > s_diag_ph[0]) s_diag_ph[0] = ph_draw - ph_start;
        if (ph_polled - ph_draw > s_diag_ph[1]) s_diag_ph[1] = ph_polled - ph_draw;
        if (ph_present - ph_polled > s_diag_ph[2]) s_diag_ph[2] = ph_present - ph_polled;
        if (ph_capture - ph_present > s_diag_ph[3]) s_diag_ph[3] = ph_capture - ph_present;
        if (s_diag_key_at) {
            const int64_t k = ph_capture - s_diag_key_at;
            s_diag_key_at = 0;
            s_diag_keys++; s_diag_key_sum_us += k;
            if (k > s_diag_key_max_us) s_diag_key_max_us = k;
        }
#if LS_HAS_SLIDES
        ls_slide_tick();
        slide_settle();
#endif
        ls_rterm_capture();
        /* 'tui cast': the frame just presented is whole in the framebuffer. */
        ls_cast_presented(frame_clean);
        if (tray_first && ph_capture-last_tray_services>=40000) {
            last_tray_services=ph_capture;
            poll_services();
        }
        const int64_t ph_sleep = esp_timer_get_time();
        if (panel_on) tui_tray_frame(tray_cost, ph_sleep - ph_start, ph_present - ph_polled);
        s_ph_capture_us = ph_avg(s_ph_capture_us, ph_sleep - ph_capture);
        /* 'carto trace': a frame phase long enough to hold up a click's answer. */
        if (ph_draw - ph_start > 40000) ls_map_trace("slow input", (int32_t)((ph_draw - ph_start) / 1000), 0);
        if (ph_present - ph_draw > 40000) ls_map_trace("slow draw", (int32_t)((ph_present - ph_draw) / 1000), ls_tui_screen_current());
        if (ph_sleep - ph_present > 40000) ls_map_trace("slow present", (int32_t)((ph_sleep - ph_present) / 1000), 0);
        ls_ui_perf_frame(&s_perf, ph_start, ph_sleep);
        {   /* a probe this frame took is answered now its frame is on the glass */
            portENTER_CRITICAL(&s_touch_lock);
            const int64_t from = s_probe_taken_from;
            if (from) {
                const int64_t us = ph_sleep - from;
                touch_lat_probe(&s_tlat, us <= 0 ? 0u : us > 0xFFFFFFFFll ? 0xFFFFFFFFu : (uint32_t)us);
                s_probe_taken_from = 0;
                s_probe_done++;
            }
            portEXIT_CRITICAL(&s_touch_lock);
        }
        tui_slow_frame(ph_start, ph_draw, ph_polled, ph_present, ph_sleep, ls_nvs_time_take_us(), input);
        if (measured) bench_presented(ph_capture);
        tui_open_frame(ph_start, ph_draw, ph_polled, ph_present, ph_sleep);
        s_ph_present_us = ph_avg(s_ph_present_us, ph_sleep - ph_present);
        s_ph_core_frames[esp_cpu_get_core_id() ? 1 : 0]++;
        __atomic_add_fetch(&s_tui_beat, 1, __ATOMIC_RELAXED);
        /* 'tui stalltest': park this loop for good, to prove the stall check. */
        if (__atomic_load_n(&s_tui_stall_test, __ATOMIC_ACQUIRE)) {
            ESP_LOGW("tui", "stall test: the UI loop stops here");
            for (;;) vTaskDelay(portMAX_DELAY);
        }

        /* A shorter sleep while a picture is still arriving. */

        /* short keyboard taps must not wait behind the normal
           40 ms idle cadence. The touch sampler updates every 10 ms. */
        /* The idle cadence is a period, not a pause after the work: a
           waterfall frame costs ~16 ms, and sleeping a flat 40 ms after it
           ran the loop at 56 ms (18 fps). Sleeping to the 40 ms mark keeps
           the cadence the rest of the loop was written for, and the floor
           still hands lower-priority tasks at least 15 ms every frame. */
        int sleep_ms = 10;
        if (tray_cost.frozen || ls_tui_tray_priority()) sleep_ms=portTICK_PERIOD_MS;
        else if (ls_keyboard_active() || ls_numpad_active()) sleep_ms = 10;
        else if (ls_map_render_busy()) sleep_ms = 5;
        else {
            const int spent_ms = (int)((esp_timer_get_time() - ph_start) / 1000);
            /* Focused mode (the desk's one-app full rate): a 20 ms period.
               A full-screen app (an immersive game: PINBALL, CARRIER) runs a
               33 ms period, 30 frames a second; the rest keep 40 ms. */
            int base_ms = ls_power_frame_ms(LS_DESK_BUILD ? (ls_desk_focused() ? 20 : 40)
                                            : ls_tui_screen_is_full() ? 33 : 40);
            /* A dark panel shows nothing: in any power mode, four frames a
               second keep the screens' state moving at a tenth of the cost,
               unless someone watches remotely (telnet, cast, a recording). */
            /* An app fills the mixer once a frame, and it holds 128 ms: at four frames
               a second SOUND BOARD played in pieces half of that long. */
            const bool sounds = ls_lap_sound_playing && ls_lap_sound_playing();
            if (display_ctl_off() && !ls_rterm_active() && !ls_cast_active() && !s_rec_on && !s_rec_busy && !sounds &&
                base_ms < 250)
                base_ms = 250;
            /* Idle: the same frame for a while, nobody touching or watching
               and no source streaming, so the loop slows until something
               changes or input wakes it (ls_tui_idle.h). The draw still runs. */
            /* A keypad no longer holds full rate: the sleep below asks it for a
               key every 20 ms, so a press still wakes at once. */
            const bool why[IDLE_B_N] = { LS_DESK_BUILD != 0, ls_tui_screen_is_full(), ls_rterm_active(),
                                         s_rec_on || s_rec_busy, ls_wf_owner() != LS_WF_OWNER_NONE,
                                         touch_snapshot().pressed, touch_edge_pending() };
            bool busy = sounds;
            s_idle_busy_last = 0;
            for (int b = 0; b < IDLE_B_N; b++)
                if (why[b]) { busy = true; s_idle_busy_n[b]++; s_idle_busy_last |= 1u << b; }
            sleep_ms = ls_idle_period(&s_idle, frame_clean, busy, base_ms) - spent_ms;
            /* A full-screen game draws every frame and its frames run long;
               a 15 ms floor after a 50 ms frame was a quarter of its rate.
               It still yields 4 ms a frame to the tasks below it. */
            const int floor_ms = ls_tui_screen_is_full() ? 4 : 15;
            if (sleep_ms < floor_ms) sleep_ms = floor_ms;
        }
        if (tv_active) sleep_ms = tv_wait_ms(sleep_ms);   /* paced to the next picture */
        /* An injected key or tap, or a touch edge, ends the sleep. */
        const int64_t ph_nap = esp_timer_get_time();
        s_diag_frames++;
        if (ph_nap - ph_start > s_diag_max_us) s_diag_max_us = ph_nap - ph_start;
        /* With a keypad the nap is cut in 20 ms slices and each asks the part
           whether a key waits (one register read), so drawing can slow down
           and a key still lands within 20 ms. */
        const bool kp = sleep_ms > 20 && ls_keypad_present();
        for (int left = sleep_ms; left > 0;) {
#if defined(LS_BOARD_LIVE_TURN)
            const int slice = left > 30 ? 30 : left;     /* a turn is looked for this often */
#else
            const int slice = kp && left > 20 ? 20 : left;
#endif
            if (s_tui_wake) {
                if (xSemaphoreTake(s_tui_wake, pdMS_TO_TICKS(slice)) == pdTRUE) { tv_input = true; ls_idle_wake(&s_idle); break; }
            } else vTaskDelay(pdMS_TO_TICKS(slice));
            left -= slice;
#if defined(LS_BOARD_LIVE_TURN)
            tui_turn_tick();
#endif
            if (kp && ls_keypad_pending()) { tv_input = true; ls_idle_wake(&s_idle); break; }
        }
        if (esp_timer_get_time() - ph_nap > (int64_t)sleep_ms * 1000 + 30000)   /* woke late: another task had the core */
            ls_map_trace("late wake", (int32_t)((esp_timer_get_time() - ph_nap) / 1000), sleep_ms);
        s_ph_sleep_us = ph_avg(s_ph_sleep_us, esp_timer_get_time() - ph_sleep);
    }

    if (!s_tui_regrid_req && s_tui_rotate_req < 0) {
        const ls_app_t *active = ls_app_current();
        if (active && ls_lap_by_id(active->id)) ls_tui_screen_show(0);
    }
    ls_keypad_backlight(false);
#if LS_HAS_SLIDES
    ls_slide_stop();
#endif
    touch_back_publish(false);
    ls_lap_presented();
    ls_tui_end();
    display_ctl_reapply();

    /* The old LVGL screen showed through on rotations. took
       one repaint away and the rotation kept causing another; removed the shell it came from, so nothing else draws this panel
       between two sessions. */
    if (s_tui_regrid_req) {
        s_tui_regrid_req = false;
        /* A rebuild, not a power-on. See s_tui_rebuilding. */
        s_tui_rebuilding = true;
        uint8_t idx = (uint8_t)ls_tui_font_index();
        if (s_context_regrid) {
            s_context_regrid = false;
            printf("tui: view font %s; preference %s retained\n",
                   ls_tui_font_label(idx), ls_tui_font_label(s_preferred_font));
        } else if (idx != s_session_font) {
            s_preferred_font = idx;
            esp_err_t e = cell_performance_active()?ESP_OK:ls_nvs_call(save_font, &idx, 0);
            printf("tui: font %s, saved=%s\n", ls_tui_font_label(idx), esp_err_to_name(e));
        }
        s_tui_stop = false;
        return true;
    } else if (s_tui_rotate_req >= 0) {
        int quarter = s_tui_rotate_req;
        s_tui_rotate_req = -1;
        s_rebuild_started = esp_timer_get_time();
        /* Likewise. A quarter turn is not a power-on. */
        s_tui_rebuilding = true;
        tui_apply_rotation(quarter);
        printf("tui: %d degrees, %s\n", quarter * 90,
               (quarter % 2) ? "landscape" : "portrait");
        /* Rebuild the grid on the same reserved stack. */
        s_tui_stop = false;
        return true;
    } else {
        fputs(LS_TEXT(msg_compact_ui_tui_stopped_nothing_else, "tui: stopped - nothing else draws the panel; 'tui' starts it again\n"), stdout);
    }
    return false;
}

/* enabling C6 moved this stack to RTC RAM (0x5010952c). HOME then
 * spent 39 ms comparing an unchanged grid. Reserve DRAM and reuse one task
 * across rotation/regrid, so neither memory pressure nor overlap with the
 * previous session changes stack placement. A stopped UI sleeps here. */
/* The desktop runs each app's router inside a window, one level deeper: FM
 * in a desk window overflowed 6 KB in newlib's float formatting, and at 8 KB
 * left 1.3 KB unused. */
/* At 9216, P25 in a desk window left only 1.1 KB unused: keep 10 KB. */
#if defined(CONFIG_LS_PANEL_RUNTIME) && CONFIG_LS_PANEL_RUNTIME
#define TUI_STACK_BYTES 10240
#else
/* 6 KB overflowed opening ADS-B on the T-Display (stack protection fault
   in float formatting, 2.20.0). */
#define TUI_STACK_BYTES 8192
#endif
static StackType_t s_tui_stack[TUI_STACK_BYTES / sizeof(StackType_t)]
    __attribute__((aligned(16)));
static StaticTask_t s_tui_tcb;
static TaskHandle_t s_tui_worker;

extern "C" void ls_tui_frame_diag(uint32_t *frames, uint32_t *max_ms)
{
    *frames = s_diag_frames; *max_ms = (uint32_t)(s_diag_max_us / 1000);
    s_diag_frames = 0; s_diag_max_us = 0;
    printf("  phases ms: input %ld poll %ld draw %ld present %ld\n", (long)(s_diag_ph[0] / 1000),
           (long)(s_diag_ph[1] / 1000), (long)(s_diag_ph[2] / 1000), (long)(s_diag_ph[3] / 1000));
    memset(s_diag_ph, 0, sizeof(s_diag_ph));
    if (s_diag_keys)
        printf("  keys %lu, to screen avg %ld max %ld ms\n", (unsigned long)s_diag_keys,
               (long)(s_diag_key_sum_us / s_diag_keys / 1000), (long)(s_diag_key_max_us / 1000));
    s_diag_keys = 0; s_diag_key_sum_us = s_diag_key_max_us = 0;
}

/* Loading and checkpointing the node directory both wait on the card.
   A 60 s checkpoint took 464 ms on the P4. Keep the one tick owner across
   regrids, with the same load/retry and save timers as before. */
static void nodes_io(void *)
{
    for (;;) {
        ls_nodes_tick(esp_timer_get_time());
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}

static void tui_task(void *arg)
{
    (void)arg;
    ls_nvs_time_task(xTaskGetCurrentTaskHandle());
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        tui_perf_service();
        /* Woken early in boot: the splash runs until compact_ui_start has
           been reached, and the first session follows straight on. */
        if (s_boot_splash_wanted && !s_boot_splash_shown) boot_splash_run();
        if (!s_tui_task) continue; /* A perf request can wake a stopped UI. */
        static TaskHandle_t nodes;
        if (!nodes && xTaskCreateWithCaps(nodes_io, "nodes_io", 4096, nullptr, 1, &nodes,
                                          MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS)
            ESP_LOGW("tui", "node directory worker unavailable");
        while (tui_session()) {}
        s_tui_task = nullptr;
        tui_perf_service();
    }
}

static int perf_cmd(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "boot")) {
        const unsigned n = __atomic_load_n(&s_boot_count, __ATOMIC_ACQUIRE);
        for (unsigned i = 0; i < n; ++i)
            printf("boot_ms=%lu %s\n", (unsigned long)s_boot_times[i].ms, s_boot_times[i].label);
        return 0;
    }
    const bool reset = argc == 2 && !strcmp(argv[1], "reset");
    const bool tray = argc >= 2 && !strcmp(argv[1], "tray");
    const unsigned mode = tray && argc == 3 ?
        !strcmp(argv[2], "live") ? 3u : !strcmp(argv[2], "fast") ? 4u : 0u : 0u;
    if (argc != 1 && !reset && !(tray && (argc == 2 || mode))) {
        printf("usage: perf [boot|reset|tray [live|fast]]\n");
        return 1;
    }
    if (__atomic_load_n(&s_perf_request, __ATOMIC_ACQUIRE)) {
        printf("perf_error=ui_busy\n");
        return 1;
    }
    /* Sample the existing panel counter on the console task, just like
     * diagnostics. Nothing waits on or adds work to the panel ISR. */
    const int64_t start = esp_timer_get_time();
    const uint32_t before = ls_panel_refresh_count();
    if (!tray) vTaskDelay(pdMS_TO_TICKS(1000));
    const uint32_t refreshes = ls_panel_refresh_count() - before;
    const int64_t elapsed = esp_timer_get_time() - start;
    __atomic_store_n(&s_perf_request, mode ? mode : reset ? 2u : 1u, __ATOMIC_RELEASE);
    if (!s_tui_worker) tui_perf_service();
    else xTaskNotifyGive(s_tui_worker);
    /* A stalled UI must not wedge the console. A timed-out request is left
     * owned by the UI; another command cannot reuse its snapshot until done. */
    const int64_t deadline = esp_timer_get_time() + 1000000;
    while (__atomic_load_n(&s_perf_request, __ATOMIC_ACQUIRE)) {
        if (esp_timer_get_time() >= deadline) {
            printf("perf_error=ui_timeout\n");
            return 1;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    if (tray) {
        auto &t = s_tray_snapshot;
        const unsigned p95 = ls_ui_perf_percentile(&t.frame, 95);
        printf("tray mode=%s n=%u window=%u p95_us=%u max_us=%u resume_max_us=%u\n",
               s_tray_fast_snapshot ? "fast" : "live", (unsigned)t.count,
               (unsigned)t.frame.count, p95 * 100, (unsigned)t.max_us, (unsigned)t.resume_max_us);
        if (t.count) {
            const auto &c = t.cost;
            printf("tray worst screen=%d app_draw_us=%u tray_draw_us=%u copy_us=%u write_us=%u present_us=%u rows=%u frozen=%u\n",
                   t.screen, (unsigned)t.app_us, (unsigned)c.tray_us, (unsigned)c.copy_us,
                   (unsigned)c.write_us, (unsigned)c.present_us, (unsigned)c.rows, (unsigned)c.frozen);
        }
        return 0;
    }
    const uint16_t p50 = ls_ui_perf_percentile(&s_perf_snapshot.frame, 50);
    const uint16_t p95 = ls_ui_perf_percentile(&s_perf_snapshot.frame, 95);
    const uint16_t max = ls_ui_perf_percentile(&s_perf_snapshot.frame, 100);
    const uint16_t input = ls_ui_perf_percentile(&s_perf_snapshot.input, 95);
    LS_PRINTF(fmt_compact_ui_fps_frame_ms_p50, "fps=%.1f frame_ms_p50=%.1f frame_ms_p95=%.1f frame_ms_max=%.1f "
           "panel_hz=%.1f input_ms_p95=%.1f late_frames=%lu screen=%s\n",
           s_perf_snapshot.fps_x10 / 10.0, p50 / 10.0, p95 / 10.0, max / 10.0,
           elapsed > 0 ? refreshes * 1000000.0 / elapsed : 0.0, input / 10.0,
           (unsigned long)s_perf_snapshot.late_frames, s_perf_screen);
    /* The slow frames of this window, worst first in the summary line. */
    const unsigned n = s_slow_snap_count < TUI_SLOW_N ? s_slow_snap_count : TUI_SLOW_N;
    unsigned worst = 0;
    for (unsigned i = 1; i < n; i++) if (s_slow_snap[i].ms > s_slow_snap[worst].ms) worst = i;
    if (!n) printf("slow_frames=0\n");
    else printf("slow_frames=%u worst_ms=%lu worst_phase=%s worst_screen=%s\n", s_slow_snap_count,
                (unsigned long)s_slow_snap[worst].ms, TUI_PHASE[s_slow_snap[worst].phase & 3],
                s_slow_snap[worst].screen);
    const uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000);
    for (unsigned k = 0; k < n; k++) {
        const TuiSlow &e = s_slow_snap[(s_slow_snap_count - n + k) % TUI_SLOW_N];
        printf("slow %6.1f s ago %5lu ms %-7s %-13s storage %lu ms  %s %lu ms\n", (now_ms - e.at_ms) / 1000.0,
               (unsigned long)e.ms, TUI_PHASE[e.phase & 3], e.screen, (unsigned long)e.flash_ms,
               e.step, (unsigned long)e.step_ms);
    }
    if (s_open_snap.frames) tui_open_say(&s_open_snap);
    return 0;
}

/* A UI that stops drawing used to freeze the board with nothing recorded: the
 * task watchdog does not watch ls_tui, and a reset wipes the live state. The
 * session loop runs every frame even at idle, so no progress for 15 s while a
 * session is up is a stall. It is reported then, and at 60 s the run ends in a
 * panic, which saves the crumb record, the trail and a core dump.
 *
 * The check runs on its own task, not the esp_timer task: anything on the
 * timer task that waits (an app's live lamp, an NVS call) used to take the
 * check down with it, and the board froze with no record at all. It also
 * watches the timer task itself through a one-second beat. Reports go out
 * with esp_rom_printf, which takes no lock, so a task stuck holding the
 * console or log lock cannot silence them. 60 s is far past any legitimate
 * pause in the loop. */
#define TUI_STALL_WARN_S  15
#define TUI_STALL_ABORT_S 60
static uint32_t s_timer_beat;
static void tui_timer_beat(void *arg)
{
    (void)arg;
    __atomic_add_fetch(&s_timer_beat, 1, __ATOMIC_RELAXED);
}

/* Where a switched-out task is parked, for addr2line against the archived
 * ELF: its saved frame starts at its top of stack (the TCB's first word),
 * mepc then ra; flash code addresses further up are its callers. Flash code
 * only: internal RAM is executable on the P4 too, so a wider test reads data
 * words as callers. */
static void tui_stall_where(const char *name, char state, const uint32_t *top, const uint32_t *end)
{
    if (!(esp_ptr_internal(top) || esp_ptr_external_ram(top)) || top + 2 > end) return;
    char at[200];
    int n = snprintf(at, sizeof(at), "stall: %-16s %c pc=0x%08lx ra=0x%08lx callers", name, state,
                     (unsigned long)top[0], (unsigned long)top[1]);
    int found = 0;
    for (const uint32_t *p = top + 2; p < end && found < 8 && n < (int)sizeof(at) - 12; p++)
        if (*p >= SOC_IROM_LOW && *p < SOC_IROM_HIGH) {
            n += snprintf(at + n, sizeof(at) - n, " 0x%08lx", (unsigned long)*p);
            found++;
        }
    esp_rom_printf("%s\n", at);
    /* The UI task's and the timer task's places go into the last words too,
       so a report after the abort names them (11-25: a report from the LR's
       FM-to-LR2021 freeze had only the abort, the dump went to USB only). */
    if (!strncmp(name, "ls_tui/", 7) || !strncmp(name, "esp_timer/", 10)) ls_errlog_note(at);
}

/* Every task that is not running, with where it is parked: a stall is one
 * task waiting on another, and the other is usually the answer. Ready tasks
 * too ('R'): the 2026-11-15 FM-switch stall left ls_tui ready for a minute
 * with both cores idle, and a blocked-only list could not say where it was.
 * Each core's running task and live PC (the assist-debug PC record) first. */
static EXT_RAM_BSS_ATTR TaskStatus_t s_stall_tasks[64];
static void tui_stall_dump(void)
{
    for (int core = 0; core < 2; core++) {
        TaskHandle_t cur = xTaskGetCurrentTaskHandleForCore(core);
        esp_rom_printf("stall: core%d runs %s pc=0x%08lx\n", core, cur ? pcTaskGetName(cur) : "?",
                       (unsigned long)REG_READ(core ? ASSIST_DEBUG_CORE_1_RCD_PDEBUGPC_REG
                                                    : ASSIST_DEBUG_CORE_0_RCD_PDEBUGPC_REG));
    }
    const UBaseType_t n = uxTaskGetSystemState(s_stall_tasks, 64, nullptr);
    for (UBaseType_t i = 0; i < n; i++) {
        const TaskStatus_t *t = &s_stall_tasks[i];
        const char st = t->eCurrentState == eBlocked ? 'B' : t->eCurrentState == eSuspended ? 'S'
                      : t->eCurrentState == eReady ? 'R' : 0;
        if (!st || (st == 'R' && !strncmp(t->pcTaskName, "IDLE", 4))) continue;
        const uint32_t *top = *(uint32_t *const *)t->xHandle;
        char name[24];
        snprintf(name, sizeof(name), "%s/%u", t->pcTaskName, (unsigned)t->uxCurrentPriority);
        tui_stall_where(name, st, top, top + 96);
    }
}

static void tui_stall_task(void *arg)
{
    (void)arg;
    uint32_t last_ui = 0, last_timer = 0;
    int ui_still = 0, timer_still = 0;
#if LS_HAS_USB_DIAG
    unsigned hb = 0;
#endif
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        const uint32_t beat = __atomic_load_n(&s_tui_beat, __ATOMIC_RELAXED);
#if LS_HAS_USB_DIAG
        if (++hb >= 10) { hb = 0; tab5_diag_beat(beat, ls_tui_screen_name(ls_tui_screen_current())); }
#endif
        if (!s_tui_task || s_tui_stop || beat != last_ui) { last_ui = beat; ui_still = 0; }
        else ui_still++;
        const uint32_t tb = __atomic_load_n(&s_timer_beat, __ATOMIC_RELAXED);
        if (tb != last_timer) { last_timer = tb; timer_still = 0; }
        else timer_still++;
        const bool ui_due = ui_still == TUI_STALL_WARN_S || ui_still == TUI_STALL_ABORT_S;
        const bool timer_due = timer_still == TUI_STALL_WARN_S || timer_still == TUI_STALL_ABORT_S;
        if (!ui_due && !timer_due) continue;
        if (ui_due) {
            static const char *const STATE[] = { "running", "ready", "blocked", "suspended", "deleted", "invalid" };
            const eTaskState st = s_tui_worker ? eTaskGetState(s_tui_worker) : eInvalid;
            char line[96];
            ui_stall_line(line, sizeof(line), ui_still, ls_tui_screen_name(ls_tui_screen_current()),
                          STATE[st <= eInvalid ? st : eInvalid]);
            esp_rom_printf("%s\n", line);
            ls_errlog_note(line);
        }
        if (timer_due)
            esp_rom_printf("E tui: esp_timer stalled: no timer callback for %d s\n", timer_still);
        tui_stall_dump();
        if (ui_still >= TUI_STALL_ABORT_S || timer_still >= TUI_STALL_ABORT_S) {
            /* Keep the reason after the task dump in the bounded RTC tail. */
            char why[64];
            snprintf(why, sizeof(why), "stall: ui_still=%d timer_still=%d", ui_still, timer_still);
            ls_errlog_note(why);
            abort();
        }
    }
}

static bool tui_start_session(void)
{
    static esp_timer_handle_t beat_timer;
    static TaskHandle_t stall_task;
    if (!beat_timer) {
        const esp_timer_create_args_t a = { .callback = tui_timer_beat, .arg = nullptr,
                                            .dispatch_method = ESP_TIMER_TASK, .name = "tui_beat",
                                            .skip_unhandled_events = true };
        if (esp_timer_create(&a, &beat_timer) == ESP_OK)
            esp_timer_start_periodic(beat_timer, 1000000);
    }
    if (!stall_task) {
#if CONFIG_LS_RAM_BUDGET
        /* Read-only diagnostics, timer/task queries and abort on a fatal
         * stall; no flash/NVS writes. Preserve the full diagnostic stack.
         * Permanent static task: never self-delete this PSRAM stack. */
        static EXT_RAM_BSS_ATTR StackType_t stack[3072 / sizeof(StackType_t)]
            __attribute__((aligned(16)));
#else
        static StackType_t stack[3072 / sizeof(StackType_t)] __attribute__((aligned(16)));
#endif
        static StaticTask_t tcb;
        stall_task = xTaskCreateStaticPinnedToCore(tui_stall_task, "tui_stall", sizeof(stack),
                                                   nullptr, configMAX_PRIORITIES - 2, stack, &tcb, tskNO_AFFINITY);
    }
    if (s_tui_task) return true;

    /* Taking the screen ends the shell's transition fence. */

    app_ui_park_release();

    s_tui_stop = false;
    if (!s_tui_worker) {
        /* Core 1: the LR2021 IQ capture (prio 23) and the P25 decoder busy core 0;
           unpinned, the TUI landed there and frames took up to 324 ms (1.4 ms here). */
        s_tui_worker = ls_flash_task_create_static(tui_task, "ls_tui",
            sizeof(s_tui_stack), nullptr, 4, s_tui_stack, &s_tui_tcb,
            1);
        if (!s_tui_worker) return false;
    }
    s_tui_task = s_tui_worker;
    xTaskNotifyGive(s_tui_worker);
    return true;
}

void compact_ui_splash_early(void)
{
    if (cell_performance_active() || s_boot_splash_wanted) return;
    if (ls_panel_start() != ESP_OK) return;     /* compact_ui_start tries again */
    nvs_handle_t h;
    if (nvs_open("compact_ui", NVS_READONLY, &h) == ESP_OK) {
        uint8_t r = LS_BOARD_DEFAULT_ROTATION; nvs_get_u8(h, "rotation", &r); nvs_close(h); if (r < 4) s_rotation = r;
    }
#if defined(LS_BOARD_LIVE_TURN)
    if (nvs_open("sdr-tool", NVS_READONLY, &h) == ESP_OK) {
        uint8_t on = 1; nvs_get_u8(h, "autorot", &on); nvs_close(h); s_first_by_sensor = on != 0;
    }
#endif
    ls_panel_set_brightness(0);
    display_ctl_init();                 /* default level until settings load */
    if (!s_tui_worker) {
        s_tui_worker = ls_flash_task_create_static(tui_task, "ls_tui",
            sizeof(s_tui_stack), nullptr, 4, s_tui_stack, &s_tui_tcb, 1);
        if (!s_tui_worker) return;
    }
    s_boot_splash_wanted = true;
    xTaskNotifyGive(s_tui_worker);
}

static bool tui_rotate_to(int quarter)
{
#if defined(LS_BOARD_LIVE_TURN)
    s_turn_req = quarter & 3;
    for (int i = 0; i < 30 && s_rotation != (quarter & 3); i++) vTaskDelay(pdMS_TO_TICKS(10));
    printf("tui: %d degrees, turned in %lu us\n", s_rotation * 90, (unsigned long)s_turn_us);
    return true;
#endif
    bool was_running = (s_tui_task != nullptr);

    if (was_running) {
        s_tui_stop = true;
        /* The session releases the port lock on its way out; waiting for the
           handle to clear is what makes the lock below safe to take. */
        for (int i = 0; i < 100 && s_tui_task; i++) vTaskDelay(pdMS_TO_TICKS(20));
        if (s_tui_task) { printf("tui: session did not stop\n"); return false; }
    }

    s_rebuild_started = esp_timer_get_time();
    if (!tui_apply_rotation(quarter)) { s_rebuild_started = 0; return false; }
    if (was_running) s_tui_rebuilding = true;
    printf("tui: %d degrees, %s\n", s_rotation * 90,
           (s_rotation % 2) ? "landscape" : "portrait");

    if (was_running && !tui_start_session()) {
        printf("tui: could not restart\n");
        return false;
    }
    return true;
}

/* The card, and what is on it.

   A mount that fails has several causes and they need different things done:
   no card in the slot, a card with no readable filesystem, or a board that
   declares no pins. `sd` says which. `sd ls` lists a directory, because the
   first question after "is it mounted" is always "is my file where I think
   it is" - and answering that over a serial link beats pulling the card. */
/* WRITE A FILE TO THE CARD OVER THE CONSOLE.

   The board already accepts uploads over HTTP - that is what the web widget
   posts to - but reaching it needs Wi-Fi, and the `wifi` console command
   lives in gui_link.cpp which this headless build does not compile. So on a
   bench cable there was no way to put a file on the card at all, which is
   the wrong answer when the card is right there on the end of a serial
   line.

   'sd put <name> <base64>' writes one chunk; 'sd put <name>' with no payload
   truncates the file first. Base64 because a P25 profile is text with
   newlines in it and the console splits arguments on whitespace - and
   because a transfer that survives an interrupted line is worth more than
   one that is readable in the scrollback.

   At most one directory level, no '..' and no absolute path, so a write
   lands in the card's root or one folder directly under it. The folder is
   created if missing, which is how a user app reaches /sdcard/apps over a
   bench cable. */
static int sd_put(int argc, char **argv)
{
    if (argc < 3) { fputs(LS_TEXT(msg_compact_ui_sd_usage_sd_put, "sd: usage 'sd put [dir/]<name> [base64]'\n"), stdout); return 1; }
    const char *name = argv[2];
    /* One separator at most, never leading, never trailing, and no '..',
       so the widest a name can reach is <mount>/<dir>/<file>. */
    const char *slash = strchr(name, '/');
    if (!*name || strstr(name, "..") || strchr(name, '\\') ||
        (slash && (slash == name || !slash[1] || strchr(slash + 1, '/')))) {
        LS_PRINTF(fmt_compact_ui_sd_refusing_name_or, "sd: refusing '%s' - <name> or <dir>/<name>, nothing deeper\n",
               name);
        return 1;
    }
    if (!ls_sdcard_mounted()) { printf("sd: not mounted\n"); return 1; }

    if (slash) {
        char dir[280];
        const size_t n = (size_t)(slash - name);
        snprintf(dir, sizeof(dir), "%s/%.*s", LS_SDCARD_MOUNT, (int)n, name);
        /* EEXIST is the normal case from the second chunk on. */
        if (mkdir(dir, 0777) != 0 && errno != EEXIST) {
            printf("sd: cannot create %s\n", dir);
            return 1;
        }
    }

    char full[280];
    snprintf(full, sizeof(full), "%s/%s", LS_SDCARD_MOUNT, name);

    /* No payload truncates, so a transfer starts from nothing rather than
       appending to whatever was there from a previous attempt. */
    FILE *f = fopen(full, argc >= 4 ? "ab" : "wb");
    if (!f) { printf("sd: cannot open %s\n", full); return 1; }
    if (argc < 4) { fclose(f); printf("sd: %s truncated\n", full); return 0; }

    const char *in = argv[3];
    const size_t capacity = strlen(in) / 4 * 3 + 3;
    uint8_t *decoded = static_cast<uint8_t *>(heap_caps_malloc(capacity, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    size_t wrote = 0;
    if (!decoded || !ls_base64_decode(in, decoded, capacity, &wrote)) {
        heap_caps_free(decoded); fclose(f); printf("sd: bad base64 or no PSRAM\n"); return 1;
    }
    const bool ok = fwrite(decoded, 1, wrote, f) == wrote;
    heap_caps_free(decoded);
    if (!ok) { fclose(f); printf("sd: write failed\n"); return 1; }
    fclose(f);
    printf("sd: +%u bytes -> %s\n", (unsigned)wrote, full);
    return 0;
}

/* A path on the card, as given or under the mount; nothing that climbs out. */
static bool sd_path(const char *in, char *out, size_t n)
{
    if (!in || !*in || strstr(in, "..") || strchr(in, '\\')) return false;
    const size_t m = strlen(LS_SDCARD_MOUNT);
    if (!strncmp(in, LS_SDCARD_MOUNT, m) && (in[m] == '/' || !in[m])) snprintf(out, n, "%s", in);
    else snprintf(out, n, "%s/%s", LS_SDCARD_MOUNT, in[0] == '/' ? in + 1 : in);
    return true;
}

/* 'sd get FILE': the file as base64 lines of 76, each starting '~', between
   a begin line with its size and an end line with its CRC-32, so a remote
   terminal can take any file off the card. With a baud the serial port runs at
   that speed from the begin line to the end line, for files of many megabytes;
   Ctrl-C ends it early.
   'sd rm' removes a file or an empty folder, 'sd mkdir' makes one. */
static int sd_get(const char *path, int baud)
{
    static const char abc[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    struct stat st;
    FILE *f = (stat(path, &st) == 0 && !S_ISDIR(st.st_mode)) ? fopen(path, "rb") : NULL;
    if (!f) { printf("sd: cannot open %s\n", path); return 1; }
    printf("sd: get begin %s %lu\n", path, (unsigned long)st.st_size);
    const uart_port_t port = (uart_port_t)CONFIG_ESP_CONSOLE_UART_NUM;
    if (baud) {
        fflush(stdout);
        uart_wait_tx_done(port, pdMS_TO_TICKS(500));
        uart_set_baudrate(port, (uint32_t)baud);
        vTaskDelay(pdMS_TO_TICKS(500));             /* the other end changes over */
    }
    uint8_t in[57];
    char line[80];
    uint32_t crc = 0;
    unsigned long total = 0, lines = 0;
    bool stopped = false;
    size_t got;
    while ((got = fread(in, 1, sizeof(in), f)) > 0) {
        crc = esp_rom_crc32_le(crc, in, got);
        total += got;
        char *o = line;
        *o++ = '~';
        for (size_t i = 0; i < got; i += 3) {
            const uint32_t v = (uint32_t)in[i] << 16 | (i + 1 < got ? (uint32_t)in[i + 1] << 8 : 0) |
                               (i + 2 < got ? in[i + 2] : 0);
            *o++ = abc[v >> 18 & 63];
            *o++ = abc[v >> 12 & 63];
            *o++ = i + 1 < got ? abc[v >> 6 & 63] : '=';
            *o++ = i + 2 < got ? abc[v & 63] : '=';
        }
        *o = 0;
        puts(line);
        if (++lines % 32 == 0) {
            vTaskDelay(1);
            /* Many megabytes take many minutes, and nobody can type at this
               speed by accident: Ctrl-C ends the file early. */
            uint8_t k[16];
            const int n = baud ? uart_read_bytes(port, k, sizeof(k), 0) : 0;
            if (n > 0 && memchr(k, 3, (size_t)n)) { stopped = true; break; }
        }
    }
    fclose(f);
    printf("sd: get %s %s %lu bytes crc %08lx\n", stopped ? "stopped" : "end", path, total, (unsigned long)crc);
    if (baud) {
        fflush(stdout);
        uart_wait_tx_done(port, pdMS_TO_TICKS(500));
        vTaskDelay(pdMS_TO_TICKS(500));
        uart_set_baudrate(port, CONFIG_ESP_CONSOLE_UART_BAUDRATE);
    }
    return 0;
}

#include "ls_sd_receive.inc"

static int sd_cmd(int argc, char **argv)
{
    if (argc >= 2 && !strcmp(argv[1], "receive")) return sd_receive(argc, argv);
    if (argc >= 2 && !strcmp(argv[1], "nocard")) {
        printf("sd: restarting without the card; reset or power off to use it again\n");
        fflush(stdout);
        vTaskDelay(pdMS_TO_TICKS(100));
        ls_sdcard_nocard_restart();
        return 0;
    }
    if (argc >= 2 && !strcmp(argv[1], "put")) return sd_put(argc, argv);
    if (argc >= 3 && (!strcmp(argv[1], "get") || !strcmp(argv[1], "rm") || !strcmp(argv[1], "mkdir"))) {
        char path[280];
        if (!ls_sdcard_mounted()) { printf("sd: not mounted\n"); return 1; }
        if (!sd_path(argv[2], path, sizeof(path))) { printf("sd: refusing '%s'\n", argv[2]); return 1; }
        if (!strcmp(argv[1], "get")) {
            const int baud = argc >= 4 ? atoi(argv[3]) : 0;
            if (argc >= 4 && (baud < 115200 || baud > 2500000)) { printf("sd: get FILE [115200-2500000 baud]\n"); return 1; }
            return sd_get(path, baud);
        }
        struct stat st;
        int rc;
        if (!strcmp(argv[1], "mkdir")) rc = mkdir(path, 0777);
        else rc = stat(path, &st) != 0 ? -1 : S_ISDIR(st.st_mode) ? rmdir(path) : unlink(path);
        printf("sd: %s %s %s\n", argv[1], path, rc == 0 ? "ok" : "failed (missing, not empty, or exists)");
        return rc == 0 ? 0 : 1;
    }
    if (argc >= 2 && !strcmp(argv[1], "ls")) {
        /* a folder on the card the way get/mkdir/rm take it: 'music' or '/sdcard/music'
           (opened as given, 'sd ls music' looked outside the card and failed) */
        char where[200];
        const char *dir = LS_SDCARD_MOUNT;
        if (argc >= 3) {
            if (!sd_path(argv[2], where, sizeof(where))) { printf("sd: refusing '%s'\n", argv[2]); return 1; }
            dir = where;
        }
        if (!ls_sdcard_mounted()) { printf("sd: not mounted\n"); return 1; }

        DIR *d = opendir(dir);
        if (!d) { printf("sd: cannot open %s\n", dir); return 1; }

        int n = 0;
        struct dirent *e;
        while ((e = readdir(d)) != NULL) {
            char path[256];
            snprintf(path, sizeof(path), "%s/%s", dir, e->d_name);
            struct stat st;
            if (stat(path, &st) == 0 && S_ISDIR(st.st_mode))
                printf("  %-28s <dir>\n", e->d_name);
            else if (stat(path, &st) == 0)
                printf("  %-28s %lu\n", e->d_name, (unsigned long)st.st_size);
            else
                printf("  %-28s ?\n", e->d_name);
            n++;
        }
        closedir(d);
        printf("sd: %d entries in %s\n", n, dir);
        return 0;
    }

    /* A text file off the card, to read a profile or a log without pulling
       the card. Printed as it is, a line at a time. */
    if (argc >= 3 && !strcmp(argv[1], "cat")) {
        if (!ls_sdcard_mounted()) { printf("sd: not mounted\n"); return 1; }
        /* The same paths 'sd ls' takes: "maps/x" is /sdcard/maps/x. Opened as
           typed, only a full /sdcard/... path was ever found. */
        char where[160];
        if (!sd_path(argv[2], where, sizeof(where))) { printf("sd: refusing '%s'\n", argv[2]); return 1; }
        FILE *f = fopen(where, "r");
        if (!f) { printf("sd: cannot open %s\n", where); return 1; }
        char line[160];
        unsigned lines = 0;
        while (fgets(line, sizeof(line), f)) {
            fputs(line, stdout);
            if (!strchr(line, '\n')) continue;
            if (++lines % 20 == 0) vTaskDelay(pdMS_TO_TICKS(10));
        }
        fclose(f);
        printf("\nsd: %u lines from %s\n", lines, argv[2]);
        return 0;
    }

    if (argc >= 2 && !strcmp(argv[1], "mount")) {
        const esp_err_t e = ls_sdcard_mount();
        if (e == ESP_OK) ls_chandb_board_start();
        printf("sd: %s\n", esp_err_to_name(e));
        return e == ESP_OK ? 0 : 1;
    }

    if (ls_sdcard_nocard()) printf("sd: TEST BOOT WITHOUT THE CARD (sd nocard); reset to use it again\n");
    ls_sdcard_diagnostics();
    return 0;
}

/* The audio chain, and the two links that could be wrong.

   No sound, with every layer reporting success. The console cannot hear the
   speaker any more than I can, so this is the shape the answer has to take:
   report what each link is set to, and make each candidate switchable
   without a rebuild. */
static int audio_cmd(int argc, char **argv)
{
#if !LS_HAS_AUDIO
    (void)argc; (void)argv;
    printf("audio: this board has no codec driver\n");
    return 0;
#else
    if (argc == 1) {
        ls_audio_diag_report();
        LS_PRINTF(fmt_compact_ui_music_decoder_stack_minimum, "  music    decoder stack minimum free=%lu bytes (0: not measured)\n",
               (unsigned long)audio_player_stack_free_bytes());
        return 0;
    }

    if (!strcmp(argv[1], "swap")) {
        const esp_err_t e = ls_audio_diag_swap_pins();
        printf("audio: %s\n", e == ESP_OK ? "re-initialised - try a beep"
                                          : esp_err_to_name(e));
        return 0;
    }
    if (!strcmp(argv[1], "reinit")) {
        const esp_err_t e = ls_audio_diag_reinit();
        printf("audio: %s\n", e == ESP_OK ? "re-initialised" : esp_err_to_name(e));
        return 0;
    }
    /* Wakes the parked audio clocks with nothing to hear, and they park
       again two seconds later: anything heard is the park or unpark itself. */
    if (!strcmp(argv[1], "silence")) {
        static EXT_RAM_BSS_ATTR int16_t zeros[1600];   /* copied into the ring, not DMA'd */
        for (int i = 0; i < 10; i++) audio_write_mono(zeros, 1600);
        printf("audio: 1 s of silence queued\n");
        return 0;
    }
    /* audio grab [ms] [dump]: what the codec is sent, after the equalizer and
       with the silence of any gap, at 16 kHz. The codec volume comes later, so
       this reads the same at any volume. With dump, the samples follow as
       base64 for the host (gate/audio_grab.py). */
    if (!strcmp(argv[1], "grab")) {
        int ms = argc >= 3 ? atoi(argv[2]) : 3000;
        if (ms < 100) ms = 100;
        if (ms > 8000) ms = 8000;
        const uint32_t want = (uint32_t)ms * 16;
        int16_t *buf = (int16_t *)ls_mem_plain(heap_caps_malloc(want * 2, MALLOC_CAP_SPIRAM));
        if (!buf) { printf("audio: grab: no memory\n"); return 0; }
        const uint32_t n = audio_out_grab(buf, want, ms + 3000);
        uint32_t peak = 0, clipped = 0, zero = 0;
        for (uint32_t i = 0; i < n; i++) {
            const int v = buf[i], a = v < 0 ? -v : v;
            if ((uint32_t)a > peak) peak = (uint32_t)a;
            if (a >= 32767) clipped++;
            if (!v) zero++;
        }
        printf("GRAB n=%lu rate=16000 peak=%lu clipped=%lu zero=%lu\n", (unsigned long)n,
               (unsigned long)peak, (unsigned long)clipped, (unsigned long)zero);
        if (argc >= 4 && !strcmp(argv[3], "dump")) {
            static const char b64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
            const uint8_t *p = (const uint8_t *)buf;
            const uint32_t bytes = n * 2;
            char line[80];
            for (uint32_t at = 0; at < bytes; at += 57) {
                int k = 0;
                for (uint32_t j = at; j < at + 57 && j < bytes; j += 3) {
                    const uint32_t left = bytes - j;
                    const uint32_t v = (uint32_t)p[j] << 16 | (left > 1 ? (uint32_t)p[j + 1] << 8 : 0) |
                                       (left > 2 ? p[j + 2] : 0);
                    line[k++] = b64[v >> 18 & 63];
                    line[k++] = b64[v >> 12 & 63];
                    line[k++] = left > 1 ? b64[v >> 6 & 63] : '=';
                    line[k++] = left > 2 ? b64[v & 63] : '=';
                }
                line[k] = 0;
                printf("G %s\n", line);
                /* A 340 KB dump in one go kept CPU 1 from its idle task while
                   TV decoded (task watchdog, a broken dump, the speaker run dry). */
                if ((at / 57) % 24 == 23) { fflush(stdout); vTaskDelay(1); }
            }
            printf("GRAB END\n");
        }
        heap_caps_free(buf);
        return 0;
    }
    if (!strcmp(argv[1], "idlepark")) {
        if (argc >= 3) audio_out_idle_park_set(!strcmp(argv[2], "on"));
        if (!audio_out_idle_park_get()) ls_audio_hw_park(false);
        printf("audio: idle park %s\n", audio_out_idle_park_get() ? "on" : "off");
        return 0;
    }
    if (argc >= 3 && !strcmp(argv[1], "pa")) {
        ls_audio_diag_pa(!strcmp(argv[2], "on"));
        return 0;
    }
    if (!strcmp(argv[1], "tone")) {

        if (!snd_test_start(snd_test_from_name("sweep")))
            fputs(LS_TEXT(msg_compact_ui_audio_the_test_tone, "audio: the test tone is already playing\n"), stdout);
        else
            printf("audio: tone started\n");
        return 0;
    }
    fputs(LS_TEXT(msg_compact_ui_audio_audio_reports_the, "audio: 'audio' reports the chain, then swap | reinit | "
           "pa on|off | tone | silence | idlepark on|off\n"), stdout);
    return 0;
#endif
}

static int tui_cmd(int argc, char **argv)
{
    if (argc >= 2 && !strcmp(argv[1], "off")) {
        if (!s_tui_task) { printf("tui: not running\n"); return 0; }

        ls_tui_radio_want(nullptr);
        s_tui_stop = true;
        return 0;
    }
    /* 'tui doc': the open app's own documentation, what its [?] shows, one
       labelled line each so a remote terminal can show it beside the screen. */
    if (argc >= 2 && !strcmp(argv[1], "doc")) {
        const ls_app_t *app = ls_app_current();
        if (!app) { printf("doc: none\n"); return 0; }
        printf("doc: %s %s\n", app->id, app->name);
        if (app->doc && app->doc->purpose) printf("doc purpose: %s\n", ls_text_str(app->doc->purpose));
        if (app->screen && app->screen->hint && app->screen->hint[0]) printf("doc keys: %s\n", app->screen->hint);
        if (app->doc && app->doc->records != LS_APP_RECORDS_NOTHING && app->doc->record_note)
            printf("doc keeps: %s\n", ls_text_str(app->doc->record_note));
        if (app->doc && app->doc->gps != LS_APP_GPS_UNUSED && app->doc->gps_note)
            printf("doc gps: %s\n", ls_text_str(app->doc->gps_note));
        printf("doc end\n");
        return 0;
    }
    /* Sweep the corner radius against the actual glass.

       The number the grid stands off by was inherited from the LVGL chrome
       and never measured, and measuring it needs an eye on the panel rather
       than a test. A regrid re-runs ls_tui_begin, so this settles it in
       seconds instead of one reflash per trial. */
#if CONFIG_LS_DEV_CONSOLE
    if (argc >= 2 && !strcmp(argv[1], "corner")) {
        if (argc >= 3) {
            ls_tui_set_corner_radius(atoi(argv[2]));
            if (s_tui_task) tui_request_regrid();
        }
        int cols = 0, rows = 0, cw = 0, ch = 0;
        ls_tui_geometry(&cols, &rows, &cw, &ch);
        LS_PRINTF(fmt_compact_ui_tui_corner_radius_px, "tui: corner radius %d px, grid %dx%d cells of %dx%d\n",
               ls_tui_corner_radius(), cols, rows, cw, ch);
        return 0;
    }
#endif
    /* Above the already-running guard on purpose: a theme is a live
       setting, and the common case is changing it while looking at it. */
    if (argc >= 2 && !strcmp(argv[1], "theme")) {

        if (argc >= 3) {
            char want[48] = { 0 };
            for (int i = 2; i < argc; i++) {
                if (want[0])
                    strncat(want, " ", sizeof(want) - strlen(want) - 1);
                strncat(want, argv[i], sizeof(want) - strlen(want) - 1);
            }
            const ls_tui_theme_t *t = ls_tui_theme_by_name(want);
            if (t) {
                ls_tui_set_theme(t);
                printf("tui: theme %s - %s\n", t->name, t->desc);
                return 0;
            }
            printf("tui: no theme matches '%s'\n", want);
        }
        printf("tui: themes are\n");
        for (int i = 0; i < ls_tui_theme_count(); i++) {
            const ls_tui_theme_t *t = ls_tui_theme_at(i);
            if (t) printf("  %-14s %s\n", t->name, t->desc);
        }
        /* Daylight is not in that list, on purpose; say where it is. */
        fputs(LS_TEXT(msg_compact_ui_daylight_is_laid_over, "  daylight is laid over any of these: 'tui daylight on|off'\n"), stdout);
        return 0;
    }

    if (argc >= 2 && !strcmp(argv[1], "daylight")) {
        int rc = 0;
        if (argc >= 3 && !strcmp(argv[2], "on")) {
            ls_tui_set_daylight(true);
            settings_set_daylight(true);
        } else if (argc >= 3 && !strcmp(argv[2], "off")) {
            ls_tui_set_daylight(false);
            settings_set_daylight(false);
        } else if (argc >= 3) {
            printf("tui: daylight takes on or off, not '%s'\n", argv[2]);
            rc = 1;
        }
        const ls_tui_theme_t *chosen = ls_tui_get_theme();
        const ls_tui_theme_t *drawn = ls_tui_active_theme();
        LS_PRINTF(fmt_compact_ui_tui_daylight_drawing_underneath, "tui: daylight %s - drawing %s, %s underneath%s\n",
               ls_tui_daylight() ? "on" : "off",
               drawn ? drawn->name : "?", chosen ? chosen->name : "?",
               s_tui_task ? "" : " - no session running, it shows at the next");
        return rc;
    }
    if (argc >= 2 && !strcmp(argv[1], "lock")) {
        if (argc == 3) {
            if (!strcmp(argv[2], "on")) s_tui_lock_req = 1;
            else if (!strcmp(argv[2], "off")) s_tui_lock_req = 0;
            else { printf("tui lock on|off\n"); return 1; }
        }
        if (!s_tui_task && s_tui_lock_req >= 0) {
            ls_tui_set_locked(s_tui_lock_req != 0);
            s_tui_lock_req = -1;
        }
        for (int i = 0; i < 25 && s_tui_lock_req >= 0; i++) vTaskDelay(pdMS_TO_TICKS(20));
        printf("screen_lock=%s\n", ls_tui_locked() ? "on" : "off");
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "remote")) {
        ls_tui_remote_geometry();
        return 0;
    }
    /* 'tui apps': every app id 'tui open' takes, one per line (sweep scripts). */
    if (argc == 2 && !strcmp(argv[1], "apps")) {
        for (int i = 0; ls_app_at(i); i++)
            if (ls_app_at(i)->id)
                printf("app %s %s\n", ls_app_at(i)->id, ls_app_at(i)->name ? ls_app_at(i)->name : "");
        printf("apps end\n");
        return 0;
    }
    /* 'tui open ID': open an app (built in or from the card) by its id, the
       way its tile does, so a script needs no tile positions. */
    if (argc == 3 && !strcmp(argv[1], "open")) {
        if (!s_tui_task) { printf("tui: not running\n"); return 1; }
        const ls_app_t *app = ls_app_by_id(argv[2]);
        int found = -1;
        for (int i = 0; app && i < ls_app_count(); i++)
            if (ls_app_at(i) == app) { found = i; break; }
        if (found < 0) { printf("tui: no app '%s'\n", argv[2]); return 1; }
        ls_app_request_alias(argv[2]);
        s_tui_open_req = found;
        for (int i = 0; i < 50 && s_tui_open_req >= 0; i++) vTaskDelay(pdMS_TO_TICKS(20));
        printf(s_tui_open_req < 0 ? "tui: opened %s\n" : "tui: %s queued\n", argv[2]);
        return 0;
    }
    if (argc >= 4 && !strcmp(argv[1], "tap")) {
        if (!s_tui_task) { printf("tui: not running\n"); return 0; }
        int cols = 0, rows = 0;
        ls_tui_geometry(&cols, &rows, nullptr, nullptr);
        const int c = atoi(argv[2]), r = atoi(argv[3]);
        if (c < 0 || r < 0 || c >= cols || r >= rows) {
            printf("tui: (%d,%d) is outside the %dx%d grid\n", c, r, cols, rows);
            return 1;
        }
        if (!tui_push_tap(c, r)) { printf("tui: tap queue full\n"); return 1; }
        printf("tui: tapped (%d,%d)\n", c, r);
        return 0;
    }

    if (argc >= 3 && !strcmp(argv[1], "key")) {
        if (!s_tui_task) { printf("tui: not running\n"); return 0; }
        ls_tk_t k = LS_TK_NONE;
        if (argv[2][0] == 'f' && argv[2][1]) {
            int n = atoi(argv[2] + 1);
            if (n >= 1 && n <= 11) k = (ls_tk_t)(LS_TK_F1 + n - 1);
        } else if (!strcmp(argv[2], "esc"))   k = LS_TK_ESC;
        else if (!strcmp(argv[2], "tab"))     k = LS_TK_TAB;
        else if (!strcmp(argv[2], "enter"))   k = LS_TK_ENTER;
        else if (!strcmp(argv[2], "up"))      k = LS_TK_UP;
        else if (!strcmp(argv[2], "down"))    k = LS_TK_DOWN;
        else if (!strcmp(argv[2], "left"))    k = LS_TK_LEFT;
        else if (!strcmp(argv[2], "right"))   k = LS_TK_RIGHT;

        else if (!strcmp(argv[2], "backspace")) k = LS_TK_BACKSPACE;
        /* The five that were only ever on the hardware. Naming them
           here is what lets the GUI keyboard drive them too - and the GUI is
           the only keyboard available while the USB cable is attached. */
        else if (!strcmp(argv[2], "alt"))     k = LS_TK_ALT;
        else if (!strcmp(argv[2], "ctrl"))    k = LS_TK_CTRL;
        else if (!strcmp(argv[2], "fn"))      k = LS_TK_FN;
        else if (!strcmp(argv[2], "meta"))    k = LS_TK_META;
        else if (!strcmp(argv[2], "lilygo"))  k = LS_TK_META;
        else if (!strcmp(argv[2], "mic"))     k = LS_TK_MIC;
        else if (!strcmp(argv[2], "michold")) k = LS_TK_MIC_HOLD;
        else if (!strcmp(argv[2], "space"))   { k = LS_TK_CHAR; }
        /* Anything that is a single printable character is sent as
           one - that is how a screen's own shortcuts are reached. Checked
           last so a named key never loses to a one-letter spelling of it. */
        char ch = 0;
        if (k == LS_TK_CHAR && !strcmp(argv[2], "space")) ch = ' ';
        if (k == LS_TK_NONE && argv[2][0] && !argv[2][1] &&
            argv[2][0] > 0x20 && argv[2][0] < 0x7F) {
            k  = LS_TK_CHAR;
            ch = argv[2][0];
        }
        if (k == LS_TK_NONE) {
            fputs(LS_TEXT(msg_compact_ui_tui_key_is_f1, "tui: key is f1..f11, esc, tab, enter, up, down, left, "
                   "right, or one character for a screen's own shortcut\n"), stdout);
            return 0;
        }
        if (!tui_push_key(k, ch)) { printf("tui: key queue full\n"); return 1; }

        vTaskDelay(pdMS_TO_TICKS(60));
        const char *scr = ls_tui_screen_name(ls_tui_screen_current());
        printf("tui: key %s -> screen %d %s\n", argv[2],
               ls_tui_screen_current(), scr ? scr : "?");
        return 0;
    }
    if (argc >= 3 && !strcmp(argv[1], "idle") && !strcmp(argv[2], "why")) {
        /* What keeps the loop at full rate: the frames that changed the glass
           (rows and text), the exclusions counted, and the run lengths. */
        ls_tui_changes_print();
        printf("tui idle why: %lu frames, %lu changed while not busy, longest identical run %lu (need %d), streak now %lu\n",
               (unsigned long)s_idle.frames, (unsigned long)s_idle.breaks, (unsigned long)s_idle.best,
               LS_IDLE_AFTER, (unsigned long)s_idle.streak);
        printf("tui idle why: held at full rate by");
        bool any = false;
        for (int b = 0; b < IDLE_B_N; b++)
            if (s_idle_busy_n[b]) { printf(" %s %lu;", IDLE_B_NAME[b], (unsigned long)s_idle_busy_n[b]); any = true; }
        printf("%s; keypad %s (polled in the slow tick, not an exclusion); last frame busy mask 0x%lx\n",
               any ? "" : " nothing", ls_keypad_present() ? "attached" : "absent", (unsigned long)s_idle_busy_last);
        return 0;
    }
    if (argc >= 2 && !strcmp(argv[1], "idle")) {
        /* Frames, presents and identical frames since the last look, and how
           many were paced slow (ls_tui_idle.h). Kept in every build. */
        static int64_t t_prev;
        static uint32_t f_prev, c_prev, s_prev, p_prev;
        const int64_t now = esp_timer_get_time();
        const uint32_t pc = ls_tui_present_count();
        const uint32_t df = s_idle.frames - f_prev, dc = s_idle.clean - c_prev, ds = s_idle.slow - s_prev;
        const unsigned ms = t_prev ? (unsigned)((now - t_prev) / 1000) : 0;
        printf("tui idle: %lu frames %lu identical %lu slow in %u ms; %lu presents (%lu/s); "
               "streak %lu, %lu input wakes total; slow tick %d ms after %d identical\n",
               (unsigned long)df, (unsigned long)dc, (unsigned long)ds, ms,
               (unsigned long)(pc - p_prev), ms ? (unsigned long)((uint64_t)(pc - p_prev) * 1000u / ms) : 0ul,
               (unsigned long)s_idle.streak, (unsigned long)s_idle.wakes, LS_IDLE_SLOW_MS, LS_IDLE_AFTER);
        t_prev = now; f_prev = s_idle.frames; c_prev = s_idle.clean; s_prev = s_idle.slow; p_prev = pc;
        return 0;
    }
#if CONFIG_LS_DEV_CONSOLE
    if (argc >= 2 && !strcmp(argv[1], "membench")) {
        /* Raw framebuffer bandwidth, so the blitter's cost can be read
           against what the memory itself allows. Scribbles the glass for a
           moment; the grid is repainted after. */
        ls_panel_fb_t fb;
        if (!ls_panel_fb(&fb) || !fb.pixels) { printf("tui: no framebuffer\n"); return 1; }
        const size_t bytes = (size_t)fb.width * fb.height * sizeof(uint16_t);
        int64_t t = esp_timer_get_time();
        memset(fb.pixels, 0x10, bytes);
        const int64_t set_us = esp_timer_get_time() - t;
        volatile uint32_t sum = 0;
        const uint32_t *w = (const uint32_t *)fb.pixels;
        t = esp_timer_get_time();
        for (size_t i = 0; i < bytes / 4; i += 32) sum += w[i];
        const int64_t rd_us = esp_timer_get_time() - t;
        t = esp_timer_get_time();
        ls_panel_fb_present();
        const int64_t wb_us = esp_timer_get_time() - t;
        LS_PRINTF(fmt_compact_ui_tui_membench_kb_memset, "tui: membench %u KB  memset %lld us (%lld MB/s)  line-read %lld us  writeback %lld us\n",
               (unsigned)(bytes / 1024), (long long)set_us,
               set_us ? (long long)(bytes / set_us) : 0LL, (long long)rd_us, (long long)wb_us);
        (void)sum;
        ls_tui_invalidate();
        return 0;
    }
#endif
    /* 'tui memhog MB' holds that much PSRAM in 256 KB pieces (what other
       apps holding memory looks like to MAP); 'tui memhog 0' gives it back. */
    if (argc >= 3 && !strcmp(argv[1], "memhog")) {
        EXT_RAM_BSS_ATTR static void *held[256];
        static int n;
        const int mb = atoi(argv[2]);
        const int want = mb < 0 ? 0 : mb > 64 ? 256 : mb * 4;
        while (n > want) { heap_caps_free(held[--n]); held[n] = nullptr; }   /* no old addresses for the module search */
        while (n < want && n < 256) {
            void *p = heap_caps_malloc(256 * 1024, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (!p) break;
            held[n++] = p;
        }
        printf("tui: memhog holds %d KB, psram free %u largest %u\n", n * 256,
               (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT),
               (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        return 0;
    }
#if CONFIG_LS_DEV_CONSOLE
    if (argc >= 2 && !strcmp(argv[1], "stalltest")) {
        LS_PRINTF(fmt_compact_ui_tui_stalltest_the_ui, "tui stalltest: the UI stops drawing; the stall check reports at %d s and ends the run at %d s\n",
               TUI_STALL_WARN_S, TUI_STALL_ABORT_S);
        __atomic_store_n(&s_tui_stall_test, true, __ATOMIC_RELEASE);
        return 0;
    }
#endif
#if CONFIG_LS_DEV_CONSOLE
    if (argc >= 2 && !strcmp(argv[1], "touch")) {
        ls_tui_touch_event_t e[16];
        const int n = ls_tui_touch_history(e, 16);
        LS_PRINTF(fmt_compact_ui_tui_touch_last_oldest, "tui touch: last %d, oldest first; a tap must come up within 32 px of where it went down\n", n);
        for (int i = 0; i < n; i++) {
            const int dx = e[i].x1 - e[i].x0, dy = e[i].y1 - e[i].y0;
            LS_PRINTF(fmt_compact_ui_down_up_moved_cell, "  down %4d,%4d  up %4d,%4d  moved %+4d,%+4d  cell %3d,%3d  %s\n",
                   e[i].x0, e[i].y0, e[i].x1, e[i].y1, dx, dy, e[i].col, e[i].row,
                   e[i].tap ? "TAP" : e[i].col < 0 ? "off grid" : "refused: moved");
        }
        return 0;
    }
#endif
#if CONFIG_LS_DEV_CONSOLE
    if (argc >= 2 && !strcmp(argv[1], "trans")) {
        ls_tui_transition_t t[8];
        const int n = ls_tui_transitions(t);
        fputs(LS_TEXT(msg_compact_ui_tui_trans_request_presented, "tui trans: request -> presented frame (first includes splash); worst includes draw+present\n"), stdout);
        for (int i = 0; i < n; i++) {
            const char *from = ls_tui_screen_name(t[i].from), *to = ls_tui_screen_name(t[i].to);
            LS_PRINTF(fmt_compact_ui_first_ms_last_ms, "%s -> %s first=%.3f ms last=%.3f ms frames=%u worst=%u us cells=%u writeback=%u us total_writeback=%u us draw=%u us raster_diff=%u us %s\n",
                   from ? from : "-", to ? to : "-",
                   t[i].first_us / 1000.0, t[i].last_us / 1000.0,
                   (unsigned)t[i].frames, (unsigned)t[i].worst_us,
                   (unsigned)t[i].worst_cells, (unsigned)t[i].worst_writeback_us,
                   (unsigned)t[i].writeback_us, (unsigned)t[i].worst_draw_us,
                   (unsigned)t[i].worst_raster_us, t[i].complete ? "done" : "pending/superseded");
        }
        return 0;
    }
#endif
#if CONFIG_LS_DEV_CONSOLE
    if (argc >= 2 && !strcmp(argv[1], "cost")) {

        uint32_t us = 0;
        int cells = 0;
        int cols = 0, rows = 0;
        ls_tui_last_cost(&us, &cells);
        ls_tui_geometry(&cols, &rows, nullptr, nullptr);
        const char *scr = ls_tui_screen_name(ls_tui_screen_current());
        printf("tui: %s  %d cells of %d  %lu us\n", scr ? scr : "?",
               cells, cols * rows, (unsigned long)us);
        {
            uint32_t inv = 0; void *by = nullptr;
            ls_tui_invalidate_stats(&inv, &by);
            printf("tui: invalidated %lu times since last look, last by %p\n", (unsigned long)inv, by);
        }
        {
            uint32_t pus = 0, psync = 0, pramps = 0; int pcells = 0;
            ls_tui_peak_cost(&pus, &pcells, &psync, &pramps);
            LS_PRINTF(fmt_compact_ui_tui_peak_frame_cells, "tui: peak frame %d cells %lu us (writeback %lu us, %lu ramp builds)\n",
                   pcells, (unsigned long)pus, (unsigned long)psync, (unsigned long)pramps);
        }
        /* And how often the loop actually comes round, which is what
           "slow" means to somebody watching it. */
        printf("tui: a frame every %lu.%lu ms\n",
               (unsigned long)(s_loop_avg_us / 1000u),
               (unsigned long)((s_loop_avg_us % 1000u) / 100u));
        /* And where that time goes. */
        LS_PRINTF(fmt_compact_ui_tui_frame_split_input, "tui: frame split  input %lu us (imu %lu)  draw %lu  present %lu  "
               "sleep %lu\n",
               (unsigned long)s_ph_input_us, (unsigned long)s_ph_imu_us,
               (unsigned long)s_ph_draw_us, (unsigned long)s_ph_present_us,
               (unsigned long)s_ph_sleep_us);
        printf("tui: of present, remote capture %lu us\n", (unsigned long)s_ph_capture_us);
        LS_PRINTF(fmt_compact_ui_tui_frames_on_core, "tui: frames on core 0 %lu, core 1 %lu since the last look\n",
               (unsigned long)s_ph_core_frames[0],
               (unsigned long)s_ph_core_frames[1]);
        s_ph_core_frames[0] = s_ph_core_frames[1] = 0;
#if defined(CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS) && \
    CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS && \
    defined(CONFIG_FREERTOS_RUN_TIME_STATS_USING_ESP_TIMER)
        tui_print_runtime_share();
#else
        fputs(LS_TEXT(msg_compact_ui_tui_task_runtime_stats, "tui: task runtime stats unavailable in this build\n"), stdout);
#endif
        if (ls_lora_scanning()) {
            ls_lora_scan_prof_t p;
            ls_lora_scan_profile(&p);
            LS_PRINTF(fmt_compact_ui_tui_lora_sweep_a, "tui: lora sweep, a bin  standby %lu  tune %lu  rx %lu  "
                   "settle %lu  rssi %lu us\n",
                   (unsigned long)p.standby_us, (unsigned long)p.tune_us,
                   (unsigned long)p.rx_us, (unsigned long)p.settle_us,
                   (unsigned long)p.rssi_us);
        }
        if (ls_wf_owner() != LS_WF_OWNER_NONE) {
            ls_wf_stats_t w;
            ls_wf_stats(&w);
            LS_PRINTF(fmt_compact_ui_tui_waterfall_a_row, "tui: waterfall %s  %dx%d  a row every %lu ms  draw %lu us  "
                   "%lu dropped\n", ls_wf_source_name(), (int)w.bins,
                   (int)w.rows, (unsigned long)w.row_ms,
                   (unsigned long)w.draw_us, (unsigned long)w.dropped);
            /* And what that row LOOKED like, because "the waterfall looks
               wrong" needs a number or it stays an argument. at_floor is
               the black-spot count: bins the renderer drew as nothing. */
            LS_PRINTF(fmt_compact_ui_tui_waterfall_levels_16, "tui: waterfall levels %u/16 used, %u..%u, "
                   "%u of %u bins at floor, %u saturated  (window %u-%u)\n",
                   (unsigned)w.levels_used, (unsigned)w.level_lo,
                   (unsigned)w.level_hi, (unsigned)w.at_floor,
                   (unsigned)w.row_bins,
                   (unsigned)w.at_ceiling, (unsigned)w.scale_lo,
                   (unsigned)w.scale_hi);
            printf("tui: waterfall hist");
            for (int i = 0; i < 16; i++)
                printf(" %u", (unsigned)w.level_hist[i]);
            printf("\n");
            /* The picture as somebody watching it gets it: how often it
               moved, how far, and what moving it cost, per second since the
               last look. */
            static int64_t prev_us;
            static ls_wf_stats_t prev_w;
            static uint64_t prev_copy, prev_flush, prev_pres;
            static uint32_t prev_shifts, prev_tx_b, prev_tx_l, prev_cap;
            uint64_t copy = 0, flush = 0, pres = 0;
            uint32_t shifts = 0, tx_b = 0, tx_l = 0, cap = 0;
            ls_tui_traffic_totals(&copy, &flush, &shifts, &pres);
            if (ls_rterm_picture_tx) ls_rterm_picture_tx(&tx_b, &tx_l, &cap);
            const int64_t now_us = esp_timer_get_time();
            if (prev_us && now_us > prev_us) {
                const double s = (now_us - prev_us) / 1e6;
                printf("tui: wfrate %.1f s  updates %.1f/s  px lines %.1f/s  shifts %.1f/s  "
                       "copy %.0f KB/s  flush %.0f KB/s  present %.1f%%  desk captures %.1f/s  "
                       "desk lines %.1f/s  desk %.1f KB/s\n", s,
                       (w.pix_updates - prev_w.pix_updates) / s,
                       (w.pix_lines - prev_w.pix_lines) / s,
                       (shifts - prev_shifts) / s,
                       (double)(copy - prev_copy) / 1024.0 / s,
                       (double)(flush - prev_flush) / 1024.0 / s,
                       (double)(pres - prev_pres) / 1e4 / s,
                       (cap - prev_cap) / s, (tx_l - prev_tx_l) / s,
                       (tx_b - prev_tx_b) / 1024.0 / s);
            }
            prev_us = now_us; prev_w = w; prev_copy = copy; prev_flush = flush;
            prev_pres = pres; prev_shifts = shifts; prev_tx_b = tx_b; prev_tx_l = tx_l; prev_cap = cap;
        }
        return 0;
    }
#endif
    if (argc >= 2 && !strcmp(argv[1], "splash")) {
        if (!s_tui_task) { printf("tui: not running\n"); return 1; }
        const int frame = argc >= 3 ? atoi(argv[2]) : SPLASH_FRAMES;
        s_splash_replay = frame < 0 ? 0 : frame;
        tui_request_regrid();
        printf("tui: splash to frame %d of %d\n", s_splash_replay, SPLASH_FRAMES);
        return 0;
    }
    if (argc >= 2 && !strcmp(argv[1], "shot")) {

        if (!s_tui_task) { ls_tui_dump(); return 0; }

        __atomic_store_n(&s_tui_shot_req, SHOT_WANTED, __ATOMIC_RELEASE);
        for (int i = 0; i < 100 && __atomic_load_n(&s_tui_shot_req, __ATOMIC_ACQUIRE) != SHOT_READY; i++)
            vTaskDelay(pdMS_TO_TICKS(20));
        if (__atomic_exchange_n(&s_tui_shot_req, SHOT_IDLE, __ATOMIC_ACQ_REL) != SHOT_READY) {
            fputs(LS_TEXT(msg_compact_ui_tui_the_screen_task, "tui: the screen task did not answer - is it wedged?\n"), stdout);
            return 1;
        }
        if (!s_tui_shot) { printf("tui: could not copy grid\n"); return 1; }
        ls_tui_shot_print(s_tui_shot);
        free(s_tui_shot);
        return 0;
    }
    /* The glass, as a PNG. See ls_tui_png.h. Framed by a begin and an
       end line, every data line starts with '~' so a log line from another
       task landing in the middle cannot be mistaken for part of the image,
       and the end line carries the size and CRC-32 for the receiver. */
    if (argc >= 2 && !strcmp(argv[1], "rec")) return tui_rec_cmd(argc, argv);
    if (argc >= 2 && !strcmp(argv[1], "cast")) return ls_cast_cmd(argc, argv);
    if (argc >= 2 && !strcmp(argv[1], "png")) {
        if (!s_tui_task) { fputs(LS_TEXT(msg_compact_ui_tui_not_running_nothing_2, "tui: not running - nothing on the glass\n"), stdout); return 1; }
        ls_panel_fb_t fb;
        if (!ls_panel_fb(&fb)) { printf("tui: no framebuffer\n"); return 1; }
        const size_t bytes = (size_t)fb.width * fb.height * sizeof(uint16_t);
        /* MAP can leave less than a frame free. Ask only closed modules
           for the snapshot and the deflater's workspace, preserving radio history. */
        if (heap_caps_get_free_size(MALLOC_CAP_SPIRAM) < bytes + (512u << 10) ||
            heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) < bytes)
            (void)ls_mod_give_back(LS_PSRAM_OPEN, 1500);
        uint16_t *snap = (uint16_t *)ls_mem_plain(heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM));
        if (!snap) { printf("tui: no PSRAM for a %u byte snapshot\n", (unsigned)bytes); return 1; }
        s_tui_png_wh = (uint32_t)fb.width << 16 | (uint32_t)fb.height;
        s_tui_png_buf = snap;
        s_tui_png_req = true;
        for (int i = 0; i < 100 && s_tui_png_req; i++) vTaskDelay(pdMS_TO_TICKS(20));
        if (s_tui_png_req) {
            /* The task may yet be copying into it, so it is not freed. */
            s_tui_png_req = false;
            fputs(LS_TEXT(msg_compact_ui_tui_the_screen_task_2, "tui: the screen task did not answer - is it wedged?\n"), stdout);
            return 1;
        }
        s_tui_png_buf = nullptr;
        if (s_tui_png_wh != ((uint32_t)fb.width << 16 | (uint32_t)fb.height)) {
            heap_caps_free(snap);
            fputs(LS_TEXT(msg_compact_ui_tui_the_screen_changed, "tui: the screen changed size while it was being copied - run 'tui png' again\n"), stdout);
            return 1;
        }
        /* A terminal-only screen is drawn unturned whichever way up it is. */
        const char *panel = ls_panel_ws_name();
        const bool wide = (PICTURE_ROTATION & 1) != 0 && !(panel && !strcmp(panel, "term"));
        const char *name = argc >= 3 ? argv[2] : "shot";

        /* The job lives on the heap, not this stack: if the wait below ever
           gives up, the encoder must not be left writing into a dead frame. */
        const size_t stack_bytes = 16 * 1024;
        TuiPngJob *job = (TuiPngJob *)heap_caps_calloc(1, sizeof(TuiPngJob),
                                                       MALLOC_CAP_SPIRAM);
        StackType_t *stack = (StackType_t *)heap_caps_malloc(
            stack_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        StaticTask_t *tcb = (StaticTask_t *)heap_caps_malloc(
            sizeof(StaticTask_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        if (!job || !stack || !tcb) {
            heap_caps_free(job); heap_caps_free(stack); heap_caps_free(tcb);
            heap_caps_free(snap);
            printf("tui: no memory for the encoder\n");
            return 1;
        }
        job->snap = snap; job->w = fb.width; job->h = fb.height;
        job->wide = wide; job->waiter = xTaskGetCurrentTaskHandle();

        snprintf(job->name,sizeof(job->name),"%s",name);
        (void)ulTaskNotifyTake(pdTRUE, 0);
        TaskHandle_t enc = xTaskCreateStaticPinnedToCore(
            tui_png_task, "tui_png", stack_bytes / sizeof(StackType_t), job, 3,
            stack, tcb, tskNO_AFFINITY);
        if (!enc) {
            heap_caps_free(job); heap_caps_free(stack); heap_caps_free(tcb);
            heap_caps_free(snap);
            printf("tui: could not start the encoder\n");
            return 1;
        }
        if (!ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(180000))) {
            /* Still running on them, so none of its memory is freed. */
            LS_PRINTF(fmt_compact_ui_tui_png_end_0, "tui: png end %s 0 bytes crc 00000000 - the encoder did not finish\n", name);
            return 1;
        }
        const size_t n = job->n;
        if (ls_static_task_reap(&enc, 2000)) {      /* not stopped: it still stands on them, they stay */
            heap_caps_free(stack); heap_caps_free(tcb); heap_caps_free(job);
        }
        heap_caps_free(snap);
        return n ? 0 : 1;
    }
    if (argc >= 2 && !strcmp(argv[1], "rotate")) {
        tui_manual_rotation_taken();
        tui_rotate_to((s_rotation + 1) % 4);
        return 0;
    }
    if (argc >= 2) {
        char *end;
        long deg = strtol(argv[1], &end, 10);
        if (*argv[1] && !*end && deg >= 0 && deg <= 270 && deg % 90 == 0) {
            tui_manual_rotation_taken();
            tui_rotate_to((int)(deg / 90));
            return 0;
        }
    }
    if (s_tui_task) { printf("tui: already running\n"); return 0; }
    if (argc >= 2 && !strcmp(argv[1], "flip")) {
        fputs(LS_TEXT(msg_compact_ui_tui_flip_is_not, "tui: flip is not available - the blitter writes the clockwise "
               "transform only, and inverting just the touch mapping made "
               "taps land mirrored. Use 'tui rotate' to turn the screen.\n"), stdout);
        return 0;
    }
    if (!tui_start_session()) { printf("tui: could not create task\n"); return 1; }
    return 0;
}
/* Bring the SPI bus up and say what happened. Until a radio driver
   exists this is the only way to know the bus works, and proving the wires
   before writing a driver against them is the cheaper order. */

static int call_cmd(int argc, char **argv)
{
    if (argc < 2) {
        printf("actions (%d):\n", ls_action_count());
        for (int i = 0; i < ls_action_count(); i++)
            printf("  %-16s (%-4s) %-12s %s\n",
                   ls_action_name(i),
                   ls_action_sig(i)[0] ? ls_action_sig(i) : "-",
                   ls_cap_str(ls_action_needs(i)),
                   ls_action_help(i) ? ls_action_help(i) : "");
        return 0;
    }
    int idx = -1;
    for (int i = 0; i < ls_action_count(); i++)
        if (!strcmp(ls_action_name(i), argv[1])) { idx = i; break; }
    if (idx < 0) { printf("call: %s\n", ls_act_status_str(LS_ACT_UNKNOWN)); return 1; }

    ls_args_t args = {};
    const char *sig = ls_action_sig(idx);
    int want = (int)strlen(sig);
    if (argc - 2 != want) {
        printf("call: %s takes %d argument%s (%s)\n",
               argv[1], want, want == 1 ? "" : "s", want ? sig : "none");
        return 1;
    }
    for (int i = 0; i < want; i++) {
        if (!ls_action_parse_arg(idx, i, argv[2 + i], &args.v[i])) {
            printf("call: argument %d is not a '%c'\n", i + 1, sig[i]);
            return 1;
        }
    }
    args.n = want;

    ls_val_t out;
    ls_act_status_t st = ls_action_call(argv[1], &args, &out,
        (ls_cap_t)(LS_CAP_READ|LS_CAP_TUNE|LS_CAP_UI|LS_CAP_STORE|LS_CAP_POWER|LS_CAP_TX));
    if (st != LS_ACT_OK) { printf("call: %s\n", ls_act_status_str(st)); return 1; }

    switch (out.kind) {
        case LS_VAL_INT:   printf("%s = %ld\n",  argv[1], out.i); break;
        case LS_VAL_FLOAT: printf("%s = %.4f\n", argv[1], out.f); break;
        case LS_VAL_BOOL:  printf("%s = %s\n",   argv[1], out.i ? "true" : "false"); break;
        case LS_VAL_TEXT:  printf("%s = %s\n",   argv[1], out.s ? out.s : "-"); break;
        default:           printf("%s ok\n",     argv[1]); break;
    }
    return 0;
}
static int spi_cmd(int argc, char **argv)
{
    if (argc >= 2 && !strcmp(argv[1], "up")) {
        esp_err_t err = ls_spi_bus(LS_SPI_RADIO);
        printf("spi: bus up: %s\n", esp_err_to_name(err));
    }
    ls_spi_diagnostics();
    return 0;
}
/* The console face of the packet path. `lora` on its own still just
   reports what answered - that is the liveness check and it stays. The rest
   is deliberately explicit about which half of the radio it touched: a
   receiver that is configured but not listening looks identical to one that
   is listening and hearing nothing, and telling those apart from the far end
   of a serial cable is most of the work. */
/* LoRa Labs from the console: what it hears, and a POCSAG session on the
   LoRa chip, so the chip and an SDR can be compared on one pager at once. */
static int labs_cmd(int argc, char **argv)
{
    if (argc >= 2 && !strcmp(argv[1], "off")) {
        ls_field_direct(false);
        printf("labs: radio handed back\n");
        return 0;
    }
    if (argc >= 3 && !strcmp(argv[1], "pocsag")) {
        const double mhz = atof(argv[2]);
        const int baud = argc >= 4 ? atoi(argv[3]) : 1200;
        const bool invert = argc >= 5 && !strcmp(argv[4], "1");
        if (mhz < 150.0 || mhz > 959.0 || (baud != 1200 && baud != 2400)) {
            fputs(LS_TEXT(msg_compact_ui_labs_pocsag_mhz_1200, "labs pocsag MHz [1200|2400] [invert 0|1], 150-959 MHz\n"), stdout);
            return 1;
        }
        if (!ls_field_start()) { printf("labs: field worker would not start\n"); return 1; }
        ls_field_mode(LS_LAB_POCSAG);
        ls_field_state_t *st = (ls_field_state_t *)ls_mem_plain(heap_caps_malloc(sizeof(*st), MALLOC_CAP_SPIRAM));
        if (!st) { printf("labs: no memory\n"); return 1; }
        ls_field_snapshot(st);
        ls_lora_cfg_t cfg = st->config;
        cfg.freq_hz = (uint32_t)(mhz * 1e6 + 0.5);
        cfg.invert_iq = invert;
        cfg.cal_min_mhz = (uint16_t)(cfg.freq_hz / 4000000u * 4u);
        cfg.cal_max_mhz = cfg.cal_min_mhz + 4;
        ls_fsk_cfg_t fsk = st->fsk;
        fsk.bitrate = (uint32_t)baud;
        heap_caps_free(st);
        const bool ok = ls_field_configure(&cfg) && ls_field_configure_fsk(&fsk) &&
                        ls_field_direct(true);
        printf("labs: POCSAG %.4f MHz %d baud %s: %s\n", mhz, baud,
               invert ? "inverted" : "normal", ok ? "listening" : "refused");
        return ok ? 0 : 1;
    }
    ls_field_state_t *st = (ls_field_state_t *)ls_mem_plain(heap_caps_malloc(sizeof(*st), MALLOC_CAP_SPIRAM));
    if (!st) { printf("labs: no memory\n"); return 1; }
    ls_field_snapshot(st);
    LS_PRINTF(fmt_compact_ui_labs_mode_mhz_rx, "labs: %s mode %d %.4f MHz %s rx=%lu bad=%lu pages=%lu\n",
           st->direct ? "DIRECT" : "idle", (int)st->mode, st->config.freq_hz / 1e6,
           st->config.invert_iq ? "inverted" : "normal", (unsigned long)st->rx,
           (unsigned long)st->bad, (unsigned long)st->pages);
    for (int i = 0; i < st->page_log_count; i++)
        printf("  %lu  fn%u  %u bd  \"%s\"\n", (unsigned long)st->page_log[i].address,
               (unsigned)st->page_log[i].function, (unsigned)st->page_log[i].baud,
               st->page_log[i].text);
    if (st->status[0]) printf("labs: %s\n", st->status);
    heap_caps_free(st);
    return 0;
}

#if LS_HAS_LORA_LR20XX_PROBE
/* `lora lrwide [on|off|<offset kHz>|status]`: the LR I/Q session's wide mode
   (576k IQ8, LO below the channel, down-converted to 125k). A setting only;
   a running FM/waterfall stream moves to it by restarting itself. */
static int lrwide_cmd(int argc, char **argv)
{
    lr_wf_wide_status w;
    lr_wf_wide_get(&w);
    /* `lora lrwide chip on|off`: wide runs take 1 MS/s and the LR2021 down-converts itself. */
    if (argc == 4 && !strcmp(argv[2], "chip") && (!strcmp(argv[3], "on") || !strcmp(argv[3], "off"))) {
        lr_wf_set_wide_chip(!strcmp(argv[3], "on"));
        lr_wf_wide_get(&w);
    } else if (argc == 3 && strcmp(argv[2], "status")) {
        bool on = w.on;
        int32_t offset = w.offset_hz;
        char *end = nullptr;
        if (!strcmp(argv[2], "on")) on = true;
        else if (!strcmp(argv[2], "off")) on = false;
        else {
            const long khz = strtol(argv[2], &end, 10);
            if (!*argv[2] || *end) {
                puts(LS_TEXT(msg_compact_ui_usage_lora_lrwide_on, "usage: lora lrwide [on|off|<offset kHz>|status]")); return 1;
            }
            on = true; offset = (int32_t)(khz * 1000);
        }
        if (lr_wf_set_wide(on, offset) != ESP_OK) {
            printf("lrwide: offset %+ld kHz outside +-%d..%d\n", (long)offset / 1000,
                   LR_WF_WIDE_OFFSET_MIN_HZ / 1000, LR_WF_WIDE_OFFSET_MAX_HZ / 1000);
            return 1;
        }
        lr_wf_wide_get(&w);
    } else if (argc > 3) {
        puts(LS_TEXT(msg_compact_ui_usage_lora_lrwide_on_2, "usage: lora lrwide [on|off|<offset kHz>|status]")); return 1;
    }
    LS_PRINTF(fmt_compact_ui_lrwide_setting_offset_khz, "lrwide: setting=%s offset=%+ld kHz (LO = channel - offset) | stream: %s",
           w.on ? "on" : "off", (long)w.offset_hz / 1000,
           !w.active ? "none" : w.chip ? "wide source1 1M, down-converted on the LR2021" :
           w.rate_hz == 250000u ? "broadcast source0 250k iq8" :
           w.wide ? "wide source0 576k iq8" : "narrow source2 125k iq16");
    if (w.active)
        printf(" channel=%lu LO=%lu", (unsigned long)w.channel_hz, (unsigned long)w.lo_hz);
    printf("\nlrwide: chip down-conversion %s%s (default on; lora lrwide chip on|off)",
           w.chip_on ? "on" : "off", w.chip_on && w.chip_failed ? ", refused by the radio this boot" : "");
    LS_PRINTF(fmt_compact_ui_lrwide_ddc_cycles_pair, "\nlrwide: ddc=%lu.%02lu cycles/pair expand=%lu.%02lu cycles/pair (last ~1 s) "
           "queue_hw=%lu/%lu drops=%lu fifo_ovf=%lu fifo_full=%lu\n",
           (unsigned long)(w.ddc_mcycles / 1000), (unsigned long)(w.ddc_mcycles % 1000 / 10),
           (unsigned long)(w.expand_mcycles / 1000), (unsigned long)(w.expand_mcycles % 1000 / 10),
           (unsigned long)w.queue_high_water, (unsigned long)w.queue_slots,
           (unsigned long)w.queue_drops, (unsigned long)w.fifo_overflows, (unsigned long)w.fifo_full);
    LS_PRINTF(fmt_compact_ui_lrwide_runs_switches_in, "lrwide: runs=%lu switches=%lu in=%lu out=%lu ddc_dropped=%lu (counters since the last change)\n",
           (unsigned long)w.runs, (unsigned long)w.switches, (unsigned long)w.in_pairs,
           (unsigned long)w.out_pairs, (unsigned long)w.ddc_dropped);
    lr_span_stats_t sp;
    lr_span_stats(&sp);
    printf("lrwide: retunes=%lu last=%lu us worst=%lu us | span view %s lines=%lu windows=%lu "
           "last LO=%lu channel=%lu (saved WIDE I/Q: %s)\n",
           (unsigned long)w.retunes, (unsigned long)w.retune_us, (unsigned long)w.retune_max_us,
           sp.on ? "on" : "off", (unsigned long)sp.lines, (unsigned long)sp.windows,
           (unsigned long)sp.last.lo_hz, (unsigned long)sp.last.channel_hz,
           settings_get_lr_wide() ? "on" : "off");
    if (w.bad_at_us)
        LS_PRINTF(fmt_compact_ui_lrwide_last_loss_at, "lrwide: last loss at %lu us into the run: drain_gap=%lu us wake_late=%lu us "
               "drain=%lu us peak_fifo=%lu\n",
               (unsigned long)w.bad_at_us, (unsigned long)w.bad_drain_gap_us,
               (unsigned long)w.bad_wake_late_us, (unsigned long)w.bad_drain_us,
               (unsigned long)w.bad_peak_fifo);
    if (w.bad_at_us)
        LS_PRINTF(fmt_compact_ui_lrwide_worst_steps_in, "lrwide: worst steps in that run: level=%lu us read=%lu us (busy %lu us) publish=%lu us agc=%lu us\n",
               (unsigned long)w.bad_level_us, (unsigned long)w.bad_read_us, (unsigned long)w.bad_busy_us,
               (unsigned long)w.bad_publish_us, (unsigned long)w.bad_agc_us);
    return 0;
}
#endif

/* `lora lrddc bench [in_hz] [offset_hz]`: times lr_ddc_process the way the
   wide session runs it (state in PSRAM, 512-pair int16 blocks at IQ8 scale)
   over one second of synthetic input and prints cycles per input pair. DSP
   only, no radio; blocks this console for the run (well under a second).
   "best" is the quickest block, free of preemption by other tasks. */
static int lrddc_cmd(int argc, char **argv)
{
    if (argc < 3 || argc > 5 || strcmp(argv[2], "bench")) {
        LS_PRINTF(fmt_compact_ui_usage_lora_lrddc_bench, "usage: lora lrddc bench [in_hz] [offset_hz]   (default 576000 %d)\n",
               LR_WF_WIDE_DEFAULT_HZ);
        return 1;
    }
    const uint32_t in_hz = argc > 3 ? (uint32_t)strtoul(argv[3], nullptr, 10) : 576000u;
    const int32_t offset = argc > 4 ? (int32_t)strtol(argv[4], nullptr, 10) : LR_WF_WIDE_DEFAULT_HZ;
    enum { BLOCK = 512, BLOCKS = 16, OUT_CAP = 260 };
    const uint32_t caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    lr_ddc_t *d = (lr_ddc_t *)ls_mem_plain(heap_caps_malloc(sizeof(lr_ddc_t), caps));
    int16_t *src = (int16_t *)ls_mem_plain(heap_caps_malloc(BLOCKS * BLOCK * 4, caps));
    int16_t *in = (int16_t *)ls_mem_plain(heap_caps_malloc(BLOCK * 4, caps));
    int16_t *out = (int16_t *)ls_mem_plain(heap_caps_malloc(OUT_CAP * 4, caps));
    int rc = 0;
    if (!d || !src || !in || !out) {
        puts("lrddc: out of PSRAM");
        rc = 1;
    } else if (!lr_ddc_init(d, in_hz, offset, LR_DDC_OUT_HZ)) {
        LS_PRINTF(fmt_compact_ui_lrddc_hz_offset_refused, "lrddc: %lu Hz offset %+ld refused (in 250k..2M, |offset| <= in/2 - 62.5k)\n",
               (unsigned long)in_hz, (long)offset);
        rc = 1;
    } else {
        /* The channel tone 3 kHz up, a strong neighbour 180 kHz below, noise:
           IQ8 values times 256, as lr20xx_iq_expand8 delivers them. */
        uint32_t lcg = 12345;
        const float w1 = 2 * (float)M_PI * (float)(offset + 3000) / (float)in_hz;
        const float w2 = 2 * (float)M_PI * (float)(offset - 180000) / (float)in_hz;
        for (int k = 0; k < BLOCKS * BLOCK; ++k) {
            float re = 40 * cosf(w1 * k) + 30 * cosf(w2 * k);
            float im = 40 * sinf(w1 * k) + 30 * sinf(w2 * k);
            lcg = lcg * 1664525u + 1013904223u; re += (int)(lcg >> 28) - 8;
            lcg = lcg * 1664525u + 1013904223u; im += (int)(lcg >> 28) - 8;
            src[2 * k] = (int16_t)(lrintf(re) * 256);
            src[2 * k + 1] = (int16_t)(lrintf(im) * 256);
        }
        for (int b = 0; b < BLOCKS; ++b) { /* warm the caches and the filter */
            memcpy(in, src + 2 * BLOCK * b, BLOCK * 4);
            lr_ddc_process(d, in, BLOCK, out, OUT_CAP);
        }
        uint64_t cycles = 0;
        uint32_t best = UINT32_MAX, pairs = 0, outs = 0;
        for (unsigned b = 0; pairs < in_hz; ++b) {
            memcpy(in, src + 2 * BLOCK * (b % BLOCKS), BLOCK * 4);
            const uint32_t c0 = esp_cpu_get_cycle_count();
            const size_t n = lr_ddc_process(d, in, BLOCK, out, OUT_CAP);
            const uint32_t dt = esp_cpu_get_cycle_count() - c0;
            cycles += dt;
            if (dt < best) best = dt;
            pairs += BLOCK; outs += (uint32_t)n;
        }
        const uint32_t mean_m = (uint32_t)(cycles * 1000 / pairs);
        const uint32_t best_m = (uint32_t)((uint64_t)best * 1000 / BLOCK);
        const uint32_t mhz = esp_rom_get_cpu_ticks_per_us();
        const uint64_t load_x10 = (uint64_t)mean_m * in_hz / 1000 / 100000; /* Mcycles/s x10 */
        LS_PRINTF(fmt_compact_ui_lrddc_in_offset_mix, "lrddc: in=%lu offset=%+ld | mix %s, CIC5 /%lu, %u taps x %u %s rows\n",
               (unsigned long)in_hz, (long)offset,
               d->quarter > 0 ? "+in/4 (sign and swap)" : d->quarter < 0 ? "-in/4 (sign and swap)"
               : d->dc_on ? "oscillator + DC block" : "oscillator",
               (unsigned long)d->decim, (unsigned)d->nt, (unsigned)d->rows,
               d->exact ? "exact" : "blended");
        LS_PRINTF(fmt_compact_ui_lrddc_cycles_pair_mean, "lrddc: %lu.%02lu cycles/pair mean, %lu.%02lu best block; %lu pairs in, %lu out, "
               "dropped %lu; %lu.%lu Mcycles/s = %lu%% of a %lu MHz core\n",
               (unsigned long)(mean_m / 1000), (unsigned long)(mean_m % 1000 / 10),
               (unsigned long)(best_m / 1000), (unsigned long)(best_m % 1000 / 10),
               (unsigned long)pairs, (unsigned long)outs, (unsigned long)d->dropped,
               (unsigned long)(load_x10 / 10), (unsigned long)(load_x10 % 10),
               (unsigned long)(mhz ? load_x10 * 10 / mhz : 0), (unsigned long)mhz);
    }
    heap_caps_free(d); heap_caps_free(src); heap_caps_free(in); heap_caps_free(out);
    return rc;
}

#if LS_HAS_LORA_LR20XX_PROBE
static void lora_port_print_module(void)
{
    printf("lora port: module clk=%s fcorr=%+.3f ppm (an LR20xx's; set with clk=xtal|tcxo fcorr=PPM)\n",
           settings_get_lr_tcxo() ? "tcxo" : "xtal", settings_get_lr_fcorr_ppb() / 1000.0);
}
#endif

/* 'lora port' with the module's reference clock and frequency correction on
   the same line as its pins, so a header module is described in one place:
     lora port header con1 rfsw= clk=xtal fcorr=-37.5
   clk and fcorr are the settings 'lora lrclk' and 'lora lrfcorr' keep (an
   LR20xx's), not part of the saved port words; the rest goes on to
   ls_lora_port_command untouched. */
static int lora_port_cmd(int argc, char **argv)
{
#if LS_HAS_LORA_LR20XX_PROBE
    char *rest[24];
    int n = 0, clk = -1;
    bool have_fcorr = false;
    int32_t fcorr_ppb = 0;
    for (int i = 0; i < argc; i++) {
        if (i >= 2 && !strncmp(argv[i], "clk=", 4)) {
            if (!strcmp(argv[i] + 4, "xtal")) clk = 0;
            else if (!strcmp(argv[i] + 4, "tcxo")) clk = 1;
            else { puts("lora port: clk=xtal or clk=tcxo"); return 1; }
            continue;
        }
        if (i >= 2 && !strncmp(argv[i], "fcorr=", 6)) {
            char *end = NULL;
            const double ppb = strtod(argv[i] + 6, &end) * 1000.0;
            if (end == argv[i] + 6 || *end || !(ppb <= LS_LR_FCORR_MAX_PPB && ppb >= -LS_LR_FCORR_MAX_PPB)) {
                printf("lora port: fcorr=PPM, %d to %d\n", -LS_LR_FCORR_MAX_PPB / 1000, LS_LR_FCORR_MAX_PPB / 1000);
                return 1;
            }
            fcorr_ppb = (int32_t)(ppb < 0 ? ppb - 0.5 : ppb + 0.5);
            have_fcorr = true;
            continue;
        }
        if (n >= (int)(sizeof(rest) / sizeof(rest[0]))) { puts("lora port: too many words"); return 1; }
        rest[n++] = argv[i];
    }
    const bool module = clk >= 0 || have_fcorr;
    /* Pins first: a line whose pins are refused saves none of it. */
    if (n > 2 || !module) {
        const int rc = ls_lora_port_command(n, rest);
        if (rc != 0) return rc;
        if (!module) {
            if (n <= 2) lora_port_print_module();
            return 0;
        }
    }
    if ((clk >= 0 && !settings_set_lr_tcxo(clk == 1)) || (have_fcorr && !settings_set_lr_fcorr_ppb(fcorr_ppb))) {
        puts("lora port: could not save clk/fcorr to NVS");
        return 1;
    }
    printf("lora port: saved module clk=%s fcorr=%+.3f ppm - reboot to use it\n",
           settings_get_lr_tcxo() ? "tcxo" : "xtal", settings_get_lr_fcorr_ppb() / 1000.0);
    return 0;
#else
    return ls_lora_port_command(argc, argv);
#endif
}

static int lora_cmd(int argc, char **argv)
{
    /* Where the radio is wired: settings only, so it goes before anything
       that wants the radio itself. */
    if (argc >= 2 && !strcmp(argv[1], "port")) return lora_port_cmd(argc, argv);
    /* DSP timing only, no radio: safe beside a live stream. */
    if (argc >= 2 && !strcmp(argv[1], "lrddc")) return lrddc_cmd(argc, argv);
#if LS_HAS_LORA_LR20XX_PROBE
    /* Also only a setting, read by the live stream's own owner task. */
    if (argc >= 2 && !strcmp(argv[1], "lrwide")) return lrwide_cmd(argc, argv);
    /* lrgain only reads or sets the next session's mode: safe beside live IQ. */
    if (lr20xx_stream_source2_active() && !(argc >= 2 && !strcmp(argv[1], "lrgain"))) {
        puts(LS_TEXT(msg_compact_ui_lora_live_iq_owns, "lora: live IQ owns the radio; switch away from LR2021 in RADIO first"));
        return 1;
    }
#if LS_HAS_LAKE_TV && !LS_TV_RX_USB
    /* LAKE TV keeps the part from its first packet to its last; `lora tv` and
       the settings are its own business and go through. */
    if (ls_tv_running() && argc >= 2 && strcmp(argv[1], "tv") && strcmp(argv[1], "lrgain")) {
        puts("lora: LAKE TV is receiving on this radio; leave LAKE TV first");
        return 1;
    }
#endif
    /* lrx own takes the part for raw probes: the mesh lets go first, as
       for the FSK receive commands, and gets it back when the probes end. */
    if (LS_TX_UNLOCKED_BUILD && argc == 4 && !strcmp(argv[1], "lrx") && !strcmp(argv[2], "own") &&
        (!strcmp(argv[3], "on") || !strcmp(argv[3], "off"))) {
        const bool on = !strcmp(argv[3], "on");
        if (on) {
            const int64_t deadline = esp_timer_get_time() + 1000000;
            while (!ls_mesh_radio_hold(true) && esp_timer_get_time() < deadline) vTaskDelay(pdMS_TO_TICKS(10));
            if (!ls_mesh_radio_held()) { ls_mesh_radio_hold(false); puts("lrx: radio busy"); return 1; }
        }
        const int r = lr20xx_clock_command(argc, argv);
        if (!on || r) ls_mesh_radio_hold(false);
        return r;
    }
    const int lr_clock = lr20xx_clock_command(argc, argv);
    if (lr_clock >= 0) return lr_clock;
#endif
    if (ls_field_owned()) { fputs(LS_TEXT(msg_compact_ui_lora_labs_owns_the, "LoRa Labs owns the radio; turn DIRECT off first\n"), stdout); return 1; }
    if (argc > 1 && (!strcmp(argv[1], "elrs") || !strcmp(argv[1], "rfid")))
        return lr20xx_detect_command(argc, argv);
    if (argc > 1 && !strcmp(argv[1], "sxprobe")) {
        if (ls_mesh_running()) { puts(LS_TEXT(msg_compact_ui_lora_meshcore_owns_the, "lora: MeshCore owns the radio - 'mesh stop' first")); return 1; }
        return ls_lora_sx126x_probe_command(argc, argv);
    }
    if (argc > 1 && (!strcmp(argv[1], "pocsag") || !strcmp(argv[1], "fsk")))
        return sx1262_receive_command(argc, argv);
    /* Takes and releases the radio itself, the same way the receive commands
       do, so it goes here rather than below the mesh check. */
    if (argc > 1 && !strcmp(argv[1], "fsktx"))
        return sx1262_transmit_command(argc, argv);
    if (argc > 1 && (!strcmp(argv[1], "fskls") || !strcmp(argv[1], "fskplay") ||
                     !strcmp(argv[1], "fsksave")))
        return sx1262_capture_command(argc, argv);
    /* One owner at a time. */

    if (argc >= 2 && ls_mesh_running() &&
        (!strcmp(argv[1], "rx") || !strcmp(argv[1], "tx") || !strcmp(argv[1], "config"))) {
        fputs(LS_TEXT(msg_compact_ui_lora_meshcore_owns_the_2, "lora: MeshCore owns the radio - 'mesh stop' first, "
               "or use 'mesh' to see what it is hearing\n"), stdout);

        return 1;
    }

    /* Whether the part takes an OOK detector pattern: opens a receive
       session with it and closes it again. Nothing is transmitted. */
    if (argc >= 5 && !strcmp(argv[1], "ooktry")) {
        ls_ook_cfg_t c = {};
        c.freq_hz = (uint32_t)(atof(argv[2]) * 1e6 + 0.5);
        c.bitrate = 2000000;
        c.bandwidth_hz = 3076923;
        c.pattern = (uint16_t)strtoul(argv[3], nullptr, 16);
        c.pattern_bits = (uint8_t)atoi(argv[4]);
        c.frame_bytes = 12;
        c.gain_step = 13;
        c.boost = 7;
        const int64_t deadline = esp_timer_get_time() + 1000000;
        while (!ls_mesh_radio_hold(true) && esp_timer_get_time() < deadline)
            vTaskDelay(pdMS_TO_TICKS(10));
        const esp_err_t e = ls_lora_ook_begin(&c);
        if (e == ESP_OK) ls_lora_ook_end();
        ls_mesh_radio_hold(false);
        printf("ooktry %04X/%u: %s\n", (unsigned)c.pattern, (unsigned)c.pattern_bits, esp_err_to_name(e));
        return e == ESP_OK ? 0 : 1;
    }

    if (argc >= 2 && !strcmp(argv[1], "scan")) {
        uint32_t lo = 902000000u, hi = 928000000u;
        if (argc >= 4) {
            lo = (uint32_t)(atof(argv[2]) * 1e6 + 0.5);
            hi = (uint32_t)(atof(argv[3]) * 1e6 + 0.5);
        }
        int bins = argc >= 5 ? atoi(argv[4]) : 32;
        if (bins < 2) bins = 2;
        if (bins > 64) bins = 64;
        /* lora scan LO HI BINS HOP_US SPAN_MHZ: the SX1262's hop, to measure it. */
        if (argc >= 7 && ls_lora_chip() == LS_LORA_CHIP_SX126X)
            ls_lora_sx_hop((uint32_t)atoi(argv[5]), (uint32_t)(atof(argv[6]) * 1e6));

        /* The mesh first, and loudly if it will not let go: a sweep that
           silently retuned the radio under a running node would look like
           the node had died. */
        /* Wait the transmit out rather than refusing on the first look.
           A mesh node transmits for tens of milliseconds at a time, so a
           single attempt lands mid-frame often enough that "try again" was
           the usual answer and trying again was the usual fix. The receive
           commands already retry on a one second deadline; a sweep that is
           less patient than they are is an inconsistency, not a policy. */
        {
            const int64_t deadline = esp_timer_get_time() + 1000000;
            while (!ls_mesh_radio_hold(true) &&
                   esp_timer_get_time() < deadline)
                vTaskDelay(pdMS_TO_TICKS(10));
        }
        if (!ls_mesh_radio_held()) {
            ls_mesh_radio_hold(false);
            fputs(LS_TEXT(msg_compact_ui_lora_the_mesh_would, "lora: the mesh would not release the radio within a "
                   "second - a transmit may be stuck; try again\n"), stdout);
            return 1;
        }
        if (!ls_lora_cfg()) {
            ls_lora_cfg_t cfg; ls_lora_cfg_default(&cfg);
            ls_lora_configure(&cfg);
        }
        esp_err_t err = ls_lora_scan_begin(lo, hi);
        if (err != ESP_OK) {
            ls_mesh_radio_hold(false);
            printf("lora: scan %s\n", esp_err_to_name(err));
            return 1;
        }

        static float dbm[64];
        const int64_t t0 = esp_timer_get_time();
        const int got = ls_lora_scan_sweep(dbm, bins);
        const int64_t us = esp_timer_get_time() - t0;

        LS_PRINTF(fmt_compact_ui_lora_mhz_bins_one, "lora: %.3f-%.3f MHz, %d bins, one pass in %lld us "
               "(%lld us a bin)\n",
               lo / 1e6, hi / 1e6, got, (long long)us,
               (long long)(got ? us / got : 0));
        float lo_db = 0, hi_db = -200;
        for (int i = 0; i < got; i++) {
            const uint32_t f = ls_lora_scan_bin_hz(lo, hi, bins, i);
            if (i == 0 || dbm[i] < lo_db) lo_db = dbm[i];
            if (dbm[i] > hi_db) hi_db = dbm[i];
            printf("  %9.4f MHz  %6.1f dBm\n", f / 1e6, (double)dbm[i]);
        }
        if (got) printf("lora: floor %.1f dBm, peak %.1f dBm\n",
                        (double)lo_db, (double)hi_db);
        ls_lora_scan_prof_t pr;
        ls_lora_scan_profile(&pr);
        LS_PRINTF(fmt_compact_ui_lora_per_bin_standby, "lora: per bin - standby %lu, tune %lu, rx %lu, settle %lu, "
               "rssi %lu us\n",
               (unsigned long)pr.standby_us, (unsigned long)pr.tune_us,
               (unsigned long)pr.rx_us, (unsigned long)pr.settle_us,
               (unsigned long)pr.rssi_us);

        ls_lora_scan_end();
        ls_mesh_radio_hold(false);
        return 0;
    }
    if (argc >= 2 && !strcmp(argv[1], "config")) {
        ls_lora_cfg_t cfg;
        const ls_lora_cfg_t *cur = ls_lora_cfg();
        if (cur) cfg = *cur; else ls_lora_cfg_default(&cfg);
        /* lora config [freq_mhz [sf [bw_khz [cr [dbm]]]]] */
        if (argc >= 3) cfg.freq_hz   = (uint32_t)(atof(argv[2]) * 1e6 + 0.5);
        if (argc >= 4) {
            cfg.sf = (uint8_t)atoi(argv[3]);
            /* The preamble follows the spreading factor, because
               MeshCore's does. Changing sf and leaving the preamble behind
               produces a link that transmits and is never heard. */
            cfg.preamble = (cfg.sf <= 8) ? 32 : 16;
        }
        if (argc >= 5) cfg.bw_hz     = (uint32_t)(atof(argv[4]) * 1000.0 + 0.5);
        if (argc >= 6) cfg.cr        = (uint8_t)atoi(argv[5]);
        if (argc >= 7) cfg.power_dbm = (int8_t)atoi(argv[6]);
        esp_err_t err = ls_lora_configure(&cfg);
        printf("lora: configure %s\n", esp_err_to_name(err));
        if (err != ESP_OK) return 1;
        const ls_lora_cfg_t *c = ls_lora_cfg();
        LS_PRINTF(fmt_compact_ui_lora_mhz_sf_bw, "lora: %.4f MHz SF%u BW%lu Hz CR4/%u %+d dBm sync 0x%02X "
               "airtime(16B)=%lu ms\n",
               c->freq_hz / 1e6, (unsigned)c->sf, (unsigned long)c->bw_hz,
               (unsigned)c->cr, (int)c->power_dbm, (unsigned)c->sync_word,
               (unsigned long)ls_lora_airtime_ms(16));
        if (ls_lora_chip() == LS_LORA_CHIP_LR20XX && lr20xx_tx_grid_for) {
            /* the LR2021 transmits on a 122.07 Hz grid; receive stays exact */
            lr20xx_tx_grid_t g;
            lr20xx_tx_grid_for(c->freq_hz, settings_get_lr_fcorr_ppb(), &g);
            printf("lora: TX on air %.1f Hz (%+.1f Hz, nearest grid line)\n", g.nearest_hz, g.nearest_hz - (double)c->freq_hz);
        }
        return 0;
    }
    if (argc >= 2 && !strcmp(argv[1], "rx")) {
        if (!ls_lora_cfg()) {
            ls_lora_cfg_t cfg; ls_lora_cfg_default(&cfg);
            esp_err_t e = ls_lora_configure(&cfg);
            if (e != ESP_OK) { printf("lora: configure %s\n", esp_err_to_name(e)); return 1; }
        }
        esp_err_t err = ls_lora_receive();
        printf("lora: receive %s\n", esp_err_to_name(err));
        if (err != ESP_OK) return 1;

        int secs = argc >= 3 ? atoi(argv[2]) : 10;
        if (secs < 1) secs = 1;
        if (secs > 120) secs = 120;
        printf("lora: listening %d s...\n", secs);
        int64_t end = esp_timer_get_time() + (int64_t)secs * 1000000;
        unsigned got = 0, bad = 0;
        uint8_t buf[256];
        /* Floor: median of up to 64 RSSI reads spread over the window, taken
           between packets, not one read at the end. */
        float fl[64];
        unsigned nfl = 0;
        int64_t fl_every = (int64_t)secs * 1000000 / 64;
        if (fl_every < 250000) fl_every = 250000;
        int64_t fl_next = esp_timer_get_time() + fl_every;
        while (esp_timer_get_time() < end) {
            float rssi = 0, snr = 0;
            int n = ls_lora_poll(buf, sizeof(buf), &rssi, &snr);
            if (n == 0 && nfl < 64 && esp_timer_get_time() >= fl_next) {
                float v = 0;
                if (ls_lora_rssi_inst(&v) == ESP_OK) fl[nfl++] = v;
                fl_next += fl_every;
            }
            if (n > 0) {
                got++;
                printf("lora: rx %d bytes rssi=%.1f dBm snr=%.1f dB\n", n, rssi, snr);
                int show = n > 32 ? 32 : n;
                printf("      ");
                for (int i = 0; i < show; i++) printf("%02X ", buf[i]);
                printf("%s\n", n > show ? "..." : "");
            } else if (n < 0) {
                bad++;
            }
            vTaskDelay(pdMS_TO_TICKS(5));
        }
        float floor_dbm = 0;
        if (nfl) {
            for (unsigned i = 1; i < nfl; i++)
                for (unsigned j = i; j > 0 && fl[j - 1] > fl[j]; j--) { float t = fl[j]; fl[j] = fl[j - 1]; fl[j - 1] = t; }
            floor_dbm = fl[nfl / 2];
            printf("lora: floor reads %u, min %.1f median %.1f max %.1f dBm\n", nfl, fl[0], floor_dbm, fl[nfl - 1]);
        } else {
            ls_lora_rssi_inst(&floor_dbm);
        }
        LS_PRINTF(fmt_compact_ui_lora_packet_crc_header, "lora: %u packet%s, %u crc/header error%s, floor %.1f dBm\n",
               got, got == 1 ? "" : "s", bad, bad == 1 ? "" : "s", floor_dbm);
        return 0;
    }
    if (argc >= 2 && !strcmp(argv[1], "tx")) {
        /* Deliberately NOT wired to the transmit broker yet, and deliberately
           not silent about that: this emits. It is here so the packet path
           can be proved against a second radio, and it must be behind the
           broker before anything ships that uses it. */
        if (!ls_lora_cfg()) {
            ls_lora_cfg_t cfg; ls_lora_cfg_default(&cfg);
            esp_err_t e = ls_lora_configure(&cfg);
            if (e != ESP_OK) { printf("lora: configure %s\n", esp_err_to_name(e)); return 1; }
        }
        const char *text = argc >= 3 ? argv[2] : "LakeShark";
        size_t len = strlen(text);
        esp_err_t err = ls_lora_send((const uint8_t *)text, len);
        printf("lora: send %s (%u bytes, %lu ms air)\n", esp_err_to_name(err),
               (unsigned)len, (unsigned long)ls_lora_airtime_ms((int)len));
        if (err != ESP_OK) return 1;
        int64_t end = esp_timer_get_time() + 10LL * 1000 * 1000;
        while (!ls_lora_send_done() && esp_timer_get_time() < end)
            vTaskDelay(pdMS_TO_TICKS(5));
        printf("lora: transmit %s\n", ls_lora_send_done() ? "complete" : "still busy");
        ls_lora_receive();
        return 0;
    }
    ls_lora_diagnostics();
    if (argc < 2) fputs(LS_TEXT(msg_compact_ui_lora_also_lora_config, "lora: also 'lora config [MHz [sf [bw_kHz [cr [dBm]]]]]', "
                         "'lora rx [secs]', 'lora tx [text]'\n"), stdout);
    return 0;
}
/* The Mode S session's live tuning, as `ls_lora_modes_tuning` holds it. */
static bool adsb_print_tuning(void)
{
    ls_lora_modes_tuning_t t;
    const esp_err_t err = ls_lora_modes_tuning(&t);
    if (err != ESP_OK) {
        LS_PRINTF(fmt_compact_ui_adsb_lr_no_mode, "adsb lr: no Mode S session on the LoRa chip (%s) - ADS-B has to be running "
               "from the lr-chip source\n", esp_err_to_name(err));
        return false;
    }
    char gain[24], thr[40];
    if (t.gain_step == 0) snprintf(gain, sizeof(gain), "auto (chip AGC)");
    else                  snprintf(gain, sizeof(gain), "step %d (fixed)", t.gain_step);
    if (t.thresh_override) snprintf(thr, sizeof(thr), "override %d dB", t.thresh_level);
    else                   snprintf(thr, sizeof(thr), "chip's own");
    LS_PRINTF(fmt_compact_ui_adsb_lr_gain_boost, "adsb lr: gain %s, boost %d, rx bw %.1f kHz, detection threshold %s "
           "(runtime only, not saved)\n", gain, t.boost, t.rx_bw_hz / 1000.0, thr);
    return true;
}

/* After a change: the counters start again so the rates are the new setting's. */
static int adsb_tuned(esp_err_t err, const char *what)
{
    if (err != ESP_OK) {
        printf("adsb lr: %s failed: %s\n", what, esp_err_to_name(err));
        return 1;
    }
    adsb_chip_diag_reset();
    adsb_print_tuning();
    fputs(LS_TEXT(msg_compact_ui_adsb_lr_counters_cleared, "adsb lr: counters cleared; `adsb chips` shows this setting's trigger and decode rates "
           "after a few seconds\n"), stdout);
    return 0;
}

static bool adsb_parse_long(const char *text, long lo, long hi, long *out)
{
    char *end = nullptr;
    const long v = strtol(text, &end, 10);
    if (end == text || *end || v < lo || v > hi) return false;
    *out = v;
    return true;
}

/* `adsb lr ...`: tune the running Mode S session, to see what makes the chip
   stop triggering on noise. Each change is under the socket's lock (standby,
   reprogram, Rx again) and none is saved. */
static int adsb_lr_cmd(int argc, char **argv)
{
    if (argc < 3) return adsb_print_tuning() ? 0 : 1;
    const char *what = argv[2];
    long v;
    if (!strcmp(what, "gain")) {
        if (argc < 4) { fputs(LS_TEXT(msg_compact_ui_adsb_lr_gain_0, "adsb lr gain <0..13|auto>   (0 or auto: the chip's AGC)\n"), stdout); return 1; }
        if (!strcmp(argv[3], "auto")) v = 0;
        else if (!adsb_parse_long(argv[3], 0, LS_LORA_MODES_GAIN_MAX, &v)) {
            printf("adsb lr gain <0..13|auto>\n");
            return 1;
        }
        return adsb_tuned(ls_lora_modes_set_gain((int)v), "gain");
    }
    if (!strcmp(what, "boost")) {
        if (argc < 4 || !adsb_parse_long(argv[3], 0, 7, &v)) { printf("adsb lr boost <0..7>\n"); return 1; }
        return adsb_tuned(ls_lora_modes_set_boost((int)v), "boost");
    }
    if (!strcmp(what, "bw")) {
        char *end = nullptr;
        const double khz = argc >= 4 ? strtod(argv[3], &end) : 0.0;
        if (argc < 4 || end == argv[3] || *end || khz <= 0.0) {
            fputs(LS_TEXT(msg_compact_ui_adsb_lr_bw_khz, "adsb lr bw <kHz>   (nearest rung of 3077 2857 2667 2222 1333 1111 889 769 741 714 667 615 571 556 533 513)\n"), stdout);
            return 1;
        }
        uint32_t chosen = 0;
        const esp_err_t err = ls_lora_modes_set_bw((uint32_t)(khz * 1000.0 + 0.5), &chosen);
        if (err == ESP_OK) printf("adsb lr: nearest rung to %.1f kHz is %.1f kHz\n", khz, chosen / 1000.0);
        return adsb_tuned(err, "bw");
    }
    if (!strcmp(what, "thresh")) {
        if (argc < 4) {
            int raw = 0;
            const esp_err_t err = ls_lora_modes_read_threshold(&raw);
            if (err != ESP_OK) { printf("adsb lr: threshold read failed: %s\n", esp_err_to_name(err)); return 1; }
            LS_PRINTF(fmt_compact_ui_adsb_lr_detection_threshold, "adsb lr: detection threshold field %d (level %d dB, level = field - 64); "
                   "`adsb lr thresh <-64..63|auto>` sets it\n", raw, raw - 64);
            return 0;
        }
        if (!strcmp(argv[3], "auto")) return adsb_tuned(ls_lora_modes_set_threshold(0, true), "threshold");
        if (!adsb_parse_long(argv[3], -64, 63, &v)) { printf("adsb lr thresh <-64..63|auto>\n"); return 1; }
        return adsb_tuned(ls_lora_modes_set_threshold((int)v, false), "threshold");
    }
    fputs(LS_TEXT(msg_compact_ui_adsb_lr_gain_0_2, "adsb lr [gain <0..13|auto> | bw <kHz> | boost <0..7> | thresh [<-64..63>|auto]]\n"), stdout);
    return 1;
}

#include "adsb_decode.h"

/* `adsb chips` prints what the LR20xx Mode S session delivered: the last eight
   raw 28-byte chip frames with level and verdict, the counters, the trigger and
   decode rates, where in the frame the first invalid chip pair fell, and the
   tuning in force. `adsb chips reset` clears them. Reading is a copy under a
   short critical section; it sends the chip nothing. */
static int adsb_cmd(int argc, char **argv)
{
    if (argc >= 2 && !strcmp(argv[1], "window")) {
        const bool start = argc == 3 && !strcmp(argv[2], "start");
        const adsb_source_t src = adsb_active_source();
        if ((argc != 2 && !start) || (src != ADSB_SRC_LORA && src != ADSB_SRC_IQ)) {
            puts("adsb window [start] needs one live 1090 source");
            return 1;
        }
        adsb_window_t w;
        adsb_window_read(start, &w);
        printf("adsb window us=%lu good=%lu aircraft=%lu overflow=%u\n",
               (unsigned long)w.elapsed_us, (unsigned long)w.good, (unsigned long)w.aircraft, (unsigned)w.overflow);
        return 0;
    }
#if CONFIG_LS_DEV_CONSOLE
    if (argc >= 2 && !strcmp(argv[1], "chips")) {
        if (argc >= 3 && !strcmp(argv[2], "reset")) {
            adsb_chip_diag_reset();
            printf("adsb chips: cleared\n");
            return 0;
        }
        printf("adsb: source %s\n", adsb_active_source_name());
        adsb_print_tuning();
        adsb_chip_diag_print();
        return 0;
    }
#endif
    if (argc >= 2 && !strcmp(argv[1], "lr")) return adsb_lr_cmd(argc, argv);
    printf("adsb: source %s\n", adsb_active_source_name());
    fputs(LS_TEXT(msg_compact_ui_adsb_adsb_chips_prints, "adsb: 'adsb chips' prints the last 8 raw chip frames from the LR20xx, the counters and "
           "rates and the tuning, 'adsb chips reset' clears them; 'adsb lr gain|bw|boost|thresh' "
           "tunes the running session\n"), stdout);
    return 0;
}

/* The RTC's console face. `rtc set` takes UNIX epoch seconds rather
   than a friendly date on purpose: parsing a human date needs a timezone to
   be meaningful, this board has no timezone, and the one thing worse than no
   clock is a clock that is confidently wrong by some number of hours. */
static int rtc_cmd(int argc, char **argv)
{
    if (argc >= 3 && !strcmp(argv[1], "set")) {
        char *end;
        long long v = strtoll(argv[2], &end, 10);
        if (*argv[2] && !*end && v > 1735689600LL) {
            esp_err_t err = ls_rtc_set((time_t)v);
            printf("rtc: set %s\n", esp_err_to_name(err));
            if (err == ESP_OK) ls_rtc_seed_system_time();
        } else {
            fputs(LS_TEXT(msg_compact_ui_rtc_set_takes_unix, "rtc: set takes UNIX epoch seconds after 2025-01-01\n"), stdout);
            return 1;
        }
    } else if (argc >= 2 && !strcmp(argv[1], "sync")) {

        time_t now = time(NULL);
        if (now < 1735689600) { printf("rtc: system clock is not set yet\n"); return 1; }
        esp_err_t err = ls_rtc_set(now);
        printf("rtc: stored system time, %s\n", esp_err_to_name(err));
        if (err != ESP_OK) return 1;
    }
    ls_rtc_diagnostics();
    return 0;
}

static int mesh_cmd(int argc, char **argv)
{
    if (argc >= 2 && !strcmp(argv[1], "share")) return ls_mesh_share_cmd(argc - 2, argv + 2);
    if (argc >= 2 && !strcmp(argv[1], "primary")) {
        bool opening = false;
        if (argc >= 3) {
            const int p = !strcmp(argv[2], "meshtastic") ? 1 : !strcmp(argv[2], "meshcore") ? 0 : -1;
            if (p < 0) { printf("mesh: primary meshcore|meshtastic\n"); return 1; }
            if (ls_mesh_set_primary(p) != ESP_OK) { printf("mesh: could not switch\n"); return 1; }
            for (int i = 0; p && s_tui_task && ls_app_at(i); i++)
                if (ls_app_at(i)->id && !strcmp(ls_app_at(i)->id, "meshtastic")) { s_tui_open_req = i; opening = true; break; }
        }
        printf("mesh: primary %s\n", !ls_mesh_primary() ? "MESHCORE"
               : opening ? "MESHTASTIC (until restart; opening MESHTASTIC)" : "MESHTASTIC (until restart; open its app)");
        return 0;
    }
    if (argc >= 2 && !strcmp(argv[1], "start")) {
        esp_err_t err = ls_mesh_start();
        printf("mesh: start %s\n", esp_err_to_name(err));
        if (err != ESP_OK) return 1;
    } else if (argc >= 2 && !strcmp(argv[1], "stop")) {
        ls_mesh_stop();
        printf("mesh: stopped\n");
        return 0;
    } else if (argc >= 3 && !strcmp(argv[1], "tx")) {
        bool on = !strcmp(argv[2], "on") || !strcmp(argv[2], "1");
        if (!on && strcmp(argv[2], "off") && strcmp(argv[2], "0")) {
            printf("mesh: tx on|off\n");
            return 1;
        }
        if (!ls_mesh_running()) { printf("mesh: not running\n"); return 1; }
        ls_mesh_set_tx(on);
        printf("mesh: transmit %s\n", on ? "ARMED - this radio can now emit"
                                          : "disarmed");
        return 0;
    } else if (argc >= 3 && !strcmp(argv[1], "chan")) {
        /* 'mesh chan N #name|<base64 key>|clear': a channel slot, as the MESH screen sets one */
        const int idx = atoi(argv[2]);
        const char *v = argc >= 4 ? argv[3] : "";
        if (!strcmp(v, "clear")) v = "";
        char name[LS_MESH_CHAN_NAME];
        snprintf(name, sizeof(name), "chan%d", idx);
        const esp_err_t e = ls_mesh_set_channel(idx, v[0] == '#' ? NULL : name, v);
        printf("mesh: channel %d %s\n", idx, e == ESP_OK ? (v[0] ? v : "cleared") : "refused: #name, or a base64 key of 16 or 32 bytes");
        return e == ESP_OK ? 0 : 1;
    } else if (argc >= 3 && !strcmp(argv[1], "send")) {
        /* 'mesh send N': the slot typed lines go out on */
        const esp_err_t e = ls_mesh_set_channel_active(atoi(argv[2]));
        printf("mesh: sending on channel %d%s\n", ls_mesh_channel_active(), e == ESP_OK ? "" : " (that slot has no key)");
        return e == ESP_OK ? 0 : 1;
    } else if (argc >= 3 && !strcmp(argv[1], "auto")) {
        /*`mesh auto listen|tx on|off`. Manual start/stop and
           tx on/off are unchanged - this only decides what happens at boot. */
        const bool on = argc >= 4 && (!strcmp(argv[3], "on") || !strcmp(argv[3], "1"));
        if (!strcmp(argv[2], "listen"))
            ls_mesh_set_auto(on, ls_mesh_auto_tx());
        else if (!strcmp(argv[2], "tx"))
            ls_mesh_set_auto(ls_mesh_auto_listen(), on);
        else { printf("mesh: auto listen|tx on|off\n"); return 1; }
        printf("mesh: auto listen %s, auto transmit %s\n",
               ls_mesh_auto_listen() ? "on" : "off",
               ls_mesh_auto_tx() ? "ON - can emit from boot" : "off");
        return 0;
    } else if (argc >= 4 && !strcmp(argv[1], "set")) {
        /* The radio parameters from the console. They were only
           reachable from the SETUP page, which is a lot of keystrokes over a
           serial link - and matching a phone app's settings is exactly the
           moment you want one command. Everything goes through
           ls_mesh_set_radio, so the preamble still follows the spreading
           factor () and the image calibration still follows the
           frequency (). */
        ls_mesh_radio_t r; ls_mesh_get_radio(&r);
        const char *k = argv[2];
        const double v = atof(argv[3]);
        if      (!strcmp(k, "freq"))  r.freq_hz   = (uint32_t)(v * 1e6 + 0.5);
        else if (!strcmp(k, "sf"))    r.sf        = (uint8_t)v;
        else if (!strcmp(k, "bw"))    r.bw_hz     = (uint32_t)(v * 1000.0 + 0.5);
        else if (!strcmp(k, "cr"))    r.cr        = (uint8_t)v;
        else if (!strcmp(k, "power")) r.power_dbm = (int8_t)v;
        else { printf("mesh: set freq|sf|bw|cr|power <value>\n"); return 1; }
        esp_err_t e = ls_mesh_set_radio(&r);
        if (e != ESP_OK) { printf("mesh: set %s\n", esp_err_to_name(e)); return 1; }
        ls_mesh_get_radio(&r);
        printf("mesh: %.4f MHz SF%u BW%.1f kHz CR4/%u %+d dBm\n",
               r.freq_hz / 1e6, (unsigned)r.sf, r.bw_hz / 1000.0,
               (unsigned)r.cr, (int)r.power_dbm);
        return 0;
    } else if (argc >= 3 && !strcmp(argv[1], "role")) {
        /* What this node calls itself in its adverts. Not cosmetic:
           a repeater's neighbour table filters on ADV_TYPE_REPEATER, so a
           node advertising as chat is invisible to it however well the link
           works. Claiming repeater also turns forwarding on - saying it
           without doing it is a lie other nodes route around. */
        ls_mesh_radio_t r; ls_mesh_get_radio(&r);
        if      (!strcmp(argv[2], "chat"))     r.role = LS_MESH_ROLE_CHAT;
        else if (!strcmp(argv[2], "repeater")) { r.role = LS_MESH_ROLE_REPEATER; r.repeat = 1; }
        else if (!strcmp(argv[2], "room"))     r.role = LS_MESH_ROLE_ROOM;
        else if (!strcmp(argv[2], "sensor"))   r.role = LS_MESH_ROLE_SENSOR;
        else { printf("mesh: role chat|repeater|room|sensor\n"); return 1; }
        esp_err_t e = ls_mesh_set_radio(&r);
        printf("mesh: role %s%s (%s)\n", argv[2],
               r.repeat ? ", relaying" : "", esp_err_to_name(e));
        return e == ESP_OK ? 0 : 1;
    } else if (argc >= 3 && !strcmp(argv[1], "repeat")) {
        ls_mesh_radio_t r; ls_mesh_get_radio(&r);
        r.repeat = (!strcmp(argv[2], "on") || !strcmp(argv[2], "1")) ? 1 : 0;
        esp_err_t e = ls_mesh_set_radio(&r);
        printf("mesh: relaying %s%s\n", r.repeat ? "ON" : "off",
               r.repeat ? " - needs transmit armed to do anything" : "");
        return e == ESP_OK ? 0 : 1;
    } else if (argc >= 3 && !strcmp(argv[1], "loc")) {
        ls_mesh_radio_t r; ls_mesh_get_radio(&r);
        if      (!strcmp(argv[2], "off"))    r.share_loc = 0;
        else if (!strcmp(argv[2], "gps"))    r.share_loc = 1;
        else if (!strcmp(argv[2], "manual")) {
            if (argc != 5) { fputs(LS_TEXT(msg_compact_ui_mesh_loc_manual_latitude, "mesh: loc manual <latitude> <longitude>\n"), stdout); return 1; }
            char *lat_end, *lon_end;
            double lat = strtod(argv[3], &lat_end), lon = strtod(argv[4], &lon_end);
            if (lat_end == argv[3] || *lat_end || lon_end == argv[4] || *lon_end ||
                !(lat >= -90 && lat <= 90 && lon >= -180 && lon <= 180)) {
                fputs(LS_TEXT(msg_compact_ui_mesh_latitude_90_90, "mesh: latitude -90..90, longitude -180..180\n"), stdout); return 1;
            }
            r.lat_e6 = (int32_t)(lat * 1e6); r.lon_e6 = (int32_t)(lon * 1e6); r.share_loc = 2;
        }
        else { fputs(LS_TEXT(msg_compact_ui_mesh_loc_off_gps, "mesh: loc off|gps|manual <latitude> <longitude>\n"), stdout); return 1; }
        esp_err_t err = ls_mesh_set_radio(&r);
        printf("mesh: location %s: %s\n", argv[2], esp_err_to_name(err));
        return err == ESP_OK ? 0 : 1;
    } else if (argc >= 4 && !strcmp(argv[1], "dm")) {
        /*`mesh dm <peer#> <text...>` - addressed, encrypted, and
           acknowledged by the recipient itself. The index is the row number
           `mesh peers` prints. */
        char text[96]; text[0] = 0;
        for (int i = 3; i < argc; i++) {
            if (i > 3) strncat(text, " ", sizeof(text) - strlen(text) - 1);
            strncat(text, argv[i], sizeof(text) - strlen(text) - 1);
        }
        esp_err_t e = ls_mesh_send_dm(atoi(argv[2]), text);
        if (e == ESP_ERR_NOT_ALLOWED) { printf("mesh: transmit is disarmed\n"); return 1; }
        if (e == ESP_ERR_NOT_FOUND)   { printf("mesh: no such peer - see 'mesh peers'\n"); return 1; }
        printf("mesh: dm %s\n", esp_err_to_name(e));
        return e == ESP_OK ? 0 : 1;
    } else if (argc >= 2 && !strcmp(argv[1], "forget")) {
        /* The other half of remembering. Peers persist now, so a
           node that has moved on, or a contact added from a mistyped key,
           holds one of twelve slots until something takes it out. */
        const char *who = (argc >= 3) ? argv[2] : "all";
        const int n = ls_mesh_forget_peer(who);
        if (!n && strcasecmp(who, "all"))
            LS_PRINTF(fmt_compact_ui_mesh_no_node_here, "mesh: no node here with id %s - 'mesh peers' lists them\n",
                   who);
        else
            LS_PRINTF(fmt_compact_ui_mesh_forgot_on_the, "mesh: forgot %d, on the card as well as in memory\n", n);
        return 0;
    } else if (argc >= 3 && !strcmp(argv[1], "contact")) {

        esp_err_t e = ls_mesh_add_contact(argv[2], argc >= 4 ? argv[3] : NULL);
        if (e == ESP_ERR_INVALID_SIZE) {
            fputs(LS_TEXT(msg_compact_ui_mesh_the_public_key, "mesh: the public key is 64 hex characters\n"), stdout);
            return 1;
        }
        if (e != ESP_OK) { printf("mesh: contact %s\n", esp_err_to_name(e)); return 1; }
        fputs(LS_TEXT(msg_compact_ui_mesh_contact_added_it, "mesh: contact added - it will show as never heard until it "
               "actually transmits\n"), stdout);
        return 0;
    } else if (argc >= 2 && !strcmp(argv[1], "peers")) {
        /* One peer at a time. The whole table is about 1.1 KB and
           this runs on console_repl's 3,960-byte stack - the same overflow
           and both were. */
        static const char *ROLE[] = { "-", "chat", "repeater", "room", "sensor" };
        ls_mesh_peer_t one;
        int shown = 0;

        const uint32_t now = ls_mesh_now();
        for (int i = 0; ls_mesh_peer_at(i, &one); i++) {
            /* A peer with no last_heard has NOT been heard, and the interval since never is not a number. */

            char when[24];
            if (one.last_heard == 0) {
                snprintf(when, sizeof(when), "never heard");
            } else {
                const uint32_t age = (now > one.last_heard)
                                   ? now - one.last_heard : 0;
                snprintf(when, sizeof(when), "heard %lus ago",
                         (unsigned long)age);
            }
            printf("  %d %s %-20s %-8s %4.0f dBm  x%lu  %s\n",
                   i, one.id,
                   one.name[0] ? one.name : "(no name)",
                   one.type < 5 ? ROLE[one.type] : "?",
                   (double)one.rssi, (unsigned long)one.adverts, when);
            if (one.has_loc)
                printf("      at %.5f %.5f\n",
                       one.lat_e6 / 1e6, one.lon_e6 / 1e6);
            shown++;
        }
        /* The same two causes the screen names. A bare "nothing
           heard yet" is true and sends nobody anywhere. */
        if (!shown) {
            printf("mesh: nothing heard yet\n");
            fputs(LS_TEXT(msg_compact_ui_mesh_a_node_enters, "mesh: a node enters this list when IT advertises - an "
                   "advert from here announces us and asks for nothing, so a "
                   "silent peer stays invisible\n"), stdout);
            fputs(LS_TEXT(msg_compact_ui_mesh_if_it_stays, "mesh: if it stays empty, check the far end matches the "
                   "radio line above. Mismatched SF or bandwidth is "
                   "orthogonal: zero packets AND zero bad, identical to an "
                   "empty room\n"), stdout);
        }
        return 0;
    } else if (argc >= 2 && !strcmp(argv[1], "advert")) {
        esp_err_t err = ls_mesh_advertise();
        if (err == ESP_ERR_NOT_ALLOWED) {
            fputs(LS_TEXT(msg_compact_ui_mesh_transmit_is_disarmed, "mesh: transmit is disarmed - 'mesh tx on' first\n"), stdout);
            return 1;
        }
        printf("mesh: advert %s\n", esp_err_to_name(err));
        if (err != ESP_OK) return 1;
        return 0;
    } else if (argc >= 2 && !strcmp(argv[1], "radio")) {
        /* The way out of a stored radio setting that disagrees with
           the build. Without this the only route was the SETUP page, and a
           board whose stored spreading factor cannot hear the mesh is a
           board you are trying to fix through a screen you cannot reach
           anything else from. */
        if (argc >= 3 && !strcmp(argv[2], "default")) {
            const esp_err_t err = ls_mesh_radio_default();
            printf("mesh: stored radio settings cleared: %s\n",
                   esp_err_to_name(err));
            if (err == ESP_OK)
                fputs(LS_TEXT(msg_compact_ui_mesh_running_the_built, "mesh: running the built-in preset now - "
                       "'mesh' to see it\n"), stdout);
            return err == ESP_OK ? 0 : 1;
        }
        printf("mesh: radio settings are %s\n",
               ls_mesh_radio_stored() ? "STORED and override the build"
                                      : "the built-in preset");
        fputs(LS_TEXT(msg_compact_ui_mesh_mesh_radio_default, "mesh: 'mesh radio default' clears a stored override\n"), stdout);
        return 0;
    }
    ls_mesh_diagnostics();
    return 0;
}
/* The gauge, with the voltage beside the percentage - the voltage is
   the measurement and the percentage is the gauge's estimate. */
static int gauge_cmd(int argc, char **argv)
{
    (void)argc; (void)argv;
    ls_gauge_diagnostics();
    return 0;
}
static int gps_cmd(int argc, char **argv)
{
    if (argc >= 2 && !strcmp(argv[1], "baud")) { ls_gps_scan_baud(); return 0; }
    if (argc >= 2 && !strcmp(argv[1], "sky"))  { ls_gps_print_sky(); return 0; }
    if (argc >= 2 && !strcmp(argv[1], "raw"))  { ls_gps_print_raw(); return 0; }
    if (argc >= 2 && !strcmp(argv[1], "reset")) {
        if (!ls_gps_factory_reset()) { printf("gps: no receiver to reset\n"); return 1; }
        fputs(LS_TEXT(msg_compact_ui_gps_factory_reset_sent, "gps: factory reset sent; the module is set up again in a few seconds "
               "(check with 'gps' and 'gps raw')\n"), stdout);
        return 0;
    }
    ls_gps_diagnostics();
    return 0;
}
/* The backlight's switching rate, from the console, while it runs. */

static int keys_bl_sweep(void)
{
    struct { const char *what; int pct; uint32_t hz; int hold_ms; } step[] = {
        { "OFF - if this is quiet it IS the backlight",  0,      0, 4000 },
        { "ON at the current setting, 90% 20 kHz",      90,  20000, 4000 },
        { "100% - held high, converter free-running",  100,  20000, 4000 },
        { "90% at 30 kHz",                              90,  30000, 3500 },
        { "90% at 40 kHz",                              90,  40000, 3500 },
        { "90% at 60 kHz",                              90,  60000, 3500 },
        { "90% at 80 kHz",                              90,  80000, 3500 },
        { "50% at 40 kHz",                              50,  40000, 3500 },
        { "25% at 40 kHz",                              25,  40000, 3500 },
        { "10% at 20 kHz",                              10,  20000, 3500 },
    };
    const int n = (int)(sizeof(step) / sizeof(step[0]));

    fputs(LS_TEXT(msg_compact_ui_keys_sweeping_the_backlight, "keys: sweeping the backlight. Listen, and note which line is\n"), stdout);
    LS_PRINTF(fmt_compact_ui_followed_by_silence_about, "      followed by silence. About %d seconds.\n\n",
           (4000 + 4000 + 4000 + 3500 * 7) / 1000);

    for (int i = 0; i < n; i++) {
        if (step[i].pct <= 0) {
            ls_keypad_backlight(false);
            printf("  %2d/%d  %s\n", i + 1, n, step[i].what);
        } else {
            ls_keypad_backlight_tune(step[i].hz ? step[i].hz : 20000,
                                     step[i].pct * 1023 / 100);
            ls_keypad_backlight(true);
            /* What it ACHIEVED, not what it was asked for. The first
               version of this printed the request, and three of its steps
               could not be delivered at the resolution in use - so it
               announced 40, 60 and 80 kHz while playing 30 kHz three times.
               A sweep that misreports what it is doing is worse than one
               that does not run. */
            printf("  %2d/%d  %s  -> %lu Hz, %d%%\n", i + 1, n, step[i].what,
                   (unsigned long)ls_keypad_backlight_freq(),
                   ls_keypad_backlight_duty());
        }
        fflush(stdout);
        vTaskDelay(pdMS_TO_TICKS(step[i].hold_ms));
    }

    /* Restore the normal backlight setting after the diagnostic sweep. */
    ls_keypad_backlight_tune(32000, 911);
    ls_keypad_backlight(settings_get_keyboard_light());
    printf("\nkeys: back to 89%% at 32 kHz. 'keys bl <pct> <hz>' sets one.\n");
    return 0;
}

static int keys_bl_cmd(int argc, char **argv)
{
    if (argc >= 3 && !strcmp(argv[2], "sweep")) return keys_bl_sweep();

    if (argc < 3) {
        fputs(LS_TEXT(msg_compact_ui_keys_bl_sweep_off, "keys bl sweep | off | on | <duty 0..100> [freq_hz]\n"), stdout);
        printf("  now: %lu Hz achieved, duty %d%%\n",
               (unsigned long)ls_keypad_backlight_freq(),
               ls_keypad_backlight_duty());
        return 0;
    }
    if (!strcmp(argv[2], "off")) {
        ls_keypad_backlight(false);
        settings_set_keyboard_light(false);
        printf("keys: backlight off\n");
        return 0;
    }
    if (!strcmp(argv[2], "on")) {
        ls_keypad_backlight(true);
        settings_set_keyboard_light(true);
        printf("keys: backlight on, %lu Hz, duty %d%%\n",
               (unsigned long)ls_keypad_backlight_freq(),
               ls_keypad_backlight_duty());
        return 0;
    }

    const int pct = atoi(argv[2]);
    const uint32_t freq = (argc >= 4) ? (uint32_t)strtoul(argv[3], nullptr, 0)
                                      : ls_keypad_backlight_freq();
    const esp_err_t e = ls_keypad_backlight_tune(freq, pct * 1023 / 100);
    LS_PRINTF(fmt_compact_ui_keys_hz_asked_hz, "keys: %d%% at %lu Hz asked -> %lu Hz achieved: %s\n",
           pct, (unsigned long)freq,
           (unsigned long)ls_keypad_backlight_freq(), esp_err_to_name(e));
    /* Achieved, not asked, is the number that matters: LEDC rounds to what
       its divider can reach at the current resolution, and a request that
       landed a quarter low would be back in the audible band while the
       source still said twenty thousand. */
    return 0;
}

/* What the last map render actually cost, on this board. */

static int map_cmd(int argc, char **argv)
{
    /* Ask the archive about a point without going there.

       The mesh node MAP button asks this before it navigates, so the same
       question has to be answerable by hand - otherwise the only way to find
       out why a node would not map is to press the button and read a blank
       screen, which is the fault this was written to remove. */
    /* Pan from the console, because the tile store could not be
       measured without one.

       The store reads 0 hits after a zoom cycle, which is correct and
       uninteresting - zooming turns the whole working set over. The number
       that matters is the hit rate across a PAN, where most of the view is
       the same tiles, and the only way to pan was a finger on the glass. A
       cache cannot be tuned against a workload that cannot be reproduced. */
    if (argc >= 4 && !strcmp(argv[1], "pan")) {
        ls_map_pan(atoi(argv[2]), atoi(argv[3]));
        double la = 0, lo = 0;
        ls_map_get_center(&la, &lo);
        printf("map: panned to %.5f %.5f\n", la, lo);
        return 0;
    }

    if (argc >= 4 && !strcmp(argv[1], "covers")) {
        const double lat = atof(argv[2]), lon = atof(argv[3]);
        /* Under a CartoCore style the question is CartoCore's: the PMTiles
           archive is not even open, and answered "outside" for everywhere. */
        if (ls_map_cartocore_style()) {
            char file[160] = ""; double la = 0, lo = 0;
            const int c = ls_carto_covers(lat, lon, file, sizeof(file));
            if (c == 2) printf("map: %.5f %.5f is on a downloaded cell\n", lat, lon);
            else if (c == 1) printf("map: %.5f %.5f is on %s\n", lat, lon, file);
            else if (c < 0) printf("map: busy, ask again\n");
            else if (ls_carto_map_nearest(lat, lon, &la, &lo) == 1)
                printf("map: no map at %.5f %.5f; the nearest is at %.5f %.5f\n", lat, lon, la, lo);
            else printf("map: no map at %.5f %.5f\n", lat, lon);
            return 0;
        }
        const int z = ls_map_zoom_covering(lat, lon);
        if (z < 0)
            LS_PRINTF(fmt_compact_ui_map_is_outside_this, "map: %.5f %.5f is outside this archive at every zoom\n",
                   lat, lon);
        else
            LS_PRINTF(fmt_compact_ui_map_has_a_tile, "map: %.5f %.5f has a tile at z%d (currently z%d)\n",
                   lat, lon, z, ls_map_zoom());
        return 0;
    }
    (void)argc; (void)argv;

    /* It printed the complaint and stopped.

       "map: no tiles here at this zoom" and nothing else - no centre, no
       zoom, no archive range, no tile counts - which is the one moment every
       one of those numbers is worth having. A diagnostic that goes quiet
       exactly when there is a fault has it backwards: the fault is when it
       is needed. The reason is printed, and then everything else is printed
       anyway. */
    /* CartoCore drawing: its own status is the whole answer. The lines below
       are the picture engine's, which then has "not been started". */
    if (ls_map_cartocore_style()) {
        double la = 0, lo = 0;
        ls_map_get_center(&la, &lo);
        printf("map: CartoCore  z%d  %.5f %.5f\n", ls_map_zoom(), la, lo);
        ls_carto_status_print();
        return 0;
    }
    ls_carto_hw_status(false);
    const char *why = ls_map_status();
    if (why) printf("map: %s\n", why);

    double lat = 0, lon = 0;
    ls_map_get_center(&lat, &lon);

    ls_map_stats_t st;
    ls_map_stats(&st);

    int zlo = 0, zhi = 0;
    ls_map_zoom_range(&zlo, &zhi);
    printf("map: z%d  %.5f %.5f  tile %d px\n",
           ls_map_zoom(), lat, lon, ls_map_tile_px());
    LS_PRINTF(fmt_compact_ui_map_archive_declares_z, "map: archive declares z%d..z%d, last render took tiles from z%d\n",
           zlo, zhi, ls_map_source_zoom());
    printf("map: last render  %d of %d tiles  %lu us\n",
           st.tiles_drawn, st.tiles_wanted, (unsigned long)st.render_us);
    printf("map:   frame in %s\n",
           ls_map_frame_is_internal() ? "internal RAM" : "PSRAM");
    LS_PRINTF(fmt_compact_ui_map_scratch_peak_points, "map:   scratch peak %d points of 65536 (%d KB of the arena)\n",
           st.scratch_peak, (int)(st.scratch_peak * 8 / 1024));
    LS_PRINTF(fmt_compact_ui_map_fetch_us_raster, "map:   fetch  %lu us   raster %lu us   arena %lu bytes\n",
           (unsigned long)st.fetch_us, (unsigned long)st.raster_us,
           (unsigned long)st.arena_peak);
    if (st.tiles_drawn > 0)
        printf("map:   per tile  fetch %lu us  raster %lu us\n",
               (unsigned long)(st.fetch_us / (unsigned)st.tiles_drawn),
               (unsigned long)(st.raster_us / (unsigned)st.tiles_drawn));

    int slots = 0; uint32_t hits = 0, misses = 0, absent = 0;
    ls_map_tile_cache_stats(&slots, &hits, &misses, &absent);
    /* The bytes as well as the count, because for a year the count
       WAS the budget divided by the worst tile in the archive and told you
       nothing about what was held. The two together say whether the store
       ran out of memory or ran out of tiles worth keeping. */
    uint32_t held = 0, budget = 0;
    ls_map_tile_cache_bytes(&held, &budget);
    LS_PRINTF(fmt_compact_ui_map_tile_store_tiles, "map: tile store %d tiles, %lu of %lu KB, %lu hits, %lu misses",
           slots, (unsigned long)(held / 1024u),
           (unsigned long)(budget / 1024u),
           (unsigned long)hits, (unsigned long)misses);
    if (hits + misses)
        printf("  (%lu%% hit)", (unsigned long)(hits * 100 / (hits + misses)));
    /* Outside the hit rate, because a tile the archive does not have
       is not a tile the store failed to keep. */
    if (absent) printf(", %lu not in the archive", (unsigned long)absent);
    printf("\n");

    const carto_label *L = NULL;
    printf("map: %d place names in view\n", ls_map_labels(&L));
    return 0;
}

static int keys_cmd(int argc, char **argv)
{
    if (argc >= 2 && !strcmp(argv[1], "bl")) return keys_bl_cmd(argc, argv);

    if (argc >= 2 && !strcmp(argv[1], "watch")) {
        ls_keypad_backlight(settings_get_keyboard_light());
        printf("watching for 10s, press keys...\n");
        int64_t end = esp_timer_get_time() + 10LL * 1000 * 1000;
        unsigned seen = 0;
        while (esp_timer_get_time() < end) {
            if (s_tui_lock_req >= 0) {
            ls_tui_set_locked(s_tui_lock_req != 0);
            s_tui_lock_req = -1;
        }
        ls_keypad_event_t ev;
            while (ls_keypad_read(&ev)) {
                printf("key r%u c%u %s\n", ev.row, ev.col,
                       ev.pressed ? "down" : "up");
                seen++;
            }
            vTaskDelay(pdMS_TO_TICKS(10));
        }
        printf("keys: %u events\n", seen);
        return 0;
    }
    ls_keypad_diagnostics();
    return 0;
}
/*`display brightness 100` answered "display busy: UI lock timed
   out" whenever the TUI was up, because this command took the LVGL port lock
   that the TUI held for its whole session. removed the lock with the
   shell, so everything here is a panel or a setting and nothing waits. The
   LVGL-only subcommands - key, nav, layout, page, app - went with the shell,
   and so did vsync, fb and bench, which tuned the LVGL flush path. */
/* `touch`: the sampler's gaps and probe latency since the last reset.
   `touch probe N` queues N marked edges, 150 ms apart, each waited for up to
   a second, and prints the line after; the gate reads it per app. */
static int touch_cmd(int argc,char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "reset")) {
        portENTER_CRITICAL(&s_touch_lock);
        touch_lat_reset(&s_tlat);
        s_touch_events.dropped = s_touch_events.recognized = 0;
        s_last_back_px = 0;
        __atomic_store_n(&s_last_back_dispatch_us, 0u, __ATOMIC_RELAXED);
        s_probe_taken_from = 0;
        portEXIT_CRITICAL(&s_touch_lock);
    } else if (argc == 3 && !strcmp(argv[1], "probe")) {
        char *end; long n = strtol(argv[2], &end, 10);
        if (!*argv[2] || *end || n < 1 || n > 50) { printf("touch probe 1..50\n"); return 1; }
        for (long i = 0; i < n; i++) {
            const uint32_t before = s_probe_done;
            bool queued = false;
            portENTER_CRITICAL(&s_touch_lock);
            TouchSample mark = s_touch;
            mark.received = esp_timer_get_time();
            mark.probe = true;
            queued = s_touch_events.push(mark);
            portEXIT_CRITICAL(&s_touch_lock);
            if (queued && s_tui_wake) xSemaphoreGive(s_tui_wake);
            const int64_t until = esp_timer_get_time() + 1000000;
            while (queued && s_probe_done == before && esp_timer_get_time() < until) vTaskDelay(pdMS_TO_TICKS(2));
            if (!queued || s_probe_done == before) {
                portENTER_CRITICAL(&s_touch_lock);
                touch_lat_probe_lost(&s_tlat);
                portEXIT_CRITICAL(&s_touch_lock);
            }
            vTaskDelay(pdMS_TO_TICKS(150));
        }
    } else if (argc != 1) {
        printf("usage: touch [reset | probe 1..50]\n");
        return 1;
    }
    touch_lat_t copy;
    portENTER_CRITICAL(&s_touch_lock);
    copy = s_tlat;
    const uint32_t dropped = s_touch_events.dropped, backs = s_touch_events.recognized;
    const unsigned back_px = s_last_back_px;
    portEXIT_CRITICAL(&s_touch_lock);
    char line[200];
    touch_lat_format(&copy, line, sizeof(line));
    printf("%s prio=%u edge_dropped=%lu back_recognized=%lu last_back_px=%u last_back_dispatch_us=%lu\n", line,
           s_touch_ok ? (unsigned)uxTaskPriorityGet((TaskHandle_t)&s_touch_tcb) : 0u,
           (unsigned long)dropped, (unsigned long)backs, back_px,
           (unsigned long)__atomic_load_n(&s_last_back_dispatch_us, __ATOMIC_RELAXED));
    return 0;
}
static int display_cmd(int argc,char **argv)
{
    if (argc == 3 && !strcmp(argv[1], "brightness")) {
        char *end; long value = strtol(argv[2], &end, 10);
        if (*argv[2] && !*end && value >= 5 && value <= 100) display_ctl_set_user((int)value);
        else printf("brightness must be 5..100\n");
    } else if (argc == 3 && !strcmp(argv[1], "timeout")) {
        char *end; long value = strtol(argv[2], &end, 10);
        if (*argv[2] && !*end && value >= 5 && value <= 240) display_ctl_set_autodim_timeout((int)value);
        else printf("timeout must be 5..240 seconds\n");
    } else if (argc == 3 && !strcmp(argv[1], "autodim")) {
        display_ctl_set_autodim(!strcmp(argv[2], "on"));
    } else if (argc == 3 && !strcmp(argv[1], "autorotate")) {
        if (strcmp(argv[2], "on") && strcmp(argv[2], "off")) return 1;
        settings_set_auto_rotate(!strcmp(argv[2], "on"));
        if (!strcmp(argv[2], "on")) s_manual_held = s_keyboard_pose_pending = false;
    } else if (argc == 3 && !strcmp(argv[1], "pose")) {
        const int pose = atoi(argv[2]);
        s_bench_pose = pose >= 0 && pose <= (int)LS_IMU_RIGHT ? pose : -1;
    } else if (argc == 2 && !strcmp(argv[1], "rotate")) {
        tui_manual_rotation_taken();
        tui_rotate_to((s_rotation + 1) % 4);
    } else if (argc == 2 && (!strcmp(argv[1], "off") || !strcmp(argv[1], "on"))) {
        display_ctl_set_off(!strcmp(argv[1], "off"));
    } else if (argc == 2) {
        char *end; long deg = strtol(argv[1], &end, 10);
        if (*argv[1] && !*end && deg >= 0 && deg <= 270 && deg % 90 == 0) {
            tui_manual_rotation_taken();
            tui_rotate_to((int)(deg / 90));
        } else {
            fputs(LS_TEXT(msg_compact_ui_display_rotate_0_90, "display: rotate | 0 | 90 | 180 | 270 | on | off | brightness 5..100 | timeout 5..240 | autodim on|off\n"), stdout);
        }
    }
    LS_PRINTF(fmt_compact_ui_display_degrees_screen_touch, "display=%d degrees screen=%s touch=%s brightness=%d%% timeout=%ds touch_age_ms=%lld\n",
           s_rotation * 90, display_ctl_off() ? "off" : "on", s_touch_ok ? "ready" : "unavailable",
           display_ctl_get_user(), display_ctl_autodim_timeout(),
           (long long)((esp_timer_get_time() - touch_snapshot().received) / 1000));
    printf("autodim=%s%s\n", display_ctl_autodim_enabled() ? "on" : "off",
           display_ctl_dimmed() ? ", dimmed now" : "");
    /* LS-1246: what a dark screen that will not wake needs answered. */
    printf("touch: bus_errors=%u longest_error_run_ms=%lu last_clean_read_ms=%lld  brightness: refused=%u\n",
           ls_touch_bus_errors(), (unsigned long)s_touch_run_max_ms,
           s_touch_last_ok_us ? (long long)((esp_timer_get_time() - s_touch_last_ok_us) / 1000) : -1LL,
           display_ctl_write_failures());
    LS_PRINTF(fmt_compact_ui_autorotate_imu_keyboard_pose, "autorotate=%s imu=%s keyboard=%s pose=%d held=%d\n",
           settings_get_auto_rotate()?"on":"off",s_imu_ok?"ready":"unavailable",
           ls_keypad_present()?"present":"absent",(int)tui_pose(),s_manual_held);
#if defined(LS_BOARD_LIVE_TURN)
    printf("turn: %lu so far, last took %lu us\n", (unsigned long)s_turns, (unsigned long)s_turn_us);
#endif
    { uint32_t us = 0; int cells = 0; ls_tui_last_cost(&us, &cells);
      printf("tui: last %d cells %lu us, max %lu us\n", cells, (unsigned long)us,
             (unsigned long)ls_tui_max_cost_take()); }
    ls_panel_diagnostics();
    return 0;
}
/* Two defects, one root cause, both fatal to `mode fm` while the TUI is up - which is the normal state of this board. */

/* And now there is no LVGL shell at all, so there is never an app to
   launch: the answer is always "not handled here", and select_mode does the
   real radio switch. */
bool compact_ui_select_mode(const char *mode)
{
    (void)mode;
    return false;
}
void compact_ui_show_mode(const char *mode)
{
    if (!mode) return;
    for (unsigned i = 0; i < sizeof(TUI_MODES) / sizeof(TUI_MODES[0]); ++i) {
        if (!strcmp(mode, TUI_MODES[i].mode)) {
            __atomic_store_n(&s_tui_mode_req, (int)i, __ATOMIC_RELEASE);
            return;
        }
    }
}
/* THE LVGL SHELL IS NOT BUILT ON THIS BOARD ANY MORE. */

esp_err_t compact_ui_start(void (*mode_changed)(const char *))
{
    static bool s_started;
    if (s_started) return ESP_OK;

    (void)mode_changed;
    esp_err_t e = ls_panel_start();
    if (e != ESP_OK) return e;
    s_started = true;
    s_cue_lock = xSemaphoreCreateMutexStatic(&s_cue_lock_mem);
    e=ls_touch_init();
    s_touch_ok=e==ESP_OK;
    /* Poll on a PSRAM stack, and let input processing copy one snapshot.
     * The static stack is LP SRAM (RTC_NOINIT, 0x5010xxxx), uncached: the
     * I2C driver's calls ran against it and the 100 Hz poll cost 6-7% of
     * core 1 on an idle screen. PSRAM is cached and never short; this task
     * reads I2C only and never writes flash, which a PSRAM stack forbids.
     * The LP stack stays as the fallback. */
    StackType_t *touch_stack=(StackType_t *)heap_caps_malloc(TOUCH_TASK_STACK_BYTES,
            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if(!touch_stack) touch_stack=s_touch_stack;
    else memset(s_touch_stack, 0, sizeof(s_touch_stack));   /* leavings from before a restart look like addresses (ls_mod_world.c) */
#ifdef TOUCH_RECOVER
    const bool touch_task_wanted=true;
#else
    const bool touch_task_wanted=s_touch_ok;
#endif
    /* Priority 5: above the UI (4) and app decoders on this core. At 2 it ran
       only when both were idle, and with LAKE TV's H.264 decoder playing taps
       came late or not at all. One I2C read every 10 ms. `touch` measures it;
       gate/app_perf.py fails an app that holds it off (state TOUCH). */
    if(touch_task_wanted && !xTaskCreateStaticPinnedToCore(touch_task,"tdp_touch",
            TOUCH_TASK_STACK_BYTES, nullptr, 5, touch_stack, &s_touch_tcb, 1)) {
        s_touch_ok=false; e=ESP_ERR_NO_MEM;
    }
    ESP_LOGI("tdp_ui","touch: %s",esp_err_to_name(e));
    nvs_handle_t h;
    bool turned = false;            /* the start-up picture's turn stands: touch goes by the same number */
#if defined(LS_BOARD_LIVE_TURN)
    turned = s_turned_first;
#endif
    if (!turned && nvs_open("compact_ui",NVS_READONLY,&h)==ESP_OK) {
        uint8_t r=LS_BOARD_DEFAULT_ROTATION; nvs_get_u8(h,"rotation",&r); nvs_close(h); if(r<4)s_rotation=r;
    }
    /* Dark until the TUI has a frame up, and lit on its first present,
       so the boot reads as deliberate. there is no longer an old
       interface behind it to hide - only an empty buffer. 0 is dark, not
       the dimmest lit level, and display_ctl_init leaves it there. With the
       boot splash already on the glass it stays lit, and display_ctl_init
       reads the stored brightness the session lights it to. */
    if (!s_boot_splash_wanted) ls_panel_set_brightness(0);
    display_ctl_init();
    /* Command descriptors are immutable.  Keeping them automatic made this
       late boot function reserve all of them on the 3.5 KB IDF main stack,
       on top of console_start's full command table. */
    static const esp_console_cmd_t mesh_c={.command="mesh",
        .help=LS_TXT(con_compact_ui_mesh_help, "MeshCore in the background: 'mesh start', 'mesh' for status, "
              "'mesh tx on|off' (off at boot), 'mesh advert', 'mesh stop'."),
        .hint=LS_TXT(con_compact_ui_mesh_hint, "[start|stop|tx on|off|advert|peers|dm <n> <text>|chan <n> <#name|key|clear>|send <n>|role|repeat|loc|auto|radio [default]]"),.func=mesh_cmd,.argtable=nullptr};
    esp_console_cmd_register(&mesh_c);
    static const esp_console_cmd_t labs_c={.command="labs",
        .help=LS_TXT(con_compact_ui_labs_help, "LoRa Labs: 'labs' status and decoded pages, 'labs pocsag MHz [baud] [invert 0|1]' "
              "pages on the LoRa chip, 'labs off' hands the radio back"),
        .hint=nullptr,.func=labs_cmd,.argtable=nullptr};
    esp_console_cmd_register(&labs_c);
    ls_exp_register_builtin();
    static const esp_console_cmd_t exp_c={.command="exp",
        .help=LS_TXT(con_compact_ui_exp_help, "Experiments: 'exp' lists them, 'exp <id>' its readout, "
              "'exp <id> start [args]', 'exp <id> stop' or 'exp stop'"),
        .hint=nullptr,.func=ls_exp_console,.argtable=nullptr};
    esp_console_cmd_register(&exp_c);
    static const esp_console_cmd_t meters_c={.command="meters",
        .help="METERS: utility meters heard by any radio; 'meters' lists them, "
              "'meters pin|unpin <id>', 'meters name <id> <text>'",
        .hint=nullptr,.func=ls_meters_command,.argtable=nullptr};
    esp_console_cmd_register(&meters_c);
    static const esp_console_cmd_t gauge_c={.command="gauge",
        .help=LS_TXT(con_compact_ui_gauge_help, "Battery fuel gauge: voltage, current, learned charge, temperature."),
        .hint=nullptr,.func=gauge_cmd,.argtable=nullptr};
    esp_console_cmd_register(&gauge_c);
    static const esp_console_cmd_t rtc_c={.command="rtc",
        .help=LS_TXT(con_compact_ui_rtc_help, "Real-time clock: bare 'rtc' reads it, 'rtc set <unix>' writes "
              "it, 'rtc sync' stores the system clock into it."),
        .hint=LS_TXT(con_compact_ui_rtc_hint, "[set <unix>|sync]"),.func=rtc_cmd,.argtable=nullptr};
    esp_console_cmd_register(&rtc_c);
    static const esp_console_cmd_t call_c={.command="call",
        .help=LS_TXT(con_compact_ui_call_help, "Invoke a named action. Bare 'call' lists them."),
        .hint=LS_TXT(con_compact_ui_call_hint, "<action> [args...]"),.func=call_cmd,.argtable=nullptr};
    esp_console_cmd_register(&call_c);
    ls_ota_console_register();
    ls_services_console_register();
    ls_lap_console_register();
    ls_store_console_register();
    ls_power_console_register();
    ls_saver_console_register();
    ls_freqs_console_register();
    ls_lsx_console_register();
    ls_nodes_console_register();
    ls_inbox_console_register();
    ls_bridge_console_register();
    static const esp_console_cmd_t touch_c={.command="touch",.help="Touch timing: sampler gaps and probe latency (reset | probe 1..50)",.hint=nullptr,.func=touch_cmd,.argtable=nullptr};
    esp_console_cmd_register(&touch_c);
#if LS_HAS_SLIDES
    static const esp_console_cmd_t slide_c={.command="slide",.help="Slide controls: timing (reset | test SIDE [n] | open SIDE | tap X Y)",.hint=nullptr,.func=slide_cmd,.argtable=nullptr};
    esp_console_cmd_register(&slide_c);
#endif
    static const esp_console_cmd_t cmd={.command="display",.help=LS_TXT(con_compact_ui_display_help, "Display: rotate | 0 | 90 | 180 | 270 | on | off | brightness 5..100 | timeout 5..240 | autodim on|off"),.hint=nullptr,.func=display_cmd,.argtable=nullptr};
    esp_console_cmd_register(&cmd);

    ls_keypad_start();
    if (ls_keypad_present()) s_rotation = 1;
    static const esp_console_cmd_t tui={.command="tui",
        .help=LS_TXT(con_compact_ui_tui_help, "TUI: 'tui' starts it, 'tui off' stops it, 'tui rotate' turns it, 'tui shot' prints the screen as text, 'tui png [name]' sends the real pixels as a PNG, 'tui doc' the open app's own help, 'tui tap C R' taps a cell, 'tui theme [name]' the colours, 'tui daylight on|off' black on white for the sun"),
        .hint=nullptr,.func=tui_cmd,.argtable=nullptr};
    esp_console_cmd_register(&tui);
    static const esp_console_cmd_t term={.command="term",
        .help=LS_TXT(con_compact_ui_term_help, "This screen in a terminal on another machine: 'term serial [baud] [ack]' for host/lsterm/lsterm.py over USB, "
              "'term net on|off' for TCP port 2323 over Wi-Fi with a password ('term net show', 'term net pass <p>', "
              "'term net kick'), bare 'term' for who is watching"),
        .hint=nullptr,.func=ls_rterm_console,.argtable=nullptr};
    esp_console_cmd_register(&term);
#if LS_DESK_BUILD
    static const esp_console_cmd_t desk={.command="desk",
        .help="LakeShark Desktop, a Windows 95 style shell over the apps for a PC viewer: "
              "'desk on|off', 'desk theme bay|classic', 'desk open <app>', 'desk close', 'desk list'",
        .hint=nullptr,.func=ls_desk_console,.argtable=nullptr};
    esp_console_cmd_register(&desk);
#endif
    if (!s_tui_wake) s_tui_wake = xSemaphoreCreateBinary();
    ls_rterm_set_input(term_key, term_tap);
    ls_rterm_set_resize(term_resize);
    ls_rterm_set_serial(term_uart_write, term_uart_wait, term_uart_baud);
    ls_rterm_set_serial_socket(ls_netcon_term_owned);
    ls_netcon_init();
    // The compact UI already records these samples for its console report.
    static const esp_console_cmd_t perf={.command="perf",
        .help=LS_TXT(con_compact_ui_perf_help, "TUI/panel performance windows; perf reset clears samples"),
        .hint=nullptr,.func=perf_cmd,.argtable=nullptr};
    esp_console_cmd_register(&perf);
    static const esp_console_cmd_t sd={.command="sd",
        .help=LS_TXT(con_compact_ui_sd_help, "SD card: 'sd' states, 'sd mount' retries, 'sd ls [dir]' lists, 'sd cat FILE' prints a text file, 'sd get FILE [BAUD]' sends any file as base64, 'sd rm PATH' and 'sd mkdir PATH', "
              "'sd put [dir/]<name> [base64]' writes (no payload truncates), 'sd nocard' restarts once as if no card were in"),
        .hint=nullptr,.func=sd_cmd,.argtable=nullptr};
    esp_console_cmd_register(&sd);
    static const esp_console_cmd_t mixrf={.command="mixrf",.help=LS_TXT(con_compact_ui_mixrf_help, "Keyboard radios: probe, status, data, stop, help"),
        .hint=nullptr,.func=ls_mixrf_console,.argtable=nullptr};
    esp_console_cmd_register(&mixrf);
    static const esp_console_cmd_t gps={.command="gps",
        .help=LS_TXT(con_compact_ui_gps_help, "GPS: report fix, sentence health, tracked satellites, C/N0 and antenna. 'gps sky' lists each satellite, 'gps raw' prints the last lines as received, 'gps baud' listens at each rate and dumps the wire, 'gps reset' puts the receiver back to factory settings and sets it up again"),
        .hint=nullptr,.func=gps_cmd,.argtable=nullptr};
    esp_console_cmd_register(&gps);
    static const esp_console_cmd_t lora={.command="lora",
        .help=LS_TXT(con_compact_ui_lora_help, "SX1262: status, config, rx, tx, scan, pocsag, fsk, fsktx, "
              "fskls, fskplay, fsksave; 'lora port' says where the radio is wired "
              "(onboard socket or a module on the header)"),
        .hint=nullptr,.func=lora_cmd,.argtable=nullptr};
    esp_console_cmd_register(&lora);
    static const esp_console_cmd_t sigid = {.command="sigid", .help="Identify a received signal",
        .hint="now [MHz] [ms] | <MHz> [ms] [--confirm] [--save]", .func=ls_sigid_command, .argtable=nullptr};
    esp_console_cmd_register(&sigid);
    static const esp_console_cmd_t adsbc={.command="adsb",
        .help=LS_TXT(con_compact_ui_adsb_help, "ADS-B on the LoRa chip: 'adsb chips' prints the last 8 raw Mode S frames with "
              "level and verdict, the counters, trigger and decode rates and the first-bad-bit "
              "histogram ('adsb chips reset' clears them); 'adsb lr gain <0..13|auto>', "
              "'adsb lr bw <kHz>', 'adsb lr boost <0..7>' and 'adsb lr thresh [<dB>|auto]' tune "
              "the running session, runtime only"),
        .hint=nullptr,.func=adsb_cmd,.argtable=nullptr};
    esp_console_cmd_register(&adsbc);
    uat_console_register();
    /* TIME MACHINE: taps on every receiver, its worker, replay, 	m. */
    ls_tm_init();
    ls_tmach_decode_register();
    ls_tm_console_register();
    /* Anything proprietary registers itself and is reached only through the
       include guard, so removing it is deleting files and nothing else;
       the list of what goes is kept with those files. */
#if defined(__has_include)
#  if __has_include("private_console.h")
    ls_private_console_register();
#  endif
#endif
#if CONFIG_LS_DEV_CONSOLE
    static const esp_console_cmd_t spi={.command="spi",
        .help=LS_TXT(con_compact_ui_spi_help, "SPI: 'spi' reports the bus, 'spi up' creates it"),
        .hint=nullptr,.func=spi_cmd,.argtable=nullptr};
    esp_console_cmd_register(&spi);
#endif
    static const esp_console_cmd_t audio={.command="audio",
        .help=LS_TXT(con_compact_ui_audio_help, "Audio: report the codec, I2S pins and amplifier, and try each "
              "one - 'audio swap', 'audio pa on|off', 'audio tone'"),
        .hint=nullptr,.func=audio_cmd,.argtable=nullptr};
    esp_console_cmd_register(&audio);
#if CONFIG_LS_DEV_CONSOLE
    static const esp_console_cmd_t mapc={.command="map",
        .help=LS_TXT(con_compact_ui_map_help, "Map: the last render's cost, split into fetching tiles and "
              "rasterising them"),
        .hint=nullptr,.func=map_cmd,.argtable=nullptr};
    esp_console_cmd_register(&mapc);
#endif
#if CONFIG_LS_DEV_CONSOLE
    static const esp_console_cmd_t keys={.command="keys",
        .help=LS_TXT(con_compact_ui_keys_help, "Keypad: probe, 'keys watch' to print events for 10 seconds, "
              "'keys bl sweep' to chase the backlight whine"),
        .hint=nullptr,.func=keys_cmd,.argtable=nullptr};
    esp_console_cmd_register(&keys);
#endif

    app_park();

    /* Boot into the TUI. it is the only interface. */
    compact_ui_boot_progress(100, "READY");
    tui_start_session();
    ls_rterm_start();
    ESP_LOGI("tdp_ui","LakeShark TUI ready, %d degrees",s_rotation*90);
    return ESP_OK;
}
#else
esp_err_t compact_ui_start(void (*mode_changed)(const char *)) { (void)mode_changed; return ESP_ERR_NOT_SUPPORTED; }
void compact_ui_splash_early(void) {}
void compact_ui_boot_progress(int pct, const char *label) { (void)pct; (void)label; }
bool compact_ui_select_mode(const char *mode) { (void)mode; return false; }
void compact_ui_show_mode(const char *mode) { (void)mode; }
#endif
