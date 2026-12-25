#include "lora_fakes.h"
#include "ls_test.h"
#include <string.h>
#include "esp_timer.h"
#include "lrb.h"
#include "ls_lora_lr20xx.h"
#include "ls_radios.h"
#include "tx_protection.h"

void ls_shim_time_set(int64_t us);
void ls_shim_time_advance(int64_t us);
extern const ls_radio_lora_t lrb_mesh_ops;

#define OP_STANDBY 0xFFFF
#define OP_FIFO_TX 0xFFFE
#define OP_READ    0x8000

typedef struct { uint16_t op; uint8_t n; uint8_t a[16]; } frame_t;
static frame_t fr[64];
static int nfr, locks, cfg_calls, heat_on, heat_off;
static bool ready = true, busy;
static uint32_t irq;
static uint16_t fail_op;
static uint8_t txfifo[256], rxfifo[256], len_be[2], pst[9], rssi_raw[2];
static size_t txn;
static lr2021_iq_rx last_rx;
static lr2021_iq_dev dev;

static void rec(uint16_t op, const uint8_t *a, size_t n)
{
    if (nfr >= 64) return;
    fr[nfr].op = op;
    fr[nfr].n = (uint8_t)n;
    if (n && a) memcpy(fr[nfr].a, a, n);
    nfr++;
}

bool lrb_ready(void) { return ready; }
void lrb_lock(void) { locks++; }
bool lrb_try_lock(void)
{
    if (busy) return false;
    locks++;
    return true;
}
void lrb_unlock(void) { locks--; }
static int hal_standby(void *c)
{
    (void)c;
    rec(OP_STANDBY, NULL, 0);
    return 0;
}
static const lr2021_iq_hal hal = { .standby = hal_standby };
const lr2021_iq_hal *lrb_hal(void) { return &hal; }
lr2021_iq_dev *lrb_dev(void) { return &dev; }
int lrb_configure(const lr2021_iq_rx *rx)
{
    last_rx = *rx;
    cfg_calls++;
    return 0;
}
int lrb_raw_cmd(uint16_t op, const uint8_t *a, size_t n)
{
    if (n > 16 || op == fail_op) return -1;
    rec(op, a, n);
    return 0;
}
int lrb_raw_read(uint16_t op, uint8_t *out, size_t m)
{
    const uint8_t *src = op == 0x0212 ? len_be : op == 0x022A ? pst : op == 0x020B ? rssi_raw : NULL;
    if (!src || m > 16) return -1;
    memcpy(out, src, m);
    rec((uint16_t)(OP_READ | op), NULL, 0);
    return 0;
}
int lrb_raw_fifo_read(uint8_t *d, size_t n)
{
    memcpy(d, rxfifo, n);
    return 0;
}
int lrb_raw_fifo_write(const uint8_t *d, size_t n)
{
    memcpy(txfifo, d, n);
    txn = n;
    rec(OP_FIFO_TX, NULL, 0);
    return 0;
}
int lrb_raw_irq(uint32_t *q)
{
    *q = irq;
    return 0;
}
void lrb_heat_key(int radio, bool keyed)
{
    LS_EQ_INT(radio, 1);
    if (keyed) heat_on++;
    else heat_off++;
}
uint32_t lr2021_iq_correct_hz(uint32_t hz, int32_t ppb) { return ppb ? hz + 1000u : hz; }

static ls_lora_cfg_t mc_cfg(void)
{
    ls_lora_cfg_t c;
    memset(&c, 0, sizeof(c));
    c.freq_hz = 910525000;
    c.sf = 7;
    c.bw_hz = 62500;
    c.cr = 5;
    c.preamble = 32;
    c.sync_word = 0x12;
    c.crc_on = true;
    c.power_dbm = 1;
    return c;
}

static void fresh(void)
{
    if (lrb_mesh_ops.is_transmitting()) {
        irq = LR20XX_IRQ_TX_DONE;
        (void)lrb_mesh_ops.send_done();
    }
    (void)lrb_mesh_ops.park();
    memset(fr, 0, sizeof(fr));
    nfr = locks = cfg_calls = heat_on = heat_off = 0;
    ready = true;
    busy = false;
    irq = 0;
    fail_op = 0;
    txn = 0;
    memset(&last_rx, 0, sizeof(last_rx));
    memset(&dev, 0, sizeof(dev));
    ls_tx_thermal(LS_TX_LRB, false);
    ls_tx_clear_error(LS_TX_LRB);
    ls_shim_time_set(5000000);
}

