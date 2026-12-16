#include "display_ctl.h"
#include "display_dim.h"
#include "settings.h"
#include "bsp/esp-bsp.h"
#include "bsp/display.h"
#include "ls_board.h"
#include "ls_panel.h"
#include "ls_keypad.h"
#include "esp_timer.h"
#include "esp_log.h"

#include <math.h>

static const char *TAG = "display";

#define DIM_APPLIED_PCT  10
#define RAMP_STEP_PCT    4
#define TICK_MS          200

static int  s_user_pct    = 80;
static bool s_autodim     = true;
static int  s_timeout_s   = 120;
static bool s_dimmed      = false;
static int  s_applied_pct = -1;
static bool s_key_dim     = true;
static bool s_off         = false;
/* The power mode's policy over the user's own settings (display_ctl.h). */
static int  s_pwr_cap     = 100;
static int  s_pwr_dim_s   = 0;
static int  s_pwr_off_s   = 0;
static int  s_off_after_s = 0;

/* The keyboard backlight follows the screen down and back, when asked to,
   and always under a power mode. A screen turned off takes it too: the
   light used to stay lit over a dark panel. */
static void keypad_follow(void)
{
#if LS_HAS_COMPACT_UI
    ls_keypad_backlight_dim((s_dimmed || s_off) && (s_key_dim || s_pwr_dim_s > 0));
#endif
}

static int perceptual(int slider)
{
    if (slider > s_pwr_cap) slider = s_pwr_cap;
    if (slider <= 0)   return 0;
    if (slider >= 100) return 100;
    float y = sqrtf((float)slider / 100.0f);
    int pct = (int)(y * 100.0f + 0.5f);
    if (pct < 5) pct = 5;
    return pct;
}

/* LS-1246: the level was recorded as applied before it was written and the
   write's answer dropped. On the T-Display-P4 the AMOLED's level is a DSI
   command (0x51); one refused on the wake from screen-off left the policy
   believing the glass lit while it stayed black, and every later touch saw
   nothing to do: "left on the waterfall, would not wake, had to power cycle"
   (LR2021 board, US915 sweep, 10-60 min dark). A refused write now stays
   owed and the next tick writes it again, and `display` counts them. */
static unsigned s_write_failures;
static bool s_write_owed;
unsigned display_ctl_write_failures(void) { return s_write_failures; }

static void apply_now(int applied)
{
    if (applied == s_applied_pct && !s_write_owed) return;
    s_applied_pct = applied;
#if LS_HAS_COMPACT_UI
    const esp_err_t e = ls_panel_set_brightness(applied);
#else
    const esp_err_t e = bsp_display_brightness_set(applied);
#endif
    if (e == ESP_OK) {
        if (s_write_owed) ESP_LOGW(TAG, "brightness %d%% written at last", applied);
        s_write_owed = false;
        return;
    }
    if (!s_write_owed) ESP_LOGW(TAG, "brightness %d%% refused (%s): trying again", applied, esp_err_to_name(e));
    s_write_owed = true;
    s_write_failures++;
}

/* One tick of the policy, whichever clock drives it: dim once the
   screen has been idle past the timeout, fade toward the target a step at a
   time, and snap straight back the moment it is not idle any more. */
static void dim_policy(uint32_t idle_ms)
{
    if (s_off) return;
    /* A power mode's dim time is a ceiling: it turns auto-dim on, and a
       shorter time of the user's own still wins. */
    const bool dim_on = s_autodim || s_pwr_dim_s > 0;
    int dim_s = s_autodim ? s_timeout_s : s_pwr_dim_s;
    if (s_pwr_dim_s > 0 && s_pwr_dim_s < dim_s) dim_s = s_pwr_dim_s;
    /* Dark: the power mode's time, or the user's own once dimmed. */
    if ((s_pwr_off_s > 0 && idle_ms > (uint32_t)s_pwr_off_s * 1000u) ||
        (s_autodim && s_off_after_s > 0 &&
         idle_ms > (uint32_t)(dim_s + s_off_after_s) * 1000u)) {
        display_ctl_set_off(true);
        return;
    }
    if (display_dim_due(dim_on, dim_s, idle_ms)) {
        if (!s_dimmed) { s_dimmed = true; keypad_follow(); }
    } else if (s_dimmed) {
        s_dimmed = false;
        keypad_follow();
        apply_now(perceptual(s_user_pct));
        return;
    }
    const int target = s_dimmed ? DIM_APPLIED_PCT : perceptual(s_user_pct);
    if (s_applied_pct == target) return;
    apply_now(display_dim_step(s_applied_pct, target, RAMP_STEP_PCT));
}

#if LS_HAS_COMPACT_UI
/* AUTO-DIM ON THE T-DISPLAY-P4, OFF UNTIL IT IS ASKED FOR. */

static int64_t s_last_input_us;
static int64_t s_next_tick_us;

void display_ctl_nudge(void)
{
    s_last_input_us = esp_timer_get_time();
    if (s_dimmed && !s_off) {
        s_dimmed = false;
        keypad_follow();
        apply_now(perceptual(s_user_pct));
    }
}

void display_ctl_activity(void)
{
    s_last_input_us = esp_timer_get_time();
    if (s_off) {
        display_ctl_set_off(false);
        return;
    }
    if (s_dimmed) {
        s_dimmed = false;
        keypad_follow();
        apply_now(perceptual(s_user_pct));
    }
}

void display_ctl_tick(void)
{
    const int64_t now = esp_timer_get_time();
    if (now < s_next_tick_us) return;
    s_next_tick_us = now + (int64_t)TICK_MS * 1000;
    /* A level the panel refused, dark or lit, is written again (LS-1246). */
    if (s_write_owed) apply_now(s_applied_pct);
    const int64_t idle_us = now - s_last_input_us;
    dim_policy(idle_us > 0 ? (uint32_t)(idle_us / 1000) : 0u);
}

