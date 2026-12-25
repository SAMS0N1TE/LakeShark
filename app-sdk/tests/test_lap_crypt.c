/* lap_crypt against the published vectors, then random lengths split at random
   places and round trips. test_lap_crypt.py compares SHA-256, HMAC and base64
   with Python's. */
#include "lap_crypt.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int checks, bad;
#define OK(x) do { checks++; if (!(x)) { bad++; printf("line %d: %s\n", __LINE__, #x); } } while (0)
static size_t hex(const char *s, uint8_t *o) { size_t n = 0; for (; s[2 * n]; n++) { unsigned v; sscanf(s + 2 * n, "%2x", &v); o[n] = (uint8_t)v; } return n; }
static bool is(const uint8_t *p, const char *h) { uint8_t w[256]; const size_t n = hex(h, w); return !memcmp(p, w, n); }

static void block(const char *key, const char *plain, const char *cipher)      /* FIPS 197, appendix C */
{
    uint8_t k[32], p[16], o[16];
    lap_aes_t a;
    const size_t n = hex(key, k);
    hex(plain, p);
    OK(lap_aes_key(&a, k, n));
    lap_aes_encrypt(&a, p, o); OK(is(o, cipher));
    lap_aes_decrypt(&a, o, o); OK(!memcmp(o, p, 16));
}

