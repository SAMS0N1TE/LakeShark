/* SHA-256 (FIPS 180-4), HMAC (RFC 2104), AES (FIPS 197), CTR, CCM (RFC 3610)
   and base64 (RFC 4648), for the MESHTASTIC app first. */
#include "lap_crypt.h"
#include <string.h>

/* ---- SHA-256 ------------------------------------------------------------ */
static const uint32_t K256[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
};
#define ROR(x, n) (((x) >> (n)) | ((x) << (32 - (n))))

static void sha_block(uint32_t s[8], const uint8_t *p)
{
    uint32_t w[64];
    for (int i = 0; i < 16; i++)
        w[i] = (uint32_t)p[4 * i] << 24 | (uint32_t)p[4 * i + 1] << 16 | (uint32_t)p[4 * i + 2] << 8 | p[4 * i + 3];
    for (int i = 16; i < 64; i++) {
        const uint32_t s0 = ROR(w[i - 15], 7) ^ ROR(w[i - 15], 18) ^ (w[i - 15] >> 3);
        const uint32_t s1 = ROR(w[i - 2], 17) ^ ROR(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = s[0], b = s[1], c = s[2], d = s[3], e = s[4], f = s[5], g = s[6], h = s[7];
    for (int i = 0; i < 64; i++) {
        const uint32_t t1 = h + (ROR(e, 6) ^ ROR(e, 11) ^ ROR(e, 25)) + ((e & f) ^ (~e & g)) + K256[i] + w[i];
        const uint32_t t2 = (ROR(a, 2) ^ ROR(a, 13) ^ ROR(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
        h = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
    }
    s[0] += a; s[1] += b; s[2] += c; s[3] += d; s[4] += e; s[5] += f; s[6] += g; s[7] += h;
}

void lap_sha256_begin(lap_sha256_t *h)
{
    static const uint32_t S0[8] = { 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19 };
    memcpy(h->s, S0, sizeof(S0));
    h->bytes = 0;
}

void lap_sha256_add(lap_sha256_t *h, const void *data, size_t n)
{
    const uint8_t *p = data;
    size_t have = (size_t)(h->bytes & 63);
    h->bytes += n;
    if (have) {
        const size_t take = n < 64 - have ? n : 64 - have;
        if (take) memcpy(h->block + have, p, take);
        p += take; n -= take; have += take;
        if (have < 64) return;
        sha_block(h->s, h->block);
    }
    for (; n >= 64; p += 64, n -= 64) sha_block(h->s, p);
    if (n) memcpy(h->block, p, n);
}

void lap_sha256_end(lap_sha256_t *h, uint8_t out[32])
{
    size_t have = (size_t)(h->bytes & 63);
    h->block[have++] = 0x80;
    if (have > 56) {
        memset(h->block + have, 0, 64 - have);
        sha_block(h->s, h->block);
        have = 0;
    }
    memset(h->block + have, 0, 56 - have);
    for (int i = 0; i < 8; i++) h->block[63 - i] = (uint8_t)(h->bytes * 8 >> (8 * i));
    sha_block(h->s, h->block);
    for (int i = 0; i < 32; i++) out[i] = (uint8_t)(h->s[i / 4] >> (24 - 8 * (i % 4)));
    memset(h, 0, sizeof(*h));
}

void lap_sha256(const void *data, size_t n, uint8_t out[32])
{
    lap_sha256_t h;
    lap_sha256_begin(&h);
    lap_sha256_add(&h, data, n);
    lap_sha256_end(&h, out);
}

void lap_hmac_sha256(const void *key, size_t key_len, const void *data, size_t n, uint8_t out[32])
{
    uint8_t k[64];
    lap_sha256_t h;
    memset(k, 0, sizeof(k));
    if (key_len > 64) lap_sha256(key, key_len, k);
    else if (key_len) memcpy(k, key, key_len);
    for (int i = 0; i < 64; i++) k[i] ^= 0x36;
    lap_sha256_begin(&h);
    lap_sha256_add(&h, k, 64);
    lap_sha256_add(&h, data, n);
    lap_sha256_end(&h, out);
    for (int i = 0; i < 64; i++) k[i] ^= 0x36 ^ 0x5c;
    lap_sha256_begin(&h);
    lap_sha256_add(&h, k, 64);
    lap_sha256_add(&h, out, 32);
    lap_sha256_end(&h, out);
    memset(k, 0, sizeof(k));
}

bool lap_same(const void *a, const void *b, size_t n)
{
    const volatile uint8_t *x = a, *y = b;
    uint8_t d = 0;
    for (size_t i = 0; i < n; i++) d |= (uint8_t)(x[i] ^ y[i]);
    return !d;
}

/* ---- AES ---------------------------------------------------------------- */
static const uint8_t SBOX[256] = {
    0x63,0x7c,0x77,0x7b,0xf2,0x6b,0x6f,0xc5,0x30,0x01,0x67,0x2b,0xfe,0xd7,0xab,0x76,
    0xca,0x82,0xc9,0x7d,0xfa,0x59,0x47,0xf0,0xad,0xd4,0xa2,0xaf,0x9c,0xa4,0x72,0xc0,
    0xb7,0xfd,0x93,0x26,0x36,0x3f,0xf7,0xcc,0x34,0xa5,0xe5,0xf1,0x71,0xd8,0x31,0x15,
    0x04,0xc7,0x23,0xc3,0x18,0x96,0x05,0x9a,0x07,0x12,0x80,0xe2,0xeb,0x27,0xb2,0x75,
    0x09,0x83,0x2c,0x1a,0x1b,0x6e,0x5a,0xa0,0x52,0x3b,0xd6,0xb3,0x29,0xe3,0x2f,0x84,
    0x53,0xd1,0x00,0xed,0x20,0xfc,0xb1,0x5b,0x6a,0xcb,0xbe,0x39,0x4a,0x4c,0x58,0xcf,
    0xd0,0xef,0xaa,0xfb,0x43,0x4d,0x33,0x85,0x45,0xf9,0x02,0x7f,0x50,0x3c,0x9f,0xa8,
    0x51,0xa3,0x40,0x8f,0x92,0x9d,0x38,0xf5,0xbc,0xb6,0xda,0x21,0x10,0xff,0xf3,0xd2,
    0xcd,0x0c,0x13,0xec,0x5f,0x97,0x44,0x17,0xc4,0xa7,0x7e,0x3d,0x64,0x5d,0x19,0x73,
    0x60,0x81,0x4f,0xdc,0x22,0x2a,0x90,0x88,0x46,0xee,0xb8,0x14,0xde,0x5e,0x0b,0xdb,
    0xe0,0x32,0x3a,0x0a,0x49,0x06,0x24,0x5c,0xc2,0xd3,0xac,0x62,0x91,0x95,0xe4,0x79,
    0xe7,0xc8,0x37,0x6d,0x8d,0xd5,0x4e,0xa9,0x6c,0x56,0xf4,0xea,0x65,0x7a,0xae,0x08,
    0xba,0x78,0x25,0x2e,0x1c,0xa6,0xb4,0xc6,0xe8,0xdd,0x74,0x1f,0x4b,0xbd,0x8b,0x8a,
    0x70,0x3e,0xb5,0x66,0x48,0x03,0xf6,0x0e,0x61,0x35,0x57,0xb9,0x86,0xc1,0x1d,0x9e,
    0xe1,0xf8,0x98,0x11,0x69,0xd9,0x8e,0x94,0x9b,0x1e,0x87,0xe9,0xce,0x55,0x28,0xdf,
    0x8c,0xa1,0x89,0x0d,0xbf,0xe6,0x42,0x68,0x41,0x99,0x2d,0x0f,0xb0,0x54,0xbb,0x16,
};

static uint8_t xtime(uint8_t x) { return (uint8_t)((x << 1) ^ ((x & 0x80) ? 0x1b : 0)); }

bool lap_aes_key(lap_aes_t *a, const uint8_t *key, size_t len)
{
    if (len != 16 && len != 32) return false;
    const int nk = (int)len / 4;
    a->rounds = nk + 6;
    const int words = 4 * (a->rounds + 1);
    memcpy(a->rk, key, len);
    uint8_t rcon = 1;
    for (int i = nk; i < words; i++) {
        uint8_t t[4];
        memcpy(t, &a->rk[4 * (i - 1)], 4);
        if (i % nk == 0) {
            const uint8_t r = t[0];
            t[0] = (uint8_t)(SBOX[t[1]] ^ rcon); t[1] = SBOX[t[2]]; t[2] = SBOX[t[3]]; t[3] = SBOX[r];
            rcon = xtime(rcon);
        } else if (nk > 6 && i % nk == 4) {
            for (int j = 0; j < 4; j++) t[j] = SBOX[t[j]];
        }
        for (int j = 0; j < 4; j++) a->rk[4 * i + j] = (uint8_t)(a->rk[4 * (i - nk) + j] ^ t[j]);
    }
    return true;
}

void lap_aes_encrypt(const lap_aes_t *a, const uint8_t in[16], uint8_t out[16])
{
    uint8_t s[16];
    for (int i = 0; i < 16; i++) s[i] = (uint8_t)(in[i] ^ a->rk[i]);
    for (int r = 1; r <= a->rounds; r++) {
        uint8_t t[16];
        /* SubBytes + ShiftRows (column-major state: byte c*4+row) */
        for (int c = 0; c < 4; c++)
            for (int row = 0; row < 4; row++)
                t[c * 4 + row] = SBOX[s[((c + row) & 3) * 4 + row]];
        if (r != a->rounds) {
            for (int c = 0; c < 4; c++) {   /* MixColumns */
                uint8_t *p = &t[c * 4];
                const uint8_t a0 = p[0], a1 = p[1], a2 = p[2], a3 = p[3], all = (uint8_t)(a0 ^ a1 ^ a2 ^ a3);
                p[0] ^= (uint8_t)(all ^ xtime((uint8_t)(a0 ^ a1)));
                p[1] ^= (uint8_t)(all ^ xtime((uint8_t)(a1 ^ a2)));
                p[2] ^= (uint8_t)(all ^ xtime((uint8_t)(a2 ^ a3)));
                p[3] ^= (uint8_t)(all ^ xtime((uint8_t)(a3 ^ a0)));
            }
        }
        for (int i = 0; i < 16; i++) s[i] = (uint8_t)(t[i] ^ a->rk[16 * r + i]);
    }
    memcpy(out, s, 16);
}

static uint8_t mul(uint8_t a, uint8_t b)
{
    uint8_t r = 0;
    for (; b; b >>= 1, a = xtime(a)) if (b & 1) r ^= a;
    return r;
}

void lap_aes_decrypt(const lap_aes_t *a, const uint8_t in[16], uint8_t out[16])
{
    uint8_t s[16], back[256];
    for (int i = 0; i < 256; i++) back[SBOX[i]] = (uint8_t)i;
    for (int i = 0; i < 16; i++) s[i] = (uint8_t)(in[i] ^ a->rk[16 * a->rounds + i]);
    for (int r = a->rounds - 1; r >= 0; r--) {
        uint8_t t[16];
        for (int c = 0; c < 4; c++)
            for (int row = 0; row < 4; row++)
                t[((c + row) & 3) * 4 + row] = back[s[c * 4 + row]];
        for (int i = 0; i < 16; i++) t[i] ^= a->rk[16 * r + i];
        for (int c = 0; r && c < 4; c++) {
            uint8_t *p = &t[c * 4];
            const uint8_t w[4] = { p[0], p[1], p[2], p[3] };
            for (int i = 0; i < 4; i++)
                p[i] = (uint8_t)(mul(w[i], 14) ^ mul(w[(i + 1) & 3], 11) ^ mul(w[(i + 2) & 3], 13) ^ mul(w[(i + 3) & 3], 9));
        }
        memcpy(s, t, 16);
    }
    memcpy(out, s, 16);
}

void lap_aes_ctr(const lap_aes_t *a, uint8_t iv[16], uint8_t *buf, size_t n)
{
    uint8_t ks[16];
    for (size_t off = 0; off < n; off += 16) {
        lap_aes_encrypt(a, iv, ks);
        const size_t m = n - off < 16 ? n - off : 16;
        for (size_t i = 0; i < m; i++) buf[off + i] ^= ks[i];
        for (int i = 15; i >= 0; i--) if (++iv[i]) break;   /* big-endian counter */
    }
}

/* ---- CCM ---------------------------------------------------------------- */
static void ccm_ctr_block(const uint8_t nonce[13], uint16_t i, uint8_t out[16])
{
    out[0] = 1;                       /* L - 1 */
    memcpy(out + 1, nonce, 13);
    out[14] = (uint8_t)(i >> 8);
    out[15] = (uint8_t)i;
}

static void ccm_mac(const lap_aes_t *k, const uint8_t nonce[13], int m, const uint8_t *aad, size_t aad_len,
                    const uint8_t *msg, size_t n, uint8_t x[16])
{
    uint8_t b[16];
    b[0] = (uint8_t)((aad_len ? 64 : 0) | (((m - 2) / 2) << 3) | 1);
    memcpy(b + 1, nonce, 13);
    b[14] = (uint8_t)(n >> 8);
    b[15] = (uint8_t)n;
    lap_aes_encrypt(k, b, x);
    if (aad_len) {
        uint8_t blk[16];
        memset(blk, 0, 16);
        blk[0] = (uint8_t)(aad_len >> 8);
        blk[1] = (uint8_t)aad_len;
        size_t used = aad_len < 14 ? aad_len : 14;
        memcpy(blk + 2, aad, used);
        for (int i = 0; i < 16; i++) x[i] ^= blk[i];
        lap_aes_encrypt(k, x, x);
        while (used < aad_len) {
            const size_t take = aad_len - used < 16 ? aad_len - used : 16;
            for (size_t i = 0; i < take; i++) x[i] ^= aad[used + i];
            lap_aes_encrypt(k, x, x);
            used += take;
        }
    }
    for (size_t at = 0; at < n; at += 16) {
        const size_t take = n - at < 16 ? n - at : 16;
        for (size_t i = 0; i < take; i++) x[i] ^= msg[at + i];
        lap_aes_encrypt(k, x, x);
    }
}

static void ccm_ctr(const lap_aes_t *k, const uint8_t nonce[13], const uint8_t *in, size_t n, uint8_t *out)
{
    uint8_t a[16], s[16];
    for (size_t at = 0, blk = 1; at < n; at += 16, blk++) {
        ccm_ctr_block(nonce, (uint16_t)blk, a);
        lap_aes_encrypt(k, a, s);
        const size_t take = n - at < 16 ? n - at : 16;
        for (size_t i = 0; i < take; i++) out[at + i] = in[at + i] ^ s[i];
    }
}

bool lap_ccm_seal(const uint8_t *key, size_t key_len, const uint8_t nonce[13], int m,
                    const uint8_t *aad, size_t aad_len, const uint8_t *in, size_t n,
                    uint8_t *out, uint8_t *tag)
{
    lap_aes_t k;
    if (n > 0xFFFF || m < 4 || m > 16 || (m & 1) || !lap_aes_key(&k, key, key_len)) return false;
    uint8_t x[16], a[16], s0[16];
    ccm_mac(&k, nonce, m, aad, aad_len, in, n, x);
    ccm_ctr(&k, nonce, in, n, out);
    ccm_ctr_block(nonce, 0, a);
    lap_aes_encrypt(&k, a, s0);
    for (int i = 0; i < m; i++) tag[i] = x[i] ^ s0[i];
    return true;
}

bool lap_ccm_open(const uint8_t *key, size_t key_len, const uint8_t nonce[13], int m,
                    const uint8_t *aad, size_t aad_len, const uint8_t *in, size_t n,
                    uint8_t *out, const uint8_t *tag)
{
    lap_aes_t k;
    if (n > 0xFFFF || m < 4 || m > 16 || (m & 1) || !lap_aes_key(&k, key, key_len)) return false;
    uint8_t x[16], a[16], s0[16];
    ccm_ctr(&k, nonce, in, n, out);
    ccm_mac(&k, nonce, m, aad, aad_len, out, n, x);
    ccm_ctr_block(nonce, 0, a);
    lap_aes_encrypt(&k, a, s0);
    uint8_t diff = 0;
    for (int i = 0; i < m; i++) diff |= (uint8_t)(tag[i] ^ x[i] ^ s0[i]);
    if (diff) memset(out, 0, n);
    return diff == 0;
}

/* ---- base64 ------------------------------------------------------------- */
int lap_b64_decode(const char *in, void *out, size_t cap)
{
    uint8_t *o = out;
    uint32_t acc = 0;
    int bits = 0;
    size_t n = 0;
    for (; *in; in++) {
        const char c = *in;
        if (c == '=' || c == ' ' || c == '\r' || c == '\n') continue;
        const int v = c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52 :
                      c == '+' || c == '-' ? 62 : c == '/' || c == '_' ? 63 : -1;
        if (v < 0) return -1;
        acc = acc << 6 | (uint32_t)v;
        if ((bits += 6) >= 8) {
            if (n >= cap) return -1;
            bits -= 8;
            o[n++] = (uint8_t)(acc >> bits);
        }
    }
    return bits >= 6 ? -1 : (int)n;         /* one letter over: something is missing */
}

int lap_b64_encode(const void *in, size_t n, char *out, size_t cap)
{
    static const char L[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    const uint8_t *p = in;
    size_t at = 0;
    if (!cap) return -1;
    *out = 0;
    if ((n + 2) / 3 * 4 + 1 > cap) return -1;
    for (size_t i = 0; i < n; i += 3) {
        const uint32_t v = (uint32_t)p[i] << 16 | (i + 1 < n ? (uint32_t)p[i + 1] << 8 : 0) | (i + 2 < n ? p[i + 2] : 0);
        out[at++] = L[v >> 18];
        out[at++] = L[v >> 12 & 63];
        out[at++] = i + 1 < n ? L[v >> 6 & 63] : '=';
        out[at++] = i + 2 < n ? L[v & 63] : '=';
    }
    out[at] = 0;
    return (int)at;
}
