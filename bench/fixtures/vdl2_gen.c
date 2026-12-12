#include "vdl2_gen.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define PI 3.14159265358979323846
#define SYMRATE 10500.0

static uint8_t gx[512], gl[256];
static int ginit;

static void gf_init(void)
{
    if (ginit) return;
    unsigned x = 1;
    for (int i = 0; i < 255; i++) {
        gx[i] = (uint8_t)x;
        gl[x] = (uint8_t)i;
        x <<= 1;
        if (x & 0x100) x ^= 0x187;
    }
    for (int i = 255; i < 512; i++) gx[i] = gx[i - 255];
    ginit = 1;
}

static uint8_t gm(uint8_t a, uint8_t b) { return (a && b) ? gx[gl[a] + gl[b]] : 0; }

void vdl2_rng_seed(vdl2_rng_t *r, uint32_t seed) { r->s = seed ? seed : 0x9e3779b9u; }

uint32_t vdl2_rng_u32(vdl2_rng_t *r)
{
    uint32_t x = r->s;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    return r->s = x;
}

static double rng_unit(vdl2_rng_t *r) { return ((double)(vdl2_rng_u32(r) >> 8) + 0.5) / 16777216.0; }

float vdl2_rng_gauss(vdl2_rng_t *r)
{
    const double u = rng_unit(r), v = rng_unit(r);
    return (float)(sqrt(-2.0 * log(u)) * cos(2.0 * PI * v));
}

void vdl2_gen_default(vdl2_gen_cfg_t *c)
{
    memset(c, 0, sizeof(*c));
    c->rate = 125000.0f;
    c->snr_db = 1000.0f;
    c->gain = 1.0f;
    c->lead_sym = 120;
    c->tail_sym = 40;
    c->seed = 1;
}

void vdl2_gen_rs_encode(const uint8_t *msg, uint8_t *par)
{
    gf_init();
    uint8_t g[7] = { 1 };
    for (int j = 0; j < 6; j++) {
        const uint8_t root = gx[(120 + j) % 255];
        for (int i = j + 1; i >= 1; i--) g[i] = (uint8_t)(g[i - 1] ^ gm(g[i], root));
        g[0] = gm(g[0], root);
    }
    uint8_t reg[6] = { 0 };
    for (int i = 0; i < 249; i++) {
        const uint8_t fb = (uint8_t)(msg[i] ^ reg[0]);
        for (int k = 0; k < 5; k++) reg[k] = (uint8_t)(reg[k + 1] ^ gm(fb, g[5 - k]));
        reg[5] = gm(fb, g[0]);
    }
    memcpy(par, reg, 6);
}

uint16_t vdl2_gen_fcs(const uint8_t *d, int len)
{
    uint16_t c = 0xFFFF;
    for (int i = 0; i < len; i++) {
        c ^= d[i];
        for (int k = 0; k < 8; k++) c = (c & 1) ? (uint16_t)((c >> 1) ^ 0x8408) : (uint16_t)(c >> 1);
    }
    return (uint16_t)~c;
}

static uint32_t rev_n(uint32_t v, int n)
{
    uint32_t r = 0;
    for (int i = 0; i < n; i++) r |= ((v >> i) & 1u) << (n - 1 - i);
    return r;
}

int vdl2_gen_addr(uint8_t *out, uint8_t type, uint8_t status, uint32_t addr, int last)
{
    (void)last;
    const uint32_t a = ((uint32_t)status << 27) | ((uint32_t)type << 24) | (addr & 0xFFFFFFu);
    const uint32_t r = rev_n(a, 28);
    out[0] = (uint8_t)((r & 0x7f) << 1);
    out[1] = (uint8_t)(((r >> 7) & 0x7f) << 1);
    out[2] = (uint8_t)(((r >> 14) & 0x7f) << 1);
    out[3] = (uint8_t)((((r >> 21) & 0x7f) << 1) | 1);
    return 4;
}

static void put_crc16_bcs(uint8_t *p, int len, uint8_t *crc)
{
    uint16_t c = 0;
    for (int i = 0; i < len; i++) {
        c ^= p[i];
        for (int k = 0; k < 8; k++) c = (c & 1) ? (uint16_t)((c >> 1) ^ 0x8408) : (uint16_t)(c >> 1);
    }
    crc[0] = (uint8_t)(c & 0xff);
    crc[1] = (uint8_t)(c >> 8);
}

static uint8_t parity7(uint8_t b)
{
    int n = 0;
    for (int i = 0; i < 7; i++) n += (b >> i) & 1;
    return (uint8_t)((b & 0x7f) | ((n & 1) ? 0 : 0x80));
}

