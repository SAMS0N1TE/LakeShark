/* See lssim_exp_air.h. */
#include "lssim_exp_air.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_timer.h"
#include "ls_experiments.h"
#include "experiments/atemos_decode.h"
#include "experiments/dfm_decode.h"
#include "experiments/lr433_dec.h"
#include "uat_decode.h"
#include "experiments/p25_sitefind.h"
#include "experiments/rs41_decode.h"
#include "../fixtures/pocsag_gen.h"
#include "../tests/exp_lr433_vectors.h"
static int uat_air(uint8_t *raw);

extern void ls_shim_time_advance(int64_t us);

#define DEG (M_PI / 180)

static ls_fsk_cfg_t s_fsk;
static ls_ook_cfg_t s_ook;
static bool s_fsk_open, s_ook_open;
static int64_t s_next;                    /* when the next packet is due */
static unsigned s_k;                      /* packets since the session opened */
static uint32_t s_lo, s_hi;

static double now_s(void) { return esp_timer_get_time() / 1e6; }
bool air_on(void) { return getenv("LSSIM_AIR") != NULL; }

static float rnd(uint32_t a, uint32_t b)   /* 0..1, the same for the same pair */
{
    uint32_t h = a * 2654435761u ^ (b + 0x9e3779b9u) * 2246822519u;
    h ^= h >> 15; h *= 3266489917u; h ^= h >> 13;
    return (h & 0xffffff) / 16777216.0f;
}

/* ------------------------------------------------------------- carriers -- */

typedef struct { double mhz, khz; float dbm; int on_s, of_s; } carrier_t;
static const carrier_t CARRIER[] = {
    {403.410, 14, -71, 0, 0},     /* the balloon */
    {401.100, 14, -96, 0, 0},
    {404.620, 10, -101, 0, 0},
    {162.550, 16, -58, 0, 0},     /* NOAA weather */
    {162.400, 16, -88, 0, 0},
    {155.475, 12, -83, 4, 13},
    {154.265, 12, -90, 3, 19},
    {169.4375, 4, -93, 1, 5},
    {146.940, 12, -79, 5, 17},
    {453.6125, 10, -81, 6, 21},
    {460.350, 10, -74, 0, 0},     /* a control channel that never stops */
    {462.5625, 10, -70, 3, 9},
    {433.920, 120, -78, 1, 7},
    {851.0125, 10, -66, 0, 0},
    {855.4375, 10, -72, 0, 0},
    {857.2625, 10, -86, 4, 11},
    {902.500, 500, -92, 1, 3},
    {906.875, 250, -88, 1, 4},
    {910.525, 62, -84, 1, 5},
    {915.000, 150, -80, 1, 6},
    {919.900, 100, -89, 1, 3},
    {927.0125, 12, -95, 0, 0},
    {929.6125, 14, -63, 5, 7},      /* pagers: see PAGER */
    {929.6625, 14, -71, 3, 5},
    {929.9375, 14, -88, 2, 5},
    {931.0625, 14, -82, 3, 7},
    {931.4375, 14, -69, 4, 5},
    {931.9375, 14, -76, 3, 5},
    {454.325, 14, -77, 4, 9},
    {454.025, 14, -91, 3, 11},
    {931.2125, 14, -94, 1, 9},
    {315.000, 90, -85, 1, 8},
    {121.500, 8, -108, 0, 0},
    {453.0375, 10, -97, 0, 0},
    {1090.000, 2000, -76, 0, 0},
    {978.000, 1300, -86, 1, 2},
};
#define CARRIERS ((int)(sizeof(CARRIER) / sizeof(CARRIER[0])))

static float level_at(double mhz, double t)
{
    const uint32_t bin = (uint32_t)(mhz * 200);
    float mw = powf(10, (-112 + 3 * rnd(bin, (uint32_t)(t * 7)) + 2 * sinf((float)mhz / 9)) / 10);
    for (int i = 0; i < CARRIERS; i++) {
        const carrier_t *c = &CARRIER[i];
        if (c->of_s && fmod(t + i * 1.7, c->of_s) > c->on_s) continue;
        const double off = fabs(mhz - c->mhz) * 1000 / (c->khz / 2);
        const float skirt = off < 1 ? 0 : (float)((off - 1) * 22);
        if (skirt < 60) mw += powf(10, (c->dbm - skirt - 2 * rnd(bin, (uint32_t)(t * 3) + 77)) / 10);
    }
    return 10 * log10f(mw);
}

float air_level(void) { return level_at((s_ook_open ? s_ook.freq_hz : s_fsk.freq_hz) / 1e6, now_s()); }
void air_scan_begin(uint32_t lo, uint32_t hi) { s_lo = lo; s_hi = hi; }
int air_scan(float *dbm, int n)
{
    for (int i = 0; i < n; i++) dbm[i] = level_at((s_lo + (double)(s_hi - s_lo) * i / (n > 1 ? n - 1 : 1)) / 1e6, now_s());
    return n;
}

/* ------------------------------------------------------------ balloons -- */

typedef struct { double lat, lon, alt, vn, ve, vv; } fly_t;

/* Up at a thousand feet a minute through a wind that builds to the jet and
   turns, a burst, and down under a parachute that slows as the air thickens. */
static void fly(double t, double lat0, double lon0, double burst_m, fly_t *f)
{
    double alt = 120, lat = lat0, lon = lon0, vn = 0, ve = 0, vv = 0;
    bool down = false;
    for (double s = 0; s < t; s += 5) {
        const double jet = exp(-pow((alt - 11000) / 5000, 2)), w = 4 + 38 * jet + alt / 2500;
        const double dir = (62 + alt / 420) * DEG;       /* where it blows to */
        vn = w * cos(dir); ve = w * sin(dir);
        if (!down && alt >= burst_m) down = true;
        vv = down ? -6.2 * exp(alt / 15280) : 5.1 + 0.6 * sin(s / 90);
        if (down && alt <= 130) { vn = ve = vv = 0; break; }
        alt += vv * 5;
        lat += vn * 5 / 111194.9;
        lon += ve * 5 / (111194.9 * cos(lat * DEG));
    }
    *f = (fly_t){lat, lon, alt, vn, ve, vv};
}

