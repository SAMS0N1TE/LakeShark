/* A made-up band in front of an LR2021, down to the samples its own program
   transforms: carriers, chirps, keyed and hopping signals and noise, through
   a receive filter that droops and folds as the measured one does, 8 bits,
   the Hann window, half decibels. For the waterfall's tests and pictures. */
#ifndef LR_AIR_H
#define LR_AIR_H
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

typedef enum { LRA_CW, LRA_LORA, LRA_FSK, LRA_OOK, LRA_HOP, LRA_BAND } lra_kind_t;
typedef struct {
    double hz; float dbm; lra_kind_t kind;
    double bw;                /* LORA, BAND: width; FSK: deviation; HOP: reach */
    double on_s, every_s, at_s;  /* on for so long, every so often; 0 always */
} lra_tx_t;

typedef struct {
    const lra_tx_t *tx; int n;
    float nf_dbm_hz;          /* noise density: -167 unless set              */
    bool own_marks;           /* the receiver's own spike and leak           */
    uint32_t seed;
} lra_t;

static inline double lra_rand(uint32_t *s) { *s = *s * 1664525u + 1013904223u; return ((*s >> 8) + 0.5) / 16777216.0; }
static inline double lra_gauss(uint32_t *s) { return sqrt(-2 * log(lra_rand(s))) * cos(2 * M_PI * lra_rand(s)); }

/* Table 11-4 by code, enough of it for the plans made here. */
static inline double lra_filter_hz(uint8_t code)
{
    static const double fam[4] = { 3076923, 2857143, 2666667, 2222222 };
    return fam[code >> 6] / (((code >> 3) & 7) + 1) / (double)(1 << (code & 7));
}
/* Power through the filter at `off` from the tune. FE: the bypass. */
static inline double lra_h2(uint8_t code, double off)
{
    if (code == 0xFE) return pow(10, -0.6 * pow(fabs(off) / 2.3e6, 3) / 1.0);
    return 1 / (1 + pow(fabs(off) * 2 / (lra_filter_hz(code) * 1.03), 9));
}
static inline bool lra_on(const lra_tx_t *e, double t)
{
    if (e->every_s <= 0) return true;
    double p = fmod(t - e->at_s, e->every_s);
    if (p < 0) p += e->every_s;
    return p < e->on_s;
}
static inline double lra_hop(const lra_tx_t *e, double t)
{
    uint32_t k = (uint32_t)(t / 0.05) * 2654435761u; k ^= k >> 13; k *= 1597334677u;
    return e->hz + (floor(((k >> 9) % 1000) / 1000.0 * e->bw / 200e3) * 200e3) - e->bw / 2;
}

static inline void lra_fft(double *re, double *im, int n)
{
    for (int i = 1, j = 0; i < n; i++) {
        int b = n >> 1; for (; j & b; b >>= 1) j ^= b; j ^= b;
        if (i < j) { double t = re[i]; re[i] = re[j]; re[j] = t; t = im[i]; im[i] = im[j]; im[j] = t; }
    }
    for (int l = 2; l <= n; l <<= 1)
        for (int i = 0; i < n; i += l) for (int k = 0; k < l / 2; k++) {
            const double c = cos(2 * M_PI * k / l), s = -sin(2 * M_PI * k / l);
            const int a = i + k, b = a + l / 2;
            const double x = re[b] * c - im[b] * s, y = re[b] * s + im[b] * c;
            re[b] = re[a] - x; im[b] = im[a] - y; re[a] += x; im[a] += y;
        }
}

/* One look: 256 samples at `rate` round `tune`, entry 9's 256 half-dB bytes.
   The scale is the driver's: half-dB / 2 - 178.5 is dBm for a carrier. */
