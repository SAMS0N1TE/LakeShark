/* See rtltcp_watch.h. */
#include "rtltcp_watch.h"

#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

/* The number is odd while the writer is inside; a reader that saw it move
   throws its copy away. */
static void open_(atomic_uint *q) { atomic_fetch_add_explicit(q, 1, memory_order_relaxed); atomic_thread_fence(memory_order_release); }
static void shut_(atomic_uint *q) { atomic_fetch_add_explicit(q, 1, memory_order_release); }

void rtltcp_watch_log(rtltcp_watch_t *w, uint32_t now_s, uint8_t id, uint8_t act, uint32_t value)
{
    rtltcp_log_t *e = w->logs ? &w->log[(w->logs - 1) % RTLTCP_LOG_N] : NULL;
    open_(&w->seq);
    if (e && id < RTLTCP_LOG_CAME && e->id == id && e->act == act && now_s - e->at_s <= 2) {
        if (e->times < UINT16_MAX) e->times++;
    } else {
        e = &w->log[w->logs % RTLTCP_LOG_N];
        w->logs++;
        e->times = 1;
    }
    e->at_s = now_s; e->id = id; e->act = act; e->value = value;
    shut_(&w->seq);
}

void rtltcp_watch_rate(rtltcp_watch_t *w, uint32_t bytes_per_s)
{
    open_(&w->seq);
    w->rate[w->rates++ % RTLTCP_RATE_N] = bytes_per_s;
    shut_(&w->seq);
}

void rtltcp_watch_visit(rtltcp_watch_t *w, uint32_t now_s, uint32_t ip, uint32_t secs, uint64_t bytes)
{
    open_(&w->seq);
    /* One line a client: its visits add up. */
    int k = -1;
    const uint32_t have = w->visits < RTLTCP_VISIT_N ? w->visits : RTLTCP_VISIT_N;
    for (uint32_t i = 0; i < have; i++) if (w->visit[i].ip == ip) k = (int)i;
    rtltcp_visit_t v = { .ip = ip };
    if (k >= 0) v = w->visit[k];
    else if (have < RTLTCP_VISIT_N) k = (int)w->visits++;
    else k = RTLTCP_VISIT_N - 1;
    v.at_s = now_s; v.secs += secs; v.bytes += bytes;
    memmove(&w->visit[1], &w->visit[0], (size_t)k * sizeof(v));
    w->visit[0] = v;
    shut_(&w->seq);
}

bool rtltcp_watch_read(const rtltcp_watch_t *w, rtltcp_seen_t *out)
{
    for (int tries = 0; tries < 8; tries++) {
        const unsigned q = atomic_load_explicit(&w->seq, memory_order_acquire);
        if (q & 1) continue;
        const uint32_t logs = w->logs, rates = w->rates;
        out->logs = (int)(logs < RTLTCP_LOG_N ? logs : RTLTCP_LOG_N);
        out->rates = (int)(rates < RTLTCP_RATE_N ? rates : RTLTCP_RATE_N);
        out->visits = (int)(w->visits < RTLTCP_VISIT_N ? w->visits : RTLTCP_VISIT_N);
        for (int i = 0; i < out->logs; i++) out->log[i] = w->log[(logs - 1 - (uint32_t)i) % RTLTCP_LOG_N];
        for (int i = 0; i < out->rates; i++) out->rate[i] = w->rate[(rates - (uint32_t)out->rates + (uint32_t)i) % RTLTCP_RATE_N];
        memcpy(out->visit, w->visit, sizeof(out->visit));
        atomic_thread_fence(memory_order_acquire);
        if (atomic_load_explicit(&w->seq, memory_order_relaxed) == q) return true;
    }
    return false;
}

static void hz_text(char *out, size_t n, uint32_t hz)
{
    snprintf(out, n, "%" PRIu32 ".%04" PRIu32 " MHz", hz / 1000000u, hz / 100u % 10000u);
}

