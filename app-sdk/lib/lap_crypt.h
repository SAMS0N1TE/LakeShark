/* Hashes and ciphers for apps: SHA-256, HMAC, AES-128 and AES-256, base64.
   Plain C inside the app: it runs on every firmware and needs no permission.
   A radio's keys come from the person or from lap_load; for random bytes use
   lap_random. */
#ifndef LAP_CRYPT_H
#define LAP_CRYPT_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* SHA-256: a file or a download in pieces, or all at once. */
typedef struct { uint32_t s[8]; uint64_t bytes; uint8_t block[64]; } lap_sha256_t;
void lap_sha256_begin(lap_sha256_t *h);
void lap_sha256_add(lap_sha256_t *h, const void *data, size_t n);
void lap_sha256_end(lap_sha256_t *h, uint8_t out[32]);
void lap_sha256(const void *data, size_t n, uint8_t out[32]);
void lap_hmac_sha256(const void *key, size_t key_len, const void *data, size_t n, uint8_t out[32]);
/* Compares every byte whatever it finds: for tags and passwords. */
bool lap_same(const void *a, const void *b, size_t n);

/* AES. The key is 16 or 32 bytes; anything else returns false. in and out may be the same. */
typedef struct { uint8_t rk[240]; int rounds; } lap_aes_t;
bool lap_aes_key(lap_aes_t *a, const uint8_t *key, size_t len);
void lap_aes_encrypt(const lap_aes_t *a, const uint8_t in[16], uint8_t out[16]);
void lap_aes_decrypt(const lap_aes_t *a, const uint8_t in[16], uint8_t out[16]);
/* Counter mode, the same call both ways. iv is the first counter block and
   moves on, so the next call goes on where this one stopped as long as n was
   a multiple of 16. Never use a key and an iv twice for different text. */
void lap_aes_ctr(const lap_aes_t *a, uint8_t iv[16], uint8_t *buf, size_t n);
/* CCM: hidden and sealed. nonce is 13 bytes and used once per key; the tag has
   tag_len bytes (4 to 16, even); aad is read but not hidden, or NULL, 0. open returns
   false and clears out when a single bit was changed. out may be in. */
bool lap_ccm_seal(const uint8_t *key, size_t key_len, const uint8_t nonce[13], int tag_len,
                  const uint8_t *aad, size_t aad_len, const uint8_t *in, size_t n, uint8_t *out, uint8_t *tag);
bool lap_ccm_open(const uint8_t *key, size_t key_len, const uint8_t nonce[13], int tag_len,
                  const uint8_t *aad, size_t aad_len, const uint8_t *in, size_t n, uint8_t *out, const uint8_t *tag);

/* Base64. decode takes the standard and the web alphabet, with or without =;
   it returns the bytes, -1 for a wrong letter or too little room. encode
   returns the letters written, -1 when cap is too small (4 for every 3 bytes, and 1). */
int lap_b64_decode(const char *in, void *out, size_t cap);
int lap_b64_encode(const void *in, size_t n, char *out, size_t cap);
#endif
