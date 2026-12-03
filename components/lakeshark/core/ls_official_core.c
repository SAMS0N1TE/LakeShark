/* ls_official_core: see ls_official_core.h. */
#include "ls_official_core.h"

#include <stdio.h>
#include <string.h>

#include "mbedtls/sha256.h"

static void hex(const uint8_t *in, size_t n, char *out)
{
    static const char d[] = "0123456789abcdef";
    for (size_t i = 0; i < n; i++) {
        out[2 * i] = d[in[i] >> 4];
        out[2 * i + 1] = d[in[i] & 15];
    }
    out[2 * n] = 0;
}

void ls_official_sha256_hex(const void *p, size_t n, char out[65])
{
    uint8_t h[32];
    mbedtls_sha256_context c;
    mbedtls_sha256_init(&c);
    mbedtls_sha256_starts(&c, 0);
    if (n) mbedtls_sha256_update(&c, (const unsigned char *)p, n);
    mbedtls_sha256_finish(&c, h);
    mbedtls_sha256_free(&c);
    hex(h, 32, out);
}

/* HMAC-SHA256 over a then b (RFC 2104), keys up to one block. */
void ls_official_hmac(const uint8_t *key, size_t klen, const void *a, size_t an, const void *b, size_t bn,
                      uint8_t out[32])
{
    uint8_t k[64] = { 0 }, pad[64], inner[32];
    mbedtls_sha256_context c;
    if (klen > 64) klen = 64;
    memcpy(k, key, klen);
    for (int i = 0; i < 64; i++) pad[i] = k[i] ^ 0x36;
    mbedtls_sha256_init(&c);
    mbedtls_sha256_starts(&c, 0);
    mbedtls_sha256_update(&c, pad, 64);
    if (an) mbedtls_sha256_update(&c, (const unsigned char *)a, an);
    if (bn) mbedtls_sha256_update(&c, (const unsigned char *)b, bn);
    mbedtls_sha256_finish(&c, inner);
    for (int i = 0; i < 64; i++) pad[i] = k[i] ^ 0x5c;
    mbedtls_sha256_starts(&c, 0);
    mbedtls_sha256_update(&c, pad, 64);
    mbedtls_sha256_update(&c, inner, 32);
    mbedtls_sha256_finish(&c, out);
    mbedtls_sha256_free(&c);
    memset(k, 0, sizeof(k));
    memset(pad, 0, sizeof(pad));
}

static bool kid_ok(const char *kid)
{
    const size_t n = kid ? strlen(kid) : 0;
    if (!n || n > LS_OFFICIAL_KID_MAX) return false;
    for (size_t i = 0; i < n; i++)
        if (!((kid[i] >= 'a' && kid[i] <= 'z') || (kid[i] >= '0' && kid[i] <= '9'))) return false;
    return true;
}

static bool put_sig(const char *kid, const uint8_t mac[32], char *out, size_t cap)
{
    const size_t kn = strlen(kid);
    if (cap < kn + 1 + 64 + 1) return false;
    memcpy(out, kid, kn);
    out[kn] = '.';
    hex(mac, 32, out + kn + 1);
    return true;
}

bool ls_official_sign_request_with(const uint8_t key[LS_OFFICIAL_KEY_LEN], const char *kid, const char *method,
                                   const char *path, const char *did, const char *version, const char *body_hex,
                                   char *out, size_t cap)
{
    if (!key || !kid_ok(kid) || !method || !path || !version || !body_hex || !out) return false;
    const char *q = strchr(path, '?');
    const int plen = q ? (int)(q - path) : (int)strlen(path);
    char canon[512];
    const int n = snprintf(canon, sizeof(canon), "LS1\n%s\n%.*s\n%s\n%s\n%s", method, plen, path,
                           did && *did ? did : "-", version, body_hex);
    if (n <= 0 || (size_t)n >= sizeof(canon)) return false;
    uint8_t mac[32];
    ls_official_hmac(key, LS_OFFICIAL_KEY_LEN, canon, (size_t)n, NULL, 0, mac);
    return put_sig(kid, mac, out, cap);
}

size_t ls_official_sign_bundle_with(const uint8_t key[LS_OFFICIAL_KEY_LEN], const char *kid, char *bundle,
                                    size_t n, size_t cap)
{
    if (!key || !kid_ok(kid) || !bundle) return 0;
    while (n && (bundle[n - 1] == ' ' || bundle[n - 1] == '\n' || bundle[n - 1] == '\r' || bundle[n - 1] == '\t')) n--;
    if (!n || bundle[n - 1] != '}') return 0;
    const size_t body = n - 1;               /* every byte before ,"lssig" */
    static const char tag[] = ",\"lssig\":\"";
    const size_t need = body + sizeof(tag) - 1 + strlen(kid) + 1 + 64 + 2 + 1;
    if (need > cap) return 0;
    uint8_t mac[32];
    ls_official_hmac(key, LS_OFFICIAL_KEY_LEN, "LS1B\n", 5, bundle, body, mac);
    size_t o = body;
    memcpy(bundle + o, tag, sizeof(tag) - 1);
    o += sizeof(tag) - 1;
    put_sig(kid, mac, bundle + o, cap - o);
    o += strlen(bundle + o);
    bundle[o++] = '"';
    bundle[o++] = '}';
    bundle[o] = 0;
    return o;
}
