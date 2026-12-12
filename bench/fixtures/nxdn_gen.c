/* NXDN test transmitter. The LICH, SACCH, FACCH1 and scrambler encoders are
   ported from OP25 (nxdn_tx_sb_impl.cc, nxdn.cc, nxdn_const.h),
   Copyright 2019-2020 Max H. Parke KA1RBI, GPL-3.0-or-later. */
#include "nxdn_gen.h"

#include <math.h>
#include <stdbool.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static const uint8_t FS[10] = {3, 0, 3, 1, 3, 3, 1, 1, 2, 1};

static const uint8_t SCRAMBLE_T[] = {
    2, 5, 6, 7, 10, 12, 14, 16, 17, 22, 23, 25, 26, 27, 28, 30, 33, 34, 36, 37, 38, 41, 45, 47,
    52, 54, 56, 57, 59, 62, 63, 64, 65, 66, 67, 69, 70, 73, 76, 79, 81, 82, 84, 85, 86, 87, 88,
    89, 92, 95, 96, 98, 100, 103, 104, 107, 108, 116, 117, 121, 122, 125, 127, 131, 132, 134,
    137, 139, 140, 141, 142, 143, 144, 145, 147, 151, 153, 154, 158, 159, 160, 162, 164, 165,
    168, 170, 171, 174, 175, 176, 177, 181};

static const uint8_t PERM_12_5[] = {
    0, 12, 24, 36, 48, 1, 13, 25, 37, 49, 2, 14, 26, 38, 50, 3, 15, 27, 39, 51,
    4, 16, 28, 40, 52, 5, 17, 29, 41, 53, 6, 18, 30, 42, 54, 7, 19, 31, 43, 55,
    8, 20, 32, 44, 56, 9, 21, 33, 45, 57, 10, 22, 34, 46, 58, 11, 23, 35, 47, 59};

static const uint8_t PERM_16_9[] = {
    0, 16, 32, 48, 64, 80, 96, 112, 128, 1, 17, 33, 49, 65, 81, 97, 113, 129,
    2, 18, 34, 50, 66, 82, 98, 114, 130, 3, 19, 35, 51, 67, 83, 99, 115, 131,
    4, 20, 36, 52, 68, 84, 100, 116, 132, 5, 21, 37, 53, 69, 85, 101, 117, 133,
    6, 22, 38, 54, 70, 86, 102, 118, 134, 7, 23, 39, 55, 71, 87, 103, 119, 135,
    8, 24, 40, 56, 72, 88, 104, 120, 136, 9, 25, 41, 57, 73, 89, 105, 121, 137,
    10, 26, 42, 58, 74, 90, 106, 122, 138, 11, 27, 43, 59, 75, 91, 107, 123, 139,
    12, 28, 44, 60, 76, 92, 108, 124, 140, 13, 29, 45, 61, 77, 93, 109, 125, 141,
    14, 30, 46, 62, 78, 94, 110, 126, 142, 15, 31, 47, 63, 79, 95, 111, 127, 143};

static const uint8_t TRELLIS_PC[] = {0, 1, 1, 0, 1, 0, 0, 1, 1, 0, 0, 1, 0, 1, 1, 0,
                                     1, 0, 0, 1, 0, 1, 1, 0, 0, 1, 1, 0, 1, 0, 0, 1};

static void store_i(int reg, uint8_t *val, int len)
{
    for (int i = 0; i < len; i++) val[i] = (uint8_t)((reg >> (len - 1 - i)) & 1);
}

static int load_i(const uint8_t *val, int len)
{
    int acc = 0;
    for (int i = 0; i < len; i++) acc = (acc << 1) + (val[i] & 1);
    return acc;
}

static void bits_to_dibits(uint8_t *dest, const uint8_t *src, int n_dibits)
{
    for (int i = 0; i < n_dibits; i++) dest[i] = (uint8_t)(src[i * 2] * 2 + src[i * 2 + 1]);
}

static int crc6(const uint8_t *bits, int len)
{
    uint8_t s[6] = {1, 1, 1, 1, 1, 1};
    for (int i = 0; i < len; i++) {
        int a = bits[i] ^ s[0];
        s[0] = (uint8_t)(a ^ s[1]);
        s[1] = s[2];
        s[2] = s[3];
        s[3] = (uint8_t)(a ^ s[4]);
        s[4] = (uint8_t)(a ^ s[5]);
        s[5] = (uint8_t)a;
    }
    return load_i(s, 6);
}

