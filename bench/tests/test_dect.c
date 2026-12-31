/* ls_dect and ls_dect_watch: carriers, CRC, the S-field search, the A-field,
   identities, and the learning, fed bursts made to the standard and passed
   through a GFSK path with noise and a carrier that is off. */
#include "ls_test.h"
#include "ls_dect_watch.h"
#include "dect_make.h"

#include <stdio.h>

static ls_dect_watch_t W;
static int s_n, s_ok;
static ls_dect_burst_t s_last;
static void take(void *p, const ls_dect_burst_t *b) { (void)p; s_n++; s_ok += b->ok; s_last = *b; ls_dect_burst(&W, b); }

LS_CASE(carriers)
{
    LS_EQ_UINT(ls_dect_hz(false, 0), 1921536000u); LS_EQ_UINT(ls_dect_hz(false, 4), 1928448000u);
    LS_EQ_UINT(ls_dect_hz(true, 0), 1897344000u); LS_EQ_UINT(ls_dect_hz(true, 9), 1881792000u);
    LS_EQ_INT(ls_dect_cars(false), 5); LS_EQ_INT(ls_dect_cars(true), 10);
}

/* The CRC by another road: the remainder of long division over the whole word. */
LS_CASE(crc)
{
    for (int k = 0; k < 200; k++) {
        const uint64_t a = (((uint64_t)dm_rnd() << 32) | dm_rnd()) >> 16;
        unsigned __int128 v = (unsigned __int128)a << 16;
        for (int i = 63; i >= 16; i--) if ((v >> i) & 1) v ^= (unsigned __int128)0x10589u << (i - 16);
        LS_EQ_UINT(ls_dect_rcrc(a), (unsigned)(uint16_t)v ^ 1u);
        const uint64_t f = (a << 16) | ls_dect_rcrc(a);
        LS_CHECK(ls_dect_ok(f));
        LS_CHECK(!ls_dect_ok(f ^ (1ull << (k % 64))));
    }
}

LS_CASE(ids)
{
    /* class A: EMC 0x1234, FPN 0x15555, RPN 5 */
    ls_dect_id_t i = ls_dect_id((0x1234ull << 20) | (0x15555ull << 3) | 5);
    LS_CHECK(i.cls == 'A' && i.maker == 0x1234 && i.number == 0x15555 && i.part == 5 && i.part_bits == 3);
    i = ls_dect_id((1ull << 36) | (0xBEEFull << 20) | (0xABCull << 8) | 0x7F);
    LS_CHECK(i.cls == 'B' && i.maker == 0xBEEF && i.number == 0xABC && i.part == 0x7F && i.part_bits == 8);
    int slot, cn; unsigned cars; uint16_t h;
    LS_CHECK(ls_dect_static(dm_static(16, 0x3FF, 7), &slot, &cars, &cn) && slot == 16 && cars == 0x3FF && cn == 7);
    LS_CHECK(!ls_dect_static(dm_caps(1), &slot, &cars, &cn));
    LS_CHECK(ls_dect_caps(dm_caps(0xC408), &h) && h == 0xC408 && !ls_dect_caps(dm_static(1, 0, 0), &h));
}

/* A burst in noise, at every place in the byte, with one wrong bit in the S-field. */
LS_CASE(stream)
{
    static uint8_t d[4000];
    ls_dect_rx_t r;
    for (int k = 0; k < 64; k++) {
        for (size_t i = 0; i < sizeof d; i++) d[i] = (uint8_t)dm_rnd();
        uint8_t b[DM_BURST];
        const bool pp = k & 1;
        const uint64_t a = dm_afield(LS_DECT_NT, 0x0123456789ull);
        dm_burst(b, pp, a);
        if (k >= 32) b[k - 32] ^= 1;
        dm_place(d, 5000 + (size_t)k, b, DM_BURST);
        s_n = s_ok = 0;
        ls_dect_reset(&W);
        ls_dect_rx_begin(&r, 2, take, NULL);
        /* in pieces, 190 bytes to the read, the clock at the end of each */
        const int64_t t0 = 1000000;
        for (size_t at = 0; at < sizeof d; at += 190) {
            const size_t n = sizeof d - at < 190 ? sizeof d - at : 190;
            ls_dect_rx_bits(&r, d + at, n, false, t0 + (int64_t)((at + n) * 8 * 1000 / 1152) + 1);
        }
        ls_dect_rx_end(&r);
        LS_EQ_INT(s_ok, 1);
        LS_CHECK(s_last.a == a && s_last.pp == pp && s_last.car == 2);
        const int64_t want = t0 * 1152 / 1000 + 5000 + k;
        int off = (int)((s_last.phase + LS_DECT_FRAME - (uint64_t)want % LS_DECT_FRAME) % LS_DECT_FRAME);
        if (off > (int)LS_DECT_FRAME / 2) off -= LS_DECT_FRAME;
        LS_CHECK(abs(off) <= 3);
    }
}

