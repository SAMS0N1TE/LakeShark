/* WFM stereo and RDS: synthesised multiplex in, separation and a station
   card out.

   The transmitter side here is written from the same standards the decoder
   follows (ITU-R BS.450 multiplex, IEC 62106 RDS): groups are blocked with
   rds_block(), differentially encoded, biphase coded with a one-cycle sine
   per bit, and put on a 57 kHz carrier locked to the third pilot harmonic at
   an arbitrary phase. Bit timing starts at an arbitrary fraction of a bit,
   and the pilot runs off-nominal, so the PLL, the Costas loop and the
   bit-phase bank all have work to do. */
#include "ls_test.h"
#include "rds.h"
#include "wfm_mpx.h"
#include "fm_dsp.h"

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define PI_F 3.14159265358979

/* ---- group builder ---------------------------------------------------- */

typedef struct { uint16_t b[4]; bool c2; } grp_t;

static int build_groups(grp_t *g, int max, uint16_t pi, uint8_t pty,
                        const char *ps, const char *rt)
{
    int n = 0;
    for (int seg = 0; seg < 4 && n < max; ++seg, ++n) {
        g[n].b[0] = pi;
        g[n].b[1] = (uint16_t)((0u << 12) | (pty << 5) | (1u << 3) | (unsigned)seg);
        g[n].b[2] = (uint16_t)((uint16_t)(1 + 10) << 8 | (uint16_t)(1 + 25)); /* AF 88.6, 90.0 */
        g[n].b[3] = (uint16_t)((uint8_t)ps[seg * 2] << 8 | (uint8_t)ps[seg * 2 + 1]);
        g[n].c2 = false;
    }
    char text[64];
    memset(text, ' ', sizeof(text));
    size_t len = strlen(rt);
    memcpy(text, rt, len);
    if (len < 64) text[len] = 0x0D;
    const int segs = (int)((len + 1 + 3) / 4);
    for (int seg = 0; seg < segs && n < max; ++seg, ++n) {
        g[n].b[0] = pi;
        g[n].b[1] = (uint16_t)((2u << 12) | (pty << 5) | (unsigned)seg);
        g[n].b[2] = (uint16_t)((uint8_t)text[seg * 4] << 8 | (uint8_t)text[seg * 4 + 1]);
        g[n].b[3] = (uint16_t)((uint8_t)text[seg * 4 + 2] << 8 | (uint8_t)text[seg * 4 + 3]);
        g[n].c2 = false;
    }
    /* 4A: 2026-10-28 14:37 UTC, local offset -5 h (-10 half hours).
       MJD of 2026-10-28 is 61341. */
    if (n < max) {
        const uint32_t mjd = 61341;
        const unsigned hour = 14, minute = 37;
        g[n].b[0] = pi;
        g[n].b[1] = (uint16_t)((4u << 12) | (pty << 5) | ((mjd >> 15) & 3));
        g[n].b[2] = (uint16_t)(((mjd & 0x7FFF) << 1) | (hour >> 4));
        g[n].b[3] = (uint16_t)(((hour & 15) << 12) | (minute << 6) | 0x20 | 10);
        g[n].c2 = false;
        n++;
    }
    return n;
}

/* Data bits of a run of groups, repeated `reps` times, MSB first. */
static int group_bits(const grp_t *g, int ng, int reps, uint8_t *bits, int max)
{
    int n = 0;
    for (int r = 0; r < reps; ++r)
        for (int i = 0; i < ng; ++i)
            for (int b = 0; b < 4; ++b) {
                const int blk = b == 2 && g[i].c2 ? RDS_BLK_C2 : b;
                const uint32_t w = rds_block(g[i].b[b], blk);
                for (int k = 25; k >= 0 && n < max; --k) bits[n++] = (uint8_t)((w >> k) & 1);
            }
    return n;
}

/* ---- data layer --------------------------------------------------------- */

LS_CASE(rds_check_word_and_offsets_round_trip)
{
    LS_EQ_UINT(rds_check(0), 0);
    LS_EQ_UINT(rds_block(0, RDS_BLK_A) & 0x3FF, 0x0FC);
    ls_rng_t rng; ls_rng_seed(&rng, 7);
    rds_t r;
    for (int i = 0; i < 200; ++i) {
        const uint16_t d = (uint16_t)ls_rng_u32(&rng);
        /* Distinct offsets must never alias for the same data. */
        LS_CHECK(rds_block(d, RDS_BLK_A) != rds_block(d, RDS_BLK_B));
        LS_CHECK(rds_block(d, RDS_BLK_C) != rds_block(d, RDS_BLK_C2));
    }
    rds_init(&r, NULL, NULL);
    LS_CHECK(!r.info.synced);
}