static inline void lra_look(lra_t *a, double t0, double tune, double rate, uint8_t code, uint8_t out[256])
{
    static double re[256], im[256], wr[256], wi[256];
    const double nd = a->nf_dbm_hz ? a->nf_dbm_hz : -167;
    /* The noise and what is wide, shaped by the filter, folds and all. */
    for (int k = 0; k < 256; k++) {
        double p = 0;
        for (int z = -2; z <= 2; z++) {
            const double off = ((k < 128 ? k : k - 256) + z * 256) * rate / 256, h = lra_h2(code, off);
            double d = pow(10, nd / 10);
            for (int i = 0; i < a->n; i++)
                if (a->tx[i].kind == LRA_BAND && fabs(tune + off - a->tx[i].hz) < a->tx[i].bw / 2 && lra_on(&a->tx[i], t0))
                    d += pow(10, a->tx[i].dbm / 10) / a->tx[i].bw;
            p += d * h;
        }
        p *= rate / 256;
        re[k] = sqrt(p / 2) * lra_gauss(&a->seed); im[k] = -sqrt(p / 2) * lra_gauss(&a->seed);
    }
    lra_fft(re, im, 256);
    for (int n = 0; n < 256; n++) { wr[n] = re[n]; wi[n] = -im[n]; }
    for (int i = 0; i < a->n + (a->own_marks ? 2 : 0); i++) {
        lra_tx_t own = { 0, 0, LRA_CW, 0, 0, 0, 0 };
        const lra_tx_t *e = i < a->n ? &a->tx[i] : &own;
        if (i >= a->n) {
            own.hz = tune + (i == a->n ? -2666667.0 : 0);
            own.dbm = (float)(nd + 10 * log10(rate / 256) + (i == a->n ? 28 : code == 0xFE ? 0 : 9));
        }
        if (e->kind == LRA_BAND) continue;
        double f0 = e->kind == LRA_HOP ? lra_hop(e, t0) : e->hz;
        if (fabs(f0 - tune) > rate * 2 + e->bw) continue;
        double ph = 2 * M_PI * lra_rand(&a->seed);
        for (int n = 0; n < 256; n++) {
            const double t = t0 + n / rate;
            double f = f0;
            if (e->kind == LRA_LORA) {      /* SF7 up-chirps, a new start each symbol */
                const double ts = 128 / e->bw, s = floor(t / ts), u = t / ts - s;
                f += e->bw * (fmod(u + fmod(s * 0.6180339, 1), 1) - 0.5);
            } else if (e->kind == LRA_FSK || e->kind == LRA_HOP)
                f += ((int)(t * 9600 * 1.7) * 7 % 5 & 1 ? 1 : -1) * (e->kind == LRA_HOP ? 25e3 : e->bw);
            ph += 2 * M_PI * (f - tune) / rate;
            if (!lra_on(e, t) || (e->kind == LRA_OOK && ((int)(t / 0.0005) * 5 % 7 & 1))) continue;
            const double amp = sqrt(pow(10, e->dbm / 10) * lra_h2(code, f - tune));
            wr[n] += amp * cos(ph); wi[n] += amp * sin(ph);
        }
    }
    /* Counts: one gain step for every rate, a carrier of -114.2 dBm is one. */
    const double gain = pow(10, 114.2 / 20);
    for (int n = 0; n < 256; n++) {
        const double w = 0.5 - 0.5 * cos(2 * M_PI * n / 256);
        double x = floor(wr[n] * gain + 0.5), y = floor(wi[n] * gain + 0.5);
        x = x > 127 ? 127 : x < -128 ? -128 : x; y = y > 127 ? 127 : y < -128 ? -128 : y;
        re[n] = x * w; im[n] = y * w;
    }
    lra_fft(re, im, 256);
    for (int k = 0; k < 256; k++) {
        const double p = (re[k] * re[k] + im[k] * im[k]) / (128.0 * 128 * gain * gain);
        const int v = (int)(2 * (10 * log10(p + 1e-30) + 178.5));
        out[k] = (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
    }
}

/* A capture of n samples, a power of two, as the chip hands them out: 6 bits,
   and brought to about the same strength whatever is in it. Noise alone is 72
   counts squared a sample, and nothing gets much over 200. */
static inline void lra_shot(lra_t *a, double t0, double tune, double rate, uint8_t code, int8_t *iq, int n)
{
    static double re[4096], im[4096];
    const double nd = a->nf_dbm_hz ? a->nf_dbm_hz : -166;
    for (int k = 0; k < n; k++) {
        double p = 0;
        for (int z = -1; z <= 1; z++) {
            const double off = ((k < n / 2 ? k : k - n) + z * n) * rate / n;
            double d = pow(10, nd / 10);
            for (int i = 0; i < a->n; i++)
                if (a->tx[i].kind == LRA_BAND && fabs(tune + off - a->tx[i].hz) < a->tx[i].bw / 2 && lra_on(&a->tx[i], t0))
                    d += pow(10, a->tx[i].dbm / 10) / a->tx[i].bw;
            p += d * lra_h2(code, off);
        }
        p *= rate / n;
        re[k] = sqrt(p / 2) * lra_gauss(&a->seed); im[k] = sqrt(p / 2) * lra_gauss(&a->seed);
    }
    lra_fft(re, im, n);
    for (int i = 0; i < a->n + (a->own_marks ? 1 : 0); i++) {
        const lra_tx_t own = { tune, (float)(nd + 10 * log10(rate / 256) + 9), LRA_CW, 0, 0, 0, 0 };
        const lra_tx_t *e = i < a->n ? &a->tx[i] : &own;
        if (e->kind == LRA_BAND) continue;
        const double f0 = e->kind == LRA_HOP ? lra_hop(e, t0) : e->hz;
        if (fabs(f0 - tune) > rate * 2 + e->bw) continue;
        double ph = 2 * M_PI * lra_rand(&a->seed);
        for (int k = 0; k < n; k++) {
            const double t = t0 + k / rate;
            double f = f0;
            if (e->kind == LRA_LORA) {
                const double ts = 128 / e->bw, s = floor(t / ts), u = t / ts - s;
                f += e->bw * (fmod(u + fmod(s * 0.6180339, 1), 1) - 0.5);
            } else if (e->kind == LRA_FSK || e->kind == LRA_HOP)
                f += ((int)(t * 9600 * 1.7) * 7 % 5 & 1 ? 1 : -1) * (e->kind == LRA_HOP ? 25e3 : e->bw);
            ph += 2 * M_PI * (f - tune) / rate;
            if (!lra_on(e, t) || (e->kind == LRA_OOK && ((int)(t / 0.0005) * 5 % 7 & 1))) continue;
            const double amp = sqrt(pow(10, e->dbm / 10) * lra_h2(code, f - tune));
            re[k] += amp * cos(ph); im[k] += amp * sin(ph);
        }
    }
    double p = 0;
    for (int k = 0; k < n; k++) p += (re[k] * re[k] + im[k] * im[k]) / n;
    double gain = 72 / (pow(10, nd / 10) * lra_filter_hz(code));
    if (p * gain > 200) gain = 200 / p;
    gain = sqrt(gain);
    for (int k = 0; k < n; k++) {
        const double x = floor(re[k] * gain + 0.5), y = floor(im[k] * gain + 0.5);
        iq[2 * k] = (int8_t)(x > 31 ? 31 : x < -32 ? -32 : x); iq[2 * k + 1] = (int8_t)(y > 31 ? 31 : y < -32 ? -32 : y);
    }
}

/* One RSSI point: what falls into the filter at that moment. */
static inline float lra_rssi(lra_t *a, double t, double hz, double bw)
{
    const double nd = a->nf_dbm_hz ? a->nf_dbm_hz : -167;
    double p = pow(10, nd / 10) * bw * (0.7 + 0.6 * lra_rand(&a->seed));
    for (int i = 0; i < a->n; i++) {
        const lra_tx_t *e = &a->tx[i];
        if (!lra_on(e, t)) continue;
        const double f = e->kind == LRA_HOP ? lra_hop(e, t) : e->hz;
        const double half = (bw + (e->kind == LRA_LORA || e->kind == LRA_BAND ? e->bw : 0)) / 2;
        if (fabs(f - hz) < half) p += pow(10, e->dbm / 10) * (e->kind == LRA_BAND ? bw / e->bw : 1);
    }
    return (float)(floor(20 * log10(p) + 0.5) / 2);
}

/* The bands the pictures are taken on. */
static const lra_tx_t LRA_WORLD[] = {
    { 433920000, -92, LRA_OOK, 0, 0.35, 1.6, 0.2 }, { 433868000, -98, LRA_FSK, 30000, 0.12, 2.3, 0.9 },
    { 434200000, -112, LRA_CW, 0, 0, 0, 0 }, { 433775000, -100, LRA_LORA, 125000, 0.4, 3.1, 1.1 },
    { 434500000, -110, LRA_CW, 0, 0, 0, 0 }, { 434512000, -110, LRA_CW, 0, 0, 0, 0 }, { 433300000, -104, LRA_LORA, 62500, 0.5, 2.7, 0.3 },
    { 910525000, -96, LRA_LORA, 62500, 0.5, 2.1, 0.4 }, { 909875000, -100, LRA_LORA, 250000, 0.3, 2.9, 1.3 },
    { 911000000, -112, LRA_CW, 0, 0, 0, 0 }, { 911200000, -100, LRA_FSK, 20000, 0.06, 0.9, 0.1 },
    { 903900000, -98, LRA_LORA, 125000, 0.3, 2.2, 0 }, { 904700000, -101, LRA_LORA, 125000, 0.2, 3.4, 1 },
    { 906875000, -92, LRA_LORA, 250000, 0.5, 2.6, 0.6 }, { 921400000, -108, LRA_CW, 0, 0, 0, 0 }, { 913250000, -110, LRA_CW, 0, 0, 0, 0 },
    { 920000000, -88, LRA_HOP, 14000000, 0, 0, 0 },
    { 2412000000.0, -72, LRA_BAND, 17000000, 0.05, 0.4, 0 }, { 2437000000.0, -80, LRA_BAND, 17000000, 0.2, 0.9, 0.3 },
    { 2402000000.0, -86, LRA_FSK, 250000, 0.03, 0.25, 0 }, { 2426000000.0, -86, LRA_FSK, 250000, 0.03, 0.25, 0.03 },
    { 2480000000.0, -86, LRA_FSK, 250000, 0.03, 0.25, 0.06 }, { 2465000000.0, -100, LRA_CW, 0, 0, 0, 0 },
    { 152600000, -90, LRA_FSK, 4500, 2, 7, 1 }, { 162550000, -98, LRA_FSK, 3000, 0, 0, 0 }, { 460125000, -95, LRA_FSK, 3000, 0, 0, 0 },
    { 742000000, -80, LRA_BAND, 10000000, 0, 0, 0 }, { 751000000, -84, LRA_BAND, 10000000, 0, 0, 0 }, { 881500000, -80, LRA_BAND, 10000000, 0, 0, 0 },
    { 851250000, -92, LRA_FSK, 3000, 0, 0, 0 }, { 853387500, -97, LRA_FSK, 3000, 0, 0, 0 }, { 929612500, -90, LRA_FSK, 4500, 0.8, 2.4, 0 },
};
#define LRA_WORLD_N ((int)(sizeof(LRA_WORLD) / sizeof(LRA_WORLD[0])))
#endif
