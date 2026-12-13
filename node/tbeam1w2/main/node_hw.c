/* The board's own small parts: the LED (GPIO18), the fan header (GPIO41)
 * and the GNSS PPS line (GPIO7).
 *
 * LED: the firmware never drove GPIO18 before, so the pin floated and the
 * LED flickered from stray charge. Now it is always driven:
 *   OFF  dark
 *   RF   a 40 ms blip when something happens (a burst, a key-up, a new AP or
 *        device, a command from the P4); the default
 *   ON   lit
 * Fan: AUTO runs it while the PA is hot (on at 50 C, off at 42 C; the PA
 * thermistor is read at most every 30 s), ON / OFF force it.
 * PPS: an edge interrupt stamps each pulse; locked while pulses keep coming
 * about a second apart. Modes live in NVS ("node": "led", "fan"). */
#include "node.h"
#include "node_cfg.h"
#include "node_pins.h"
#include "node_sound.h"
#include "watch_core.h"
#include "driver/gpio.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include <string.h>
#include <stdlib.h>

#define PIN_LED 18
#define PIN_FAN 41
#define PIN_PPS 7

static int led_mode = HW_LED_RF, fan_mode = HW_FAN_AUTO;
static bool fan_is_on;
static volatile uint64_t pps_us, pps_prev_us;
static volatile uint32_t pps_n;
static unsigned watch_pattern;
static unsigned pending_sound;
static bool probing;

void hw_sound_pause(bool pause) { __atomic_store_n(&probing, pause, __ATOMIC_RELEASE); }

void hw_sound_event(enum sound_event event)
{
    if((unsigned)event >= SOUND_EVENTS) return;
    if((event == SOUND_STOP || event == SOUND_START) && !(cfg_sound() & SOUND_CLICKS)) return;
    __atomic_fetch_or(&pending_sound, 1u << event, __ATOMIC_RELAXED);
}

const char *hw_sound_test(void)
{
    const int pin = pins_get(PR_BUZZER);
    if(pin < 0) return "SET PIN IN PINS";
    if(pins_boot_bus_uses(pin)) return "PIN NEEDS REBOOT";
    if(cfg_watch() & WATCH_QUIET) return "QUIET MODE ON";
    if(!sound_duty(cfg_sound())) return "VOLUME OFF";
    hw_sound_event(SOUND_TEST);
    return NULL;
}

void hw_watch_alert(unsigned kind, bool quiet)
{
    __atomic_store_n(&watch_pattern, kind | (quiet ? WATCH_QUIET : 0), __ATOMIC_RELEASE);
    if(!quiet) hw_sound_event(kind == WATCH_FLOCK ? SOUND_FLOCK :
                             kind == WATCH_POLICE ? SOUND_POLICE : SOUND_TRACKER);
}

static const char *const LED_N[] = {"OFF", "RF", "ON"};
static const char *const FAN_N[] = {"AUTO", "ON", "OFF"};
const char *hw_led_name(int m) { return m >= 0 && m < 3 ? LED_N[m] : "?"; }
const char *hw_fan_name(int m) { return m >= 0 && m < 3 ? FAN_N[m] : "?"; }
int hw_led_mode(void) { return led_mode; }
int hw_fan_mode(void) { return fan_mode; }
bool hw_fan_on(void) { return fan_is_on; }

