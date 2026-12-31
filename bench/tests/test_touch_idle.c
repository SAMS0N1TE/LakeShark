#include "ls_test.h"
#include "ls_touch.h"
#include "ls_i2c.h"
#include "ls_profile.h"
#include "ls_board_hw.h"
#include "esp_timer.h"
#include <string.h>

static const ls_panel_desc_t amoled = { .kind = LS_PANEL_KIND_RM69A10, .w = 568, .h = 1232,
    .touch = LS_TOUCH_KIND_GT9895, .touch_addr = 0x5d };
const ls_panel_desc_t *ls_profile_panel(void) { return &amoled; }
esp_err_t ls_board_hw_touch_reset(void) { return ESP_OK; }
static uint8_t report[90];
static unsigned reads, bytes, acks;
static bool fail_read, fail_ack;
static unsigned radio_samples;
bool ls_lora_is_transmitting(void) { ++radio_samples; return false; }
bool ls_lora_is_receiving(void) { return true; }
bool ls_lora_fsk_active(void) { return false; }
bool ls_nvs_active(void) { return true; }
bool esp_libusb_streaming(void) { return true; }
static void sum(uint8_t *p, unsigned n)
{
    unsigned total = 0;
    for (unsigned i = 0; i < n - 2; ++i) total += p[i];
    p[n - 2] = total; p[n - 1] = total >> 8;
}
esp_err_t ls_i2c_probe(ls_i2c_bus_id_t bus, uint8_t addr, int timeout) { return ESP_OK; }
esp_err_t ls_i2c_device(ls_i2c_bus_id_t bus, uint8_t addr, uint32_t hz,
                       i2c_master_dev_handle_t *out) { *out = (void *)1; return ESP_OK; }
esp_err_t i2c_master_bus_rm_device(i2c_master_dev_handle_t dev) { return ESP_OK; }
esp_err_t i2c_master_transmit_receive(i2c_master_dev_handle_t dev,
    const uint8_t *tx, size_t tx_n, uint8_t *rx, size_t rx_n, int timeout)
{
    uint32_t reg = (uint32_t)tx[0] << 24 | (uint32_t)tx[1] << 16 | (uint32_t)tx[2] << 8 | tx[3];
    memset(rx, 0, rx_n);
    if (reg == 0x10014) { memcpy(rx + 10, "9895", 4); sum(rx, rx_n); }
    else if (reg == 0x10070) {
        rx[0] = 87;
        if (rx_n > 2) { rx[83] = 2; sum(rx, rx_n); }
    } else {
        LS_EQ_UINT(reg, 0x20000); ++reads; bytes += rx_n;
        if (fail_read) return ESP_FAIL;
        memcpy(rx, report, rx_n);
    }
    return ESP_OK;
}
esp_err_t i2c_master_transmit(i2c_master_dev_handle_t dev,
    const uint8_t *tx, size_t n, int timeout)
{
    LS_EQ_UINT(n, 5); LS_EQ_INT(tx[4], 0); ++acks;
    if (fail_ack) return ESP_FAIL;
    report[0] = 0; return ESP_OK;
}
LS_CASE(idle_reads_only_ready_byte_and_reports_keep_checksums_and_ack)
{
    LS_EQ_INT(ls_touch_init(), ESP_OK);
    uint16_t x = 0, y = 0; bool down = false;
    for (int i = 0; i < 100; ++i) LS_CHECK(!ls_touch_read(&x, &y, &down));
    LS_EQ_UINT(reads, 100); LS_EQ_UINT(bytes, 100); LS_EQ_UINT(acks, 0);
    report[0] = 0x80; report[2] = 1;
    report[10] = 0x12; report[11] = 2; /* native centre */
    report[12] = 0xb0; report[13] = 4;
    sum(report, 8); sum(report + 8, 10);
    LS_CHECK(ls_touch_read(&x, &y, &down)); LS_CHECK(down);
    LS_EQ_UINT(x, 284); LS_EQ_UINT(y, 616); LS_EQ_UINT(acks, 1);
    report[0] = 0x80; report[2] = 0; sum(report, 8);
    LS_CHECK(ls_touch_read(&x, &y, &down)); LS_CHECK(!down);
    LS_EQ_UINT(x, 284); LS_EQ_UINT(y, 616); LS_EQ_UINT(acks, 2);
    report[0] = 0x80; report[2] = 1; sum(report, 8); report[7] ^= 1;
    LS_CHECK(!ls_touch_read(&x, &y, &down)); LS_EQ_UINT(acks, 2);
    sum(report, 8); report[17] ^= 1;
    LS_CHECK(!ls_touch_read(&x, &y, &down)); LS_EQ_UINT(acks, 2);
    sum(report + 8, 10); fail_ack = true;
    LS_CHECK(!ls_touch_read(&x, &y, &down)); fail_ack = false;
    fail_read = true; LS_CHECK(!ls_touch_read(&x, &y, &down)); fail_read = false;
    LS_CHECK(ls_touch_read(&x, &y, &down)); LS_CHECK(down);
}

