/* Classic Bluetooth LAP hunter on radio B (`lrb bt`), ported from
   lr2021-sdr's bt.c (research/dual-lr/BT_CLASSIC.md).

   The GFSK engine streams raw demodulated bits when the sync length is 0 and
   the preamble detector is 8 bits: noise supplies a 0101 pattern within a few
   ms, and each fixed-length frame is then 32 ms of raw bits. Every BR/EDR
   packet opens with a 64-bit sync word that carries the piconet master's LAP
   in clear (air bits 34..57), a Barker tail and 34 BCH(64,30) parity bits,
   scrambled with PN 0x83848D96BBCC54FC (BT Core Vol 2 Part B 6.3.3.1). The
   word is affine in the LAP, so the expected word for any 64-bit window is
   three table lookups away; a window within one bit error is a real access
   code. Radio A keeps running its own app meanwhile. */
#include "lrb.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define BT_BPS   1000000u
#define BT_DEV   160000u
#define BT_RXBW  8          /* 1538 kHz */
/* Bytes per raw frame (fixed length, 13 bits, so at most 8191 = 65 ms; each
   restart between frames costs about 10 ms). 4000 = 32 ms. Longer frames keep more of a
   piconet's packets in one contiguous run, which timed UAP pairs need. */
static unsigned s_len = 4000u;

static const uint64_t BT_PN = 0x83848D96BBCC54FCull, BT_G = 0x585713DA9ull;
static uint64_t s_base, s_t[3][256];

static uint64_t gen_raw(uint32_t lap)
{
    const uint64_t barker = (lap >> 23) & 1u ? 0x13u : 0x2Cu;
    const uint64_t info = (uint64_t)(lap & 0xFFFFFFu) | (barker << 24);
    const uint64_t xt = info ^ (BT_PN >> 34);
    uint64_t v = xt << 34;
    for (int k = 63; k >= 34; k--) if ((v >> k) & 1u) v ^= BT_G << (k - 34);
    return ((v & ((1ull << 34) - 1)) | (xt << 34)) ^ BT_PN;
}

static void tables(void)
{
    if (s_base) return;
    s_base = gen_raw(0);
    uint64_t m[24];
    for (int i = 0; i < 24; i++) m[i] = gen_raw(1u << i) ^ s_base;
    for (int b = 0; b < 3; b++)
        for (int v = 0; v < 256; v++) {
            uint64_t x = 0;
            for (int j = 0; j < 8; j++) if (v & (1 << j)) x ^= m[8 * b + j];
            s_t[b][v] = x;
        }
}

static inline uint64_t sync_of(uint32_t lap)
{
    return s_base ^ s_t[0][lap & 255u] ^ s_t[1][(lap >> 8) & 255u] ^ s_t[2][(lap >> 16) & 255u];
}

typedef struct { uint32_t lap; unsigned n, errs; uint8_t ch; float rssi; uint32_t first_s, last_s; } bt_lap_t;
#define BT_MAXLAPS 48
static bt_lap_t s_laps[BT_MAXLAPS];
static int s_nlaps;
static unsigned s_hits;

static void hit(uint32_t lap, int errs, int ch, float rssi, uint32_t now)
{
    s_hits++;
    int i = 0;
    while (i < s_nlaps && s_laps[i].lap != lap) i++;
    if (i == s_nlaps) {
        if (s_nlaps >= BT_MAXLAPS) return;
        memset(&s_laps[i], 0, sizeof(s_laps[i]));
        s_laps[i].lap = lap;
        s_laps[i].first_s = now;
        s_nlaps++;
    }
    bt_lap_t *l = &s_laps[i];
    l->n++; l->errs += (unsigned)errs; l->ch = (uint8_t)ch; l->rssi = rssi; l->last_s = now;
}