static void save(const char *key, int v)
{
    nvs_handle_t h;
    if(nvs_open("node", NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_u8(h, key, (uint8_t)v);
    nvs_commit(h);
    nvs_close(h);
}
static int load(const char *key, int def, int max)
{
    nvs_handle_t h;
    uint8_t v = (uint8_t)def;
    if(nvs_open("node", NVS_READONLY, &h) == ESP_OK) { nvs_get_u8(h, key, &v); nvs_close(h); }
    return v <= max ? v : def;
}
void hw_set_led(int m) { led_mode = ((m % 3) + 3) % 3; save("led", led_mode); }
void hw_set_fan(int m) { fan_mode = ((m % 3) + 3) % 3; save("fan", fan_mode); }

/* PPS */
static void IRAM_ATTR pps_isr(void *arg)
{
    (void)arg;
    pps_prev_us = pps_us;
    pps_us = (uint64_t)esp_timer_get_time();
    pps_n++;
}
uint32_t hw_pps_count(void) { return pps_n; }
uint64_t hw_pps_us(void) { return pps_us; }
bool hw_pps_locked(void)
{
    const uint64_t now = (uint64_t)esp_timer_get_time(), a = pps_us, b = pps_prev_us;
    if(!a || !b || now - a > 1500000u) return false;
    const uint64_t d = a - b;
    return d > 900000u && d < 1100000u;
}

/* what counts as "something happened" for the RF blip */
static uint32_t activity(void)
{
    uint32_t k = V.events + V.cmds + V.xt_bursts + V.wf_aps + V.bl_devs;
    for(unsigned i = 0; i < V.w_n && i < WATCH_MAX; i++) k += V.w[i].keyups;
    return k;
}

static void hw_task(void *arg)
{
    (void)arg;
    uint32_t last = activity(), blip_until = 0, next_ok = 0;
    uint32_t began = 0;
    unsigned pattern = 0;
    sound_player_t player = {0};
    sound_battery_t battery = {0};
    uint32_t battery_at = 0;
    unsigned last_duty = 0;
    uint16_t last_hz = 0;
    int last_pin = -1;
    bool last_active = false;
    for(;;) {
        const uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
        const uint32_t a = activity();
        if(a != last) {
            last = a;
            if((int32_t)(now - next_ok) >= 0) { blip_until = now + 40; next_ok = now + 150; }
        }
        const unsigned pending = __atomic_exchange_n(&watch_pattern, 0, __ATOMIC_ACQ_REL);
        if(pending) { began = now; pattern = pending; }
        const unsigned kind = pattern & WATCH_ALERTS;
        const unsigned period = kind == WATCH_FLOCK ? 240 : kind == WATCH_POLICE ? 180 : 160;
        const unsigned beats = kind == WATCH_FLOCK ? 1 : kind == WATCH_POLICE ? 2 : 3;
        const bool alert = pattern && now - began < beats * period;
        const bool pulse = alert && (now - began) % period < (kind == WATCH_FLOCK ? 180 : 80);
        if(now - battery_at >= 10000) {
            battery_at = now;
            if(sound_battery_sample(&battery, node_battery_v())) hw_sound_event(SOUND_BATTERY);
        }
        bool sound_led;
        const unsigned pending_notes = __atomic_exchange_n(&pending_sound, 0, __ATOMIC_RELAXED);
        const uint16_t note = sound_frame(&player, pending_notes, now, &sound_led);
        const unsigned cfg = cfg_sound();
        const unsigned duty = cfg_watch() & WATCH_QUIET ? 0 : sound_duty(cfg);
        const bool active = (cfg & SOUND_ACTIVE) != 0;
        int pin = pins_get(PR_BUZZER);
        if(pins_boot_bus_uses(pin)) pin = -1;
        const uint16_t hz = !duty || pin < 0 ? 0 : active && note ? 1 : note;
        if(!__atomic_load_n(&probing, __ATOMIC_ACQUIRE) &&
           (hz != last_hz || pin != last_pin || active != last_active || duty != last_duty)) {
            hw_buzzer_output(pin, active, hz, duty);
            last_hz = hz;
            last_pin = pin;
            last_active = active;
            last_duty = duty;
        }
        const bool lit = alert ? pulse : sound_led || led_mode == HW_LED_ON ||
                         (led_mode == HW_LED_RF && (int32_t)(blip_until - now) > 0);
        gpio_set_level(PIN_LED, lit);
        bool fan = fan_is_on;
        if(fan_mode == HW_FAN_ON) fan = true;
        else if(fan_mode == HW_FAN_OFF) fan = false;
        else {
            const float c = node_pa_c();
            if(c == c) fan = fan_is_on ? c > 42.0f : c >= 50.0f;
        }
        if(fan != fan_is_on) { fan_is_on = fan; gpio_set_level(PIN_FAN, fan); }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

void hw_init(void)
{
    led_mode = load("led", HW_LED_RF, 2);
    fan_mode = load("fan", HW_FAN_AUTO, 2);
    gpio_config(&(gpio_config_t){.pin_bit_mask = (1ULL << PIN_LED) | (1ULL << PIN_FAN), .mode = GPIO_MODE_OUTPUT});
    gpio_set_level(PIN_LED, 0);
    gpio_set_level(PIN_FAN, 0);
    gpio_config(&(gpio_config_t){.pin_bit_mask = 1ULL << PIN_PPS, .mode = GPIO_MODE_INPUT, .intr_type = GPIO_INTR_POSEDGE});
    gpio_install_isr_service(0);   /* ESP_ERR_INVALID_STATE: another part installed it, fine */
    gpio_isr_handler_add(PIN_PPS, pps_isr, NULL);
    xTaskCreatePinnedToCore(hw_task, "node_hw", 2560, NULL, 2, NULL, 0);
}

/* console: led [off|rf|on]  fan [auto|on|off] */
void hw_cmd(int argc, char **argv)
{
    const bool led = !strcmp(argv[0], "led");
    if(argc > 1) {
        const char *const *n = led ? LED_N : FAN_N;
        int m = -1;
        for(int i = 0; i < 3; i++) if(!strcasecmp(argv[1], n[i])) m = i;
        if(m < 0) { node_emit(led ? "ER led off|rf|on" : "ER fan auto|on|off"); return; }
        if(led) hw_set_led(m); else hw_set_fan(m);
    }
    if(led) node_emit("OK led %s", hw_led_name(led_mode));
    else node_emit("OK fan %s %s pa=%.1f", hw_fan_name(fan_mode), fan_is_on ? "running" : "stopped", node_pa_c());
}
