#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#endif
#include "ls_lap_sdr.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdatomic.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

ls_radio_err_t ls_lap_sdr_acquire(const char *id, uint64_t hz, uint32_t rate,
                                  ls_radio_session_t **session)
{
    const ls_radio_requirements_t req = {
        .required_caps = LS_RADIO_RX_IQ_U8, .min_hz = hz, .max_hz = hz,
        .sample_rate_hz = rate, .iq_format = LS_RADIO_IQ_FORMAT_U8_INTERLEAVED,
        .preferred_endpoint_id = id,
    };
    return ls_radio_acquire(LS_LAP_SDR_OWNER, &req, session);
}

ls_radio_err_t ls_lap_sdr_start_stream(ls_iq_control_t *control, ls_radio_session_t *session,
                                       uint64_t hz, uint32_t rate, uint32_t bw, int gain,
                                       ls_radio_iq_config_t *actual)
{
    const ls_radio_iq_config_t want = {
        .center_hz = hz, .sample_rate_hz = rate, .bandwidth_hz = bw,
        .gain_mode = gain == LAP_GAIN_AUTO ? LS_RADIO_GAIN_AUTO : LS_RADIO_GAIN_MANUAL,
        .gain_tenths_db = gain == LAP_GAIN_AUTO ? 0 : gain,
    };
    ls_radio_err_t e = control ? ls_iq_control_configure(control, session, &want, actual)
                               : ls_radio_iq_configure(session, &want, actual);
    return e == LS_RADIO_OK ? ls_radio_iq_start(session) : e;
}

int ls_lap_sdr_error(ls_radio_err_t e) {
    switch (e) {
    case LS_RADIO_ERR_BUSY: case LS_RADIO_ERR_EXISTS: return LAP_RX_EBUSY;
    case LS_RADIO_ERR_UNAVAILABLE: case LS_RADIO_ERR_DISCONNECTED: return LAP_RX_ENODEV;
    case LS_RADIO_ERR_UNSUPPORTED: return LAP_RX_EUNSUPPORTED;
    case LS_RADIO_ERR_INVALID: return LAP_RX_ERANGE;
    case LS_RADIO_ERR_NO_MEMORY: return LAP_RX_ENOMEM;
    default: return LAP_RX_EIO;
    }
}

#if !CONFIG_LS_LR2021_ONLY
#include "hackrf_radio.h"
#include "dsp/iq_dc.h"

/* Let the front end and channel filters settle before seeding the floor. */
#ifndef SDR_SETTLE_MS
#define SDR_SETTLE_MS 120u
#endif

typedef struct {
    float a, b, prev[2], out[2];
    int32_t dc[2];
} channel_t;

enum {
    GAIN_HOLD_MS = 400, GAIN_CLIP_DROP_TENTHS = 60, GAIN_CLIP_HOLD_US = 30000000,
    /* Keep a close sender from clipping again each time the hold ends. */
    GAIN_CLIP_CEIL_TENTHS = 30, GAIN_CLIP_MEMORY_US = 300000000
};

typedef struct {
    int settings[64], count, step;
    uint32_t weak_pairs;
    int64_t next_us, clip_hold_until_us, clip_memory_until_us;
    int clipped_setting;
    bool clipped;
} gain_control_t;

struct ls_lap_sdr_burst {
    ls_lap_burst_t *burst;
    const char *id;
    uint64_t hz;
    uint32_t rate, bw;
    int gain;
    atomic_int state;
    atomic_bool stop, exited;
    channel_t filter;
    gain_control_t agc;
    uint8_t raw[4096];
};

/* The HackRF's analog filter precedes its CIC. Set a baseband -3 dB edge
   at +/- bw/2 for narrower channels, including RTL direct sampling. */

static void channel_iq(channel_t *f, uint8_t *raw, size_t bytes)
{
    /* Both endpoints return offset binary. Sign-bit conversion is its own inverse. */
    ls_hackrf_iq_s8_to_u8(raw, bytes);
    int8_t *iq = (int8_t *)raw;
    if (f->a) {
        for (size_t i = 0; i < bytes; ++i) {
            unsigned k = i & 1u;
            float x = iq[i];
            float y = f->a * (x + f->prev[k]) + f->b * f->out[k];
            f->prev[k] = x;
            f->out[k] = y;
            iq[i] = y >= 127 ? 127 : y <= -128 ? -128 : (int8_t)y;
        }
    }
    int32_t di = f->dc[0], dq = f->dc[1];
    for (size_t i = 0; i < bytes; i += 2) {
        int32_t re = ls_iq_remove_dc(iq[i], &di);
        int32_t im = ls_iq_remove_dc(iq[i + 1], &dq);
        iq[i] = re > 127 ? 127 : re < -128 ? -128 : (int8_t)re;
        iq[i + 1] = im > 127 ? 127 : im < -128 ? -128 : (int8_t)im;
    }
    f->dc[0] = di;
    f->dc[1] = dq;
}

