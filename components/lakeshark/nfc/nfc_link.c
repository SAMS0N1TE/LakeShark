/* The receiver settings for NFC-B, NFC-F and NFC-V, and the ISO 15693 framing
 * over the chip's subcarrier stream mode, are adapted from the Flipper Zero
 * firmware (targets/f7/furi_hal/furi_hal_nfc_iso14443b.c, _felica.c and
 * _iso15693.c, revision 7185455fe47e09ecb45457dc4cf73f3dba1c129d), GNU GPL
 * version 3 or later, https://github.com/flipperdevices/flipperzero-firmware.
 * Register names and timers: ST25R3916 data sheet DS12484.
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include "nfc_link.h"
#include "nfc_classic.h"
#include "esp_attr.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <string.h>

#define RAW_MAX 272                     /* 32 bytes of blocks with head and tail, as half bits, and room */
#define SPACE_B 0x100

static const ls_nfc_suite_io_t *io;
static nfl_tech_t now;
static unsigned bits_left;
static bool clash;
/* How much the second receive stage is held back, per technology. This
   keyboard's receiver hears the end of its own call at full gain (NFC-A,
   measured 2026-12-22): NFC-A and B never get that. A technology that brings
   garbage twice in a row is heard at another step from then on. */
static const uint8_t GAIN[] = {0x00, 0x33, 0x55};
static uint8_t gain[NFL_TECHS] = {2, 2, 0, 0, 0}, garbage[NFL_TECHS];
static EXT_RAM_BSS_ATTR uint8_t raw[RAW_MAX];

static bool wr(unsigned reg, uint8_t v)
{
    const uint8_t b[3] = {0xfb, (uint8_t)(reg & 0x3f), v};
    return reg & SPACE_B ? io->bytes(b, NULL, 3) : io->bytes(b + 1, NULL, 2);
}
static bool cmd(uint8_t c) { return io->bytes(&c, NULL, 1); }
static bool rd(uint8_t reg, uint8_t *out, unsigned n)
{
    uint8_t tx[5] = {(uint8_t)(0x40 | reg)}, rx[5];
    if (!io->bytes(tx, rx, n + 1)) return false;
    memcpy(out, rx + 1, n);
    return true;
}

static void heard(nfl_answer_t a)
{
    if (a != NFL_BAD) { garbage[now] = 0; return; }
    if (++garbage[now] < 2) return;
    garbage[now] = 0;
    gain[now] = now == NFL_A || now == NFL_B ? (uint8_t)(3 - gain[now]) : (uint8_t)((gain[now] + 1) % 3);
    wr(0x0e, GAIN[gain[now]]);
}
bool nfl_begin(const ls_nfc_suite_io_t *with)
{
    io = with;
    now = NFL_A;
    io->end();
    if (!io->begin()) return false;
    vTaskDelay(pdMS_TO_TICKS(5));
    return true;
}
void nfl_end(void) { if (io) io->end(); }

bool nfl_mode(nfl_tech_t t)
{
    /* mode, bit rate, AM depth, receive 1 and 2, correlator 1 and 2, silence after a call */
    static const uint8_t SET[NFL_TECHS][8] = {
        {0x08, 0x00, 0x70, 0x08, 0x2d, 0x51, 0x00, 14},
        {0x14, 0x00, 0x50, 0x04, 0x3f, 0x1b, 0x00, 14},
        {0x1c, 0x11, 0x50, 0x13, 0x2d, 0x58, 0x00, 192},
        {0x1c, 0x22, 0x50, 0x13, 0x2d, 0x58, 0x00, 192},
        {0x70, 0x00, 0x70, 0x13, 0x2d, 0x13, 0x01, 60}};
    const uint8_t *s = SET[t];
    const bool ok = cmd(0xc2) && wr(0x03, s[0]) && wr(0x04, s[1]) && wr(0x28, s[2]) && wr(0x0b, s[3]) &&
        wr(0x0c, s[4]) && wr(0x0d, 0) && wr(0x0e, GAIN[gain[t]]) && wr(0x0f, s[7]) && wr(0x05, 0) &&
        wr(0x06, 0) && wr(0x07, 0) && wr(0x09, 0x38) && wr(SPACE_B | 0x28, 0x10) &&
        wr(SPACE_B | 0x0c, s[5]) && wr(SPACE_B | 0x0d, s[6]);
    /* NFC Forum guard times: 5 ms, and 20 ms before the first FeliCa call. */
    if (t != now) vTaskDelay(pdMS_TO_TICKS(t == NFL_F212 ? 20 : 5));
    now = t;
    return ok;
}

