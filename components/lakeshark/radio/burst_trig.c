#include "burst_trig.h"
#include "../dsp/spectrum.h"

#include <math.h>
#include <string.h>

int burst_trig_flat_tenths = 15;

static uint32_t ms_pairs(uint32_t rate, uint32_t ms)
{
    return (uint32_t)(((uint64_t)rate * ms + 999) / 1000);
}

size_t burst_trig_bytes(const burst_trig_config_t *c)
{
    if (c->rate < 1000 || c->rate > 20000000 || c->pre_ms > 50 ||
        c->hang_ms < 1 || c->hang_ms > 1000 || c->max_ms < 1 || c->max_ms > 2000)
        return 0;
    size_t bytes = 2u * (ms_pairs(c->rate, c->pre_ms) + ms_pairs(c->rate, c->max_ms) +
                         c->rate / 1000);
    if (c->spectral)
        bytes += _Alignof(spectrum_t) - 1 + sizeof(spectrum_t);
    return bytes;
}

bool burst_trig_init(burst_trig_t *t, const burst_trig_config_t *c, void *scratch,
                     size_t bytes, burst_trig_window_t window, burst_trig_emit_t emit,
                     void *ctx)
{
    size_t need = burst_trig_bytes(c);
    if (!need || bytes < need || !scratch || !emit ||
        c->trigger_tenths_db < 1 || c->trigger_tenths_db > 600)
        return false;
    *t = (burst_trig_t){
        .cfg = *c, .pre = scratch, .window = window, .emit = emit, .ctx = ctx,
        .pre_cap = ms_pairs(c->rate, c->pre_ms), .max_pairs = ms_pairs(c->rate, c->max_ms),
        .block_pairs = c->rate / 1000,
        .ratio_q8 = (uint32_t)lround(256 * pow(10, c->trigger_tenths_db / 100.0)),
    };
    t->max_rise_db = t->max_drop_db = t->max_flat_drop_db = -99.0f;
    t->iq = t->pre + 2 * t->pre_cap;
    t->block = t->iq + 2 * t->max_pairs;
    if (c->spectral) {
        const size_t align = _Alignof(spectrum_t);
        uintptr_t tail = (uintptr_t)(t->block + 2 * t->block_pairs);
        t->spectral = (spectrum_t *)((tail + align - 1) & ~(uintptr_t)(align - 1));
        t->spectral->ready = false;
        spectrum_context_init(t->spectral);
        t->spectral_bins = t->block_pairs >= SPEC_FFT_N ? SPEC_FFT_N : SPEC_FFT_N / 2;
        t->spectral_pairs = t->block_pairs < (unsigned)t->spectral_bins ?
                            (int)t->block_pairs : t->spectral_bins;
        /* For shorter frames, fit the Hann to the samples before zero padding. */
        if (t->spectral_pairs >= 3 && t->spectral_pairs < SPEC_FFT_N) {
            const int last = t->spectral_pairs - 1;
            for (int i = 0; i <= last; ++i)
                t->spectral->win[i] = t->spectral->win[i * (SPEC_FFT_N - 1) / last];
        }
    }
    return true;
}

int16_t burst_trig_dbfs(uint32_t power_q8)
{
    return power_q8 ? (int16_t)lroundf(100 * log10f(power_q8 / (256.0f * 128 * 128))) : -1200;
}

static bool clipped(const int8_t *iq, uint32_t pairs)
{
    for (uint32_t i = 0; i < 2 * pairs; ++i)
        if (iq[i] == INT8_MAX || iq[i] == INT8_MIN)
            return true;
    return false;
}

static void remember(burst_trig_t *t, const int8_t *iq, uint32_t n)
{
    if (!t->pre_cap)
        return;
    if (n >= t->pre_cap) {
        memcpy(t->pre, iq + 2 * (n - t->pre_cap), 2 * t->pre_cap);
        t->pre_at = 0;
        t->pre_used = t->pre_cap;
        return;
    }
    uint32_t first = t->pre_cap - t->pre_at;
    if (first > n)
        first = n;
    memcpy(t->pre + 2 * t->pre_at, iq, 2 * first);
    memcpy(t->pre, iq + 2 * first, 2 * (n - first));
    t->pre_at = (t->pre_at + n) % t->pre_cap;
    t->pre_used += n;
    if (t->pre_used > t->pre_cap)
        t->pre_used = t->pre_cap;
}