static void nibbles(uint64_t v, int count, uint8_t *out)
{
    for (int i = 0; i < count; i++) out[i] = (uint8_t)((v >> (4 * (count - 1 - i))) & 0xF);
}
static void interleave(const uint8_t *nib, int L, uint8_t *bits)
{
    for (int i = 0; i < L; i++) {
        const uint8_t cw = dfm_hamming_encode(nib[i]);
        for (int j = 0; j < 8; j++) bits[L * j + i] = (cw >> (7 - j)) & 1;
    }
}
static void dat(uint8_t out[13], uint32_t a, uint16_t b, int id)
{
    nibbles(((uint64_t)a << 20) | ((uint64_t)b << 4) | (uint64_t)id, 13, out);
}
static void dfm_packet(uint8_t out[13], int id, const fly_t *f, double t)
{
    const double spd = hypot(f->vn, f->ve), hdg = fmod(atan2(f->ve, f->vn) / DEG + 360, 360);
    const unsigned s = (unsigned)t;
    switch (id) {
    case 0: dat(out, ((s % 60 * 1000u) << 16) | (3u << 8), (uint16_t)(spd * 100), 0); break;
    case 1: dat(out, (uint32_t)(int32_t)(f->lat * 1e7), (uint16_t)(hdg * 100), 1); break;
    case 2: dat(out, (uint32_t)(int32_t)(f->lon * 1e7), (uint16_t)(int16_t)(f->vv * 100), 2); break;
    case 3: dat(out, (uint32_t)(f->alt * 100), 0, 3); break;
    case 8: dat(out, (2026u << 20) | (12u << 16) | (23u << 11) | ((11 + s / 3600) << 6) | (s / 60 % 60), (uint16_t)(11u << 8), 8); break;
    default: dat(out, 0, 0, id); break;
    }
}
static uint32_t dfm_conf(int k)
{
    const uint32_t serial = 26002503u;
    static const uint32_t W[9] = {124800u, 100000u, 100000u, 20000u, 332000u, 3120u << 4, 29315u << 4, 1234u << 4, 100000u};
    k %= 11;
    if (k < 9) return ((uint32_t)k << 24) | W[k];
    return (0xBu << 24) | (0xCu << 20) | (k == 9 ? (serial >> 16) << 4 : ((serial & 0xFFFF) << 4) | 1);
}
static int dfm_air(uint8_t *chips, bool inverted)
{
    uint8_t conf[7], a[13], b[13], bit[264];
    const double t = now_s() - 100;
    fly_t f;
    fly(t, 40.6607, -74.0594, 30500, &f);
    nibbles(dfm_conf((int)s_k), 7, conf);
    dfm_packet(a, (int)(2 * s_k % 9), &f, t);
    dfm_packet(b, (int)((2 * s_k + 1) % 9), &f, t);
    interleave(conf, 7, bit);
    interleave(a, 13, bit + 56);
    interleave(b, 13, bit + 160);
    memset(chips, 0, DFM_CHIP_BYTES);
    for (int k = 0; k < 264; k++)
        for (int h = 0; h < 2; h++)
            if ((h ? bit[k] : !bit[k]) ^ inverted) chips[(2 * k + h) >> 3] |= (uint8_t)(0x80 >> ((2 * k + h) & 7));
    return DFM_CHIP_BYTES;
}

/* An RS41 frame, coded the way the sonde does: blocks with their own CRC,
   two interleaved Reed-Solomon words, the mask. */
