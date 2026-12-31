/* SPDX-License-Identifier: GPL-3.0-or-later
 * GT9895 protocol adapted from LILYGO_L cpp_bus_driver gt9895.cpp.
 * Read-only runtime discovery and contact input; no firmware upload.
 */
#include "ls_touch.h"
#include "ls_board.h"
#include <string.h>
/* The controller task publishes complete native-coordinate frames. The UI
   hook queues edges before another 10 ms sample can replace a quick tap. */
extern void ls_touch_frame(const ls_touch_contact_t *,unsigned) __attribute__((weak));
static bool touch_multi_ready;
bool ls_touch_multitouch(void) { return touch_multi_ready; }
/* LS-1246: false from a read is also "nothing new", so a fault is counted
   where it happens and `display` reports these, not every idle poll. */
static unsigned s_bus_errors;
unsigned ls_touch_bus_errors(void) { return s_bus_errors; }
static inline bool bus_fault(void) { s_bus_errors++; return false; }
static volatile bool s_cancel;
bool ls_touch_cancel_take(void) { const bool c = s_cancel; s_cancel = false; return c; }
#if defined(LS_BOARD_PANEL_RM69A10)
#include "ls_profile.h"
static const ls_panel_desc_t *t_pd;
#include "ls_i2c.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "ls_lora.h"
#include "ls_nvs_safe.h"
#if !defined(CONFIG_LS_LR2021_ONLY)
#include "esp_libusb_private.h"
#endif
#include <string.h>
static i2c_master_dev_handle_t gt_dev;
static uint32_t gt_data;

typedef enum { TOUCH_IDLE, TOUCH_FRAME, TOUCH_I2C_ERROR } touch_poll_t;
static struct {
    const char *op;
    const char *radio;
    int64_t start_us;
    uint32_t reg;
    size_t bytes;
    esp_err_t error;
    bool usb_stream, nvs, logged;
} s_i2c_episode;
static int64_t s_i2c_next_log_us;

/* Log short episodes on recovery and ongoing ones after one second. Keep
   the first failed transfer and sample activity at that failure. */
static void touch_i2c_log(int64_t now, bool recovered)
{
    if (s_i2c_episode.logged || now < s_i2c_next_log_us) return;
    s_i2c_episode.logged = true;
    s_i2c_next_log_us = now + 1000000;
    ESP_LOGW("touch_i2c", "i2c0 %s addr=0x%02x reg=0x%08lx bytes=%u err=%s(%d) "
             "elapsed_ms=%lu recovered=%u radio=%s usb_stream=%u nvs_active=%u",
             s_i2c_episode.op, (unsigned)t_pd->touch_addr,
             (unsigned long)s_i2c_episode.reg, (unsigned)s_i2c_episode.bytes,
             esp_err_to_name(s_i2c_episode.error), (int)s_i2c_episode.error,
             (unsigned long)((now - s_i2c_episode.start_us) / 1000),
             (unsigned)recovered, s_i2c_episode.radio, (unsigned)s_i2c_episode.usb_stream,
             (unsigned)s_i2c_episode.nvs);
}

static touch_poll_t touch_i2c_fault(const char *op, uint32_t reg, size_t bytes, esp_err_t error)
{
    bus_fault();
    if (s_i2c_episode.logged) return TOUCH_I2C_ERROR;
    const int64_t now = esp_timer_get_time();
    if (!s_i2c_episode.op) {
        s_i2c_episode.op = op;
        s_i2c_episode.start_us = now;
        s_i2c_episode.reg = reg;
        s_i2c_episode.bytes = bytes;
        s_i2c_episode.error = error;
        s_i2c_episode.nvs = ls_nvs_active();
        s_i2c_episode.radio = ls_lora_is_transmitting() ? "tx" :
                              ls_lora_fsk_active() ? "fsk" :
                              ls_lora_is_receiving() ? "rx" : "idle";
#if !defined(CONFIG_LS_LR2021_ONLY)
        s_i2c_episode.usb_stream = esp_libusb_streaming();
#endif
    } else if (now - s_i2c_episode.start_us >= 1000000) {
        touch_i2c_log(now, false);
    }
    return TOUCH_I2C_ERROR;
}

