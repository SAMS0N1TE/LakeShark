#include "ls_test.h"

#include <string.h>

#include "nxdn.h"
#include "nxdn_gen.h"

static void soft_from_dibits(const uint8_t *d, int n, int8_t *soft)
{
    for (int i = 0; i < n; i++) {
        soft[2 * i] = (int8_t)((d[i] & 2) ? 100 : -100);
        soft[2 * i + 1] = (int8_t)((d[i] & 1) ? 100 : -100);
    }
}

static void random_bits(ls_rng_t *r, uint8_t *bits, int n)
{
    for (int i = 0; i < n; i++) bits[i] = (uint8_t)(ls_rng_u32(r) >> 31);
}

static int bits_equal(const uint8_t *bits, const uint8_t *packed, int n)
{
    for (int i = 0; i < n; i++)
        if (bits[i] != ((packed[i >> 3] >> (7 - (i & 7))) & 1)) return 0;
    return 1;
}

LS_CASE(scrambler_matches_op25_table)
{
    int k = 0;
    for (int i = 0; i < NXDN_BODY_SYMS; i++) {
        const bool want = nxdn_gen_scramble_index(k) == i;
        LS_EQ_INT(nxdn_scrambled(i), want);
        if (want) k++;
    }
    LS_EQ_INT(k, 92);
}

LS_CASE(lich_every_value_round_trips)
{
    for (int l = 0; l < 128; l++) {
        uint8_t d[8];
        int8_t soft[16];
        nxdn_gen_lich(l, d);
        soft_from_dibits(d, 8, soft);
        nxdn_lich_t li;
        LS_CHECK(nxdn_lich_decode(soft, &li));
        LS_EQ_INT(li.raw, l);
        LS_EQ_INT(li.rfct, l >> 5);
        LS_EQ_INT(li.fct, (l >> 3) & 3);
        LS_EQ_INT(li.option, (l >> 1) & 3);
        LS_EQ_INT(li.outbound, l & 1);
        static const int COVERED[5] = {0, 1, 2, 3, 7};
        const int at = COVERED[l % 5];
        soft[2 * at] = (int8_t)-soft[2 * at];
        LS_CHECK(!nxdn_lich_decode(soft, &li));
    }
}

LS_CASE(sacch_round_trip_and_correction)
{
    ls_rng_t r;
    ls_rng_seed(&r, 11);
    for (int t = 0; t < 200; t++) {
        uint8_t bits[18], d[30], out[4];
        int8_t soft[60];
        random_bits(&r, bits, 18);
        const int sr = t & 3, ran = (int)(ls_rng_u32(&r) & 63);
        nxdn_gen_sacch(bits, sr, ran, d);
        soft_from_dibits(d, 30, soft);
        const int flips = t % 3;
        for (int f = 0; f < flips; f++) {
            const int at = (int)(ls_rng_u32(&r) % 60);
            soft[at] = (int8_t)-soft[at];
        }
        LS_CHECK(nxdn_sacch_decode(soft, out));
        LS_EQ_INT(out[0] >> 6, sr);
        LS_EQ_INT(out[0] & 63, ran);
        uint8_t all[26];
        all[0] = (uint8_t)((sr >> 1) & 1);
        all[1] = (uint8_t)(sr & 1);
        for (int i = 0; i < 6; i++) all[2 + i] = (uint8_t)((ran >> (5 - i)) & 1);
        memcpy(all + 8, bits, 18);
        LS_CHECK(bits_equal(all, out, 26));
    }
}

LS_CASE(facch1_round_trip_and_crc_rejects)
{
    ls_rng_t r;
    ls_rng_seed(&r, 12);
    int rejected = 0;
    for (int t = 0; t < 200; t++) {
        uint8_t bits[80], d[72], out[10];
        int8_t soft[144];
        random_bits(&r, bits, 80);
        nxdn_gen_facch1(bits, d);
        soft_from_dibits(d, 72, soft);
        const int at = (int)(ls_rng_u32(&r) % 144);
        if (t & 1) soft[at] = (int8_t)-soft[at];
        LS_CHECK(nxdn_facch1_decode(soft, out));
        LS_CHECK(bits_equal(bits, out, 80));
        for (int i = 0; i < 144; i++) soft[i] = (int8_t)((ls_rng_u32(&r) & 1) ? 90 : -90);
        if (!nxdn_facch1_decode(soft, out)) rejected++;
    }
    LS_CHECK(rejected >= 195);
}

LS_CASE(cac_and_udch_round_trip)
{
    ls_rng_t r;
    ls_rng_seed(&r, 13);
    for (int t = 0; t < 50; t++) {
        uint8_t bits[184], d[174], out[23];
        int8_t soft[348];
        random_bits(&r, bits, 152);
        nxdn_gen_cac(bits, d);
        soft_from_dibits(d, 150, soft);
        for (int f = 0; f < 4; f++) {
            const int at = (int)(ls_rng_u32(&r) % 300);
            soft[at] = (int8_t)-soft[at];
        }
        LS_CHECK(nxdn_cac_decode(soft, out));
        LS_CHECK(bits_equal(bits, out, 152));
        random_bits(&r, bits, 184);
        nxdn_gen_udch(bits, d);
        soft_from_dibits(d, 174, soft);
        for (int f = 0; f < 4; f++) {
            const int at = (int)(ls_rng_u32(&r) % 348);
            soft[at] = (int8_t)-soft[at];
        }
        LS_CHECK(nxdn_udch_decode(soft, out));
        LS_CHECK(bits_equal(bits, out, 184));
    }
}

