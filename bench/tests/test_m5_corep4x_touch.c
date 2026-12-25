/* CoreP4X CST3530 touch at 0x58: reports, turns, lifts and a dead bus. */
#include "ls_i2c.h"
#include "ls_panel_ws.h"
#include "ls_touch.h"
#include "ls_test.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <string.h>

static uint8_t rep[39];
static bool mirror, dead, absent;
static int acks, asleep;
static unsigned count;
static ls_touch_contact_t got[5];

void vTaskDelay(TickType_t t) { (void)t; }
esp_err_t ls_i2c_probe(ls_i2c_bus_id_t b, uint8_t a, int t)
{ (void)b; (void)t; LS_EQ_INT(a, 0x58); return absent ? ESP_ERR_NOT_FOUND : ESP_OK; }
esp_err_t ls_i2c_device(ls_i2c_bus_id_t b, uint8_t a, uint32_t hz, i2c_master_dev_handle_t *out)
{ (void)b; (void)hz; *out = (i2c_master_dev_handle_t)(intptr_t)a; return ESP_OK; }
esp_err_t i2c_master_bus_rm_device(i2c_master_dev_handle_t d) { (void)d; return ESP_OK; }
static uint32_t reg(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
esp_err_t i2c_master_transmit(i2c_master_dev_handle_t d, const uint8_t *tx, size_t n, int t)
{
    (void)d; (void)t;
    LS_EQ_INT((int)n, 4);
    if (asleep > 0) { asleep--; return ESP_FAIL; }      /* the first one only wakes it */
    if (dead) return ESP_FAIL;
    if (reg(tx) == 0xD00002AB) acks++;
    return ESP_OK;
}
esp_err_t i2c_master_transmit_receive(i2c_master_dev_handle_t d, const uint8_t *tx, size_t nt,
                                      uint8_t *rx, size_t nr, int t)
{
    (void)d; (void)t;
    LS_EQ_INT((int)nt, 4);
    LS_CHECK(reg(tx) == 0xD0070000 && nr == 9);
    if (dead) return ESP_FAIL;
    memcpy(rx, rep, nr);
    return ESP_OK;
}
esp_err_t i2c_master_receive(i2c_master_dev_handle_t d, uint8_t *rx, size_t nr, int t)
{ (void)d; (void)t; LS_CHECK(nr <= sizeof(rep) - 9); memcpy(rx, rep + 9, nr); return dead ? ESP_FAIL : ESP_OK; }
bool ls_panel_ws_size(int *w, int *h) { *w = *h = 480; return true; }
bool ls_panel_ws_touch_map(ls_panel_ws_touch_map_t *m)
{ *m = (ls_panel_ws_touch_map_t){ false, mirror, mirror }; return true; }
void ls_touch_frame(const ls_touch_contact_t *p, unsigned n) { count = n; memcpy(got, p, n * sizeof(*p)); }

static void report(unsigned n, const unsigned (*xy)[2])
{
    memset(rep, 0, sizeof(rep));
    rep[3] = (uint8_t)n;
    for (unsigned i = 0; i < n; i++) {
        uint8_t *q = rep + 4 + i * 5;
        q[0] = (uint8_t)xy[i][0]; q[1] = (uint8_t)xy[i][1];
        q[3] = (uint8_t)((xy[i][0] >> 8 & 15) | (xy[i][1] >> 8 & 15) << 4);
        q[4] = 0x60;
    }
}
static bool rd(uint16_t *x, uint16_t *y) { bool d = false; LS_CHECK(ls_touch_read(x, y, &d)); return d; }

LS_CASE(finger_positions_follow_the_glass_and_lift_once)
{
    uint16_t x = 0, y = 0;
    ls_touch_close();
    asleep = 1;
    LS_EQ_INT(ls_touch_init(), ESP_OK);
    static const unsigned A[2][2] = { { 300, 17 }, { 5, 460 } };
    report(2, A);
    acks = 0;
    LS_CHECK(rd(&x, &y));
    LS_EQ_INT(x, 300); LS_EQ_INT(y, 17);
    LS_EQ_INT((int)count, 2);
    LS_EQ_INT(got[1].x, 5); LS_EQ_INT(got[1].y, 460);
    LS_EQ_INT(acks, 1);
    mirror = true;                                     /* panel madctl 3 */
    LS_CHECK(rd(&x, &y));
    LS_EQ_INT(x, 179); LS_EQ_INT(y, 462);
    mirror = false;
    report(0, NULL);
    LS_CHECK(rd(&x, &y));                              /* one empty report: still down */
    LS_CHECK(!rd(&x, &y));
    LS_EQ_INT((int)count, 0);
}
LS_CASE(a_dead_bus_is_an_error_not_a_touch)
{
    uint16_t x, y; bool d = true;
    ls_touch_close();
    dead = absent = false;
    LS_EQ_INT(ls_touch_init(), ESP_OK);
    dead = true;
    LS_CHECK(!ls_touch_read(&x, &y, &d));
    dead = false;
    ls_touch_close();
    absent = true;
    LS_CHECK(ls_touch_init() != ESP_OK);
    absent = false;
}
