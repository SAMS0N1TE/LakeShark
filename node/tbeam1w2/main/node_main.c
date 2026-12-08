/* LakeShark Node for the LilyGO T-Beam 1W2 (ESP32-S3 + LR2021).
 *
 * A radio the LakeShark P4 drives: the P4 connects over BLE (it is the
 * central, the node a peripheral with its own service), writes one command
 * line per write and gets one event line per result. The same commands work
 * on the USB console. The node keeps working when the P4 drops: jobs keep
 * running and their lines still reach the console and the OLED. */
#include "node.h"
#include "radio.h"
#include "board.h"
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "driver/gpio.h"
#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "nvs_flash.h"
#include "sdkconfig.h"

node_view_t V;
static QueueHandle_t cmdq;
static char node_name[16];

/* ---------------------------------------------------------------- console
 * Never blocks: with no program reading COM29 the USB TX buffer fills, and
 * a blocking printf would stall whichever task holds stdout (the NimBLE host
 * among them, which then drops the P4 link). Lines are dropped instead. */
static void con_write(const char *s, size_t n)
{
    if(!usb_serial_jtag_is_connected()) return;
    usb_serial_jtag_write_bytes(s, n, 0);
}
static int con_vprintf(const char *fmt, va_list ap)
{
    char b[256];
    int n = vsnprintf(b, sizeof(b), fmt, ap);
    if(n > 0) con_write(b, n < (int)sizeof(b) ? (size_t)n : sizeof(b) - 1);
    return n;
}

/* ---------------------------------------------------------------- events */
void node_emit(const char *fmt, ...)
{
    char b[NODE_LINE_MAX + 1];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(b, sizeof(b), fmt, ap);
    va_end(ap);
    if(n < 0) return;
    if(n > NODE_LINE_MAX) n = NODE_LINE_MAX;
    for(int i = 0; i < n; i++) if(b[i] == '\n' || b[i] == '\r') b[i] = ' ';
    V.events++;
    printf("%.*s\n", n, b);
    if(link_subscribed()) link_send_line(b, (unsigned)n);
    oled_log(b);
}

/* ---------------------------------------------------------------- sensors */
static adc_oneshot_unit_handle_t adc1, adc2;
static adc_cali_handle_t cal1, cal2;
static float adc_mv(adc_oneshot_unit_handle_t h, adc_cali_handle_t cal, adc_channel_t ch)
{
    if(!h) return -1;
    int sum = 0, n = 0;
    for(int i = 0; i < 8; i++) {
        int raw, mv;
        if(adc_oneshot_read(h, ch, &raw) != ESP_OK) continue;
        if(cal && adc_cali_raw_to_voltage(cal, raw, &mv) == ESP_OK) { sum += mv; n++; }
    }
    return n ? (float)sum / n : -1;
}
static void adc_open(adc_unit_t unit, adc_oneshot_unit_handle_t *h, adc_cali_handle_t *cal)
{
    adc_oneshot_unit_init_cfg_t u = {.unit_id = unit};
    if(adc_oneshot_new_unit(&u, h) != ESP_OK) { *h = NULL; return; }
    adc_oneshot_chan_cfg_t c = {.atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_DEFAULT};
    adc_oneshot_config_channel(*h, ADC_CHANNEL_3, &c);
    adc_cali_curve_fitting_config_t cc = {.unit_id = unit, .chan = ADC_CHANNEL_3, .atten = ADC_ATTEN_DB_12,
        .bitwidth = ADC_BITWIDTH_DEFAULT};
    if(adc_cali_create_scheme_curve_fitting(&cc, cal) != ESP_OK) *cal = NULL;
}
/* Battery: 300k over 150k on GPIO4 (ADC1 ch3), VBAT = 3 x pin. */
float node_battery_v(void)
{
    float mv = adc_mv(adc1, cal1, ADC_CHANNEL_3);
    return mv > 0 ? mv * 3.0f / 1000.0f : NAN;
}
static float node_pa_c_read(void);
/* PA thermistor NCP18XH103 (10k, B3380) to 3V3 with 10k to ground, GPIO14
 * (ADC2 ch3). ADC2 can lose arbitration to Wi-Fi: NAN then. */
