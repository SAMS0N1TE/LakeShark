/* Tab5 ST7123 touch at 0x55, no GT911 on the bus. */
#include "ls_i2c.h"
#include "ls_panel_ws.h"
#include "ls_touch.h"
#include "ls_test.h"
#include "driver/i2c_master.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <string.h>

static uint8_t fw = 3, adv, max_touch = 5;
static uint8_t range[4] = { 0x02, 0xCF, 0x04, 0xFF };   /* 719 x 1279 */
static uint8_t rec[5 * 7];
static bool mirror_x;
static unsigned frames, count;
static ls_touch_contact_t contacts[5];
static int bad_reads;

void vTaskDelay(TickType_t t) { (void)t; }

esp_err_t ls_i2c_probe(ls_i2c_bus_id_t b, uint8_t a, int t)
{
    (void)b; (void)t;
    return a == 0x55 ? ESP_OK : ESP_ERR_NOT_FOUND;     /* no GT911 at 0x5D or 0x14 */
}
esp_err_t ls_i2c_device(ls_i2c_bus_id_t b, uint8_t a, uint32_t hz, i2c_master_dev_handle_t *out)
{
    (void)b; (void)hz;
    LS_EQ_INT(a, 0x55);
    *out = (i2c_master_dev_handle_t)(intptr_t)a;
    return ESP_OK;
}
esp_err_t i2c_master_bus_rm_device(i2c_master_dev_handle_t d) { (void)d; return ESP_OK; }
esp_err_t i2c_master_transmit(i2c_master_dev_handle_t d, const uint8_t *tx, size_t n, int t)
{
    (void)d; (void)tx; (void)n; (void)t;
    return ESP_OK;
}
esp_err_t i2c_master_transmit_receive(i2c_master_dev_handle_t d, const uint8_t *tx, size_t nt,
                                      uint8_t *rx, size_t nr, int t)
{
    (void)d; (void)t;
    LS_EQ_INT((int)nt, 2);
    const unsigned reg = (unsigned)tx[0] << 8 | tx[1];
    memset(rx, 0, nr);
    switch (reg) {
    case 0x0000: if (nr != 1) bad_reads++; rx[0] = fw; break;
    case 0x0005: if (nr != 4) bad_reads++; memcpy(rx, range, nr < 4 ? nr : 4); break;
    case 0x0009: if (nr != 1) bad_reads++; rx[0] = max_touch; break;
    case 0x0010: if (nr != 1) bad_reads++; rx[0] = adv; break;
    case 0x0014: if (nr > sizeof(rec) || nr % 7) bad_reads++; memcpy(rx, rec, nr); break;
    default: bad_reads++; return ESP_FAIL;
    }
    return ESP_OK;
}
bool ls_panel_ws_size(int *w, int *h) { *w = 720; *h = 1280; return true; }
bool ls_panel_ws_touch_map(ls_panel_ws_touch_map_t *m)
{
    *m = (ls_panel_ws_touch_map_t){ .mirror_x = mirror_x };
    return true;
}
void ls_touch_frame(const ls_touch_contact_t *p, unsigned n)
{
    LS_CHECK(n <= 5);
    memcpy(contacts, p, n * sizeof(*p));
    count = n;
    frames++;
}

static void finger(unsigned slot, bool valid, unsigned x, unsigned y)
{
    uint8_t *q = rec + slot * 7;
    q[0] = (uint8_t)((valid ? 0x80 : 0) | ((x >> 8) & 0x3F));
    q[1] = (uint8_t)x;
    q[2] = (uint8_t)(y >> 8);
    q[3] = (uint8_t)y;
    q[4] = 9;      /* area */
    q[5] = 40;     /* intensity */
}

LS_CASE(st7123_touch_found_without_a_gt911)
{
    uint16_t x, y;
    bool down;
    LS_CHECK(!ls_touch_multitouch());
    LS_EQ_INT(ls_touch_init(), ESP_OK);
    LS_CHECK(ls_touch_multitouch());
    uint8_t v = 0;
    LS_EQ_INT(ls_touch_st71xx_fw(&v), ESP_OK);
    LS_EQ_INT(v, 3);

    /* Nothing reported: no frame, not pressed. */
    adv = 0;
    LS_CHECK(ls_touch_read(&x, &y, &down));
    LS_CHECK(!down);
    LS_EQ_INT((int)frames, 0);

    /* One finger in slot 0, an invalid record in slot 1. */
    memset(rec, 0, sizeof(rec));
    finger(0, true, 100, 200);
    finger(1, false, 600, 600);
    adv = 0x08;
    LS_CHECK(ls_touch_read(&x, &y, &down));
    LS_CHECK(down);
    LS_EQ_INT((int)frames, 1);
    LS_EQ_INT((int)count, 1);
    LS_EQ_INT(contacts[0].id, 0);
    LS_EQ_INT(contacts[0].x, 100);
    LS_EQ_INT(contacts[0].y, 200);
    LS_EQ_INT(x, 100);
    LS_EQ_INT(y, 200);

    /* The far corner maps to the last pixel, not past it. */
    finger(0, true, 719, 1279);
    finger(1, true, 360, 640);
    LS_CHECK(ls_touch_read(&x, &y, &down));
    LS_EQ_INT((int)count, 2);
    LS_EQ_INT(contacts[0].x, 719);
    LS_EQ_INT(contacts[0].y, 1279);
    LS_EQ_INT(contacts[1].id, 1);
    LS_EQ_INT(contacts[1].x, 360);

    /* A mirrored panel turns X around. */
    mirror_x = true;
    finger(1, false, 0, 0);
    finger(0, true, 10, 20);
    LS_CHECK(ls_touch_read(&x, &y, &down));
    LS_EQ_INT(contacts[0].x, 709);
    LS_EQ_INT(contacts[0].y, 20);
    mirror_x = false;

    /* Lift: one empty frame, then quiet. */
    const unsigned before = frames;
    adv = 0;
    LS_CHECK(ls_touch_read(&x, &y, &down));
    LS_CHECK(!down);
    LS_EQ_INT((int)frames, (int)before + 1);
    LS_EQ_INT((int)count, 0);
    LS_CHECK(ls_touch_read(&x, &y, &down));
    LS_EQ_INT((int)frames, (int)before + 1);

    /* Coordinates flagged but every record invalid reads as a lift too. */
    memset(rec, 0, sizeof(rec));
    adv = 0x08;
    LS_CHECK(ls_touch_read(&x, &y, &down));
    LS_CHECK(!down);
    LS_EQ_INT((int)frames, (int)before + 1);

    LS_EQ_INT(bad_reads, 0);
}