/* Bursts through the GFSK path: how many come through whole. */
static int through(int bursts, float off, float cn)
{
    int whole = 0;
    for (int k = 0; k < bursts; k++) {
        static uint8_t d[200];
        for (size_t i = 0; i < sizeof d; i++) d[i] = (uint8_t)dm_rnd();
        uint8_t b[DM_BURST];
        dm_burst(b, false, dm_afield(LS_DECT_NT, 0x0AABBCCDD1ull));
        dm_air(b, DM_BURST, LS_DECT_DEV, off, cn, (float)(k % 5 - 2) / 16);
        dm_place(d, 300 + (size_t)(k % 8), b, DM_BURST);
        ls_dect_rx_t r;
        s_n = s_ok = 0;
        ls_dect_rx_begin(&r, 0, take, NULL);
        ls_dect_rx_bits(&r, d, sizeof d, true, 5000);
        ls_dect_rx_end(&r);
        if (s_ok == 1 && ls_dect_tail(s_last.a) == 0x0AABBCCDD1ull) whole++;
    }
    return whole;
}
LS_CASE(air)
{
    static const float CN[] = { 30, 20, 17, 14, 11 };
    for (int i = 0; i < 5; i++) {
        const int on = through(200, 0, CN[i]), up = through(200, 50000, CN[i]), dn = through(200, -50000, CN[i]);
        printf("  C/N %2.0f dB: %d of 200, 50 kHz high %d, 50 kHz low %d\n", (double)CN[i], on, up, dn);
        if (CN[i] >= 17) LS_CHECK(on >= 196);
        if (CN[i] >= 20) LS_CHECK(up >= 185 && dn >= 185);
        if (CN[i] >= 30) LS_CHECK(up >= 199 && dn >= 199);
    }
}

static void none(void *p, const ls_dect_burst_t *b) { (void)b; ++*(int *)p; }
/* A wrong CRC makes no base, and ten seconds of noise make no burst that is right. */
LS_CASE(wrong)
{
    ls_dect_reset(&W);
    ls_dect_burst_t b = { .a = dm_afield(LS_DECT_NT, 0x123456789Aull) ^ (1ull << 40), .ms = 5, .phase = 10, .car = 1, .dbm = -60, .ok = false };
    b.ok = ls_dect_ok(b.a);
    ls_dect_burst(&W, &b);
    LS_CHECK(!b.ok && W.nbase == 0 && W.car[1].bad == 1 && W.bursts == 0);
    static uint8_t d[144];
    int seen = 0;
    ls_dect_rx_t r;
    ls_dect_rx_begin(&r, 0, none, &seen);
    s_ok = 0;
    r.out = take; r.ctx = NULL;
    for (int i = 0; i < 10000; i++) { for (size_t k = 0; k < sizeof d; k++) d[k] = (uint8_t)dm_rnd(); ls_dect_rx_bits(&r, d, sizeof d, false, (int64_t)(i + 1) * 1000); }
    LS_EQ_INT(s_ok, 0);
}

/* A level read while the burst is on the air is its level; one beside it is not. */
LS_CASE(levels)
{
    for (int when = 0; when < 3; when++) {
        static uint8_t d[288];
        memset(d, 0x3C, sizeof d);
        uint8_t b[DM_BURST];
        dm_burst(b, false, dm_afield(LS_DECT_NT, 77));
        dm_place(d, 1000, b, DM_BURST);
        ls_dect_rx_t r;
        ls_dect_rx_begin(&r, 0, take, NULL);
        ls_dect_rx_level(&r, -99, 500);
        if (when == 0) ls_dect_rx_level(&r, -61.4f, 1000);     /* bit 1152: before the A-field was read */
        ls_dect_rx_bits(&r, d, 144, true, 1000);
        if (when == 1) ls_dect_rx_level(&r, -61.4f, 1200);     /* bit 1382: after */
        ls_dect_rx_bits(&r, d + 144, 144, false, 2000);
        ls_dect_rx_level(&r, -40, 1900);
        ls_dect_rx_end(&r);
        LS_EQ_INT(s_last.dbm, when == 2 ? LS_DECT_NO_DBM : -61);
    }
}

/* A reader in step with the frame hits no burst by chance and is told when to look. */
LS_CASE(aimed)
{
    ls_dect_rx_t r;
    ls_dect_rx_begin(&r, 0, take, NULL);
    static uint8_t d[144];
    int64_t want = 0;
    int aims = 0, with = 0;
    for (int ms = 1; ms <= 200; ms++) {
        memset(d, 0x3C, sizeof d);
        if (ms % 10 == 5) { uint8_t b[DM_BURST]; dm_burst(b, false, dm_afield(LS_DECT_NT, 77)); dm_place(d, 200, b, DM_BURST); }
        ls_dect_rx_level(&r, -100, ms * 1000 + 1);
        s_n = 0;
        ls_dect_rx_bits(&r, d, sizeof d, false, ms * 1000);
        if (s_n && s_last.dbm != LS_DECT_NO_DBM) { with++; LS_EQ_INT(s_last.dbm, -60); }
        if (!want) want = ls_dect_rx_level_at(&r);
        if (want && want >= ms * 1000 && want < ms * 1000 + 1000) {
            const int64_t in = want * 1152 / 1000 % 11520 - 4 * 1152 - 200;     /* into the burst */
            LS_CHECK(in > 50 && in < 380);
            ls_dect_rx_level(&r, -60, want);
            want = 0;
            aims++;
        }
    }
    LS_CHECK(aims >= 9 && with >= 9);
}