/* ---- UAP from packet headers ------------------------------------------------
   After the 64-bit sync word come a 4-bit trailer and the 54-bit header: 18
   bits (LT_ADDR 3, TYPE 4, FLOW, ARQN, SEQN, HEC 8) whitened by a 7-bit LFSR
   (D^7 + D^4 + 1) loaded from master clock bits CLK6..1 with the top bit 1,
   then sent three times each (FEC 1/3). The HEC is an 8-bit LFSR (D^8 + D^7 +
   D^5 + D^2 + D + 1) over the 10 data bits, loaded with the UAP. The clock
   is unknown, so each header is tried under all 64 whitening phases; each
   gives exactly one UAP whose HEC matches. One header alone cannot pick
   the UAP: whitening and HEC are both linear, so the 64 candidates are
   always the true UAP XOR the same fixed set (the first self-test showed
   the ties). Two headers of one piconet in the same raw frame can: the
   frame's bits are contiguous at 1 us, so their clocks differ by the slot
   count between them (CLK6..1 advances once a 625 us slot). A clock guess
   c for the first implies c + slots for the second; that addition does not
   commute with the whitening's XOR, so only the true guess gives the same
   UAP from both, and the true UAP collects a vote from every such pair
   (libbtbb's timing idea, inside one frame). The spec figures leave two
   conventions open (Galois or Fibonacci whitening, HEC sent high bit or low
   bit first); all four are voted side by side and only the right one can
   peak. */
#define UAP_V      4
#define UAP_SLOTS  12
typedef struct {
    uint32_t lap;
    unsigned headers, pairs;
    uint32_t last_hdr, last_frame;
    uint64_t last_pos;
    uint16_t v[UAP_V][256];
} uap_votes_t;
static uap_votes_t *s_uap;                 /* PSRAM, UAP_SLOTS entries */
static int s_nuap;
static uint8_t s_hec_inv[2][256];          /* [hec order][hec of (data 0, uap)] -> uap */

static uint8_t hec_lfsr(uint16_t data10, uint8_t uap)
{
    uint8_t r = uap;                       /* r bit i = register stage i */
    for (int k = 0; k < 10; k++) {
        const unsigned fb = ((data10 >> k) & 1u) ^ (r >> 7);
        r = (uint8_t)(r << 1);
        if (fb) r ^= 0xA7;                 /* stages 0,1,2,5,7: 1 + D + D^2 + D^5 + D^7 */
    }
    return r;
}

static uint8_t rev8(uint8_t x)
{
    x = (uint8_t)((x >> 4) | (x << 4));
    x = (uint8_t)(((x & 0xCC) >> 2) | ((x & 0x33) << 2));
    return (uint8_t)(((x & 0xAA) >> 1) | ((x & 0x55) << 1));
}

/* Air bits h0..h7 of the HEC as a byte, h_k in bit k; order 0: stage 7 sent
   first, order 1: stage 0 first. */
static uint8_t hec_air(uint8_t r, int order) { return order ? r : rev8(r); }

static void uap_tables(void)
{
    for (int o = 0; o < 2; o++)
        for (int u = 0; u < 256; u++) s_hec_inv[o][hec_air(hec_lfsr(0, (uint8_t)u), o)] = (uint8_t)u;
}

/* 18 whitening bits for clock phase clk (CLK6..1), bit k = air bit k. */
static uint32_t white18(unsigned clk, int fib)
{
    unsigned s = (clk & 63u) | 64u;        /* stage i = bit i, stage 6 forced 1 */
    uint32_t out = 0;
    for (int k = 0; k < 18; k++) {
        const unsigned o = (s >> 6) & 1u;
        out |= (uint32_t)o << k;
        if (fib) s = ((s << 1) | (o ^ ((s >> 3) & 1u))) & 127u;
        else { s = (s << 1) & 127u; if (o) s ^= 0x11; }   /* Galois: into stage 0 and stage 4 */
    }
    return out;
}

/* The UAP that makes header h valid under clock phase clk. */
static uint8_t uap_of(uint32_t h18, unsigned clk, int fib, int o)
{
    const uint32_t h = h18 ^ white18(clk & 63u, fib);
    const uint8_t want = (uint8_t)((h >> 10) ^ hec_air(hec_lfsr((uint16_t)(h & 0x3FFu), 0), o));
    return s_hec_inv[o][want];
}

static void uap_vote_pair(uap_votes_t *u, uint32_t h1, uint32_t h2, unsigned slots)
{
    for (int fib = 0; fib < 2; fib++)
        for (int o = 0; o < 2; o++)
            for (unsigned c = 0; c < 64; c++) {
                const uint8_t a = uap_of(h1, c, fib, o);
                if (a == uap_of(h2, c + slots, fib, o)) u->v[fib * 2 + o][a]++;
            }
    u->pairs++;
}

