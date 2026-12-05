/* The screen-off and wake policy in display_ctl.c, against a panel whose
   brightness write can fail. LS-1246: a wake whose write did not reach the
   glass left the screen dark for good, because the level was recorded as
   applied before it was written and never tried again. */

#include "ls_test.h"
#include "display_ctl.h"
#include "esp_err.h"
#include "esp_timer.h"

#include <stdbool.h>

/* ------------------------------------------------------------ fakes -- */

static int s_glass = -1;           /* the level the panel actually holds */
static int s_writes, s_fail_next;  /* writes seen; how many to refuse */

esp_err_t ls_panel_set_brightness(unsigned percent)
{
    s_writes++;
    if (s_fail_next > 0) { s_fail_next--; return ESP_ERR_TIMEOUT; }
    s_glass = (int)percent;
    return ESP_OK;
}
esp_err_t bsp_display_brightness_set(int percent) { return ls_panel_set_brightness((unsigned)percent); }
esp_err_t ls_keypad_backlight_dim(bool dim) { (void)dim; return ESP_OK; }

static int s_bright = 80, s_timeout = 120, s_off_after;
static bool s_autodim = true, s_key_dim = true;
int  settings_get_brightness(void) { return s_bright; }
void settings_set_brightness(int v) { s_bright = v; }
bool settings_get_autodim(void) { return s_autodim; }
void settings_set_autodim(bool v) { s_autodim = v; }
int  settings_get_autodim_timeout(void) { return s_timeout; }
void settings_set_autodim_timeout(int v) { s_timeout = v; }
bool settings_get_keyboard_dim(void) { return s_key_dim; }
void settings_set_keyboard_dim(bool v) { s_key_dim = v; }
int  settings_get_screen_off(void) { return s_off_after; }
void settings_set_screen_off(int v) { s_off_after = v; }

/* A few policy ticks, each past the 200 ms tick period. */
static void ticks(int n)
{
    for (int i = 0; i < n; i++) {
        ls_shim_time_advance(250000);
        display_ctl_tick();
    }
}

static void lit(void)
{
    /* Forward only: the tick keeps its next due time across cases. */
    ls_shim_time_advance(10000000);
    s_fail_next = 0;
    display_ctl_init();
    display_ctl_set_off(false);     /* the policy is static: start each case lit */
    display_ctl_reapply();          /* the TUI's first frame lights it */
    LS_CHECK(s_glass > 0);
}

/* ------------------------------------------------------------ cases -- */

LS_CASE(a_touch_lights_a_dark_screen)
{
    lit();
    const int on = s_glass;
    display_ctl_set_off(true);
    LS_EQ_INT(s_glass, 0);
    display_ctl_activity();
    LS_EQ_INT(s_glass, on);
    LS_CHECK(!display_ctl_off());
}

LS_CASE(a_wake_the_panel_refused_is_written_again)
{
    lit();
    const int on = s_glass;
    const unsigned failed = display_ctl_write_failures();
    display_ctl_set_off(true);
    LS_EQ_INT(s_glass, 0);
    s_fail_next = 1;                /* the wake's one write does not land */
    display_ctl_activity();
    LS_EQ_INT(s_glass, 0);
    LS_CHECK(!display_ctl_off());   /* the policy believes it is lit */
    ticks(2);
    LS_EQ_INT(s_glass, on);         /* and the next tick makes it so */
    LS_EQ_INT((int)(display_ctl_write_failures() - failed), 1);
}

LS_CASE(a_panel_that_keeps_refusing_is_retried_every_tick_not_forgotten)
{
    lit();
    const int on = s_glass;
    display_ctl_set_off(true);
    s_fail_next = 5;
    display_ctl_activity();
    ticks(3);
    LS_EQ_INT(s_glass, 0);          /* still refusing */
    ticks(5);
    LS_EQ_INT(s_glass, on);
}

LS_CASE(going_dark_the_panel_refused_is_written_again)
{
    lit();
    s_fail_next = 1;
    display_ctl_set_off(true);
    LS_CHECK(s_glass > 0);          /* the write did not land */
    ticks(2);
    LS_EQ_INT(s_glass, 0);
}

LS_CASE(a_steady_screen_writes_nothing)
{
    lit();
    const int before = s_writes;
    ticks(5);
    LS_EQ_INT(s_writes, before);
}