int vdl2_gen_acars_frame(uint8_t *out, vdl2_rng_t *r, int uplink, uint32_t icao, int text_len)
{
    int n = 0;
    n += vdl2_gen_addr(out + n, uplink ? 1 : 4, 0, uplink ? icao : 0x0abcde, 0);
    n += vdl2_gen_addr(out + n, uplink ? 4 : 1, 0, uplink ? 0x0abcde : icao, 1);
    out[n++] = 0x00;
    out[n++] = 0xff;
    out[n++] = 0xff;
    out[n++] = 0x01;
    const int a0 = n;
    out[n++] = '2';
    for (int i = 0; i < 7; i++) out[n++] = i == 0 ? '.' : (uint8_t)('A' + (int)(vdl2_rng_u32(r) % 26));
    out[n++] = 0x15;
    out[n++] = (uint8_t)('A' + (int)(vdl2_rng_u32(r) % 26));
    out[n++] = (uint8_t)('0' + (int)(vdl2_rng_u32(r) % 10));
    out[n++] = uplink ? 'A' : (uint8_t)('0' + (int)(vdl2_rng_u32(r) % 10));
    out[n++] = 0x02;
    if (!uplink) {
        out[n++] = 'M';
        out[n++] = '0';
        out[n++] = '1';
        out[n++] = 'A';
        for (int i = 0; i < 6; i++) out[n++] = i < 2 ? 'A' : (uint8_t)('0' + (int)(vdl2_rng_u32(r) % 10));
    }
    for (int i = 0; i < text_len; i++) out[n++] = (uint8_t)(32 + (int)(vdl2_rng_u32(r) % 95));
    out[n++] = 0x03;
    for (int i = a0; i < n; i++) out[i] = parity7(out[i]);
    uint8_t crc[2];
    put_crc16_bcs(out + a0, n - a0, crc);
    out[n++] = crc[0];
    out[n++] = crc[1];
    out[n++] = 0x7f;
    return n;
}

int vdl2_gen_xid_frame(uint8_t *out, uint32_t icao, float lat, float lon, int alt_k)
{
    int n = 0;
    n += vdl2_gen_addr(out + n, 4, 0, 0x0abcde, 0);
    n += vdl2_gen_addr(out + n, 1, 0, icao, 1);
    out[n++] = 0xbf;
    out[n++] = 0x82;
    out[n++] = 0x80;
    out[n++] = 0x00;
    out[n++] = 0x00;
    out[n++] = 0xf0;
    const int lenpos = n;
    n += 2;
    const int g0 = n;
    out[n++] = 0x01;
    out[n++] = 0x01;
    out[n++] = 0x00;
    out[n++] = 0x84;
    out[n++] = 0x04;
    const int la = (int)lroundf(lat * 10.0f) & 0xfff;
    const int lo = (int)lroundf(lon * 10.0f) & 0xfff;
    out[n++] = (uint8_t)(la >> 4);
    out[n++] = (uint8_t)(((la & 0xf) << 4) | (lo >> 8));
    out[n++] = (uint8_t)(lo & 0xff);
    out[n++] = (uint8_t)alt_k;
    const int glen = n - g0;
    out[lenpos] = (uint8_t)(glen >> 8);
    out[lenpos + 1] = (uint8_t)(glen & 0xff);
    return n;
}

typedef struct {
    uint8_t *b;
    int n, cap;
} bitbuf_t;

static void put_bit(bitbuf_t *s, int v)
{
    if (s->n < s->cap) s->b[s->n] = (uint8_t)v;
    s->n++;
}

static void put_flag(bitbuf_t *s)
{
    static const uint8_t f[8] = { 0, 1, 1, 1, 1, 1, 1, 0 };
    for (int i = 0; i < 8; i++) put_bit(s, f[i]);
}

static void hdlc_stream(const uint8_t *const *frames, const int *lens, int nframes, bitbuf_t *s)
{
    put_flag(s);
    for (int f = 0; f < nframes; f++) {
        uint8_t tmp[1200];
        memcpy(tmp, frames[f], (size_t)lens[f]);
        const uint16_t fcs = vdl2_gen_fcs(tmp, lens[f]);
        tmp[lens[f]] = (uint8_t)(fcs & 0xff);
        tmp[lens[f] + 1] = (uint8_t)(fcs >> 8);
        int ones = 0;
        for (int i = 0; i < lens[f] + 2; i++) {
            for (int k = 0; k < 8; k++) {
                const int b = (tmp[i] >> k) & 1;
                put_bit(s, b);
                if (b) {
                    if (++ones == 5) {
                        put_bit(s, 0);
                        ones = 0;
                    }
                } else {
                    ones = 0;
                }
            }
        }
        put_flag(s);
    }
}