static void uap_header(uint32_t lap, const uint8_t *bits /* 58: trailer 4 + header 54 */,
                       uint64_t pos, uint32_t frame)
{
    /* The trailer continues the sync word's alternation; ID packets carry none. */
    if (bits[0] == bits[1] || bits[1] == bits[2] || bits[2] == bits[3]) return;
    uint32_t hdr = 0;
    unsigned split = 0;
    for (int k = 0; k < 18; k++) {
        const unsigned a = bits[4 + 3 * k], b = bits[5 + 3 * k], c = bits[6 + 3 * k];
        if (a != b || b != c) split++;
        if (a + b + c >= 2) hdr |= 1u << k;
    }
    if (split > 2) return;                 /* not a header (noise after an ID packet) */
    if (!s_uap) {
        s_uap = heap_caps_calloc(UAP_SLOTS, sizeof(uap_votes_t), MALLOC_CAP_SPIRAM);
        if (!s_uap) return;
    }
    int i = 0;
    while (i < s_nuap && s_uap[i].lap != lap) i++;
    if (i == s_nuap) {
        if (s_nuap >= UAP_SLOTS) return;
        memset(&s_uap[i], 0, sizeof(s_uap[i]));
        s_uap[i].lap = lap;
        s_uap[i].last_frame = UINT32_MAX;
        s_nuap++;
    }
    uap_votes_t *u = &s_uap[i];
    u->headers++;
    if (u->last_frame == frame && pos > u->last_pos) {
        /* Packets start on slot boundaries: the gap must be whole slots
           (a few bits of slack for the receiver's clock recovery). */
        const uint64_t d = pos - u->last_pos;
        const unsigned slots = (unsigned)((d + 312) / 625);
        const int64_t off = (int64_t)d - (int64_t)slots * 625;
        if (slots && off > -12 && off < 12) uap_vote_pair(u, u->last_hdr, hdr, slots);
    }
    u->last_hdr = hdr;
    u->last_frame = frame;
    u->last_pos = pos;
}

/* Best UAP pair of a LAP: a clock guess c and c ^ 32 (CLK6 flipped) stay
   equally consistent under any slot count, so timing narrows the UAP to two
   values that tie; the payload CRC would split them. Picks the variant whose
   top two stand furthest above the third. */
static bool uap_best(const uap_votes_t *u, uint8_t *uap, uint8_t *uap2, unsigned *top, unsigned *next, int *var)
{
    double best_r = -1;
    for (int v = 0; v < UAP_V; v++) {
        unsigned c1 = 0, c2 = 0, c3 = 0, a1 = 0, a2 = 0;
        for (unsigned x = 0; x < 256; x++) {
            const unsigned c = u->v[v][x];
            if (c > c1) { c3 = c2; c2 = c1; a2 = a1; c1 = c; a1 = x; }
            else if (c > c2) { c3 = c2; c2 = c; a2 = x; }
            else if (c > c3) c3 = c;
        }
        const double r = (double)c2 / (c3 + 1);
        if (r > best_r) { best_r = r; *uap = (uint8_t)a1; *uap2 = (uint8_t)a2; *top = c2; *next = c3; *var = v; }
    }
    return best_r >= 0;
}

/* s_frame counts raw frames across the whole hunt (every RX_DONE and every
   new channel starts one), so two headers share a frame id only when their
   bits were received back to back with no restart gap between them. */
static uint32_t s_frame;
static unsigned s_fmin, s_fmax, s_fn;
static uint64_t s_fsum;
static uint32_t s_qor;
typedef struct { uint64_t w, pos, sync_pos; unsigned nbits; int want; uint32_t lap, sync_frame; uint8_t bits[58]; } sr_t;

static void feed(sr_t *s, const uint8_t *d, size_t n, int ch, float rssi, uint32_t now)
{
    uint64_t w = s->w;
    unsigned nb = s->nbits;
    for (size_t i = 0; i < n; i++) {
        const unsigned byte = d[i];
        for (int b = 7; b >= 0; b--) {          /* first air bit is bit 7 */
            const unsigned bit = (byte >> b) & 1u;
            w = (w >> 1) | ((uint64_t)bit << 63);
            const uint64_t pos = s->pos++;      /* air bit index since the stream began */
            if (s->want > 0) {                  /* collecting a header after a sync word */
                s->bits[58 - s->want] = (uint8_t)bit;
                if (--s->want == 0) uap_header(s->lap, s->bits, s->sync_pos, s->sync_frame);
            }
            if (nb < 64) { nb++; continue; }
            const uint32_t lap = (uint32_t)(w >> 34) & 0xFFFFFFu;
            const int e = __builtin_popcountll(sync_of(lap) ^ w);
            if (e <= 1) {
                hit(lap, e, ch, rssi, now);
                if (lap != 0x9E8B33u && lap != 0x9E8B00u) { s->want = 58; s->lap = lap; s->sync_pos = pos; s->sync_frame = s_frame; }
            }
        }
    }
    s->w = w;
    s->nbits = nb;
}

