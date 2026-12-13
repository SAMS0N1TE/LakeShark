/* SH1106 128x64 OLED (I2C 0x3C on GPIO8/9): the panel, the keys and the
 * frame loop. node_ui*.c draw the screens; this file only decides when a
 * frame goes out and sends the pages that changed.
 *
 * Keys: USER (GPIO17) next row, held OK; BOOT (GPIO0) back. The TK21 keys
 * go to ui_phys() as physical keys; the BUTTONS page maps X/B/A/Y, ALT,
 * MENU and the holds to functions (UI.md). The stick and its press are
 * fixed. Jobs and the console switch screens through oled_screen(), which
 * only queues the name: the UI state belongs to the OLED task. */
#include "node.h"
#include "node_ui.h"
#include "node_keys.h"
#include "node_pins.h"
#include "node_pad.h"
#include "node_cfg.h"
#include "nvs.h"
#include "esp_heap_caps.h"
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#define W UI_W
#define H UI_H
#define KEY_USER 17
#define KEY_BOOT 0

static i2c_master_dev_handle_t dev;
static bool ok;
static QueueHandle_t scrq;              /* screen names from other tasks */

/* --------------------------------------------------------------- panel */
static int cmd(const uint8_t *c, unsigned n)
{
    uint8_t b[32];
    b[0] = 0x00;
    memcpy(b + 1, c, n);
    return i2c_master_transmit(dev, b, n + 1, 50);
}

/* Only pages that changed go over I2C. The bus at 400 kHz radiates its
 * harmonics into the LR2021's sub-GHz input (434.000 MHz = 1085 x 400 kHz),
 * and a full frame every 150 ms read as a 30 ms burst five times a second. */
static uint8_t shown[W * H / 8];
static bool shown_ok, panel_off;
static portMUX_TYPE capture_mux = portMUX_INITIALIZER_UNLOCKED;
static bool shown_changing;
static volatile bool live;   /* screen live: keep redrawing on sub-GHz jobs too */
/* `shot rec N`: the next N frames that reach the panel, with their time, kept
 * in PSRAM; `shot dump` sends them. Real frames at the real rate, for
 * pictures of a screen that moves (a flip, a flap, a sweep). */
static uint8_t *rec_buf;
static volatile unsigned rec_n, rec_max;
static void copy_capture(uint8_t *out)
{
    memcpy(out, ok ? shown : ui_fb, W * H / 8);
}

static void rec_frame(void)
{
    const uint32_t t = (uint32_t)(esp_timer_get_time() / 1000);
    portENTER_CRITICAL(&capture_mux);
    if(rec_buf && rec_n < rec_max) {
        uint8_t *f = rec_buf + (size_t)rec_n * (W * H / 8 + 4);
        memcpy(f, &t, 4);
        copy_capture(f + 4);
        rec_n++;
    }
    portEXIT_CRITICAL(&capture_mux);
}
void oled_rec(unsigned n)
{
    if(n > 600) n = 600;
    uint8_t *buf = n ? heap_caps_malloc((size_t)n * (W * H / 8 + 4), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) : NULL;
    portENTER_CRITICAL(&capture_mux);
    uint8_t *old = rec_buf;
    rec_buf = buf;
    rec_n = 0;
    rec_max = buf ? n : 0;
    portEXIT_CRITICAL(&capture_mux);
    free(old);
    node_emit("OK shot rec %u", rec_max);
}
void oled_rec_dump(void)
{
    const unsigned n = rec_n;
    for(unsigned k = 0; k < n; k++) {
        const uint8_t *f = rec_buf + (size_t)k * (W * H / 8 + 4);
        uint32_t t;
        memcpy(&t, f, 4);
        for(unsigned r = 0; r < 16; r++) {
            char hex[129];
            for(unsigned i = 0; i < 64; i++) snprintf(hex + 2 * i, 3, "%02x", f[4 + r * 64 + i]);
            node_emit("FR %u %lu %u %s", k, (unsigned long)t, r, hex);
        }
    }
    node_emit("OK shot dump %u", n);
}

