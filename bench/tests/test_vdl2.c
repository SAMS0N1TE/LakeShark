/* LS_TEST_SOURCES: ${APP}/vdl2/vdl2.c ${APP}/vdl2/vdl2_burst.c ${APP}/vdl2/vdl2_avlc.c ${APP}/vdl2/vdl2_rs.c ${FW}/bench/fixtures/vdl2_gen.c */

#include "ls_test.h"
#include "vdl2.h"
#include "vdl2_priv.h"
#include "vdl2_gen.h"

#include <stdlib.h>
#include <string.h>

#define MAXF 64

typedef struct {
    int      nf;
    struct { uint8_t ctl; uint32_t src, dst; uint8_t st, dt; int ilen; uint8_t info[VDL2_MAX_FRAME]; } f[MAXF];
    int      na;
    vdl2_acars_t a[MAXF];
    int      np;
    vdl2_pos_t p[MAXF];
} cap_t;

static void on_frame(void *u, const vdl2_frame_t *f)
{
    cap_t *c = u;
    if (c->nf >= MAXF) return;
    c->f[c->nf].ctl = f->control;
    c->f[c->nf].src = f->src.addr;
    c->f[c->nf].dst = f->dst.addr;
    c->f[c->nf].st = f->src.type;
    c->f[c->nf].dt = f->dst.type;
    c->f[c->nf].ilen = f->info_len;
    memcpy(c->f[c->nf].info, f->info, (size_t)f->info_len);
    c->nf++;
}
static void on_acars(void *u, const vdl2_acars_t *m)
{
    cap_t *c = u;
    if (c->na < MAXF) c->a[c->na++] = *m;
}
static void on_pos(void *u, const vdl2_pos_t *p)
{
    cap_t *c = u;
    if (c->np < MAXF) c->p[c->np++] = *p;
}

static vdl2_t *mk(cap_t *c)
{
    vdl2_sink_t s = { on_frame, on_acars, on_pos, c };
    vdl2_t *v = (vdl2_t *)malloc(vdl2_size());
    return vdl2_init(v, &s);
}

typedef struct {
    uint8_t buf[MAXF][VDL2_MAX_FRAME];
    int     len[MAXF];
    const uint8_t *ptr[MAXF];
    int     n;
} txset_t;

static void tx_add_acars(txset_t *t, vdl2_rng_t *r, int uplink, int text_len)
{
    t->len[t->n] = vdl2_gen_acars_frame(t->buf[t->n], r, uplink, 0xA00000u + (vdl2_rng_u32(r) & 0xFFFFFu), text_len);
    t->ptr[t->n] = t->buf[t->n];
    t->n++;
}

static int run(vdl2_t *v, const float *iq, size_t n, int fmt, float gain)
{
    const size_t chunk = 1000;
    uint8_t *u8 = NULL;
    int16_t *s16 = NULL;
    if (fmt == 1) {
        u8 = malloc(n * 2);
        vdl2_gen_quant_u8(iq, n, 1.0f, u8);
    } else if (fmt == 2) {
        s16 = malloc(n * 4);
        vdl2_gen_quant_s16(iq, n, 1.0f, s16);
    }
    (void)gain;
    for (size_t i = 0; i < n; i += chunk) {
        const size_t m = (n - i < chunk) ? n - i : chunk;
        if (fmt == 1) vdl2_feed_u8(v, u8 + 2 * i, m);
        else if (fmt == 2) vdl2_feed_s16(v, s16 + 2 * i, m);
        else vdl2_feed_f32(v, iq + 2 * i, m);
    }
    free(u8);
    free(s16);
    return 0;
}

static int matches(const cap_t *c, const txset_t *t)
{
    int ok = 0;
    for (int i = 0; i < t->n; i++) {
        for (int j = 0; j < c->nf; j++) {
            if (c->f[j].ilen == t->len[i] - 9 && memcmp(c->f[j].info, t->buf[i] + 9, (size_t)c->f[j].ilen) == 0 &&
                c->f[j].ctl == t->buf[i][8]) {
                ok++;
                break;
            }
        }
    }
    return ok;
}