static uint8_t s_rf[320];
static uint8_t gm(uint8_t a, uint8_t b)
{
    unsigned x = a, v = 0;
    while (b) { if (b & 1) v ^= x; b >>= 1; x <<= 1; if (x & 256) x ^= 0x11d; }
    return (uint8_t)v;
}
static size_t rs_block(size_t at, uint8_t type, size_t len)
{
    s_rf[at] = type; s_rf[at + 1] = (uint8_t)len;
    const uint16_t crc = rs41_crc(s_rf + at + 2, len);
    s_rf[at + 2 + len] = (uint8_t)crc; s_rf[at + 3 + len] = (uint8_t)(crc >> 8);
    return at + len + 4;
}
static void put32(size_t at, double v) { const int32_t k = (int32_t)lround(v); for (int i = 0; i < 4; i++) s_rf[at + i] = (uint8_t)((uint32_t)k >> (8 * i)); }
static void put16(size_t at, double v) { const int k = (int)lround(v); s_rf[at] = (uint8_t)k; s_rf[at + 1] = (uint8_t)(k >> 8); }
static void rs41_code(const char *serial, unsigned frame, double volts, int sats, const fly_t *f)
{
    memset(s_rf, 0, sizeof(s_rf));
    memcpy(s_rf, rs41_header, 8);
    s_rf[56] = 15;
    s_rf[59] = (uint8_t)frame; s_rf[60] = (uint8_t)(frame >> 8);
    memcpy(s_rf + 61, serial, 8);
    s_rf[69] = (uint8_t)lround(volts * 10);
    size_t at = rs_block(57, 0x79, 40);
    for (int i = 0; i < 36; i++) s_rf[at + 2 + i] = (uint8_t)(i + 1);
    at = rs_block(at, 0x7a, 42);
    at = rs_block(at, 0x7c, 30); at = rs_block(at, 0x7d, 89);
    const double la = f->lat * DEG, lo = f->lon * DEG, e2 = 0.0066943799901413165, n = 6378137.0 / sqrt(1 - e2 * sin(la) * sin(la));
    put32(at + 2, (n + f->alt) * cos(la) * cos(lo) * 100);
    put32(at + 6, (n + f->alt) * cos(la) * sin(lo) * 100);
    put32(at + 10, (n * (1 - e2) + f->alt) * sin(la) * 100);
    put16(at + 14, (-f->vn * sin(la) * cos(lo) - f->ve * sin(lo) + f->vv * cos(la) * cos(lo)) * 100);
    put16(at + 16, (-f->vn * sin(la) * sin(lo) + f->ve * cos(lo) + f->vv * cos(la) * sin(lo)) * 100);
    put16(at + 18, (f->vn * cos(la) + f->vv * sin(la)) * 100);
    s_rf[at + 20] = (uint8_t)sats;
    at = rs_block(at, 0x7b, 21);
    rs_block(at, 0x76, sizeof(s_rf) - at - 4);
    uint8_t gen[25] = {1}, root = 1;
    for (int k = 0; k < 24; k++) {
        for (int j = k + 1; j >= 0; j--) gen[j] = (uint8_t)((j ? gen[j - 1] : 0) ^ gm(gen[j], root));
        root = gm(root, 2);
    }
    for (int lane = 0; lane < 2; lane++) {
        uint8_t cw[255] = {0};
        for (size_t i = 0; i < (sizeof(s_rf) - 56) / 2; i++) cw[24 + i] = s_rf[56 + 2 * i + lane];
        for (int i = 254; i >= 24; i--) {
            const uint8_t lead = cw[i];
            for (int j = 0; j <= 24; j++) cw[i - 24 + j] ^= gm(lead, gen[j]);
        }
        memcpy(s_rf + 8 + 24 * lane, cw, 24);
    }
    rs41_whiten(s_rf, sizeof(s_rf));
}

/* Three flights: one long up and on its way down, one half way, one just let
   go. A second's worth of each, a few of them lost or with a hit to mend. */
static int rs41_air(uint8_t *buf, size_t size)
{
    static const struct { const char *id; double lat, lon, burst, t0; } SONDE[] = {
        {"V2410713", 40.5670, -74.5594, 25000, 100}, {"V2410688", 41.0875, -74.0594, 29000, 4100}, {"W0912044", 40.4213, -73.4094, 33000, 5650},
    };
    static size_t left;
    static unsigned k;
    const int64_t now = esp_timer_get_time();
    if (!left) {
        if (now < s_next) return 0;
        s_next = now + 340000;
        const int i = (int)(k++ % 3);
        const double age = now / 1e6 - SONDE[i].t0;
        if (age < 0 || rnd(k, 3) < 0.1f) return 0;
        fly_t f;
        fly(age, SONDE[i].lat, SONDE[i].lon, SONDE[i].burst, &f);
        rs41_code(SONDE[i].id, (unsigned)age, 3.0 - age / 30000, 8 + i, &f);
        if (rnd(k, 4) < 0.3f) s_rf[90 + k % 200] ^= 0x41;
        left = sizeof(s_rf);
    }
    size_t n = left < size ? left : size;
    for (size_t i = 0; i < n; i++) {
        uint8_t v = 0, b = s_rf[sizeof(s_rf) - left + i];
        for (int j = 0; j < 8; j++) { v = (uint8_t)((v << 1) | (b & 1)); b >>= 1; }
        buf[i] = s_fsk.sync_word == 0x4469481fu ? v : (uint8_t)~v;
    }
    left -= n;
    return (int)n;
}

/* -------------------------------------------------------------- collars -- */

static void collar_code(uint8_t *b, uint8_t addr, uint8_t beh, uint8_t bat, double lat, double lon)
{
    const double q = 360.0 / 16777216.0;
    const uint32_t la = (uint32_t)lround(fmod(lat / q + 131072.0 * 64, 131072.0)) & 0x1ffff;
    const uint32_t lo = (uint32_t)lround(fmod(lon / q + 524288.0 * 64, 524288.0)) & 0x7ffff;
    b[0] = addr;
    b[1] = (uint8_t)(la >> 9); b[2] = (uint8_t)(la >> 1); b[3] = (uint8_t)((la & 1) << 7 | lo >> 12);
    b[4] = (uint8_t)(lo >> 4); b[5] = (uint8_t)((lo & 15) << 4 | 1 << 2 | beh);
    b[6] = (uint8_t)((bat * 6 + 2) << 3); b[7] = 0;
    const uint16_t c = atemos_checksum(b);
    b[7] = (uint8_t)(b[7] | c >> 8); b[8] = (uint8_t)c;
}
static int collar_air(uint8_t *b)
{
    /* Two dogs working a field a mile off, one lying down by the truck. */
    static const struct { uint8_t addr, beh, bat; double lat, lon, r; } DOG[] = {
        {0x42, 1, 4, 40.9136, -73.7714, 260}, {0x17, 2, 2, 40.9086, -73.7795, 120}, {0x2C, 0, 3, 40.9045, -73.7651, 6},
    };
    const int i = (int)(s_k % 3);
    const double t = now_s(), a = t / (40 + 9 * i) + i;
    const double lat = DOG[i].lat + DOG[i].r * (sin(a) + 0.3 * sin(2.7 * a)) / 111194.9;
    const double lon = DOG[i].lon + DOG[i].r * (cos(a) + 0.4 * cos(1.9 * a)) / (111194.9 * cos(lat * DEG));
    collar_code(b, DOG[i].addr, DOG[i].beh, DOG[i].bat, lat, lon);
    return ATEMOS_BODY;
}