static int fec_cnt(int len)
{
    if (len < 3) return 0;
    if (len < 31) return 2;
    if (len < 68) return 4;
    return 6;
}

uint32_t vdl2_gen_header_word(int datalen)
{
    static const uint32_t rows[5] = {
        0b0000000011111111111110000u, 0b0011111100001111111101000u, 0b1100011100110000111100100u,
        0b1101101101010011001100010u, 0b0110100111100101010100001u
    };
    uint32_t w = rev_n((uint32_t)datalen, 17) << 5;
    uint32_t chk = 0;
    for (int i = 0; i < 5; i++) {
        uint32_t m = w & rows[i];
        int p = 0;
        while (m) {
            p ^= 1;
            m &= m - 1;
        }
        chk |= (uint32_t)p << (4 - i);
    }
    return w | chk;
}

int vdl2_gen_symbols(const uint8_t *const *frames, const int *lens, int nframes, uint8_t *syms, int cap)
{
    gf_init();
    uint8_t hb[16000];
    bitbuf_t hs = { hb, 0, (int)sizeof(hb) };
    hdlc_stream(frames, lens, nframes, &hs);
    const int datalen = hs.n;
    const int octets = (datalen + 7) / 8;
    uint8_t nat[1100];
    memset(nat, 0, sizeof(nat));
    for (int i = 0; i < datalen; i++) nat[i / 8] |= (uint8_t)(hb[i] << (i % 8));
    int rows = octets / 249;
    int last = octets % 249;
    if (last) rows++;
    else last = 249;
    uint8_t tab[6][255];
    memset(tab, 0, sizeof(tab));
    for (int r = 0; r < rows; r++) {
        const int take = (r == rows - 1) ? last : 249;
        memcpy(tab[r], nat + r * 249, (size_t)take);
        vdl2_gen_rs_encode(tab[r], tab[r] + 249);
    }
    uint8_t txd[1100], txf[40];
    int nd = 0, nfec = 0;
    for (int col = 0; col < 249; col++)
        for (int r = 0; r < rows; r++)
            if (r < rows - 1 || col < last) txd[nd++] = tab[r][col];
    for (int col = 0; col < 6; col++)
        for (int r = 0; r < rows; r++) {
            const int nf = (r == rows - 1) ? fec_cnt(last) : 6;
            if (col < nf) txf[nfec++] = tab[r][249 + col];
        }
    uint8_t *bits = (uint8_t *)malloc(9000 * 2);
    int nb = 0;
    const uint32_t hw = vdl2_gen_header_word(datalen);
    for (int i = 24; i >= 0; i--) bits[nb++] = (uint8_t)((hw >> i) & 1);
    for (int i = 0; i < nd; i++)
        for (int k = 0; k < 8; k++) bits[nb++] = (txd[i] >> k) & 1;
    for (int i = 0; i < nfec; i++)
        for (int k = 0; k < 8; k++) bits[nb++] = (txf[i] >> k) & 1;
    while (nb % 3) bits[nb++] = 0;
    uint32_t lfsr = 0x6959u;
    for (int i = 0; i < nb; i++) {
        const uint32_t sc = ((lfsr >> 0) ^ (lfsr >> 14)) & 1u;
        lfsr = (lfsr >> 1) | (sc << 14);
        bits[i] ^= (uint8_t)sc;
    }
    static const uint8_t ungray[8] = { 0, 1, 3, 2, 7, 6, 4, 5 };
    int ns = 0;
    for (int i = 0; i < nb; i += 3) {
        const int g = (bits[i] << 2) | (bits[i + 1] << 1) | bits[i + 2];
        if (ns < cap) syms[ns] = ungray[g];
        ns++;
    }
    free(bits);
    return ns;
}

int vdl2_gen_stream(const uint8_t *const *frames, const int *lens, int nframes, uint8_t *bits, int cap)
{
    bitbuf_t s = { bits, 0, cap };
    hdlc_stream(frames, lens, nframes, &s);
    return s.n;
}

static double rrc(double t, double a)
{
    if (fabs(t) < 1e-9) return 1.0 - a + 4.0 * a / PI;
    if (fabs(fabs(t) - 1.0 / (4.0 * a)) < 1e-7)
        return (a / sqrt(2.0)) * ((1.0 + 2.0 / PI) * sin(PI / (4.0 * a)) + (1.0 - 2.0 / PI) * cos(PI / (4.0 * a)));
    return (sin(PI * t * (1.0 - a)) + 4.0 * a * t * cos(PI * t * (1.0 + a))) /
           (PI * t * (1.0 - pow(4.0 * a * t, 2.0)));
}