static int find(uint16_t op, int from)
{
    for (int i = from; i < nfr; i++)
        if (fr[i].op == op) return i;
    return -1;
}

static void eq_bytes(const frame_t *f, const uint8_t *want, size_t n)
{
    LS_EQ_INT(f->n, (int)n);
    for (size_t i = 0; i < n && i < f->n; i++) LS_EQ_INT(f->a[i], want[i]);
}

LS_CASE(radio_b_programs_lora_from_the_mesh_preset)
{
    fresh();
    dev.board.freq_ppb = 5000;
    ls_lora_cfg_t c = mc_cfg();
    LS_EQ_INT(lrb_mesh_ops.configure(&c), ESP_OK);
    LS_EQ_INT(locks, 0);
    LS_EQ_INT(cfg_calls, 1);
    LS_EQ_UINT(last_rx.frequency_hz, 910525000u);
    LS_EQ_UINT(last_rx.bandwidth_hz, 31250u);
    LS_EQ_INT(last_rx.path, LR2021_IQ_PATH_AUTO);
    LS_EQ_INT(last_rx.route, 0);
    LS_EQ_INT(last_rx.gain_step, 0);
    const uint16_t order[] = { OP_STANDBY, 0x0207, 0x0200, 0x0220, 0x0221, 0x0223, 0x0105,
                               0x020F, 0x0202, 0x0203, 0x0116 };
    LS_EQ_INT(nfr, (int)(sizeof(order) / sizeof(order[0])));
    for (int i = 0; i < nfr; i++) LS_EQ_INT(fr[i].op, order[i]);
    const uint8_t type[1] = { 0 }, f[4] = { 0x36, 0x45, 0x86, 0x30 }, mod[2] = { 0x73, 0x10 };
    const uint8_t pkt[4] = { 0, 32, 255, 2 }, sync[1] = { 0x12 }, sel[1] = { 0 }, all[4] = { 0xFF, 0xFF, 0xFF, 0xFF };
    const uint8_t tol[11] = { 0xF3, 0x0A, 0x2C, 0x00, 0x03, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00 };
    eq_bytes(&fr[1], type, 1);
    eq_bytes(&fr[2], f, 4);
    eq_bytes(&fr[3], mod, 2);
    eq_bytes(&fr[4], pkt, 4);
    eq_bytes(&fr[5], sync, 1);
    eq_bytes(&fr[6], tol, 11);
    eq_bytes(&fr[7], sel, 1);
    const lr20xx_pa_lf_t pa = lr20xx_pa_lf_for_dbm(1);
    const uint8_t pacfg[3] = { 0x00, (uint8_t)((pa.duty << 4) | pa.slices), 0x10 }, txp[2] = { (uint8_t)pa.power, 0x05 };
    eq_bytes(&fr[8], pacfg, 3);
    eq_bytes(&fr[9], txp, 2);
    eq_bytes(&fr[10], all, 4);
    LS_CHECK(lrb_mesh_ops.cfg() != NULL);
    LS_EQ_UINT(lrb_mesh_ops.cfg()->freq_hz, 910525000u);
    LS_EQ_UINT(lrb_mesh_ops.cfg()->bw_hz, 62500u);
    LS_CHECK(!lrb_mesh_ops.is_receiving());
    nfr = 0;
    LS_EQ_INT(lrb_mesh_ops.receive(), ESP_OK);
    const uint16_t rx_order[] = { OP_STANDBY, 0x0221, 0x011E, 0x0116, 0x020C };
    LS_EQ_INT(nfr, 5);
    for (int i = 0; i < nfr; i++) LS_EQ_INT(fr[i].op, rx_order[i]);
    const uint8_t cont[3] = { 0xFF, 0xFF, 0xFF };
    eq_bytes(&fr[1], pkt, 4);
    eq_bytes(&fr[4], cont, 3);
    LS_CHECK(lrb_mesh_ops.is_receiving());
    LS_EQ_INT(locks, 0);
    LS_EQ_STR(lrb_mesh_ops.chip_name(), "LR2021");
    LS_CHECK(lrb_mesh_ops.present());
}