/* -------------------------------------------------------------- paging -- */

static const struct { uint32_t hz; int baud; bool inv; uint16_t flex; } PAGER[] = {
    {929612500, 1200, false, 0}, {454325000, 512, false, 0}, {931062500, 1200, true, 0}, {454025000, 2400, false, 0},
    {929662500, 1600, false, 0xB068}, {931437500, 1600, false, 0x870C}, {931937500, 1600, false, 0xDEA0}, {929937500, 1600, false, 0x7B18},
};
static int pager_at(uint32_t hz)
{
    for (int i = 0; i < 8; i++) if (PAGER[i].hz == hz) return i;
    return -1;
}
/* One page after another, whole transmissions from the sync word on. */
static int page_air(uint8_t *buf, size_t size, bool *restarted)
{
    static uint8_t bits[BITS_GEN_MAX], tx[BITS_GEN_MAX / 8];
    static size_t n, at;
    static unsigned k;
    const int64_t now = esp_timer_get_time();
    const int p = pager_at(s_fsk.freq_hz);
    if (p < 0 || PAGER[p].flex || s_fsk.bitrate != (uint32_t)PAGER[p].baud || s_fsk.sync_word != (PAGER[p].inv ? ~0x7CD215D8u : 0x7CD215D8u)) { at = n = 0; return 0; }
    if (at >= n) {
        if (now < s_next) return 0;
        static const char *const TEXT[] = {"TEST PAGE 1 OF 3", "TEST PAGE 2 OF 3, SENT BY THE BENCH", "TEST PAGE 3 OF 3"};
        k++;
        n = pocsag_build_bits(1204008 + 8 * (uint32_t)(rnd(k, 8) * 37) + (uint32_t)p * 4096, 3, TEXT[k % 3], 0, bits, BITS_GEN_MAX) / 8;
        for (size_t i = 0; i < n; i++) {
            tx[i] = 0;
            for (int j = 0; j < 8; j++) tx[i] = (uint8_t)(tx[i] << 1 | bits[8 * i + j]);
            if (PAGER[p].inv) tx[i] = (uint8_t)~tx[i];
        }
        if (rnd(k, 9) < 0.25f) tx[12 + k % 40] ^= 0x10;
        at = 0;
        s_next = now + (int64_t)n * 8 * 1000000 / PAGER[p].baud + 150000;
        *restarted = true;
    }
    size_t m = n - at < size ? n - at : size;
    memcpy(buf, tx + at, m);
    at += m;
    return (int)m;
}

/* ------------------------------------------------------------- sensors -- */

/* The recordings the LR433 test decodes, one now and then in the session that
   would have caught it. */
static int sensor_air(lr433_in_t kind, uint32_t rate, uint32_t hz, uint8_t *buf, int size)
{
    static unsigned k;
    int fit[32], n = 0;
    for (int i = 0; i < (int)(sizeof(VECS) / sizeof(VECS[0])); i++) {
        const bool t315 = strstr(VECS[i].source, "Schrader") || strstr(VECS[i].source, "gm_") || strstr(VECS[i].source, "Elantra") || strstr(VECS[i].source, "/03/a");
        if (VECS[i].kind == kind && VECS[i].rate == rate && (hz < 400000000 ? t315 : !t315 || kind == LR433_IN_OOK)) fit[n++] = i;
    }
    if (!n) return 0;
    const lr433_vec_t *v = &VECS[fit[k++ % (unsigned)n]];
    if (v->bits / 8 > size) return 0;
    memset(buf, 0, (size_t)v->bits / 8);
    memcpy(buf, v->data, (size_t)v->len);
    return v->bits / 8;
}

/* A thermometer out of the family of the WH31 recording, sent at the
   session's four decisions a bit: out of doors and following the sun. */
static int thermo_air(uint8_t *buf)
{
    static unsigned k;
    const double day = now_s() / 86400 * 2 * M_PI;
    static const struct { uint8_t id, ch; float mean, swing, hum; } T[] = {{0x92, 3, 4, 6, 71}, {0x37, 1, 21, 1.2f, 44}, {0xC5, 2, -17.5f, 1.5f, 38}};
    const int i = (int)(k++ % 3);
    const double c = T[i].mean + T[i].swing * sin(day * 9 + i) + 0.4 * rnd(k, 61);
    uint8_t f[32] = {0xaa, 0xaa, 0x2d, 0xd4};
    uint8_t *b = f + 4;
    const int raw = (int)lround(c * 10) + 400;
    b[0] = 0x30; b[1] = T[i].id; b[2] = (uint8_t)((T[i].ch - 1) << 4 | raw >> 8); b[3] = (uint8_t)raw; b[4] = (uint8_t)(T[i].hum - (c - T[i].mean) * 2);
    uint8_t crc = 0;
    for (int j = 0; j < 5; j++) { crc ^= b[j]; for (int m = 0; m < 8; m++) crc = (uint8_t)(crc & 0x80 ? crc << 1 ^ 0x31 : crc << 1); }
    b[5] = crc;
    for (int j = 0; j < 6; j++) b[6] = (uint8_t)(b[6] + b[j]);
    for (int j = 0; j < 224; j++) {
        const uint8_t four = f[j >> 3] >> (7 - (j & 7)) & 1 ? 0xf : 0;
        if (j & 1) buf[j >> 1] = (uint8_t)(buf[j >> 1] | four); else buf[j >> 1] = (uint8_t)(four << 4);
    }
    return 112;
}

/* ----------------------------------------------------------- P25 sites -- */