static void start(burst_trig_t *t, int tx, uint32_t block_pairs, uint32_t onset)
{
    /* Leave room for the trigger even if max_ms is shorter than pre_ms. */
    uint32_t n = t->max_pairs - block_pairs;
    if (n > t->pre_used)
        n = t->pre_used;
    if (n) {
        uint32_t at = (t->pre_at + t->pre_cap - n) % t->pre_cap;
        uint32_t first = t->pre_cap - at;
        if (first > n)
            first = n;
        memcpy(t->iq, t->pre + 2 * at, 2 * first);
        memcpy(t->iq + 2 * first, t->pre, 2 * (n - first));
    }
    uint64_t lead = (uint64_t)n * 1000000 / t->cfg.rate;
    t->event = (burst_trig_event_t){
        .start_us = lead < t->block_us ? t->block_us - lead : 0,
        .pairs = n, .trigger_pair = n, .tx = tx,
        .floor_tenths_dbfs = burst_trig_dbfs(t->floor_q8),
        .flags = clipped(t->iq, n) ? BURST_TRIG_CLIPPED : 0,
    };
    t->quiet = t->peak_q8 = 0;
    t->first_loud = n + onset;
    t->last_loud = t->first_loud;
    t->active = true;
}

static void finish(burst_trig_t *t, bool truncated)
{
    burst_trig_event_t *e = &t->event;
    t->active = false;
    if ((uint64_t)(t->last_loud - t->first_loud) * 1000000 <
        (uint64_t)t->cfg.min_us * t->cfg.rate) {
        ++t->ignored;
        return;
    }
    if (truncated)
        e->flags |= BURST_TRIG_TRUNCATED;
    e->peak_tenths_dbfs = burst_trig_dbfs(t->peak_q8);
    t->halted = !t->emit(t->ctx, e, t->iq);
}

static float median_bin(float *bins, int count)
{
    const int mid = count / 2;
    int lo = 0, hi = count - 1;
    /* Partition only the side containing the median to avoid a full sort. */
    while (lo < hi) {
        const float pivot = bins[lo + (hi - lo) / 2];
        int a = lo, b = hi;
        do {
            while (bins[a] < pivot)
                ++a;
            while (bins[b] > pivot)
                --b;
            if (a <= b) {
                float save = bins[a];
                bins[a++] = bins[b];
                bins[b--] = save;
            }
        } while (a <= b);
        if (mid <= b)
            hi = b;
        else if (mid >= a)
            lo = a;
        else
            break;
    }
    return bins[mid];
}

/* log2 to about 0.01: exponent plus a quadratic through the mantissa ends.
   Flatness only compares a block against its own baseline, so a small,
   steady bias cancels. */
static inline float quick_log2(float x)
{
    union { float f; uint32_t u; } v = { x };
    const int e = (int)((v.u >> 23) & 255) - 127;
    v.u = (v.u & 0x007FFFFFu) | 0x3F800000u;
    const float m = v.f;
    return (float)e + (-1.0f / 3.0f * m + 2.0f) * m - 5.0f / 3.0f;
}

static bool spectral_levels(burst_trig_t *t, float *ratio_db, float *median_db,
                            float *flat_db)
{
    spectrum_t *s = t->spectral;
    const int pairs = t->spectral_pairs, bins = t->spectral_bins;
    const int8_t *iq = t->block;
    int32_t si = 0, sq = 0;
    for (int i = 0; i < pairs; ++i) {
        si += iq[2 * i];
        sq += iq[2 * i + 1];
    }
    const float di = (float)si / pairs, dq = (float)sq / pairs;
    for (int i = 0; i < pairs; ++i) {
        s->re[i] = (iq[2 * i] - di) * s->win[i];
        s->im[i] = (iq[2 * i + 1] - dq) * s->win[i];
    }
    for (int i = pairs; i < bins; ++i)
        s->re[i] = s->im[i] = 0;
    spectrum_context_fft(s, bins);

    float peak = 0, sum = 0, logs = 0;
    /* Mean removal changes the DC bin, so leave it out of every statistic. */
    for (int i = 1; i < bins; ++i) {
        float power = s->re[i] * s->re[i] + s->im[i] * s->im[i] + 1e-9f;
        s->re[i] = power;
        sum += power;
        logs += quick_log2(power);
        if (power > peak)
            peak = power;
    }
    if (peak < 1e-6f)
        return false;
    /* Spectral flatness, geometric over arithmetic mean: about -2.5 dB for
       noise, lower for anything with shape. It sees a wide signal that fills
       half the span, where peak/median and the median barely move. */
    *flat_db = 3.0103f * (logs / (bins - 1) - quick_log2(sum / (bins - 1)));
    float median = median_bin(s->re + 1, bins - 1);
    if (median < 1e-12f)
        median = 1e-12f;
    *median_db = 10 * log10f(median);
    *ratio_db = 10 * log10f(peak) - *median_db;
    return true;
}