static uint8_t s_bits[40000];

LS_CASE(rds_bit_stream_decodes_station_card_from_mid_stream)
{
    grp_t g[40];
    const int ng = build_groups(g, 40, 0x54A8, 9, "LAKESHRK",
                                "HELLO FROM LAKESHARK RDS TEST");
    const int nb = group_bits(g, ng, 4, s_bits, (int)sizeof(s_bits));
    rds_t r;
    rds_init(&r, NULL, NULL);
    /* Join late: eleven bits into a block, after some noise. */
    ls_rng_t rng; ls_rng_seed(&rng, 99);
    for (int i = 0; i < 37; ++i) rds_push_bit(&r, (int)(ls_rng_u32(&rng) & 1));
    for (int i = 11; i < nb; ++i) rds_push_bit(&r, s_bits[i]);
    LS_CHECK(r.info.synced);
    LS_CHECK(r.info.has_pi);
    LS_EQ_UINT(r.info.pi, 0x54A8);
    LS_EQ_INT(r.info.pty, 9);
    LS_EQ_STR(r.info.ps, "LAKESHRK");
    LS_EQ_STR(r.info.rt, "HELLO FROM LAKESHARK RDS TEST");
    LS_CHECK(r.info.rt_complete);
    LS_CHECK(r.info.ct_valid);
    LS_EQ_INT(r.info.ct_offset_half, -10);
    /* 2026-10-28 14:37:00 UTC */
    LS_EQ_INT(r.info.ct_unix, 1793198220);
    LS_EQ_INT(r.info.af_n, 2);
    LS_EQ_UINT(rds_af_khz(r.info.af[0]), 88600);
    char cs[5];
    rds_callsign(r.info.pi, cs);
    LS_EQ_STR(cs, "WAAA");
    LS_EQ_STR(rds_pty_name(9, true), "TOP 40");
    LS_EQ_STR(rds_pty_name(9, false), "VARIED");
}

LS_CASE(rds_corrects_single_and_double_burst_errors)
{
    grp_t g[40];
    const int ng = build_groups(g, 40, 0x1234, 1, "ERRORS  ", "SOME BITS WENT BAD");
    const int nb = group_bits(g, ng, 4, s_bits, (int)sizeof(s_bits));
    /* One flipped bit in every fifth block, a two-bit burst in every
       seventh, after the first group so sync is not what is being tested. */
    for (int blk = 4; blk * 26 + 26 <= nb; ++blk) {
        if (blk % 5 == 0) s_bits[blk * 26 + 3] ^= 1;
        else if (blk % 7 == 0) { s_bits[blk * 26 + 12] ^= 1; s_bits[blk * 26 + 13] ^= 1; }
    }
    rds_t r;
    rds_init(&r, NULL, NULL);
    for (int i = 0; i < nb; ++i) rds_push_bit(&r, s_bits[i]);
    LS_CHECK(r.info.synced);
    LS_CHECK(r.info.blocks_fixed > 10);
    LS_EQ_INT(r.info.blocks_bad, 0);
    LS_EQ_STR(r.info.ps, "ERRORS  ");
    LS_EQ_STR(r.info.rt, "SOME BITS WENT BAD");
}

/* ---- multiplex synthesis ------------------------------------------------ */

typedef struct {
    double rate;
    double t;            /* seconds */
    double pilot_hz;
    double pilot_ph0;
    double rds_ph0;      /* carrier phase against 3 x pilot */
    double bit0;         /* bit timing offset, bits */
    const uint8_t *bits;
    int nbits;
    int last_bit_index;
    int diff_state;
    int sym;
    double l_hz, r_hz;   /* tone in each channel, 0 for silence */
    double l_amp, r_amp;
    double rds_amp, pilot_amp;
} mpx_gen_t;