/* One control channel, one voice channel in a call, one too weak to mend. */
static int p25_air(uint8_t *buf, float *dbm)
{
    static const struct { double mhz; uint16_t nac; float dbm; int bad; bool voice; } S[] = {
        {851.0125, 0x293, -66, 5, false}, {855.4375, 0x293, -72, 9, true}, {857.2625, 0x4A1, -97, 40, false}, {852.6875, 0x3F0, -88, 15, false},
    };
    static const uint8_t CONTROL[16] = {7, 7, 7, 7, 7, 7, 7, 12, 7, 7, 7, 7, 7, 7, 3, 7}, VOICE[16] = {5, 10, 5, 10, 5, 10, 5, 10, 5, 10, 15, 3, 0, 5, 10, 5};
    if (s_fsk.sync_word >> 8 != P25SF_SYNC_NORMAL) return 0;
    for (int i = 0; i < 4; i++) {
        if (fabs(s_fsk.freq_hz / 1e6 - S[i].mhz) > 0.002) continue;
        uint32_t signs = p25sf_nid_signs(p25sf_nid_encode(S[i].nac, (S[i].voice ? VOICE : CONTROL)[s_k & 15]));
        const int hit = (int)(rnd(s_k, 21) * 100);
        for (int e = 0; e < (hit < S[i].bad / 2 ? 4 : hit < S[i].bad ? 1 : hit < 2 * S[i].bad ? 2 : 0); e++) signs ^= 1u << (int)(rnd(s_k, 30 + (uint32_t)e) * 32);
        uint64_t v = 0;                       /* the status symbol's bit goes in after the eleventh */
        for (int t = 0; t < 32; t++) { if (t == P25SF_STATUS_INDEX) v = v << 1 | (s_k & 1); v = v << 1 | (signs >> (31 - t) & 1); }
        v <<= 7;
        for (int j = 0; j < P25SF_PAYLOAD_BYTES; j++) buf[j] = (uint8_t)(v >> (8 * (4 - j)));
        *dbm = S[i].dbm - 3 * rnd(s_k, 22);
        return P25SF_PAYLOAD_BYTES;
    }
    return 0;
}

/* ------------------------------------------------------- the FSK session -- */

void air_fsk_begin(const ls_fsk_cfg_t *cfg)
{
    s_fsk = *cfg; s_fsk_open = true; s_ook_open = false;
    s_next = esp_timer_get_time() + 60000;
}
void air_fsk_retune(uint32_t hz) { s_fsk.freq_hz = hz; }
void air_end(void) { s_fsk_open = s_ook_open = false; }

int air_fsk_poll(uint8_t *buf, size_t size, float *rssi)
{
    const int64_t now = esp_timer_get_time();
    if (!s_fsk_open || now < s_next) return 0;
    int n = 0, every_ms = 1000;
    float dbm = -84 + 5 * rnd(s_k, 5);
    if (s_fsk.sync_word == DFM_SYNC && s_fsk.payload_bytes == DFM_CHIP_BYTES && size >= DFM_CHIP_BYTES) {
        every_ms = 224;
        if (labs((long)s_fsk.freq_hz - 403410000L) < 8000) { n = dfm_air(buf, false); dbm = -71 - 3 * rnd(s_k, 1); }
    } else if (s_fsk.sync_word == ATEMOS_SYNC && s_fsk.freq_hz == atemos_channels[0] && size >= ATEMOS_BODY) {
        every_ms = 1700;
        n = collar_air(buf);
        dbm = -93 + 6 * rnd(s_k, 9);
    } else if (s_fsk.sync_word == 0xA6C6AAAAu) {
        every_ms = 1875;                          /* a FLEX frame */
        const int p = pager_at(s_fsk.freq_hz);
        if (p >= 0 && PAGER[p].flex) { buf[0] = (uint8_t)(~PAGER[p].flex >> 8); buf[1] = (uint8_t)~PAGER[p].flex; n = s_fsk.payload_bytes; }
    }
    else if (s_fsk.sync_word == 0x0F0F0000u) {
        every_ms = 1500 + (int)(3500 * rnd(s_k, 40));
        n = s_fsk.freq_hz > 900000000 ? thermo_air(buf) : sensor_air(LR433_IN_FSK, s_fsk.bitrate, s_fsk.freq_hz, buf, (int)size);
        dbm = -70 - 40 * rnd(s_k, 41);
    } else if (s_fsk.bitrate == 40000 && s_fsk.freq_hz < 330000000) {
        every_ms = 5000;
        n = sensor_air(LR433_IN_FSK, 40000, s_fsk.freq_hz, buf, (int)size);
        dbm = -92;
    } else if (s_fsk.freq_hz == 978000000) {
        every_ms = 180 + (int)(160 * rnd(s_k, 44));
        n = s_fsk.sync_word == 0xACDDA4E2u && size >= 48 ? uat_air(buf) : 0;
        if (s_fsk.sync_word != 0xACDDA4E2u) { every_ms = 1000; memset(buf, 0x5a, 48); n = 48; }
        dbm = -78 - 6 * (float)(s_k % 4) - 3 * rnd(s_k, 45);
    } else if (s_fsk.bitrate == 4800 && s_fsk.payload_bytes == P25SF_PAYLOAD_BYTES) {
        every_ms = 80;
        n = p25_air(buf, &dbm);
    }
    s_next = now + every_ms * 1000;
    if (!n) return 0;
    s_k++;
    if (rssi) *rssi = dbm;
    return n;
}

int air_stream(uint8_t *buf, size_t size, bool *restarted)
{
    if (restarted) *restarted = false;
    if (s_fsk_open && s_fsk.stream_sync_prefix) return page_air(buf, size, restarted);
    return s_fsk_open && s_fsk.bitrate == 4800 && labs((long)s_fsk.freq_hz - 403000000L) < 6000 ? rs41_air(buf, size) : 0;
}