static void analyze(burst_trig_t *t)
{
    const uint32_t n = t->pending;
    const int8_t *iq = t->block;
    int32_t si = 0, sq = 0;
    uint32_t energy = 0;
    for (uint32_t i = 0; i < 2 * n; i += 2) {
        int32_t a = iq[i], b = iq[i + 1];
        si += a;
        sq += b;
        energy += a * a + b * b;
    }
    uint64_t variance = (uint64_t)energy * n - (int64_t)si * si - (int64_t)sq * sq;
    const uint32_t power = (uint32_t)(variance * 256 / ((uint64_t)n * n));
    t->level_q8 = power;
    if (power > t->top_q8)
        t->top_q8 = power;
    uint64_t trigger_q8 = (uint64_t)t->floor_q8 * t->ratio_q8 / 256;
    if (trigger_q8 < 4 * 256)
        trigger_q8 = 4 * 256;
    const bool power_loud = power > trigger_q8;
    const bool power_quiet = !power_loud && (power <= 4 * 256 || power <= 2 * t->floor_q8);
    bool spectral_loud = false, spectral_quiet = true, flat_loud = false;
    bool have_spectrum = false;
    float ratio_db = 0, median_db = 0, flat_db = 0;
    if (t->spectral && t->spectral_pairs >= 3) {
        if (n >= (unsigned)t->spectral_pairs) {
            float threshold = t->cfg.trigger_tenths_db * 0.1f;
            const float flat_threshold = burst_trig_flat_tenths * 0.1f;
            have_spectrum = spectral_levels(t, &ratio_db, &median_db, &flat_db);
            if (have_spectrum) {
                t->last_ratio_db = ratio_db;
                t->last_median_db = median_db;
                t->last_flat_db = flat_db;
            }
            if (have_spectrum && t->have_spectral_floor) {
                float rise = ratio_db - t->ratio_floor_db;
                float drop = t->median_floor_db - median_db;
                float flat_drop = t->flat_floor_db - flat_db;
                if (rise > t->max_rise_db) t->max_rise_db = rise;
                if (drop > t->max_drop_db) t->max_drop_db = drop;
                if (flat_drop > t->max_flat_drop_db) t->max_flat_drop_db = flat_drop;
                flat_loud = flat_threshold > 0 && flat_drop > flat_threshold;
                spectral_loud = rise > threshold || drop > threshold || flat_loud;
                spectral_quiet = rise <= threshold * 0.5f && drop <= threshold * 0.5f &&
                                 (flat_threshold <= 0 || flat_drop <= flat_threshold * 0.5f);
            }
        } else if (t->active) {
            /* A short final fragment cannot supply comparable bin statistics. */
            spectral_quiet = t->spectral_quiet;
        }
        t->spectral_quiet = spectral_quiet;
    }
    const bool loud = power_loud || spectral_loud;
    const bool quiet = power_quiet && spectral_quiet;
    if (have_spectrum && !t->active && (!t->have_floor || quiet)) {
        if (!t->have_spectral_floor) {
            t->ratio_floor_db = ratio_db;
            t->median_floor_db = median_db;
            t->flat_floor_db = flat_db;
            t->have_spectral_floor = true;
        } else {
            t->ratio_floor_db += 0.02f * (ratio_db - t->ratio_floor_db);
            t->median_floor_db += 0.02f * (median_db - t->median_floor_db);
            t->flat_floor_db += 0.02f * (flat_db - t->flat_floor_db);
        }
    }
    uint32_t onset = 0, end = n;
    if ((power_loud && !t->active && !t->suppress) ||
        (t->active && !power_quiet && spectral_quiet && t->cfg.min_us)) {
        /* Locate short pulses within the power block for min_us and TX tagging. */
        int32_t di = si / (int32_t)n, dq = sq / (int32_t)n;
        uint32_t threshold = 2 * t->floor_q8;
        if (threshold < 4 * 256)
            threshold = 4 * 256;
        uint32_t first = n, last = 0;
        for (uint32_t p = 0; p < n; ++p) {
            int32_t a = iq[2 * p] - di, b = iq[2 * p + 1] - dq;
            if ((uint32_t)(a * a + b * b) * 256 > threshold) {
                if (first == n)
                    first = p;
                last = p + 1;
            }
        }
        if (last) {
            onset = first;
            if (spectral_quiet)
                end = last;
        }
    }
    if (!t->have_floor) {
        t->floor_q8 = power;
        t->have_floor = true;
    } else if (!t->active) {
        if (loud && !t->suppress) {
            uint64_t at = t->block_us + (uint64_t)onset * 1000000 / t->cfg.rate;
            const int tx = t->window ? t->window(t->ctx, at) : 0;
            if (t->cfg.only_tx && !tx) {
                ++t->ignored;
                t->suppress = true;
            } else {
                if (power_loud) ++t->starts_power;
                else if (flat_loud) ++t->starts_flat;
                else ++t->starts_ratio;
                start(t, tx, n, onset);
            }
        } else if (!loud) {
            t->suppress = false;
            const unsigned weight = t->cfg.track_idle_drift ? 12 : (power < t->floor_q8 ? 30 : 2);
            t->floor_q8 = (t->floor_q8 * (100 - weight) + power * weight + 50) / 100;
        }
    }
    if (t->floor_q8 < t->cfg.floor_min_q8) t->floor_q8 = t->cfg.floor_min_q8;
    if (t->active) {
        burst_trig_event_t *e = &t->event;
        uint32_t keep = t->max_pairs - e->pairs;
        if (keep > n)
            keep = n;
        if (quiet) {
            unsigned hang = ms_pairs(t->cfg.rate, t->cfg.hang_ms);
            if (keep > hang - t->quiet)
                keep = hang - t->quiet;
            t->quiet += keep;
        } else {
            t->quiet = 0;
            uint32_t last = e->pairs + (end < keep ? end : keep);
            if (last > t->last_loud)
                t->last_loud = last;
        }
        memcpy(t->iq + 2 * e->pairs, iq, 2 * keep);
        e->pairs += keep;
        if (clipped(iq, keep))
            e->flags |= BURST_TRIG_CLIPPED;
        if (power > t->peak_q8)
            t->peak_q8 = power;
        if (e->pairs == t->max_pairs || t->quiet >= ms_pairs(t->cfg.rate, t->cfg.hang_ms)) {
            t->suppress = !quiet;
            finish(t, !quiet);
            if (!quiet && t->cfg.reseed_on_limit)
                t->have_floor = false; /* Seed from the next block, never the burst peak. */
        }
    }
    remember(t, iq, n);
    t->pending = 0;
}

