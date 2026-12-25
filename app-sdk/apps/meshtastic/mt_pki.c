/* X25519 (RFC 7748, a 16-limb field in the style of the public-domain
   TweetNaCl) and the sealed direct message. The hash and the cipher are the
   SDK's lap_crypt. */
#include "mt_pki.h"
#include "lap_crypt.h"
#include <string.h>

/* ---- X25519 ------------------------------------------------------------- */
typedef int64_t gf[16];

static void car(gf o)
{
    for (int i = 0; i < 16; i++) {
        o[i] += (int64_t)1 << 16;
        const int64_t c = o[i] >> 16;
        o[(i + 1) * (i < 15)] += c - 1 + 37 * (c - 1) * (i == 15);
        o[i] -= c * ((int64_t)1 << 16);
    }
}

static void sel(gf p, gf q, int b)
{
    const int64_t c = ~((int64_t)b - 1);
    for (int i = 0; i < 16; i++) { const int64_t t = c & (p[i] ^ q[i]); p[i] ^= t; q[i] ^= t; }
}

static void pack(uint8_t *o, const gf n)
{
    gf m, t;
    for (int i = 0; i < 16; i++) t[i] = n[i];
    car(t); car(t); car(t);
    for (int j = 0; j < 2; j++) {
        m[0] = t[0] - 0xffed;
        for (int i = 1; i < 15; i++) {
            m[i] = t[i] - 0xffff - ((m[i - 1] >> 16) & 1);
            m[i - 1] &= 0xffff;
        }
        m[15] = t[15] - 0x7fff - ((m[14] >> 16) & 1);
        const int b = (int)((m[15] >> 16) & 1);
        m[14] &= 0xffff;
        sel(t, m, 1 - b);
    }
    for (int i = 0; i < 16; i++) { o[2 * i] = (uint8_t)(t[i] & 0xff); o[2 * i + 1] = (uint8_t)(t[i] >> 8); }
}

static void unpack(gf o, const uint8_t *n)
{
    for (int i = 0; i < 16; i++) o[i] = n[2 * i] + ((int64_t)n[2 * i + 1] << 8);
    o[15] &= 0x7fff;
}

static void fadd(gf o, const gf a, const gf b) { for (int i = 0; i < 16; i++) o[i] = a[i] + b[i]; }
static void fsub(gf o, const gf a, const gf b) { for (int i = 0; i < 16; i++) o[i] = a[i] - b[i]; }

static void fmul(gf o, const gf a, const gf b)
{
    int64_t t[31];
    memset(t, 0, sizeof(t));
    for (int i = 0; i < 16; i++)
        for (int j = 0; j < 16; j++) t[i + j] += a[i] * b[j];
    for (int i = 0; i < 15; i++) t[i] += 38 * t[i + 16];
    for (int i = 0; i < 16; i++) o[i] = t[i];
    car(o); car(o);
}

static void finv(gf o, const gf in)
{
    gf c;
    memcpy(c, in, sizeof(gf));
    for (int a = 253; a >= 0; a--) {
        fmul(c, c, c);
        if (a != 2 && a != 4) fmul(c, c, in);
    }
    memcpy(o, c, sizeof(gf));
}

void mt_x25519(uint8_t out[32], const uint8_t scalar[32], const uint8_t *point)
{
    static const uint8_t BASE[32] = { 9 };
    static const gf A24 = { 0xDB41, 1 };
    /* Static: an app callback's stack is small. */
    static gf x, a, b, c, d, e, f;
    uint8_t z[32];
    memcpy(z, scalar, 32);
    z[31] = (uint8_t)((z[31] & 127) | 64);
    z[0] &= 248;
    unpack(x, point ? point : BASE);
    for (int i = 0; i < 16; i++) { b[i] = x[i]; d[i] = a[i] = c[i] = 0; }
    a[0] = d[0] = 1;
    for (int i = 254; i >= 0; --i) {
        const int r = (z[i >> 3] >> (i & 7)) & 1;
        sel(a, b, r); sel(c, d, r);
        fadd(e, a, c); fsub(a, a, c); fadd(c, b, d); fsub(b, b, d);
        fmul(d, e, e); fmul(f, a, a); fmul(a, c, a); fmul(c, b, e);
        fadd(e, a, c); fsub(a, a, c); fmul(b, a, a); fsub(c, d, f);
        fmul(a, c, A24); fadd(a, a, d); fmul(c, c, a); fmul(a, d, f);
        fmul(d, b, x); fmul(b, e, e);
        sel(a, b, r); sel(c, d, r);
    }
    finv(c, c);
    fmul(a, a, c);
    pack(out, a);
    memset(z, 0, sizeof(z));
}

void mt_pki_shared(const uint8_t my_private[32], const uint8_t their_public[32], uint8_t key[32])
{
    uint8_t s[32];
    mt_x25519(s, my_private, their_public);
    lap_sha256(s, 32, key);
    memset(s, 0, sizeof(s));
}

/* ---- AES-CCM ------------------------------------------------------------ */
static void pki_nonce(uint32_t from, uint32_t id, uint32_t extra, uint8_t n[13])
{
    memset(n, 0, 13);
    for (int i = 0; i < 4; i++) {
        n[i] = (uint8_t)(id >> (8 * i));
        n[4 + i] = (uint8_t)(extra >> (8 * i));
        n[8 + i] = (uint8_t)(from >> (8 * i));
    }
}

int mt_pki_seal(const uint8_t key[32], uint32_t from, uint32_t id, uint32_t extra,
                const uint8_t *plain, size_t n, uint8_t *out)
{
    uint8_t nonce[13];
    if (!extra) extra = 1;            /* zero would leave the id's high half in its place */
    pki_nonce(from, id, extra, nonce);
    if (!lap_ccm_seal(key, 32, nonce, 8, NULL, 0, plain, n, out, out + n)) return -1;
    for (int i = 0; i < 4; i++) out[n + 8 + i] = (uint8_t)(extra >> (8 * i));
    return (int)n + MT_PKI_OVERHEAD;
}

int mt_pki_open(const uint8_t key[32], uint32_t from, uint32_t id,
                const uint8_t *frame, size_t n, uint8_t *out)
{
    if (n <= MT_PKI_OVERHEAD) return -1;
    const size_t pn = n - MT_PKI_OVERHEAD;
    const uint8_t *e = frame + pn + 8;
    const uint32_t extra = e[0] | (uint32_t)e[1] << 8 | (uint32_t)e[2] << 16 | (uint32_t)e[3] << 24;
    uint8_t nonce[13];
    pki_nonce(from, id, extra, nonce);
    return lap_ccm_open(key, 32, nonce, 8, NULL, 0, frame, pn, out, frame + pn) ? (int)pn : -1;
}