static uint16_t gt_last_x, gt_last_y;
static uint16_t le16(const uint8_t *p) { return p[0] | (uint16_t)p[1] << 8; }
static uint32_t le32(const uint8_t *p) { return le16(p) | (uint32_t)le16(p+2) << 16; }
static bool checksum(const uint8_t *p, size_t n)
{
    if (n < 2) return false;
    uint16_t sum = 0;
    for (size_t i=0; i<n-2; ++i) sum += p[i];
    return sum == le16(p+n-2);
}
static esp_err_t read_reg(uint32_t a, uint8_t *p, size_t n)
{
    uint8_t reg[] = {a>>24, a>>16, a>>8, a};
    return ls_i2c_primary_read(gt_dev, reg, 4, p, n, 30);
}
static esp_err_t gt9895_init(void)
{
    if (gt_data) return ESP_OK;
    esp_err_t e = ls_i2c_probe(LS_I2C_PRIMARY, t_pd->touch_addr, 30);
    if (e != ESP_OK) return e;
    e = ls_i2c_device(LS_I2C_PRIMARY, t_pd->touch_addr, 100000, &gt_dev);
    if (e != ESP_OK) return e;
    uint8_t fw[28], info[1024];
    e = read_reg(0x10014, fw, sizeof(fw));
    if (e != ESP_OK) goto fail;
    if (!checksum(fw, sizeof(fw)) || memcmp(fw+10, "9895", 4)) { e=ESP_ERR_INVALID_RESPONSE; goto fail; }
    e = read_reg(0x10070, info, 2);
    if (e != ESP_OK) goto fail;
    size_t n = le16(info);
    if (n < 87 || n > sizeof(info)) { e=ESP_ERR_INVALID_SIZE; goto fail; }
    e = read_reg(0x10070, info, n);
    if (e != ESP_OK) goto fail;
    if (!checksum(info,n)) { e=ESP_ERR_INVALID_CRC; goto fail; }
    size_t off=32;
    for (int i=0; i<5; ++i) {
        if (off >= n-2) { e=ESP_ERR_INVALID_SIZE; goto fail; }
        size_t bytes=info[off++]*2;
        if (bytes > n-2-off) { e=ESP_ERR_INVALID_SIZE; goto fail; }
        off += bytes;
    }
    if (n-2-off < 48) { e=ESP_ERR_INVALID_SIZE; goto fail; }
    gt_data=le32(info+off+44);
    if (!gt_data) { e=ESP_ERR_INVALID_RESPONSE; goto fail; }
    touch_multi_ready=true;
    ESP_LOGI("gt9895", "touch ready at 0x%lx", (unsigned long)gt_data);
    return ESP_OK;
fail:
    i2c_master_bus_rm_device(gt_dev); gt_dev=NULL;
    return e;
}
static touch_poll_t gt9895_read(uint16_t *x, uint16_t *y, bool *pressed)
{
    if (!gt_data) return TOUCH_IDLE;
    uint8_t p[8 + 10 * 8 + 2];
    /* Only a zero status is idle; a ready report with no contacts is a
       release and must still pass the full checksum and ack path below. */
    esp_err_t err = read_reg(gt_data, p, 1);
    if (err != ESP_OK) return touch_i2c_fault("read", gt_data, 1, err);
    if (!p[0]) return TOUCH_IDLE;
    err = read_reg(gt_data, p, 18);
    if (err != ESP_OK) return touch_i2c_fault("read", gt_data, 18, err);
    if (!p[0]) return TOUCH_IDLE;
    if (!checksum(p,8)) return touch_i2c_fault("header", gt_data, 18, ESP_ERR_INVALID_RESPONSE);
    unsigned count=p[2]&15;
    if (count>10) return touch_i2c_fault("count", gt_data, 18, ESP_ERR_INVALID_RESPONSE);
    bool down=(p[0]&0x80) && count;
    if (down && count > 1) {
        /* The first read includes the start of the second record. Read
           the complete report again before acknowledging the controller. */
        const size_t bytes = 10 + count * 8;
        err = read_reg(gt_data, p, bytes);
        if (err != ESP_OK) return touch_i2c_fault("read", gt_data, bytes, err);
        if (!checksum(p,8) || !(p[0]&0x80) || (p[2]&15)!=count)
            return touch_i2c_fault("header", gt_data, bytes, ESP_ERR_INVALID_RESPONSE);
    }
    if (down && !checksum(p+8,count*8+2))
        return touch_i2c_fault("checksum", gt_data, 10 + count*8, ESP_ERR_INVALID_RESPONSE);
    uint8_t ack[]={gt_data>>24,gt_data>>16,gt_data>>8,gt_data,0};
    err = ls_i2c_primary_write(gt_dev, ack, sizeof(ack), 30);
    if (err != ESP_OK) return touch_i2c_fault("ack", gt_data, sizeof(ack), err);
    ls_touch_contact_t contacts[5] = {0};
    unsigned n = down ? (count < 5 ? count : 5) : 0;
    for (unsigned i = 0; i < n; ++i) {
        const uint8_t *q = p + 8 + i*8;
        /* Vendor a47cf73e: raw 1060x2400 maps to native 568x1232. */
        unsigned nx=(uint32_t)le16(q+2)*t_pd->w/1060;
        unsigned ny=(uint32_t)le16(q+4)*t_pd->h/2400;
        contacts[i]=(ls_touch_contact_t){q[0]>>4, nx<t_pd->w ? nx : t_pd->w-1, ny<t_pd->h ? ny : t_pd->h-1};
    }
    if (ls_touch_frame) ls_touch_frame(contacts,n);
    if (n) { gt_last_x=contacts[0].x; gt_last_y=contacts[0].y; }
    *x=gt_last_x;
    *y=gt_last_y;
    *pressed=down;
    return TOUCH_FRAME;
}
/* ---- HI8561 (TFT SKU) ---- */
/* HI8561 touch (TFT SKU), adapted from LILYGO_L cpp_bus_driver
 * hi8561_touch.cpp. The firmware publishes a section table in ERAM; the
 * coordinate report's address is read from it, then polled. Read-only apart
 * from the backdoor enter/exit around the optional resolution read. */