/* Two bases and a call, frame by frame, carrier 3. Base one speaks in slot 4
   and says so, has a call in slot 4 and 16; base two in a place of its own. */
static void put(uint64_t a, bool pp, uint32_t ms, int phase, int dbm)
{
    const ls_dect_burst_t b = { a, ms, (uint16_t)((phase + LS_DECT_FRAME) % LS_DECT_FRAME), 3, (int8_t)dbm, pp, ls_dect_ok(a) };
    ls_dect_burst(&W, &b);
}
LS_CASE(learning)
{
    const uint64_t ONE = 0x0123456781ull, TWO = 0x0BEEF12342ull;
    const int F0 = 11300, TWO_AT = 7000;               /* base one's slot 0; base two's burst */
    ls_dect_reset(&W);
    put(dm_afield(LS_DECT_PT, 5), false, 0, F0 + 4 * 480, -70);         /* no name yet */
    LS_EQ_INT(W.nbase, 0);
    for (int f = 1; f <= 100; f++) {
        const uint32_t ms = (uint32_t)f * 10;
        const int j = f % 7 - 3 + f / 5;                /* jitter, and the two clocks part */
        put(f % 16 == 8 ? f < 20 ? dm_afield(LS_DECT_QT, dm_static(4, 0x3FF, 3)) : dm_afield(LS_DECT_QT, dm_caps(0xC400)) :
            f % 16 == 14 ? dm_afield(LS_DECT_NT, ONE) : dm_afield(LS_DECT_PT, 9), false, ms, F0 + 4 * 480 + j, -60);
        put(dm_afield(LS_DECT_NT, TWO), false, ms, TWO_AT - j, -88);
        if (f > 40) put(dm_afield(LS_DECT_CT0, 3), true, ms, F0 + 16 * 480 + j, -75);
    }
    ls_dect_visit(&W, 3, 1000, -60, -100, 1000);
    LS_EQ_INT(W.nbase, 2);
    const int one = ls_dect_find(&W, ONE), two = ls_dect_find(&W, TWO);
    LS_CHECK(one >= 0 && two >= 0);
    const ls_dect_base_t *a = &W.base[one], *b = &W.base[two];
    LS_EQ_UINT(a->bursts, 101); LS_EQ_UINT(b->bursts, 100);
    LS_EQ_UINT(a->handset, 60); LS_EQ_UINT(b->handset, 0);
    LS_CHECK(ls_dect_in_call(a, 1000) && !ls_dect_in_call(b, 1000) && !ls_dect_in_call(a, 8000));
    LS_CHECK(a->numbered && !b->numbered && a->has_caps && a->hlc == 0xC400 && a->cars == 0x3FF);
    LS_CHECK(a->dbm == -60 && a->best == -60 && b->dbm == -88 && a->car == 3);
    uint16_t f0; int by;
    LS_CHECK(ls_dect_frame(&W, &f0, &by) && by == one);
    int nb = 0;
    for (int i = 0; i < LS_DECT_BEARERS; i++) {
        const ls_dect_bearer_t *q = &W.bearer[i];
        if (!q->used) continue;
        nb++;
        const int s = ls_dect_slot_at(q->phase, f0);
        if (q->pp) { LS_EQ_INT(s, 16); LS_CHECK(q->base == one && q->full == 60 && q->level == -75); }
        else if (q->base == one) { LS_EQ_INT(s, 4); LS_CHECK(q->full >= 99 && q->level == -60); }
        else LS_CHECK(q->base == two && q->level == -88);
    }
    LS_EQ_INT(nb, 3);
    /* silent for longer than it is kept: the places are given up, the bases stay */
    ls_dect_visit(&W, 3, 200, -99, -101, 12000);
    for (int i = 0; i < LS_DECT_BEARERS; i++) LS_CHECK(!W.bearer[i].used);
    LS_EQ_INT(W.nbase, 2);
    /* a handset that names a base not heard itself makes none */
    put(dm_afield(LS_DECT_NT, 0x0999999991ull), true, 13000, 100, -50);
    LS_EQ_INT(W.nbase, 2);
}

/* More bases than there is room for, and more places. */
LS_CASE(full)
{
    ls_dect_reset(&W);
    for (int i = 0; i < 60; i++) put(dm_afield(LS_DECT_NT, 0x0100000000ull + (uint64_t)i * 8), false, (uint32_t)i, i * 190, -70);
    LS_CHECK(W.nbase == LS_DECT_BASES && W.more);
}