/* ------------------------------------------------------ the chip's modems -- */

static int s_engine = -1;
static unsigned s_preset, s_channel;
static int64_t s_engine_next;

void air_engine_begin(int engine, unsigned preset, unsigned channel)
{
    s_engine = engine; s_preset = preset; s_channel = channel;
    s_engine_next = esp_timer_get_time() + 400000;
}
static void le32(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i)); }

int air_engine_poll(uint8_t *b, size_t size, lr20xx_engine_packet_t *o)
{
    static unsigned k;
    const int64_t now = esp_timer_get_time();
    if (now < s_engine_next || size < 200) return 0;
    k++;
    memset(o, 0, sizeof(*o));
    int n = 0;
    if (s_engine == LR20XX_ENGINE_LORAMON) {
        s_engine_next = now + 1500000 + (int64_t)(14e6 * rnd(k, 70));
        static const struct { uint32_t key; const char *name; float dbm; uint8_t sf; } W[] = {
            {0x7A31C2E4, "North Hill RPT", -79, 0}, {0x19D0B355, "River Room", -108, 1}, {0x3C40FF12, "Truck 7", -91, 0}, {0xE09A6B01, "Barn", -117, 1},
        };
        const int i = (int)(rnd(k, 71) * 4);
        o->detector = (uint8_t)(1 << (rnd(k, 72) < 0.85f ? W[i].sf : 2)); o->cr = 1;
        o->rssi_dbm = W[i].dbm - 5 * rnd(k, 73); o->snr_db = (o->rssi_dbm + 121) / 3; o->fei_hz = (int32_t)(900 * rnd((uint32_t)i, 74) - 450);
        for (int j = 0; j < 200; j++) b[j] = (uint8_t)(255 * rnd(k, 100 + (uint32_t)j));
        if (s_preset) {
            le32(b, 0xffffffffu); le32(b + 4, W[i].key); le32(b + 8, k * 7919u + 1); b[12] = 0x63; b[13] = 8;
            n = 24 + (int)(60 * rnd(k, 75));
        } else if (rnd(k, 76) < 0.35f) {
            b[0] = 4 << 2 | 1; b[1] = 2;
            le32(b + 4, W[i].key); b[4 + 100] = 0x81;
            n = 105 + snprintf((char *)b + 105, 20, "%s", W[i].name);
        } else {
            static const uint8_t T[] = {2, 5, 3, 2, 5, 1};
            b[0] = (uint8_t)(T[k % 6] << 2 | 1); b[1] = 1; b[3] = (uint8_t)W[(i + 1) & 3].key; b[4] = (uint8_t)W[i].key;
            n = 14 + (int)(70 * rnd(k, 77));
        }
    } else if (s_engine == LR20XX_ENGINE_ZWAVE) {
        s_engine_next = now + 700000 + (int64_t)(9e6 * rnd(k, 80));
        static const struct { uint32_t home; uint8_t node, rate; float dbm; } Z[] = {
            {0xD6A1504F, 1, 3, -62}, {0xD6A1504F, 5, 3, -71}, {0xD6A1504F, 12, 2, -83}, {0xD6A1504F, 14, 3, -77}, {0xC10B33E8, 1, 2, -98}, {0xC10B33E8, 9, 1, -104},
        };
        const int i = (int)(rnd(k, 81) * 6);
        o->rate = Z[i].rate; o->rssi_dbm = Z[i].dbm - 4 * rnd(k, 82);
        const uint8_t type = rnd(k, 83) < 0.3f ? 3 : 1;
        n = type == 3 ? 10 : 12 + (int)(14 * rnd(k, 84));
        if (Z[i].rate == 3) n++;
        b[0] = (uint8_t)(Z[i].home >> 24); b[1] = (uint8_t)(Z[i].home >> 16); b[2] = (uint8_t)(Z[i].home >> 8); b[3] = (uint8_t)Z[i].home;
        b[4] = Z[i].node; b[5] = (uint8_t)(0x40 | type); b[6] = (uint8_t)(k & 15); b[7] = (uint8_t)n; b[8] = Z[i].node == 1 ? 5 : 1;
        for (int j = 9; j < n; j++) b[j] = (uint8_t)(255 * rnd(k, 200 + (uint32_t)j));
        if (Z[i].rate == 3) {
            uint16_t crc = 0x1d0f;
            for (int j = 0; j < n - 2; j++) { crc ^= (uint16_t)(b[j] << 8); for (int m = 0; m < 8; m++) crc = (uint16_t)(crc & 0x8000 ? crc << 1 ^ 0x1021 : crc << 1); }
            b[n - 2] = (uint8_t)(crc >> 8); b[n - 1] = (uint8_t)crc;
        } else { b[n - 1] = 0xff; for (int j = 0; j < n - 1; j++) b[n - 1] ^= b[j]; }
        if (rnd(k, 85) < 0.08f) b[9] ^= 4;
    } else {
        s_engine_next = now + 900000 + (int64_t)(12e6 * rnd(k, 90));
        static const uint8_t F[] = {0x41, 0x61, 0x02, 0x41, 0x00, 0x41, 0x63};
        b[0] = F[k % 7]; b[1] = 0x98; b[2] = (uint8_t)k;
        for (int j = 3; j < 200; j++) b[j] = (uint8_t)(255 * rnd(k, 300 + (uint32_t)j));
        n = (F[k % 7] & 7) == 2 ? 12 : 40 + (int)(140 * rnd(k, 91));
        o->phr = (uint16_t)(0x1800 | n);
        o->rssi_dbm = -88 - 12 * rnd(k, 92);
    }
    o->length = (uint16_t)n;
    return n;
}

/* ------------------------------------------------------------ aircraft -- */

