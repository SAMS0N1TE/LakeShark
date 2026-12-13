/* SPDX-License-Identifier: GPL-3.0-only */
#include "napp_core.h"
#include "pg_dec.h"
#include "pg_lr.h"
#include "pocsag_gen.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static const uint32_t hz = 152600000, ric = 1234570; /* nonzero frame index */
static const uint8_t sync_normal[] = {0x7c, 0xd2, 0x15, 0xd8};
static uint8_t sync_match[4], fifo[256];
static unsigned rate, arms, level, at, packet_length;
static bool inverted, done, scan, preamble_irq;

int napp_lr_open(uint32_t f) { assert(f == hz); return 0; }
uint32_t napp_lr_hz(uint32_t f) { return f + 123; } /* exercise corrected Hz */
void napp_lr_rxpath(uint8_t out[2]) { out[0] = 0; out[1] = 4; }

int napp_lr_cmd(uint16_t op, const uint8_t *a, unsigned n)
{
    switch (op) {
    case 0x0207: assert(n == 1 && a[0] == 2); break;
    case 0x0200:
        assert(n == 4 && (((uint32_t)a[0]<<24) | (a[1]<<16) | (a[2]<<8) | a[3]) == hz+123);
        break;
    case 0x0201: assert(n == 2 && !a[0] && a[1] == 7); break;
    case 0x0240:
        assert(n == 9 && !a[0] && !a[1] && (unsigned)(a[2]*256 + a[3]) == rate);
        assert(!memcmp(a+4, (uint8_t[]){0,30,0,0x11,0x94}, 5));
        break;
    case 0x0241: assert(n == 7 && !memcmp(a, (uint8_t[]){0,32,16,0,255,255,0}, 7)); break;
    case 0x0244:
        assert(n == 9 && !memcmp(a, (uint8_t[4]){0}, 4) && a[8] == 0xA0);
        memcpy(sync_match, a+4, 4);
        for (int i = 0; i < 4; i++)
            assert(a[4+i] == (scan ? 0xaa : (sync_normal[i] ^ (inverted ? 255 : 0))));
        break;
    case 0x021A: assert(n == 1 && (a[0] == 0 || a[0] == 13)); break;
    case 0x0116: assert(n == 4 && !memcmp(a, (uint8_t[]){255,255,255,255}, 4)); break;
    case 0x020C: assert(n == 3 && !memcmp(a, (uint8_t[]){255,255,255}, 3)); arms++; break;
    case 0x0128: assert(n == 1 && (a[0] == 0 || (scan && a[0] == 1))); break;
    case 0x0123: assert(scan && n == 2 && !a[0] && a[1] == hz / 4000000u); break;
    default: assert(0);
    }
    return 0;
}

int napp_lr_get(uint16_t op, uint8_t *out, unsigned n)
{
    switch (op) {
    case 0x0117:
        assert(n == 4);
        memset(out, 0, 4);
        out[1] = done ? 4 : 0;
        out[3] = preamble_irq ? 0x20 : 0;
        done = false;
        preamble_irq = false;
        break;
    case 0x011C: assert(n == 2); out[0] = level >> 8; out[1] = level; break;
    case 0x0212: assert(n == 2); out[0] = packet_length >> 8; out[1] = packet_length; break;
    case 0x020B: assert(n == 2); out[0] = 83; out[1] = 1; break;
    default: assert(0);
    }
    return 0;
}

int napp_lr_fifo(uint8_t *bytes, unsigned n)
{
    if (!n) { level = at = 0; return 0; }
    assert(n <= level && n <= 255 && at+n <= sizeof(fifo));
    memcpy(bytes, fifo+at, n);
    level -= n;
    at += n;
    return 0;
}

typedef struct {
    char kind;
    unsigned func, fixes, pages;
    const char *text;
    bool capture;
} expected_t;

static void page(void *arg, const pg_dec_page_t *p)
{
    expected_t *want = arg;
    assert(p->capcode == ric && p->func == want->func && p->kind == want->kind);
    assert(p->len == strlen(want->text) && p->fixes == want->fixes);
    if (want->capture && p->len) assert(p->text && !strcmp(p->text, want->text));
    else assert(!p->text);
    want->pages++;
}

static void load_word(uint8_t *bits, uint32_t w)
{
    for (int b = 31; b >= 0; b--) *bits++ = (w >> b) & 1;
}

