/* The pin map on the board: NVS copy, /node/pins.txt, the console, the
 * I2C buses. Rules and file format: pins_core.c.
 *
 * Where it comes from: at boot the NVS copy (or the defaults); once the card
 * is mounted, /node/pins.txt wins when it parses and passes the rules, and is
 * written from the map when it is not there. A change from SETTINGS > PINS or
 * `pins set` is used at once and saved to both when the radio is idle (NVS
 * writes stall the flash cache, the card shares the radio's bus). I2C pins
 * apply at the next boot: the buses and their devices are set up once. */
#include "node.h"
#include "node_pins.h"
#include "node_sd.h"
#include "node_ui.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs.h"

#define PINS_FILE "/sd/node/pins.txt"

static int8_t map[PR_N], boot_map[PR_N];
static volatile uint32_t gen = 1;
static bool dirty_nvs, dirty_sd;
static uint32_t dirty_t, idle_t;
static SemaphoreHandle_t mu;
static i2c_master_bus_handle_t oled_bus, port1_bus;
static int port1_sda = -1, port1_scl = -1;

static void lock(void) { if(mu) xSemaphoreTake(mu, portMAX_DELAY); }
static void unlock(void) { if(mu) xSemaphoreGive(mu); }

int pins_get(int r) { return r >= 0 && r < PR_N ? map[r] : -1; }
const int8_t *pins_map(void) { return map; }
uint32_t pins_gen(void) { return gen; }
bool pins_boot_bus_uses(int pin)
{
    return pin >= 0 && (pin == port1_sda || pin == port1_scl ||
                        pin == boot_map[PR_STICK_SDA] || pin == boot_map[PR_STICK_SCL] ||
                        pin == boot_map[PR_I2C_SDA] || pin == boot_map[PR_I2C_SCL]);
}
bool pins_i2c_changed(void)
{
    static const int R[4] = {PR_STICK_SDA, PR_STICK_SCL, PR_I2C_SDA, PR_I2C_SCL};
    for(int i = 0; i < 4; i++) if(map[R[i]] != boot_map[R[i]]) return true;
    return false;
}

static bool nvs_text(char *out, size_t n)
{
    nvs_handle_t h;
    if(nvs_open("node", NVS_READONLY, &h)) return false;
    size_t len = n;
    const bool ok = nvs_get_str(h, "pins", out, &len) == ESP_OK;
    nvs_close(h);
    return ok;
}

static void save_nvs(void)
{
    static char t[PINS_TEXT_MAX];
    lock();
    pins_format(map, t, sizeof(t));
    unlock();
    nvs_handle_t h;
    if(nvs_open("node", NVS_READWRITE, &h)) return;
    nvs_set_str(h, "pins", t);
    nvs_commit(h);
    nvs_close(h);
}

static bool save_sd(void)
{
    if(!sd_mounted() || job_current() != JOB_IDLE) return false;
    static char t[PINS_TEXT_MAX];
    lock();
    const int n = pins_format(map, t, sizeof(t));
    unlock();
    FILE *f = fopen(PINS_FILE, "wb");
    if(!f) return false;
    const bool ok = fwrite(t, 1, (size_t)n, f) == (size_t)n;
    fclose(f);
    return ok;
}

void pins_init(void)
{
    mu = xSemaphoreCreateMutex();
    pins_defaults(map);
    static char t[PINS_TEXT_MAX];
    if(nvs_text(t, sizeof(t))) {
        int8_t m[PR_N];
        char why[PINS_ERR_MAX];
        pins_defaults(m);
        int unk = 0;
        if(!pins_parse(t, m, why, sizeof(why), &unk) && !pins_check(m, why, sizeof(why))) memcpy(map, m, sizeof(map));
        else printf("pins: NVS copy refused (%s): the defaults\n", why);
    }
    memcpy(boot_map, map, sizeof(map));
}

int pins_set_map(const int8_t m[PR_N], char *why, unsigned n)
{
    if(pins_check(m, why, n)) return -1;
    lock();
    const bool same = !memcmp(map, m, sizeof(map));
    memcpy(map, m, sizeof(map));
    unlock();
    if(!same) {
        gen++;
        dirty_nvs = dirty_sd = true;
        dirty_t = (uint32_t)(esp_timer_get_time() / 1000);
    }
    return 0;
}

void pins_sd_sync(void)
{
    if(!sd_mounted() || job_current() != JOB_IDLE) return;
    FILE *f = fopen(PINS_FILE, "rb");
    if(!f) {
        if(save_sd()) node_emit("PINS wrote /node/pins.txt from the map");
        return;
    }
    static char t[PINS_TEXT_MAX];
    const size_t n = fread(t, 1, sizeof(t) - 1, f);
    fclose(f);
    t[n] = 0;
    int8_t m[PR_N];
    char why[PINS_ERR_MAX] = "";
    pins_defaults(m);
    int unk = 0;
    if(pins_parse(t, m, why, sizeof(why), &unk) || pins_check(m, why, sizeof(why))) {
        node_emit("ER pins.txt: %s (kept the map from NVS)", why);
        ui_log("PINS.TXT REFUSED");
        return;
    }
    if(unk) node_emit("PINS pins.txt: %d role%s this firmware does not know, skipped", unk, unk == 1 ? "" : "s");
    if(!memcmp(m, map, sizeof(m))) return;
    pins_set_map(m, why, sizeof(why));
    dirty_sd = false;   /* the card has it */
    node_emit("PINS from /node/pins.txt%s", pins_i2c_changed() ? " (I2C pins at the next boot)" : "");
}