void burst_trig_feed(burst_trig_t *t, const int8_t *iq, size_t pairs, uint64_t first_us)
{
    if (!t->clock_set) {
        t->clock_set = true;
        t->stream_us = first_us;
    }
    while (pairs && !t->halted) {
        if (!t->pending)
            t->block_us = t->stream_us + t->stream_pairs * 1000000 / t->cfg.rate;
        uint32_t take = t->block_pairs - t->pending;
        if (take > pairs)
            take = (uint32_t)pairs;
        memcpy(t->block + 2 * t->pending, iq, 2 * take);
        iq += 2 * take;
        pairs -= take;
        t->stream_pairs += take;
        t->pending += take;
        if (t->pending == t->block_pairs)
            analyze(t);
    }
}

void burst_trig_finish(burst_trig_t *t)
{
    if (t->pending && !t->halted)
        analyze(t);
    if (t->active)
        finish(t, !t->quiet);
}

void burst_trig_reset(burst_trig_t *t, bool keep_floor)
{
    t->active = t->suppress = t->clock_set = t->halted = false;
    t->pending = t->pre_at = t->pre_used = 0;
    t->stream_pairs = 0;
    if (!keep_floor) {
        t->have_floor = t->have_spectral_floor = false;
        t->floor_q8 = t->level_q8 = t->top_q8 = 0;
    }
}

void burst_trig_gap(burst_trig_t *t)
{
    if (t->active)
        t->event.flags |= BURST_TRIG_GAP;
    t->clock_set = false;
    t->pending = t->pre_at = t->pre_used = 0;
    t->stream_pairs = 0;
}
