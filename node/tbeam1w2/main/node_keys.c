/* TK21 keys: the button ladder on IO2 and the stick press on IO47.
 *
 * The ladder is read through node_main.c's ADC1 unit (node_adc1()), since
 * ADC1 can only be opened once; this file adds channel 1 and its own
 * calibration. The decode is tk21.c's: 8 samples averaged, mV through the
 * curve fit, the six thresholds, and a key counts once two polls agree.
 *
 * The buttons and KEY never touch I2C, so they work through RF HOLD. The
 * stick does: it is an ADS1115 on the OLED bus, read only while the bus may
 * talk. One conversion runs between polls (860 SPS, 1.2 ms), A0 and A1 in
 * turn, so a poll is one short read and one short write.
 *
 * An unwired IO2 floats, so the keys stay off until a TK21 is seen: with the
 * internal pull-up on for a moment, a floating pin reads full scale and the
 * TK21's ladder pulls it well below. KEY gets the internal pull-down (the
 * TK21 has its own 10k), so it reads 0 when nothing is there. */
#include "node.h"
#include "node_keys.h"
#include <stdio.h>
#include <stdlib.h>
#include <ctype.h>
#include <string.h>
#include "driver/gpio.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "node_pins.h"

/* The pins come from the pin map (node_pins.c, SETTINGS > PINS): keys_btns
 * (IO2 by default, an ADC1 pin) and keys_press (IO47). The stick's ADS1115
 * is on the stick_sda / stick_scl bus (the OLED's, IO8 / IO9, by default). */
static int pin_btns = -1, pin_key = -1;
static adc_channel_t btn_ch;
static uint32_t pins_seen;
#define LONG_MS 600

static adc_oneshot_unit_handle_t adc;
static adc_cali_handle_t cal;
static bool setup, present;
static uint32_t next_look;
static uint8_t held, candidate, stable;
static uint32_t tl_since[3];           /* MENU, ALT, the stick press went down at, for the long press */
static bool tl_long[3];
static uint32_t dp_rep;                /* d-pad: when a held direction repeats */
static uint8_t dp_consumed;
/* the last reading, for the keys command */
static volatile int last_mv = -1, last_key, last_look_mv = -1;
static volatile uint8_t last_held;

/* ---- stick: ADS1115, +-4.096 V range (125 uV a count). 0x48 with the
 * ADDR pad open (as shipped), 0x49 with it shorted; either is found. */
static i2c_master_bus_handle_t bus;
static uint8_t ads_addr;
static i2c_master_dev_handle_t ads;
static uint32_t ads_next;
static int ads_ch = -1;                  /* the channel converting now */
static int st_rest[2] = {-1, -1};        /* mV with the stick let go */
static int st_last[2], st_still[2];      /* finding the rest: 4 readings in a row within 40 mV, mid-range */
static uint32_t ads_t;                   /* ms the running conversion started */
static int st_dir[2];
static bool st_consumed[2];
static uint32_t st_rep[2];
/* The stick's real throw, learned: the most it has leaned from rest, per
 * axis. It starts at 1.2 V and grows to what the stick really does (about
 * 1.6 V on the TK21); with a fixed 0.9 V, half throw came at a quarter lean. */
static int st_span[2] = {1200, 1200};
static int st_hits[2];
/* how far it leans to step, and back under to let go: % of the throw */
static const uint8_t SENS_ON[3] = {82, 70, 55}, SENS_OFF[3] = {45, 38, 30};
static int sens = 1;                       /* 0 low, 1 mid, 2 high; kept in NVS */
static bool sens_loaded;
static volatile int last_st[2] = {-1, -1};

void keys_bus(i2c_master_bus_handle_t b) { bus = b; }

static void ads_start(int ch)
{
    /* single shot, AINch vs GND, +-4.096 V, 860 SPS, comparator off */
    const uint8_t w[3] = {0x01, (uint8_t)(ch ? 0xD3 : 0xC3), 0xE3};
    ads_ch = i2c_master_transmit(ads, w, 3, 20) == ESP_OK ? ch : -1;
    ads_t = (uint32_t)(esp_timer_get_time() / 1000);
}