static int burst_try(const txset_t *t, vdl2_gen_cfg_t *g, int fmt, uint32_t rate)
{
    cap_t *c = calloc(1, sizeof(*c));
    vdl2_t *v = mk(c);
    vdl2_set_rate(v, rate);
    float *iq;
    g->rate = (float)rate;
    const size_t n = vdl2_gen_burst(t->ptr, t->len, t->n, g, &iq);
    run(v, iq, n, fmt, g->gain);
    const int ok = matches(c, t);
    free(iq);
    free(v);
    free(c);
    return ok;
}

LS_CASE(vdl2_crc16_check_value)
{
    const uint8_t d[] = "123456789";
    LS_EQ_UINT(vdl2_crc16(d, 9, 0xFFFF), 0x6F91u);
    LS_EQ_UINT((uint16_t)~vdl2_crc16(d, 9, 0xFFFF), 0x906Eu);
    const uint8_t k[] = "123456789";
    LS_EQ_UINT(vdl2_crc16(k, 9, 0), 0x2189u);
}

LS_CASE(vdl2_rs_field_is_primitive)
{
    uint8_t blk[255];
    memset(blk, 0, sizeof(blk));
    LS_EQ_INT(vdl2_rs_decode(blk, NULL, 0), 0);
}

static void rand_block(vdl2_rng_t *r, uint8_t *blk)
{
    for (int i = 0; i < 249; i++) blk[i] = (uint8_t)vdl2_rng_u32(r);
    vdl2_gen_rs_encode(blk, blk + 249);
}

LS_CASE(vdl2_rs_corrects_up_to_three_errors)
{
    vdl2_rng_t r;
    vdl2_rng_seed(&r, 77);
    for (int trial = 0; trial < 400; trial++) {
        uint8_t blk[255], ref[255];
        rand_block(&r, blk);
        memcpy(ref, blk, 255);
        const int ne = trial % 4;
        for (int e = 0; e < ne; e++) {
            int p;
            do p = (int)(vdl2_rng_u32(&r) % 255); while (blk[p] != ref[p]);
            blk[p] ^= (uint8_t)(1 + vdl2_rng_u32(&r) % 255);
        }
        const int rc = vdl2_rs_decode(blk, NULL, 0);
        LS_CHECK_MSG(rc == ne, "trial %d errors %d rc %d", trial, ne, rc);
        LS_CHECK(memcmp(blk, ref, 255) == 0);
    }
}

LS_CASE(vdl2_rs_erasures_with_errors)
{
    vdl2_rng_t r;
    vdl2_rng_seed(&r, 91);
    for (int trial = 0; trial < 600; trial++) {
        uint8_t blk[255], ref[255];
        rand_block(&r, blk);
        memcpy(ref, blk, 255);
        const int nf = (trial % 3) * 2;
        int ne = (trial / 3) % 4;
        if (ne > (6 - nf) / 2) ne = (6 - nf) / 2;
        int er[6];
        for (int i = 0; i < nf; i++) {
            er[i] = 255 - nf + i;
            blk[er[i]] = 0;
        }
        for (int e = 0; e < ne; e++) {
            int p;
            do p = (int)(vdl2_rng_u32(&r) % (255 - nf)); while (blk[p] != ref[p]);
            blk[p] ^= (uint8_t)(1 + vdl2_rng_u32(&r) % 255);
        }
        const int rc = vdl2_rs_decode(blk, er, nf);
        LS_CHECK_MSG(rc >= 0, "trial %d nf %d ne %d rc %d", trial, nf, ne, rc);
        LS_CHECK(memcmp(blk, ref, 255) == 0);
    }
}

LS_CASE(vdl2_rs_rejects_too_many_errors)
{
    vdl2_rng_t r;
    vdl2_rng_seed(&r, 5);
    int rejected = 0, total = 300;
    for (int trial = 0; trial < total; trial++) {
        uint8_t blk[255], ref[255];
        rand_block(&r, blk);
        memcpy(ref, blk, 255);
        for (int e = 0; e < 5; e++) {
            int p;
            do p = (int)(vdl2_rng_u32(&r) % 255); while (blk[p] != ref[p]);
            blk[p] ^= (uint8_t)(1 + vdl2_rng_u32(&r) % 255);
        }
        if (vdl2_rs_decode(blk, NULL, 0) < 0) rejected++;
    }
    ls_note("five errors: %d of %d rejected", rejected, total);
    LS_CHECK(rejected * 100 >= total * 75);
}