static void transmission(pocsag_ctx_t *decoder, expected_t *want, bool disable_midpage)
{
    enum { PREAMBLE = 576 };
    static float samples[110000];
    uint8_t bits[BITS_GEN_MAX], wire[BITS_GEN_MAX/8] = {0}, readout[PG_READ_MAX];
    size_t count = pocsag_build_bits(ric, want->func, want->kind == 'A' ? want->text : NULL,
                                     PREAMBLE, bits, sizeof(bits));
    size_t addr = PREAMBLE + 32 + (ric & 7) * 64;
    if (want->kind == 'N') {
        uint32_t data = 0;
        for (int i = 0; i < 5; i++)
            for (int k = 0; k < 4; k++) data = (data << 1) | (((want->text[i]-'0') >> k) & 1);
        load_word(bits + addr + 32, pocsag_encode_message(data));
    }
    if (want->fixes) {
        bits[addr+2] ^= 1;
        bits[addr+31] ^= 1;   /* address bit AND the parity bit */
        bits[addr+32+4] ^= 1; /* one more correction in the first message word */
    }
    pocsag_tx_cfg_t tx;
    pocsag_tx_defaults(&tx);
    tx.baud = rate;
    tx.invert = inverted;
    size_t ns = pocsag_tx_bits(&tx, bits, count, samples, sizeof(samples)/sizeof(samples[0]));
    /* Ideal chip clock recovery at each baud. Drop preamble and matched sync
     * before the FIFO, as on hardware. Later in-band syncs pass through. */
    for (size_t i = PREAMBLE; i < count; i++) {
        size_t mid = (2*i+1)*16000/rate;
        assert(mid < ns);
        size_t k = i - PREAMBLE;
        wire[k/8] |= (samples[mid] > 0) << (7 - k%8);
    }
    assert(!memcmp(wire, sync_match, 4));
    unsigned end = (unsigned)(count-PREAMBLE)/8;
    packet_length = end-4;
    bool gap = true;
    assert(pg_lr_read(readout, &gap) == 0 && !gap);
    pocsag_text(decoder, disable_midpage || want->capture);
    for (unsigned off = 4; off < end;) {
        unsigned chunk = off == 4 ? 1 : 9;
        if (chunk > end-off) chunk = end-off;
        level = chunk; at = 0;
        memcpy(fifo, wire+off, chunk);
        bool last = off+chunk == end;
        if (last) { done = true; fifo[level++] = 0x55; } /* outside the reported packet */
        int got = pg_lr_read(readout, &gap);
        unsigned prefix = off == 4 ? 4 : 0;
        assert(got == (int)(chunk+prefix) && gap == last);
        assert(!memcmp(readout, wire+off-prefix, got));
        for (int j = 0; j < got; j++) {
            if (disable_midpage && off-prefix+(unsigned)j == (addr-PREAMBLE)/8+8) {
                pocsag_text(decoder, false); /* scrub an in-progress message */
                pocsag_text(decoder, true);  /* opt-in begins at the next address */
            }
            pocsag_process_bits(decoder, readout+j, 1);
        }
        if (gap) pocsag_seam(decoder);
        off += chunk;
    }
    assert(want->pages == 1);
}

static void check_bch(void)
{
    uint32_t original = pocsag_encode_message(0xABCDE);
    for (int i = 0; i < 32; i++) {
        uint32_t w = original ^ (1u << i);
        assert(pocsag_check_codeword(&w) == 1 && w == original);
        for (int j = 0; j < i; j++) {
            w = original ^ (1u << i) ^ (1u << j);
            assert(pocsag_check_codeword(&w) == 2 && w == original);
        }
    }
    uint32_t w = original ^ 7;
    assert(pocsag_check_codeword(&w) == -1 && w == (original ^ 7));
}

static void check_scan(void)
{
    enum { PREAMBLE = 576 };
    uint8_t bits[BITS_GEN_MAX], readout[PG_READ_MAX];
    size_t n = pocsag_build_bits(ric, 2, NULL, PREAMBLE, bits, sizeof(bits));
    scan = true;
    assert(pg_lr_scan_tune(hz, rate, true) == 0);
    for (unsigned inv = 0; inv < 2; inv++) {
        /* After the alternating hardware match, sync can start anywhere in a
         * FIFO byte. Only the real codeword establishes software alignment. */
        assert(pg_lr_scan_tune(hz, rate, false) == 0);
        const size_t first = PREAMBLE - 9 + inv;
        level = (unsigned)((n - first + 7) / 8);
        assert(level < sizeof(fifo));
        memset(fifo, 0, sizeof(fifo));
        for (size_t i = first; i < n; i++)
            fifo[(i-first)/8] |= (bits[i] ^ inv) << (7 - (i-first)%8);
        preamble_irq = true;
        assert(!pg_lr_preamble());
        bool gap;
        const int bytes = pg_lr_read(readout, &gap);
        assert(bytes > 4 && !gap && pg_lr_preamble());
        expected_t want = {'T', 2, 0, 0, "", false};
        pocsag_ctx_t *d = pocsag_create_sink(page, &want);
        assert(d);
        pocsag_process_bits(d, readout, (size_t)bytes);
        assert(want.pages == 1);
        pocsag_destroy(d);
    }
    assert(pg_lr_close() == 0);
    puts("PASS scan FIFO, alternating hardware match and metadata at both polarities");
}

int main(void)
{
    check_bch();
    const unsigned rates[] = {512, 1200, 2400};
    for (unsigned i = 0; i < 3; i++) for (int inv = 0; inv < 2; inv++) {
        rate = rates[i]; inverted = inv; arms = 0;
        assert(pg_lr_open(hz, rate, inverted) == 0);
        int rssi;
        assert(pg_lr_rssi(&rssi) == 0 && rssi == -835);
        expected_t cases[] = {
            {'A', 3, 3, 0, "TEST ALPHA", true},
            {'N', 0, 0, 0, "49281", true},
            {'T', 2, 0, 0, "", false},
            {'A', 0, 0, 0, "TEST ALPHA WORDS", false},
            {'A', 3, 0, 0, "TEST PRIVACY", false},
        };
        expected_t want;
        pocsag_ctx_t *d = pocsag_create_sink(page, &want);
        assert(d);
        for (unsigned k = 0; k < sizeof(cases)/sizeof(cases[0]); k++) {
            want = cases[k];
            transmission(d, &want, k == 4);
            const pg_dec_stats_t *s = pocsag_stats(d);
            assert(s->syncs == 2*(k+1) && s->batches == 2*(k+1) && s->codewords == 32*(k+1));
            assert(!s->synced && s->fixed == 2 && !s->bad && arms == k+2);
        }
        pocsag_destroy(d);
        assert(pg_lr_close() == 0);
        printf("PASS %u%c numeric, alpha, tone, BCH, metadata-only, stream re-arm\n",
               rate, inv ? 'I' : 'N');
    }
    check_scan();
    return 0;
}
