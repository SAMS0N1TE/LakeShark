/* ls_official: see core/ls_official.h. ls_build_key.h is made in the build folder by
   ls_official_key.cmake; it is never in the source tree. */
#include "ls_official.h"
#include "ls_version.h"

#include <stdio.h>
#include <string.h>

#include "ls_build_key.h"

#if LS_BUILD_KEY_PRESENT
static void key(uint8_t out[LS_OFFICIAL_KEY_LEN])
{
    for (int i = 0; i < LS_OFFICIAL_KEY_LEN; i++) out[i] = s_t0[i] ^ s_t1[i];
}
#endif

bool ls_official_build(void) { return LS_BUILD_KEY_PRESENT != 0; }

const char *ls_official_kid(void)
{
#if LS_BUILD_KEY_PRESENT
    return LS_BUILD_KID;
#else
    return "";
#endif
}

const char *ls_official_version(void)
{
    ls_version_info_t v;
    ls_version_get(&v);
    return v.version ? v.version : "?";
}

bool ls_official_sign_request(const char *method, const char *path, const char *did,
                              const void *body, size_t blen, char *out, size_t cap)
{
#if LS_BUILD_KEY_PRESENT
    char bh[65] = "-";
    if (body && blen) ls_official_sha256_hex(body, blen, bh);
    uint8_t k[LS_OFFICIAL_KEY_LEN];
    key(k);
    const bool ok = ls_official_sign_request_with(k, LS_BUILD_KID, method, path, did, ls_official_version(), bh, out, cap);
    memset(k, 0, sizeof(k));
    return ok;
#else
    (void)method; (void)path; (void)did; (void)body; (void)blen;
    if (out && cap) out[0] = 0;
    return false;
#endif
}

size_t ls_official_sign_bundle(char *bundle, size_t n, size_t cap)
{
#if LS_BUILD_KEY_PRESENT
    uint8_t k[LS_OFFICIAL_KEY_LEN];
    key(k);
    const size_t r = ls_official_sign_bundle_with(k, LS_BUILD_KID, bundle, n, cap);
    memset(k, 0, sizeof(k));
    return r;
#else
    (void)bundle; (void)n; (void)cap;
    return 0;
#endif
}