static void flush(void)
{
    if(!ok || panel_off) return;
    portENTER_CRITICAL(&capture_mux);
    shown_changing = true;
    portEXIT_CRITICAL(&capture_mux);
    static uint8_t b[W + 1];
    bool changed = false;
    for(unsigned p = 0; p < 8; p++) {
        if(shown_ok && !memcmp(shown + p * W, ui_fb + p * W, W)) continue;
        const uint8_t c[3] = {(uint8_t)(0xB0 | p), 0x02, 0x10}; /* SH1106: 132 columns, panel starts at 2 */
        if(cmd(c, 3)) return;
        b[0] = 0x40;
        memcpy(b + 1, ui_fb + p * W, W);
        if(i2c_master_transmit(dev, b, sizeof(b), 50)) { shown_ok = false; return; }
        portENTER_CRITICAL(&capture_mux);
        memcpy(shown + p * W, ui_fb + p * W, W);
        portEXIT_CRITICAL(&capture_mux);
        changed = true;
    }
    shown_ok = true;
    portENTER_CRITICAL(&capture_mux);
    shown_changing = false;
    portEXIT_CRITICAL(&capture_mux);
    if(changed) rec_frame();
}

/* --------------------------------------------------------------- API */
void oled_log(const char *line)
{
    if(!strncmp(line, "FB ", 3)) return;   /* a screen grab is not news */
    ui_log(line);
}
/* FB <n> <hex>: the framebuffer in 16 lines of 64 bytes (SH1106 page
 * layout: page n/2, columns (n%2)*64.., bit 0 = top row of the page). */
void oled_dump(void)
{
    static uint8_t copy[W * H / 8];
    portENTER_CRITICAL(&capture_mux);
    const bool ready = !shown_changing;
    if(ready) copy_capture(copy);
    portEXIT_CRITICAL(&capture_mux);
    if(!ready) { node_emit("ER shot frame changing"); return; }
    for(unsigned n = 0; n < 16; n++) {
        char hex[129];
        for(unsigned i = 0; i < 64; i++) snprintf(hex + 2 * i, 3, "%02x", copy[n * 64 + i]);
        node_emit("FB %u %s", n, hex);
    }
}
void oled_note(const char *s) { strlcpy(V.note, s, sizeof(V.note)); }
static volatile int want_contrast = -1;
void oled_contrast(int v) { want_contrast = v < 1 ? 1 : v > 255 ? 255 : v; }

void oled_screen(const char *name)
{
    if(node_cmd_from_app()) return;   /* a job an SD app started: the app keeps the screen */
    /* off: panel dark and the I2C bus quiet (for weak sub-GHz work); on: back. */
    if(!strcmp(name, "live") || !strcmp(name, "hold")) { live = name[0] == 'l'; return; }
    if(!strcmp(name, "off") || !strcmp(name, "on")) {
        const bool off = name[1] == 'f';
        if(ok) { const uint8_t c = off ? 0xAE : 0xAF; cmd(&c, 1); }
        panel_off = off; shown_ok = false;
        return;
    }
    if(!scrq) return;
    char n[8] = {0};
    strlcpy(n, name, sizeof(n));
    xQueueSend(scrq, n, 0);
}

/* --------------------------------------------------------------- task */
static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

/* The boot splash: the shark leaps as the node comes up. Its stages are what
 * the node has done so far; the leap eases between them. */
static void splash(void)
{
    uint32_t t_stage = now_ms();
    int stage = 1;
    float at = 0.0f;
    for(;;) {
        const uint32_t now = now_ms(), in = now - t_stage;
        /* 1: the radio powers up; 2: its version; 3: BLE; 4: ready */
        if((stage == 1 && (V.radio_ok || in > 2500)) || (stage >= 2 && stage < 4 && in > 500)) { stage++; t_stage = now; }
        char st[22];
        if(stage == 1) strlcpy(st, "RADIO POWER", sizeof(st));
        else if(stage == 2 && V.radio_ok) snprintf(st, sizeof(st), "LR2021 %u.%u", V.lr_major, V.lr_minor);
        else if(stage == 2) strlcpy(st, "LR2021 DOWN", sizeof(st));
        else if(stage == 3) strlcpy(st, link_up() ? "P4 LINKED" : "BLE UP", sizeof(st));
        else strlcpy(st, "READY", sizeof(st));
        at += ((float)stage - at) * 0.25f;
        ui_splash(st, (int)(at * 8.0f + 0.5f), 32, now);
        flush();
        if((stage == 4 && at > 3.95f) || job_subghz()) return;
        vTaskDelay(pdMS_TO_TICKS(50));
    }
}

