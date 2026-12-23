/* What the RTL_TCP app shows of a client: what it asked for, how fast the
   stream runs, who has been here, and a look at the samples it is sent. One
   writer (the server task), any reader. */
#ifndef RTLTCP_WATCH_H
#define RTLTCP_WATCH_H

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "rtltcp_core.h"

#ifdef __cplusplus
extern "C" {
#endif

#define RTLTCP_LOG_N   24
#define RTLTCP_RATE_N  120
#define RTLTCP_VISIT_N 8
#define RTLTCP_FFT_N   512

/* Beside the protocol's own command numbers. `value` is the IPv4 address. */
#define RTLTCP_LOG_CAME   0xf1u
#define RTLTCP_LOG_LEFT   0xf2u
#define RTLTCP_LOG_TURNED 0xf3u

typedef struct {
    uint32_t at_s;
    uint32_t value;
    uint16_t times;      /* the same knob turned again within two seconds */
    uint8_t  id;
    uint8_t  act;        /* rtltcp_action_t */
} rtltcp_log_t;

typedef struct {
    uint32_t ip, at_s, secs;
    uint64_t bytes;
} rtltcp_visit_t;

/* A copy to draw from: newest first in log and visit, oldest first in rate. */
typedef struct {
    rtltcp_log_t   log[RTLTCP_LOG_N];
    rtltcp_visit_t visit[RTLTCP_VISIT_N];
    uint32_t       rate[RTLTCP_RATE_N];
    int            logs, visits, rates;
} rtltcp_seen_t;

typedef struct {
    atomic_uint    seq, iq_seq;
    atomic_bool    iq_wanted;
    rtltcp_log_t   log[RTLTCP_LOG_N];
    rtltcp_visit_t visit[RTLTCP_VISIT_N];
    uint32_t       rate[RTLTCP_RATE_N];
    uint32_t       logs, visits, rates;
    uint8_t        iq[RTLTCP_FFT_N * 2];
} rtltcp_watch_t;

void rtltcp_watch_log(rtltcp_watch_t *w, uint32_t now_s, uint8_t id, uint8_t act, uint32_t value);
void rtltcp_watch_rate(rtltcp_watch_t *w, uint32_t bytes_per_s);
void rtltcp_watch_visit(rtltcp_watch_t *w, uint32_t now_s, uint32_t ip, uint32_t secs, uint64_t bytes);
bool rtltcp_watch_read(const rtltcp_watch_t *w, rtltcp_seen_t *out);
/* The line a person reads, and false when the board did not do it. */
bool rtltcp_log_text(const rtltcp_log_t *e, char *out, size_t n);

/* Samples: the reader asks, the writer answers with the next block it sends. */
void rtltcp_watch_want(rtltcp_watch_t *w);
void rtltcp_watch_iq(rtltcp_watch_t *w, const uint8_t *iq, size_t bytes);
bool rtltcp_watch_take(rtltcp_watch_t *w, uint8_t out[RTLTCP_FFT_N * 2], uint32_t *seq);
/* dB below full scale, lowest frequency first. `work` holds 2 * RTLTCP_FFT_N floats. */
void rtltcp_spectrum(const uint8_t iq[RTLTCP_FFT_N * 2], float db[RTLTCP_FFT_N], float *work);

#ifdef __cplusplus
}
#endif
#endif