#include "ls_i2c.h"
#include "ls_board_hw.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <string.h>
#define ERAM            0x20011000u
#define ERAM_SIZE       0x1000u
#define DSRAM_TABLE     (ERAM + 4)
#define ESRAM_COUNT     (DSRAM_TABLE + 25 * 8)
#define ESRAM_TABLE     (ESRAM_COUNT + 4)
#define MAX_CONTACTS    10
static i2c_master_dev_handle_t hi_dev;
static uint32_t s_report;
static bool s_two;
static uint16_t s_res_x, s_res_y;
static uint16_t hi_last_x, hi_last_y;
static esp_err_t read_mem(uint32_t a, uint8_t *p, size_t n)
{
    const uint8_t cmd[] = {0xF3, a>>24, a>>16, a>>8, a, 0x03};
    return i2c_master_transmit_receive(hi_dev, cmd, sizeof(cmd), p, n, 30);
}
static bool in_eram(uint32_t a, size_t n)
{
    return a >= ERAM && a + n <= ERAM + ERAM_SIZE;
}
static esp_err_t read_eram(uint32_t a, uint8_t *p, size_t n)
{
    if (!in_eram(a, n)) return ESP_ERR_INVALID_ARG;
    return read_mem(a, p, n);
}
static esp_err_t section(uint32_t table, unsigned index, uint32_t *addr, uint32_t *len)
{
    uint8_t d[8];
    esp_err_t e = read_eram(table + index * 8, d, sizeof(d));
    if (e == ESP_OK) { *addr = le32(d); *len = le32(d+4); }
    return e;
}
static esp_err_t backdoor(bool on)
{
    static const uint8_t enter[] = {0xF2, 0xAA, 0xF0, 0x0F, 0x55, 0x68};
    static const uint8_t leave[] = {0xF2, 0xAA, 0x88, 0x00, 0x00, 0x00};
    return i2c_master_transmit(hi_dev, on ? enter : leave, sizeof(enter), 30);
}
/* The coordinate range the firmware reports in, from its config section.
   Left at 0 (native pixels assumed) if any step fails. */