static void sens_load(void)
{
    if(sens_loaded) return;
    sens_loaded = true;
    nvs_handle_t h;
    uint8_t v;
    if(!nvs_open("node", NVS_READONLY, &h)) {
        if(!nvs_get_u8(h, "stk_sens", &v) && v < 3) sens = v;
        nvs_close(h);
    }
}
int keys_sens(void) { sens_load(); return sens; }
void keys_set_sens(int s)
{
    sens_load();
    sens = s < 0 ? 0 : s > 2 ? 2 : s;
    nvs_handle_t h;
    if(nvs_open("node", NVS_READWRITE, &h)) return;
    nvs_set_u8(h, "stk_sens", (uint8_t)sens);
    nvs_commit(h);
    nvs_close(h);
}
const char *keys_sens_name(int s) { static const char *const N[3] = {"LOW", "MID", "HIGH"}; return N[s < 0 ? 0 : s > 2 ? 2 : s]; }

/* % of the learned throw this axis leans now */
static int lean(int a)
{
    if(st_rest[a] < 0 || last_st[a] < 0) return 0;
    return (last_st[a] - st_rest[a]) * 100 / st_span[a];
}

/* Past the sensitivity's lean (70 % at MID) for two reads in a row: one step,
 * then a repeat after 600 ms, every 260 ms after. Back under 38 % lets go.
 * Only the axis that leans most steps, so a diagonal never moves two ways. */
static int axis(int a, int mv, uint32_t now)
{
    const int dev = abs(mv - st_rest[a]);
    if(dev > st_span[a]) st_span[a] = dev > 1700 ? 1700 : dev;
    const int d = lean(a), ad = abs(d);
    if(ad < SENS_OFF[sens]) { st_dir[a] = 0; st_hits[a] = 0; st_consumed[a] = false; return KE_NONE; }
    if(st_consumed[a]) return KE_NONE;
    const int dir = d >= SENS_ON[sens] ? 1 : d <= -(int)SENS_ON[sens] ? -1 : 0;
    if(!dir) { st_hits[a] = 0; return KE_NONE; }
    if(ad < abs(lean(!a))) return KE_NONE;
    if(dir != st_dir[a]) {
        if(++st_hits[a] < 2) return KE_NONE;
        st_hits[a] = 0; st_dir[a] = dir; st_rep[a] = now + 600;
    } else if((int32_t)(now - st_rep[a]) >= 0) st_rep[a] = now + 260;
    else return KE_NONE;
    /* the stick sits a quarter turn round in the case: X is up / down, Y left / right.
     * Y rises to the RIGHT on the TK21. keys_stick() below takes the same sign. */
    if(a == 0) return dir > 0 ? KE_STICK_D : KE_STICK_U;
    return dir > 0 ? KE_STICK_R : KE_STICK_L;
}

static int stick_poll(uint32_t now, bool bus_free)
{
    static bool bus_looked;
    if(!bus_looked && bus) { bus_looked = true; bus = pins_i2c_bus(PB_STICK); }   /* the OLED's bus, port 1, or none */
    if(!bus || !bus_free) return KE_NONE;
    sens_load();
    if(!ads) {
        if((int32_t)(now - ads_next) < 0) return KE_NONE;
        ads_next = now + 5000;
        uint8_t a = 0x48;
        if(i2c_master_probe(bus, a, 20) != ESP_OK && i2c_master_probe(bus, ++a, 20) != ESP_OK) return KE_NONE;
        const i2c_device_config_t dc = {.dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = a,
                                        .scl_speed_hz = 400000};
        if(i2c_master_bus_add_device(bus, &dc, &ads) != ESP_OK) { ads = NULL; return KE_NONE; }
        ads_addr = a;
        node_emit("KEYS ADS1115 found at 0x%02X", a);
        ads_start(0);
        return KE_NONE;
    }
    /* A conversion takes 1.2 ms. Two polls back to back would read the old
     * channel's result (X and Y traded values, and the rest came out wrong). */
    if(now - ads_t < 8) return KE_NONE;
    int ev = KE_NONE;
    const int ch = ads_ch;
    if(ch >= 0) {
        const uint8_t reg = 0x00;
        uint8_t d[2];
        if(i2c_master_transmit_receive(ads, &reg, 1, d, 2, 20) == ESP_OK) {
            const int mv = (int16_t)((d[0] << 8) | d[1]) / 8;
            last_st[ch] = mv;
            if(st_rest[ch] < 0) {
                /* the rest: wait until the stick sits still near the middle */
                if(mv > 800 && mv < 2500 && abs(mv - st_last[ch]) < 40) { if(++st_still[ch] >= 4) st_rest[ch] = mv; }
                else st_still[ch] = 0;
                st_last[ch] = mv;
            } else {
                ev = axis(ch, mv, now);
                if(abs(mv - st_rest[ch]) < 60) st_rest[ch] += (mv - st_rest[ch]) / 8;   /* follow slow drift */
            }
        }
    }
    ads_start(ch == 0 ? 1 : 0);
    return ev;
}

