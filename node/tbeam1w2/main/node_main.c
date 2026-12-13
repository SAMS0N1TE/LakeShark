/* LakeShark Node for the LilyGO T-Beam 1W2 (ESP32-S3 + LR2021).
 *
 * A radio the LakeShark P4 drives: the P4 connects over BLE (it is the
 * central, the node a peripheral with its own service), writes one command
 * line per write and gets one event line per result. The same commands work
 * on the USB console. The node keeps working when the P4 drops: jobs keep
 * running and their lines still reach the console and the OLED. */
#include "node.h"
#include "node_map.h"
#include "node_sound.h"
#include "esp_attr.h"
#include "radio.h"
#include "board.h"
#include "node_apps.h"
#include "node_napp.h"
#include "node_pad.h"
#include "node_padrf.h"
#include "node_sd.h"
#include "node_cfg.h"
#include "node_receive.h"
#include "node_pins.h"
#include "node_watch.h"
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
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "nvs_flash.h"
#include "sdkconfig.h"

/* Shared presentation data is written by tasks. Peripheral DMA uses
   separate buffers in the radio, OLED, and console drivers. */
EXT_RAM_BSS_ATTR node_view_t V;
static QueueHandle_t cmdq;
static char node_name[16];

/* ---------------------------------------------------------------- console
 * Never blocks: with no program reading the USB port the TX buffer fills, and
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
static void emit_event(const char *metadata, const char *event, unsigned n, bool pager)
{
    V.events++;
    printf("%s\n", metadata);
    if(link_subscribed()) {
        if(pager) link_send_reply(link_generation(), event);
        else link_send_line(event, n);
    }
    oled_log(metadata);
    sd_line(metadata, strlen(metadata));
    napp_line_out(metadata);
}

void node_emit_pager(const char *metadata, const char *event)
{
    emit_event(metadata, event, strlen(event), true);
}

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
    if(!strncmp(b, "S4 ", 3) && job_current() == JOB_APP)
        map_sensor_line(b + 3, (uint32_t)(esp_timer_get_time() / 1000));
    emit_event(b, b, (unsigned)n, false);
}

void node_emit_raw(const char *s, bool sd)
{
    size_t n = strlen(s);
    if(n > NODE_LINE_MAX) n = NODE_LINE_MAX;
    printf("%.*s\n", (int)n, s);
    if(link_subscribed()) link_send_line(s, (unsigned)n);
    if(sd) sd_line(s, (unsigned)n);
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
void *node_adc1(void) { return adc1; }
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
static portMUX_TYPE pa_mux = portMUX_INITIALIZER_UNLOCKED;
static volatile bool pa_busy;
static float pa_take(void)
{
    taskENTER_CRITICAL(&pa_mux);
    const bool mine = !pa_busy;
    pa_busy = true;
    taskEXIT_CRITICAL(&pa_mux);
    if(!mine) return NAN;
    const float c = node_pa_c_read();
    pa_at = esp_timer_get_time();
    if(c == c) pa_cache = c;
    pa_busy = false;
    return c;
}
float node_pa_c(void)
{
    /* ADC2 shares the RF calibration path: read it rarely and never while
     * the link is up (an ADC2 read beside an active BLE link is a suspect
     * for dropped ATT responses). The mesh TX gate reads it anyway. */
    if(link_up() || esp_timer_get_time() - pa_at < 30000000u) return pa_cache;
    pa_take();
    return pa_cache;
}
float node_pa_c_fresh(uint32_t max_age_ms)
{
    if(pa_cache == pa_cache && esp_timer_get_time() - pa_at < (uint64_t)max_age_ms * 1000u) return pa_cache;
    return pa_take();
}
static float node_pa_c_read(void)
{
    float vn = adc_mv(adc2, cal2, ADC_CHANNEL_3);
    if(!(vn > 50 && vn < 3250)) return NAN;
    float r = 10000.0f * (3300.0f / vn - 1.0f);
    return 1.0f / (1.0f / 298.15f + logf(r / 10000.0f) / 3380.0f) - 273.15f;
}

