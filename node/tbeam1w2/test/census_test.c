/* Host replay of synthetic 433.92 MHz traffic through main/census_dsp.c,
 * fed as raw IQ16 FIFO bytes at 500 kS/s like the node's ring delivers them.
 *
 *   python node/tbeam1w2/test/run_census_test.py
 *
 * Noise floor -70 dBFS over the 500 kHz capture. Scenes, in stream order:
 *   A x3   2-FSK +12.0 kHz, dev 25 kHz, 4800 Bd, 60 ms, SNR 25 dB
 *   B x2   the same model 3 kHz higher (another unit's crystal)
 *   D      2-FSK on 0 Hz exactly (the tuned frequency), dev 30 kHz, 2400 Bd
 *   O x2   OOK PWM -20 kHz, 400 us unit (2500 Bd), 24 bits
 *   A weak A at SNR 12 dB
 *   C      2-FSK -25 kHz, dev 10 kHz, 9600 Bd, 300 ms (longer than one burst buffer)
 *   E x2   narrow 2-FSK like a +38.8 kHz test sender: tones
 *          1.63 kHz apart (dev 815 Hz), 1200 Bd, 122 ms, SNR 9.5 dB
 *   F x2   its neighbour at +41.6 kHz, SNR 5 dB (XE showed 6-7 dB over the floor)
 *   G x2   a fast narrow FSK: 1.6 kHz spacing at 4900 Bd (index 0.33), 131 ms,
 *          SNR 12 dB, only 2..3 decimated pairs per symbol
 *   H, J   steady carriers at -35 and -38 kHz, SNR 6 and 9 dB, 125 ms: cw, no baud
 *   K x2   a 433.9617 MHz test sender as 0.1.3 saw it: NRZ OOK
 *          at 4900 Bd, 125 ms, no second tone within 80 kHz, occupied band
 *          about 1 kHz (the carrier line holds most of the power), SNR 5 dB;
 *          each followed 181.9 ms after its start by a 0.6 ms blip near its
 *          carrier, as the real ones are: the blip must keep K's ID
 * The noise is shaped by a 4-tap boxcar like the chip's filter (most of it
 * inside +-62.5 kHz), so the SNR after decimation is not flattered.
 * Detector threshold 5 dB, the job's default.
 */
#include "census_dsp.h"
#include "node.h"
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

node_view_t V;

#include <time.h>
static uint64_t host_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
}

#define FS 500000.0
#define MAXL 256
static char lines[MAXL][NODE_LINE_MAX];
static unsigned nlines;

void node_emit(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    if(nlines < MAXL) vsnprintf(lines[nlines++], NODE_LINE_MAX, fmt, ap);
    va_end(ap);
}

static int fails, checks;
#define CHECK(c, ...) do { checks++; if(!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while(0)

/* ---- signal --------------------------------------------------------- */
static uint64_t rng = 0x9E3779B97F4A7C15ull;
static double uni(void) { rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17; return ((rng >> 11) + 0.5) / 9007199254740992.0; }
static double gauss(void) { return sqrt(-2.0 * log(uni())) * cos(2.0 * M_PI * uni()); }
static const double NOISE_SD = 7.33;   /* per component: -70 dBFS total */
static double amp_for(double snr_db) { return NOISE_SD * sqrt(2.0) * pow(10.0, snr_db / 20.0); }

static uint8_t buf[4 * 1024];
static unsigned bufn;
static double nz[4][2];
static unsigned nzi;
static void put(double i, double q)
{
    nz[nzi][0] = gauss() * NOISE_SD; nz[nzi][1] = gauss() * NOISE_SD; nzi = (nzi + 1) & 3;
    i += 0.5 * (nz[0][0] + nz[1][0] + nz[2][0] + nz[3][0]);
    q += 0.5 * (nz[0][1] + nz[1][1] + nz[2][1] + nz[3][1]);
    i = i > 32767 ? 32767 : i < -32768 ? -32768 : i;
    q = q > 32767 ? 32767 : q < -32768 ? -32768 : q;
    const int16_t I = (int16_t)lrint(i), Q = (int16_t)lrint(q);
    buf[bufn++] = (uint8_t)(I & 0xFF); buf[bufn++] = (uint8_t)((uint16_t)I >> 8);
    buf[bufn++] = (uint8_t)(Q & 0xFF); buf[bufn++] = (uint8_t)((uint16_t)Q >> 8);
    if(bufn == sizeof(buf)) { cen_feed(buf, bufn); bufn = 0; }
}
static void noise_ms(double ms) { for(unsigned k = 0; k < (unsigned)(ms * FS / 1000); k++) put(0, 0); }