static double mpx_next(mpx_gen_t *g)
{
    const double phi = 2.0 * PI_F * g->pilot_hz * g->t + g->pilot_ph0;
    const double L = g->l_hz > 0 ? g->l_amp * sin(2.0 * PI_F * g->l_hz * g->t) : 0.0;
    const double R = g->r_hz > 0 ? g->r_amp * sin(2.0 * PI_F * g->r_hz * g->t) : 0.0;
    double v = 0.9 * ((L + R) * 0.5 + (L - R) * 0.5 * sin(2.0 * phi)) + g->pilot_amp * sin(phi);
    if (g->bits && g->rds_amp > 0) {
        /* Bit clock is the pilot over 16, from the same phase. */
        const double bits_now = (phi - g->pilot_ph0) / (2.0 * PI_F) / 16.0 + g->bit0;
        const int bi = (int)floor(bits_now);
        const double frac = bits_now - bi;
        if (bi != g->last_bit_index) {
            g->last_bit_index = bi;
            const int d = bi >= 0 ? g->bits[bi % g->nbits] : 0;
            g->diff_state ^= d;
            g->sym = g->diff_state ? 1 : -1;
        }
        const double shape = sin(2.0 * PI_F * frac) * g->sym;
        v += g->rds_amp * shape * sin(3.0 * phi + g->rds_ph0);
    }
    g->t += 1.0 / (g->rate ? g->rate : WFM_MPX_RATE);
    return v;
}

static double goertzel(const int16_t *x, int n, double f, double fs)
{
    const double w = 2.0 * PI_F * f / fs, c = 2.0 * cos(w);
    double s0 = 0, s1 = 0, s2 = 0;
    for (int i = 0; i < n; ++i) { s0 = x[i] + c * s1 - s2; s2 = s1; s1 = s0; }
    return s1 * s1 + s2 * s2 - c * s1 * s2;
}

static wfm_mpx_t s_mpx;
static int16_t s_disc[4096];
static int16_t s_l[WFM_MPX_OUT * 3], s_r[WFM_MPX_OUT * 3];

/* Runs `seconds` of the generator through the decoder; returns 16 kHz
   samples written to s_l/s_r. */
static int run_mpx(mpx_gen_t *g, double seconds, bool stereo_out)
{
    const int total = (int)(seconds * WFM_MPX_RATE);
    int out = 0;
    for (int done = 0; done < total; done += 4096) {
        int n = total - done < 4096 ? total - done : 4096;
        for (int i = 0; i < n; ++i) {
            double v = mpx_next(g) * WFM_MPX_FULL;
            s_disc[i] = (int16_t)lrint(v);
        }
        const int cap = (int)(sizeof(s_l) / sizeof(s_l[0])) - out;
        out += wfm_mpx_process(&s_mpx, s_disc, n, s_l + out, stereo_out ? s_r + out : NULL, cap);
    }
    return out;
}

static double separation_db(bool tone_left)
{
    mpx_gen_t g = {0};
    g.pilot_hz = 19000.0 + 1.3;
    g.pilot_ph0 = 0.4;
    g.pilot_amp = 0.09;
    if (tone_left) { g.l_hz = 1000; g.l_amp = 0.9; }
    else           { g.r_hz = 1000; g.r_amp = 0.9; }
    wfm_mpx_init(&s_mpx);
    const int n = run_mpx(&g, 1.5, true);
    LS_CHECK(s_mpx.pilot);
    LS_CHECK(s_mpx.stereo);
    const int skip = WFM_MPX_OUT / 2;
    const double pl = goertzel(s_l + skip, n - skip, 1000, WFM_MPX_OUT);
    const double pr = goertzel(s_r + skip, n - skip, 1000, WFM_MPX_OUT);
    return tone_left ? 10.0 * log10(pl / (pr + 1e-9)) : 10.0 * log10(pr / (pl + 1e-9));
}

LS_CASE(wfm_stereo_locks_pilot_and_separates_channels)
{
    const double left = separation_db(true);
    const double right = separation_db(false);
    ls_note("separation L %.1f dB, R %.1f dB", left, right);
    LS_CHECK_MSG(left > 30.0, "left only separation %.1f dB", left);
    LS_CHECK_MSG(right > 30.0, "right only separation %.1f dB", right);
}

