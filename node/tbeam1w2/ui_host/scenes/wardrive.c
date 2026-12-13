/* WARDRIVE app host scenes (app_render.py wardrive): the node's own WF / BL /
 * DT lines, as a short drive past a few houses would give them */
#include "napp.h"
#include "app_host.h"

static const char *const LINES[] = {
    "WF a4:2b:b0:11:20:01 -61 6 wpa2 HOMEWIFI-5521",
    "WF 3c:84:6a:02:44:10 -72 1 wpa2/3 NETGEAR38",
    "WF b0:be:76:9a:01:02 -80 11 wpa2 xfinitywifi",
    "BL 5a:11:22:33:44:55 1 -70 apple -",
    "WF 70:3a:cb:00:11:22 -66 6 open Starbucks WiFi",
    "WF 18:e8:29:aa:bb:cc -74 11 wpa2 ATT8sK2",
    "BL 00:1a:7d:da:71:13 0 -58 - JBL Flip 5",
    "WF 90:9a:4a:10:10:10 -83 1 wpa2 <hidden>",
    "WF 44:d9:e7:55:66:77 -69 6 wpa2 TP-Link_7781",
    "DT tracker 7c:11:aa:22:bb:33 findmy seen=12m n=9 rssi=-64",
    "WF 98:da:c4:01:02:03 -77 3 wpa2 SpectrumSetup-A1",
    "BL 7c:11:aa:22:bb:33 1 -64 findmy -",
};

void scene(void)
{
    host_set_ms(20000);
    host_job(0);
    host_shot("01_sky_off");
    host_job(0x100);
    host_gps(true, 9, 14, 26.640123, -81.871456);
    for(unsigned i = 0; i < sizeof(LINES) / sizeof(LINES[0]); i++) {
        host_line(LINES[i]);
        host_run(i == 8 ? "02_new_ap" : "", 700, 40);
    }
    host_shot("03_sky");
    host_key(UI_RIGHT);
    host_shot("04_wifi");
    host_key(UI_RIGHT);
    host_shot("05_ble");
    host_key(UI_RIGHT);
    host_shot("06_stats");
    host_cmd("");
}
