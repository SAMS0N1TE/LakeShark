#ifndef SIGID_CHANNEL_H
#define SIGID_CHANNEL_H
#include <stdatomic.h>
#include "esp_err.h"
#include "ls_tmach_ring.h"
#include "sigid.h"

/* Task context. Uses the full capture for both channel selection and ID.
   Narrow clips retain their native rate. A zero frequency searches the span. */
esp_err_t sigid_channel(const ls_tm_src_t *src, const void *raw, size_t pairs,
                        uint64_t hz, const atomic_bool *cancel, sigid_result_t *out);
esp_err_t sigid_classify_buffer(const int16_t *iq, size_t pairs, unsigned rate,
                                uint64_t hz, sigid_result_t *out);
#define SIGID_SITES_MAX 12
unsigned sigid_board_context(sigid_context_t *ctx, sigid_site_t *sites, unsigned cap) __attribute__((weak));
#endif