LS_CASE(vdl2_header_corrects_single_bit_errors)
{
    vdl2_t *v = calloc(1, vdl2_size());
    vdl2_init(v, NULL);
    for (int len = 1; len <= 0x1FFF; len += 37) {
        const uint32_t w = vdl2_gen_header_word(len);
        for (int flip = -1; flip < 25; flip++) {
            uint32_t x = w;
            if (flip >= 0) x ^= 1u << flip;
            for (int i = 0; i < 25; i++) v->bits[i] = (uint8_t)((x >> (24 - i)) & 1);
            const int rc = v2_header_decode(v);
            LS_CHECK_MSG(rc == 0, "len %d flip %d", len, flip);
            if (rc == 0) LS_EQ_INT(v->datalen, len);
        }
    }
    free(v);
}

LS_CASE(vdl2_address_roundtrip_and_acars_fields)
{
    cap_t *c = calloc(1, sizeof(*c));
    vdl2_t *v = mk(c);
    vdl2_rng_t r;
    vdl2_rng_seed(&r, 11);
    uint8_t fr[1100];
    const int n = vdl2_gen_acars_frame(fr, &r, 0, 0xABCDEFu, 40);
    LS_EQ_INT(vdl2_avlc_parse(v, fr, n), 1);
    LS_EQ_INT(c->nf, 1);
    LS_EQ_UINT(c->f[0].src, 0xABCDEFu);
    LS_EQ_UINT(c->f[0].st, 1u);
    LS_EQ_UINT(c->f[0].dt, 4u);
    LS_EQ_UINT(c->f[0].dst, 0x0abcdeu);
    LS_EQ_INT(c->na, 1);
    LS_EQ_UINT(c->a[0].icao, 0xABCDEFu);
    LS_CHECK(!c->a[0].uplink);
    LS_CHECK(c->a[0].bcs_ok);
    LS_CHECK(c->a[0].final_block);
    LS_EQ_INT(c->a[0].text_len, 40);
    LS_CHECK(c->a[0].reg[0] == '.');
    LS_CHECK(c->a[0].ack == '!');
    LS_CHECK(c->a[0].msg_num[0] == 'M');
    free(v);
    free(c);
}

LS_CASE(vdl2_uplink_acars_without_flight_fields)
{
    cap_t *c = calloc(1, sizeof(*c));
    vdl2_t *v = mk(c);
    vdl2_rng_t r;
    vdl2_rng_seed(&r, 12);
    uint8_t fr[1100];
    const int n = vdl2_gen_acars_frame(fr, &r, 1, 0x123456u, 25);
    vdl2_avlc_parse(v, fr, n);
    LS_EQ_INT(c->na, 1);
    LS_CHECK(c->a[0].uplink);
    LS_EQ_UINT(c->a[0].icao, 0x123456u);
    LS_EQ_INT(c->a[0].text_len, 25);
    free(v);
    free(c);
}

