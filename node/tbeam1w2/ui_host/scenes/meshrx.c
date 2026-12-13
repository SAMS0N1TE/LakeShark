/* MESH RX host scenes (app_render.py meshrx): the MESH job's own lines */
#include "napp.h"
#include "app_host.h"

static const char *const LINES[] = {
    "OK mesh MeshCore 910.5250 sf7 bw62 cr5 sync=12 pre=32",
    "MS C 5a3e91c2 ADVERT rssi=-21 snr=15.0 path=0 len=120 LakeGW",
    "MS C 000000a4 GRPTXT rssi=-96 snr=-4.5 path=2 len=48 ",
    "MS C 7f00b311 ADVERT rssi=-104 snr=-11.2 path=3 len=112 Hilltop",
    "MS C 1b2c3d4e ADVERT rssi=-88 snr=2.5 path=1 len=110 FtMyersRpt",
    "MS C 0000004e TXT rssi=-89 snr=1.8 path=1 len=40 ",
    "MS C 5a3e91c2 ADVERT rssi=-22 snr=14.5 path=0 len=120 LakeGW",
};

void scene(void)
{
    host_set_ms(30000);
    host_job(0);
    host_shot("01_sky_off");
    host_job(4 | 7 << 16);
    for(unsigned i = 0; i < sizeof(LINES) / sizeof(LINES[0]); i++) { host_line(LINES[i]); host_set_ms(host_ms() + 9000); }
    host_shot("02_sky");
    host_key(UI_RIGHT);
    host_shot("03_nodes");
    host_key(UI_RIGHT);
    host_shot("04_log");
    host_cmd("nodes");
    host_cmd("");
}