/* `lrb bt uaptest`: headers built with each convention and a known UAP and
   random clocks must vote that UAP to the top of their own variant. Checks
   the decoder against itself, not against the spec; the air decides that. */
static int uap_selftest(void)
{
    uap_tables();
    static uap_votes_t t;
    uint32_t r = 0x1234567u;
    int fails = 0;
    for (int v = 0; v < UAP_V; v++) {
        memset(&t, 0, sizeof(t));
        const uint8_t uap = (uint8_t)(0x5A + v);
        for (int n = 0; n < 100; n++) {
            uint32_t h[2];
            r = r * 1103515245u + 12345u;
            const unsigned clk = (r >> 20) & 63u, slots = 1u + ((r >> 4) % 50u);
            for (int k = 0; k < 2; k++) {
                r = r * 1103515245u + 12345u;
                const uint16_t data = (uint16_t)((r >> 8) & 0x3FFu);
                h[k] = ((uint32_t)data | ((uint32_t)hec_air(hec_lfsr(data, uap), v & 1) << 10)) ^
                       white18((clk + (k ? slots : 0)) & 63u, v >> 1);
            }
            uap_vote_pair(&t, h[0], h[1], slots);
        }
        uint8_t got = 0, got2 = 0; unsigned top = 0, next = 0; int var = -1;
        (void)uap_best(&t, &got, &got2, &top, &next, &var);
        const bool ok = (got == uap || got2 == uap) && top >= 100 && next * 10 < top * 9;
        printf("lrb bt uaptest: variant %d UAP %02X -> %02X or %02X (%u votes each, third %u, variant %d) %s\n",
               v, uap, got, got2, top, next, var, ok ? "ok" : "FAIL");
        fails += !ok;
    }
    return fails ? 1 : 0;
}

static int setup(int ch)
{
    lr2021_iq_rx rx = lrb_dev()->rx;
    rx.frequency_hz = 2402000000u + (uint32_t)ch * 1000000u;
    rx.gain_step = 0;
    rx.boost = 7;
    int e = lrb_configure(&rx);
    if (e) return e;
    const lr2021_iq_hal *h = lrb_hal();
    const uint8_t type = 0x02, stby = 1, all[4] = { 0xFF, 0xFF, 0xFF, 0xFF }, cont[3] = { 0xFF, 0xFF, 0xFF };
    const uint8_t mod[9] = { (uint8_t)(BT_BPS >> 24), (uint8_t)(BT_BPS >> 16), (uint8_t)(BT_BPS >> 8), (uint8_t)BT_BPS, 0,
                             BT_RXBW, (uint8_t)(BT_DEV >> 16), (uint8_t)(BT_DEV >> 8), (uint8_t)BT_DEV };
    /* preamble 8 bits, preamble detector 8 bits, fixed length, no CRC/whitening */
    const uint8_t pkt[7] = { 0, 8, 8, 0, (uint8_t)(s_len >> 8), (uint8_t)s_len, 0 };
    const uint8_t sync[9] = { 0, 0, 0, 0, 0, 0, 0, 0, 0x80 };   /* sync length 0: raw stream */
    lrb_lock();
    e = lrb_raw_cmd(0x0128, &stby, 1);
    if (!e) e = h->write(h->context, 0x0207, &type, 1);
    if (!e) e = h->write(h->context, 0x0240, mod, 9);
    if (!e) e = h->write(h->context, 0x0241, pkt, 7);
    if (!e) e = h->write(h->context, 0x0244, sync, 9);
    if (!e) e = lrb_raw_cmd(0x0116, all, 4);
    if (!e) e = lrb_raw_cmd(0x011E, NULL, 0);
    if (!e) e = lrb_raw_cmd(0x020C, cont, 3);
    lrb_unlock();
    return e;
}

typedef struct { unsigned bytes, frames, fbytes; int err; float rssi; } run_t;