typedef struct { uint32_t icao; const char *call; double lat, lon, r; float ft, mph, fpm; } plane_t;
static const plane_t PLANE[] = {
    {0xA3F102, "N345KT", 41.0666, -74.0594, 0.10, 3500, 118, 0}, {0xA81E6C, "N6172R", 40.6711, -73.4594, 0.22, 6100, 142, 640},
    {0xA0C4D9, "N142LS", 40.9105, -73.5294, 0.03, 1800, 92, -450}, {0xAC9012, "", 41.4311, -73.2094, 0.30, 9500, 171, 0},
};
static void plane_at(int i, double t, double *lat, double *lon, double *vn, double *ve)
{
    const double w = PLANE[i].mph * 0.44704 / (PLANE[i].r * 111194.9), a = w * t + 1.7 * i;
    *lat = PLANE[i].lat + PLANE[i].r * sin(a);
    *lon = PLANE[i].lon + PLANE[i].r * cos(a) / cos(*lat * DEG);
    *vn = PLANE[i].mph * 0.868976 * cos(a); *ve = -PLANE[i].mph * 0.868976 * sin(a);     /* knots */
}
static int uat_air(uint8_t *raw)
{
    const int i = (int)(s_k % 4);
    double lat, lon, vn, ve;
    const double t = now_s();
    plane_at(i, t, &lat, &lon, &vn, &ve);
    uint8_t d[34] = {0};
    const bool named = (s_k / 4) % 2 == 0;
    d[0] = (uint8_t)((named ? 1 : 2) << 3);
    d[1] = (uint8_t)(PLANE[i].icao >> 16); d[2] = (uint8_t)(PLANE[i].icao >> 8); d[3] = (uint8_t)PLANE[i].icao;
    const uint32_t la = (uint32_t)lround(lat * 16777216.0 / 360), lo = (uint32_t)lround((lon + 360) * 16777216.0 / 360);
    d[4] = (uint8_t)(la >> 15); d[5] = (uint8_t)(la >> 7); d[6] = (uint8_t)(la << 1 | lo >> 23); d[7] = (uint8_t)(lo >> 15); d[8] = (uint8_t)(lo >> 7); d[9] = (uint8_t)(lo << 1);
    const unsigned alt = (unsigned)((PLANE[i].ft + 1000) / 25) + 1;
    d[10] = (uint8_t)(alt >> 4); d[11] = (uint8_t)(alt << 4 | 8);
    const unsigned ns = ((unsigned)fabs(vn) + 1) | (vn < 0 ? 1024 : 0), ew = ((unsigned)fabs(ve) + 1) | (ve < 0 ? 1024 : 0);
    const unsigned vr = ((unsigned)(fabsf(PLANE[i].fpm) / 64) + 1) | (PLANE[i].fpm < 0 ? 512 : 0);
    d[12] = (uint8_t)(ns >> 6); d[13] = (uint8_t)(ns << 2 | ew >> 9); d[14] = (uint8_t)(ew >> 1); d[15] = (uint8_t)(ew << 7 | vr >> 4); d[16] = (uint8_t)(vr << 4);
    if (named && PLANE[i].call[0]) {
        unsigned c[8];
        for (int j = 0; j < 8; j++) { const char ch = j < (int)strlen(PLANE[i].call) ? PLANE[i].call[j] : ' '; c[j] = ch == ' ' ? 36 : ch <= '9' ? (unsigned)(ch - '0') : (unsigned)(ch - 'A' + 10); }
        const unsigned w[3] = {1 * 1600 + c[0] * 40 + c[1], c[2] * 1600 + c[3] * 40 + c[4], c[5] * 1600 + c[6] * 40 + c[7]};
        for (int j = 0; j < 3; j++) { d[17 + 2 * j] = (uint8_t)(w[j] >> 8); d[18 + 2 * j] = (uint8_t)w[j]; }
        d[26] = 2;
    }
    uat_rs_encode(d, 34, raw);
    for (int e = 0; e < (int)(rnd(s_k, 60) * 4); e++) raw[(int)(48 * rnd(s_k, 61 + (uint32_t)e))] ^= 0x21;
    if (rnd(s_k, 66) < 0.1f) for (int j = 5; j < 25; j++) raw[j] ^= 0x5a;
    return 48;
}

/* Mode S replies, two half-microsecond chips a bit, and the older replies and
   questions as plain pulses. */