static uint32_t lfsr = 0xACE1u;
static int bit(void) { const unsigned b = ((lfsr >> 0) ^ (lfsr >> 2) ^ (lfsr >> 3) ^ (lfsr >> 5)) & 1u; lfsr = (lfsr >> 1) | (b << 15); return (int)(lfsr & 1u); }

/* Continuous-phase 2-FSK: 32 preamble symbols 1010..., then data. */
static void fsk(double off, double dev, double baud, double snr_db, double ms)
{
    const double a = amp_for(snr_db);
    const unsigned n = (unsigned)(ms * FS / 1000);
    double ph = uni() * 2 * M_PI;
    long sym = -1; int b = 0;
    for(unsigned k = 0; k < n; k++) {
        const long s = (long)floor(k * baud / FS);
        if(s != sym) { sym = s; b = s < 32 ? (int)(s & 1) : bit(); }
        ph += 2 * M_PI * (off + (b ? dev : -dev)) / FS;
        put(a * cos(ph), a * sin(ph));
    }
}
/* NRZ OOK: one bit a symbol, on for 1, off for 0; 16 preamble 1010... */
static void nrz(double off, double baud, double snr_db, double ms)
{
    const double a = amp_for(snr_db);
    const unsigned n = (unsigned)(ms * FS / 1000);
    double ph = 0;
    long sym = -1; int b = 1;
    for(unsigned k = 0; k < n; k++) {
        const long s = (long)floor(k * baud / FS);
        if(s != sym) { sym = s; b = s < 16 ? (int)!(s & 1) : bit(); }
        ph += 2 * M_PI * off / FS;
        if(b) put(a * cos(ph), a * sin(ph)); else put(0, 0);
    }
}
/* OOK PWM: 1 = on 3 units, off 1; 0 = on 1, off 3. */
static void ook(double off, double unit_us, unsigned bits, double snr_db)
{
    const double a = amp_for(snr_db);
    const unsigned u = (unsigned)(unit_us * FS / 1e6);
    double ph = 0;
    for(unsigned k = 0; k < bits; k++) {
        const int b = bit();
        const unsigned on = (b ? 3 : 1) * u, offn = (b ? 1 : 3) * u;
        for(unsigned i = 0; i < on; i++) { ph += 2 * M_PI * off / FS; put(a * cos(ph), a * sin(ph)); }
        for(unsigned i = 0; i < offn; i++) { ph += 2 * M_PI * off / FS; put(0, 0); }
    }
}

/* ---- parse ----------------------------------------------------------- */
typedef struct { double t, hz, off, dur; int fp; char mod[8]; double dev, baud; } xt_t;
static xt_t xt[64];
static unsigned nxt, nxe, xe_ok;

static void parse(void)
{
    for(unsigned i = 0; i < nlines; i++) {
        const char *l = lines[i];
        if(!strncmp(l, "XT ", 3)) {
            xt_t x = {0};
            double p2, p2db, w, pw; unsigned rise, n;
            const int k = sscanf(l + 3, "%lf %lf %lf %lf %lf %lf %lf %u %lf %u fp=%d mod=%7s dev=%lf baud=%lf",
                                 &x.t, &x.hz, &x.off, &p2, &p2db, &w, &x.dur, &rise, &pw, &n, &x.fp, x.mod, &x.dev, &x.baud);
            CHECK(k == 14, "XT line parses: %s", l);
            if(nxt < 64) xt[nxt++] = x;
        } else if(!strncmp(l, "XE ", 3)) {
            int fp; char hex[80];
            nxe++;
            if(sscanf(l + 3, "%d %79s", &fp, hex) == 2 && strlen(hex) == 2 * CEN_ENV) xe_ok++;
        }
    }
}

static const xt_t *at(unsigned i) { static xt_t none; return i < nxt ? &xt[i] : &none; }