static int crc12(const uint8_t *bits, int len)
{
    uint8_t s[12];
    for (int i = 0; i < 12; i++) s[i] = 1;
    for (int i = 0; i < len; i++) {
        int a = bits[i] ^ s[0];
        s[0] = (uint8_t)(a ^ s[1]);
        for (int k = 1; k < 8; k++) s[k] = s[k + 1];
        s[8] = (uint8_t)(a ^ s[9]);
        s[9] = (uint8_t)(a ^ s[10]);
        s[10] = (uint8_t)(a ^ s[11]);
        s[11] = (uint8_t)a;
    }
    return load_i(s, 12);
}

static int crc15(const uint8_t *buf, int len)
{
    uint8_t s[15];
    for (int i = 0; i < 15; i++) s[i] = 1;
    for (int i = 0; i < len; i++) {
        uint8_t a = buf[i] ^ s[0];
        s[0] = a ^ s[1];
        s[1] = s[2];
        s[2] = s[3];
        s[3] = a ^ s[4];
        s[4] = a ^ s[5];
        s[5] = s[6];
        s[6] = s[7];
        s[7] = a ^ s[8];
        s[8] = a ^ s[9];
        s[9] = s[10];
        s[10] = s[11];
        s[11] = s[12];
        s[12] = a ^ s[13];
        s[13] = s[14];
        s[14] = a;
    }
    return load_i(s, 15);
}

static uint16_t crc16_cac(const uint8_t *buf, int len)
{
    uint32_t crc = 0xc3ee;
    const uint32_t poly = (1 << 12) + (1 << 5) + 1;
    for (int i = 0; i < len; i++) {
        crc = ((crc << 1) | buf[i]) & 0x1ffff;
        if (crc & 0x10000) crc = (crc & 0xffff) ^ poly;
    }
    crc = crc ^ 0xffff;
    return (uint16_t)(crc & 0xffff);
}

static void trellis_encode(const uint8_t *src_bits, uint8_t *dest_bits, int dest_len)
{
    int reg = 0;
    for (int i = 0; i < dest_len / 2; i++) {
        reg = ((reg << 1) | src_bits[i]) & 0x1f;
        dest_bits[i * 2] = TRELLIS_PC[reg & 0x19];
        dest_bits[i * 2 + 1] = TRELLIS_PC[reg & 0x17];
    }
}

int nxdn_gen_scramble_index(int i)
{
    return i >= 0 && i < (int)sizeof(SCRAMBLE_T) ? SCRAMBLE_T[i] : -1;
}

void nxdn_gen_scramble(uint8_t *dibits, int len)
{
    for (unsigned i = 0; i < sizeof(SCRAMBLE_T); i++) {
        if (SCRAMBLE_T[i] >= len) break;
        dibits[SCRAMBLE_T[i]] ^= 0x2;
    }
}

void nxdn_gen_bits(const uint8_t *bytes, int n_bits, uint8_t *bits)
{
    for (int i = 0; i < n_bits; i++) bits[i] = (uint8_t)((bytes[i >> 3] >> (7 - (i & 7))) & 1);
}

void nxdn_gen_lich(int lich, uint8_t lich_dibits[8])
{
    uint8_t b[8];
    store_i(lich & 0x7f, b, 7);
    b[7] = (uint8_t)((b[0] + b[1] + b[2] + b[3]) & 1);
    for (int i = 0; i < 8; i++) lich_dibits[i] = b[i] ? 3 : 1;
}

void nxdn_gen_sacch(const uint8_t src_bits[18], int structure, int ran, uint8_t dest_dibits[30])
{
    uint8_t buf1[60];
    uint8_t buf2[72];
    uint8_t str_field[8];
    int str = (structure & 3) << 6;
    str |= ran & 0x3f;
    store_i(str, str_field, 8);
    memcpy(buf1, str_field, 8);
    memcpy(buf1 + 8, src_bits, 18);
    int crc = crc6(buf1, 26);
    store_i(crc, buf1 + 26, 6);
    store_i(0, buf1 + 32, 4);
    trellis_encode(buf1, buf2, (int)sizeof(buf2));
    for (int i = 0, op = 0; i < (int)sizeof(buf2); i += 12) {
        buf1[op++] = buf2[i + 0];
        buf1[op++] = buf2[i + 1];
        buf1[op++] = buf2[i + 2];
        buf1[op++] = buf2[i + 3];
        buf1[op++] = buf2[i + 4];
        buf1[op++] = buf2[i + 6];
        buf1[op++] = buf2[i + 7];
        buf1[op++] = buf2[i + 8];
        buf1[op++] = buf2[i + 9];
        buf1[op++] = buf2[i + 10];
    }
    for (int i = 0; i < 60; i++) buf2[i] = buf1[PERM_12_5[i]];
    bits_to_dibits(dest_dibits, buf2, 30);
}

