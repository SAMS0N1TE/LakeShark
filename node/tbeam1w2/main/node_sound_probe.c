/* USB-only diagnostic: use a jumper to the PCNT input, or route the same
 * LEDC signal to both GPIO pads through the matrix on an unwired board. */
#include "node.h"
#include "node_pins.h"
#include "node_sound.h"
#include "driver/gpio.h"
#include "driver/pulse_cnt.h"
#include "esp_rom_gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdio.h>
#include <string.h>

static bool check_pins(int out, int in)
{
    const int8_t *map = pins_map();
    char why[PINS_ERR_MAX];
    if(out < 0 || in < 0 || out == in || pins_boot_bus_uses(out) || pins_boot_bus_uses(in) ||
       (map[PR_BUZZER] >= 0 && map[PR_BUZZER] != out) ||
       pins_check_role(map, PR_BUZZER, out, why, sizeof(why)) ||
       pins_check_role(map, PR_AUX1, in, why, sizeof(why))) return false;
    for(int i = 0; i < PR_N; i++) if(map[i] == in) return false;
    return true;
}

static int pulses(pcnt_unit_handle_t unit, int out, int in, bool mirror, unsigned hz, unsigned duty)
{
    if(hw_buzzer_output(out, false, hz, duty)) return -1;
    if(mirror) {
        const int signal = hw_buzzer_pwm_signal(out);
        if(signal < 0) return -1;
        gpio_set_direction(in, GPIO_MODE_INPUT_OUTPUT);
        esp_rom_gpio_connect_out_signal(in, signal, false, false);
    }
    int count = -1;
    if(pcnt_unit_clear_count(unit) == ESP_OK && pcnt_unit_start(unit) == ESP_OK) {
        vTaskDelay(pdMS_TO_TICKS(200));
        pcnt_unit_stop(unit);
        pcnt_unit_get_count(unit, &count);
    }
    hw_buzzer_output(out, false, 0, 0);
    return count;
}

void hw_sound_probe(const char *args)
{
    char p[12], q[12], mode[12] = "";
    const int n = sscanf(args, "%11s %11s %11s", p, q, mode);
    const bool mirror = !strcmp(mode, "mirror");
    if(n < 2 || (n == 3 && !mirror)) { puts("ER soundprobe OUT IN [mirror]"); return; }
    const int out = pins_parse_pin(p), in = pins_parse_pin(q);
    if(job_current() != JOB_IDLE || !wd_radio_idle() || !check_pins(out, in)) {
        puts("ER soundprobe needs idle radio and two available pins");
        return;
    }
    hw_sound_pause(true);
    vTaskDelay(pdMS_TO_TICKS(30));
    int a = -1, b = -1, hi = -1, lo = -1;
    pcnt_unit_handle_t unit = NULL;
    pcnt_channel_handle_t channel = NULL;
    const pcnt_unit_config_t u = {.low_limit = -1, .high_limit = 30000};
    const pcnt_chan_config_t c = {.edge_gpio_num = in, .level_gpio_num = -1};
    if(pcnt_new_unit(&u, &unit) == ESP_OK &&
       pcnt_new_channel(unit, &c, &channel) == ESP_OK &&
       pcnt_channel_set_edge_action(channel, PCNT_CHANNEL_EDGE_ACTION_INCREASE, PCNT_CHANNEL_EDGE_ACTION_HOLD) == ESP_OK &&
       pcnt_unit_enable(unit) == ESP_OK) {
        gpio_set_pull_mode(in, GPIO_PULLDOWN_ONLY);
        a = pulses(unit, out, in, mirror, 2000, 250);
        b = pulses(unit, out, in, mirror, 2300, 500);
        pcnt_unit_disable(unit);
        const int read_pin = mirror ? out : in;
        if(!hw_buzzer_output(out, true, 1, 500)) {
            gpio_input_enable(read_pin);
            vTaskDelay(pdMS_TO_TICKS(20));
            hi = gpio_get_level(read_pin);
            hw_buzzer_output(out, true, 0, 0);
            lo = gpio_get_level(read_pin);
        }
    }
    if(channel) pcnt_del_channel(channel);
    if(unit) pcnt_del_unit(unit);
    gpio_reset_pin(in);
    gpio_set_direction(in, GPIO_MODE_DISABLE);
    hw_buzzer_output(-1, false, 0, 0);
    hw_sound_pause(false);
    printf("SOUNDPROBE IO%d IO%d %s 2000Hz/25%%=%d 2300Hz/50%%=%d active_io=%d %d->%d %s\n",
           out, in, mirror ? "MATRIX" : "JUMPER", a, b, mirror ? out : in, hi, lo,
           a >= 380 && a <= 420 && b >= 437 && b <= 483 && hi == 1 && lo == 0 ? "PASS" : "FAIL");
}
