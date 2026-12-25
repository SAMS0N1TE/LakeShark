/* The desk build's atlas for the home base: WARDRIVE's own, so the base takes
   syncs without WARDRIVE being opened. Where WARDRIVE is a firmware module it
   is loaded on the first ask. Overrides the weak ls_lsx_default_store in
   ls_lsx_svc.c. Not in the host bench: lssim's home base runs on test records. */

#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#endif
#include "../ls_lsx_svc.h"
#include "../ls_mod.h"
#include "../wardrive/wd_atlas.h"

#if defined(CONFIG_LS_APP_MODULES) && CONFIG_LS_APP_MODULES
/* Looked up each time: WARDRIVE may leave memory in between, and comes back. */
#define CALL(fn) ((__typeof__(&fn))LS_MOD_FN("wardrive", fn, true))
static bool atlas_here(void) { return CALL(wd_atlas_seq) && CALL(wd_atlas_delta) && CALL(wd_atlas_apply); }
#else
#define CALL(fn) (&fn)
static bool atlas_here(void) { return true; }
#endif

/* Only reached through ATLAS, which is handed out once the calls are there. */
static uint32_t a_seq(void *ctx)
{
    (void)ctx;
    __typeof__(&wd_atlas_seq) f = CALL(wd_atlas_seq);
    return f ? f() : 0;
}

static size_t a_delta(void *ctx, uint32_t since, uint8_t *out, size_t cap, uint32_t *next)
{
    (void)ctx;
    __typeof__(&wd_atlas_delta) f = CALL(wd_atlas_delta);
    return f ? f(since, out, cap, next) : 0;
}

static int a_apply(void *ctx, const uint8_t *buf, size_t len, uint32_t origin)
{
    (void)ctx;
    __typeof__(&wd_atlas_apply) f = CALL(wd_atlas_apply);
    return f ? f(buf, len, origin) : 0;
}

static const ls_lsx_store_t ATLAS = { NULL, a_seq, a_delta, a_apply };

const ls_lsx_store_t *ls_lsx_default_store(void) { return atlas_here() ? &ATLAS : NULL; }

/* Called from ls_desk_home.c so the linker brings this file in (a weak
   default alone would not pull it out of the archive). */
const ls_lsx_store_t *dk_home_store(void) { return &ATLAS; }