/* LS-1246: an idle poll returns false as a failed one does, so `display`
   counted nobody touching as failures (15211 on a board left alone). Only a
   bus error or a report that fails its checksum counts. */
LS_CASE(only_bus_errors_and_bad_reports_count_as_errors_not_idle)
{
    LS_EQ_INT(ls_touch_init(), ESP_OK);
    uint16_t x = 0, y = 0; bool down = false;
    report[0] = 0;
    unsigned before = ls_touch_bus_errors();
    for (int i = 0; i < 50; ++i) LS_CHECK(!ls_touch_read(&x, &y, &down));
    LS_EQ_UINT(ls_touch_bus_errors() - before, 0);
    fail_read = true; LS_CHECK(!ls_touch_read(&x, &y, &down)); fail_read = false;
    LS_EQ_UINT(ls_touch_bus_errors() - before, 1);
    report[0] = 0x80; report[2] = 1; sum(report, 8); report[7] ^= 1;
    LS_CHECK(!ls_touch_read(&x, &y, &down));
    LS_EQ_UINT(ls_touch_bus_errors() - before, 2);
    sum(report, 8); sum(report + 8, 10); fail_ack = true;
    LS_CHECK(!ls_touch_read(&x, &y, &down)); fail_ack = false;
    LS_EQ_UINT(ls_touch_bus_errors() - before, 3);
    /* The other case counts reads and acks from zero. */
    memset(report, 0, sizeof(report)); reads = bytes = acks = 0;
}

static unsigned live;
static ls_touch_contact_t second;
void ls_touch_frame(const ls_touch_contact_t *p,unsigned n)
{
    live=n;
    if(n==2) second=p[1];
}
LS_CASE(pair_is_atomic_and_lifts)
{
    LS_EQ_INT(ls_touch_init(),ESP_OK);
    LS_CHECK(ls_touch_multitouch());
    uint16_t x,y;
    bool down;
    memset(report,0,sizeof report);
    report[0]=0x80; report[2]=2; report[16]=0x10;
    report[18]=0x12; report[19]=2; report[20]=0xb0; report[21]=4;
    sum(report,8); sum(report+8,18);
    LS_CHECK(ls_touch_read(&x,&y,&down)); LS_EQ_UINT(live,2);
    LS_EQ_UINT(second.x,284); LS_EQ_UINT(second.y,616);
    report[0]=0x80; report[19]^=1;
    LS_CHECK(!ls_touch_read(&x,&y,&down)); LS_EQ_UINT(live,2);
    report[2]=0; sum(report,8);
    LS_CHECK(ls_touch_read(&x,&y,&down)); LS_EQ_UINT(live,0);
    reads=bytes=acks=0;
}

LS_CASE(i2c_episode_samples_activity_once_and_idle_rearms_it)
{
    LS_EQ_INT(ls_touch_init(), ESP_OK);
    ls_shim_time_set(10000000);
    uint16_t x = 0, y = 0;
    bool down = false;
    const unsigned before = ls_touch_bus_errors();
    const unsigned samples = radio_samples;
    report[0] = 0;
    fail_read = true;
    for (unsigned i = 0; i < 30; ++i) {
        LS_CHECK(!ls_touch_read(&x, &y, &down));
        ls_shim_time_advance(100000);
    }
    LS_EQ_UINT(ls_touch_bus_errors() - before, 30);
    LS_EQ_UINT(radio_samples - samples, 1);
    fail_read = false;
    LS_CHECK(!ls_touch_read(&x, &y, &down));
    LS_EQ_UINT(radio_samples - samples, 1);

    report[0] = 0x80;
    report[2] = 0;
    sum(report, 8);
    fail_ack = true;
    LS_CHECK(!ls_touch_read(&x, &y, &down));
    LS_EQ_UINT(radio_samples - samples, 2);
    ls_shim_time_advance(100000);
    fail_ack = false;
    LS_CHECK(ls_touch_read(&x, &y, &down));
    LS_EQ_UINT(ls_touch_bus_errors() - before, 31);
    reads = bytes = acks = 0;
}