LS_CASE(wfm_mono_broadcast_stays_mono_and_never_claims_stereo)
{
    mpx_gen_t g = {0};
    g.pilot_hz = 19000.0;
    g.pilot_amp = 0.0;
    g.l_hz = g.r_hz = 1000; g.l_amp = g.r_amp = 0.9;
    wfm_mpx_init(&s_mpx);
    const int n = run_mpx(&g, 1.0, true);
    LS_CHECK(!s_mpx.pilot);
    LS_CHECK(!s_mpx.stereo);
    double diff = 0, ref = 0;
    for (int i = n / 2; i < n; ++i) {
        diff += fabs((double)s_l[i] - s_r[i]);
        ref += fabs((double)s_l[i]);
    }
    LS_CHECK(ref > 0);
    LS_CHECK(diff < ref * 1e-3);
}

LS_CASE(wfm_mono_downmix_matches_the_sum)
{
    /* The speaker gets (L+R)/2: a left-only tone arrives at half level. */
    mpx_gen_t g = {0};
    g.pilot_hz = 19000.0; g.pilot_amp = 0.09;
    g.l_hz = 1000; g.l_amp = 0.9;
    wfm_mpx_init(&s_mpx);
    int n = run_mpx(&g, 1.0, false);
    double rms = 0;
    for (int i = n / 2; i < n; ++i) rms += (double)s_l[i] * s_l[i];
    rms = sqrt(rms / (n - n / 2));
    /* 0.9 * 0.9 / 2 of full deviation, less de-emphasis at 1 kHz (-0.8 dB)
       and CIC droop: the right order of loudness, not silence or clipping. */
    const double want = 0.9 * 0.9 * 0.5 * WFM_MPX_FULL / sqrt(2.0);
    LS_CHECK_MSG(rms > want * 0.6 && rms < want * 1.2, "mono rms %.0f want ~%.0f", rms, want);
}

LS_CASE(wfm_rds_decodes_through_the_multiplex)
{
    grp_t gr[40];
    const int ng = build_groups(gr, 40, 0x54A8, 9, "LAKESHRK",
                                "STEREO AND RDS ON THE BENCH");
    static uint8_t bits[20000];
    const int nb = group_bits(gr, ng, 1, bits, (int)sizeof(bits));
    mpx_gen_t g = {0};
    g.pilot_hz = 19000.0 - 0.8;
    g.pilot_ph0 = 1.1;
    g.pilot_amp = 0.09;
    g.rds_amp = 0.04;
    g.rds_ph0 = 0.7;
    g.bit0 = 0.37;
    g.bits = bits; g.nbits = nb;
    g.last_bit_index = -1000;
    g.l_hz = 700; g.l_amp = 0.6;
    g.r_hz = 2300; g.r_amp = 0.6;
    wfm_mpx_init(&s_mpx);
    /* Enough for the card to come round twice. */
    const double seconds = 2.5 * nb / 1187.5 + 0.5;
    for (double t = 0; t < seconds; t += 1.0) run_mpx(&g, seconds - t > 1.0 ? 1.0 : seconds - t, false);
    const rds_info_t *in = &s_mpx.rds.info;
    ls_note("rds groups %lu ok %lu fixed %lu bad %lu", (unsigned long)in->groups,
            (unsigned long)in->blocks_ok, (unsigned long)in->blocks_fixed,
            (unsigned long)in->blocks_bad);
    LS_CHECK(s_mpx.stereo);
    LS_CHECK(in->synced);
    LS_EQ_UINT(in->pi, 0x54A8);
    LS_EQ_STR(in->ps, "LAKESHRK");
    LS_EQ_STR(in->rt, "STEREO AND RDS ON THE BENCH");
    LS_CHECK(in->ct_valid);
}

LS_CASE(wfm_rds_decodes_on_a_mono_station_without_pilot)
{
    /* No pilot to lock to: the NCO free-runs at 19 kHz while the station's
       57 kHz sits slightly off it, so the Costas loop takes up the carrier
       offset and the bit-phase bank follows the slow clock drift. */
    grp_t gr[40];
    const int ng = build_groups(gr, 40, 0x1A2B, 1, "MONO FM ", "NO PILOT HERE");
    static uint8_t bits[20000];
    const int nb = group_bits(gr, ng, 1, bits, (int)sizeof(bits));
    mpx_gen_t g = {0};
    g.pilot_hz = 19000.0 + 0.4;
    g.pilot_amp = 0.0;
    g.rds_amp = 0.04; g.rds_ph0 = 0.3; g.bit0 = 0.5;
    g.bits = bits; g.nbits = nb; g.last_bit_index = -1000;
    g.l_hz = g.r_hz = 900; g.l_amp = g.r_amp = 0.7;
    wfm_mpx_init(&s_mpx);
    const double seconds = 3.0 * nb / 1187.5 + 0.5;
    for (double t = 0; t < seconds; t += 1.0) run_mpx(&g, seconds - t > 1.0 ? 1.0 : seconds - t, false);
    LS_CHECK(!s_mpx.stereo);
    LS_EQ_STR(s_mpx.rds.info.ps, "MONO FM ");
    LS_EQ_STR(s_mpx.rds.info.rt, "NO PILOT HERE");
}