LS_CASE(radio_b_takes_the_meshtastic_presets_with_their_low_rate_flag)
{
    fresh();
    ls_lora_cfg_t c = mc_cfg();
    c.freq_hz = 913125000;
    c.sf = 9;
    c.bw_hz = 250000;
    c.preamble = 16;
    c.sync_word = 0x2B;
    LS_EQ_INT(lrb_mesh_ops.configure(&c), ESP_OK);
    int i = find(0x0220, 0);
    LS_CHECK(i >= 0);
    const uint8_t mf[2] = { 0x95, 0x10 };
    eq_bytes(&fr[i], mf, 2);
    const uint8_t f[4] = { 0x36, 0x6D, 0x2E, 0x88 };
    eq_bytes(&fr[find(0x0200, 0)], f, 4);
    nfr = 0;
    c.sf = 12;
    c.bw_hz = 125000;
    c.cr = 8;
    LS_EQ_INT(lrb_mesh_ops.configure(&c), ESP_OK);
    const uint8_t ls[2] = { 0xC4, 0x41 };
    eq_bytes(&fr[find(0x0220, 0)], ls, 2);
    nfr = 0;
    c.bw_hz = 62000;
    LS_EQ_INT(lrb_mesh_ops.configure(&c), ESP_OK);
    LS_EQ_UINT(lrb_mesh_ops.cfg()->bw_hz, 62500u);
}

LS_CASE(radio_b_refuses_what_it_cannot_send_and_touches_nothing)
{
    fresh();
    ls_lora_cfg_t c = mc_cfg();
    LS_EQ_INT(lrb_mesh_ops.configure(&c), ESP_OK);
    nfr = cfg_calls = 0;
    c.sf = 13;
    LS_EQ_INT(lrb_mesh_ops.configure(&c), ESP_ERR_INVALID_ARG);
    c = mc_cfg();
    c.implicit_rx_bytes = 10;
    LS_EQ_INT(lrb_mesh_ops.configure(&c), ESP_ERR_INVALID_ARG);
    c = mc_cfg();
    c.power_dbm = 23;
    LS_EQ_INT(lrb_mesh_ops.configure(&c), ESP_ERR_INVALID_ARG);
    c = mc_cfg();
    c.freq_hz = 2440000000u;
    LS_EQ_INT(lrb_mesh_ops.configure(&c), ESP_ERR_INVALID_ARG);
    c.freq_hz = 100000000u;
    LS_EQ_INT(lrb_mesh_ops.configure(&c), ESP_ERR_INVALID_ARG);
    LS_EQ_INT(lrb_mesh_ops.configure(NULL), ESP_ERR_INVALID_ARG);
    ready = false;
    c = mc_cfg();
    LS_EQ_INT(lrb_mesh_ops.configure(&c), ESP_ERR_INVALID_STATE);
    LS_CHECK(!lrb_mesh_ops.present());
    LS_EQ_INT(nfr, 0);
    LS_EQ_INT(cfg_calls, 0);
    LS_CHECK(lrb_mesh_ops.cfg() != NULL);
    LS_EQ_UINT(lrb_mesh_ops.cfg()->freq_hz, 910525000u);
    ready = true;
    fail_op = 0x0220;
    LS_EQ_INT(lrb_mesh_ops.configure(&c), ESP_FAIL);
    LS_CHECK(lrb_mesh_ops.cfg() == NULL);
    LS_EQ_INT(locks, 0);
    nfr = 0;
    LS_EQ_INT(lrb_mesh_ops.receive(), ESP_ERR_INVALID_STATE);
    const uint8_t p[4] = { 1, 2, 3, 4 };
    LS_EQ_INT(lrb_mesh_ops.send(p, sizeof(p)), ESP_ERR_INVALID_STATE);
    LS_EQ_INT(nfr, 0);
    fail_op = 0;
    LS_EQ_INT(lrb_mesh_ops.configure(&c), ESP_OK);
    LS_CHECK(lrb_mesh_ops.cfg() != NULL);
}