uint16_t nfl_crc_b(const uint8_t *p, unsigned n)
{
    uint16_t c = 0xffff;
    while (n--) {
        c ^= *p++;
        for (int k = 0; k < 8; k++) c = c & 1 ? c >> 1 ^ 0x8408 : c >> 1;
    }
    return (uint16_t)~c;
}
uint16_t nfl_crc_f(const uint8_t *p, unsigned n)
{
    uint16_t c = 0;
    while (n--) {
        c ^= (uint16_t)(*p++ << 8);
        for (int k = 0; k < 8; k++) c = (uint16_t)(c & 0x8000 ? c << 1 ^ 0x1021 : c << 1);
    }
    return c;
}
/* The check sum as it goes over the air, first byte in the low half. */
static uint16_t check(const uint8_t *p, unsigned n)
{
    if (now == NFL_A) return ls_nfc_crc(p, n);
    if (now == NFL_B || now == NFL_V) return nfl_crc_b(p, n);
    const uint16_t c = nfl_crc_f(p, n);
    return (uint16_t)(c << 8 | c >> 8);
}

/* One out of four at 26 kbit/s: a pair of bits is a pulse in one of four
   places, eight units of 9.44 us. */
unsigned nfl_v_encode(const uint8_t *in, unsigned n, uint8_t *out)
{
    unsigned k = 0;
    out[k++] = 0x21;
    while (n--) {
        for (int s = 0; s < 8; s += 2) out[k++] = (uint8_t)(2u << 2 * (*in >> s & 3));
        in++;
    }
    out[k++] = 0x04;
    return k;
}
nfl_answer_t nfl_v_decode(const uint8_t *in, unsigned half, uint8_t *out, unsigned cap, unsigned *bits)
{
    *bits = 0;
#define H(i) (in[(i) / 8] >> ((i) % 8) & 1u)
    /* The start: 24 pulses are three halves on, then a one; its first, quiet part is not seen. */
    if (half < 5 || (in[0] & 0x1f) != 0x17) return NFL_BAD;
    memset(out, 0, cap);
    for (unsigned at = 5, n = 0; at + 1 < half; at += 2) {
        const unsigned two = H(at) | H(at + 1) << 1;
        if (two == 3 || !two) {
            /* The end is a zero, three halves on and three off: that zero is not
               data. Two tags apart look the same but go on after it. */
            if (two == 3 && n && H(at - 2) && !H(at - 1) && at + 2 < half && H(at + 2) &&
                (at + 5 >= half || (!H(at + 3) && !H(at + 4) && !H(at + 5)))) {
                *bits = n - 1;
                return (n - 1) % 8 ? NFL_BAD : NFL_OK;
            }
            *bits = n;
            return two == 3 ? NFL_CLASH : NFL_BAD;
        }
        if (n / 8 >= cap) return NFL_BAD;
        if (two == 2) out[n / 8] |= (uint8_t)(1u << n % 8);
        *bits = ++n;
    }
#undef H
    return NFL_BAD;
}

static bool fifo_load(const uint8_t *p, unsigned n)
{
    uint8_t b[33] = {0x80};
    for (unsigned k; n; n -= k, p += k) {
        k = n < 32 ? n : 32;
        memcpy(b + 1, p, k);
        if (!io->bytes(b, NULL, k + 1)) return false;
    }
    return true;
}
static bool fifo_read(uint8_t *p, unsigned n)
{
    uint8_t tx[33] = {0x9f}, rx[33];
    for (unsigned k; n; n -= k, p += k) {
        k = n < 32 ? n : 32;
        if (!io->bytes(tx, rx, k + 1)) return false;
        memcpy(p, rx + 1, k);
    }
    return true;
}
/* What is in tx goes out as it is, and with none a REQA; what comes back lands in raw. */
static nfl_answer_t frame(const uint8_t *tx, unsigned len, unsigned wait_ms, unsigned *got)
{
    uint8_t v[4] = {0}, main_irq = 0, timer = 0, error = 0;
    *got = bits_left = 0;
    clash = false;
    /* The chip counts the silence in steps of 64 carrier periods, or 4096 when it is long. */
    const bool slow = wait_ms > 300;
    unsigned ticks = slow ? wait_ms * 33u / 10u : wait_ms * 1000u * 100u / 472u;
    if (ticks > 65535) ticks = 65535;
    esp_rom_delay_us(500);
    if (!(cmd(0xc2) && cmd(0xd5) && cmd(0xda) && wr(0x12, slow) && wr(0x10, (uint8_t)(ticks >> 8)) && wr(0x11, (uint8_t)ticks) &&
          rd(0x1a, v, 4) && wr(0x22, (uint8_t)(len >> 5)) && wr(0x23, (uint8_t)(len << 3)) && fifo_load(tx, len) && cmd(len ? 0xc5 : 0xc6)))
        return NFL_BUS;
    /* Our own bytes, the silence, and the longest answer. */
    unsigned left = wait_ms * 10u + 80u + len + (now == NFL_V ? 160u : 0);
    for (unsigned spent = 0; left; left--, spent++) {
        if (!rd(0x1a, v, 3)) return NFL_BUS;
        main_irq |= v[0];
        timer |= v[1];
        error |= v[2];
        if ((main_irq & 0x14) || ((timer & 0x40) && !(main_irq & 0x20))) break;
        if (spent < 60) esp_rom_delay_us(100);
        else { vTaskDelay(1); left = left > 10 ? left - 9 : 1; }        /* the others on this core too */
    }
    if (!(main_irq & 0x30)) return NFL_QUIET;
    if (!rd(0x1e, v, 2)) return NFL_BUS;
    const unsigned n = v[0] | (v[1] & 0xc0u) << 2;
    clash = (main_irq & 4) != 0;
    if (!n || n > RAW_MAX || (v[1] & 0x30)) return clash ? NFL_CLASH : NFL_BAD;
    if (!fifo_read(raw, n)) return NFL_BUS;
    *got = n;
    bits_left = v[1] >> 1 & 7;
    if (now == NFL_V) return NFL_OK;                    /* its own reading of the half bits decides */
    if (clash) return NFL_CLASH;
    return !(main_irq & 0x10) || (error & (now == NFL_A ? 0x70 : 0x30)) ? NFL_BAD : NFL_OK;
}

