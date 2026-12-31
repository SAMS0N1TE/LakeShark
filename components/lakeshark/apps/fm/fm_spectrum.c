#include "fm_spectrum.h"
#include "spectrum.h"
#include "esp_attr.h"
#include <string.h>
#include <math.h>

static EXT_RAM_BSS_ATTR float s_work[FM_SPECTRUM_BINS];
static EXT_RAM_BSS_ATTR float s_bins[FM_SPECTRUM_BINS];
static bool s_enabled;
static uint32_t s_epoch, s_published_epoch, s_lock;
static fm_spectrum_snapshot_t s_meta;

/* Zoom: a closer look from the I/Q (spectrum.h), whole in one block. The
   same tables serve P25's: one dongle, one of the two receivers. */
_Static_assert(FM_SPECTRUM_BINS == SPEC_FFT_N, "a bin of the transform to a point");
static unsigned s_zoom = 1;
static uint32_t s_view_hz;
bool fm_spectrum_zoom(unsigned factor, uint32_t view_hz)
{
    if (!spectrum_zoom_ok(factor)) return false;
    __atomic_store_n(&s_view_hz, factor > 1 ? view_hz : 0, __ATOMIC_RELEASE);
    __atomic_store_n(&s_zoom, factor, __ATOMIC_RELEASE);
    fm_spectrum_invalidate();
    return true;
}
unsigned fm_spectrum_zoom_factor(void) { return __atomic_load_n(&s_zoom, __ATOMIC_ACQUIRE); }

/* One frame into out[FM_SPECTRUM_BINS] as dBFS. False when the block is too
   short for this factor. */
static bool zoom_frame(const uint8_t *iq, int len, unsigned zoom, int32_t offset_hz,
                       uint32_t rate, float *out)
{
    spectrum_zoom_t *z = &spectrum_zoom_dongle;
    if (zoom > 1) {
        if (!spectrum_zoom_begin(z, zoom, offset_hz, rate, len / 2)) return false;
        (void)spectrum_zoom_u8(z, iq, len / 2);
        spectrum_zoom_read(z, out);
        return true;
    }
    if (len < 2 * SPEC_FFT_N) return false;
    if (!z->fft.ready) spectrum_context_init(&z->fft);
    spectrum_context_reset(&z->fft);
    /* Without the receiver's bias. The demodulator still gets it. */
    int sum_i = 0, sum_q = 0;
    for (int n = 0; n < SPEC_FFT_N; ++n) { sum_i += iq[2 * n]; sum_q += iq[2 * n + 1]; }
    const float dc_i = (float)sum_i / SPEC_FFT_N, dc_q = (float)sum_q / SPEC_FFT_N;
    for (int n = 0; n < SPEC_FFT_N; ++n) {
        const float w = z->fft.win[n] * (1.0f / 127.5f);
        z->fft.re[n] = ((float)iq[2 * n] - dc_i) * w; z->fft.im[n] = ((float)iq[2 * n + 1] - dc_q) * w;
    }
    spectrum_context_accum(&z->fft);
    return spectrum_context_read_db(&z->fft, out, FM_SPECTRUM_BINS);
}

void fm_spectrum_enable(bool enabled)
{
    if (__atomic_exchange_n(&s_enabled, enabled, __ATOMIC_ACQ_REL) != enabled)
        fm_spectrum_invalidate();
}

void fm_spectrum_invalidate(void)
{
    __atomic_add_fetch(&s_epoch, 1, __ATOMIC_ACQ_REL);
}

/* The FM receive worker is the only writer and owns the shared FFT. */
void fm_spectrum_feed(const uint8_t *iq, int len, uint32_t center_hz,
                      uint32_t span_hz, uint32_t now_ms)
{
    if (!__atomic_load_n(&s_enabled, __ATOMIC_ACQUIRE) || !iq ||
        len < SPEC_FFT_N * 2 || !center_hz || !span_hz) return;
    const uint32_t epoch = __atomic_load_n(&s_epoch, __ATOMIC_ACQUIRE);
    if (s_meta.sequence && s_published_epoch == epoch &&
        s_meta.center_hz == center_hz && s_meta.span_hz == span_hz &&
        (uint32_t)(now_ms - s_meta.captured_ms) < FM_SPECTRUM_PERIOD_MS) return;
    const unsigned zoom = __atomic_load_n(&s_zoom, __ATOMIC_ACQUIRE);
    if (zoom > 1) {
        /* A view the span cannot hold, after a retune, goes back to centre. */
        const int32_t off = spectrum_zoom_offset(zoom, center_hz, span_hz, __atomic_load_n(&s_view_hz, __ATOMIC_ACQUIRE));
        if (!zoom_frame(iq, len, zoom, off, span_hz, s_work)) return;
        center_hz = (uint32_t)((int64_t)center_hz + off);
        span_hz /= zoom;
    } else {
        if (!zoom_frame(iq,len,1,0,span_hz,s_work)) return;
    }
    for (int i = 0; i < FM_SPECTRUM_BINS; ++i) {
        float v = (s_work[i] - FM_SPECTRUM_FLOOR_DB) /
                  (FM_SPECTRUM_TOP_DB - FM_SPECTRUM_FLOOR_DB);
        s_work[i] = v < 0 ? 0 : v > 1 ? 1 : v;
    }
    __atomic_add_fetch(&s_lock, 1, __ATOMIC_ACQ_REL);
    memcpy(s_bins, s_work, sizeof(s_bins));
    s_meta.center_hz = center_hz;
    s_meta.span_hz = span_hz;
    s_meta.captured_ms = now_ms;
    ++s_meta.sequence;
    s_published_epoch = epoch;
    __atomic_add_fetch(&s_lock, 1, __ATOMIC_RELEASE);
}

bool fm_spectrum_read(float *bins, int n, uint32_t now_ms,
                      fm_spectrum_snapshot_t *snapshot)
{
    if (!bins || n != FM_SPECTRUM_BINS ||
        !__atomic_load_n(&s_enabled, __ATOMIC_ACQUIRE)) return false;
    const uint32_t epoch = __atomic_load_n(&s_epoch, __ATOMIC_ACQUIRE);
    for (int attempt = 0; attempt < 3; ++attempt) {
        const uint32_t before = __atomic_load_n(&s_lock, __ATOMIC_ACQUIRE);
        if (before & 1) continue;
        fm_spectrum_snapshot_t meta = s_meta;
        const uint32_t published = s_published_epoch;
        memcpy(bins, s_bins, sizeof(s_bins));
        const uint32_t after = __atomic_load_n(&s_lock, __ATOMIC_ACQUIRE);
        if (before != after || (after & 1)) continue;
        if (!meta.sequence || published != epoch ||
            (uint32_t)(now_ms - meta.captured_ms) > 500) return false;
        if (snapshot) *snapshot = meta;
        return true;
    }
    return false;
}