static void stream(int ch, int64_t end, sr_t *sr, run_t *r, int64_t t0)
{
    static uint8_t buf[1024];
    const uint8_t all[4] = { 0xFF, 0xFF, 0xFF, 0xFF }, cont[3] = { 0xFF, 0xFF, 0xFF };
    unsigned spin = 0;
    while (!r->err && esp_timer_get_time() < end) {
        uint8_t lv[2] = { 0 }, rs[2] = { 0 };
        uint32_t q = 0;
        lrb_lock();
        /* IRQ first: if RX_DONE is already set, the level read after it holds
           the whole tail of the frame that ended. */
        int e = lrb_raw_irq(&q);
        if (!e) e = lrb_raw_read(0x011C, lv, 2);
        unsigned level = ((unsigned)lv[0] << 8) | lv[1];
        if (level > 1020) level = 1020;
        if (!e && level) e = lrb_raw_fifo_read(buf, level);
        if (!e && (++spin & 15) == 0 && !lrb_raw_read(0x020B, rs, 2))
            r->rssi = -(float)((((unsigned)rs[0]) << 1) | (rs[1] & 1u)) / 2.0f;
        lrb_unlock();
        if (e) { r->err = e; break; }
        if (level) {
            r->bytes += level;
            r->fbytes += level;
            feed(sr, buf, level, ch, r->rssi, (uint32_t)((esp_timer_get_time() - t0) / 1000000));
        }
        if (q & LRB_IRQ_RX_DONE) {
            r->frames++;
            s_qor |= q;
            if (r->fbytes < s_fmin) s_fmin = r->fbytes;
            if (r->fbytes > s_fmax) s_fmax = r->fbytes;
            s_fsum += r->fbytes; s_fn++;
            r->fbytes = 0;
            s_frame++;                      /* the next bits come after a restart gap */
            sr->want = 0; sr->nbits = 0;
            lrb_lock();
            e = lrb_raw_cmd(0x0116, all, 4);
            if (!e) e = lrb_raw_cmd(0x020C, cont, 3);
            lrb_unlock();
            if (e) { r->err = e; break; }
            continue;
        }
        if (level < 256) vTaskDelay(1);
    }
}

static void print_table(uint32_t now, int ch, const run_t *r, double kbps)
{
    printf("\n== lrb bt t=%lus ch%-2d %4.0f kbit/s rssi %.0f  hits %u  piconets %d\n",
           (unsigned long)now, ch, kbps, (double)r->rssi, s_hits, s_nlaps);
    for (int i = 0; i < s_nlaps; i++) {
        const bt_lap_t *l = &s_laps[i];
        printf("  LAP %06" PRIX32 "  x%-4u last ch%-2u rssi %4.0f  first %4lus last %4lus%s%s\n", l->lap, l->n, l->ch,
               (double)l->rssi, (unsigned long)l->first_s, (unsigned long)l->last_s,
               l->n < 2 ? "  (once)" : "",
               l->lap == 0x9E8B33u ? "  GIAC: a device is inquiring" : l->lap == 0x9E8B00u ? "  LIAC" : "");
        for (int j = 0; j < s_nuap; j++) {
            if (s_uap[j].lap != l->lap) continue;
            uint8_t uap = 0, uap2 = 0; unsigned top = 0, next = 0; int var = 0;
            if (!uap_best(&s_uap[j], &uap, &uap2, &top, &next, &var)) break;
            /* Every timed pair votes both candidates; a wrong guess matches
               by chance now and then, spread over many UAPs. */
            const unsigned pairs = s_uap[j].pairs;
            const bool sure = pairs >= 30 && next * 10 < top * 9 && top * 10 >= pairs * 9;
            if (pairs)
                printf("      UAP %s%02X or %02X  (%u headers, %u timed pairs, %u votes each, third %u, variant %d)\n",
                       sure ? "" : "? ", uap, uap2, s_uap[j].headers, pairs, top, next, var);
            else
                printf("      UAP --  (%u headers, no two in one frame yet)\n", s_uap[j].headers);
        }
    }
}

