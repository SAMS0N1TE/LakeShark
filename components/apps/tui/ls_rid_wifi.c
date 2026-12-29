#include "ls_rid_wifi.h"
#include <stdio.h>
#include <string.h>
#include "ls_rid.h"
#include "ls_lap_capture.h"
#pragma weak ls_lap_capture_own
#pragma weak ls_lap_capture_own_read
#pragma weak ls_lap_capture_own_state
#include "esp_attr.h"
#include "../../../app-sdk/include/lakeshark_app.h"
#include "../../../app-sdk/lib/lap_rid.h"

static bool s_want, s_open, s_home;
static int64_t s_tried;
bool ls_rid_wifi_wanted(void) { return s_want; }
void ls_rid_wifi_want(bool on)
{
    if (s_open && !on) { ls_lap_capture_own(-1); s_open = false; }
    s_want = on;
    s_tried = 0;
}
/* Channel 6 first; a board that is on a network keeps it and listens there. */
static void try_open(int64_t now)
{
    s_tried = now;
    s_home = false;
    s_open = ls_lap_capture_own(6) >= 0;
    int ch;
    if (!s_open && ls_lap_capture_own_state(&ch) == LAP_CAPTURE_LINK_IN_USE) s_open = s_home = ls_lap_capture_own(0) >= 0;
}
void ls_rid_wifi_step(int64_t now, ls_rid_gear_fn check)
{
    if (!s_want || !ls_lap_capture_own) return;
    /* Another app had it: again every 5 s. On its network's channel: a look every 30 s whether it still is on one. A C6
       that cannot is asked again when the user switches it on again. */
    int ch;
    const int state = ls_lap_capture_own_state(&ch);
    const bool again = s_open ? s_home && now - s_tried > 30000000 :
        now - s_tried > 5000000 && (state == LAP_CAPTURE_BUSY || state == LAP_CAPTURE_STOPPED);
    if (!s_tried || again) try_open(now);
    for (int k = 0; s_open && k < 64; k++) {
        uint8_t f[512], ad[LAP_RID_AD];
        lap_rid_t r;
        int rssi;
        const int n = ls_lap_capture_own_read(f, sizeof(f), &rssi);
        if (n == LAP_IO_ECLOSED) { s_open = false; s_tried = 0; }
        if (n < 0) break;
        if (!lap_rid_frame(f, (size_t)n, &r)) { if(check)check(f, (size_t)n, rssi, now); continue; }
        uint8_t mac[6];
        for (int i = 0; i < 6; i++) mac[i] = r.mac[5 - i];      /* the table keeps them as Bluetooth sends them */
        (void)ls_rid_advert(mac, LS_RID_WIFI, rssi, ad, lap_rid_ad(&r, ad, sizeof(ad)), now);
    }
}
ls_rid_wifi_t ls_rid_wifi_state(int *channel)
{
    *channel = 0;
    if (!ls_lap_capture_own) return LS_RID_WIFI_NONE;
    const int why = ls_lap_capture_own_state(channel);
    if (!s_want) return LS_RID_WIFI_OFF;
    /* Open, and yet the C6 may have refused since. */
    if (why == LAP_CAPTURE_NO_TRANSPORT) return LS_RID_WIFI_OLD_C6;
    if (why == LAP_CAPTURE_BUSY) return LS_RID_WIFI_BUSY;
    if (!s_open || why == LAP_CAPTURE_NO_RADIO) return LS_RID_WIFI_NONE;
    return s_home ? LS_RID_WIFI_HOME : LS_RID_WIFI_ON;
}