void nxdn_gen_facch1(const uint8_t src_bits[80], uint8_t dest_dibits[72])
{
    uint8_t buf1[144];
    uint8_t buf2[192];
    memcpy(buf1, src_bits, 80);
    int crc = crc12(buf1, 80);
    store_i(crc, buf1 + 80, 12);
    store_i(0, buf1 + 92, 4);
    trellis_encode(buf1, buf2, (int)sizeof(buf2));
    for (int i = 0, op = 0; i < (int)sizeof(buf2); i += 4) {
        buf1[op++] = buf2[i + 0];
        buf1[op++] = buf2[i + 2];
        buf1[op++] = buf2[i + 3];
    }
    for (int i = 0; i < 144; i++) buf2[i] = buf1[PERM_16_9[i]];
    bits_to_dibits(dest_dibits, buf2, 72);
}

static void encode_long(const uint8_t *pre, int n_pre, int cols, uint8_t *dest_dibits)
{
    uint8_t coded[406], punct[348], tx[348], src[203];
    memcpy(src, pre, (size_t)n_pre);
    memset(src + n_pre, 0, 4);
    const int steps = n_pre + 4;
    trellis_encode(src, coded, steps * 2);
    int op = 0;
    for (int i = 0; i < steps * 2; i++)
        if (i % 14 != 3 && i % 14 != 11) punct[op++] = coded[i];
    for (int i = 0; i < op; i++) tx[i] = punct[(i % cols) * 12 + i / cols];
    bits_to_dibits(dest_dibits, tx, op / 2);
}

void nxdn_gen_cac(const uint8_t bits152[152], uint8_t out[150])
{
    uint8_t b[171];
    memcpy(b, bits152, 152);
    memset(b + 152, 0, 3);
    for (int v = 0; v < 65536; v++) {
        store_i(v, b + 155, 16);
        if (crc16_cac(b, 171) == 0) break;
    }
    encode_long(b, 171, 25, out);
}

void nxdn_gen_udch(const uint8_t bits184[184], uint8_t out[174])
{
    uint8_t b[199];
    memcpy(b, bits184, 184);
    store_i(crc15(b, 184), b + 184, 15);
    encode_long(b, 199, 29, out);
}

void nxdn_gen_vcall(uint8_t m[10], int msg, int call_type, int src, int dst, int cipher, int key)
{
    memset(m, 0, 10);
    m[0] = (uint8_t)(msg & 0x3f);
    m[2] = (uint8_t)((call_type & 7) << 5);
    m[3] = (uint8_t)(src >> 8);
    m[4] = (uint8_t)src;
    m[5] = (uint8_t)(dst >> 8);
    m[6] = (uint8_t)dst;
    m[7] = (uint8_t)(((cipher & 3) << 6) | (key & 0x3f));
}

void nxdn_gen_site(uint8_t m[18], int cat, uint32_t sys, int site)
{
    static const int SYS_BITS[3] = {10, 17, 14};
    memset(m, 0, 18);
    m[0] = 0x18;
    const int site_bits = 22 - SYS_BITS[cat];
    const uint32_t id = ((uint32_t)cat << 22) | (sys << site_bits) | (uint32_t)site;
    m[1] = (uint8_t)(id >> 16);
    m[2] = (uint8_t)(id >> 8);
    m[3] = (uint8_t)id;
}

void nxdn_gen_frame(uint8_t out[192], int lich7, const uint8_t sacch[30], const uint8_t body[144])
{
    memcpy(out, FS, 10);
    nxdn_gen_lich(lich7, out + 10);
    memcpy(out + 18, sacch, 30);
    memcpy(out + 48, body, 144);
    nxdn_gen_scramble(out + 10, 182);
}

void nxdn_gen_frame_full(uint8_t out[192], int lich7, const uint8_t body[174])
{
    memcpy(out, FS, 10);
    nxdn_gen_lich(lich7, out + 10);
    memcpy(out + 18, body, 174);
    nxdn_gen_scramble(out + 10, 182);
}

