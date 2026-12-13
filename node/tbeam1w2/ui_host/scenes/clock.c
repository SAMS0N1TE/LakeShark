/* CLOCK's host scenes (app_render.py clock) */
#include "napp.h"
#include "app_host.h"

void scene(void)
{
    host_set_ms(10000);
    host_no_utc();
    host_gps(false, 0, 7, 0, 0);
    host_shot("01_flip_no_time");
    host_key(UI_RIGHT); host_shot("02_data_no_time"); host_key(UI_LEFT);
    /* the GPS's first time: every flap flips in from its dash */
    host_utc(2026, 12, 12, 0, 59, 51, 100, true);
    host_gps(true, 9, 13, 26.64, -81.87);
    host_run("03_time_arrives", 1600, 33);
    host_set_ms(host_ms() + 4000);
    host_shot("04_flip");
    /* 19:59:59 -> 20:00:00 local */
    host_set_ms(host_ms() + 3000);
    host_run("05_minute_rolls", 1500, 33);
    host_shot("06_flip_after");
    host_key(UI_RIGHT); host_shot("07_data");
    host_key(UI_LEFT);
    host_key(UI_UP); host_set_ms(host_ms() + 1000); host_run("08_to_utc", 700, 33); host_shot("09_flip_utc");
    host_key(UI_DOWN);
    host_key(UI_CFG); host_shot("10_config"); host_key(UI_BACK);
    host_cmd("");
}