LS_CASE(wfm_rds_decodes_from_fm_modulated_iq)
{
    /* The whole receive chain: the multiplex frequency-modulates a carrier
       at 75 kHz deviation, quantised to the dongle's 8-bit I/Q, then
       fm_demod_disc and the multiplex decoder. */
    grp_t gr[40];
    const int ng = build_groups(gr, 40, 0x2211, 10, "ROUNDTRP", "IQ IN STATION CARD OUT");
    static uint8_t bits[20000];
    const int nb = group_bits(gr, ng, 1, bits, (int)sizeof(bits));
    mpx_gen_t g = {0};
    g.pilot_hz = 19000.0; g.pilot_amp = 0.09;
    g.rds_amp = 0.04; g.rds_ph0 = 2.0; g.bit0 = 0.8;
    g.bits = bits; g.nbits = nb; g.last_bit_index = -1000;
    g.l_hz = 440; g.l_amp = 0.5;
    static fm_dsp_t dsp;
    fm_dsp_init(&dsp);
    wfm_mpx_init(&s_mpx);
    static uint8_t iq[8192];
    double ph = 0;
    ls_rng_t rng; ls_rng_seed(&rng, 5);
    const int blocks = (int)((2.5 * nb / 1187.5 + 0.5) * WFM_MPX_RATE / 4096);
    for (int b = 0; b < blocks; ++b) {
        for (int i = 0; i < 4096; ++i) {
            const double v = mpx_next(&g);
            ph += 2.0 * PI_F * 75000.0 * v / WFM_MPX_RATE;
            const double noise_i = ((int)(ls_rng_u32(&rng) % 7) - 3) * 0.5;
            const double noise_q = ((int)(ls_rng_u32(&rng) % 7) - 3) * 0.5;
            iq[2 * i]     = (uint8_t)lrint(127.5 + 80.0 * cos(ph) + noise_i);
            iq[2 * i + 1] = (uint8_t)lrint(127.5 + 80.0 * sin(ph) + noise_q);
        }
        const int nd = fm_demod_disc(&dsp, iq, 8192, s_disc, 4096);
        wfm_mpx_process(&s_mpx, s_disc, nd, s_l, NULL, WFM_MPX_OUT);
        LS_CHECK(!fm_wfm_squelch(&dsp, 100, WFM_MPX_OUT));
    }
    const rds_info_t *in = &s_mpx.rds.info;
    LS_CHECK(s_mpx.stereo);
    LS_EQ_STR(in->ps, "ROUNDTRP");
    LS_EQ_STR(in->rt, "IQ IN STATION CARD OUT");
    LS_EQ_INT(in->pty, 10);
}

/* ---- the noise reading -------------------------------------------------- */

/* WFM's meter and the FM screen's CARRIER read fm_demod_disc's demod_noise.
   It used to be left untouched in WFM, so the screen showed "--" over a live
   station. These run broadcast through the dongle's path - complex Gaussian
   noise at a carrier-to-noise ratio across the 256 kHz, an optional gentle
   FIR for the dongle's anti-alias filter, levelled to `rms` LSB and
   quantised to 8-bit I/Q - and read what the screen would. */

static double gauss(ls_rng_t *r)
{
    const double u1 = ((double)ls_rng_u32(r) + 1.0) / 4294967297.0;
    const double u2 = (double)ls_rng_u32(r) / 4294967296.0;
    return sqrt(-2.0 * log(u1)) * cos(2.0 * PI_F * u2);
}

#define NO_CARRIER (-99.0)