int nxdn_gen_preamble(uint8_t *d, int at, int max, int dotting)
{
    static const uint8_t DOT[4] = {1, 1, 3, 3};
    static const uint8_t TAIL[12] = {1, 1, 1, 3, 1, 3, 1, 1, 3, 3, 3, 1};
    if (dotting <= 0) return at;
    if (at < 0 || at + dotting + 12 > max) return -1;
    for (int i = 0; i < dotting; i++) d[at++] = DOT[i & 3];
    for (int i = 0; i < 12; i++) d[at++] = TAIL[i];
    return at;
}

int nxdn_gen_call(uint8_t *d, int at, int max, const nxdn_gen_call_t *c, ls_rng_t *rng,
                  uint8_t (*vcw)[36], int *n_vcw, int vcw_max)
{
    const int frames = c->voice_frames + 2;
    at = nxdn_gen_preamble(d, at, max, c->preamble);
    if (at < 0 || at + frames * 192 > max) return -1;
    uint8_t m[10], bits[80], sacch[30], body[144], zero18[18];
    memset(zero18, 0, sizeof(zero18));
    const int dir = c->outbound ? 1 : 0;
    nxdn_gen_vcall(m, 0x01, c->call_type, c->src, c->dst, c->cipher, 0);
    nxdn_gen_bits(m, 80, bits);
    nxdn_gen_sacch(zero18, 0, c->ran, sacch);
    nxdn_gen_facch1(bits, body);
    memcpy(body + 72, body, 72);
    nxdn_gen_frame(d + at, 0x40 | dir, sacch, body);
    at += 192;
    for (int f = 0; f < c->voice_frames; f++) {
        const int seg = f & 3;
        nxdn_gen_sacch(bits + 18 * seg, 3 - seg, c->ran, sacch);
        for (int k = 0; k < 4; k++) {
            if (c->vcw_fill)
                c->vcw_fill(body + 36 * k, rng);
            else
                for (int i = 0; i < 36; i++) body[36 * k + i] = (uint8_t)(ls_rng_u32(rng) >> 30);
            if (vcw && n_vcw && *n_vcw < vcw_max) memcpy(vcw[(*n_vcw)++], body + 36 * k, 36);
        }
        nxdn_gen_frame(d + at, 0x56 | dir, sacch, body);
        at += 192;
    }
    nxdn_gen_vcall(m, 0x08, c->call_type, c->src, c->dst, c->cipher, 0);
    nxdn_gen_bits(m, 80, bits);
    nxdn_gen_sacch(zero18, 0, c->ran, sacch);
    nxdn_gen_facch1(bits, body);
    memcpy(body + 72, body, 72);
    nxdn_gen_frame(d + at, 0x40 | dir, sacch, body);
    return at + 192;
}

int nxdn_gen_control(uint8_t *d, int at, int max, int frames, int ran, int cat, uint32_t sys, int site)
{
    if (at < 0 || at + frames * 192 > max) return -1;
    uint8_t m[19], bits[152], body[174];
    for (int f = 0; f < frames; f++) {
        m[0] = (uint8_t)(ran & 0x3f);
        nxdn_gen_site(m + 1, cat, sys, site);
        nxdn_gen_bits(m, 152, bits);
        memset(body, 1, sizeof(body));
        nxdn_gen_cac(bits, body);
        nxdn_gen_frame_full(d + at, 0x01, body);
        at += 192;
    }
    return at;
}

int nxdn_gen_idle(uint8_t *d, int at, int max, int frames, int ran, ls_rng_t *rng)
{
    (void)rng;
    if (at < 0 || at + frames * 192 > max) return -1;
    uint8_t zero18[18], sacch[30], body[144];
    memset(zero18, 0, sizeof(zero18));
    memset(body, 1, sizeof(body));
    for (int f = 0; f < frames; f++) {
        nxdn_gen_sacch(zero18, 3 - (f & 3), ran, sacch);
        nxdn_gen_frame(d + at, 0x39, sacch, body);
        at += 192;
    }
    return at;
}

int nxdn_iq_dev(const uint8_t *dibits, int n, int baud, float *dev)
{
    const float outer = baud == 2400 ? 1050.0f : 2400.0f;
    for (int i = 0; i < n; i++) {
        const int db = dibits[i] & 3;
        dev[i] = db == 1 ? outer : db == 0 ? outer / 3.0f : db == 2 ? -outer / 3.0f : -outer;
    }
    return n;
}