void node_heap(unsigned *internal, unsigned *psram)
{
    *internal = (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    *psram = (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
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

static void console_health(void)
{
    unsigned heap, psram;
    node_heap(&heap, &psram);
    const unsigned heap_min = heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL);
    const unsigned psram_min = heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM);
    const UBaseType_t capacity = uxTaskGetNumberOfTasks() + 4;
    TaskStatus_t *tasks = heap_caps_malloc(capacity * sizeof(*tasks), MALLOC_CAP_SPIRAM);
    const UBaseType_t count = tasks ? uxTaskGetSystemState(tasks, capacity, NULL) : 0;
    printf("HEALTH up=%llu job=%s wd=%d heap=%u heap_min=%u psram=%u psram_min=%u reset=%d ble=%d drops=%u tasks=%u\n",
           (unsigned long long)(esp_timer_get_time() / 1000u), job_name(job_current()), wd_on(),
           heap, heap_min, psram, psram_min, (int)esp_reset_reason(), link_up(), link_drops(), (unsigned)count);
    for(UBaseType_t i = 0; i < count; i++) {
        /* Task names in the snapshot point into TCBs that may have been deleted. */
        printf("STACK id=%u bytes=%u\n", (unsigned)tasks[i].xTaskNumber,
               (unsigned)tasks[i].usStackHighWaterMark);
    }
    free(tasks);
}

static void hello_line(void)
{
    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_BT);
    node_emit("HI node=tbeam1w2 name=%s fw=" NODE_FW " mac=%02x%02x%02x%02x%02x%02x radio=%s lr=%u.%u "
              "spi_khz=%d session_khz=%d caps=mappos,wd,watch,survey,census,gps,note,screen,meshfwd,mtx,drones,napp,subghz,pagers,meters,wdwatch",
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

static bool map_coordinate(const char *s, double limit, int32_t *out)
{
    char *end;
    const double n = strtod(s, &end);
    if(end == s || *end || !isfinite(n) || n < -limit || n > limit) return false;
    *out = (int32_t)lround(n * 1e6);
    return true;
}

static void map_command(int argc, char **argv)
{
    const bool local = node_cmd_from_host() && !node_cmd_from_link();
    const bool peer = argc > 1 && !strcmp(argv[1], "peer");
    const bool home = argc > 1 && !strcmp(argv[1], "home");
    if(peer && !local && (!node_cmd_from_link() || !link_up() ||
                         node_cmd_link_generation() != link_generation())) return;
    if(home && local && argc == 3 && !strcmp(argv[2], "clear")) {
        map_home_set(false, (map_place_t){0});
        node_emit("OK map home");
        return;
    }
    map_place_t p;
    if((peer || (home && local)) && argc == 4 &&
       map_coordinate(argv[2], 90, &p.lat) && map_coordinate(argv[3], 180, &p.lon)) {
        if(peer) map_peer_set(p);    /* Keep periodic position updates out of the log. */
        else { map_home_set(true, p); node_emit("OK map home"); }
        return;
    }
    node_emit("ER map: use map home lat lon, map home clear, or map peer lat lon");
}

void node_exec(const char *line)
{
    if(apps_capture(line) || napp_capture(line)) return;   /* `app put` / `app putb` take the lines that follow */
    char buf[NODE_LINE_MAX + 1];
    strlcpy(buf, line, sizeof(buf));
    char *argv[16];
    int argc = split(buf, argv, 16);
    if(!argc) return;
    V.cmds++;
    const char *c = argv[0];
    apps_user_cmd(c);   /* a person starting or stopping a job ends a running app row */
    int e = 0;
    if(!strcmp(c, "hello")) hello_line();
    else if(!strcmp(c, "ping")) node_emit("PONG %llu", (unsigned long long)(esp_timer_get_time() / 1000));
    else if(!strcmp(c, "stat")) status_line();
    else if(!strcmp(c, "wd")) {
        if(argc > 1 && !strcmp(argv[1], "off")) { wd_stop(); node_emit("OK wd off"); }
        else if(padwifi_active()) node_emit("ER wd: the pad has the Wi-Fi (pad wifi off first)");
        else {
            const bool watch = argc > 1 && !strcmp(argv[1], "watch");
            e = wd_start();
            if(!e && watch) {
                watch_set_running(true);
                node_emit("OK wd watch");
                if(node_cmd_from_host()) oled_screen("wdwatch");
            } else if(!e) { node_emit("OK wd on"); oled_screen("wd"); }
        }
    }
    else if(!strcmp(c, "watch")) e = job_watch(argc, argv);
    else if(!strcmp(c, "survey")) e = job_survey(argc, argv);
    else if(!strcmp(c, "census")) e = job_census(argc, argv);
    else if(!strcmp(c, "pagers")) e = job_receive(JOB_PAGERS, argc, argv);
    else if(!strcmp(c, "meters")) e = job_receive(JOB_METERS, argc, argv);
    else if(!strcmp(c, "mesh")) e = job_mesh(argc, argv);
    else if(!strcmp(c, "drones") || !strcmp(c, "rid")) e = drones_cmd(argc, argv);
    else if(!strcmp(c, "sub")) sub_cmd(argc, argv);
    else if(!strcmp(c, "mtx")) e = mesh_tx_cmd(argc, argv);
    else if(!strcmp(c, "stop")) { job_stop(); node_emit("OK stop"); }
    else if(!strcmp(c, "note")) {
        const char *t = line;
        while(*t == ' ') t++;
        t += 4;
        while(*t == ' ') t++;
        oled_note(t);
        node_emit("OK note");
    }
    else if(!strcmp(c, "shot")) {
        if(argc > 1 && !strcmp(argv[1], "rec")) oled_rec(argc > 2 ? (unsigned)atoi(argv[2]) : 0);
        else if(argc > 1 && !strcmp(argv[1], "dump")) oled_rec_dump();
        else oled_dump();
    }
    else if(!strcmp(c, "uisave")) {
        for(int i = 0; i < 150 && job_current() != JOB_IDLE; i++) vTaskDelay(pdMS_TO_TICKS(20));
        if(job_current() != JOB_IDLE) e = 1;
        else { cfg_flush(); node_emit("OK uisave"); }
    }
    else if(!strcmp(c, "keys")) keys_cmd(argc, argv);
    else if(!strcmp(c, "pins")) pins_cmd(argc, argv);
    else if(!strcmp(c, "uf2")) uf2_cmd(argc, argv);
    else if(!strcmp(c, "sd")) sd_cmd(argc, argv);
    else if(!strcmp(c, "map")) map_command(argc, argv);
    else if(!strcmp(c, "app")) { if(argc < 2 || !napp_cmd(argc, argv)) apps_cmd(argc, argv, line); }
    else if(!strcmp(c, "pad")) pad_cmd(argc, argv);
    else if(!strcmp(c, "screen")) { oled_screen(argc > 1 ? argv[1] : "next"); node_emit("OK screen"); }
    else if(!strcmp(c, "gps")) {
        if(V.gps_fix) node_emit("GP %.6f %.6f %.1f %u %.1f %s", V.lat, V.lon, V.alt, V.gps_sats, V.gps_hdop, V.utc);
        else node_emit("GP nofix sats=%u view=%u utc=%s", V.gps_sats, V.gps_view, V.utc[0] ? V.utc : "-");
        node_emit("GP pps=%s n=%lu kmh=%.1f", hw_pps_locked() ? "lock" : "none", (unsigned long)hw_pps_count(), V.gps_kmh);
    }
    else if(!strcmp(c, "led") || !strcmp(c, "fan")) hw_cmd(argc, argv);
    else if(!strcmp(c, "clock") && (argc < 2 || !(argv[1][0] >= '0' && argv[1][0] <= '9')) && napp_alias(argc, argv)) {}   /* the CLOCK app */
    else if(!strcmp(c, "clock")) {
        if(argc > 1) {
            e = radio_set_session_hz(atoi(argv[1]));
            if(!e) V.session_khz = radio_session_hz() / 1000;
        }
        if(!e) node_emit("OK clock spi_khz=%d session_khz=%d", radio_spi_hz() / 1000, radio_session_hz() / 1000);
    }
    else if(!strcmp(c, "help"))
        node_emit("OK hello ping stat wd on|off watch survey census pagers meters stop note screen shot gps clock sd app pad led fan mesh mtx drones uisave keys pins uf2 sub, and NAME for an SD app NAME");
    else if(napp_alias(argc, argv)) {}
    else { node_emit("ER %s unknown", c); return; }
    if(e) node_emit("ER %s %d", c, e);
}

typedef struct { unsigned generation; char src; char line[]; } node_command_t;

static void submit_as(const char *line, char src, unsigned generation)
{
    const size_t n = strlen(line);
    node_command_t *s = malloc(sizeof(*s) + n + 1);
    if(!s) return;
    s->src = src;
    s->generation = generation;
    memcpy(s->line, line, n + 1);
    /* the USB console waits for room (what it does not read stays with the
     * host); BLE and the UI do not */
    if(xQueueSend(cmdq, &s, src == 'C' ? portMAX_DELAY : 0) != pdTRUE) { free(s); node_emit("ER busy"); }
}
void node_submit(const char *line) { submit_as(line, 'U', 0); }
void node_submit_link(const char *line, unsigned generation) { submit_as(line, 'L', generation); }
void node_submit_app(const char *line) { submit_as(line, 'A', 0); }
static volatile char cmd_src = 'U';
static unsigned cmd_generation;
static TaskHandle_t command_task;
unsigned node_cmd_link_generation(void)
{
    return xTaskGetCurrentTaskHandle() == command_task ? cmd_generation : 0;
}
bool node_cmd_from_app(void) { return cmd_src == 'A'; }
bool node_cmd_from_link(void) { return cmd_src == 'L'; }
bool node_cmd_from_host(void) { return cmd_src == 'L' || cmd_src == 'C'; }

static void cmd_task(void *arg)
{
    (void)arg;
    command_task = xTaskGetCurrentTaskHandle();
    uint64_t last_st = 0;
    for(;;) {
        node_command_t *s;
        if(xQueueReceive(cmdq, &s, pdMS_TO_TICKS(500)) == pdTRUE) {
            cmd_src = s->src;
            cmd_generation = s->generation;
            if(s->src == 'C' && !strcmp(s->line, "health")) console_health();
            else if(s->src == 'C' && !strncmp(s->line, "soundprobe ", 11)) hw_sound_probe(s->line + 11);
            else node_exec(s->line);
            cmd_generation = 0;
            cmd_src = 'U';
            free(s);
        }
        sub_tick();
        const uint64_t now = esp_timer_get_time();
        map_positions_save((uint32_t)(now / 1000));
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
            if(n) { line[n] = 0; submit_as(line, 'C', 0); n = 0; }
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
    uf2_boot_check();   /* a UF2 MODE request the bootloader did not take: once more, the IDF way */
    pins_init();        /* before the OLED and the keys: the pin map */
    usb_serial_jtag_driver_config_t uc = {.tx_buffer_size = 2048, .rx_buffer_size = 512};
    usb_serial_jtag_driver_install(&uc);
    usb_serial_jtag_vfs_use_driver();
    setvbuf(stdout, NULL, _IOLBF, 0);
    esp_log_set_vprintf(con_vprintf);

    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_BT);
    snprintf(node_name, sizeof(node_name), "LS-NODE-%02X%02X", mac[4], mac[5]);
    cmdq = xQueueCreate(16, sizeof(char *));

    napp_hw_init();
    map_positions_init();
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
    sd_init();     /* the card is a second device on the radio bus: after the radio */
    sub_init();
    pins_sd_sync();   /* /node/pins.txt over the NVS copy, or written from it */
    napp_init();
    apps_init();
    pad_init();
    padrf_init();
    scan_init();
    gps_init();
    hw_init();     /* LED, fan, PPS: after gps_init so PPS shares its ISR service */
    /* PA temperature once before BLE starts: reads are skipped while a link
     * is up, and the P4 links within seconds of boot, so it stayed nan. */
    pa_at = esp_timer_get_time(); pa_cache = node_pa_c_read();
    link_init(node_name);
    padwifi_init();   /* back on the pad's network if the route had Wi-Fi */
    xTaskCreatePinnedToCore(cmd_task, "node_cmd", 8192, NULL, 5, NULL, 0);
    xTaskCreatePinnedToCore(console_task, "node_con", 4096, NULL, 4, NULL, 0);
    hello_line();
}
