/* The JPEG codec of a PC build: CartoCore's decoder, which reads what the P4's
   does (baseline; grey, 4:4:4, 4:2:2, 4:2:0), and a plain baseline encoder with
   the tables of Annex K. The board's codec writes other bytes for the same
   picture, of about the same size. */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "cartocore/media.h"
#include "ls_lap_jpeg.h"

void *ls_jpeg_alloc(size_t n) { return calloc(1, n); }
void ls_jpeg_free(void *p) { free(p); }

uint16_t *ls_jpeg_engine_decode(const uint8_t *d, size_t n, const ls_jpeg_head_t *h, int *stride, bool *room)
{
    const size_t px = (size_t)(h->w + 16) * (size_t)(h->h + 16), bytes = px * 8 + (1u << 20);
    void *mem = malloc(bytes);
    uint16_t *out = malloc((size_t)h->w * (size_t)h->h * 2);
    *room = mem && out;
    cc_arena a;
    cc_rgb_frame f;
    bool ok = false;
    /* CartoCore turns a picture the way its EXIF part says, the P4 does not:
       that part is passed over here too. */
    uint8_t *plain = malloc(n);
    *room = *room && plain;
    if (*room) {
        memcpy(plain, d, n);
        for (size_t at = 2; at + 4 <= n && plain[at] == 0xFF && plain[at + 1] != 0xDA; at += 2 + ((size_t)plain[at + 2] << 8 | plain[at + 3]))
            if (plain[at + 1] == 0xE1) plain[at + 1] = 0xEF;
        cc_arena_init(&a, mem, bytes);
        ok = cc_jpeg_decode(plain, n, &a, &f) && (int)f.width == h->w && (int)f.height == h->h;
        for (int y = 0; ok && y < h->h; y++)
            for (int x = 0; x < h->w; x++) {
                const uint8_t *p = f.pixels + (size_t)y * f.stride + (size_t)x * 3;
                out[(size_t)y * (size_t)h->w + (size_t)x] = (uint16_t)((p[0] & 0xF8) << 8 | (p[1] & 0xFC) << 3 | p[2] >> 3);
            }
    }
    free(plain);
    free(mem);
    if (!ok) { free(out); return NULL; }
    *stride = h->w;
    return out;
}

/* ---- the encoder ---------------------------------------------------------- */

static const uint8_t ZIG[64] = { 0,1,8,16,9,2,3,10,17,24,32,25,18,11,4,5,12,19,26,33,40,48,41,34,27,20,13,6,7,14,21,28,
    35,42,49,56,57,50,43,36,29,22,15,23,30,37,44,51,58,59,52,45,38,31,39,46,53,60,61,54,47,55,62,63 };
static const uint8_t Q[2][64] = {
  { 16,11,10,16,24,40,51,61,12,12,14,19,26,58,60,55,14,13,16,24,40,57,69,56,14,17,22,29,51,87,80,62,
    18,22,37,56,68,109,103,77,24,35,55,64,81,104,113,92,49,64,78,87,103,121,120,101,72,92,95,98,112,100,103,99 },
  { 17,18,24,47,99,99,99,99,18,21,26,66,99,99,99,99,24,26,56,99,99,99,99,99,47,66,99,99,99,99,99,99,
    99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99 } };
