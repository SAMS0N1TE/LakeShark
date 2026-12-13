/* SPDX-License-Identifier: GPL-3.0-only
 * LakeShark ls_lora_lr20xx.c native GFSK stream, using the Node SDK HAL. */
#include "pg_lr.h"
#include "napp_core.h"
#include <string.h>

static const uint8_t standby_rc = 0;
static uint8_t sync_bytes[4];
static unsigned taken;
static int arm_error;
static bool opened;
static bool preamble_seen;

static void be32(uint8_t *p, uint32_t v)
{
    p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v;
}

static int arm_rx(void)
{
    const uint8_t all[] = {255, 255, 255, 255}, continuous[] = {255, 255, 255};
    int e = napp_lr_fifo(NULL, 0);
    if (!e) e = napp_lr_cmd(0x0116, all, sizeof(all));
    if (!e) e = napp_lr_cmd(0x020C, continuous, sizeof(continuous));
    taken = 0;
    preamble_seen = false;
    return e;
}

static int modem(uint32_t hz, unsigned baud, uint32_t word)
{
    uint8_t freq[4];
    be32(freq, napp_lr_hz(hz));
    /* 11,700 Hz snaps upwards to 12,019 Hz (filter index 30). */
    uint8_t mod[] = {0, 0, 0, 0, 0, 30, 0, 0x11, 0x94};
    be32(mod, baud);
    const uint8_t packet[] = {0, 32, 16, 0, 255, 255, 0};
    uint8_t sync[] = {0, 0, 0, 0, 0, 0, 0, 0, 0xA0};
    be32(sync_bytes, word);
    memcpy(sync + 4, sync_bytes, 4);
    int e = napp_lr_cmd(0x0200, freq, 4);
    if (!e) e = napp_lr_cmd(0x0240, mod, sizeof(mod));
    /* dcdc_workaround_set on the node's LDO path is rf_again_locked. */
    if (!e) e = napp_lr_cmd(0x0200, freq, 4);
    if (!e) e = napp_lr_cmd(0x0241, packet, sizeof(packet));
    if (!e) e = napp_lr_cmd(0x0244, sync, sizeof(sync));
    if (!e) e = arm_rx();
    return e;
}

static int open_modem(uint32_t hz)
{
    if (opened) return -1;
    int e = napp_lr_open(hz); /* reset, LDO, board switch, CalibFE, standby */
    if (e) return e;
    opened = true;
    arm_error = 0;
    const uint8_t gfsk = 2, gain = 13;
    uint8_t path[2];
    napp_lr_rxpath(path);
    path[1] = 7;
    e = napp_lr_cmd(0x0207, &gfsk, 1);
    if (!e) e = napp_lr_cmd(0x0201, path, 2);
    if (!e) e = napp_lr_cmd(0x021A, &gain, 1);
    return e;
}

int pg_lr_open(uint32_t hz, unsigned baud, bool inverted)
{
    if (opened || (baud != 512 && baud != 1200 && baud != 2400)) return -1;
    int e = open_modem(hz);
    if (!e) e = modem(hz, baud, inverted ? ~0x7CD215D8u : 0x7CD215D8u);
    if (e) pg_lr_close();
    return e;
}

int pg_lr_scan_tune(uint32_t hz, unsigned baud, bool calibrate)
{
    const uint8_t standby_xosc = 1;
    int e = opened ? napp_lr_cmd(0x0128, &standby_xosc, 1) : open_modem(hz);
    if (!e && calibrate) {
        unsigned cell = hz / 4000000u;
        const uint8_t cal[] = {cell >> 8, cell};
        e = napp_lr_cmd(0x0123, cal, sizeof(cal));
    }
    /* Alternation matches either on-air polarity. Software finds the actual
     * batch sync, so we never need two looks at the same baud. */
    if (!e) e = modem(hz, baud, 0xAAAAAAAAu);
    if (e) pg_lr_close();
    return e;
}

bool pg_lr_preamble(void) { return preamble_seen; }

int pg_lr_read(uint8_t buf[PG_READ_MAX], bool *gap_after)
{
    *gap_after = false;
    if (!opened || arm_error) return arm_error ? arm_error : -1;
    uint8_t irq[4], level[2], length[2];
    int e = napp_lr_get(0x0117, irq, 4);
    if (!e) e = napp_lr_get(0x011C, level, 2);
    if (e) return e;
    if (irq[3] & 0x20) preamble_seen = true;
    unsigned want = ((unsigned)level[0] << 8) | level[1];
    if (want > PG_FIFO_BYTES) return -1;
    bool done = (irq[1] & 4) != 0; /* RxDone is bit 18, big endian */
    *gap_after = done || want == PG_FIFO_BYTES;
    if (done) {
        e = napp_lr_get(0x0212, length, 2);
        if (e) return e;
        unsigned len = ((unsigned)length[0] << 8) | length[1];
        unsigned tail = len > taken ? len - taken : 0;
        if (want > tail) want = tail;
    }
    unsigned prefix = want && !taken ? 4 : 0;
    if (prefix) memcpy(buf, sync_bytes, prefix);
    for (unsigned n = 0; n < want;) {
        unsigned part = want - n;
        if (part > 255) part = 255;
        e = napp_lr_fifo(buf + prefix + n, part);
        if (e) return e;
        n += part;
    }
    taken += want;
    if (done) {
        arm_error = napp_lr_cmd(0x0128, &standby_rc, 1);
        if (!arm_error) arm_error = arm_rx();
        /* Deliver the tail even if re-arming failed. */
        if (!want && arm_error) return arm_error;
    }
    return (int)(prefix + want);
}

int pg_lr_rssi(int *tenths)
{
    uint8_t r[2];
    int e = napp_lr_get(0x020B, r, 2);
    if (!e) *tenths = -5 * (int)(((unsigned)r[0] << 1) | (r[1] & 1));
    return e;
}

int pg_lr_close(void)
{
    if (!opened) return 0;
    const uint8_t auto_gain = 0;
    int e = napp_lr_cmd(0x0128, &standby_rc, 1);
    int gain_err = napp_lr_cmd(0x021A, &auto_gain, 1);
    opened = false;
    return e ? e : gain_err;
}