static void read_resolution(unsigned dsram_count)
{
    uint32_t addr, len;
    uint8_t cfg[6];
    if (dsram_count <= 1 || section(DSRAM_TABLE, 1, &addr, &len) != ESP_OK ||
        !addr || len < sizeof(cfg) || backdoor(true) != ESP_OK) return;
    esp_err_t e = read_mem(addr, cfg, sizeof(cfg));
    if (backdoor(false) != ESP_OK || e != ESP_OK) return;
    if (le16(cfg) && le16(cfg+2)) { s_res_x = le16(cfg); s_res_y = le16(cfg+2); }
}
static esp_err_t hi8561_touch_init(void)
{
    if (s_report) return ESP_OK;
    /* Same die as the panel: reset the touch side again now the display is
       running, as the vendor's InitHi8561Touch does after InitScreen. */
    esp_err_t e = ls_board_hw_touch_reset();
    if (e != ESP_OK) return e;
    e = ls_i2c_probe(LS_I2C_PRIMARY, t_pd->touch_addr, 30);
    if (e != ESP_OK) return e;
    e = ls_i2c_device(LS_I2C_PRIMARY, t_pd->touch_addr, 400000, &hi_dev);
    if (e != ESP_OK) return e;
    uint8_t d[4];
    bool ready = false;
    for (int i = 0; i < 25 && !ready; ++i) {
        e = read_eram(ERAM, d, 2);
        if (e != ESP_OK) goto fail;
        ready = le16(d) == 0xA55A;
        if (!ready) vTaskDelay(pdMS_TO_TICKS(2));
    }
    if (!ready) { e = ESP_ERR_TIMEOUT; goto fail; }
    if ((e = read_eram(ERAM + 2, d, 4)) != ESP_OK) goto fail;
    const unsigned dsram_count = le16(d);
    if ((e = read_eram(ESRAM_COUNT, d, 4)) != ESP_OK) goto fail;
    const unsigned esram_count = le16(d);
    if (dsram_count <= 3 || dsram_count > 25 || esram_count <= 1 || esram_count > 10) {
        e = ESP_ERR_INVALID_RESPONSE; goto fail;
    }
    uint32_t addr, len;
    if ((e = section(ESRAM_TABLE, 1, &addr, &len)) != ESP_OK) goto fail;
    if (len < 8 || addr < ERAM || addr + 8 > ERAM + ERAM_SIZE) {
        e = ESP_ERR_INVALID_SIZE; goto fail;
    }
    s_report = addr;
    read_resolution(dsram_count);
    s_two = len >= 13;
    touch_multi_ready=s_two;
    ESP_LOGI("hi8561", "touch ready at 0x%lx, range %ux%u", (unsigned long)s_report,
             s_res_x ? s_res_x : t_pd->w, s_res_y ? s_res_y : t_pd->h);
    return ESP_OK;
fail:
    i2c_master_bus_rm_device(hi_dev); hi_dev=NULL;
    return e;
}
static uint16_t scale(uint16_t v, uint16_t range, int native)
{
    uint32_t n = range ? (uint32_t)v * native / range : v;
    return n < (uint32_t)native ? n : native - 1;
}
static touch_poll_t hi8561_touch_read(uint16_t *x, uint16_t *y, bool *pressed)
{
    if (!s_report) return TOUCH_IDLE;
    /* count, sequence, gesture, then the first contact: x, y big-endian,
       pressure. All-ones coordinates mark an edge contact, not a point. */
    uint8_t p[13];
    const size_t bytes = s_two ? 13 : 8;
    if (!in_eram(s_report, bytes)) return bus_fault();
    const esp_err_t err = read_mem(s_report, p, bytes);
    if (err != ESP_OK) return touch_i2c_fault("read", s_report, bytes, err);
    if (p[0] > MAX_CONTACTS) return touch_i2c_fault("count", s_report, bytes, ESP_ERR_INVALID_RESPONSE);
    const uint16_t rx = (uint16_t)p[3] << 8 | p[4], ry = (uint16_t)p[5] << 8 | p[6];
    const bool down = p[0] && !(rx == 0xFFFF && ry == 0xFFFF);
    if (down) {
        hi_last_x = scale(rx, s_res_x, t_pd->w);
        hi_last_y = scale(ry, s_res_y, t_pd->h);
    }
    ls_touch_contact_t pair[2] = {{0,hi_last_x,hi_last_y}};
    unsigned n = down;
    if (s_two && down && p[0] == 2) {
        const uint16_t x2 = (uint16_t)p[8]<<8 | p[9], y2 = (uint16_t)p[10]<<8 | p[11];
        if (x2 != 0xffff && y2 != 0xffff)
            pair[n++] = (ls_touch_contact_t){1, scale(x2,s_res_x,t_pd->w), scale(y2,s_res_y,t_pd->h)};
    }
    if (ls_touch_frame) ls_touch_frame(pair,n);
    *x=hi_last_x;
    *y=hi_last_y;
    *pressed=down;
    return TOUCH_FRAME;
}
/* The panel that answered at boot says which controller is behind it. */
esp_err_t ls_touch_init(void)
{
    t_pd = ls_profile_panel();
    if (!t_pd) return ESP_ERR_INVALID_STATE;
    return t_pd->touch == LS_TOUCH_KIND_HI8561 ? hi8561_touch_init() : gt9895_init();
}
bool ls_touch_read(uint16_t *x, uint16_t *y, bool *pressed)
{
    if (!t_pd) return false;
    const touch_poll_t poll = t_pd->touch == LS_TOUCH_KIND_HI8561
        ? hi8561_touch_read(x, y, pressed) : gt9895_read(x, y, pressed);
    if (s_i2c_episode.op && poll != TOUCH_I2C_ERROR) {
        if (!s_i2c_episode.logged) touch_i2c_log(esp_timer_get_time(), true);
        s_i2c_episode.op = NULL;
        s_i2c_episode.logged = false;
    }
    return poll == TOUCH_FRAME;
}
#elif defined(LS_BOARD_PANEL_RUNTIME)
/* GT911 on a Waveshare DSI panel (ESP32-P4-NANO connector). Registers are
 * 16-bit big-endian addresses: product ID and range at 0x8140, the report
 * status at 0x814E with the first point after it. The raw report is mapped to
 * native panel pixels with the panel's swap/mirror (ls_panel_ws.h). */
#include "ls_i2c.h"
#include "ls_panel_ws.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdlib.h>
#include <string.h>
static i2c_master_dev_handle_t s_dev;
static uint16_t s_res_x, s_res_y, s_last_x, s_last_y;
static bool s_down;
static ls_touch_stats_t s_stats;
void ls_touch_stats(ls_touch_stats_t *out) { *out = s_stats; }
static esp_err_t gt_read(i2c_master_dev_handle_t d, uint16_t reg, uint8_t *p, size_t n)
{
    const uint8_t a[2] = { reg >> 8, reg & 0xFF };
    return i2c_master_transmit_receive(d, a, sizeof(a), p, n, 30);
}
static esp_err_t gt_write8(uint16_t reg, uint8_t v)
{
    const uint8_t b[3] = { reg >> 8, reg & 0xFF, v };
    return i2c_master_transmit(s_dev, b, sizeof(b), 30);
}
static esp_err_t gt_open(uint8_t *addr, i2c_master_dev_handle_t *out)
{
    static const uint8_t ADDRS[] = { 0x5D, 0x14 };
    for (size_t i = 0; i < sizeof(ADDRS); i++) {
        if (ls_i2c_probe(LS_I2C_PRIMARY, ADDRS[i], 30) != ESP_OK) continue;
        esp_err_t e = ls_i2c_device(LS_I2C_PRIMARY, ADDRS[i], 400000, out);
        if (e == ESP_OK && addr) *addr = ADDRS[i];
        return e;
    }
    return ESP_ERR_NOT_FOUND;
}
static esp_err_t gt_info(i2c_master_dev_handle_t d, char id[5], uint16_t *xr, uint16_t *yr)
{
    uint8_t p[10];
    esp_err_t e = gt_read(d, 0x8140, p, sizeof(p));
    if (e != ESP_OK) return e;
    if (id) { memcpy(id, p, 4); id[4] = 0; }
    if (xr) *xr = p[6] | (uint16_t)p[7] << 8;
    if (yr) *yr = p[8] | (uint16_t)p[9] << 8;
    return ESP_OK;
}
esp_err_t ls_touch_gt911_info(uint8_t *addr, char id[5], uint16_t *xres, uint16_t *yres)
{
    if (s_dev) return gt_info(s_dev, id, xres, yres);
    i2c_master_dev_handle_t d = NULL;
    esp_err_t e = gt_open(addr, &d);
    if (e != ESP_OK) return e;
    e = gt_info(d, id, xres, yres);
    i2c_master_bus_rm_device(d);
    return e;
}
#if defined(LS_BOARD_PANEL_M5)
/* ST7121/ST7123 touch at 0x55, 16-bit registers (M5GFX Touch_ST7123):
   0x0000 fw, 0x0005 max X/Y, 0x0009 max touches, 0x0010 bit 3 = data,
   0x0014 7-byte records (bit 7 valid, X 14 bits, Y 16 bits). */
