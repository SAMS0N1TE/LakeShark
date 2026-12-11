/* Tab5 ST7123 touch at 0x55, no GT911 on the bus. */
#include "ls_i2c.h"
#include "ls_panel_ws.h"
#include "ls_touch.h"
#include "ls_test.h"
#include "driver/i2c_master.h"
#include "driver/gpio.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <string.h>

static uint8_t fw = 3, adv, max_touch = 5;
static uint8_t range[4] = { 0x02, 0xCF, 0x04, 0xFF };   /* 719 x 1279 */
static uint8_t rec[10 * 7];
static bool mirror_x;
static unsigned frames, count;
static ls_touch_contact_t contacts[5];
static int bad_reads;
static int probe_misses, adv_fails;
static bool int_high, latched, lift_waiting, fail_records;
static unsigned wire_reads, acknowledgements;

int gpio_get_level(gpio_num_t gpio) { LS_EQ_INT(gpio, 23); return int_high; }

void vTaskDelay(TickType_t t) { (void)t; }

esp_err_t ls_i2c_probe(ls_i2c_bus_id_t b, uint8_t a, int t)
{
    (void)b; (void)t;
    if (a == 0x55 && probe_misses > 0) { probe_misses--; return ESP_ERR_NOT_FOUND; }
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
    wire_reads++;
    memset(rx, 0, nr);
    switch (reg) {
    case 0x0000: if (nr != 1) bad_reads++; rx[0] = fw; break;
    case 0x0005: if (nr != 4) bad_reads++; memcpy(rx, range, nr < 4 ? nr : 4); break;
    case 0x0009: if (nr != 1) bad_reads++; rx[0] = max_touch; break;
    case 0x0010: if (nr != 1) bad_reads++; if (adv_fails) return ESP_ERR_TIMEOUT; rx[0] = adv; break;
    case 0x0014:
        if (nr > sizeof(rec) || nr % 7) { bad_reads++; return ESP_FAIL; }
        if (fail_records) return ESP_ERR_TIMEOUT;
        memcpy(rx, rec, nr);
        if (latched && nr == 7u * max_touch) {
            acknowledgements++;
            memset(rec, 0, sizeof(rec));
            adv = lift_waiting ? 0x08 : 0;
            int_high = !lift_waiting;
            lift_waiting = false;
        }
        break;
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

/* Cases run last-defined first: this one runs after the ones below. */
LS_CASE(st7121_acknowledges_all_slots_and_diagnostics_cannot_consume_a_lift)
{
    ls_touch_close();
    max_touch = 10;
    fw = 1;
    LS_EQ_INT(ls_touch_init(), ESP_OK);
    uint16_t x, y;
    bool down;
    ls_st_report_t report;
    latched = true;
    adv = 0x08;
    int_high = false;
    memset(rec, 0, sizeof(rec));
    finger(9, true, 250, 340);
    fail_records = true;
    LS_CHECK(!ls_touch_read(&x, &y, &down));
    LS_EQ_INT(ls_touch_st71xx_snapshot(&report), ESP_OK);
    LS_EQ_INT(report.seq, 0);
    LS_EQ_INT(acknowledgements, 0);
    fail_records = false;
    lift_waiting = true;
    LS_CHECK(ls_touch_read(&x, &y, &down) && down);
    LS_EQ_INT(contacts[0].id, 9);
    LS_EQ_INT(x, 250);
    LS_EQ_INT(acknowledgements, 1);
    const unsigned before = wire_reads;
    LS_EQ_INT(ls_touch_st71xx_snapshot(&report), ESP_OK);
    uint8_t old_adv, old_slots, old_records[35];
    LS_EQ_INT(ls_touch_st71xx_raw(&old_adv, &old_slots, old_records), ESP_OK);
    LS_EQ_INT(old_slots, 10);
    LS_EQ_INT(old_adv, 8);
    LS_EQ_INT(wire_reads, before);
    LS_EQ_INT(report.slots, 10);
    LS_EQ_INT(report.seq, 1);
    LS_CHECK(report.records[9][0] & 0x80);
    LS_CHECK(ls_touch_read(&x, &y, &down) && !down);
    LS_EQ_INT(acknowledgements, 2);
    LS_EQ_INT(ls_touch_st71xx_snapshot(&report), ESP_OK);
    LS_EQ_INT(report.seq, 2);

    /* More than five valid IDs still fit the UI contract. A later quiet poll
       must preserve the press until the controller reports a real lift. */
    for (unsigned i = 0; i < 10; i++) finger(i, true, 100+i, 200);
    adv = 0x08;
    LS_CHECK(ls_touch_read(&x, &y, &down) && down);
    LS_EQ_INT(count, 5);
    LS_CHECK(int_high && !adv);
    LS_CHECK(ls_touch_read(&x, &y, &down) && down);
    adv = 0x08;                    /* fresh report with every slot invalid */
    LS_CHECK(ls_touch_read(&x, &y, &down) && !down);
    ls_touch_close();
    LS_EQ_INT(ls_touch_st71xx_snapshot(&report), ESP_ERR_INVALID_STATE);
    max_touch = 11;
    LS_CHECK(ls_touch_init() != ESP_OK);
    max_touch = 0;
    LS_CHECK(ls_touch_init() != ESP_OK);
    max_touch = 5;
    latched = int_high = false;
    fw = 3;
}

LS_CASE(st7123_resting_contact_set_aside)
{
    uint16_t x, y;
    bool down;
    ls_touch_close();
    LS_EQ_INT(ls_touch_init(), ESP_OK);
    ls_shim_time_set(1000000);
    ls_touch_stats_t st;
    ls_touch_stats(&st);
    const unsigned rests = st.rests;

    /* A thumb settles in slot 0 and stays: pressed for 4 s, then set aside
       as resting, and that lift is no tap. */
    memset(rec, 0, sizeof(rec));
    finger(0, true, 30, 1200);
    adv = 0x08;
    LS_CHECK(ls_touch_read(&x, &y, &down));
    LS_CHECK(down);
    LS_EQ_INT(x, 30);
    ls_shim_time_advance(3900000);
    finger(0, true, 34, 1195);                  /* jitter inside the slop */
    LS_CHECK(ls_touch_read(&x, &y, &down));
    LS_CHECK(down);
    LS_CHECK(!ls_touch_cancel_take());
    ls_shim_time_advance(200000);
    const unsigned before = frames;
    LS_CHECK(ls_touch_read(&x, &y, &down));
    LS_CHECK(!down);
    LS_EQ_INT((int)frames, (int)before + 1);   /* one lift frame */
    LS_EQ_INT((int)count, 0);
    LS_CHECK(ls_touch_cancel_take());
    LS_CHECK(!ls_touch_cancel_take());          /* once */
    ls_touch_stats(&st);
    LS_EQ_INT((int)st.rests, (int)rests + 1);
    LS_EQ_INT(st.contacts, 1);
    LS_EQ_INT(st.raw_x, 34);

    /* Still resting: quiet, no events. */
    const unsigned events = st.events;
    ls_shim_time_advance(500000);
    LS_CHECK(ls_touch_read(&x, &y, &down));
    LS_CHECK(!down);
    ls_touch_stats(&st);
    LS_EQ_INT((int)st.events, (int)events);

    /* A tap in slot 1 beside the resting thumb lands as an ordinary press
       and a real lift (no cancel). */
    finger(1, true, 400, 500);
    LS_CHECK(ls_touch_read(&x, &y, &down));
    LS_CHECK(down);
    LS_EQ_INT(x, 400);
    LS_EQ_INT(y, 500);
    LS_EQ_INT((int)count, 1);
    LS_EQ_INT(contacts[0].id, 1);
    finger(1, false, 0, 0);
    ls_shim_time_advance(100000);
    LS_CHECK(ls_touch_read(&x, &y, &down));
    LS_CHECK(!down);
    LS_CHECK(!ls_touch_cancel_take());

    /* With two live fingers, the newest one drives the single point. */
    finger(0, false, 0, 0);
    LS_CHECK(ls_touch_read(&x, &y, &down));    /* the thumb lifts: tracking clears */
    finger(0, true, 100, 100);
    LS_CHECK(ls_touch_read(&x, &y, &down));
    LS_EQ_INT(x, 100);
    ls_shim_time_advance(50000);
    finger(2, true, 600, 900);
    LS_CHECK(ls_touch_read(&x, &y, &down));
    LS_EQ_INT(x, 600);
    LS_EQ_INT(y, 900);
    LS_EQ_INT((int)count, 2);

    /* The resting thumb moves away: a finger again. */
    memset(rec, 0, sizeof(rec));
    LS_CHECK(ls_touch_read(&x, &y, &down));
    finger(0, true, 50, 50);
    LS_CHECK(ls_touch_read(&x, &y, &down));
    ls_shim_time_advance(4100000);
    LS_CHECK(ls_touch_read(&x, &y, &down));
    LS_CHECK(!down);
    LS_CHECK(ls_touch_cancel_take());
    finger(0, true, 200, 50);
    LS_CHECK(ls_touch_read(&x, &y, &down));
    LS_CHECK(down);
    LS_EQ_INT(x, 200);
    memset(rec, 0, sizeof(rec));
    LS_CHECK(ls_touch_read(&x, &y, &down));
    LS_CHECK(!down);
    LS_CHECK(!ls_touch_cancel_take());
    LS_EQ_INT(bad_reads, 0);
}

LS_CASE(st7123_slow_to_answer_counted_and_reopened)
{
    uint16_t x, y;
    bool down;
    ls_touch_stats_t st;
    ls_touch_stats(&st);
    const unsigned opens = st.opens;

    /* Held finger, then the controller is closed: a lift goes out. */
    memset(rec, 0, sizeof(rec));
    finger(0, true, 50, 60);
    adv = 0x08;
    LS_CHECK(ls_touch_read(&x, &y, &down));
    LS_CHECK(down);
    const unsigned before = frames;
    ls_touch_close();
    LS_EQ_INT((int)frames, (int)before + 1);
    LS_EQ_INT((int)count, 0);
    LS_CHECK(!ls_touch_read(&x, &y, &down));

    /* Missing for the first few probes: found on a later try. */
    probe_misses = 3;
    LS_EQ_INT(ls_touch_init(), ESP_OK);
    LS_EQ_INT(probe_misses, 0);
    ls_touch_stats(&st);
    LS_EQ_INT((int)st.opens, (int)opens + 1);
    LS_EQ_INT(st.kind, 2);

    /* Missing on every probe: a clean error, nothing opened. */
    ls_touch_close();
    probe_misses = 100;
    LS_CHECK(ls_touch_init() != ESP_OK);
    probe_misses = 0;
    LS_EQ_INT(ls_touch_init(), ESP_OK);

    /* Reads and failures are counted, events follow the frames. */
    ls_touch_stats(&st);
    const unsigned reads = st.reads, fails = st.fails, events = st.events;
    adv = 0;
    LS_CHECK(ls_touch_read(&x, &y, &down));
    adv_fails = 1;
    LS_CHECK(!ls_touch_read(&x, &y, &down));
    adv_fails = 0;
    finger(0, true, 70, 80);
    adv = 0x08;
    LS_CHECK(ls_touch_read(&x, &y, &down));
    ls_touch_stats(&st);
    LS_EQ_INT((int)st.reads, (int)reads + 2);
    LS_EQ_INT((int)st.fails, (int)fails + 1);
    LS_EQ_INT((int)st.events, (int)events + 1);
    LS_EQ_INT(bad_reads, 0);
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