/* lrb bt [secs] [ch N | hop S] */
int lrb_bt_command(int argc, char **argv)
{
    unsigned secs = 60, hop = 5;
    int ch = -1;
    if (argc >= 3 && !strcmp(argv[2], "uaptest")) return uap_selftest();
    s_len = 4000u;
    s_frame = 0; s_fmin = ~0u; s_fmax = 0; s_fn = 0; s_fsum = 0; s_qor = 0;
    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "ch") && i + 1 < argc) { ch = atoi(argv[++i]); hop = 0; }
        else if (!strcmp(argv[i], "hop") && i + 1 < argc) hop = (unsigned)atoi(argv[++i]);
        else if (!strcmp(argv[i], "len") && i + 1 < argc) s_len = (unsigned)atoi(argv[++i]);
        else if (atoi(argv[i]) > 0) secs = (unsigned)atoi(argv[i]);
    }
    if (!lrb_ready()) { printf("lrb bt: radio B %s\n", lrb_status()); return 1; }
    if (lrb_uat_running()) { printf("lrb bt: radio B is receiving UAT for AIR; leave AIR first\n"); return 1; }
    if (ch > 78) { printf("usage: lrb bt [secs] [ch 0..78 | hop S] [len 256..8191]\n"); return 1; }
    if (secs > 3600) secs = 3600;
    /* Measured on air: the raw frame ends after (len mod 8192) bytes, so the
       length field is 13 bits (16000, 32000, 60000 and 65000 all wrapped).
       8191 = 65 ms per frame. */
    if (s_len > 8191) { printf("lrb bt: len %u wraps at 8192 on the chip, using 8191\n", s_len); s_len = 8191; }
    if (s_len < 256) s_len = 256;
    tables();
    uap_tables();
    s_nlaps = 0;
    s_hits = 0;
    s_nuap = 0;
    const lr2021_iq_rx saved = lrb_dev()->rx;
    uint32_t lfsr = (uint32_t)esp_timer_get_time() | 1u;
    if (ch < 0) { lfsr = lfsr * 1103515245u + 12345u; ch = (int)((lfsr >> 16) % 79u); }
    printf("lrb bt: classic Bluetooth LAP hunt on radio B, %u s, %s\n", secs, hop ? "hopping" : "one channel");
    const int64_t t0 = esp_timer_get_time();
    int64_t next_print = t0 + 10000000;
    run_t total = { 0 };
    unsigned setup_fails = 0;
    while (!total.err && esp_timer_get_time() - t0 < (int64_t)secs * 1000000) {
        int e = setup(ch);
        for (int tries = 0; e && tries < 2; tries++) { vTaskDelay(pdMS_TO_TICKS(20)); e = setup(ch); }
        if (e) {
            /* A read-back check can fail once in a long hunt (-4 at 120 s
               once); skip the channel instead of ending the hunt. */
            printf("lrb bt: setup at ch %d failed %d, next channel\n", ch, e);
            if (++setup_fails > 5) { total.err = e; break; }
            lfsr = lfsr * 1103515245u + 12345u; ch = (int)((lfsr >> 16) % 79u);
            continue;
        }
        sr_t sr = { 0 };
        run_t r = { 0 };
        s_frame++;                          /* a new channel is a new frame */
        /* Absolute end times: a setup that ran past the deadline used to make
           the remaining time negative, and the cast to unsigned turned the last
           slice into weeks (a 60 s hunt ran to 224 s). */
        const int64_t deadline = t0 + (int64_t)secs * 1000000;
        const int64_t slice_end = esp_timer_get_time() + (int64_t)(hop ? hop : 10u) * 1000000;
        stream(ch, slice_end < deadline ? slice_end : deadline, &sr, &r, t0);
        total.bytes += r.bytes; total.frames += r.frames; total.err = r.err; total.rssi = r.rssi;
        if (esp_timer_get_time() >= next_print) {
            next_print += 10000000;
            const double dt = (esp_timer_get_time() - t0) / 1000.0;
            print_table((uint32_t)((esp_timer_get_time() - t0) / 1000000), ch, &total, total.bytes * 8.0 / dt);
        }
        if (hop) { lfsr = lfsr * 1103515245u + 12345u; ch = (int)((lfsr >> 16) % 79u); }
    }
    (void)lrb_hal()->standby(lrb_hal()->context);
    (void)lrb_configure(&saved);
    const double dt = (esp_timer_get_time() - t0) / 1000.0;
    print_table((uint32_t)(dt / 1000), ch, &total, total.bytes * 8.0 / dt);
    unsigned pairs = 0, headers = 0;
    for (int j = 0; j < s_nuap; j++) { pairs += s_uap[j].pairs; headers += s_uap[j].headers; }
    printf("lrb bt: done, %d piconets, %u hits, %u headers, %u timed pairs, %u frames of %u bytes, err %d\n",
           s_nlaps, s_hits, headers, pairs, total.frames, s_len, total.err);
    if (s_fn) printf("lrb bt: frame bytes min %u mean %u max %u, irq at done %08" PRIX32 "\n",
                     s_fmin, (unsigned)(s_fsum / s_fn), s_fmax, s_qor);
    return total.err ? 1 : 0;
}
