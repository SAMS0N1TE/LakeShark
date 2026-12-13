/* SPDX-License-Identifier: GPL-3.0-only
 * Fixed-frame OOK/GFSK receive from ls_lora_lr20xx.c, over the Node SDK. */
#include "s4_lr.h"
#include "napp_core.h"
#include <string.h>

static unsigned frame, pos, end;
static unsigned leftover, stale;
static uint8_t batch[S4_FIFO];
static int last_rssi;
static bool fsk;
static int pending_error;
static const uint8_t zero = 0;
static uint32_t chip_errors, fe_cal_errors;   /* irq byte 1 << 16 | GetErrors, at the last error */
uint32_t s4_lr_chip_errors(void) { return chip_errors; }

static void be32(uint8_t *b, uint32_t v)
{
    b[0] = v >> 24; b[1] = v >> 16; b[2] = v >> 8; b[3] = v;
}

/* Table 11-4 rungs selected by the P4 sampler plan. */
static int filter_code(uint32_t hz)
{
    switch (hz) {
    case 166667: return 154;  /* 166667 Hz */
    case 200000: return 225;  /* 222222 Hz */
    case 250000: return 18;   /* 256410 Hz */
    case 2222222: return 192;
    default: return -1;
    }
}

static int arm(void)
{
    const uint8_t ones[] = {255,255,255,255};
    leftover = stale = 0;
    int e = napp_lr_fifo(NULL, 0);
    if (!e) e = napp_lr_cmd(0x0116, ones, 4);
    if (!e) e = napp_lr_cmd(0x020C, ones, 3); /* continuous Rx */
    return e;
}

static int restart_rx(void)
{
    int e = napp_lr_cmd(0x0128, &zero, 1);
    return e ? e : arm();
}

int s4_lr_begin(lr433_in_t kind, uint32_t hz, const s4_sampler_t *c)
{
    if (frame || !c || !c->bytes || !c->rate) return -1;
    int bw = filter_code(c->filter_hz);
    if (bw < 0) return -1;
    fsk = kind == LR433_IN_FSK;
    if (fsk) {
        if (c->sync_bits != 16) return -1;
    } else {
        if (kind != LR433_IN_OOK && kind != LR433_IN_ERT) return -1;
        if (!c->sync_bits || c->sync_bits > 16 || (c->sync_bits & 1) ||
            !((c->sync ^ (c->sync >> 1)) & 1)) return -1;
    }

    int e = napp_lr_open(hz); /* reset, board switch, calibration, standby */
    if (e) return -100 + (e < 0 ? e : -e);
    frame = c->bytes;
    pos = end = 0;
    pending_error = 0;
    uint8_t freq[4], path[2], mod[9] = {0};
    const uint8_t type = fsk ? 2 : 0x0a, gain = fsk ? 0 : 13;
    be32(freq, napp_lr_hz(hz));
    napp_lr_rxpath(path);
    path[1] = 0; /* P4 default boost on the LF input */
    be32(mod, c->rate);
    mod[5] = bw;
    e = napp_lr_cmd(0x0207, &type, 1);
    /* CalibFE on the 4 MHz cell that holds hz and both neighbours, as the
     * P4's recalibrate_front_end does: at 315 MHz the open's single cell left
     * the chip raising RXFREQ_NO_FE_CAL (0x0200) on every poll. */
    const unsigned w = hz / 4000000u;
    const uint8_t cal[6] = {w >> 8, w, (w + 1) >> 8, w + 1, (w - 1) >> 8, w - 1};
    if (!e) e = napp_lr_cmd(0x0123, cal, 6);
    if (!e) e = napp_lr_cmd(0x0200, freq, 4);
    if (!e) e = napp_lr_cmd(0x0201, path, 2);
    if (fsk) {
        const uint8_t packet[] = {0,32,0,0,0,c->bytes,0};
        const uint8_t sync[] = {0,0,0,0,0,0,c->sync >> 8,c->sync,0x90};
        mod[6] = c->deviation >> 16; mod[7] = c->deviation >> 8; mod[8] = c->deviation;
        if (!e) e = napp_lr_cmd(0x0240, mod, 9);
        if (!e) e = napp_lr_cmd(0x0200, freq, 4); /* LDO frequency workaround */
        if (!e) e = napp_lr_cmd(0x0241, packet, sizeof(packet));
        if (!e) e = napp_lr_cmd(0x0244, sync, sizeof(sync));
    } else {
        const uint8_t packet[] = {0,16,0,0,c->bytes,0};
        const uint8_t sync[] = {0,0,0,0,0x80};
        const uint8_t detector[] = {c->sync >> 8,c->sync,c->sync_bits - 1,0,0};
        if (!e) e = napp_lr_cmd(0x0281, mod, 7);
        if (!e) e = napp_lr_cmd(0x0282, packet, sizeof(packet));
        if (!e) e = napp_lr_cmd(0x0284, sync, sizeof(sync));
        if (!e) e = napp_lr_cmd(0x0288, detector, sizeof(detector));
    }
    if (!e) e = napp_lr_cmd(0x021A, &gain, 1);
    if (e) e = -200 + (e < 0 ? e : -e);   /* a modem setup command refused */
    if (!e && arm()) e = -300;
    if (e) s4_lr_end();
    return e;
}