#define IQ_RATE 240000
#define RRC_ALPHA 0.2
#define RRC_SPAN 8
#define RRC_RES 200
#define RRC_N (2 * RRC_SPAN * RRC_RES + 1)

static float s_rrc[RRC_N];
static bool s_rrc_ready;

static double rrc_at(double t)
{
    const double a = RRC_ALPHA;
    if (fabs(t) < 1e-9) return 1.0 - a + 4.0 * a / M_PI;
    if (fabs(fabs(t) - 1.0 / (4.0 * a)) < 1e-9)
        return a / sqrt(2.0) * ((1.0 + 2.0 / M_PI) * sin(M_PI / (4.0 * a)) +
                                (1.0 - 2.0 / M_PI) * cos(M_PI / (4.0 * a)));
    const double num = sin(M_PI * t * (1.0 - a)) + 4.0 * a * t * cos(M_PI * t * (1.0 + a));
    const double den = M_PI * t * (1.0 - (4.0 * a * t) * (4.0 * a * t));
    return num / den;
}

static void rrc_build(void)
{
    if (s_rrc_ready) return;
    double dc = 0.0;
    for (int k = -RRC_SPAN; k <= RRC_SPAN; k++) dc += rrc_at((double)k);
    for (int i = 0; i < RRC_N; i++)
        s_rrc[i] = (float)(rrc_at((double)(i - RRC_SPAN * RRC_RES) / RRC_RES) / dc);
    s_rrc_ready = true;
}

static float rrc_lookup(double t)
{
    const double x = (t + RRC_SPAN) * RRC_RES;
    if (x < 0.0 || x >= RRC_N - 1) return 0.0f;
    const int i = (int)x;
    const float f = (float)(x - i);
    return s_rrc[i] + (s_rrc[i + 1] - s_rrc[i]) * f;
}

static double gauss(ls_rng_t *rng)
{
    const double u1 = ((double)ls_rng_u32(rng) + 1.0) / 4294967297.0;
    const double u2 = (double)ls_rng_u32(rng) / 4294967296.0;
    return sqrt(-2.0 * log(u1)) * cos(2.0 * M_PI * u2);
}

int nxdn_iq_render(const float *dev, int n_sym, const nxdn_iq_channel_t *ch, ls_rng_t *rng,
                   float *iq, int max_pairs)
{
    const int baud = ch && ch->baud ? ch->baud : 4800;
    const double sps = (double)IQ_RATE / baud;
    const double start = ch ? (double)ch->start_sym : 0.0;
    const double tsym = sps * (1.0 + (ch ? ch->clock_ppm : 0.0f) * 1e-6);
    const int pairs = (int)((n_sym + start) * tsym) + 1;
    if (!dev || !iq || n_sym <= 0 || pairs > max_pairs) return 0;
    rrc_build();
    const double off = ch ? (double)ch->freq_off_hz : 0.0;
    const double sign = ch && ch->invert ? -1.0 : 1.0;
    const double A = 0.7;
    const double bw = baud == 2400 ? 6250.0 : 12500.0;
    double sd = 0.0;
    if (ch && ch->cn_db < 90.0f)
        sd = sqrt(A * A / pow(10.0, ch->cn_db / 10.0) / (2.0 * bw / IQ_RATE));
    double phase = 0.0;
    for (int n = 0; n < pairs; n++) {
        const double u = n / tsym - start;
        const int s = (int)floor(u);
        double f = 0.0;
        for (int k = s - RRC_SPAN; k <= s + RRC_SPAN + 1; k++)
            if (k >= 0 && k < n_sym && dev[k] < 1e8f) f += dev[k] * rrc_lookup(u - k - 0.5);
        const bool keyed = s >= 0 && s < n_sym && dev[s] < 1e8f;
        phase += 2.0 * M_PI * (sign * f + off) / IQ_RATE;
        if (phase > M_PI) phase -= 2.0 * M_PI;
        if (phase < -M_PI) phase += 2.0 * M_PI;
        double i = keyed ? cos(phase) * A : 0.0;
        double q = keyed ? sin(phase) * A : 0.0;
        if (sd > 0.0 && rng) {
            i += gauss(rng) * sd;
            q += gauss(rng) * sd;
        }
        iq[2 * n] = (float)i;
        iq[2 * n + 1] = (float)q;
    }
    return pairs;
}