static float wfm_noise_reading(double cnr_db, bool shaped, double rms, unsigned seed)
{
    mpx_gen_t g = {0};
    g.pilot_hz = 19000.0; g.pilot_amp = 0.09;
    g.l_hz = 440; g.l_amp = 0.6; g.r_hz = 1700; g.r_amp = 0.4;
    static fm_dsp_t dsp;
    fm_dsp_init(&dsp);
    ls_rng_t rng; ls_rng_seed(&rng, seed);
    /* Carrier amplitude 1, noise per component so A^2 / (2 sigma^2) is the
       ratio asked for; the level that reaches the ADC is set after. */
    const double carrier = cnr_db <= NO_CARRIER ? 0.0 : 1.0;
    const double sigma = cnr_db <= NO_CARRIER ? 1.0 : sqrt(0.5 / pow(10.0, cnr_db / 10.0));
    const double total = sqrt(carrier * carrier + 2.0 * sigma * sigma);
    double ph = 0.0;
    double hi[3] = {0}, hq[3] = {0};
    static uint8_t iq[16384];
    float reading = 0.0f;
    for (int block = 0; block < 6; ++block) {
        for (int i = 0; i < 8192; ++i) {
            ph += 2.0 * PI_F * 75000.0 * mpx_next(&g) / WFM_MPX_RATE;
            double zi = carrier * cos(ph) + sigma * gauss(&rng);
            double zq = carrier * sin(ph) + sigma * gauss(&rng);
            if (shaped) {
                /* [1 3 3 1] / 8: a binomial low-pass, down 9 dB at 64 kHz. */
                const double fi = (zi + 3.0 * hi[0] + 3.0 * hi[1] + hi[2]) / 8.0;
                const double fq = (zq + 3.0 * hq[0] + 3.0 * hq[1] + hq[2]) / 8.0;
                hi[2] = hi[1]; hi[1] = hi[0]; hi[0] = zi;
                hq[2] = hq[1]; hq[1] = hq[0]; hq[0] = zq;
                zi = fi * 1.6; zq = fq * 1.6;          /* about unity on noise */
            }
            const double ki = 127.5 + zi * rms / total, kq = 127.5 + zq * rms / total;
            iq[2 * i]     = (uint8_t)(ki < 0 ? 0 : ki > 255 ? 255 : lrint(ki));
            iq[2 * i + 1] = (uint8_t)(kq < 0 ? 0 : kq > 255 ? 255 : lrint(kq));
        }
        /* As fm_wfm_block takes a block: four chunks, the reading averaged. */
        float sum = 0.0f;
        for (int off = 0; off < 16384; off += FM_DSP_CHUNK) {
            fm_demod_disc(&dsp, iq + off, FM_DSP_CHUNK, s_disc, FM_DSP_CHUNK / 2);
            sum += dsp.demod_noise;
        }
        reading = sum / 4.0f;
    }
    return reading;
}

LS_CASE(wfm_noise_reads_hiss_on_dead_air_whatever_the_filter_or_level)
{
    const struct { bool shaped; double rms; } dongle[] = {
        { false, 40.0 }, { true, 40.0 }, { false, 3.0 }, { true, 60.0 },
    };
    for (unsigned k = 0; k < sizeof(dongle) / sizeof(dongle[0]); ++k) {
        const float n = wfm_noise_reading(NO_CARRIER, dongle[k].shaped, dongle[k].rms, 11 + k);
        LS_CHECK_MSG(n > 0.85f, "dead air (shaped %d, %.0f LSB) read %.3f",
                     (int)dongle[k].shaped, dongle[k].rms, (double)n);
        LS_CHECK_MSG(n > FM_WFM_CARRIER_NOISE, "dead air would read as a carrier");
    }
    /* Gain far too high: the ADC clips and flattens the envelope, and the
       hiss still does not pass for a carrier. */
    const float clipped = wfm_noise_reading(NO_CARRIER, false, 110.0, 31);
    LS_CHECK_MSG(clipped > FM_WFM_CARRIER_NOISE, "clipping dead air read %.3f", (double)clipped);
}

