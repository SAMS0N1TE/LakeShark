#ifndef LS_SIGID_LIVE_H
#define LS_SIGID_LIVE_H
#include "esp_err.h"
#include "ls_tmach_ring.h"
#include "sigid.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef struct ls_sigid_job ls_sigid_job_t;
/* LS_TM_RADIO_NONE follows the latest receiver. Zero Hz searches the span.
   Only the LR view may request a direct capture when all streams are idle. */
esp_err_t ls_sigid_start(unsigned radio, uint64_t hz, unsigned ms, bool direct_lr,
                         ls_sigid_job_t **job);
/* One caller owns the handle. A completed poll or cancel releases it. */
bool ls_sigid_poll(ls_sigid_job_t **job, sigid_result_t *out, esp_err_t *err);
void ls_sigid_cancel(ls_sigid_job_t **job);
const char *ls_sigid_reason(esp_err_t err);

/* The receiver callback supplies NULL at a gap or stop. */
void ls_sigid_tap(const ls_tm_src_t *src, const void *iq, size_t bytes, int64_t now);
#ifdef __cplusplus
}
#endif
#endif