LS_CASE(vdl2_parser_survives_random_and_mutated_frames)
{
    cap_t *c = calloc(1, sizeof(*c));
    vdl2_t *v = mk(c);
    vdl2_rng_t r;
    vdl2_rng_seed(&r, 4242);
    uint8_t base[1100];
    uint8_t buf[1100];
    for (int round = 0; round < 6000; round++) {
        c->nf = c->na = c->np = 0;
        int n;
        const unsigned kind = vdl2_rng_u32(&r) % 3u;
        if (kind == 0) {
            n = vdl2_gen_acars_frame(base, &r, (int)(vdl2_rng_u32(&r) & 1u), vdl2_rng_u32(&r) & 0xFFFFFFu, 1 + (int)(vdl2_rng_u32(&r) % 400u));
        } else if (kind == 1) {
            n = vdl2_gen_xid_frame(base, vdl2_rng_u32(&r) & 0xFFFFFFu, 90.0f * ((float)(vdl2_rng_u32(&r) % 2001u) - 1000.0f) / 1000.0f,
                                   180.0f * ((float)(vdl2_rng_u32(&r) % 2001u) - 1000.0f) / 1000.0f, (int)(vdl2_rng_u32(&r) % 60u));
        } else {
            n = (int)(vdl2_rng_u32(&r) % 300u);
            for (int i = 0; i < n; i++) base[i] = (uint8_t)vdl2_rng_u32(&r);
        }
        memcpy(buf, base, (size_t)n);
        const int flips = (int)(vdl2_rng_u32(&r) % 6u);
        for (int k = 0; k < flips && n > 0; k++) buf[vdl2_rng_u32(&r) % (uint32_t)n] ^= (uint8_t)(1u << (vdl2_rng_u32(&r) & 7u));
        if (n > 0 && (vdl2_rng_u32(&r) & 3u) == 0) n = (int)(vdl2_rng_u32(&r) % (uint32_t)n);
        vdl2_avlc_parse(v, buf, n);
        for (int i = 0; i < c->na; i++) LS_CHECK(c->a[i].text_len >= 0 && c->a[i].text_len <= VDL2_TEXT_MAX);
        for (int i = 0; i < c->np; i++) {
            LS_CHECK(c->p[i].lat >= -90.0 && c->p[i].lat <= 90.0);
            LS_CHECK(c->p[i].lon >= -180.0 && c->p[i].lon <= 180.0);
            LS_CHECK(!c->p[i].has_alt || c->p[i].alt_ft <= 60000);
        }
    }
    free(v);
    free(c);
}

LS_CASE(vdl2_xid_location_parsed)
{
    cap_t *c = calloc(1, sizeof(*c));
    vdl2_t *v = mk(c);
    uint8_t fr[200];
    const int n = vdl2_gen_xid_frame(fr, 0xA1B2C3u, 42.5f, -71.3f, 35);
    LS_EQ_INT(vdl2_avlc_parse(v, fr, n), 2);
    LS_EQ_INT(c->np, 1);
    LS_EQ_UINT(c->p[0].icao, 0xA1B2C3u);
    LS_NEAR(c->p[0].lat, 42.5, 0.05);
    LS_NEAR(c->p[0].lon, -71.3, 0.05);
    LS_EQ_INT(c->p[0].alt_ft, 35000);
    free(v);
    free(c);
}

LS_CASE(vdl2_clean_burst_decodes_at_every_input_format)
{
    txset_t *t = calloc(1, sizeof(*t));
    vdl2_rng_t r;
    vdl2_rng_seed(&r, 3);
    tx_add_acars(t, &r, 0, 60);
    tx_add_acars(t, &r, 0, 120);
    static const struct { uint32_t rate; int fmt; } cfgs[] = {
        { 125000, 0 }, { 125000, 2 }, { 256000, 1 }, { 240000, 1 }, { 250000, 2 }, { 1050000, 0 }, { 105000, 0 }
    };
    for (unsigned i = 0; i < sizeof(cfgs) / sizeof(cfgs[0]); i++) {
        vdl2_gen_cfg_t g;
        vdl2_gen_default(&g);
        g.gain = cfgs[i].fmt ? 0.15f : 1.0f;
        g.seed = 100 + i;
        const int ok = burst_try(t, &g, cfgs[i].fmt, cfgs[i].rate);
        LS_CHECK_MSG(ok == 2, "rate %u fmt %d decoded %d of 2", cfgs[i].rate, cfgs[i].fmt, ok);
    }
    free(t);
}

LS_CASE(vdl2_frame_sizes_from_one_to_five_blocks)
{
    static const int tl[] = { 1, 10, 60, 200, 480, 900 };
    for (unsigned i = 0; i < sizeof(tl) / sizeof(tl[0]); i++) {
        txset_t *t = calloc(1, sizeof(*t));
        vdl2_rng_t r;
        vdl2_rng_seed(&r, 40 + i);
        tx_add_acars(t, &r, (int)(i & 1), tl[i]);
        vdl2_gen_cfg_t g;
        vdl2_gen_default(&g);
        const int ok = burst_try(t, &g, 0, 125000);
        LS_CHECK_MSG(ok == 1, "text %d decoded %d", tl[i], ok);
        free(t);
    }
}