int s4_lr_poll(uint8_t buf[S4_FIFO], int *packet_rssi)
{
    if (!frame) return -1;
    if (pos < end) goto deliver;
    if (pending_error) return pending_error;
    uint8_t irq[4], len[2], level[2], status[6];
    int e = napp_lr_get(0x0117, irq, 4); /* get AND clear before draining */
    if (e) return -1;
    if (irq[1] & 3) {          /* chip or command error: what the chip says, then reopen */
        uint8_t er[2] = {0, 0};
        napp_lr_get(0x0110, er, 2);
        chip_errors = (uint32_t)irq[1] << 16 | (uint32_t)er[0] << 8 | er[1];
        if (!(irq[1] & 2) && ((uint16_t)(er[0] << 8 | er[1]) & ~0x0200u) == 0) {
            /* only "no front-end calibration here": receive anyway, as the P4 does */
            napp_lr_cmd(0x0111, NULL, 0);
            fe_cal_errors++;
        } else return -1;
    }
    if (irq[1] & 0xe0) return restart_rx() ? -1 : 0; /* timeout, CRC or length */
    if (!(irq[1] & 4) && !leftover) return 0;
    e = napp_lr_get(0x0212, len, 2);
    if (!e) e = napp_lr_get(0x011c, level, 2);
    if (e) return -1;
    unsigned available = (unsigned)level[0] << 8 | level[1];
    if (len[0] || len[1] != frame || available > S4_FIFO)
        return restart_rx() ? -1 : 0;
    if (available < frame) {
        /* An IRQ can arrive while the previous poll drains its batch. Give
         * a growing partial frame time to finish. Discard a stranded tail. */
        stale = available && available == leftover ? stale + 1 : 0;
        leftover = available;
        return stale >= 3 && restart_rx() ? -1 : 0;
    }
    end = available - available % frame;
    leftover = available - end;
    stale = 0;
    pos = 0;
    for (unsigned n = 0; n < end; n += frame) {
        if (napp_lr_fifo(batch + n, frame)) { end = 0; return -1; }
    }
    last_rssi = S4_NO_RSSI;
    /* Only the latest packet has a latched level. OOK uses RssiHigh (the
     * marks), FSK RssiAvg. Instantaneous RSSI is sampled separately. */
    if (!napp_lr_get(fsk ? 0x0247 : 0x0287, status, sizeof(status))) {
        unsigned half = fsk ? status[2] * 2 + ((status[4] >> 2) & 1)
                            : status[3] * 2 + (status[4] & 1);
        last_rssi = -5 * (int)half;
    }
    /* Keep every complete frame. A saturated FIFO can have a truncated
     * tail, so start the next capture on a clean boundary. */
    if (available == S4_FIFO && restart_rx()) pending_error = -1;
deliver:
    memcpy(buf, batch + pos, frame);
    pos += frame;
    *packet_rssi = pos == end ? last_rssi : S4_NO_RSSI;
    return (int)frame;
}

int s4_lr_rssi(int *tenths)
{
    uint8_t r[2];
    if (!frame) return -1;
    int e = napp_lr_get(0x020B, r, 2);
    if (!e) *tenths = -5 * (int)(2 * r[0] + (r[1] & 1));
    return e;
}

int s4_lr_end(void)
{
    if (!frame) return 0;
    int e = napp_lr_cmd(0x0128, &zero, 1);
    int gain = napp_lr_cmd(0x021A, &zero, 1);
    int fifo = napp_lr_fifo(NULL, 0);
    frame = pos = end = 0;
    pending_error = 0;
    return e ? e : gain ? gain : fifo;
}