static const uint8_t DCN[2][16] = { { 0,1,5,1,1,1,1,1,1 }, { 0,3,1,1,1,1,1,1,1,1,1 } };
static const uint8_t ACN[2][16] = { { 0,2,1,3,3,2,4,3,5,5,4,4,0,0,1,125 }, { 0,2,1,2,4,4,3,4,7,5,4,4,0,1,2,119 } };
static const uint8_t DCV[12] = { 0,1,2,3,4,5,6,7,8,9,10,11 };
static const uint8_t ACV[2][162] = {
  { 0x01,0x02,0x03,0x00,0x04,0x11,0x05,0x12,0x21,0x31,0x41,0x06,0x13,0x51,0x61,0x07,0x22,0x71,0x14,0x32,0x81,0x91,0xa1,0x08,0x23,0x42,0xb1,
    0xc1,0x15,0x52,0xd1,0xf0,0x24,0x33,0x62,0x72,0x82,0x09,0x0a,0x16,0x17,0x18,0x19,0x1a,0x25,0x26,0x27,0x28,0x29,0x2a,0x34,0x35,0x36,0x37,
    0x38,0x39,0x3a,0x43,0x44,0x45,0x46,0x47,0x48,0x49,0x4a,0x53,0x54,0x55,0x56,0x57,0x58,0x59,0x5a,0x63,0x64,0x65,0x66,0x67,0x68,0x69,0x6a,
    0x73,0x74,0x75,0x76,0x77,0x78,0x79,0x7a,0x83,0x84,0x85,0x86,0x87,0x88,0x89,0x8a,0x92,0x93,0x94,0x95,0x96,0x97,0x98,0x99,0x9a,0xa2,0xa3,
    0xa4,0xa5,0xa6,0xa7,0xa8,0xa9,0xaa,0xb2,0xb3,0xb4,0xb5,0xb6,0xb7,0xb8,0xb9,0xba,0xc2,0xc3,0xc4,0xc5,0xc6,0xc7,0xc8,0xc9,0xca,0xd2,0xd3,
    0xd4,0xd5,0xd6,0xd7,0xd8,0xd9,0xda,0xe1,0xe2,0xe3,0xe4,0xe5,0xe6,0xe7,0xe8,0xe9,0xea,0xf1,0xf2,0xf3,0xf4,0xf5,0xf6,0xf7,0xf8,0xf9,0xfa },
  { 0x00,0x01,0x02,0x03,0x11,0x04,0x05,0x21,0x31,0x06,0x12,0x41,0x51,0x07,0x61,0x71,0x13,0x22,0x32,0x81,0x08,0x14,0x42,0x91,0xa1,0xb1,0xc1,
    0x09,0x23,0x33,0x52,0xf0,0x15,0x62,0x72,0xd1,0x0a,0x16,0x24,0x34,0xe1,0x25,0xf1,0x17,0x18,0x19,0x1a,0x26,0x27,0x28,0x29,0x2a,0x35,0x36,
    0x37,0x38,0x39,0x3a,0x43,0x44,0x45,0x46,0x47,0x48,0x49,0x4a,0x53,0x54,0x55,0x56,0x57,0x58,0x59,0x5a,0x63,0x64,0x65,0x66,0x67,0x68,0x69,
    0x6a,0x73,0x74,0x75,0x76,0x77,0x78,0x79,0x7a,0x82,0x83,0x84,0x85,0x86,0x87,0x88,0x89,0x8a,0x92,0x93,0x94,0x95,0x96,0x97,0x98,0x99,0x9a,
    0xa2,0xa3,0xa4,0xa5,0xa6,0xa7,0xa8,0xa9,0xaa,0xb2,0xb3,0xb4,0xb5,0xb6,0xb7,0xb8,0xb9,0xba,0xc2,0xc3,0xc4,0xc5,0xc6,0xc7,0xc8,0xc9,0xca,
    0xd2,0xd3,0xd4,0xd5,0xd6,0xd7,0xd8,0xd9,0xda,0xe2,0xe3,0xe4,0xe5,0xe6,0xe7,0xe8,0xe9,0xea,0xf2,0xf3,0xf4,0xf5,0xf6,0xf7,0xf8,0xf9,0xfa } };

typedef struct { uint8_t *p; size_t n, cap; uint32_t acc; int bits; } out_t;
typedef struct { uint16_t code[256]; uint8_t len[256]; } huff_t;

static void byte(out_t *o, int b) { if (o->n < o->cap) o->p[o->n] = (uint8_t)b; o->n++; }
static void word(out_t *o, int v) { byte(o, v >> 8); byte(o, v & 255); }
static void bits(out_t *o, unsigned v, int n)
{
    o->acc = o->acc << n | (v & ((1u << n) - 1));
    o->bits += n;
    while (o->bits >= 8) {
        const int b = o->acc >> (o->bits - 8) & 255;
        byte(o, b);
        if (b == 255) byte(o, 0);
        o->bits -= 8;
    }
}

static void codes(huff_t *h, const uint8_t *count, const uint8_t *val)
{
    memset(h, 0, sizeof(*h));
    int code = 0, k = 0;
    for (int len = 1; len <= 16; len++, code <<= 1)
        for (int i = 0; i < count[len - 1]; i++, k++, code++) { h->code[val[k]] = (uint16_t)code; h->len[val[k]] = (uint8_t)len; }
}

static int size_of(int v) { int n = 0; for (v = abs(v); v; v >>= 1) n++; return n; }