unsigned display_ctl_idle_s(void)
{
    const int64_t idle_us = esp_timer_get_time() - s_last_input_us;
    return idle_us > 0 ? (unsigned)(idle_us / 1000000) : 0u;
}
#else
void display_ctl_activity(void) {}
void display_ctl_nudge(void) {}
void display_ctl_tick(void) {}
unsigned display_ctl_idle_s(void) { return 0; }
#endif

bool display_ctl_off_armed(void) { return s_pwr_off_s > 0 || (s_autodim && s_off_after_s > 0); }

int display_ctl_dark_after_s(void)
{
    /* dim_policy's two dark times, whichever comes first. */
    int dim_s = s_autodim ? s_timeout_s : s_pwr_dim_s;
    if (s_pwr_dim_s > 0 && s_pwr_dim_s < dim_s) dim_s = s_pwr_dim_s;
    int dark = s_pwr_off_s > 0 ? s_pwr_off_s : 0;
    if (s_autodim && s_off_after_s > 0 && (!dark || dim_s + s_off_after_s < dark))
        dark = dim_s + s_off_after_s;
    return dark;
}

void display_ctl_init(void)
{
    s_user_pct  = settings_get_brightness();
    s_autodim   = settings_get_autodim();
    s_timeout_s = settings_get_autodim_timeout();
    s_key_dim   = settings_get_keyboard_dim();
    s_off_after_s = settings_get_screen_off();
    s_dimmed    = false;
#if LS_HAS_COMPACT_UI
    /* The glass stays dark until the TUI's first frame is on it (the
       reapply there lights it): a level written now would show the panel
       before there is anything to show. */
    s_last_input_us = esp_timer_get_time();
#else
    apply_now(perceptual(s_user_pct));
#endif
}

void display_ctl_reapply(void)
{
    s_applied_pct = -1;
    apply_now(s_off ? 0 : s_dimmed ? DIM_APPLIED_PCT : perceptual(s_user_pct));
}

bool display_ctl_dimmed(void) { return s_dimmed; }

void display_ctl_set_off(bool off)
{
    /* LS-1246: each change leaves a line, so a log read after "it would not
       wake" says whether a wake was ever asked for. */
    if (off != s_off) ESP_LOGW(TAG, "screen %s", off ? "off" : "on");
    s_off = off;
    s_dimmed = false;
    keypad_follow();
#if LS_HAS_COMPACT_UI
    s_last_input_us = esp_timer_get_time();
#endif
    apply_now(off ? 0 : perceptual(s_user_pct));
}

bool display_ctl_off(void) { return s_off; }

void display_ctl_set_user(int pct)
{
    if (pct < 5)   pct = 5;
    if (pct > 100) pct = 100;
    s_user_pct = pct;
    s_off      = false;
    s_dimmed   = false;
    keypad_follow();
    settings_set_brightness(pct);
    apply_now(perceptual(pct));
}

void display_ctl_preview_user(int pct)
{
    if (pct < 5)   pct = 5;
    if (pct > 100) pct = 100;
    s_user_pct = pct;
    s_off      = false;
    s_dimmed   = false;
    keypad_follow();
    apply_now(perceptual(pct));
}

int display_ctl_get_user(void) { return s_user_pct; }

void display_ctl_set_autodim(bool enabled)
{
    s_autodim = enabled;
    settings_set_autodim(enabled);
#if LS_HAS_COMPACT_UI
    /* Turning it on starts the countdown now, not from whenever the glass
       was last touched - or it would dim the instant it was enabled. */
    s_last_input_us = esp_timer_get_time();
#endif
    if (!enabled && s_dimmed && !s_off) {
        s_dimmed = false;
        keypad_follow();
        apply_now(perceptual(s_user_pct));
    }
}

void display_ctl_set_keyboard_dim(bool enabled)
{
    s_key_dim = enabled;
    settings_set_keyboard_dim(enabled);
    keypad_follow();
}

bool display_ctl_keyboard_dim(void) { return s_key_dim; }

bool display_ctl_autodim_enabled(void) { return s_autodim; }

void display_ctl_set_autodim_timeout(int seconds)
{
    if (seconds < 5)   seconds = 5;
    if (seconds > 240) seconds = 240;
    s_timeout_s = seconds;
    settings_set_autodim_timeout(seconds);
#if LS_HAS_COMPACT_UI
    s_last_input_us = esp_timer_get_time();
#endif
}

int display_ctl_autodim_timeout(void) { return s_timeout_s; }

void display_ctl_set_off_after(int seconds)
{
    if (seconds < 0)   seconds = 0;
    if (seconds > 600) seconds = 600;
    s_off_after_s = seconds;
    settings_set_screen_off(seconds);
#if LS_HAS_COMPACT_UI
    s_last_input_us = esp_timer_get_time();
#endif
}

int display_ctl_off_after(void) { return s_off_after_s; }

void display_ctl_set_power_policy(int cap_pct, int dim_s, int off_s)
{
    s_pwr_cap   = cap_pct < 5 ? 5 : cap_pct > 100 ? 100 : cap_pct;
    s_pwr_dim_s = dim_s > 0 ? dim_s : 0;
    s_pwr_off_s = off_s > 0 ? off_s : 0;
#if LS_HAS_COMPACT_UI
    s_last_input_us = esp_timer_get_time();
#endif
    keypad_follow();
    if (!s_off) apply_now(s_dimmed ? DIM_APPLIED_PCT : perceptual(s_user_pct));
}