#define ST_ADDR 0x55
#include "driver/gpio.h"
static bool s_st;
static uint8_t s_slots;
static ls_st_report_t s_report;
static portMUX_TYPE s_report_lock = portMUX_INITIALIZER_UNLOCKED;
static void st_track_reset(void);
esp_err_t ls_touch_st71xx_fw(uint8_t *fw)
{
    i2c_master_dev_handle_t d = s_st ? s_dev : NULL;
    esp_err_t e = ESP_OK;
    if (!d) {
        if ((e = ls_i2c_probe(LS_I2C_PRIMARY, ST_ADDR, 30)) != ESP_OK) return e;
        if ((e = ls_i2c_device(LS_I2C_PRIMARY, ST_ADDR, 400000, &d)) != ESP_OK) return e;
    }
    uint8_t v = 0;
    for (int i = 0; i < 6; i++) {                 /* M5GFX retries its first read six times */
        if ((e = gt_read(d, 0x0000, &v, 1)) == ESP_OK) break;
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    if (!s_st) i2c_master_bus_rm_device(d);
    if (e == ESP_OK && fw) *fw = v;
    return e;
}
esp_err_t ls_touch_st71xx_snapshot(ls_st_report_t *out)
{
    if (!out) return ESP_ERR_INVALID_ARG;
    portENTER_CRITICAL(&s_report_lock);
    *out = s_report;
    portEXIT_CRITICAL(&s_report_lock);
    return out->slots ? ESP_OK : ESP_ERR_INVALID_STATE;
}
esp_err_t ls_touch_st71xx_raw(uint8_t *adv, uint8_t *max, uint8_t rec[35])
{
    if (!adv || !max || !rec) return ESP_ERR_INVALID_ARG;
    ls_st_report_t report;
    esp_err_t e = ls_touch_st71xx_snapshot(&report);
    if (e == ESP_OK) {
        *adv = report.adv;
        *max = report.slots;
        const unsigned slots = report.slots < 5 ? report.slots : 5;
        memcpy(rec, report.records, slots * LS_ST_RECORD_BYTES);
    }
    return e;
}
static esp_err_t st_open(void)
{
    esp_err_t e = ESP_FAIL;
    for (int i = 0; i < 6 && e != ESP_OK; i++) {  /* six tries, as M5GFX */
        if (i) vTaskDelay(pdMS_TO_TICKS(50));
        e = ls_i2c_probe(LS_I2C_PRIMARY, ST_ADDR, 30);
    }
    if (e != ESP_OK) return e;
    if ((e = ls_i2c_device(LS_I2C_PRIMARY, ST_ADDR, 400000, &s_dev)) != ESP_OK) return e;
    uint8_t fw = 0, r[4] = {0};
    for (int i = 0; i < 6; i++) {
        if (i) vTaskDelay(pdMS_TO_TICKS(20));
        e = gt_read(s_dev, 0x0000, &fw, 1);
        if (e == ESP_OK) e = gt_read(s_dev, 0x0005, r, sizeof(r));
        if (e == ESP_OK) e = gt_read(s_dev, 0x0009, &s_slots, 1);
        if (e == ESP_OK && (!s_slots || s_slots > LS_ST_MAX_SLOTS)) e = ESP_ERR_INVALID_SIZE;
        if (e == ESP_OK) break;
    }
    if (e != ESP_OK) {
        ESP_LOGW("touch", "ST71xx at 0x%02X does not answer: %s", ST_ADDR, esp_err_to_name(e));
        i2c_master_bus_rm_device(s_dev); s_dev = NULL; return e;
    }
    s_res_x = (uint16_t)(r[0] << 8 | r[1]);
    s_res_y = (uint16_t)(r[2] << 8 | r[3]);
    if (!s_res_x || !s_res_y) { s_res_x = 720; s_res_y = 1280; }
    s_st = true;
    portENTER_CRITICAL(&s_report_lock);
    s_report = (ls_st_report_t){ .slots = s_slots };
    portEXIT_CRITICAL(&s_report_lock);
    ESP_LOGI("touch", "ST71%s touch at 0x%02X (fw %u), range %ux%u, slots=%u",
             fw == 1 ? "21" : fw == 3 ? "23" : "xx", ST_ADDR, fw, s_res_x, s_res_y, s_slots);
    return ESP_OK;
}
#endif
#if defined(LS_BOARD_TOUCH_CST3530)
/* CST3530 at 0x58: 32-bit big-endian register addresses, facts from M5GFX's
   Touch_CSTxxx. A report is 9 bytes at 0xD0070000: byte 3 has the finger
   count low and the key count high, then 5 bytes a point; 0xD00002AB after
   each one releases the chip's buffer. */
#define CST_ADDR 0x58
static esp_err_t cst_cmd(uint32_t reg)
{
    const uint8_t a[4] = { reg >> 24, reg >> 16, reg >> 8, reg };
    return i2c_master_transmit(s_dev, a, sizeof(a), 30);
}
static esp_err_t cst_read(uint32_t reg, uint8_t *p, size_t n)
{
    const uint8_t a[4] = { reg >> 24, reg >> 16, reg >> 8, reg };
    return i2c_master_transmit_receive(s_dev, a, sizeof(a), p, n, 30);
}
static esp_err_t cst_open(void)
{
    static const uint32_t WAKE[] = { 0xD0000400, 0xD0000400, 0xD0000000, 0xD0000C00, 0xD0000100 };
    esp_err_t e = ESP_FAIL;
    for (int i = 0; i < 5 && e != ESP_OK; i++) {
        if (i) vTaskDelay(pdMS_TO_TICKS(20));
        e = ls_i2c_probe(LS_I2C_PRIMARY, CST_ADDR, 30);
    }
    if (e != ESP_OK) return e;
    if ((e = ls_i2c_device(LS_I2C_PRIMARY, CST_ADDR, 400000, &s_dev)) != ESP_OK) return e;
    for (size_t i = 0; i < sizeof(WAKE) / sizeof(WAKE[0]) && e == ESP_OK; i++) {
        e = cst_cmd(WAKE[i]);
        if (e != ESP_OK) e = cst_cmd(WAKE[i]);
        if (i < 2) vTaskDelay(pdMS_TO_TICKS(20));
    }
    if (e != ESP_OK) {
        ESP_LOGW("touch", "CST3530 at 0x%02X does not take commands: %s", CST_ADDR, esp_err_to_name(e));
        i2c_master_bus_rm_device(s_dev); s_dev = NULL;
        return e;
    }
    s_res_x = s_res_y = 480;
    ESP_LOGI("touch", "CST3530 touch at 0x%02X, range %ux%u", CST_ADDR, s_res_x, s_res_y);
    return ESP_OK;
}
#endif
esp_err_t ls_touch_init(void)
{
    if (s_dev) return ESP_OK;
    int w, h;
    if (!ls_panel_ws_size(&w, &h)) return ESP_ERR_INVALID_STATE;
#if defined(LS_BOARD_TOUCH_CST3530)
    const esp_err_t ce = cst_open();
    if (ce == ESP_OK) { touch_multi_ready = true; s_stats.opens++; s_stats.kind = 3; }
    return ce;
#endif
    uint8_t addr = 0;
    esp_err_t e = gt_open(&addr, &s_dev);
#if defined(LS_BOARD_PANEL_M5)
    if (e != ESP_OK) {
        e = st_open();
        if (e == ESP_OK) { touch_multi_ready = true; s_stats.opens++; s_stats.kind = 2; }
        return e;
    }
#endif
    if (e != ESP_OK) return e;
    char id[5] = {0};
    if ((e = gt_info(s_dev, id, &s_res_x, &s_res_y)) != ESP_OK) {
        i2c_master_bus_rm_device(s_dev); s_dev = NULL;
        return e;
    }
    ESP_LOGI("gt911", "GT%s at 0x%02X, range %ux%u, panel %dx%d", id, addr, s_res_x, s_res_y, w, h);
    touch_multi_ready=true;
    s_stats.opens++; s_stats.kind = 1;
    return ESP_OK;
}
void ls_touch_close(void)
{
    if (!s_dev) return;
    i2c_master_bus_rm_device(s_dev);
    s_dev = NULL;
    if (s_down && ls_touch_frame) {                   /* lift what was held */
        const ls_touch_contact_t none = {0};
        ls_touch_frame(&none, 0);
    }
    s_down = false;
    s_stats.kind = 0;
#if defined(LS_BOARD_PANEL_M5)
    s_st = false;
    portENTER_CRITICAL(&s_report_lock);
    s_report = (ls_st_report_t){0};
    portEXIT_CRITICAL(&s_report_lock);
    st_track_reset();
#endif
}
static uint16_t scale(uint16_t v, uint16_t range, int native)
{
    uint32_t n = range ? (uint32_t)v * native / range : v;
    return n < (uint32_t)native ? n : native - 1;
}
static void map_point(uint16_t rx, uint16_t ry, int w, int h, const ls_panel_ws_touch_map_t *m,
                      uint16_t *tx, uint16_t *ty)
{
    *tx = m->swap_xy ? scale(ry, s_res_y, w) : scale(rx, s_res_x, w);
    *ty = m->swap_xy ? scale(rx, s_res_x, h) : scale(ry, s_res_y, h);
    if (m->mirror_x) *tx = w - 1 - *tx;
    if (m->mirror_y) *ty = h - 1 - *ty;
}
#if defined(LS_BOARD_PANEL_M5)
/* A contact that stays within ST_REST_SLOP px of where it settled for
   ST_REST_US is set aside as resting until it lifts: a thumb on the glass,
   the case lip, or a report the controller never clears. Without this one
   held contact keeps the single-point reader pressed and no tap ever lands.
   The newest
   contact that is not resting drives the single-point reader. */
#define ST_REST_US   4000000
#define ST_REST_SLOP 12
static struct { bool live, rest; uint16_t ax, ay; int64_t still_us, down_us; } s_tr[LS_ST_MAX_SLOTS];
static int s_follow = -1;    /* slot the single-point reader follows */
static void st_track_reset(void)
{
    memset(s_tr, 0, sizeof(s_tr));
    s_follow = -1;
}
/* raw: this report's contacts, indexed by hardware slot. Keeps the ones not resting in
   next[] and returns their count; *newest is next[]'s index of the newest
   one (-1 when none). */
static unsigned st_track(const ls_touch_contact_t *raw, unsigned n, ls_touch_contact_t *next, int *newest)
{
    const int64_t now = esp_timer_get_time();
    bool seen[LS_ST_MAX_SLOTS] = { false };
    unsigned m = 0;
    *newest = -1;
    for (unsigned k = 0; k < n; k++) {
        const ls_touch_contact_t c = raw[k];
        seen[c.id] = true;
        __typeof__(s_tr[0]) *t = &s_tr[c.id];
        if (!t->live) { t->live = true; t->down_us = now; t->ax = c.x; t->ay = c.y; t->still_us = now; }
        else if (abs((int)c.x - t->ax) > ST_REST_SLOP || abs((int)c.y - t->ay) > ST_REST_SLOP) {
            t->ax = c.x; t->ay = c.y; t->still_us = now;
            t->rest = false;                             /* it moved: a finger again */
        }
        if (!t->rest && now - t->still_us >= ST_REST_US) { t->rest = true; s_stats.rests++; }
        if (t->rest) continue;
        if (*newest < 0 || t->down_us >= s_tr[next[*newest].id].down_us) *newest = (int)m;
        next[m++] = c;
    }
    for (unsigned i = 0; i < s_slots; i++)
        if (!seen[i]) s_tr[i].live = s_tr[i].rest = false;
    s_stats.contacts = (uint8_t)n;
    if (n) { s_stats.raw_x = raw[0].x; s_stats.raw_y = raw[0].y; }
    return m;
}
static bool st_read(uint16_t *x, uint16_t *y, bool *pressed)
{
    const bool notified = gpio_get_level(LS_BOARD_TOUCH_INT_GPIO) == 0;
    ls_st_report_t report = { .slots = s_slots };
    if (gt_read(s_dev, 0x0010, &report.adv, 1) != ESP_OK) return false;
    if (!(report.adv & 0x08) && !notified) {
        /* A poll between controller reports carries no new finger state. */
        *x = s_last_x; *y = s_last_y; *pressed = s_down;
        return true;
    }
    ls_touch_contact_t raw[LS_ST_MAX_SLOTS], next[LS_ST_MAX_SLOTS];
    unsigned n = 0;
    if (report.adv & 0x08) {
        /* Sitronix protocol A 6.6: reaching the last hardware slot
           acknowledges this report, including a report with no valid IDs. */
        if (gt_read(s_dev, 0x0014, (uint8_t *)report.records, s_slots * LS_ST_RECORD_BYTES) != ESP_OK)
            return false;
        int w = 0, h = 0;
        ls_panel_ws_touch_map_t m = {0};
        if (!ls_panel_ws_size(&w, &h) || w < 1 || h < 1) return false;
        ls_panel_ws_touch_map(&m);
        for (unsigned i = 0; i < s_slots; i++) {
            const uint8_t *q = report.records[i];
            if (!(q[0] & 0x80)) continue;
            uint16_t tx, ty;
            map_point((uint16_t)((q[0] & 0x3F) << 8 | q[1]), (uint16_t)(q[2] << 8 | q[3]), w, h, &m, &tx, &ty);
            raw[n++] = (ls_touch_contact_t){ (uint16_t)i, tx, ty };
        }
    }
    portENTER_CRITICAL(&s_report_lock);
    report.seq = s_report.seq + 1;
    s_report = report;
    portEXIT_CRITICAL(&s_report_lock);
    int newest;
    const unsigned live = st_track(raw, n, next, &newest);
    /* The press ends because the contact it followed went to rest, not
       because a finger lifted: no tap. */
    if (s_down && !live && s_follow >= 0 && s_tr[s_follow].rest) s_cancel = true;
    s_follow = newest >= 0 ? next[newest].id : -1;
    /* No coordinates is a lift: report it once, not every poll. */
    if (live || s_down) {
        if (ls_touch_frame) ls_touch_frame(next, live > 5 ? 5 : live);
        s_stats.events++;
        if (!s_down && live) s_stats.presses++;
        if (s_down && !live) s_stats.releases++;
        s_down = live > 0;
        if (live) { s_last_x = next[newest].x; s_last_y = next[newest].y; }
    }
    *x = s_last_x; *y = s_last_y; *pressed = s_down;
    return true;
}
#endif
#if defined(LS_BOARD_TOUCH_CST3530)
static bool cst_touch_read(uint16_t *x, uint16_t *y, bool *pressed)
{
    static uint8_t s_empty;
    uint8_t p[9 + 6 * 5] = {0};
    if (cst_read(0xD0070000, p, 9) != ESP_OK) return bus_fault();
    unsigned n = p[3] & 0x0F, keys = p[3] >> 4;
    unsigned extra = n + keys > 1 ? (n + keys - 1) * 5 : 0;
    if (extra > sizeof(p) - 9) extra = sizeof(p) - 9;
    const bool read = !extra || i2c_master_receive(s_dev, p + 9, extra, 30) == ESP_OK;
    if (cst_cmd(0xD00002AB) != ESP_OK || !read) return bus_fault();
    if (!(p[8] >> 4)) n = 0;
    int w = 0, h = 0;
    ls_panel_ws_touch_map_t m = {0};
    if (!ls_panel_ws_size(&w, &h) || w < 1 || h < 1) return false;
    ls_panel_ws_touch_map(&m);
    ls_touch_contact_t next[5];
    unsigned got = 0;
    for (unsigned i = 0; i < n && got < 5; i++) {
        const unsigned at = 4 + (keys + i) * 5;          /* key records come first */
        if (at + 4 > sizeof(p)) break;
        const uint8_t *q = p + at;
        uint16_t tx, ty;
        map_point((uint16_t)(q[0] | (q[3] & 0x0F) << 8), (uint16_t)(q[1] | (q[3] & 0xF0) << 4), w, h, &m, &tx, &ty);
        next[got++] = (ls_touch_contact_t){ (uint16_t)i, tx, ty };
    }
    /* One empty report between two with a finger down is not a lift. */
    s_empty = got ? 0 : s_empty < 2 ? s_empty + 1 : 2;
    if (got || (s_down && s_empty >= 2)) {
        if (ls_touch_frame) ls_touch_frame(next, got);
        s_stats.events++;
        if (!s_down && got) s_stats.presses++;
        if (s_down && !got) s_stats.releases++;
        s_down = got > 0;
        s_stats.contacts = (uint8_t)got;
        if (got) { s_last_x = next[0].x; s_last_y = next[0].y; s_stats.raw_x = next[0].x; s_stats.raw_y = next[0].y; }
    }
    *x = s_last_x; *y = s_last_y; *pressed = s_down;
    return true;
}
#endif
static bool touch_read_once(uint16_t *x, uint16_t *y, bool *pressed);
bool ls_touch_read(uint16_t *x, uint16_t *y, bool *pressed)
{
    if (!s_dev) return false;
    const bool ok = touch_read_once(x, y, pressed);
    if (ok) s_stats.reads++; else s_stats.fails++;
    return ok;
}
static bool touch_read_once(uint16_t *x, uint16_t *y, bool *pressed)
{
#if defined(LS_BOARD_PANEL_M5)
    if (s_st) return st_read(x, y, pressed);
#endif
#if defined(LS_BOARD_TOUCH_CST3530)
    return cst_touch_read(x, y, pressed);
#endif
    uint8_t status;
    if (gt_read(s_dev,0x814E,&status,1)!=ESP_OK) return bus_fault();
    if(status & 0x80) {
        unsigned n=status & 15;
        if(n>5)return bus_fault();
        uint8_t p[40];
        if(n && gt_read(s_dev,0x814F,p,n*8)!=ESP_OK)return bus_fault();
        int w=0,h=0;ls_panel_ws_touch_map_t m={0};
        if(!ls_panel_ws_size(&w,&h) || w<1 || h<1)return false;
        ls_panel_ws_touch_map(&m);
        ls_touch_contact_t next[5];
        for(unsigned i=0;i<n;i++) {
            const uint8_t *q=p+i*8;
            uint16_t rx=q[1]|(uint16_t)q[2]<<8,ry=q[3]|(uint16_t)q[4]<<8;
            uint16_t tx=m.swap_xy?scale(ry,s_res_y,w):scale(rx,s_res_x,w);
            uint16_t ty=m.swap_xy?scale(rx,s_res_x,h):scale(ry,s_res_y,h);
            if (m.mirror_x) tx = w - 1 - tx;
            if (m.mirror_y) ty = h - 1 - ty;
            next[i]=(ls_touch_contact_t){q[0]&15,tx,ty};
            for(unsigned j=0;j<i;j++)if(next[j].id==next[i].id)return false;
        }
        if(gt_write8(0x814E,0)!=ESP_OK)return bus_fault();
        if (ls_touch_frame) ls_touch_frame(next, n);
        s_stats.events++;
        s_down = n > 0;
        if(n){s_last_x=next[0].x;s_last_y=next[0].y;}
    }
    *x=s_last_x;*y=s_last_y;*pressed=s_down;return true;
}

#else
esp_err_t ls_touch_init(void) { return ESP_ERR_NOT_SUPPORTED; }
bool ls_touch_read(uint16_t *x, uint16_t *y, bool *pressed) { (void)x;(void)y;(void)pressed; return false; }
#endif