int main(int argc, char **argv)
{
    static uint8_t buf[70000], two[70000], out[96];
    if (argc > 2) {                                 /* sha|hmac|b64 file [key]: for the comparison with Python */
        FILE *f = fopen(argv[2], "rb");
        const size_t n = f ? fread(buf, 1, sizeof(buf), f) : 0;
        if (!f) return 2;
        fclose(f);
        if (!strcmp(argv[1], "b64")) { static char t[100000]; printf("%d %s\n", lap_b64_encode(buf, n, t, sizeof(t)), t); return 0; }
        if (!strcmp(argv[1], "sha")) lap_sha256(buf, n, out); else lap_hmac_sha256(argv[3], strlen(argv[3]), buf, n, out);
        for (int i = 0; i < 32; i++) printf("%02x", out[i]);
        return puts("") < 0;
    }
    lap_sha256("abc", 3, out); OK(is(out, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
    lap_sha256(NULL, 0, out); OK(is(out, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
    lap_sha256("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq", 56, out);
    OK(is(out, "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"));
    lap_hmac_sha256("Jefe", 4, "what do ya want for nothing?", 28, out);        /* RFC 4231, case 2 */
    OK(is(out, "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843"));
    block("000102030405060708090a0b0c0d0e0f", "00112233445566778899aabbccddeeff", "69c4e0d86a7b0430d8cdb78070b4c55a");
    block("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f", "00112233445566778899aabbccddeeff", "8ea2b7ca516745bfeafc49904b496089");
    lap_aes_t a;
    OK(!lap_aes_key(&a, buf, 0) && !lap_aes_key(&a, buf, 24) && !lap_aes_key(&a, buf, 31));

    uint8_t k[32], iv[16], iv0[16], text[64];                   /* SP 800-38A, F.5.1 */
    hex("2b7e151628aed2a6abf7158809cf4f3c", k); hex("f0f1f2f3f4f5f6f7f8f9fafbfcfdfeff", iv0);
    const size_t tn = hex("6bc1bee22e409f96e93d7e117393172aae2d8a571e03ac9c9eb76fac45af8e51", text);
    lap_aes_key(&a, k, 16);
    memcpy(iv, iv0, 16); memcpy(buf, text, tn); lap_aes_ctr(&a, iv, buf, tn);
    OK(is(buf, "874d6191b620e3261bef6864990db6ce9806f66b7970fdff8617187bb9fffdff"));
    memcpy(iv, iv0, 16); memcpy(two, text, tn); lap_aes_ctr(&a, iv, two, 16); lap_aes_ctr(&a, iv, two + 16, tn - 16);
    OK(!memcmp(buf, two, tn));                                  /* in two goes */

    uint8_t nonce[13], aad[8], in[32], tag[16];                 /* RFC 3610, packet vector 1 */
    hex("c0c1c2c3c4c5c6c7c8c9cacbcccdcecf", k); hex("00000003020100a0a1a2a3a4a5", nonce); hex("0001020304050607", aad);
    const size_t n = hex("08090a0b0c0d0e0f101112131415161718191a1b1c1d1e", in);
    OK(lap_ccm_seal(k, 16, nonce, 8, aad, 8, in, n, out, tag));
    OK(is(out, "588c979a61c663d2f066d0c2c0f989806d5f6b61dac384") && is(tag, "17e8d12cfdf926e0"));
    OK(lap_ccm_open(k, 16, nonce, 8, aad, 8, out, n, two, tag) && !memcmp(two, in, n));
    for (size_t i = 0; i < n * 8; i += 7) {
        memcpy(buf, out, n); buf[i / 8] ^= (uint8_t)(1 << i % 8);
        OK(!lap_ccm_open(k, 16, nonce, 8, aad, 8, buf, n, two, tag) && !two[0] && !two[n - 1]);
    }
    aad[3] ^= 1; OK(!lap_ccm_open(k, 16, nonce, 8, aad, 8, out, n, two, tag)); aad[3] ^= 1;
    OK(!lap_ccm_seal(k, 16, nonce, 7, NULL, 0, in, n, two, tag) && !lap_ccm_seal(k, 20, nonce, 8, NULL, 0, in, n, two, tag));

    srand(7);
    for (int t = 0; t < 400; t++) {
        const size_t len = (size_t)rand() % 3000;
        uint8_t whole[32], parts[32];
        for (size_t i = 0; i < len; i++) buf[i] = (uint8_t)rand();
        for (int i = 0; i < 32; i++) k[i] = (uint8_t)rand();
        for (int i = 0; i < 16; i++) iv0[i] = i > 12 ? 0xFF : (uint8_t)rand();
        lap_sha256(buf, len, whole);
        lap_sha256_t h;
        lap_sha256_begin(&h);
        for (size_t at = 0; at < len;) { size_t m = (size_t)rand() % 150; if (m > len - at) m = len - at; lap_sha256_add(&h, buf + at, m); at += m; }
        lap_sha256_end(&h, parts);
        OK(lap_same(whole, parts, 32));
        lap_aes_key(&a, k, t & 1 ? 16 : 32);
        memcpy(two, buf, len);
        memcpy(iv, iv0, 16); lap_aes_ctr(&a, iv, two, len);
        memcpy(iv, iv0, 16); lap_aes_ctr(&a, iv, two, len);
        OK(!memcmp(two, buf, len));
        OK(lap_ccm_seal(k, 32, nonce, 4 + 2 * (t % 7), buf, (size_t)t, buf, len, two, tag) &&
           lap_ccm_open(k, 32, nonce, 4 + 2 * (t % 7), buf, (size_t)t, two, len, two, tag) && !memcmp(two, buf, len));
        static char b64[5000];
        const int e = lap_b64_encode(buf, len, b64, sizeof(b64));
        OK(e == (int)((len + 2) / 3 * 4) && lap_b64_decode(b64, two, len) == (int)len && !memcmp(two, buf, len));
        if (len) OK(lap_b64_decode(b64, two, len - 1) == -1 && lap_b64_encode(buf, len, b64, (size_t)e) == -1 && !b64[0]);
    }
    OK(lap_b64_decode("-_8", two, 9) == 2 && two[0] == 0xFB && two[1] == 0xFF);
    OK(lap_b64_decode("ab!d", two, 9) == -1 && lap_b64_decode("abcde", two, 9) == -1 && lap_b64_decode("", two, 9) == 0);
    printf("%d checks, %d failed\n", checks, bad);
    return bad != 0;
}