bool cfg_nv_load(const char *key, void *p, size_t n)
{
    nvs_handle_t h;
    if(nvs_open("nodeui", NVS_READONLY, &h)) return false;
    size_t got = n;
    const esp_err_t e = nvs_get_blob(h, key, p, &got);
    nvs_close(h);
    return !e && got == n;
}
void cfg_nv_save(const char *key, const void *p, size_t n)
{
    nvs_handle_t h;
    if(nvs_open("nodeui", NVS_READWRITE, &h)) return;
    nvs_set_blob(h, key, p, n);
    nvs_commit(h);
    nvs_close(h);
}

void ui_run(const char *c)
{
    if(!strcmp(c, "live") || !strcmp(c, "hold") || !strcmp(c, "off")) oled_screen(c);
    else node_submit(c);
}
bool ui_live(void) { return live; }

static void tk21_key(int ev, uint32_t now)
{
    if(panel_off) { oled_screen("on"); return; }
    if(ui_dismiss_toast(now)) { keys_consume_press(ev); return; }
    if(pad_active()) {
        if(ev == KE_ALT_LONG || ev == KE_MENU_LONG || ev == KE_OK_LONG) { pad_key(KE_MENU, now); return; }
        if(pad_key(ev, now)) return;
    }
    int pk;
    switch(ev) {
    case KE_UP: pk = PK_X; break;
    case KE_DOWN: pk = PK_B; break;
    case KE_LEFT: pk = PK_A; break;
    case KE_RIGHT: pk = PK_Y; break;
    case KE_ALT: pk = PK_ALT; break;
    case KE_ALT_LONG: pk = PK_ALT_HOLD; break;
    case KE_MENU: pk = PK_MENU; break;
    case KE_MENU_LONG: pk = PK_MENU_HOLD; break;
    case KE_OK: pk = PK_OK; break;
    case KE_OK_LONG: pk = PK_OK_HOLD; break;
    case KE_STICK_U: pk = PK_SU; break;
    case KE_STICK_D: pk = PK_SD; break;
    case KE_STICK_L: pk = PK_SL; break;
    case KE_STICK_R: pk = PK_SR; break;
    default: return;
    }
    ui_phys(pk, now);
}

static void oled_task(void *arg)
{
    (void)arg;
    splash();
    cfg_load();
    ui_init(now_ms());
    bool was_up = false, was_boot = false, held = false, up_long = false;
    uint32_t up_t = 0;
    char req[8];
    int pending = KE_NONE;
    for(;;) {
        const uint32_t now = now_ms();
        const bool up = !gpio_get_level(KEY_USER), boot = !gpio_get_level(KEY_BOOT);
        bool fresh = false;
        /* the stick is read on held jobs too: a 20 s census at 433.92 heard
         * no bursts from its I2C reads (the OLED's own frame flush is what radiates) */
        const int kev = pending ? pending : keys_poll(now, true);
        pending = KE_NONE;
        if(kev) { tk21_key(kev, now); fresh = true; }
        /* the board's own keys, for a node with no TK21: USER is the next tab
         * (in a menu, the next row), held 600 ms it is OK; BOOT is BACK */
        if(up && !was_up) { up_t = now; up_long = false; }
        if(up && !up_long && now - up_t >= 600) {
            up_long = true;
            if(panel_off) oled_screen("on");
            else if(!ui_dismiss_toast(now)) {
                if(pad_active()) pad_key(KE_OK, now);
                else ui_key(UI_OK, now);
            }
            fresh = true;
        }
        if(!up && was_up && !up_long) {
            if(panel_off) oled_screen("on");
            else if(!ui_dismiss_toast(now) && !pad_active()) ui_key(UI_NEXT, now);
            fresh = true;
        }
        if(boot && !was_boot) {
            if(panel_off) oled_screen("on");
            else if(!ui_dismiss_toast(now)) {
                if(pad_active()) pad_key(KE_MENU, now);
                else ui_key(UI_BACK, now);
            }
            fresh = true;
        }
        was_up = up; was_boot = boot;
        while(xQueueReceive(scrq, req, 0) == pdTRUE) { ui_screen(req, now); fresh = true; }
        static uint32_t poke_seen;
        if(V.poke != poke_seen) { poke_seen = V.poke; fresh = true; }   /* a mesh packet: one new held frame */
        /* Sub-GHz job: one frame, then the bus stays quiet (its harmonics
         * read as bursts at 5 dB); a key press draws one fresh frame. */
        ui_tick(now, job_current() == JOB_IDLE);
        if(V.poke != poke_seen) { poke_seen = V.poke; fresh = true; }
        const bool hold = job_subghz() && !live;
        if(hold && held && !fresh && !ui_need_frame(now)) { vTaskDelay(pdMS_TO_TICKS(30)); continue; }
        const bool first = hold && !held;
        if(first) {
            /* The one held frame waits until the job has reset its view, so
             * it shows the new job; the job in turn waits for
             * job_view_shown() before it listens, so the frame's I2C burst
             * is over before the radio hears anything. */
            const job_kind k = job_current();
            for(int i = 0; i < 40; i++) {
                /* the first job since boot finds the counters at 0 already, so also wait for its span */
                if((k == JOB_CENSUS && V.xt_hz && !V.xt_head && !V.xt_bursts) || (k == JOB_SURVEY && V.sv_hi > V.sv_lo && !V.sv_pass) ||
                   (k == JOB_WATCH && V.w_n && !V.w_cycles) ||
                   k == JOB_APP || k == JOB_PAGERS || k == JOB_METERS)
                    break;
                vTaskDelay(pdMS_TO_TICKS(5));
            }
        }
        held = hold;
        const int next = ui_frame(now, hold);
        if(want_contrast >= 0) { const uint8_t c[2] = {0x81, (uint8_t)want_contrast}; want_contrast = -1; cmd(c, 2); }
        flush();
        if(hold) job_view_shown();   /* every held frame: an app's radio job listens again once it is out */
        /* wait for the next frame, but answer a key or a request at once */
        for(int waited = 0; waited < next; waited += 20) {
            vTaskDelay(pdMS_TO_TICKS(20));
            /* held: an SD app's radio job asked for a frame (job_frame) and
               waits for it, so draw it now rather than after the held
               frame's full second */
            if(hold && V.poke != poke_seen) break;
            if(!gpio_get_level(KEY_USER) != was_up || !gpio_get_level(KEY_BOOT) != was_boot) break;
            if(was_up && !up_long && now_ms() - up_t >= 600) break;
            if(uxQueueMessagesWaiting(scrq)) break;
            if((pending = keys_poll(now_ms(), true)) != KE_NONE) break;
        }
    }
}

