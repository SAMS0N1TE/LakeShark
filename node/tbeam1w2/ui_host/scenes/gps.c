/* GPS app host scenes (app_render.py gps): a real L76K sky, as lines */
#include "napp.h"
#include "app_host.h"

void scene(void)
{
    host_set_ms(50000);
    host_gps(false, 0, 0, 0, 0);
    host_shot("01_sky_empty");
    host_nmea("GPGSV,3,1,10,02,62,311,38,08,21,045,29,10,48,152,41,12,08,278,17");
    host_nmea("GPGSV,3,2,10,15,33,201,35,18,71,098,44,23,15,330,22,24,40,061,33");
    host_nmea("GPGSV,3,3,10,27,05,120,,32,55,240,40");
    host_nmea("BDGSV,2,1,05,07,44,010,31,10,30,190,28,14,66,260,36,21,12,100,");
    host_nmea("BDGSV,2,2,05,30,25,345,24");
    host_nmea("GNGSA,A,3,02,10,15,18,24,32,,,,,,,1.8,0.9,1.5,1");
    host_nmea("GNGSA,A,3,07,14,,,,,,,,,,,1.8,0.9,1.5,4");
    host_utc(2026, 12, 12, 0, 40, 12, 300, true);
    host_gps(true, 8, 15, 26.640123, -81.871456);
    host_shot("02_sky");
    host_key(UI_RIGHT);
    host_shot("03_data");
    host_cmd("");
}