LS_CASE(radio_b_sends_through_tx_protection_and_returns_to_receive)
{
    fresh();
    ls_lora_cfg_t c = mc_cfg();
    LS_EQ_INT(lrb_mesh_ops.configure(&c), ESP_OK);
    LS_EQ_INT(lrb_mesh_ops.receive(), ESP_OK);
    uint8_t p[10];
    for (int i = 0; i < 10; i++) p[i] = (uint8_t)(0xA0 + i);
    LS_EQ_INT(lrb_mesh_ops.send(p, 0), ESP_ERR_INVALID_ARG);
    nfr = 0;
    LS_EQ_INT(lrb_mesh_ops.send(p, sizeof(p)), ESP_OK);
    const uint16_t order[] = { OP_STANDBY, 0x0116, 0x0221, 0x011F, OP_FIFO_TX, 0x020D };
    LS_EQ_INT(nfr, 6);
    for (int i = 0; i < nfr; i++) LS_EQ_INT(fr[i].op, order[i]);
    const uint8_t pkt[4] = { 0, 32, 10, 2 }, now[3] = { 0, 0, 0 };
    eq_bytes(&fr[2], pkt, 4);
    eq_bytes(&fr[5], now, 3);
    LS_EQ_INT((int)txn, 10);
    LS_EQ_INT(memcmp(txfifo, p, 10), 0);
    LS_CHECK(lrb_mesh_ops.is_transmitting());
    LS_CHECK(!lrb_mesh_ops.is_receiving());
    LS_EQ_INT(heat_on, 1);
    LS_EQ_INT(lrb_mesh_ops.send(p, sizeof(p)), ESP_ERR_INVALID_STATE);
    LS_EQ_INT(lrb_mesh_ops.park(), ESP_ERR_INVALID_STATE);
    LS_EQ_INT(lrb_mesh_ops.configure(&c), ESP_ERR_INVALID_STATE);
    busy = true;
    LS_CHECK(!lrb_mesh_ops.send_done());
    busy = false;
    LS_CHECK(!lrb_mesh_ops.send_done());
    irq = LR20XX_IRQ_TX_DONE;
    nfr = 0;
    LS_CHECK(lrb_mesh_ops.send_done());
    LS_EQ_INT(fr[0].op, OP_STANDBY);
    LS_EQ_INT(fr[1].op, 0x0116);
    LS_EQ_INT(heat_off, 1);
    LS_CHECK(!lrb_mesh_ops.is_transmitting());
    LS_CHECK(lrb_mesh_ops.send_done());
    LS_EQ_INT(lrb_mesh_ops.receive(), ESP_OK);
    LS_CHECK(lrb_mesh_ops.is_receiving());
    irq = 0;
    LS_EQ_INT(lrb_mesh_ops.send(p, sizeof(p)), ESP_OK);
    LS_CHECK(!lrb_mesh_ops.send_done());
    ls_shim_time_advance(2000000);
    LS_CHECK(lrb_mesh_ops.send_done());
    LS_EQ_INT(heat_off, 2);
    LS_EQ_INT(locks, 0);
    LS_EQ_UINT(lrb_mesh_ops.airtime_ms(10), (ls_tx_lora_airtime(10, 7, 62500, 5, 32, true, false) + 999u) / 1000u);
}

LS_CASE(radio_b_keeps_the_air_shut_while_the_policy_says_hot)
{
    fresh();
    ls_lora_cfg_t c = mc_cfg();
    LS_EQ_INT(lrb_mesh_ops.configure(&c), ESP_OK);
    ls_tx_thermal(LS_TX_LRB, true);
    nfr = 0;
    const uint8_t p[4] = { 1, 2, 3, 4 };
    LS_EQ_INT(lrb_mesh_ops.send(p, sizeof(p)), ESP_ERR_INVALID_STATE);
    LS_EQ_INT(nfr, 0);
    LS_EQ_INT(heat_on, 0);
    LS_CHECK(!lrb_mesh_ops.is_transmitting());
    ls_tx_thermal(LS_TX_LRB, false);
    ls_tx_clear_error(LS_TX_LRB);
    LS_EQ_INT(lrb_mesh_ops.send(p, sizeof(p)), ESP_OK);
    irq = LR20XX_IRQ_TX_DONE;
    LS_CHECK(lrb_mesh_ops.send_done());
}

