/* UPDATE: updates over WiFi, an app of its own in SYSTEM. The page is
   ls_update_view; Settings > DEVICE > Update opens this app too. */

#include "../../ls_app.h"
#include "esp_attr.h"
#include <stdio.h>

EXT_RAM_BSS_ATTR static char s_hint[96];
#include "../../ls_tui_screen.h"
#include "../../ls_update_view.h"
#include "../../ls_slide.h"
#include "../../ls_value.h"
#include "scr_sq_kit.h"

static void enter(void) { ls_update_view_enter(); }

static void draw(tui_surface *sf, tui_rect a)
{
    if (ls_tui_is_square() && sq_no_wifi_module()) {
        ls_val_t v;
        char run[48] = "";
        if (ls_value_read("ota.running", &v, NULL)) snprintf(run, sizeof(run), "%.28s", v.s);
        const char *const rows[][2] = { { "RUNNING", run }, { "BUILT", __DATE__ }, { "NEW ONES", "over USB for now" } };
        sq_no_wifi_page(sf, a, rows, 3);
        s_hint[0] = 0;
        return;
    }
    ls_update_view_draw(sf, a);
    snprintf(s_hint, sizeof(s_hint), "%s", ls_update_view_hint());
}

/* Only ENTER is the page's; ESC (HOME) and the F-keys go on to the router. */
static bool key(ls_tk_t k, char ch) { return ls_update_view_key(k, ch); }

static bool touch(int col, int row)
{
    if (ls_update_view_touch(col, row)) {                 /* BACK */
        const ls_app_t *home = ls_app_by_id("home");
        ls_tui_screen_show(home ? ls_tui_screen_index_of(home->screen) : 0);
    }
    return true;
}

const ls_tui_screen_t ls_scr_update = {
    .name  = "UPDATE",
    .hint  = s_hint,
    .enter = enter,
    .leave = NULL,
    .draw  = draw,
    .key   = key,
    .touch = touch,
};