LS_CASE(vdl2_survives_offsets_timing_and_multipath)
{
    txset_t *t = calloc(1, sizeof(*t));
    vdl2_rng_t r;
    vdl2_rng_seed(&r, 8);
    tx_add_acars(t, &r, 0, 150);
    for (int k = 0; k < 6; k++) {
        vdl2_gen_cfg_t g;
        vdl2_gen_default(&g);
        g.snr_db = 30.0f;
        g.seed = 500 + k;
        g.cfo_hz = (float)(k - 3) * 900.0f;
        g.t0_sym = (float)k * 0.17f;
        g.dc = 0.05f;
        const int ok = burst_try(t, &g, 0, 125000);
        LS_CHECK_MSG(ok == 1, "offset %.0f Hz t0 %.2f decoded %d", g.cfo_hz, g.t0_sym, ok);
    }
    for (int k = 0; k < 3; k++) {
        vdl2_gen_cfg_t g;
        vdl2_gen_default(&g);
        g.snr_db = 32.0f;
        g.seed = 700 + k;
        g.multipath = 1;
        g.mp_delay_sym = 0.5f + 0.5f * (float)k;
        g.mp_amp = 0.25f;
        g.mp_phase = 0.8f * (float)k;
        const int ok = burst_try(t, &g, 0, 125000);
        LS_CHECK_MSG(ok == 1, "multipath delay %.1f decoded %d", g.mp_delay_sym, ok);
    }
    free(t);
}

LS_CASE(vdl2_long_multipath_limit_is_reported)
{
    txset_t *t = calloc(1, sizeof(*t));
    vdl2_rng_t r;
    vdl2_rng_seed(&r, 8);
    tx_add_acars(t, &r, 0, 150);
    for (int k = 0; k < 4; k++) {
        vdl2_gen_cfg_t g;
        vdl2_gen_default(&g);
        g.snr_db = 32.0f;
        g.seed = 800 + k;
        g.multipath = 1;
        g.mp_delay_sym = 1.0f + 0.5f * (float)k;
        g.mp_amp = 0.25f;
        const int ok = burst_try(t, &g, 0, 125000);
        ls_note("echo -12 dB at %.1f symbols: %s", g.mp_delay_sym, ok ? "decoded" : "lost");
    }
    free(t);
}

LS_CASE(vdl2_long_burst_with_clock_error)
{
    txset_t *t = calloc(1, sizeof(*t));
    vdl2_rng_t r;
    vdl2_rng_seed(&r, 9);
    tx_add_acars(t, &r, 0, 900);
    static const float ppm[] = { -50.0f, -20.0f, 20.0f, 50.0f };
    for (unsigned k = 0; k < 4; k++) {
        vdl2_gen_cfg_t g;
        vdl2_gen_default(&g);
        g.snr_db = 30.0f;
        g.seed = 900 + k;
        g.ppm = ppm[k];
        g.cfo_hz = 1500.0f;
        const int ok = burst_try(t, &g, 0, 256000);
        ls_note("900 byte frame, %+.0f ppm: %s", ppm[k], ok ? "ok" : "lost");
        LS_CHECK_MSG(ok == 1, "ppm %.0f", ppm[k]);
    }
    free(t);
}

LS_CASE(vdl2_two_frames_in_one_burst)
{
    txset_t *t = calloc(1, sizeof(*t));
    vdl2_rng_t r;
    vdl2_rng_seed(&r, 14);
    tx_add_acars(t, &r, 0, 50);
    t->len[t->n] = vdl2_gen_xid_frame(t->buf[t->n], 0x445566u, -33.9f, 151.2f, 20);
    t->ptr[t->n] = t->buf[t->n];
    t->n++;
    vdl2_gen_cfg_t g;
    vdl2_gen_default(&g);
    g.snr_db = 30.0f;
    const int ok = burst_try(t, &g, 0, 125000);
    LS_EQ_INT(ok, 2);
    free(t);
}