bool rtltcp_log_text(const rtltcp_log_t *e, char *out, size_t n)
{
    char v[32];
    const int32_t sv = (int32_t)e->value;
    switch (e->id) {
    case RTLTCP_SET_FREQUENCY: hz_text(v, sizeof(v), e->value); snprintf(out, n, "TUNE %s", v); break;
    case RTLTCP_SET_SAMPLE_RATE: snprintf(out, n, "RATE %" PRIu32 ".%03" PRIu32 " MS/s", e->value / 1000000u, e->value / 1000u % 1000u); break;
    case RTLTCP_SET_GAIN_MODE: snprintf(out, n, "GAIN %s", e->value ? "by hand" : "automatic"); break;
    case RTLTCP_SET_GAIN: snprintf(out, n, "GAIN %s%d.%d dB", sv < 0 ? "-" : "", (int)(sv < 0 ? -sv : sv) / 10, (int)(sv < 0 ? -sv : sv) % 10); break;
    case RTLTCP_SET_GAIN_INDEX: snprintf(out, n, "GAIN step %" PRIu32, e->value); break;
    case RTLTCP_SET_PPM: snprintf(out, n, "CRYSTAL %+d ppm", (int)sv); break;
    case RTLTCP_SET_AGC_MODE: snprintf(out, n, "DIGITAL AGC %s", e->value ? "on" : "off"); break;
    case RTLTCP_SET_DIRECT_SAMPLING: snprintf(out, n, "DIRECT SAMPLING %s", e->value ? "on" : "off"); break;
    case RTLTCP_SET_OFFSET_TUNING: snprintf(out, n, "OFFSET TUNING %s", e->value ? "on" : "off"); break;
    case RTLTCP_SET_BIAS_TEE: snprintf(out, n, "ANTENNA POWER %s", e->value ? "on" : "off"); break;
    case RTLTCP_SET_TEST_MODE: snprintf(out, n, "TEST COUNTER %s", e->value ? "on" : "off"); break;
    case RTLTCP_LOG_CAME: case RTLTCP_LOG_LEFT: case RTLTCP_LOG_TURNED:
        snprintf(out, n, "%s %u.%u.%u.%u", e->id == RTLTCP_LOG_CAME ? "JOINED" : e->id == RTLTCP_LOG_LEFT ? "LEFT" : "TURNED AWAY",
                 (unsigned)(e->value & 255u), (unsigned)(e->value >> 8 & 255u), (unsigned)(e->value >> 16 & 255u), (unsigned)(e->value >> 24));
        return e->id != RTLTCP_LOG_TURNED;
    default: snprintf(out, n, "COMMAND %02x %" PRIu32, e->id, e->value); break;
    }
    return e->act != RTLTCP_ACT_REFUSED && e->act != RTLTCP_ACT_IGNORED;
}

void rtltcp_watch_want(rtltcp_watch_t *w) { atomic_store_explicit(&w->iq_wanted, true, memory_order_relaxed); }

void rtltcp_watch_iq(rtltcp_watch_t *w, const uint8_t *iq, size_t bytes)
{
    if (bytes < sizeof(w->iq) || !atomic_exchange_explicit(&w->iq_wanted, false, memory_order_relaxed)) return;
    open_(&w->iq_seq);
    memcpy(w->iq, iq, sizeof(w->iq));
    shut_(&w->iq_seq);
}

bool rtltcp_watch_take(rtltcp_watch_t *w, uint8_t out[RTLTCP_FFT_N * 2], uint32_t *seq)
{
    const unsigned q = atomic_load_explicit(&w->iq_seq, memory_order_acquire);
    if ((q & 1) || q == *seq) return false;
    memcpy(out, w->iq, sizeof(w->iq));
    atomic_thread_fence(memory_order_acquire);
    if (atomic_load_explicit(&w->iq_seq, memory_order_relaxed) != q) return false;
    *seq = q;
    return true;
}

void rtltcp_spectrum(const uint8_t iq[RTLTCP_FFT_N * 2], float db[RTLTCP_FFT_N], float *x)
{
    enum { N = RTLTCP_FFT_N };
    const float step = 6.2831853f / N;
    for (int i = 0, j = 0; i < N; i++) {
        /* A Hann window, and every other sample turned over so the middle
           of the band lands in the middle of the row. Zero is 127.5, not
           the block's average: taking that off would put a false carrier in
           the middle whenever a strong one sits to a side, and hide a real
           one that is tuned dead on. */
        const float win = (i & 1 ? -1.0f : 1.0f) * (0.5f - 0.5f * cosf(step * i)) / (127.5f * N * 0.5f);
        x[2 * j] = (iq[2 * i] - 127.5f) * win;
        x[2 * j + 1] = (iq[2 * i + 1] - 127.5f) * win;
        int bit = N >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j |= bit;
    }
    for (int len = 2; len <= N; len <<= 1) {
        const float cs = cosf(6.2831853f / len), sn = -sinf(6.2831853f / len);
        for (int at = 0; at < N; at += len) {
            float wr = 1, wi = 0;
            for (int k = 0; k < len / 2; k++) {
                float *a = &x[2 * (at + k)], *b = &x[2 * (at + k + len / 2)];
                const float tr = b[0] * wr - b[1] * wi, ti = b[0] * wi + b[1] * wr;
                b[0] = a[0] - tr; b[1] = a[1] - ti;
                a[0] += tr; a[1] += ti;
                const float nr = wr * cs - wi * sn;
                wi = wr * sn + wi * cs;
                wr = nr;
            }
        }
    }
    for (int i = 0; i < N; i++) db[i] = 10.0f * log10f(x[2 * i] * x[2 * i] + x[2 * i + 1] * x[2 * i + 1] + 1e-12f);
}
