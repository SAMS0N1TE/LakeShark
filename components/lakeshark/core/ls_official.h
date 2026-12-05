/* ls_official: is this an official LakeShark build, and its request signatures (main/ls_official.c).

   An official build carries a build key that lives only in the owner's private build inputs, outside
   this repository: the file named by LAKESHARK_BUILD_KEY_FILE, else ~/.lakeshark/build_key.txt
   (lines "kid=k1" and "key=<64 hex>"). main/ls_official_key.cmake turns it into a header in the build
   folder. A build without that file, which is every build from the public source, is a community
   build: it runs the same, and the online services that need an official build (hub.terminalbay.com:
   bug reports, LOCKER, CHAT; tiles.terminalbay.com) say so instead of being asked.

   The key is masked in the image, not hidden: anyone can read flash. The services treat it as a gate
   against builds from the source, and can retire a key id (BUILD_KEYS on the Workers). */
#pragma once
#include <stdbool.h>
#include <stddef.h>

#include "ls_official_core.h"

#ifdef __cplusplus
extern "C" {
#endif

#define LS_OFFICIAL_ONLY "official builds only"

bool ls_official_build(void);
const char *ls_official_kid(void);      /* "" in a community build */
/* X-LS-Sig for one request (see ls_official_core.h); body NULL with blen 0: no body ("-").
   False in a community build. */
bool ls_official_sign_request(const char *method, const char *path, const char *did,
                              const void *body, size_t blen, char *out, size_t cap);
/* ,"lssig":"..."} on a JSON bundle; returns the new length, 0 in a community build. */
size_t ls_official_sign_bundle(char *bundle, size_t n, size_t cap);
/* The version string that is signed and sent as X-LS-Ver. */
const char *ls_official_version(void);

#ifdef __cplusplus
}
#endif