LS_CASE(vdl2_gate_recovers_after_a_constant_carrier)
{
    txset_t *t = calloc(1, sizeof(*t));
    vdl2_rng_t r;
    vdl2_rng_seed(&r, 21);
    tx_add_acars(t, &r, 0, 80);
    static const struct { uint32_t rate; int fmt; } cfgs[] = { { 125000, 0 }, { 256000, 1 } };
    for (int c = 0; c < 2; c++) {
        const uint32_t rate = cfgs[c].rate;
        vdl2_gen_cfg_t g;
        vdl2_gen_default(&g);
        g.snr_db = 30.0f;
        g.seed = 910 + (uint32_t)c;
        g.rate = (float)rate;
        float *burst;
        const size_t nb = vdl2_gen_burst(t->ptr, t->len, t->n, &g, &burst);
        const size_t ncar = (size_t)rate * 3 / 10;
        const size_t ngap = (size_t)rate / 8;
        const size_t n = ncar + ngap + nb;
        float *iq = calloc(n * 2, sizeof(float));
        for (size_t i = 0; i < ncar; i++) {
            const double a = 6.283185307179586 * 3000.0 * (double)i / (double)rate;
            iq[2 * i] = 0.6f * (float)cos(a);
            iq[2 * i + 1] = 0.6f * (float)sin(a);
        }
        vdl2_gen_noise(iq + 2 * ncar, ngap, (float)rate, 30.0f, 1.0f, 33 + (uint32_t)c);
        memcpy(iq + 2 * (ncar + ngap), burst, nb * 2 * sizeof(float));
        cap_t *cp = calloc(1, sizeof(*cp));
        vdl2_t *v = mk(cp);
        vdl2_set_rate(v, rate);
        run(v, iq, n, cfgs[c].fmt, 1.0f);
        const int ok = matches(cp, t);
        LS_CHECK_MSG(ok == 1, "rate %u after a carrier decoded %d", rate, ok);
        free(burst);
        free(iq);
        free(v);
        free(cp);
    }
    free(t);
}

LS_CASE(vdl2_noise_alone_decodes_nothing)
{
    cap_t *c = calloc(1, sizeof(*c));
    vdl2_t *v = mk(c);
    vdl2_set_rate(v, 125000);
    const size_t n = 125000 * 30;
    float *iq = calloc(n * 2, sizeof(float));
    vdl2_gen_noise(iq, n, 125000.0f, 10.0f, 1.0f, 42);
    run(v, iq, n, 0, 1.0f);
    ls_note("30 s of noise: syncs %u headers %u frames %u", vdl2_stats(v)->syncs, vdl2_stats(v)->headers,
            vdl2_stats(v)->frames);
    LS_EQ_UINT(vdl2_stats(v)->frames, 0);
    LS_EQ_INT(c->nf, 0);
    LS_EQ_INT(c->na, 0);
    free(iq);
    free(v);
    free(c);
}

LS_CASE(vdl2_decode_rate_against_snr)
{
    static const float snr[] = { 6, 8, 10, 12, 14, 16, 18, 20, 24, 30 };
    const int trials = 40;
    ls_note("rate  fmt   SNR dB (10.5 kHz)   frames decoded of %d", trials);
    for (int fmt = 0; fmt < 2; fmt++) {
        const uint32_t rate = fmt ? 256000u : 125000u;
        for (unsigned s = 0; s < sizeof(snr) / sizeof(snr[0]); s++) {
            int ok = 0;
            for (int k = 0; k < trials; k++) {
                txset_t *t = calloc(1, sizeof(*t));
                vdl2_rng_t r;
                vdl2_rng_seed(&r, 1000u + (uint32_t)k);
                tx_add_acars(t, &r, k & 1, 30 + (int)(vdl2_rng_u32(&r) % 200));
                vdl2_gen_cfg_t g;
                vdl2_gen_default(&g);
                g.snr_db = snr[s];
                g.seed = 7000u + (uint32_t)(k * 31 + s);
                g.cfo_hz = (float)((int)(vdl2_rng_u32(&r) % 4001) - 2000);
                g.t0_sym = (float)(vdl2_rng_u32(&r) % 100) / 100.0f;
                g.gain = fmt ? 0.15f : 1.0f;
                ok += burst_try(t, &g, fmt ? 1 : 0, rate);
                free(t);
            }
            ls_note("%6u  %s   %5.1f   %2d/%d", rate, fmt ? "u8 " : "f32", snr[s], ok, trials);
            if (snr[s] >= 24.0f) LS_CHECK_MSG(ok * 100 >= trials * 95, "snr %.0f decoded %d", snr[s], ok);
        }
    }
}