/* baud < 0: the rate may also come out unknown (0) at this SNR, never wrong. */
static void expect_fsk(unsigned i, const char *name, double off, double dev, double baud)
{
    const bool maybe = baud < 0;
    baud = fabs(baud);
    const xt_t *x = at(i);
    const double tol_c = dev < 2000 ? 150 : 400, tol_d = dev < 2000 ? 0.15 * dev : 0.06 * dev + 500;
    CHECK(!strcmp(x->mod, "fsk"), "%s (#%u) is fsk, got '%s'", name, i, x->mod);
    CHECK(fabs(x->off - off) < tol_c, "%s (#%u) centre %.0f Hz, want %.0f +-%.0f", name, i, x->off, off, tol_c);
    CHECK(fabs(x->dev - dev) < tol_d, "%s (#%u) deviation %.0f Hz, want %.0f", name, i, x->dev, dev);
    CHECK(fabs(x->baud - baud) < 0.05 * baud || (maybe && x->baud == 0), "%s (#%u) %.0f Bd, want %.0f +-5%%", name, i, x->baud, baud);
    CHECK(fabs(x->hz - (433920000.0 + x->off)) < 1, "%s (#%u) abs_hz = centre + off", name, i);
}

int main(void)
{
    if(getenv("CEN_SEED")) { rng ^= strtoull(getenv("CEN_SEED"), NULL, 10) * 0x9E3779B97F4A7C15ull; if(!rng) rng = 1; }
    static int16_t biq[2 * CEN_CAP];
    static float re[CEN_FFT_MAX], im[CEN_FFT_MAX], fq[CEN_FFT_MAX];
    memset(&CEN, 0, sizeof(CEN));
    CEN.rate = 500000; CEN.pair_bytes = 4; CEN.center_hz = 433920000u;
    CEN.thr = 3.1623f; CEN.fp_hz = 1500; CEN.bw_hz = 125000; CEN.t0_us = 0;
    CEN.biq = biq; CEN.re = re; CEN.im = im; CEN.fq = fq; CEN.now_us = host_us;
    cen_start();

    noise_ms(80);
    for(int r = 0; r < 3; r++) { fsk(12000, 25000, 4800, 25, 60); noise_ms(120); }      /* 0..2 A */
    for(int r = 0; r < 2; r++) { fsk(15000, 25000, 4800, 25, 60); noise_ms(120); }      /* 3..4 B */
    fsk(0, 30000, 2400, 25, 80); noise_ms(120);                                          /* 5 D */
    for(int r = 0; r < 2; r++) { ook(-20000, 400, 24, 25); noise_ms(120); }             /* 6..7 O */
    fsk(12000, 25000, 4800, 12, 60); noise_ms(120);                                      /* 8 weak A */
    fsk(-25000, 10000, 9600, 25, 300); noise_ms(120);                                    /* 9..11 C */
    for(int r = 0; r < 2; r++) { fsk(38830, 815, 1200, 9.5, 122); noise_ms(150); }      /* 12..13 E */
    for(int r = 0; r < 2; r++) { fsk(41590, 815, 1200, 5, 122); noise_ms(150); }        /* 14..15 F */
    for(int r = 0; r < 2; r++) { fsk(41650, 800, 4900, 12, 131); noise_ms(150); }       /* 16..17 G */
    for(int r = 0; r < 2; r++) {                                                         /* 18..21 H J */
        fsk(-35000, 0, 1000, 6, 125); noise_ms(150);
        fsk(-38000, 0, 1000, 9, 125); noise_ms(150);
    }
    for(int r = 0; r < 2; r++) {                                       /* 22..25 K, each with its tail */
        nrz(41690, 4900, 5, 125); noise_ms(56.9);
        fsk(41400, 0, 1000, 12, 0.6); noise_ms(150);
    }
    if(bufn) cen_feed(buf, bufn);
    cen_flush();
    parse();

    for(unsigned i = 0; i < nlines; i++) printf("  %s\n", lines[i]);
    CHECK(nxt == 26, "26 bursts measured, got %u (detector bursts %u)", nxt, CEN.bursts);
    CHECK(nxe == nxt && xe_ok == nxe, "one 64-digit XE per XT (%u XE, %u well formed, %u XT)", nxe, xe_ok, nxt);

    for(unsigned i = 0; i < 3; i++) expect_fsk(i, "A", 12000, 25000, 4800);
    CHECK(at(0)->fp == at(1)->fp && at(1)->fp == at(2)->fp, "A keeps one fingerprint (%d %d %d)", at(0)->fp, at(1)->fp, at(2)->fp);
    for(unsigned i = 3; i < 5; i++) expect_fsk(i, "B", 15000, 25000, 4800);
    CHECK(at(3)->fp == at(4)->fp && at(3)->fp != at(0)->fp, "B is one fingerprint apart from A (%d %d vs %d)", at(3)->fp, at(4)->fp, at(0)->fp);
    expect_fsk(5, "D on 0 Hz", 0, 30000, 2400);
    for(unsigned i = 6; i < 8; i++) {
        const xt_t *x = at(i);
        CHECK(!strcmp(x->mod, "ook"), "O (#%u) is ook, got '%s'", i, x->mod);
        CHECK(fabs(x->off + 20000) < 200, "O (#%u) carrier %.0f Hz, want -20000", i, x->off);
        CHECK(fabs(x->baud - 2500) < 0.08 * 2500, "O (#%u) %.0f Bd, want 2500 +-8%%", i, x->baud);
    }
    CHECK(at(6)->fp == at(7)->fp, "O keeps one fingerprint (%d %d)", at(6)->fp, at(7)->fp);
    expect_fsk(8, "weak A", 12000, 25000, 4800);
    CHECK(at(8)->fp == at(0)->fp, "weak A matches A (%d vs %d)", at(8)->fp, at(0)->fp);
    for(unsigned i = 9; i < 12; i++) expect_fsk(i, "C", -25000, 10000, 9600);
    CHECK(at(9)->fp == at(10)->fp && at(10)->fp == at(11)->fp, "C pieces keep one fingerprint (%d %d %d)", at(9)->fp, at(10)->fp, at(11)->fp);
    for(unsigned i = 12; i < 14; i++) expect_fsk(i, "E narrow", 38830, 815, 1200);
    for(unsigned i = 14; i < 16; i++) expect_fsk(i, "F narrow weak", 41590, 815, -1200);
    CHECK(at(12)->fp == at(13)->fp && at(14)->fp == at(15)->fp && at(12)->fp != at(14)->fp,
          "E and F keep one fingerprint each (%d %d, %d %d)", at(12)->fp, at(13)->fp, at(14)->fp, at(15)->fp);
    for(unsigned i = 16; i < 18; i++) expect_fsk(i, "G narrow fast", 41650, 800, 4900);
    CHECK(at(16)->fp == at(17)->fp, "G keeps one fingerprint (%d %d)", at(16)->fp, at(17)->fp);
    for(unsigned i = 18; i < 22; i++) {
        const xt_t *x = at(i);
        const double want = (i % 2) ? -38000 : -35000;
        CHECK(!strcmp(x->mod, "cw"), "H/J (#%u) is cw, got '%s'", i, x->mod);
        CHECK(fabs(x->off - want) < 150, "H/J (#%u) carrier %.0f Hz, want %.0f", i, x->off, want);
        CHECK(x->baud == 0, "H/J (#%u) no baud for a carrier, got %.0f", i, x->baud);
    }
    CHECK(at(18)->fp == at(20)->fp && at(19)->fp == at(21)->fp && at(18)->fp != at(19)->fp,
          "H and J keep one fingerprint each (%d %d, %d %d)", at(18)->fp, at(20)->fp, at(19)->fp, at(21)->fp);
    for(unsigned i = 22; i < 26; i += 2) {
        const xt_t *x = at(i);
        CHECK(!strcmp(x->mod, "ook"), "K (#%u) is ook, got '%s'", i, x->mod);
        CHECK(fabs(x->off - 41690) < 300, "K (#%u) carrier %.0f Hz, want 41690", i, x->off);
        CHECK(fabs(x->baud - 4900) < 0.05 * 4900, "K (#%u) %.0f Bd, want 4900 +-5%%", i, x->baud);
    }
    CHECK(at(22)->fp == at(24)->fp, "K keeps one fingerprint (%d %d)", at(22)->fp, at(24)->fp);
    CHECK(at(23)->fp == at(22)->fp && at(25)->fp == at(22)->fp, "K's tails keep K's ID (%d %d vs %d)", at(23)->fp, at(25)->fp, at(22)->fp);
    CHECK(CEN.nfp == 11, "eleven transmitters, got %u", CEN.nfp);
    printf("longest analysis %.1f ms on this PC\n", CEN.an_max_us / 1000.0);

    printf("%d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