static int initial_gain(ls_lap_sdr_burst_t *s)
{
    if (s->gain != LAP_GAIN_AUTO) return s->gain;
    gain_control_t *g = &s->agc;
    if (ls_lap_burst_kind(s->burst) == LAP_RADIO_KIND_RTL) {
        g->count = ls_radio_endpoint_fe_gains(s->id, g->settings, 64);
        if (!g->count) {
            /* R82xx settings for endpoints without gain table readback. */
            static const int steps[] = {0, 77, 157, 229, 297, 364, 421, 480, 496};
            memcpy(g->settings, steps, sizeof(steps));
            g->count = sizeof(steps) / sizeof(steps[0]);
        }
        for (int i = 1; i < g->count; ++i)
            if (abs(g->settings[i] - 300) < abs(g->settings[g->step] - 300))
                g->step = i;
    } else {
        /* HackRF doubles these settings: 0..96 dB, below the RF amp threshold. */
        g->count = 17;
        for (int i = 0; i < g->count; ++i) g->settings[i] = 30 * i;
        g->step = 8; /* 48 dB total: LNA 24, VGA 24. */
    }
    return g->settings[g->step];
}

/* Inspect offset-binary rails before channel filtering and DC removal. */
static bool near_rail(const uint8_t *raw, size_t bytes)
{
    for (size_t i = 0; i < bytes; ++i)
        if (raw[i] <= 7 || raw[i] >= 248) return true;
    return false;
}

static int gain_adjust(ls_lap_sdr_burst_t *s, uint32_t pairs, bool clip, int64_t now)
{
    gain_control_t *g = &s->agc;
    uint32_t floor_q8;
    bool idle = ls_lap_burst_sdr_idle_floor(s->burst, &floor_q8);
    const uint32_t hold = s->rate * GAIN_HOLD_MS / 1000;
    if (clip) {
        int setting = g->settings[g->step];
        if (now >= g->clip_memory_until_us || setting < g->clipped_setting)
            g->clipped_setting = setting;
        g->clip_memory_until_us = now + GAIN_CLIP_MEMORY_US;
        if (g->step > 0) g->clipped = true;
        else g->clip_hold_until_us = now + GAIN_CLIP_HOLD_US;
    }
    /* Require a sustained idle floor below -36 dBFS before adding gain. */
    if (!idle || clip || floor_q8 >= 4 * 256) g->weak_pairs = 0;
    else if (g->weak_pairs < hold) g->weak_pairs += pairs;
    if (!idle || now < g->next_us) return 0;
    if (g->clipped) {
        int target = g->step - 1;
        while (target > 0 && g->settings[target] > g->settings[g->step] - GAIN_CLIP_DROP_TENTHS)
            --target;
        return target - g->step;
    }
    if (now < g->clip_hold_until_us || g->weak_pairs < hold || g->step + 1 >= g->count)
        return 0;
    if (now < g->clip_memory_until_us &&
        g->settings[g->step + 1] > g->clipped_setting - GAIN_CLIP_CEIL_TENTHS)
        return 0;
    return 1;
}