LS_CASE(wfm_noise_falls_as_a_station_rises_out_of_it)
{
    const double cnr[] = { 0.0, 6.0, 12.0, 20.0, 35.0 };
    for (int shaped = 0; shaped < 2; ++shaped) {
        float prev = wfm_noise_reading(NO_CARRIER, shaped, 40.0, 3);
        for (unsigned k = 0; k < sizeof(cnr) / sizeof(cnr[0]); ++k) {
            const float n = wfm_noise_reading(cnr[k], shaped, 40.0, 5 + k);
            LS_CHECK_MSG(n < prev, "%.0f dB read %.3f, not under %.3f", cnr[k], (double)n, (double)prev);
            prev = n;
        }
        /* 6 dB out of the noise is a carrier; 20 dB is a quiet one. */
        LS_CHECK(wfm_noise_reading(6.0, shaped, 40.0, 21) < FM_WFM_CARRIER_NOISE);
        LS_CHECK(wfm_noise_reading(20.0, shaped, 40.0, 22) < 0.05f);
    }
    /* A strong station on a dongle turned right down still reads quiet. */
    LS_CHECK(wfm_noise_reading(30.0, false, 3.0, 23) < FM_WFM_CARRIER_NOISE);
}

/* The LR driver emits signed bytes. The same quantisation and carrier
   power here isolate the pair rate and resampler from antenna effects. */
LS_CASE(wfm_rate_comparison)
{
    static fm_dsp_t dsp;
    for (int path = 0; path < 3; ++path) for (int db = 24; db >= 6; db -= 6) {
        const bool lr = path != 0, filtered = path == 2;
        int rate = lr ? 250000 : 256000;
        grp_t groups[32];
        uint8_t bits[4096];
        const char *ps = "TEST 250";
        int ng = build_groups(groups, 32, 0x4567, 6, ps, "WEATHER AT NOON");
        int nb = group_bits(groups, ng, 1, bits, sizeof(bits));
        mpx_gen_t g = { .rate=rate, .pilot_hz=19001, .pilot_amp=.09,
            .l_amp=.46, .l_hz=973, .r_amp=.27, .r_hz=1751, .bits=bits,
            .nbits=nb, .last_bit_index=-1, .bit0=.38, .rds_ph0=.3, .rds_amp=.04 };
        wfm_mpx_init(&s_mpx);
        wfm_mpx_set_mono(&s_mpx, lr);
        fm_dsp_init(&dsp);
        ls_rng_t rng; ls_rng_seed(&rng, 74);
        double ph = 0, sigma = 48 / sqrt(2 * pow(10, db / 10.0));
        /* A separate sensitivity check with a nominal +/-96 kHz low
           pass. This windowed sinc is a model, not the chip response.
           Put both the carrier and the noise through it before the ADC. */
        enum { TAPS = 49 };
        double taps[TAPS], hist[2][TAPS] = {0}, sum = 0;
        int pos = 0;
        for (int k = 0; k < TAPS; ++k) {
            double x = PI_F * (k - TAPS/2);
            double bw = 192000.0 / rate;
            taps[k] = (x ? sin(x*bw)/x : bw) * (.54 - .46*cos(2*PI_F*k/(TAPS-1)));
            sum += taps[k];
        }
        for (int k = 0; k < TAPS; ++k) taps[k] /= sum;
        int out = 0;
        for (int start = 0; start < rate * 4; ) {
            uint8_t iq[1024];
            int n = rate * 4 - start;
            if (n > 509) n = 509;
            for (int i = 0; i < n; ++i) {
                ph += 2 * PI_F * (75000 * mpx_next(&g) + 1500) / rate;
                for (int j = 0; j < 2; ++j) {
                    double v = 48 * (j ? sin(ph) : cos(ph)) + sigma * gauss(&rng);
                    if (filtered) {
                        hist[j][pos] = v;
                        v = 0;
                        for (int k = 0; k < TAPS; ++k)
                            v += taps[k] * hist[j][(pos + TAPS - k) % TAPS];
                    }
                    v += 128;
                    iq[2*i+j] = (uint8_t)lrint(fmax(0, fmin(255, v)));
                }
                pos = (pos + 1) % TAPS;
            }
            int nd = fm_demod_disc(&dsp, iq, n*2, s_disc, 512);
            out += lr ? wfm_mpx_250(&s_mpx, s_disc, nd, s_l, NULL, 40)
                      : wfm_mpx_process(&s_mpx, s_disc, nd, s_l, NULL, 40);
            start += n;
        }
        const rds_info_t *r = &s_mpx.rds.info;
        printf("%d pairs/s %s %d dB: pilot %d groups %u fixed %u bad %u PS %d RT %d\n",
            rate, filtered ? "192k model" : "flat", db, s_mpx.pilot,
            (unsigned)r->groups, (unsigned)r->blocks_fixed,
            (unsigned)r->blocks_bad, !strcmp(r->ps, ps), !strcmp(r->rt, "WEATHER AT NOON"));
        LS_EQ_INT(out, 64000);
        LS_CHECK(!lr || !s_mpx.stereo);
        if (db >= 12) {
            LS_CHECK(s_mpx.pilot);
            LS_EQ_STR(r->ps, ps);
            LS_EQ_STR(r->rt, "WEATHER AT NOON");
            LS_EQ_INT(r->pty, 6);
        }
        if (db == 24) {
            LS_CHECK(fabs(wfm_mpx_rds_hz(&s_mpx) - 3 * g.pilot_hz) < 10);
            LS_CHECK(s_mpx.rds_level > 0.01f && s_mpx.rds_level < 0.1f);
        }
    }
}

