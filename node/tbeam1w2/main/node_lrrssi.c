/* The LR2021 as an RSSI meter (node_lrrssi.h). Moved out of node_bughunt.c
 * when the drone watch needed the same looks. */
#include "node_lrrssi.h"
#include <math.h>
#include <stddef.h>
#include "esp_rom_sys.h"

static uint32_t cal_hz;
int lrr_path = -1;
uint16_t lrr_errors;
unsigned lrr_retries;

static int put(const lr2021_iq_hal *h, uint16_t op, const uint8_t *a, size_t n) { return h->write(h->context, op, a, n); }
static void put_hz(uint8_t f[4], uint32_t hz)
{
    const uint32_t t = (uint32_t)llround(hz / (1.0 + radio_dev_n(0)->board.freq_ppb * 1e-9));
    f[0] = (uint8_t)(t >> 24); f[1] = (uint8_t)(t >> 16); f[2] = (uint8_t)(t >> 8); f[3] = (uint8_t)t;
}

/* Full setup at hz on its input (the board's switch and the front end set
 * there by radio_apply_n), then GFSK receive with the 512.8 kHz filter. */
int lrr_open(uint32_t hz)
{
    const lr2021_iq_hal *h = radio_hal_n(0);
    lr2021_iq_rx rx = radio_dev_n(0)->rx;
    rx.frequency_hz = hz; rx.route = 0; rx.bandwidth_hz = 125000; rx.gain_step = 0; rx.boost = 4;
    rx.path = LR2021_IQ_PATH_AUTO;
    uint16_t errs = 0;
    lr2021_iq_bad_status = 0;
    int e = radio_apply_n(0, &rx, &errs);
    /* now and then the CalibFE in the setup answers CMD_FAIL (status 0x0101);
     * the setup starts from standby with errors cleared, so once more */
    if(e == LR2021_IQ_DATA) { lrr_retries++; e = radio_apply_n(0, &rx, &errs); }
    lrr_errors = errs;
    if(e) return e;
    const lr2021_iq_dev *dv = radio_dev_n(0);
    uint8_t f[4];
    put_hz(f, hz);
    const uint8_t type = 0x02, path[2] = {dv->profile.rx_path, dv->profile.rx_boost}, sb = 1;
    /* nothing is demodulated: a rate and deviation the part takes with this filter */
    const uint32_t rate = 128205, dev = 64102;
    const uint8_t mod[9] = {(uint8_t)(rate >> 24), (uint8_t)(rate >> 16), (uint8_t)(rate >> 8), (uint8_t)rate, 0, 17,
                            (uint8_t)(dev >> 16), (uint8_t)(dev >> 8), (uint8_t)dev};
    const uint8_t cont[3] = {0xFF, 0xFF, 0xFF};
    h->lock(h->context);
    e = put(h, 0x0128, &sb, 1);
    if(!e) e = put(h, 0x0207, &type, 1);
    if(!e) e = put(h, 0x0200, f, 4);
    if(!e) e = put(h, 0x0201, path, 2);
    if(!e) e = put(h, 0x0240, mod, 9);
    if(!e) e = put(h, 0x0200, f, 4);
    if(!e) e = put(h, 0x020C, cont, 3);
    h->unlock(h->context);
    if(!e) { cal_hz = hz; lrr_path = lrr_hf(hz); }
    return e;
}

int lrr_now(const lr2021_iq_hal *h, int *tenths)
{
    uint8_t d[2] = {0};
    h->lock(h->context);
    const int e = h->read(h->context, 0x020B, d, 2);
    h->unlock(h->context);
    if(e) return e;
    *tenths = -(int)(((unsigned)d[0] << 1) | (d[1] & 1u)) * 5;
    return 0;
}

/* One look at hz on the open input. */
static int retune(uint32_t hz, bool look, int *tenths);
int lrr_look(uint32_t hz, int *tenths) { return retune(hz, true, tenths); }
int lrr_tune(uint32_t hz) { return retune(hz, false, NULL); }
static int retune(uint32_t hz, bool look, int *tenths)
{
    const lr2021_iq_hal *h = radio_hal_n(0);
    const uint8_t sb = 1, cont[3] = {0xFF, 0xFF, 0xFF};
    uint8_t f[4];
    put_hz(f, hz);
    h->lock(h->context);
    int e = put(h, 0x0128, &sb, 1);
    const uint32_t moved = hz > cal_hz ? hz - cal_hz : cal_hz - hz;
    if(!e && moved >= 20000000u) {
        /* the 4 MHz cell that holds hz, HF flag on the HF input */
        const uint16_t w = (uint16_t)((hz / 4000000u) | (lrr_hf(hz) ? 0x8000u : 0));
        const uint8_t c[6] = {(uint8_t)(w >> 8), (uint8_t)w, 0, 0, 0, 0};
        if(!put(h, 0x0123, c, 6)) cal_hz = hz;
    }
    if(!e) e = put(h, 0x0200, f, 4);
    if(!e) e = put(h, 0x020C, cont, 3);
    h->unlock(h->context);
    if(e) return e;
    esp_rom_delay_us(300);
    return look ? lrr_now(h, tenths) : 0;
}