static ls_radio_err_t burst_stream(ls_lap_sdr_burst_t *s, ls_radio_session_t *session)
{
    ls_radio_iq_config_t got;
    ls_radio_err_t e = ls_lap_sdr_start_stream(NULL, session, s->hz, s->rate, s->bw, initial_gain(s), &got);
    if (e != LS_RADIO_OK) return e;
    if (got.sample_rate_hz != s->rate) return LS_RADIO_ERR_INVALID;
    channel_t *f = &s->filter;
    if (s->bw < s->rate) {
        float k = tanf(1.57079632679f * ((float)s->bw / s->rate));
        f->a = k / (1.0f + k);
        f->b = 1.0f - 2.0f * f->a;
    }
    uint32_t bw = got.bandwidth_hz && got.bandwidth_hz < s->bw ? got.bandwidth_hz : s->bw;
    ls_lap_burst_sdr_ready(s->burst, got.center_hz, bw,
                           s->gain == LAP_GAIN_AUTO ? LAP_GAIN_AUTO : got.gain_tenths_db);
    /* LISTENING waits for the first samples after the settle: a caller that
       sends as soon as the route is ready (DISSECT's HEAR check) would
       otherwise put its burst into the discarded samples and the floor. */
    ls_radio_iq_transport_t previous = {0};
    const uint32_t settle_pairs = s->rate * SDR_SETTLE_MS / 1000;
    uint32_t settle = settle_pairs;
    bool retrying = false, ready = false;
    int64_t yielded = esp_timer_get_time();
    s->agc.next_us = yielded + GAIN_HOLD_MS * 1000;
    while (!atomic_load(&s->stop)) {
        size_t bytes = 0;
        ls_radio_iq_read_receipt_t receipt;
        e = ls_radio_iq_read_observed(session, s->raw, sizeof(s->raw), 50, &bytes, &receipt);
        if (atomic_load(&s->stop)) break;
        /* HackRF reports a ring overflow as one I/O error and resumes on the
           next read. RTL exposes rejected transfers in its transport receipt. */
        bool gap = false;
        if (e == LS_RADIO_ERR_IO && !retrying) {
            gap = retrying = true;
            bytes = 0;
        } else if (e != LS_RADIO_OK && e != LS_RADIO_ERR_TIMEOUT) {
            return e;
        }
        if (receipt.transport.known) {
            const ls_radio_iq_transport_t *t = &receipt.transport;
            gap |= previous.known && (previous.epoch != t->epoch ||
                   previous.ring_rejected_bytes != t->ring_rejected_bytes ||
                   previous.transfer_error_events != t->transfer_error_events);
            previous = *t;
        }
        if (gap) {
            ls_lap_burst_gap(s->burst);
            f->prev[0] = f->prev[1] = f->out[0] = f->out[1] = 0;
        }
        if (bytes & 1u) return LS_RADIO_ERR_IO;
        int64_t now = receipt.read_finished_us;
        if (bytes) {
            retrying = false;
            size_t pairs = bytes / 2;
            size_t skip = pairs < settle ? pairs : settle;
            bool clip = s->gain == LAP_GAIN_AUTO && near_rail(s->raw + 2 * skip, bytes - 2 * skip);
            channel_iq(f, s->raw, bytes);
            settle -= skip;
            pairs -= skip;
            uint64_t span = pairs * UINT64_C(1000000) / s->rate;
            if (pairs && !ls_lap_burst_push(s->burst, (int8_t *)s->raw + 2 * skip, pairs,
                                           (uint64_t)now > span ? (uint64_t)now - span : 0))
                break;
            int adjust = pairs && s->gain == LAP_GAIN_AUTO ? gain_adjust(s, pairs, clip, now) : 0;
            if (adjust) {
                gain_control_t *g = &s->agc;
                atomic_store(&s->state, LAP_BURST_OPENING);
                g->step += adjust;
                int actual;
                e = ls_radio_iq_set_gain(session, LS_RADIO_GAIN_MANUAL, g->settings[g->step], &actual);
                if (e != LS_RADIO_OK) return e;
                g->clipped = false;
                g->weak_pairs = 0;
                int64_t changed_us = esp_timer_get_time();
                g->next_us = changed_us + GAIN_HOLD_MS * 1000;
                if (adjust < 0) g->clip_hold_until_us = changed_us + GAIN_CLIP_HOLD_US;
                ls_lap_burst_sdr_ready(s->burst, got.center_hz, bw, LAP_GAIN_AUTO);
                settle = settle_pairs;
                ready = false;
            } else if (pairs && !ready) {
                atomic_store(&s->state, LAP_BURST_LISTENING);
                ready = true;
            }
        }
        if (now - yielded >= 10000) {
            vTaskDelay(1);
            yielded = esp_timer_get_time();
        }
    }
    return LS_RADIO_OK;
}

static void burst_task(void *arg)
{
    ls_lap_sdr_burst_t *s = arg;
    ls_radio_session_t *session = NULL;
    ls_radio_err_t e = ls_lap_sdr_acquire(s->id, s->hz, s->rate, &session);
    if (e == LS_RADIO_OK) {
        e = burst_stream(s, session);
        ls_radio_release(session);
    }
    if (e != LS_RADIO_OK) atomic_store(&s->state, ls_lap_sdr_error(e));
    atomic_store(&s->exited, true);
    vTaskDelete(NULL);
}

int ls_lap_sdr_burst_start(ls_lap_sdr_burst_t **slot, ls_lap_burst_t *burst,
                           const lap_burst_config_t *cfg)
{
    if (*slot) return LAP_RX_EBUSY;
    ls_lap_sdr_burst_t *s = heap_caps_calloc(1, sizeof(*s), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s) return LAP_RX_ENOMEM;
    s->burst = burst;
    s->id = ls_lap_burst_kind(burst) == LAP_RADIO_KIND_RTL ? LS_RADIO_ENDPOINT_RTL_USB : LS_RADIO_ENDPOINT_HACKRF_USB;
    s->hz = cfg->center_hz;
    s->rate = cfg->rate_hz;
    s->bw = cfg->bandwidth_hz;
    s->gain = cfg->gain_tenths_db;
    atomic_init(&s->state, LAP_BURST_OPENING);
    atomic_init(&s->stop, false);
    atomic_init(&s->exited, false);
    if (xTaskCreatePinnedToCore(burst_task, "lap_burst_sdr", 4096, s, 4, NULL, 0) != pdPASS) {
        heap_caps_free(s);
        return LAP_RX_ENOMEM;
    }
    *slot = s;
    return 0;
}

int ls_lap_sdr_burst_poll(const ls_lap_sdr_burst_t *s)
{
    int state = atomic_load(&s->state);
    return state < 0 ? state : state == LAP_BURST_LISTENING ? 0 : LAP_RX_EAGAIN;
}

void ls_lap_sdr_burst_stop(ls_lap_sdr_burst_t **slot, ls_lap_burst_t *burst)
{
    ls_lap_sdr_burst_t *s = *slot;
    if (!s || s->burst != burst) return;
    atomic_store(&s->stop, true);
    while (!atomic_load(&s->exited)) vTaskDelay(1);
    heap_caps_free(s);
    *slot = NULL;
}
#endif