LS_CASE(radio_b_poll_reads_a_frame_and_clears_only_what_it_saw)
{
    fresh();
    ls_lora_cfg_t c = mc_cfg();
    uint8_t buf[64];
    float rssi = 0, snr = 0;
    LS_EQ_INT(lrb_mesh_ops.poll(buf, sizeof(buf), &rssi, &snr), 0);
    LS_EQ_INT(lrb_mesh_ops.configure(&c), ESP_OK);
    LS_EQ_INT(lrb_mesh_ops.receive(), ESP_OK);
    nfr = 0;
    LS_EQ_INT(lrb_mesh_ops.poll(buf, sizeof(buf), &rssi, &snr), 0);
    LS_EQ_INT(nfr, 0);
    irq = LR20XX_IRQ_RX_DONE | LR20XX_IRQ_PREAMBLE_DETECTED;
    len_be[0] = 0;
    len_be[1] = 5;
    memcpy(rxfifo, "hello", 5);
    memset(pst, 0, sizeof(pst));
    pst[2] = 0xF8;
    pst[3] = 80;
    pst[5] = 0x02;
    LS_EQ_INT(lrb_mesh_ops.poll(buf, sizeof(buf), &rssi, &snr), 5);
    LS_EQ_INT(memcmp(buf, "hello", 5), 0);
    LS_CHECK(rssi == -80.5f);
    LS_CHECK(snr == -2.0f);
    LS_CHECK(lrb_mesh_ops.rx_no_crc());                    /* bit 4 of the status is clear */
    pst[0] = 0x11;
    LS_EQ_INT(lrb_mesh_ops.poll(buf, sizeof(buf), &rssi, &snr), 5);
    LS_CHECK(!lrb_mesh_ops.rx_no_crc());
    const uint8_t seen[4] = { 0x00, 0x04, 0x00, 0x20 };
    LS_EQ_INT(fr[0].op, 0x0116);
    eq_bytes(&fr[0], seen, 4);
    LS_CHECK(find(OP_READ | 0x0212, 0) > 0);
    LS_CHECK(find(OP_READ | 0x022A, 0) > 0);
    LS_EQ_INT(fr[nfr - 1].op, 0x011E);
    LS_CHECK(lrb_mesh_ops.is_receiving());
    len_be[1] = 20;
    LS_EQ_INT(lrb_mesh_ops.poll(buf, 8, NULL, NULL), 8);
    irq = LR20XX_IRQ_RX_DONE | LR20XX_IRQ_CRC_ERROR;
    nfr = 0;
    LS_EQ_INT(lrb_mesh_ops.poll(buf, sizeof(buf), &rssi, &snr), -1);
    LS_EQ_INT(fr[nfr - 1].op, 0x011E);
    LS_CHECK(find(OP_READ | 0x0212, 0) < 0);
    irq = LR20XX_IRQ_PREAMBLE_DETECTED;
    nfr = 0;
    LS_EQ_INT(lrb_mesh_ops.poll(buf, sizeof(buf), &rssi, &snr), 0);
    LS_EQ_INT(nfr, 1);
    LS_EQ_INT(fr[0].op, 0x0116);
    busy = true;
    irq = LR20XX_IRQ_RX_DONE;
    nfr = 0;
    LS_EQ_INT(lrb_mesh_ops.poll(buf, sizeof(buf), &rssi, &snr), 0);
    LS_EQ_INT(nfr, 0);
    float d = 0;
    LS_EQ_INT(lrb_mesh_ops.rssi_inst(&d), ESP_ERR_TIMEOUT);
    busy = false;
    rssi_raw[0] = 80;
    rssi_raw[1] = 1;
    LS_EQ_INT(lrb_mesh_ops.rssi_inst(&d), ESP_OK);
    LS_CHECK(d == -80.5f);
    LS_EQ_INT(locks, 0);
    LS_EQ_INT(lrb_mesh_ops.park(), ESP_OK);
    LS_EQ_INT(fr[nfr - 1].op, OP_STANDBY);
    LS_CHECK(!lrb_mesh_ops.is_receiving());
    LS_EQ_INT(lrb_mesh_ops.rssi_inst(&d), ESP_ERR_INVALID_STATE);
    LS_EQ_INT(lrb_mesh_ops.poll(buf, sizeof(buf), &rssi, &snr), 0);
}