nfl_answer_t nfl_bare(const uint8_t *tx, unsigned len, uint8_t *rx, unsigned cap, unsigned *n)
{
    *n = 0;
    if (!wr(0x05, 1)) return NFL_BUS;           /* the chip follows bits that collide */
    unsigned got;
    nfl_answer_t a = frame(tx, len, 1, &got);
    if (!wr(0x05, 0)) return NFL_BUS;
    if (a == NFL_OK && (bits_left || got > cap)) a = NFL_BAD;
    if (a == NFL_OK) memcpy(rx, raw, *n = got);
    heard(a);
    return a;
}
nfl_answer_t nfl_send(const uint8_t *tx, unsigned len, uint8_t *rx, unsigned cap, unsigned *n, unsigned wait_ms)
{
    static EXT_RAM_BSS_ATTR uint8_t out[72], coded[4 * 24 + 2];
    *n = 0;
    if (!len || len + 2 > (now == NFL_V ? 24 : sizeof(out))) return NFL_BUS;
    memcpy(out, tx, len);
    const uint16_t c = check(out, len);
    out[len] = (uint8_t)c;
    out[len + 1] = (uint8_t)(c >> 8);
    unsigned got, bytes;
    nfl_answer_t a;
    if (now == NFL_V) {
        a = frame(coded, nfl_v_encode(out, len + 2, coded), wait_ms, &got);
        if (a != NFL_OK) goto done;
        static EXT_RAM_BSS_ATTR uint8_t plain[RAW_MAX / 2];
        unsigned bits;
        a = nfl_v_decode(raw, got * 8, plain, sizeof(plain), &bits);
        if (a == NFL_CLASH) *n = bits;
        if (a == NFL_CLASH && bits / 8 <= cap) memcpy(rx, plain, (bits + 7) / 8 <= cap ? (bits + 7) / 8 : cap);
        if (a != NFL_OK) goto done;
        bytes = bits / 8;
        memcpy(raw, plain, bytes);
    } else {
        a = frame(out, len + 2, wait_ms, &got);
        if (a != NFL_OK) goto done;
        if (now == NFL_A && got == 1 && bits_left) { rx[0] = raw[0]; return NFL_OK; }
        bytes = got;
    }
    a = NFL_BAD;
    if (!bits_left || now == NFL_V) {
        if (bytes > 2) {
            const uint16_t want = check(raw, bytes - 2);
            if (raw[bytes - 2] == (uint8_t)want && raw[bytes - 1] == (uint8_t)(want >> 8) && bytes - 2 <= cap) {
                memcpy(rx, raw, bytes - 2);
                *n = bytes - 2;
                a = NFL_OK;
            }
        }
    }
done:
    if (a != NFL_CLASH) bits_left = 0;
    heard(a);
    return a;
}
unsigned nfl_bits(void) { return bits_left; }
uint8_t nfl_reg(uint8_t reg)
{
    uint8_t v = 0;
    return io && rd(reg, &v, 1) ? v : 0;
}
uint8_t nfl_level(void)
{
    return nfl_reg(0x2d) >> 4;
}
bool nfl_rest(void) { return io && wr(0x02, 0x81); }