static void chips_of(const uint8_t *msg, int bits, uint8_t *out, int bytes)
{
    memset(out, 0, (size_t)bytes);
    for (int i = 0; i < bits; i++) { const int c = 2 * i + !(msg[i >> 3] >> (7 - (i & 7)) & 1); out[c >> 3] |= (uint8_t)(0x80 >> (c & 7)); }
}
static uint32_t s_crc(const uint8_t *m, int bytes)
{
    uint32_t c = 0;
    for (int i = 0; i < bytes; i++) { c ^= (uint32_t)m[i] << 16; for (int j = 0; j < 8; j++) c = c & 0x800000 ? c << 1 ^ 0xFFF409 : c << 1; }
    return c & 0xffffff;
}
static int pulses(uint8_t *raw, int lead, const int *at, int n, int wide)
{
    memset(raw, 0, 12);
    for (int i = 0; i < n; i++) for (int j = 0; j < wide; j++) { const int c = at[i] + j - lead; if (c >= 0 && c < 96) raw[c >> 3] |= (uint8_t)(0x80 >> (c & 7)); }
    return 12;
}
static int pulse_air(uint8_t *raw)
{
    static const uint32_t ICAO[] = {0xA3F102, 0xA81E6C, 0xC07AE1, 0x4CA9F3, 0xA0C4D9, 0xABF33D, 0x40621D};
    if (s_ook.frame_bytes >= 28) {
        static const uint8_t DF[] = {17, 11, 0, 17, 4, 11, 17, 20, 0, 5, 17, 16};
        const int df = DF[(int)(rnd(s_k, 62) * 12)], bytes = df & 16 ? 14 : 7;
        const uint32_t a = ICAO[(int)(rnd(s_k, 63) * rnd(s_k, 64) * 7)];
        uint8_t m[14] = {0};
        m[0] = (uint8_t)(df << 3 | (df == 11 || df == 17 ? 5 : 0));
        m[1] = (uint8_t)(a >> 16); m[2] = (uint8_t)(a >> 8); m[3] = (uint8_t)a;
        for (int i = 4; i < bytes - 3; i++) m[i] = (uint8_t)(255 * rnd(s_k, 400 + (uint32_t)i));
        const uint32_t c = s_crc(m, bytes - 3);
        m[bytes - 3] = (uint8_t)(c >> 16); m[bytes - 2] = (uint8_t)(c >> 8); m[bytes - 1] = (uint8_t)c;
        if (rnd(s_k, 65) < 0.2f) m[5] ^= 1;
        chips_of(m, bytes * 8, raw, 28);
        return 28;
    }
    const int lead = s_ook.pattern_bits - 1;            /* what the detector ate */
    if (s_ook.freq_hz == 1030000000) {
        if (rnd(s_k, 67) < 0.4f) { const int s[] = {0, 4}; pulses(raw, lead, s, 2, 2); for (int c = 7 - lead; c < 45; c++) raw[c >> 3] |= (uint8_t)(0x80 >> (c & 7)); return 12; }
        const int a[] = {0, 16}, c[] = {0, 42};
        return pulses(raw, lead, rnd(s_k, 68) < 0.6f ? a : c, 2, 2);
    }
    if (s_ook.freq_hz == 1090000000) { const int r[] = {0, 6, 12, 23, 35, 41}; return pulses(raw, lead, r, 6, 1); }
    const int x[] = {0, 24}, y[] = {0, 72};
    return pulses(raw, lead, rnd(s_k, 69) < 0.8f ? x : y, 2, 7);
}

/* --------------------------------------------------------------- radar -- */

size_t air_radar(uint32_t tuned_hz, uint8_t *iq, size_t pairs)
{
    /* Somebody walking up and back, and an arm swinging now and then. */
    static double ph, mv, arm, fan;
    static int64_t at;
    const int64_t now = esp_timer_get_time();
    if (!at) at = now;
    size_t n = (size_t)((now - at) / 8);
    if (n > pairs) n = pairs;
    at += (int64_t)n * 8;
    for (size_t i = 0; i < n; i++) {
        const double t = (double)(at - (int64_t)(n - i) * 8) / 1e6, lam = 2.0 * (tuned_hz + 1500) / 299792458.0;
        const double walk = 1.4 * sin(t / 3.2), sw = fmod(t, 9) < 2 ? 2.6 * sin(t * 6) : 0;
        ph += 2 * M_PI * (1500 - 2380 + 6 * sin(t / 40)) / 125000;          /* 2.6 ppm under */
        mv += 2 * M_PI * walk * lam / 125000;
        arm += 2 * M_PI * sw * lam / 125000;
        fan += 2 * M_PI * 1.1 * lam / 125000;
        const double g = t < 14 ? 0 : 0.012, h = sw != 0 && t > 14 ? 0.006 : 0;
        const double re = cos(ph) + g * cos(ph + mv) + h * cos(ph + arm), im = sin(ph) + g * sin(ph + mv) + h * sin(ph + arm);
        const int a = (int)lround(6000 * re + 14 * (rnd((uint32_t)i, (uint32_t)(at / 8)) - 0.5)), b = (int)lround(6000 * im + 14 * (rnd((uint32_t)i + 7777, (uint32_t)(at / 8)) - 0.5));
        iq[4 * i] = (uint8_t)a; iq[4 * i + 1] = (uint8_t)(a >> 8); iq[4 * i + 2] = (uint8_t)b; iq[4 * i + 3] = (uint8_t)(b >> 8);
    }
    return n;
}

/* ------------------------------------------------------- the OOK session -- */

void air_ook_begin(const ls_ook_cfg_t *cfg)
{
    s_ook = *cfg; s_ook_open = true; s_fsk_open = false;
    s_next = esp_timer_get_time() + 60000;
}
int air_ook_poll(uint8_t *buf, size_t size, float *rssi)
{
    const int64_t now = esp_timer_get_time();
    if (!s_ook_open || now < s_next) return 0;
    if (s_ook.freq_hz > 950000000) {
        s_next = now + (int64_t)(1e6 * (0.004 + 0.12 * rnd(s_k, 52)) * (1.4 + sin(now / 6e6)));
        s_k++;
        if (rssi) *rssi = -58 - 40 * rnd(s_k, 51);
        return pulse_air(buf);
    }
    s_next = now + 1200000 + (int64_t)(3000000 * rnd(s_k, 50));
    const int n = sensor_air(LR433_IN_OOK, s_ook.bitrate, s_ook.freq_hz, buf, (int)size);
    if (!n) return 0;
    s_k++;
    if (rssi) *rssi = -65 - 42 * rnd(s_k, 51);
    return n;
}

/* ------------------------------------------------------------------ time -- */

void air_skip(void)
{
    static bool done;
    const char *v = getenv("LSSIM_AIR");
    if (done || !v || !ls_exp_running()) return;
    done = true;
    for (long k = atol(v) * 100; k > 0 && ls_exp_running(); k--) {
        ls_shim_time_advance(10000);
        /* The service also looks after files, which is slow on a PC. */
        if (k % 100) ls_exp_running()->poll();
        else ls_exp_service();
    }
}