/* the pin map changed: let go of the old pins, set the new ones up on the next poll */
static void pins_follow(void)
{
    const uint32_t g = pins_gen();
    if(g == pins_seen) return;
    pins_seen = g;
    const int nb = pins_get(PR_KEYS_BTNS), nk = pins_get(PR_KEYS_PRESS);
    if(nb == pin_btns && nk == pin_key && setup) return;
    if(setup && pin_key >= 0 && pin_key != nk) gpio_reset_pin(pin_key);
    if(cal) { adc_cali_delete_scheme_curve_fitting(cal); cal = NULL; }
    pin_btns = nb;
    pin_key = nk;
    setup = present = false;
    adc = NULL;
    held = candidate = stable = 0;
    last_held = 0;
    next_look = 0;
}

static bool open_adc(void)
{
    if(setup) return adc != NULL;
    adc = (adc_oneshot_unit_handle_t)node_adc1();
    if(!adc) return false;
    setup = true;
    adc_unit_t unit;
    if(pin_btns < 0 || adc_oneshot_io_to_channel(pin_btns, &unit, &btn_ch) != ESP_OK || unit != ADC_UNIT_1) { adc = NULL; return false; }
    const adc_oneshot_chan_cfg_t c = {.atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_12};
    if(adc_oneshot_config_channel(adc, btn_ch, &c) != ESP_OK) { adc = NULL; return false; }
    const adc_cali_curve_fitting_config_t cc = {.unit_id = ADC_UNIT_1, .chan = btn_ch,
                                                .atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_12};
    if(adc_cali_create_scheme_curve_fitting(&cc, &cal) != ESP_OK) cal = NULL;
    if(pin_key >= 0)
        gpio_config(&(gpio_config_t){.pin_bit_mask = 1ULL << pin_key, .mode = GPIO_MODE_INPUT,
                                     .pull_down_en = GPIO_PULLDOWN_ENABLE});
    return true;
}
static int key_level(void) { return pin_key >= 0 ? gpio_get_level(pin_key) : 0; }

/* average of n reads, raw counts; -1 if every read failed (the battery read
 * holds the unit for a moment now and then) */
static int read_raw(int n)
{
    int sum = 0, good = 0;
    for(int i = 0; i < n; i++) {
        int r;
        if(adc_oneshot_read(adc, btn_ch, &r) == ESP_OK) { sum += r; good++; }
    }
    return good ? sum / good : -1;
}
static int to_mv(int raw)
{
    int mv;
    if(raw < 0) return -1;
    if(cal && adc_cali_raw_to_voltage(cal, raw, &mv) == ESP_OK) return mv;
    return raw * 3100 / 4095;
}

/* the pull-up test: a floating pin goes to full scale */
static bool look(void)
{
    gpio_pullup_en(pin_btns);
    esp_rom_delay_us(300);
    const int raw = read_raw(4);
    gpio_pullup_dis(pin_btns);
    esp_rom_delay_us(300);
    last_look_mv = to_mv(raw);
    return raw >= 0 && raw < 3900;
}