static double rcos(double t, double a)
{
    const double x = 2.0 * a * t;
    const double sinc = fabs(t) < 1e-9 ? 1.0 : sin(PI * t) / (PI * t);
    if (fabs(fabs(x) - 1.0) < 1e-7) return PI / 4.0 * (fabs(t) < 1e-9 ? 1.0 : sinc);
    return sinc * cos(PI * a * t) / (1.0 - x * x);
}

static const double PRE_PH[16] = { 0, 3, -3, 1, 1, 2, 0, 4, -3, 4, -2, 3, 1, -2, -3, 0 };

size_t vdl2_gen_burst(const uint8_t *const *frames, const int *lens, int nframes,
                      const vdl2_gen_cfg_t *c, float **iq)
{
    uint8_t syms[4000];
    const int ns = vdl2_gen_symbols(frames, lens, nframes, syms, 4000);
    const int total = 16 + ns;
    double *ph = (double *)malloc(sizeof(double) * (size_t)total);
    for (int i = 0; i < 16; i++) ph[i] = PRE_PH[i] * PI / 4.0;
    double acc = 0;
    for (int i = 0; i < ns; i++) {
        acc += syms[i] * PI / 4.0;
        ph[16 + i] = acc;
    }
    const double fs = (double)c->rate * (1.0 + (double)c->ppm * 1e-6);
    const double nsec = (double)(c->lead_sym + total + c->tail_sym) / SYMRATE;
    const size_t n = (size_t)(nsec * fs) + 1;
    float *buf = (float *)calloc(n * 2, sizeof(float));
    const double t0 = (double)c->lead_sym / SYMRATE + (double)c->t0_sym / SYMRATE;
    const int span = 7;
    for (int pass = 0; pass < (c->multipath ? 2 : 1); pass++) {
        const double dly = pass ? (double)c->mp_delay_sym / SYMRATE : 0.0;
        const double amp = pass ? (double)c->mp_amp : 1.0;
        const double rot = pass ? (double)c->mp_phase : 0.0;
        for (size_t i = 0; i < n; i++) {
            const double t = (double)i / fs - dly;
            const double ts = (t - t0) * SYMRATE;
            const int k0 = (int)floor(ts);
            double re = 0, im = 0;
            for (int k = k0 - span; k <= k0 + span; k++) {
                if (k < 0 || k >= total) continue;
                const double g = c->rrc_pulse ? rrc(ts - k, 0.6) : rcos(ts - k, 0.6);
                re += g * cos(ph[k]);
                im += g * sin(ph[k]);
            }
            const double cr = cos(rot), ci = sin(rot);
            buf[2 * i] += (float)(amp * (re * cr - im * ci));
            buf[2 * i + 1] += (float)(amp * (re * ci + im * cr));
        }
    }
    if (c->cfo_hz != 0.0f || c->dc != 0.0f) {
        for (size_t i = 0; i < n; i++) {
            const double a = 2.0 * PI * (double)c->cfo_hz * (double)i / fs;
            const double cr = cos(a), ci = sin(a);
            const float re = buf[2 * i], im = buf[2 * i + 1];
            buf[2 * i] = (float)(re * cr - im * ci) + c->dc;
            buf[2 * i + 1] = (float)(re * ci + im * cr) + c->dc;
        }
    }
    if (c->gain != 1.0f)
        for (size_t i = 0; i < n * 2; i++) buf[i] *= c->gain;
    if (c->snr_db < 500.0f) vdl2_gen_noise(buf, n, c->rate, c->snr_db, c->gain, c->seed);
    free(ph);
    *iq = buf;
    return n;
}

void vdl2_gen_noise(float *iq, size_t pairs, float rate, float snr_db, float gain, uint32_t seed)
{
    vdl2_rng_t r;
    vdl2_rng_seed(&r, seed * 2654435761u + 12345u);
    const double lin = pow(10.0, (double)snr_db / 10.0);
    const double sigma = (double)gain * sqrt((double)rate / (SYMRATE * lin) / 2.0);
    for (size_t i = 0; i < pairs * 2; i++) iq[i] += (float)(sigma * vdl2_rng_gauss(&r));
}

void vdl2_gen_quant_u8(const float *iq, size_t pairs, float full, uint8_t *out)
{
    for (size_t i = 0; i < pairs * 2; i++) {
        float v = iq[i] / full * 127.5f + 127.5f;
        if (v < 0) v = 0;
        if (v > 255) v = 255;
        out[i] = (uint8_t)(v + 0.5f);
    }
}

void vdl2_gen_quant_s16(const float *iq, size_t pairs, float full, int16_t *out)
{
    for (size_t i = 0; i < pairs * 2; i++) {
        float v = iq[i] / full * 32767.0f;
        if (v < -32768) v = -32768;
        if (v > 32767) v = 32767;
        out[i] = (int16_t)lrintf(v);
    }
}
