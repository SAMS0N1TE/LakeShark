/* ls_official_core: the signing rules behind "official build" (see ls_official.h). Plain C,
   host-tested (bench/tests/test_ls_official_core.c); the Workers check the same strings
   (bench/workers/official_gate.js).

   Request: X-LS-Sig = "<kid>.<hex HMAC-SHA256(key, canon)>", X-LS-Ver = <version>, with
       canon = "LS1\n" METHOD "\n" PATH "\n" DID "\n" VERSION "\n" BODY
   PATH is the path without the query, BODY the hex SHA-256 of the request body, or "-" when
   there is none or it is streamed from a file. DID is the hub device id, "-" when there is none.

   Bundle (a report body, also when a person attaches it on the website): the JSON object
   ends with ,"lssig":"<kid>.<hex HMAC-SHA256(key, "LS1B\n" + every byte before ,"lssig")>"} */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LS_OFFICIAL_KEY_LEN 32
#define LS_OFFICIAL_KID_MAX 8          /* "k1" .. "k1234567" */
/* "<kid>.<64 hex>" and its NUL */
#define LS_OFFICIAL_SIG_MAX (LS_OFFICIAL_KID_MAX + 1 + 64 + 1)

void ls_official_hmac(const uint8_t *key, size_t klen, const void *a, size_t an, const void *b, size_t bn,
                      uint8_t out[32]);
void ls_official_sha256_hex(const void *p, size_t n, char out[65]);

/* "<kid>.<hex>" for a request; false when an argument is missing or out is too small. */
bool ls_official_sign_request_with(const uint8_t key[LS_OFFICIAL_KEY_LEN], const char *kid, const char *method,
                                   const char *path, const char *did, const char *version, const char *body_hex,
                                   char *out, size_t cap);
/* Appends ,"lssig":"..."} to a bundle that ends in '}' (trailing whitespace allowed). Returns the new
   length, or 0 when it does not end in '}' or will not fit in cap (the NUL counted). */
size_t ls_official_sign_bundle_with(const uint8_t key[LS_OFFICIAL_KEY_LEN], const char *kid, char *bundle,
                                    size_t n, size_t cap);

#ifdef __cplusplus
}
#endif
