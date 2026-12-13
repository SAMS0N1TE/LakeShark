/* PIN DEMO: the board's default map (no led/button/buzzer), then LED IO48,
 * BUTTON IO39 pressed, BUZZER IO42, I2C on the OLED bus with two sensors. */
#include "napp.h"
#include "app_host.h"

void scene(void)
{
    host_pins("i2c_sda", 8);
    host_pins("i2c_scl", 9);
    host_i2c_add(0x3C);
    host_i2c_add(0x48);
    host_shot("pindemo_unmapped");
    host_pins("led", 48);
    host_pins("button", 39);
    host_pins("buzzer", 42);
    host_level_set(39, 1);
    host_cmd("scan");
    host_shot("pindemo_mapped");
    host_key(UI_OK);           /* LED on */
    host_level_set(39, 0);     /* button pressed (pull-up) */
    host_shot("pindemo_led_on_pressed");
    host_key(UI_DOWN);
    host_key(UI_DOWN);
    host_key(UI_DOWN);
    host_shot("pindemo_i2c");
    host_cmd("pins");
}