static void block(out_t *o, const float *s, const uint8_t *q, int *dc, const huff_t *hd, const huff_t *ha)
{
    static float c[8][8];
    if (c[0][0] == 0)
        for (int u = 0; u < 8; u++)
            for (int x = 0; x < 8; x++) c[u][x] = (float)(cos((2 * x + 1) * u * 3.14159265358979 / 16) * (u ? .5 : .35355339059327));
    float t[64], f[64];
    for (int y = 0; y < 8; y++)
        for (int u = 0; u < 8; u++) { float a = 0; for (int x = 0; x < 8; x++) a += s[y * 8 + x] * c[u][x]; t[y * 8 + u] = a; }
    for (int u = 0; u < 8; u++)
        for (int v = 0; v < 8; v++) { float a = 0; for (int y = 0; y < 8; y++) a += t[y * 8 + u] * c[v][y]; f[v * 8 + u] = a; }
    int z[64];
    for (int i = 0; i < 64; i++) z[i] = (int)lroundf(f[ZIG[i]] / q[ZIG[i]]);
    const int d = z[0] - *dc, n = size_of(d);
    *dc = z[0];
    bits(o, hd->code[n], hd->len[n]);
    if (n) bits(o, (unsigned)(d < 0 ? d - 1 : d), n);
    int run = 0;
    for (int i = 1; i < 64; i++) {
        if (!z[i]) { run++; continue; }
        for (; run > 15; run -= 16) bits(o, ha->code[0xF0], ha->len[0xF0]);
        const int k = size_of(z[i]), sym = run << 4 | k;
        bits(o, ha->code[sym], ha->len[sym]);
        bits(o, (unsigned)(z[i] < 0 ? z[i] - 1 : z[i]), k);
        run = 0;
    }
    if (run) bits(o, ha->code[0], ha->len[0]);
}

size_t ls_jpeg_engine_encode(const uint16_t *px, int w, int h, int quality, bool full, uint8_t *out, size_t cap)
{
    out_t o = { .p = out, .cap = cap };
    uint8_t q[2][64];
    const int scale = quality < 50 ? 5000 / quality : 200 - quality * 2;
    for (int k = 0; k < 2; k++)
        for (int i = 0; i < 64; i++) { const int v = (Q[k][i] * scale + 50) / 100; q[k][i] = (uint8_t)(v < 1 ? 1 : v > 255 ? 255 : v); }
    word(&o, 0xFFD8);
    for (int k = 0; k < 2; k++) { word(&o, 0xFFDB); word(&o, 67); byte(&o, k); for (int i = 0; i < 64; i++) byte(&o, q[k][ZIG[i]]); }
    word(&o, 0xFFC0); word(&o, 17); byte(&o, 8); word(&o, h); word(&o, w); byte(&o, 3);
    for (int k = 0; k < 3; k++) { byte(&o, k + 1); byte(&o, k || full ? 0x11 : 0x22); byte(&o, k > 0); }
    huff_t hd[2], ha[2];
    for (int k = 0; k < 2; k++) {
        codes(&hd[k], DCN[k], DCV);
        codes(&ha[k], ACN[k], ACV[k]);
        word(&o, 0xFFC4); word(&o, 19 + 12); byte(&o, k); for (int i = 0; i < 16; i++) byte(&o, DCN[k][i]); for (int i = 0; i < 12; i++) byte(&o, DCV[i]);
        word(&o, 0xFFC4); word(&o, 19 + 162); byte(&o, 16 | k); for (int i = 0; i < 16; i++) byte(&o, ACN[k][i]); for (int i = 0; i < 162; i++) byte(&o, ACV[k][i]);
    }
    word(&o, 0xFFDA); word(&o, 12); byte(&o, 3); word(&o, 0x0100); word(&o, 0x0211); word(&o, 0x0311); byte(&o, 0); byte(&o, 63); byte(&o, 0);
    const int m = full ? 1 : 2;
    int dc[3] = { 0 };
    for (int by = 0; by < h; by += 8 * m)
        for (int bx = 0; bx < w; bx += 8 * m) {
            float y[4][64], c[2][64];
            memset(c, 0, sizeof(c));
            for (int j = 0; j < 8 * m; j++)
                for (int i = 0; i < 8 * m; i++) {
                    const uint16_t p = px[(size_t)(by + j) * (size_t)w + (size_t)(bx + i)];
                    const float r = (float)((p >> 11) * 255) / 31, g = (float)((p >> 5 & 63) * 255) / 63, b = (float)((p & 31) * 255) / 31;
                    y[(j / 8) * 2 + i / 8][(j & 7) * 8 + (i & 7)] = .299f * r + .587f * g + .114f * b - 128;
                    const int at = (j / m) * 8 + i / m;
                    c[0][at] += (-.168736f * r - .331264f * g + .5f * b) / (float)(m * m);
                    c[1][at] += (.5f * r - .418688f * g - .081312f * b) / (float)(m * m);
                }
            for (int k = 0; k < m * m; k++) block(&o, y[k], q[0], &dc[0], &hd[0], &ha[0]);
            for (int k = 0; k < 2; k++) block(&o, c[k], q[1], &dc[k + 1], &hd[1], &ha[1]);
        }
    if (o.bits) bits(&o, 0x7F, 8 - o.bits);
    word(&o, 0xFFD9);
    return o.n <= cap ? o.n : 0;
}