void oled_init(void)
{
    gpio_config(&(gpio_config_t){.pin_bit_mask = (1ULL << KEY_USER) | (1ULL << KEY_BOOT), .mode = GPIO_MODE_INPUT,
                                 .pull_up_en = GPIO_PULLUP_ENABLE});
    scrq = xQueueCreate(4, 8);
    i2c_master_bus_handle_t bus;
    i2c_master_bus_config_t bc = {.i2c_port = 0, .sda_io_num = CONFIG_LRIQ_SDA, .scl_io_num = CONFIG_LRIQ_SCL,
                                  .clk_source = I2C_CLK_SRC_DEFAULT, .glitch_ignore_cnt = 7,
                                  .flags.enable_internal_pullup = true};
    if(i2c_new_master_bus(&bc, &bus)) return;
    keys_bus(bus);
    pins_oled_bus(bus);
    if(i2c_master_probe(bus, 0x3C, 50)) { printf("oled: no SH1106 at 0x3C\n"); return; }
    i2c_device_config_t dc = {.dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = 0x3C, .scl_speed_hz = 400000};
    if(i2c_master_bus_add_device(bus, &dc, &dev)) return;
    static const uint8_t init[] = {0xAE, 0xD5, 0x80, 0xA8, 0x3F, 0xD3, 0x00, 0x40, 0xAD, 0x8B, 0xA1, 0xC8,
                                   0xDA, 0x12, 0x81, 0xCF, 0xD9, 0x22, 0xDB, 0x40, 0x32, 0xA4, 0xA6};
    if(cmd(init, sizeof(init))) { printf("oled: init failed\n"); return; }
    ok = true;
    ui_splash("POWER ON", 0, 32, now_ms());
    flush();
    static const uint8_t on[] = {0xAF};
    cmd(on, 1);
    /* priority 4, over the census DSP (3): after a burst the DSP runs for
     * seconds and starved the keys at 2. Held, this task only reads the keys
     * (about 0.3 ms every 30 ms), so the DSP loses next to nothing. */
    xTaskCreatePinnedToCore(oled_task, "node_oled", 6144, NULL, 4, NULL, 0);
}
