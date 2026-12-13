/* ZIGBEE host scenes (app_render.py zigbee): the MESH job's MS Z lines */
#include "napp.h"
#include "app_host.h"

void scene(void)
{
    host_set_ms(30000);
    host_job(0);
    host_shot("01_hive_off");
    host_cmd("start 15");
    host_job(4 | 12 << 16);
    for(int i = 0; i < 9; i++) { host_line(i % 3 ? "MS Z DATA pan=1A62 src=0 rssi=-71 lqi=180.0 len=45 hdr=4188 12 621A FFFF 0000 0000" : "MS Z ACK seq=18 rssi=-70 len=5"); host_set_ms(host_ms() + 300); }
    host_line("MS Z DATA pan=1A62 src=8F3D rssi=-78 lqi=150.0 len=30 hdr=6188 33 621A 0000 3D8F 0000");
    host_run("02_fill", 400, 30);
    host_cmd("start 20");
    for(int i = 0; i < 3; i++) host_line("MS Z CMD pan=B10C src=1 rssi=-88 lqi=90.0 len=22 hdr=6388 01 0CB1 0000 0100 0000");
    host_run("", 400, 30);
    host_cmd("start 25");
    host_line("MS Z BCN pan=77E0 src=0 rssi=-93 lqi=60.0 len=26 hdr=0080 05 E077 0000 0000 0000");
    host_run("", 400, 30);
    host_shot("03_hive");
    host_key(UI_RIGHT);
    host_shot("04_nets");
    host_key(UI_RIGHT);
    host_shot("05_devs");
    host_cmd("nets");
    host_cmd("");
}