void pins_tick(uint32_t now, bool radio_idle)
{
    if(!radio_idle) { idle_t = 0; return; }
    if(!idle_t) idle_t = now ? now : 1;
    if(!(dirty_nvs || dirty_sd) || now - idle_t < 1000 || now - dirty_t < 500) return;
    if(dirty_nvs) { dirty_nvs = false; save_nvs(); }
    if(dirty_sd) { dirty_sd = false; if(sd_mounted() && !save_sd()) node_emit("ER pins: could not write /node/pins.txt"); }
}

/* ---------------------------------------------------------------- I2C */
void pins_oled_bus(i2c_master_bus_handle_t b) { oled_bus = b; }

i2c_master_bus_handle_t pins_i2c_bus(int bus)
{
    int sda, scl;
    pins_bus(boot_map, bus, &sda, &scl);
    if(sda < 0 || scl < 0) return NULL;
    if(sda == 8 && scl == 9) return oled_bus;
    if(port1_bus && sda == port1_sda && scl == port1_scl) return port1_bus;
    if(port1_bus) return NULL;   /* pins_check allows one bus off IO8/9 */
    const i2c_master_bus_config_t bc = {.i2c_port = 1, .sda_io_num = sda, .scl_io_num = scl, .clk_source = I2C_CLK_SRC_DEFAULT,
                                        .glitch_ignore_cnt = 7, .flags.enable_internal_pullup = true};
    if(i2c_new_master_bus(&bc, &port1_bus) != ESP_OK) { port1_bus = NULL; return NULL; }
    port1_sda = sda;
    port1_scl = scl;
    node_emit("PINS I2C port 1 on SDA IO%d SCL IO%d", sda, scl);
    return port1_bus;
}

/* ---------------------------------------------------------------- console */
static const char *kind_name(int k)
{
    static const char *const N[] = {"adc", "in", "out", "pwm", "io", "sda", "scl", "rx", "tx"};
    return k >= 0 && k < (int)(sizeof(N) / sizeof(N[0])) ? N[k] : "?";
}

static void list(void)
{
    for(int r = 0; r < PR_N; r++) {
        const int p = map[r];
        char pin[8], pos[8] = "-";
        pins_pin_str(p, pin, sizeof(pin));
        if(p >= 0 && pins_p5(p)) snprintf(pos, sizeof(pos), "P5-%d", pins_p5(p));
        node_emit("PN %s %s %s %s%s", PIN_ROLES[r].name, p < 0 ? "off" : pin, pos, kind_name(PIN_ROLES[r].kind),
                  p != boot_map[r] && PIN_ROLES[r].kind >= PK_SDA && PIN_ROLES[r].kind <= PK_SCL ? " reboot" : "");
    }
}

void pins_cmd(int argc, char **argv)
{
    char why[PINS_ERR_MAX] = "";
    int8_t m[PR_N];
    memcpy(m, map, sizeof(m));
    const char *a = argc > 1 ? argv[1] : "";
    if(!*a || !strcmp(a, "ls")) {
        list();
        node_emit("OK pins %d roles%s, file /node/pins.txt", PR_N, pins_i2c_changed() ? ", I2C changes wait for a reboot" : "");
        return;
    }
    if(!strcmp(a, "set") || !strcmp(a, "off")) {
        const bool off = !strcmp(a, "off");
        if(argc < (off ? 3 : 4)) { node_emit("ER pins: pins set ROLE PIN (47, IO47, P5-6, off) | pins off ROLE"); return; }
        const int r = pins_find(argv[2]);
        if(r < 0) { node_emit("ER pins: no role %s (pins lists them)", argv[2]); return; }
        const int p = off ? -1 : pins_parse_pin(argv[3]);
        if(p == -2) { node_emit("ER pins: %s is not a pin", argv[3]); return; }
        m[r] = (int8_t)p;
        char w[PINS_ERR_MAX];
        if(pins_check_role(m, r, p, w, sizeof(w))) { node_emit("ER pins: %s: %s", PIN_ROLES[r].label, w); return; }   /* said from this role's side */
        if(pins_set_map(m, why, sizeof(why))) { node_emit("ER pins: %s", why); return; }
        char pin[8];
        pins_pin_str(p, pin, sizeof(pin));
        node_emit("OK pins set %s %s%s", PIN_ROLES[r].name, pin, pins_i2c_changed() ? " (I2C: at the next boot)" : "");
        return;
    }
    if(!strcmp(a, "default")) {
        pins_defaults(m);
        if(pins_set_map(m, why, sizeof(why))) node_emit("ER pins: %s", why);
        else node_emit("OK pins default");
        return;
    }
    if(!strcmp(a, "load")) {
        if(!sd_mounted()) { node_emit("ER pins load: no SD card"); return; }
        if(job_current() != JOB_IDLE) { node_emit("ER pins load: a radio job has the card's bus"); return; }
        pins_sd_sync();
        node_emit("OK pins load");
        return;
    }
    if(!strcmp(a, "check")) {
        const int bad = pins_check(map, why, sizeof(why));
        if(bad) node_emit("ER pins check: %d: %s", bad, why);
        else node_emit("OK pins check");
        return;
    }
    if(!strcmp(a, "text")) {   /* the pins.txt the node would write, a line each */
        static char t[PINS_TEXT_MAX];
        pins_format(map, t, sizeof(t));
        for(char *l = strtok(t, "\n"); l; l = strtok(NULL, "\n")) node_emit("PT %s", l);
        node_emit("OK pins text");
        return;
    }
    node_emit("ER pins: pins [ls|set ROLE PIN|off ROLE|default|load|check|text]");
}