LS_CASE(layer3_call_and_site_fields)
{
    uint8_t m[10];
    nxdn_gen_vcall(m, 0x01, 1, 1234, 4321, 0, 0);
    nxdn_call_t c;
    LS_CHECK(nxdn_l3_call(m, 10, &c));
    LS_EQ_INT(c.msg, NXDN_MSG_VCALL);
    LS_EQ_INT(c.src, 1234);
    LS_EQ_INT(c.dst, 4321);
    LS_CHECK(c.group);
    LS_EQ_INT(c.cipher, 0);
    nxdn_gen_vcall(m, 0x01, 4, 65535, 7, 3, 9);
    LS_CHECK(nxdn_l3_call(m, 10, &c));
    LS_CHECK(!c.group);
    LS_EQ_INT(c.src, 65535);
    LS_EQ_INT(c.cipher, 3);
    LS_EQ_INT(c.key, 9);
    uint8_t s[18];
    static const struct { int cat; uint32_t sys; int site; } CASES[] = {{0, 1000, 4000}, {1, 99999, 31}, {2, 12345, 200}};
    for (unsigned i = 0; i < 3; i++) {
        nxdn_gen_site(s, CASES[i].cat, CASES[i].sys, CASES[i].site);
        nxdn_site_t st;
        LS_CHECK(nxdn_l3_site(s, 18, &st));
        LS_EQ_INT(st.cat, CASES[i].cat);
        LS_EQ_UINT(st.sys, CASES[i].sys);
        LS_EQ_INT(st.site, CASES[i].site);
    }
}

typedef struct {
    uint8_t got[64][36];
    int n;
} vsink_t;

static void vsink(void *ctx, const uint8_t d[36])
{
    vsink_t *v = (vsink_t *)ctx;
    if (v->n < 64) memcpy(v->got[v->n++], d, 36);
}

static void body_soft(const uint8_t frame[192], int8_t soft[364])
{
    soft_from_dibits(frame + 10, 182, soft);
}

LS_CASE(call_frames_give_ids_voice_and_release)
{
    static uint8_t d[192 * 12];
    uint8_t vcw[64][36];
    int n_vcw = 0;
    ls_rng_t r;
    ls_rng_seed(&r, 14);
    nxdn_gen_call_t c = {.ran = 17, .src = 501, .dst = 3100, .call_type = 1, .voice_frames = 8, .outbound = 1};
    const int end = nxdn_gen_call(d, 0, (int)sizeof(d), &c, &r, vcw, &n_vcw, 64);
    LS_EQ_INT(end, 192 * 10);
    vsink_t v = {.n = 0};
    nxdn_rx_t rx;
    memset(&rx, 0, sizeof(rx));
    rx.voice = vsink;
    rx.ctx = &v;
    nxdn_rx_reset(&rx);
    int8_t soft[364];
    unsigned all = 0;
    for (int f = 0; f < 10; f++) {
        body_soft(d + 192 * f, soft);
        const unsigned got = nxdn_rx_frame(&rx, soft);
        LS_CHECK(got & NXDN_GOT_LICH);
        all |= got;
        if (f == 0) {
            LS_CHECK(got & NXDN_GOT_CALL);
            LS_CHECK(rx.call_live);
            LS_EQ_INT(rx.call.src, 501);
            LS_EQ_INT(rx.call.dst, 3100);
        }
    }
    LS_CHECK(all & NXDN_GOT_REL);
    LS_CHECK(!rx.call_live);
    LS_EQ_INT(rx.ran, 17);
    LS_EQ_INT(rx.superframes, 2);
    LS_EQ_INT(rx.calls, 1);
    LS_EQ_INT(rx.sacch_ok, 10);
    LS_EQ_INT(v.n, 32);
    LS_EQ_INT(n_vcw, 32);
    for (int i = 0; i < 32; i++) LS_CHECK(!memcmp(v.got[i], vcw[i], 36));
}

LS_CASE(superframe_alone_names_the_call)
{
    static uint8_t d[192 * 12];
    ls_rng_t r;
    ls_rng_seed(&r, 15);
    nxdn_gen_call_t c = {.ran = 5, .src = 77, .dst = 88, .call_type = 4, .voice_frames = 4};
    nxdn_gen_call(d, 0, (int)sizeof(d), &c, &r, NULL, NULL, 0);
    nxdn_rx_t rx;
    memset(&rx, 0, sizeof(rx));
    nxdn_rx_reset(&rx);
    int8_t soft[364];
    for (int f = 1; f < 5; f++) {
        body_soft(d + 192 * f, soft);
        nxdn_rx_frame(&rx, soft);
    }
    LS_EQ_INT(rx.superframes, 1);
    LS_CHECK(rx.call_live);
    LS_CHECK(!rx.call.group);
    LS_EQ_INT(rx.call.src, 77);
    LS_EQ_INT(rx.call.dst, 88);
}

LS_CASE(control_channel_cac_gives_site)
{
    static uint8_t d[192 * 3];
    nxdn_gen_control(d, 0, (int)sizeof(d), 2, 9, 0, 513, 77);
    nxdn_rx_t rx;
    memset(&rx, 0, sizeof(rx));
    nxdn_rx_reset(&rx);
    int8_t soft[364];
    body_soft(d, soft);
    const unsigned got = nxdn_rx_frame(&rx, soft);
    LS_CHECK(got & NXDN_GOT_CAC);
    LS_CHECK(got & NXDN_GOT_SITE);
    LS_EQ_INT(rx.ran, 9);
    LS_EQ_UINT(rx.site.sys, 513);
    LS_EQ_INT(rx.site.site, 77);
}