static uint8_t decode(int mv)
{
    static const int thr[6] = {2475, 1375, 963, 743, 605, 275};
    for(int i = 0; i < 6; i++)
        if(mv >= thr[i]) return (uint8_t)(1u << i);
    return 0;
}

bool keys_present(void) { return present; }
bool keys_stick(float *x, float *y)
{
    if(!ads || st_rest[0] < 0 || st_rest[1] < 0 || last_st[0] < 0 || last_st[1] < 0) return false;
    /* over the learned throw, so a full lean is 1 and half a lean is half */
    float fx = (float)(last_st[1] - st_rest[1]) / (float)st_span[1], fy = (float)(last_st[0] - st_rest[0]) / (float)st_span[0];
    *x = fx > 1 ? 1 : fx < -1 ? -1 : fx;
    *y = fy > 1 ? 1 : fy < -1 ? -1 : fy;
    return true;
}
uint8_t keys_held(void) { return last_held; }

static int ladder_poll(uint32_t now)
{
    if(!open_adc()) return KE_NONE;
    if(!present) {
        if((int32_t)(now - next_look) < 0) { last_mv = to_mv(read_raw(4)); last_key = key_level(); return KE_NONE; }
        next_look = now + 2000;
        present = look();
        if(present) { node_emit("KEYS TK21 found on IO%d", pin_btns); held = candidate = stable = 0; }
        return KE_NONE;
    }
    const int mv = to_mv(read_raw(8));
    uint8_t raw = mv >= 0 ? decode(mv) : (candidate & ~K_PRESS);
    last_key = key_level();
    if(last_key) raw |= K_PRESS;
    last_mv = mv;
    const uint8_t was = held;
    if(raw != candidate) { candidate = raw; stable = 1; }
    else if(stable < 2 && ++stable == 2) held = candidate;
    last_held = held;
    const uint8_t down = held & ~was, up = was & ~held;

    /* MENU, ALT and the stick press: a tap on release, or a long press once at 600 ms */
    static const uint8_t TL[3] = {K_MENU, K_ALT, K_PRESS};
    static const int TAP[3] = {KE_MENU, KE_ALT, KE_OK}, LONG[3] = {KE_MENU_LONG, KE_ALT_LONG, KE_OK_LONG};
    for(int i = 0; i < 3; i++) {
        if(down & TL[i]) { tl_since[i] = now; tl_long[i] = false; }
        if((held & TL[i]) && !tl_long[i] && now - tl_since[i] >= LONG_MS) { tl_long[i] = true; return LONG[i]; }
        if((up & TL[i]) && !tl_long[i]) return TAP[i];
    }
    /* the d-pad cross (case_land_build.py): X up, B down, A left, Y right;
     * held, it repeats after 450 ms and then every 220 ms */
    static const uint8_t DP[4] = {K_X, K_B, K_A, K_Y};
    static const int DE[4] = {KE_UP, KE_DOWN, KE_LEFT, KE_RIGHT};
    dp_consumed &= held;
    for(int i = 0; i < 4; i++) {
        if(dp_consumed & DP[i]) continue;
        if(down & DP[i]) { dp_rep = now + 450; return DE[i]; }
        if((held & DP[i]) && (int32_t)(now - dp_rep) >= 0) { dp_rep = now + 220; return DE[i]; }
    }
    return KE_NONE;
}

static volatile int tapped;   /* keys tap <name>: one event from the console */
static volatile uint32_t poll_t;   /* the OLED task's last poll: keys shows how long ago */
static bool injected;

void keys_consume_press(int event)
{
    if(injected) return;
    static const uint8_t DP[] = {K_X, K_B, K_A, K_Y};
    if(event >= KE_UP && event <= KE_RIGHT) dp_consumed |= DP[event - KE_UP];
    if(event >= KE_STICK_L && event <= KE_STICK_D) st_consumed[event <= KE_STICK_R] = true;
}

int keys_poll(uint32_t now, bool bus_free)
{
    poll_t = now;
    pins_follow();
    injected = tapped != KE_NONE;
    if(injected) { const int e = tapped; tapped = KE_NONE; return e; }
    const int s = stick_poll(now, bus_free);
    const int k = ladder_poll(now);
    return k ? k : s;
}

