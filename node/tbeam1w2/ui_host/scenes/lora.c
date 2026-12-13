/* LORA SNIFF host scenes: frames put straight into the app's table */
#include "napp.h"
#include "app_host.h"

void scene(void)
{
    host_set_ms(200000);
    host_shot("01_rain_stopped");
    host_radio(true);
    host_cmd("");
    host_shot("02_rain_listening");
    host_cmd("stop");
}
