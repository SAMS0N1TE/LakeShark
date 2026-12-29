#include "ls_rid_wifi.h"
#include <stdio.h>
#include <string.h>
#include "ls_drone_wide.h"
#include "ls_lap_capture.h"
#pragma weak ls_lap_capture_own_state
#include "ls_sigs.h"
#include "esp_attr.h"
#include "../../../app-sdk/include/lakeshark_app.h"

static EXT_RAM_BSS_ATTR ls_drone_watch_entry_t s_gear[LS_RID_GEAR];
static uint32_t s_plain[32], s_plain_at;        /* senders the table does not know, so as not to ask it at every beacon */

/* A frame the sender gives its name in, or any other: only the address and the name count. */
void ls_rid_wifi_check_gear(const uint8_t *f, size_t n, int rssi, int64_t now)
{
    /* Only announcements have a sender we can classify as maker gear.
       A phone can ask about a drone network without being one. */
    if (n < 36 || (f[0] != 0x80 && f[0] != 0x50) || (f[1] & 0x43)) return;
    uint64_t id = 0;
    for (int i = 0; i < 6; i++) id = id << 8 | f[10 + i];
    const uint32_t short_id = (uint32_t)(id ^ id >> 24);
    ls_drone_watch_entry_t *e = NULL, *old = s_gear;
    for (int i = 0; i < LS_RID_GEAR; i++) {
        if (s_gear[i].id == (id | 1ULL << 63)) { e = &s_gear[i]; break; }
        if (s_gear[i].last_us < old->last_us) old = &s_gear[i];
    }
    int channel;
    ls_lap_capture_own_state(&channel);
    if (!e) {
        for (int i = 0; i < 32; i++) if (s_plain[i] == short_id) return;
        wd_obs_t o = { .kind = WD_WIFI, .channel = (uint8_t)channel, .rssi = (int8_t)rssi };
        for (int i = 0; i < 6; i++) o.addr[i] = f[10 + i];
        const uint8_t kind = f[0] >> 4;
        if ((kind == 8 || kind == 5) && n > 38 && !f[36] && f[37] <= 32 && 38u + f[37] <= n)
            for (int i = 0; i < f[37]; i++) o.name[i] = (char)f[38 + i];
        wd_sig_ensure();
        uint16_t tags = 0;
        const uint16_t sig = wd_sig_match(&o, &tags);
        const wd_sig_info_t *who = sig ? wd_sig_at(sig - 1) : NULL;
        if (!who || !(tags & WD_T_DRONE)) { s_plain[s_plain_at++ % 32] = short_id; return; }
        e = old;
        *e = (ls_drone_watch_entry_t){ .id = id | 1ULL << 63, .source = LS_DW_GEAR, .confidence = LS_DW_POSSIBLE, .band_mhz = 2400,
                                       .calibrated = true, .first_us = now, .peak_dbm = -128 };
        snprintf(e->channel, sizeof(e->channel), "%.9s %02X:%02X", who->label, f[14], f[15]);
    }
    e->centre_hz = (uint64_t)(2407 + 5 * channel) * 1000000;
    ls_drone_level(e, (float)rssi, now);
}
int ls_rid_wifi_gear(ls_drone_watch_entry_t *out, int cap, int64_t now)
{
    int n = 0;
    for (int i = 0; i < LS_RID_GEAR && n < cap; i++)
        if (s_gear[i].id && now - s_gear[i].last_us < 60000000) out[n++] = s_gear[i];
    return n;
}