const char *keys_event_name(int ev)
{
    static const char *const n[] = {"", "UP", "DOWN", "LEFT", "RIGHT", "OK", "MENU", "MENU LONG", "ALT", "ALT LONG",
                                    "STICK LEFT", "STICK RIGHT", "STICK UP", "STICK DOWN", "OK LONG"};
    return ev > 0 && ev < (int)(sizeof(n) / sizeof(n[0])) ? n[ev] : "";
}

/* keys [secs]: what the OLED task last read, 10 times a second (default 5 s).
 * It reads nothing itself, so it never fights the OLED task for the ADC. */
void keys_cmd(int argc, char **argv)
{
    /* keys tap up|down|left|right|ok|ok_long|menu|menu_long|alt|alt_long|stick_left|..: press one, as the TK21 would */
    if(argc > 2 && !strcmp(argv[1], "tap")) {
        for(int e = KE_UP; e <= KE_OK_LONG; e++) {
            char n[16];
            strlcpy(n, keys_event_name(e), sizeof(n));
            for(char *c = n; *c; c++) *c = *c == ' ' ? '_' : (char)tolower((unsigned char)*c);
            if(!strcmp(n, argv[2])) { tapped = e; node_emit("OK keys tap %s", n); return; }
        }
        node_emit("ER keys tap: up down left right ok ok_long menu menu_long alt alt_long stick_left stick_right stick_up stick_down");
        return;
    }
    /* keys sens [low|mid|high]: how far the stick leans to step (kept) */
    if(argc > 1 && !strcmp(argv[1], "sens")) {
        if(argc > 2) {
            for(int i = 0; i < 3; i++) {
                char n[6];
                strlcpy(n, keys_sens_name(i), sizeof(n));
                for(char *c = n; *c; c++) *c = (char)tolower((unsigned char)*c);
                if(!strcmp(n, argv[2])) keys_set_sens(i);
            }
            if(!strcmp(argv[2], "next")) keys_set_sens((keys_sens() + 1) % 3);
        }
        node_emit("OK keys sens %s (steps at %d%% of the throw; throw x %d mV y %d mV)", keys_sens_name(keys_sens()),
                  SENS_ON[keys_sens()], st_span[0], st_span[1]);
        return;
    }
    int secs = argc > 1 ? atoi(argv[1]) : 5;
    if(secs < 1) secs = 1;
    if(secs > 60) secs = 60;
    node_emit("KEYS %s  pull-up test %d mV (floating reads ~3100)", present ? "TK21 found" : "no TK21 yet",
              last_look_mv);
    if(bus) {   /* who answers on the OLED bus: 3C is the OLED, 48/49 the ADS1115 */
        char seen[96] = "";
        for(uint8_t a = 0x08; a < 0x78; a++)
            if(i2c_master_probe(bus, a, 10) == ESP_OK) snprintf(seen + strlen(seen), sizeof(seen) - strlen(seen), " %02X", a);
        node_emit("KEYS i2c:%s", seen[0] ? seen : " nothing answers");
    }
    if(ads) node_emit("KEYS ADS1115 at 0x%02X, stick rest x %d mV y %d mV", ads_addr, st_rest[0], st_rest[1]);
    else node_emit("KEYS no ADS1115 at 0x48 or 0x49 (looked for every 5 s, not during RF HOLD)");
    static const char *const NAMES[7] = {"MENU", "ALT", "A", "X", "Y", "B", "STICK"};
    for(int i = 0; i < secs * 10; i++) {
        char k[40] = "";
        for(int b = 0; b < 7; b++)
            if(last_held & (1u << b)) { if(k[0]) strcat(k, "+"); strcat(k, NAMES[b]); }
        node_emit("KEYS btns %4d mV  key %d  stick %4d %4d mV  held %s  poll %ld ms ago%s", last_mv, last_key, last_st[0],
                  last_st[1], k[0] ? k : "-", (long)((uint32_t)(esp_timer_get_time() / 1000) - poll_t), tapped ? "  tap waiting" : "");
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    node_emit("OK keys");
}