static float pa_cache = NAN;
static uint64_t pa_at;
float node_pa_c(void)
{
    /* ADC2 shares the RF calibration path: read it rarely and never while
     * the link is up (an ADC2 read beside an active BLE link is a suspect
     * for dropped ATT responses). */
    if(link_up() || esp_timer_get_time() - pa_at < 30000000u) return pa_cache;
    pa_at = esp_timer_get_time();
    pa_cache = node_pa_c_read();
    return pa_cache;
}
static float node_pa_c_read(void)
{
    float vn = adc_mv(adc2, cal2, ADC_CHANNEL_3);
    if(!(vn > 50 && vn < 3250)) return NAN;
    float r = 10000.0f * (3300.0f / vn - 1.0f);
    return 1.0f / (1.0f / 298.15f + logf(r / 10000.0f) / 3380.0f) - 273.15f;
}

/* ---------------------------------------------------------------- commands */
static void status_line(void)
{
    const uint64_t up = esp_timer_get_time() / 1000000u;
    node_emit("ST up=%llu job=%s wd=%d bat=%.2f pa=%.1f heap=%u psram=%u gps=%s,%u ev=%lu",
              (unsigned long long)up, job_name(job_current()), wd_on(), node_battery_v(), node_pa_c(),
              (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
              (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
              V.gps_fix ? "fix" : "nofix", V.gps_sats, (unsigned long)V.events);
}

static void hello_line(void)
{
    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_BT);
    node_emit("HI node=tbeam1w2 name=%s fw=" NODE_FW " mac=%02x%02x%02x%02x%02x%02x radio=%s lr=%u.%u "
              "spi_khz=%d session_khz=%d caps=wd,watch,survey,census,gps,note,screen",
              node_name, mac[0], mac[1], mac[2], mac[3], mac[4], mac[5], V.radio_ok ? "ok" : "down",
              V.lr_major, V.lr_minor, radio_spi_hz() / 1000, V.session_khz);
}

static int split(char *s, char **argv, int max)
{
    int n = 0;
    while(*s && n < max) {
        while(*s == ' ' || *s == '\t') s++;
        if(!*s) break;
        argv[n++] = s;
        while(*s && *s != ' ' && *s != '\t') s++;
        if(*s) *s++ = 0;
    }
    return n;
}

void node_exec(const char *line)
{
    char buf[NODE_LINE_MAX + 1];
    strlcpy(buf, line, sizeof(buf));
    char *argv[16];
    int argc = split(buf, argv, 16);
    if(!argc) return;
    V.cmds++;
    const char *c = argv[0];
    int e = 0;
    if(!strcmp(c, "hello")) hello_line();
    else if(!strcmp(c, "ping")) node_emit("PONG %llu", (unsigned long long)(esp_timer_get_time() / 1000));
    else if(!strcmp(c, "stat")) status_line();
    else if(!strcmp(c, "wd")) {
        if(argc > 1 && !strcmp(argv[1], "off")) { wd_stop(); node_emit("OK wd off"); }
        else { e = wd_start(); if(!e) { node_emit("OK wd on"); oled_screen("wd"); } }
    }
    else if(!strcmp(c, "watch")) e = job_watch(argc, argv);
    else if(!strcmp(c, "survey")) e = job_survey(argc, argv);
    else if(!strcmp(c, "census")) e = job_census(argc, argv);
    else if(!strcmp(c, "stop")) { job_stop(); node_emit("OK stop"); }
    else if(!strcmp(c, "note")) {
        const char *t = line;
        while(*t == ' ') t++;
        t += 4;
        while(*t == ' ') t++;
        oled_note(t);
        node_emit("OK note");
    }
    else if(!strcmp(c, "shot")) oled_dump();
    else if(!strcmp(c, "screen")) { oled_screen(argc > 1 ? argv[1] : "next"); node_emit("OK screen"); }
    else if(!strcmp(c, "gps")) {
        if(V.gps_fix) node_emit("GP %.6f %.6f %.1f %u %.1f %s", V.lat, V.lon, V.alt, V.gps_sats, V.gps_hdop, V.utc);
        else node_emit("GP nofix sats=%u utc=%s", V.gps_sats, V.utc[0] ? V.utc : "-");
    }
    else if(!strcmp(c, "clock")) {
        if(argc > 1) {
            e = radio_set_session_hz(atoi(argv[1]));
            if(!e) V.session_khz = radio_session_hz() / 1000;
        }
        if(!e) node_emit("OK clock spi_khz=%d session_khz=%d", radio_spi_hz() / 1000, radio_session_hz() / 1000);
    }
    else if(!strcmp(c, "help"))
        node_emit("OK hello ping stat wd on|off watch survey census stop note screen shot gps clock");
    else { node_emit("ER %s unknown", c); return; }
    if(e) node_emit("ER %s %d", c, e);
}

void node_submit(const char *line)
{
    char *s = strdup(line);
    if(!s) return;
    if(xQueueSend(cmdq, &s, 0) != pdTRUE) { free(s); node_emit("ER busy"); }
}

static void cmd_task(void *arg)
{
    (void)arg;
    uint64_t last_st = 0;
    for(;;) {
        char *s;
        if(xQueueReceive(cmdq, &s, pdMS_TO_TICKS(500)) == pdTRUE) {
            node_exec(s);
            free(s);
        }
        const uint64_t now = esp_timer_get_time();
        if(now - last_st > 15000000u) {
            last_st = now;
            if(link_subscribed()) status_line();
            link_adv_status();
        }
    }
}

/* USB console: same command lines. */
static void console_task(void *arg)
{
    (void)arg;
    char line[NODE_LINE_MAX + 1];
    unsigned n = 0;
    for(;;) {
        uint8_t ch;
        if(usb_serial_jtag_read_bytes(&ch, 1, portMAX_DELAY) != 1) continue;
        if(ch == '\r' || ch == '\n') {
            if(n) { line[n] = 0; node_submit(line); n = 0; }
        } else if(ch == 8 || ch == 127) {
            if(n) n--;
        } else if(n < NODE_LINE_MAX && ch >= 32) {
            line[n++] = (char)ch;
        }
    }
}

/* ---------------------------------------------------------------- boot */
/* GPIO40 powers the radio module and its PA supply; GPIO10 (SD CS, no
 * pull-up) must stay high or the card answers on the radio bus. */
static void board_power(void)
{
#if CONFIG_LRIQ_HOLD_HIGH >= 0
    gpio_set_level(CONFIG_LRIQ_HOLD_HIGH, 1);
    gpio_config(&(gpio_config_t){.pin_bit_mask = 1ULL << CONFIG_LRIQ_HOLD_HIGH, .mode = GPIO_MODE_OUTPUT});
    gpio_set_level(CONFIG_LRIQ_HOLD_HIGH, 1);
#endif
#if CONFIG_LRIQ_PWR_EN >= 0
    gpio_set_level(CONFIG_LRIQ_PWR_EN, 1);
    gpio_config(&(gpio_config_t){.pin_bit_mask = 1ULL << CONFIG_LRIQ_PWR_EN, .mode = GPIO_MODE_OUTPUT});
    gpio_set_level(CONFIG_LRIQ_PWR_EN, 1);
    vTaskDelay(pdMS_TO_TICKS(20));
#endif
}

void app_main(void)
{
    esp_err_t ne = nvs_flash_init();
    if(ne == ESP_ERR_NVS_NO_FREE_PAGES || ne == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        nvs_flash_init();
    }
    usb_serial_jtag_driver_config_t uc = {.tx_buffer_size = 2048, .rx_buffer_size = 512};
    usb_serial_jtag_driver_install(&uc);
    usb_serial_jtag_vfs_use_driver();
    setvbuf(stdout, NULL, _IOLBF, 0);
    esp_log_set_vprintf(con_vprintf);

    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_BT);
    snprintf(node_name, sizeof(node_name), "LS-NODE-%02X%02X", mac[4], mac[5]);
    cmdq = xQueueCreate(16, sizeof(char *));

    oled_init();
    board_power();
    board_load();
    adc_open(ADC_UNIT_1, &adc1, &cal1);
    adc_open(ADC_UNIT_2, &adc2, &cal2);

    int e = radio_init_n(0);
    if(!e) {
        radio_select(0);
        radio_info_n(0);
        uint8_t v[2] = {0};
        if(!radio_version_n(0, v)) { V.lr_major = v[0]; V.lr_minor = v[1]; }
        /* FIFO sessions at 26.67 MHz once the TCXO runs; commands stay at 16. */
        radio_set_session_hz(26666666);
        V.radio_ok = true;
    } else {
        printf("node: radio init failed %d\n", e);
    }
    V.session_khz = radio_session_hz() / 1000;

    radio_jobs_init();
    scan_init();
    gps_init();
    link_init(node_name);
    xTaskCreatePinnedToCore(cmd_task, "node_cmd", 8192, NULL, 5, NULL, 0);
    xTaskCreatePinnedToCore(console_task, "node_con", 4096, NULL, 4, NULL, 0);
    hello_line();
}