LS_CASE(deemphasis_poles_and_retune)
{
    for (int eu = 0; eu < 2; ++eu) {
        wfm_mpx_init(&s_mpx);
        wfm_mpx_deemphasis(&s_mpx, eu);
        LS_CHECK(fabs((1 - s_mpx.de_a) - exp(-62.5 / (eu ? 50 : 75))) < 1e-6);
        wfm_mpx_250(&s_mpx, s_disc, 37, s_l, NULL, 12);
        wfm_mpx_reset(&s_mpx);
        LS_EQ_INT(s_mpx.phase125, 0);
        LS_CHECK(!s_mpx.pilot && !s_mpx.rds.info.synced);
        LS_CHECK(wfm_mpx_rds_hz(&s_mpx) == 0.0f && s_mpx.rds_level == 0.0f);
    }
}

LS_CASE(wfm_speaker_follows_the_envelope_at_all_input_levels)
{
    const double levels[] = {40, 3, 60, 110};
    static fm_dsp_t d;
    for (int i = 0; i < 4; ++i) {
        fm_dsp_init(&d);
        const float hiss = wfm_noise_reading(NO_CARRIER, false, levels[i], 13 + i);
        const float station = wfm_noise_reading(12, false, levels[i], 23 + i);
        d.demod_noise = hiss;
        LS_CHECK(fm_wfm_squelch(&d, 0, 512));
        for (int j = 0; j < 12; ++j) LS_CHECK(!fm_wfm_squelch(&d, 1, 512));
        d.demod_noise = station;
        for (int j = 0; j < 5; ++j) fm_wfm_squelch(&d, 20, 512);
        LS_CHECK(fm_wfm_squelch(&d, 20, 512));
        for (int j = 0; j < 12; ++j) {
            d.demod_noise = j % 3 ? hiss : station;
            LS_CHECK(fm_wfm_squelch(&d, 20, 512));
        }
        for (int j = 0; j < 8; ++j) fm_wfm_squelch(&d, 20, 512);
        LS_CHECK(!fm_wfm_squelch(&d, 20, 512));
        LS_CHECK(fm_wfm_squelch(&d, 0, 512));
        d.demod_noise = 0;
        LS_CHECK(!fm_wfm_squelch(&d, 100, 512));
    }
}

LS_CASE(wfm_mono_fallback_still_measures_the_envelope)
{
    static fm_dsp_t d;
    static uint8_t iq[16384];
    int16_t audio[600];
    fm_dsp_init(&d);
    ls_rng_t rng; ls_rng_seed(&rng, 73);
    for (unsigned i = 0; i < sizeof(iq); ++i)
        iq[i] = (uint8_t)(127 + 20 * gauss(&rng));
    LS_EQ_INT(512, fm_demod_wide(&d, iq, sizeof(iq), audio, 600));
    LS_CHECK(d.demod_noise > 0.85f);
    for (unsigned i = 0; i < sizeof(iq); i += 2) {
        iq[i] = (uint8_t)(127 + 35 * cos(i * 0.25));
        iq[i + 1] = (uint8_t)(127 + 35 * sin(i * 0.25));
    }
    LS_EQ_INT(512, fm_demod_wide(&d, iq, sizeof(iq), audio, 600));
    LS_CHECK(d.demod_noise < 0.01f);
    memset(iq, 128, sizeof(iq));
    fm_demod_wide(&d, iq, sizeof(iq), audio, 600);
    LS_CHECK(d.demod_noise > 0.85f);
}
