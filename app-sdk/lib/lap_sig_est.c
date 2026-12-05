#include "lap_sig_private.h"
#include <stdlib.h>

typedef struct { uint32_t pos, start; bool active; } lap_sig_segments_t;
typedef struct { uint32_t start, end; } lap_sig_segment_t;

static uint32_t lap_sig_noise_chunk(uint32_t n)
{
    return n >= 100 ? n / 100 : 1;
}

/* Tag missing FIFO samples in scratch without changing the capture timeline. */
static void lap_sig_mark_gaps(const int8_t *iq, uint32_t n, uint32_t rate, int16_t *v)
{
    uint32_t i = 0;
    while (i < n) {
        if (lap_sig_power(iq, i)) { ++i; continue; }
        uint32_t start = i++;
        while (i < n && !lap_sig_power(iq, i)) ++i;
        if (i - start > rate / 5000u)
            for (uint32_t j = start; j < i; ++j) v[j] = LAP_SIG_NOISE;
    }
}

/* AutoInterpretation.detect_noise_level: full chunks counted from the end. */
static uint32_t lap_sig_noise(const int8_t *iq, uint32_t n, const int16_t *mask, void *scratch)
{
    if (n <= 3) return 0;
    uint32_t chunk = lap_sig_noise_chunk(n);
    uint32_t count = n / chunk;
    uint64_t *sums = scratch, min = UINT64_MAX, max = 0;
    uint32_t *peaks = (uint32_t *)(sums + 199), noise = 0;
    for (uint32_t j = 0; j < count; ++j) {
        uint64_t sum = 0;
        uint32_t peak = 0, used = 0;
        uint32_t end = n - j * chunk;
        for (uint32_t i = end - chunk; i < end; ++i) {
            if (mask[i] == LAP_SIG_NOISE) continue;
            ++used;
            uint32_t power = lap_sig_power(iq, i);
            sum += lap_sig_isqrt(power << 8);
            if (power > peak) peak = power;
        }
        if (!used) { sums[j] = peaks[j] = 0; continue; }
        sum = sum * 256u / used;
        sums[j] = sum;
        peaks[j] = peak;
        if (sum < min) min = sum;
        if (sum > max) max = sum;
    }
    if (!max || 10u * min > 9u * max) return 0;
    for (uint32_t j = 0; j < count; ++j)
        if (10u * sums[j] <= 11u * min && peaks[j] > noise) noise = peaks[j];
    return noise;
}


/* Short quiet edges can be hidden inside a one-percent chunk. */
static uint32_t lap_sig_edge_noise(const int8_t *iq, uint32_t n, uint32_t original,
                                   const int16_t *mask, bool *quiet)
{
    *quiet = false;
    if (n < 256) return original;
    uint32_t sum[2] = {0}, peak[2] = {0}, used[2] = {0}, inside = 0, sampled = 0;
    for (unsigned i = 0; i < 64; ++i) {
        uint32_t a = lap_sig_power(iq, i), b = lap_sig_power(iq, n - 1u - i);
        if (mask[i] != LAP_SIG_NOISE) { sum[0] += a; ++used[0]; }
        if (mask[n - 1u - i] != LAP_SIG_NOISE) { sum[1] += b; ++used[1]; }
        if (a > peak[0]) peak[0] = a;
        if (b > peak[1]) peak[1] = b;
    }
    for (unsigned i = 1; i <= 128; ++i) {
        uint32_t pos = (uint32_t)((uint64_t)n * i / 129u);
        if (mask[pos] == LAP_SIG_NOISE) continue;
        inside += lap_sig_power(iq, pos);
        ++sampled;
    }
    if (!sampled || (!used[0] && !used[1])) return original;
    inside = inside * 128u / sampled;
    for (unsigned j = 0; j < 2; ++j)
        sum[j] = used[j] ? sum[j] * 64u / used[j] : UINT32_MAX / 8u;
    unsigned j = sum[0] <= sum[1] ? 0 : 1;
    if ((uint64_t)sum[j] * 8u >= inside) return original;
    *quiet = true;
    uint32_t predicted = (sum[j] * 13u + 255u) / 256u;
    if (peak[j] > predicted) predicted = peak[j];
    if (sum[1u - j] * 4u <= sum[j] * 5u && peak[1u - j] > predicted)
        predicted = peak[1u - j];
    if (original > inside / 512u || predicted > original) return predicted;
    return original;
}

static uint32_t lap_sig_floor_peak(float floor_power, uint32_t pairs)
{
    /* Rayleigh magnitude gives exponential power; the expected max is mean * H(n). */
    uint32_t chunk = lap_sig_noise_chunk(pairs);
    float peak = chunk == 1 ? floor_power : floor_power * (logf((float)chunk) + 0.57721566f);
    return (uint32_t)ceilf(fminf(peak, 32768.0f));
}

/* segment_messages_from_magnitudes: ten confirming samples per edge. */
static bool lap_sig_segment(lap_sig_segments_t *it, const int8_t *iq, uint32_t n,
                            uint32_t noise, lap_sig_segment_t *s)
{
    if (it->pos == n) return false;
    if (it->pos == 0) it->active = lap_sig_power(iq, 0) > noise;
    uint32_t streak = 0;
    while (it->pos < n) {
        if ((lap_sig_power(iq, it->pos++) > noise) == it->active) {
            streak = 0;
            continue;
        }
        if (++streak < 10) continue;
        uint32_t edge = it->pos - streak;
        it->active = !it->active;
        if (it->active) it->start = edge;
        else {
            *s = (lap_sig_segment_t){it->start, edge};
            return true;
        }
        streak = 0;
    }
    if (!it->active) return false;
    *s = (lap_sig_segment_t){it->start, n - streak};
    return true;
}

static void lap_sig_heap_down(uint32_t *a, size_t root, size_t n)
{
    uint32_t value = a[root];
    while (root < n / 2) {
        size_t child = 2 * root + 1;
        if (child + 1 < n && a[child + 1] > a[child]) ++child;
        if (value >= a[child]) break;
        a[root] = a[child];
        root = child;
    }
    a[root] = value;
}

static void lap_sig_sort(uint32_t *a, size_t n)
{
    for (size_t i = n / 2; i; --i) lap_sig_heap_down(a, i - 1, n);
    while (n > 1) {
        uint32_t max = a[0];
        a[0] = a[--n];
        a[n] = max;
        lap_sig_heap_down(a, 0, n);
    }
}

/* estimate_tolerance_from_plateau_lengths: unique lengths, two sigma. */
uint32_t lap_sig_tolerance(uint32_t *p, size_t n)
{
    if (n <= 1) return UINT32_MAX;
    lap_sig_sort(p, n);
    uint64_t sum = p[0];
    size_t unique = 1;
    for (size_t i = 1; i < n; ++i) {
        if (p[i] == p[i - 1]) continue;
        sum += p[i];
        ++unique;
    }
    float mean = lap_sig_u64_to_float(sum) / (float)unique, ss = 0.0f;
    for (size_t i = 0; i < n; ++i) {
        if (i && p[i] == p[i - 1]) continue;
        float d = (float)p[i] - mean;
        ss += d * d;
    }
    float limit = mean + 2.0f * sqrtf(ss / (float)unique);
    uint32_t max = p[n - 1];
    for (size_t i = n; i; --i) {
        if ((float)p[i - 1] <= limit) {
            max = p[i - 1];
            break;
        }
    }
    uint32_t tolerance = 0;
    for (size_t i = 0; i < n; ++i) {
        if (p[i] > 1 && (uint64_t)p[i] * 20 >= max) break;
        tolerance = p[i];
    }
    return tolerance;
}

/* merge_plateaus: consume alternating glitches and their neighbors. */
size_t lap_sig_merge_plateaus(uint32_t *p, size_t n, uint32_t tol)
{
    if (!tol || !n) return n;
    uint32_t previous = p[0];
    if (p[0] <= tol) p[0] = 0;
    size_t cur = 0, i = 1;
    while (i < n && cur < 10000) {
        if (p[i] > tol) {
            previous = p[i];
            p[++cur] = p[i++];
            continue;
        }
        size_t stop = i + 2;
        while (stop < n && p[stop] <= tol) stop += 2;
        if (stop > n) stop = n;
        uint32_t sum = previous;
        while (i < stop) sum += p[i++];
        previous = p[i - 1];
        p[cur] = sum;
    }
    return cur + 1;
}

/* get_bit_length_from_plateau_lengths: count divisors of rounded lengths. */
uint32_t lap_sig_bit_length(uint32_t *p, uint32_t n, uint32_t *hist)
{
    if (n < 2) return n ? p[0] : 0;
    lap_sig_sort(p, n);
    uint32_t a = p[(n - 1) / 2], b = p[n / 2];
    unsigned da = 1, db = 1;
    for (; a >= 10; a /= 10) ++da;
    for (; b >= 10; b /= 10) ++db;
    unsigned digits = (da + db) / 2;
    uint32_t factor = digits == 1 ? 1 : digits == 2 ? 10 : 100;
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t q = p[i] / factor, r = 2u * (p[i] % factor);
        uint64_t rounded = (uint64_t)(q + (r > factor || (r == factor && (q & 1u)))) * factor;
        p[i] = rounded > UINT32_MAX ? UINT32_MAX : (uint32_t)rounded;
    }
    lap_sig_sort(p, n);
    uint32_t unique = 0, best = 0, result = 0;
    for (uint32_t i = 0; i < n;) {
        uint32_t lo = p[i], j = i + 1;
        while (j < n && p[j] == lo) ++j;
        if (lo) {
            uint64_t count = (uint64_t)(j - i) * (j - i - 1) / 2;
            for (uint32_t k = j; k < n;) {
                uint32_t end = k + 1;
                while (end < n && p[end] == p[k]) ++end;
                if ((uint64_t)5 * (p[k] % lo) < lo) count += (uint64_t)(j - i) * (end - k);
                k = end;
            }
            uint32_t votes = count > UINT32_MAX ? UINT32_MAX : (uint32_t)count;
            p[unique] = lo;
            hist[unique++] = votes;
            if (votes >= best) {
                best = votes;
                result = lo;
            }
        }
        i = j;
    }
    uint64_t ceiling = UINT64_MAX;
    while (result > 1) {
        uint32_t next = 0, votes = 0;
        uint64_t rank = 0;
        for (uint32_t i = 0; i < unique && p[i] <= result / 2; ++i) {
            uint64_t candidate = ((uint64_t)hist[i] << 32) | p[i];
            if (candidate < ceiling && candidate > rank && 4u * (uint64_t)hist[i] >= best) {
                next = p[i];
                votes = hist[i];
                rank = ((uint64_t)votes << 32) | next;
            }
        }
        if (!next) break;
        ceiling = rank;
        result = next;
    }
    return result;
}

typedef struct { float re, im; } lap_sig_complex_t;

static lap_sig_complex_t lap_sig_mul(lap_sig_complex_t a, lap_sig_complex_t b)
{
    return (lap_sig_complex_t){a.re * b.re - a.im * b.im, a.re * b.im + a.im * b.re};
}

static void lap_sig_fft(lap_sig_complex_t *a, unsigned n, bool inverse)
{
    for (unsigned i = 1, j = 0; i < n; ++i) {
        unsigned bit = n / 2;
        while (j & bit) {
            j ^= bit;
            bit >>= 1;
        }
        j ^= bit;
        if (i < j) {
            lap_sig_complex_t tmp = a[i];
            a[i] = a[j];
            a[j] = tmp;
        }
    }
    for (unsigned width = 2; width <= n; width *= 2) {
        float angle = (inverse ? 2.0f : -2.0f) * LAP_SIG_PI / (float)width;
        lap_sig_complex_t step = {cosf(angle), sinf(angle)};
        for (unsigned base = 0; base < n; base += width) {
            lap_sig_complex_t w = {1.0f, 0.0f};
            for (unsigned j = 0; j < width / 2; ++j) {
                lap_sig_complex_t u = a[base + j];
                lap_sig_complex_t v = lap_sig_mul(w, a[base + j + width / 2]);
                a[base + j] = (lap_sig_complex_t){u.re + v.re, u.im + v.im};
                a[base + j + width / 2] = (lap_sig_complex_t){u.re - v.re, u.im - v.im};
                w = lap_sig_mul(w, step);
            }
        }
    }
}

static float lap_sig_abs(lap_sig_complex_t v)
{
    return sqrtf(v.re * v.re + v.im * v.im);
}

/* Wavelet.cwt_haar: the upper half uses -k rather than k-N. */
static void lap_sig_wavelet(lap_sig_complex_t *a, unsigned n, float *mag)
{
    for (unsigned k = 0; k < n; ++k) {
        float w = (2.0f * LAP_SIG_PI / (float)n) * (k < n / 2 ? (float)k : -(float)k);
        lap_sig_complex_t z = {cosf(2.0f * w) - 1.0f, sinf(2.0f * w)};
        lap_sig_complex_t q = lap_sig_mul(z, z);
        float scale = sqrtf(8.0f * LAP_SIG_PI) / (k ? w : 1.0f);
        a[k] = lap_sig_mul(a[k], (lap_sig_complex_t){-q.im * scale, q.re * scale});
    }
    lap_sig_fft(a, n, true);
    for (unsigned k = 8; k < n - 8; ++k) mag[k - 8] = lap_sig_abs(a[k]) / (float)n;
}

/* median_filter uses a shrinking forward window. */
static float lap_sig_variance(const float *a, unsigned n, bool median)
{
    float mean = 0.0f, s = 0.0f;
    for (unsigned i = 0; i < n; ++i) {
        float value = a[i];
        if (median) {
            float sort[11];
            unsigned count = n - i < 11 ? n - i : 11;
            for (unsigned j = 0; j < count; ++j) {
                unsigned k = j;
                while (k && sort[k - 1] > a[i + j]) {
                    sort[k] = sort[k - 1];
                    --k;
                }
                sort[k] = a[i + j];
            }
            value = sort[count / 2];
        }
        float delta = value - mean;
        mean += delta / (float)(i + 1);
        s += delta * (value - mean);
    }
    return s / (float)n;
}

/* Compare the two separated peaks to a median sampled across the spectrum.
 * Use powers so a factor of ten is 10 dB. */
static float lap_sig_spectrum(const int8_t *iq, uint32_t start, unsigned n,
                              lap_sig_complex_t *a, float *power)
{
    for (unsigned i = 0; i < n; ++i) {
        const int8_t *p = iq + 2u * (size_t)(start + i);
        a[i] = (lap_sig_complex_t){p[0], p[1]};
    }
    lap_sig_fft(a, n, false);
    unsigned peak = 0;
    for (unsigned i = 0; i < n; ++i) {
        power[i] = a[i].re * a[i].re + a[i].im * a[i].im;
        if (power[i] > power[peak]) peak = i;
    }
    float second = 0.0f, floor_bins[65];
    for (unsigned i = 0; i < n; ++i) {
        unsigned d = i > peak ? i - peak : peak - i;
        if (d >= 10 && n - d >= 10 && power[i] > second &&
            power[i] >= power[(i + n - 1) % n] && power[i] > power[(i + 1) % n])
            second = power[i];
    }
    unsigned count = n < 65 ? n : 65;
    for (unsigned i = 0; i < count; ++i) {
        float x = power[i * n / count];
        unsigned j = i;
        while (j && floor_bins[j - 1] > x) {
            floor_bins[j] = floor_bins[j - 1];
            --j;
        }
        floor_bins[j] = x;
    }
    return second / fmaxf(floor_bins[count / 2], 1.0e-12f);
}

static uint8_t lap_sig_detect_mod(const int8_t *iq, lap_sig_segment_t s, uint32_t rate,
                                  void *scratch)
{
    lap_sig_complex_t *a = scratch, *b = a + LAP_SIG_FFT_MAX;
    float *mag = (float *)(b + LAP_SIG_FFT_MAX);
    uint32_t length = s.end - s.start;
    if (length <= 16) return LAP_SIG_OOK;
    uint32_t skip = rate / 500u;
    if (length / 2 < skip) skip = 0;
    unsigned n = 1;
    while (n < LAP_SIG_FFT_MAX && n <= (length - skip) / 2) n *= 2;
    if (n <= 16) return LAP_SIG_OOK;
    uint32_t span = length - skip - n;
    unsigned windows = span / n >= 2 ? 4 : 1 + (span != 0) + (span >= n);
    uint32_t best = s.start + skip;
    float score = -1.0f;
    for (unsigned w = 0; w < windows; ++w) {
        uint32_t start = s.start + skip;
        if (windows > 1) start += (uint32_t)((uint64_t)w * span / (windows - 1));
        float snr = lap_sig_spectrum(iq, start, n, a, mag);
        if (snr > score) { score = snr; best = start; }
    }
    float peak = 1.0f;
    for (unsigned k = 0; k < n; ++k) {
        const int8_t *p = iq + 2u * (size_t)(best + k);
        a[k] = (lap_sig_complex_t){p[0], p[1]};
        float level = lap_sig_abs(a[k]);
        if (level > peak) peak = level;
        float inv = level ? 1.0f / level : 0.0f;
        b[k] = (lap_sig_complex_t){a[k].re * inv, a[k].im * inv};
    }
    float scale = 1.0f / peak;
    for (unsigned k = 0; k < n; ++k) {
        a[k].re *= scale;
        a[k].im *= scale;
    }
    lap_sig_fft(a, n, false);
    lap_sig_fft(b, n, false);
    lap_sig_wavelet(a, n, mag);
    float v1 = lap_sig_variance(mag, n - 16, false);
    float v3 = lap_sig_variance(mag, n - 16, true);
    lap_sig_wavelet(b, n, mag);
    float v2 = lap_sig_variance(mag, n - 16, false);
    float v4 = lap_sig_variance(mag, n - 16, true);
    if (v1 < 0.15f && v2 < 0.15f && v3 < 0.15f && v4 < 0.15f) return LAP_SIG_OOK;
    if (v1 > 1.5f * v2) return LAP_SIG_ASK;
    if (v1 > 10.0f * v3) return LAP_SIG_PSK;
    return score >= 10.0f ? LAP_SIG_FSK : LAP_SIG_OOK;
}

/* lrb_urh: adjacent 16-sample averages and a signed slope histogram. */
static bool lap_sig_chirp(const int16_t *v, uint32_t n, uint32_t rate,
                          uint32_t *hist, lap_sig_params_t *p)
{
    if (n < 300) return false;
    uint32_t *slopes = hist + 1024;
    memset(hist, 0, 3072 * sizeof(*hist));
    uint32_t total = 0, up = 0, down = 0;
    for (uint32_t i = 1; i + 1 < n; ++i) {
        if (v[i - 1] == LAP_SIG_NOISE || v[i] == LAP_SIG_NOISE || v[i + 1] == LAP_SIG_NOISE) continue;
        int f = (v[i - 1] + v[i] + v[i + 1]) / 3;
        ++hist[(f + 32768) / 64];
        ++total;
    }
    for (uint32_t i = 16; i + 16 < n; i += 4) {
        int a = 0, b = 0, na = 0, nb = 0;
        for (unsigned k = 0; k < 16; ++k) {
            int x = v[i - 16 + k], y = v[i + k];
            if (x != LAP_SIG_NOISE) { a += x; ++na; }
            if (y != LAP_SIG_NOISE) { b += y; ++nb; }
        }
        if (na < 12 || nb < 12) continue;
        int d = b * 4 / nb - a * 4 / na;
        if (d < -16375 || d > 16375) continue;
        d = d >= 0 ? (d + 8) / 16 : -((-d + 8) / 16);
        ++slopes[d + 1024];
        up += d > 0;
        down += d < 0;
    }
    if (total < 64 || up + down < 64 ||
        ((uint64_t)up <= 3u * (uint64_t)down && (uint64_t)down <= 3u * (uint64_t)up)) return false;
    unsigned low = 0, high = 0;
    uint32_t accum = 0;
    for (unsigned k = 0; k < 1024; ++k) {
        accum += hist[k];
        if ((uint64_t)accum * 50u <= total) low = k + 1;
        if ((uint64_t)accum * 50u <= (uint64_t)total * 49u) high = k + 1;
    }
    float hz = (float)rate / 65536.0f;
    float span = (float)(high - low) * 64.0f * hz;
    static const float bws[] = {7800.0f, 10400.0f, 15600.0f, 20800.0f, 31250.0f,
                               41700.0f, 62500.0f, 125000.0f, 250000.0f, 500000.0f};
    float bw = bws[0];
    for (unsigned j = 1; j < sizeof(bws) / sizeof(bws[0]); ++j)
        if (fabsf(bws[j] - span) < fabsf(bw - span)) bw = bws[j];
    if (span < 5000.0f || fabsf(bw - span) > bw * 0.18f) return false;
    uint32_t half = (up > down ? up : down) / 2;
    uint32_t near = 0;
    unsigned median = 1;
    for (; median <= 1023; ++median) {
        uint32_t c = slopes[up > down ? 1024 + median : 1024 - median];
        if (c > half) break;
        half -= c;
    }
    for (unsigned k = (median * 3 + 3) / 4; k <= median * 5 / 4 && k <= 1023; ++k)
        near += slopes[up > down ? 1024 + k : 1024 - k];
    if ((uint64_t)near * 2 < (up > down ? up : down)) return false;
    float slope = (float)median * hz * (float)rate / 4.0f;
    float sf = logf(bw * bw / slope) * 1.442695041f;
    int nearest = (int)(sf + 0.5f);
    if (nearest < 5 || nearest > 12 || fabsf(sf - (float)nearest) > 0.38f) return false;
    p->mod = LAP_SIG_CHIRP;
    p->chirp_sf = (uint8_t)nearest;
    p->chirp_bw_hz = bw;
    p->chirp_up = up > down;
    p->offset_hz = ((float)(low + high) * 32.0f - 32768.0f) * hz;
    p->have |= LAP_SIG_HAVE_CHIRP | LAP_SIG_HAVE_MOD;
    return true;
}

/* detect_center: native-unit variance sets the bin width; use left edges. */
static bool lap_sig_center(const int16_t *v, uint32_t n, uint8_t mod,
                           uint32_t *hist, int16_t *center)
{
    uint32_t count = 0;
    bool ask = lap_sig_amplitude(mod);
    for (uint32_t i = 0; i < n; ++i) count += ask || v[i] != LAP_SIG_NOISE;
    uint32_t first = count / 20u, last = (uint32_t)((uint64_t)count * 19u / 20u);
    if (last <= first + 1) return false;
    int min = INT16_MAX, max = INT16_MIN;
    int64_t sum = 0;
    uint64_t sq = 0;
    for (uint32_t i = 0, j = 0; i < n && j < last; ++i) {
        int d = v[i];
        if (d == LAP_SIG_NOISE && !ask) continue;
        if (j++ < first) continue;
        if (d == LAP_SIG_NOISE) d = 0;
        if (d < min) min = d;
        if (d > max) max = d;
        sum += d;
        sq += (uint32_t)(d * d);
    }
    float inv = 1.0f / (float)(last - first);
    float mean = lap_sig_i64_to_float(sum) * inv;
    float variance = lap_sig_u64_to_float(sq) * inv - mean * mean;
    if (!(variance > 0.0f) || min == max) return false;
    float units = mod == LAP_SIG_FSK ? LAP_SIG_PI / 32768.0f : 1.0f / 32768.0f;
    float step = variance * units;
    if (step < 1.0f) step = 1.0f;
    if ((float)(max - min) > step * 16383.0f) step = (float)(max - min) / 16383.0f;
    unsigned bins = (unsigned)ceilf((float)(max - min) / step);
    if (!bins) return false;
    memset(hist, 0, bins * sizeof(*hist));
    uint32_t scale = (uint32_t)(65536.0f / step);
    for (uint32_t i = 0, j = 0; i < n && j < last; ++i) {
        int d = v[i];
        if (!ask && d == LAP_SIG_NOISE) continue;
        if (j++ < first) continue;
        if (d == LAP_SIG_NOISE) d = 0;
        unsigned k = ((unsigned)(d - min) * scale) >> 16;
        ++hist[k < bins ? k : bins - 1];
    }
    unsigned window = bins / 20u;
    if (!window) window = 1;
    int peaks[2] = {-1, -1};
    for (unsigned i = 0; i < bins; ++i) {
        if (!hist[i]) continue;
        unsigned a = i > window ? i - window : 0;
        unsigned b = i + window < bins ? i + window : bins - 1;
        bool peak = true;
        for (unsigned k = a; k <= b; ++k)
            if (k != i && hist[k] >= hist[i]) { peak = false; break; }
        if (!peak) continue;
        if (peaks[0] < 0 || hist[i] >= hist[peaks[0]]) {
            peaks[1] = peaks[0];
            peaks[0] = (int)i;
        } else if (peaks[1] < 0 || hist[i] >= hist[peaks[1]]) peaks[1] = (int)i;
    }
    if (peaks[0] < 0) return false;
    float edge = peaks[1] < 0 ? (float)peaks[0] : (float)(peaks[0] + peaks[1]) * 0.5f;
    *center = (int16_t)((float)min + step * edge);
    return true;
}

typedef struct { int low, high, spread; uint32_t minority, total; } lap_sig_levels_t;

/* Integer two-means on a discriminator or envelope histogram. */
static lap_sig_levels_t lap_sig_levels(const int16_t *v, uint32_t n, uint32_t *hist, bool env)
{
    memset(hist, 0, 256 * sizeof(*hist));
    uint32_t total = 0;
    for (uint32_t i = 0; i < n; ++i) {
        int x = v[i];
        if (x == LAP_SIG_NOISE) continue;
        if (!env && (x < -27000 || x > 27000)) continue;
        ++hist[(x + 32768) / 256];
        ++total;
    }
    if (!total) return (lap_sig_levels_t){0};
    unsigned low = 0, high = 255;
    uint32_t trim = total / 20;
    while (low < high && trim >= hist[low]) trim -= hist[low++];
    trim = total / 20;
    while (high > low && trim >= hist[high]) trim -= hist[high--];
    uint32_t group[2] = {0};
    for (unsigned pass = 0; pass < 8; ++pass) {
        unsigned middle = (low + high) / 2;
        uint64_t sum[2] = {0};
        group[0] = group[1] = 0;
        for (unsigned k = 0; k < 256; ++k) {
            unsigned j = k > middle;
            sum[j] += (uint64_t)k * hist[k];
            group[j] += hist[k];
        }
        if (!group[0] || !group[1]) break;
        low = (unsigned)((sum[0] + group[0] / 2) / group[0]);
        high = (unsigned)((sum[1] + group[1] / 2) / group[1]);
    }
    uint64_t spread = 0;
    for (unsigned k = 0; k < 256; ++k) {
        int distance = (int)k - (int)(k > (low + high) / 2 ? high : low);
        spread += (uint64_t)(distance < 0 ? -distance : distance) * hist[k] * 256u;
    }
    return (lap_sig_levels_t){(int)low * 256 - 32640, (int)high * 256 - 32640,
        (int)(spread / total) + 64, group[0] < group[1] ? group[0] : group[1], total};
}


/* BPSK has a carrier cluster and phase reversals near the opposite angle. */
static bool lap_sig_phase_reversals(const int16_t *v, uint32_t n, uint32_t *hist)
{
    memset(hist, 0, 256 * sizeof(*hist));
    uint32_t count = 0;
    for (uint32_t i = 0; i < n; ++i) if (v[i] != LAP_SIG_NOISE) {
        ++hist[(v[i] + 32768) / 256];
        ++count;
    }
    uint32_t largest = 0;
    unsigned mode = 0;
    for (unsigned i = 0; i < 256; ++i) {
        uint32_t mass = 0;
        for (unsigned j = 0; j < 17; ++j) mass += hist[(i + j - 8u) & 255u];
        if (mass > largest) { largest = mass; mode = i; }
    }
    uint32_t carrier = 0, opposite = 0;
    for (unsigned i = 0; i < 256; ++i) {
        unsigned d = (i - mode + 128u) & 255u;
        d = d > 128u ? d - 128u : 128u - d;
        if (d <= 28u) carrier += hist[i];
        if (d >= 100u) opposite += hist[i];
    }
    return opposite >= 3 && (uint64_t)carrier * 100u > 63u * (uint64_t)count &&
           ((uint64_t)carrier + opposite) * 100u > 90u * (uint64_t)count;
}

/* merge_message_segments_for_ook: derive the pause cutoff from inlier pulses. */
static uint32_t lap_sig_ook_gap(const int8_t *iq, uint32_t n, uint32_t noise)
{
    lap_sig_segments_t it = {0};
    lap_sig_segment_t s;
    uint32_t count = 0, min = UINT32_MAX;
    float mean = 0.0f, ss = 0.0f;
    while (lap_sig_segment(&it, iq, n, noise, &s)) {
        float length = (float)(s.end - s.start);
        float delta = length - mean;
        mean += delta / (float)++count;
        ss += delta * (length - mean);
    }
    if (!count) return UINT32_MAX;
    float std = sqrtf(ss / (float)count);
    it = (lap_sig_segments_t){0};
    while (lap_sig_segment(&it, iq, n, noise, &s)) {
        uint32_t len = s.end - s.start;
        if (len < min && fabsf((float)len - mean) <= std) min = len;
    }
    if (min == UINT32_MAX) min = (uint32_t)mean;
    return min > UINT32_MAX / 8u ? UINT32_MAX : min * 8u;
}

static bool lap_sig_group(lap_sig_segments_t *it, const int8_t *iq, uint32_t n,
                          uint32_t noise, uint32_t gap, lap_sig_segment_t *s)
{
    if (!lap_sig_segment(it, iq, n, noise, s)) return false;
    if (gap) {
        lap_sig_segments_t next = *it;
        lap_sig_segment_t other;
        while (lap_sig_segment(&next, iq, n, noise, &other) && other.start - s->end < gap) {
            s->end = other.end;
            *it = next;
        }
    }
    return true;
}

static uint32_t lap_sig_plateaus(const int16_t *v, uint32_t n, int16_t center, uint32_t *out)
{
    uint32_t start = 0, count = 0;
    bool high = v[0] > center;
    for (uint32_t i = 1; i < n; ++i) {
        bool next = v[i] > center;
        if (high == next) continue;
        out[count++] = i - start;
        if (i >= n / 4u || count == 10001) break;
        start = i;
        high = next;
    }
    return count;
}

typedef struct { uint32_t length; int16_t center; uint16_t tol; } lap_sig_vote_t;

/* AutoInterpretation.estimate: combine per-segment center and length votes. */
static uint32_t lap_sig_urh_period(const int8_t *iq, const int16_t *v, uint32_t n, uint32_t gap,
                                  lap_sig_params_t *p, uint32_t *hist, uint32_t *plateau,
                                  lap_sig_vote_t *vote)
{
    lap_sig_segments_t it = {0};
    lap_sig_segment_t s;
    uint32_t votes = 0, tol_count = 0;
    float center_sum = 0.0f;
    while (lap_sig_group(&it, iq, n, p->noise_sq, gap, &s)) {
        int16_t c;
        uint32_t len = s.end - s.start;
        if (!len || !lap_sig_center(v + s.start, len, p->mod, hist, &c)) continue;
        uint32_t count = lap_sig_plateaus(v + s.start, len, c, plateau);
        memcpy(hist, plateau, count * sizeof(*hist));
        uint32_t tolerance = lap_sig_tolerance(hist, count);
        if (tolerance != UINT32_MAX) {
            if (tolerance > UINT16_MAX) tolerance = UINT16_MAX;
            ++tol_count;
        }
        count = (uint32_t)lap_sig_merge_plateaus(plateau, count, tolerance == UINT32_MAX ? 0 : tolerance);
        uint32_t period = count >= 2 ? lap_sig_bit_length(plateau, count, hist) : 0;
        vote[votes++] = (lap_sig_vote_t){period > 1 && (tolerance == UINT32_MAX ||
            period > tolerance + 1) ? period : 0, c, (uint16_t)tolerance};
        if (vote[votes - 1].length) center_sum += c;
    }
    uint32_t best = 0, period = 0, valid = 0;
    for (uint32_t i = 0; i < votes; ++i) {
        if (!vote[i].length) continue;
        ++valid;
        uint32_t j = 0;
        while (j < i && vote[j].length != vote[i].length) ++j;
        if (j != i) continue;
        uint32_t count = 1;
        for (j = i + 1; j < votes; ++j) count += vote[j].length == vote[i].length;
        if (count >= best) {
            best = count;
            period = vote[i].length;
        }
    }
    if (!valid) return 0;
    float center = center_sum / (float)valid;
    if (lap_sig_amplitude(p->mod)) {
        float ss = 0.0f;
        for (uint32_t i = 0; i < votes; ++i) if (vote[i].length) {
            float delta = vote[i].center - center;
            ss += delta * delta;
        }
        float min = center, limit = center - 2.0f * sqrtf(ss / (float)valid);
        for (uint32_t i = 0; i < votes; ++i)
            if (vote[i].length && vote[i].center < min && vote[i].center >= limit) min = vote[i].center;
        center = min;
    }
    p->center = (int16_t)center;
    if (tol_count) {
        uint32_t k = 0;
        for (uint32_t i = 0; i < votes; ++i)
            if (vote[i].tol != UINT16_MAX) plateau[k++] = vote[i].tol;
        if (k) {
            lap_sig_sort(plateau, k);
            p->tolerance = (uint16_t)((plateau[(k - 1) / 2] + plateau[k / 2]) / 2);
        }
    } else p->tolerance = (uint16_t)(period / 20 ? period / 20 : 1);
    return period;
}

#define LAP_SIG_RUN_HIST 8192u

static void lap_sig_run_hist(const int16_t *v, uint32_t n, const lap_sig_params_t *p,
                             uint32_t gap, bool complete_only, uint32_t *hist)
{
    memset(hist, 0, LAP_SIG_RUN_HIST * sizeof(*hist));
    lap_sig_runs_t r = {0, 0, 0, -1, -1};
    uint32_t start = 0, end;
    int state, previous = -1;
    while (lap_sig_run_next(&r, v, n, p, &state, &end)) {
        uint32_t len = end - start;
        /* A pause can cut a run at any fraction of a symbol. */
        bool complete = !complete_only || (previous >= 0 && end < n && r.state >= 0);
        previous = state;
        if (complete && len < LAP_SIG_RUN_HIST &&
            (state >= 0 || (lap_sig_amplitude(p->mod) && start && end < n && len < gap)))
            ++hist[len];
        start = end;
    }
}

static float lap_sig_period_loss(const uint32_t *hist, unsigned last, float period)
{
    float loss = 0.0f;
    uint32_t count = 0;
    for (unsigned i = 1; i <= last; ++i) {
        if (!hist[i]) continue;
        float units = (float)i / period;
        float error = units - fmaxf(1.0f, floorf(units + 0.5f));
        loss += (float)hist[i] * error * error;
        count += hist[i];
    }
    return count ? loss / (float)count : INFINITY;
}

static float lap_sig_period_seed(const uint32_t *hist, uint32_t urh, unsigned radius)
{
    unsigned last = LAP_SIG_RUN_HIST - 1;
    while (last && !hist[last]) --last;
    uint32_t runs = 0;
    for (unsigned i = 1; i <= last; ++i) runs += hist[i];
    if (runs < 3) return 0.0f;
    float best = (float)urh, error = best >= 2.0f ? lap_sig_period_loss(hist, last, best) : INFINITY;
    unsigned bins = 0;
    for (unsigned i = 2; i <= last; ++i) {
        if (!hist[i]) continue;
        if (++bins > 80) break;
        for (int j = -1; j <= 1; ++j) {
            float candidate = (float)i + 0.5f * (float)j;
            if (candidate < 2.0f || candidate < 3.0f * (float)radius) continue;
            float score = lap_sig_period_loss(hist, last, candidate);
            if (score < error - 0.0000001f || (fabsf(score - error) < 0.0000001f && candidate > best)) {
                best = candidate;
                error = score;
            }
        }
    }
    return isfinite(error) ? best : 0.0f;
}

/* Fit all non-pause runs, twice, preserving the integer when it fits better. */
static float lap_sig_refine(const int16_t *v, uint32_t n, const lap_sig_params_t *p,
                            uint32_t gap, float period, uint32_t urh)
{
    float original_loss = 0.0f, fitted_loss = 0.0f;
    for (unsigned pass = 0; pass < 3; ++pass) {
        uint64_t samples = 0, symbols = 0;
        uint32_t start = 0, end;
        int state;
        lap_sig_runs_t r = {0, 0, 0, -1, -1};
        while (lap_sig_run_next(&r, v, n, p, &state, &end)) {
            uint32_t len = end - start;
            bool keep = state >= 0 || (lap_sig_amplitude(p->mod) && start && end < n && len < gap);
            start = end;
            if (!keep) continue;
            float run = (float)len;
            float k = fmaxf(1.0f, roundf(run / period));
            if (pass < 2) {
                samples += len;
                symbols += (uint32_t)k;
            } else {
                float d = run / period - k;
                fitted_loss += d * d;
                if (urh) {
                    float old = run / (float)urh;
                    d = old - fmaxf(1.0f, roundf(old));
                    original_loss += d * d;
                }
            }
        }
        if (pass < 2 && symbols) period = lap_sig_u64_to_float(samples) / lap_sig_u64_to_float(symbols);
    }
    return urh && original_loss < fitted_loss ? (float)urh : period;
}

typedef struct {
    float period, loss;
    lap_sig_levels_t levels;
} lap_sig_fit_t;

/* Score a binary slicing by its mean squared distance from whole symbols. */
static lap_sig_fit_t lap_sig_clock_fit(const int16_t *v, uint32_t n, lap_sig_params_t p,
                                       unsigned radius, uint32_t min_runs, uint32_t *hist)
{
    lap_sig_fit_t fit = {.loss = INFINITY};
    lap_sig_run_hist(v, n, &p, 0, p.mod == LAP_SIG_FSK, hist);
    float period = lap_sig_period_seed(hist, 0, radius);
    if (period < 2.0f) return fit;
    unsigned last = LAP_SIG_RUN_HIST - 1;
    while (last && !hist[last]) --last;
    unsigned half = (unsigned)ceilf(period * 0.5f);
    uint64_t samples = 0, symbols = 0;
    uint32_t singles = 0;
    for (unsigned i = half; i <= last; ++i) {
        if (!hist[i]) continue;
        float units = (float)i / period;
        unsigned k = (unsigned)(units + 0.5f);
        if (fabsf(units - (float)k) > 0.25f) continue;
        if (k == 1) singles += hist[i];
        samples += (uint64_t)i * hist[i];
        symbols += (uint64_t)k * hist[i];
    }
    if (!singles) return fit;
    period = lap_sig_u64_to_float(samples) / lap_sig_u64_to_float(symbols);

    lap_sig_runs_t runs = {0, 0, 0, -1, -1};
    uint32_t start = 0, end, count = 0;
    int state, previous = -1;
    while (count < min_runs && lap_sig_run_next(&runs, v, n, &p, &state, &end)) {
        if (state >= 0 && state != previous && (float)(end - start) >= 0.5f * period) {
            previous = state;
            ++count;
        }
        start = end;
    }
    if (count < min_runs) return fit;
    float loss = lap_sig_period_loss(hist, last, period);
    if (loss <= 0.04f) { fit.period = period; fit.loss = loss; }
    return fit;
}

static lap_sig_fit_t lap_sig_phase_fit(const int8_t *iq, uint32_t n, int16_t *v,
                                       lap_sig_params_t p, uint32_t *hist)
{
    lap_sig_fit_t fit = {.loss = INFINITY};
    if (n < 16 * LAP_SIG_PHASE_BLOCK) return fit;
    uint32_t count = lap_sig_phase_blocks(iq, n, v);
    /* Locate the coherent stretch even when the amplitude gate never opens. */
    uint32_t start = count, end = 0, streak = 0;
    for (uint32_t i = 0; i < count; ++i) {
        streak = v[i] == LAP_SIG_NOISE ? 0 : streak + 1;
        if (streak >= 8) {
            if (!end) start = i - 7;
            end = i + 1;
        }
    }
    if (!end) return fit;
    lap_sig_levels_t tones = lap_sig_levels(v + start, end - start, hist, false);
    int separation = tones.high - tones.low;
    if (separation < 950 || separation <= 4 * tones.spread ||
        (uint64_t)tones.minority * 7u < tones.total) return fit;
    p.mod = LAP_SIG_FSK;
    p.center = (int16_t)((tones.low + tones.high) / 2);
    p.tolerance = 1;
    /* The RTL DC tail can be coherent at the carrier center. Require the
     * same eight-block streak at the tone frequencies before fitting runs. */
    lap_sig_gate_tones(v + start, end - start, p.center, separation / 2, 8);
    fit = lap_sig_clock_fit(v + start, end - start, p, 2, 16, hist);
    fit.period *= LAP_SIG_PHASE_BLOCK;
    fit.levels = tones;
    return fit;
}

static float lap_sig_fsk_period(const int8_t *iq, int16_t *v, uint32_t n, uint32_t rate,
                                lap_sig_params_t *p, uint32_t *hist, uint32_t urh)
{
    static const unsigned radii[] = {0, 2, 5, 11, 21, 31};
    float period = 0.0f;
    uint16_t tolerance = p->tolerance;
    for (unsigned j = 0; j < sizeof(radii) / sizeof(radii[0]); ++j) {
        unsigned radius = radii[j];
        if (radius && p->deviation_hz >= 0.06f * (float)rate) break;
        lap_sig_prepare_fsk(iq, n, rate, p, v, radius, (int32_t *)hist);
        p->tolerance = radius / 4 > tolerance ? (uint16_t)(radius / 4) : tolerance;
        lap_sig_run_hist(v, n, p, 0, false, hist);
        float seed = lap_sig_period_seed(hist, urh, radius);
        if (seed < 2.0f || seed < 3.0f * (float)radius) continue;
        if (!radius || lap_sig_fsk_radius(seed, p->deviation_hz, rate) + 2 >= radius) period = seed;
    }
    p->tolerance = tolerance;
    if (period < 2.0f) return 0.0f;
    unsigned radius = lap_sig_fsk_radius(period, p->deviation_hz, rate);
    if (p->tolerance < radius / 4) p->tolerance = (uint16_t)(radius / 4);
    lap_sig_prepare_fsk(iq, n, rate, p, v, radius, (int32_t *)hist);
    lap_sig_run_hist(v, n, p, 0, false, hist);
    float seed = lap_sig_period_seed(hist, urh, radius);
    if (seed >= 2.0f) period = seed;
    return lap_sig_refine(v, n, p, 0, period, urh);
}


/* Average adjacent phase steps on the carrier, with weak samples skipped. */
static float lap_sig_carrier(const int8_t *iq, const int16_t *v, uint32_t n,
                             int16_t center, uint32_t rate)
{
    int64_t re = 0, im = 0;
    for (uint32_t i = 1; i < n; ++i) {
        if (v[i - 1] <= center || v[i] <= center) continue;
        const int8_t *b = iq + (size_t)i * 2, *a = b - 2;
        re += a[0] * b[0] + a[1] * b[1];
        im += a[0] * b[1] - a[1] * b[0];
    }
    while (re > 32768 || re < -32768 || im > 32768 || im < -32768) {
        re /= 2;
        im /= 2;
    }
    return (float)lap_sig_angle((int)re, (int)im) * (float)rate / 65536.0f;
}

int lap_sig_estimate(const int8_t *iq, uint32_t pairs, uint32_t rate_hz,
                     lap_sig_ws_t *ws, lap_sig_params_t *out)
{
    return lap_sig_estimate_floor(iq, pairs, rate_hz, 0.0f, ws, out);
}

int lap_sig_estimate_floor(const int8_t *iq, uint32_t pairs, uint32_t rate_hz,
                           float floor_power, lap_sig_ws_t *ws, lap_sig_params_t *out)
{
    return lap_sig_estimate_level(iq, pairs, rate_hz, floor_power, 0, ws, out);
}

int lap_sig_estimate_level(const int8_t *iq, uint32_t pairs, uint32_t rate_hz,
                           float floor_power, uint32_t noise_given, lap_sig_ws_t *ws,
                           lap_sig_params_t *out)
{
    if (!iq || !out || !pairs || !rate_hz) return LAP_SIG_EINVAL;
    if (!lap_sig_workspace(ws, lap_sig_ws_need(pairs))) return LAP_SIG_ESPACE;
    memset(out, 0, sizeof(*out));
    out->bits_per_symbol = 1;
    out->pause_symbols = 8;
    int16_t *v = (int16_t *)((uint8_t *)ws->buf + LAP_SIG_FIXED);
    memset(v, 0, (size_t)pairs * sizeof(*v));
    lap_sig_mark_gaps(iq, pairs, rate_hz, v);
    uint32_t chunk_noise = lap_sig_noise(iq, pairs, v, ws->buf);
    bool quiet_edge;
    out->noise_sq = lap_sig_edge_noise(iq, pairs, chunk_noise, v, &quiet_edge);
    bool use_floor = false;
    if (floor_power > 0.0f && floor_power <= 32768.0f) {
        uint32_t peak = lap_sig_floor_peak(floor_power, pairs);
        /* A low ASK plateau can look quiet until compared with the trigger floor. */
        use_floor = !chunk_noise || !quiet_edge || out->noise_sq > 4u * peak;
        if (use_floor) out->noise_sq = peak;
    }
    if (noise_given) {
        out->noise_sq = noise_given;
        use_floor = floor_power > 0.0f && floor_power <= 32768.0f;
    }
    out->have = LAP_SIG_HAVE_NOISE;
    uint32_t *hist = ws->buf;
    uint32_t *plateau = (uint32_t *)(v + ((size_t)pairs + 3u) / 4u * 4u);
    lap_sig_vote_t *votes = (lap_sig_vote_t *)(plateau + pairs / 4u + 1u);
    lap_sig_segments_t it = {0};
    lap_sig_segment_t s, longest = {0, 0};
    lap_sig_segment_t span = {0, pairs};
    unsigned nseg = 0;
    out->mod = LAP_SIG_FSK;
    lap_sig_fit_t phase = lap_sig_phase_fit(iq, pairs, v, *out, hist);
    while (lap_sig_segment(&it, iq, pairs, out->noise_sq, &s)) {
        if (!nseg) span.start = s.start;
        span.end = s.end;
        if (s.end - s.start > longest.end - longest.start) longest = s;
        ++nseg;
    }
    out->segments = nseg < UINT16_MAX ? (uint16_t)nseg : UINT16_MAX;
    if (!nseg) {
        if (!phase.period) return LAP_SIG_ENOSIGNAL;
        longest = (lap_sig_segment_t){0, pairs};
    }
    bool continuous = use_floor && longest.start == 0 && longest.end == pairs;
    out->mod = LAP_SIG_ASK;
    lap_sig_demod_values(iq, pairs, out, v);
    for (uint32_t i = 0; i < pairs; ++i)
        if (v[i] == LAP_SIG_NOISE) v[i] = 0;
    lap_sig_mark_gaps(iq, pairs, rate_hz, v);
    lap_sig_levels_t env = lap_sig_levels(v, pairs, hist, true);
    int mid = (env.high + env.low) / 2;
    uint32_t above = 0, on_count = 0, off_runs = 0, off = 0;
    uint64_t signal = 0, noise = 0;
    uint32_t quiet_count = 0;
    for (uint32_t i = 0; i < pairs; ++i) {
        if (v[i] == LAP_SIG_NOISE) { above = off = 0; continue; }
        uint32_t pw = lap_sig_power(iq, i);
        if (v[i] > mid) {
            if (above && off >= 3) ++off_runs;
            above = i + 1;
            off = 0;
        } else ++off;
        if (pw <= out->noise_sq) {
            noise += pw;
            ++quiet_count;
        } else {
            signal += pw;
            ++on_count;
        }
    }
    if (use_floor && on_count) {
        float ratio = lap_sig_u64_to_float(signal) / ((float)on_count * floor_power);
        out->snr_db = 4.342944819f * logf(ratio);
    } else if (on_count && quiet_count && noise) {
        float ratio = lap_sig_u64_to_float(signal) * (float)quiet_count /
                      ((float)on_count * lap_sig_u64_to_float(noise));
        out->snr_db = 4.342944819f * logf(ratio);
    }
    bool env_structured = off_runs >= 3 && (uint64_t)env.minority * 12u >= env.total &&
                          env.high - env.low > 4 * env.spread;
    int low_amplitude = env.low * 181 / 32768;
    bool off_level = low_amplitude <= (int)lap_sig_isqrt(out->noise_sq) + 3 ||
                     (!use_floor && env.low * 5 < env.high);
    lap_sig_fit_t amplitude = {.loss = INFINITY};
    if (env_structured) {
        lap_sig_params_t slice = *out;
        slice.center = (int16_t)mid;
        slice.tolerance = 2;
        amplitude = lap_sig_clock_fit(v, pairs, slice, 0, 3, hist);
        env_structured = amplitude.period > 0.0f;
    }
    bool phase_clock = phase.period && phase.loss < amplitude.loss;
    float deviation = (float)(phase.levels.high - phase.levels.low) * (float)rate_hz / 131072.0f;
    if (phase_clock && lap_sig_use_phase_blocks(phase.period, deviation, rate_hz)) {
        out->mod = LAP_SIG_FSK;
        out->center = (int16_t)((phase.levels.low + phase.levels.high) / 2);
        out->offset_hz = (float)out->center * (float)rate_hz / 65536.0f;
        out->deviation_hz = deviation;
        out->sps = phase.period;
        out->baud = (float)rate_hz / out->sps;
        out->tolerance = LAP_SIG_PHASE_BLOCK;
        out->have |= LAP_SIG_HAVE_MOD | LAP_SIG_HAVE_FSK | LAP_SIG_HAVE_CENTER | LAP_SIG_HAVE_TOL | LAP_SIG_HAVE_SPS;
        return LAP_SIG_OK;
    }
    out->mod = LAP_SIG_FSK;
    lap_sig_prime_fsk(iq, pairs, out, v);
    if (lap_sig_chirp(v + longest.start, longest.end - longest.start, rate_hz, hist, out)) return LAP_SIG_OK;
    bool phase_reversals = lap_sig_phase_reversals(v + longest.start, longest.end - longest.start, hist);
    lap_sig_levels_t raw = lap_sig_levels(v + longest.start, longest.end - longest.start, hist, false);
    lap_sig_filter_fsk(v + longest.start, longest.end - longest.start, (int16_t)((raw.low + raw.high) / 2), 8, (int32_t *)hist);
    lap_sig_levels_t filtered = lap_sig_levels(v + longest.start, longest.end - longest.start, hist, false);
    it = (lap_sig_segments_t){0};
    uint8_t order[LAP_SIG_CHIRP + 1] = {0};
    unsigned tested = 0, counts[LAP_SIG_CHIRP + 1] = {0};
    /* A fragmented amplitude gate may isolate individual tones. In that case
     * place the FFT windows across the full observed span. */
    if (!nseg || nseg > 100) ++counts[lap_sig_detect_mod(iq, span, rate_hz, ws->buf)];
    unsigned index = 0, next = 0;
    while (tested < 100 && lap_sig_segment(&it, iq, pairs, out->noise_sq, &s)) {
        if (index++ != next) continue;
        uint8_t mod = lap_sig_detect_mod(iq, s, rate_hz, ws->buf);
        if (mod && !counts[mod]++) order[mod] = (uint8_t)tested;
        ++tested;
        next = nseg > 100 ? (unsigned)((uint64_t)tested * (nseg - 1) / 99) : tested;
    }
    for (unsigned type = LAP_SIG_OOK; type <= LAP_SIG_PSK; ++type)
        if (counts[type] > counts[out->mod] ||
            (counts[type] && counts[type] == counts[out->mod] && order[type] < order[out->mod]))
            out->mod = (uint8_t)type;
    uint8_t wavelet_mod = out->mod;
    bool raw_fsk = (uint64_t)raw.minority * 7u >= raw.total && raw.high - raw.low > 5 * raw.spread &&
                   raw.high - raw.low >= 1200;
    bool filtered_fsk = (uint64_t)filtered.minority * 7u >= filtered.total &&
                        filtered.high - filtered.low > 4 * filtered.spread &&
                        filtered.high - filtered.low >= 950;
    if (phase_clock) out->mod = LAP_SIG_FSK;
    else if (env_structured) out->mod = off_level ? LAP_SIG_OOK : LAP_SIG_ASK;
    else if (phase_reversals) out->mod = LAP_SIG_PSK;
    else if (raw_fsk || filtered_fsk || wavelet_mod == LAP_SIG_FSK) out->mod = LAP_SIG_FSK;
    else out->mod = wavelet_mod;
    out->have |= LAP_SIG_HAVE_MOD;
    /* A steady carrier can have enough jitter to fool the period finder. */
    if (continuous && !phase_clock && !env_structured && !phase_reversals && !raw_fsk && !filtered_fsk)
        return LAP_SIG_EUNSURE;
    uint32_t gap = 0;
    if (out->mod == LAP_SIG_OOK && env_structured) {
        uint32_t amp = (uint32_t)(mid > 0 ? mid : 0) * 181u / 32768u;
        if (amp * amp > out->noise_sq) out->noise_sq = amp * amp;
    }
    if (out->mod == LAP_SIG_OOK) gap = lap_sig_ook_gap(iq, pairs, out->noise_sq);
    if (out->mod == LAP_SIG_FSK) lap_sig_prime_fsk(iq, pairs, out, v);
    else {
        /* Seed the Costas loop from the active carrier before slicing the phase. */
        if (use_floor && out->mod == LAP_SIG_PSK && phase_reversals)
            out->offset_hz = lap_sig_carrier(iq, v, pairs, LAP_SIG_NOISE, rate_hz);
        lap_sig_demod_values_at_rate(iq, pairs, out, (float)rate_hz, v);
    }
    uint32_t urh = lap_sig_urh_period(iq, v, pairs, gap, out, hist, plateau, votes);
    if (out->mod == LAP_SIG_FSK) {
        lap_sig_levels_t tones = raw_fsk || !filtered_fsk ? raw : filtered;
        if (!tones.minority || tones.high - tones.low < 256) return LAP_SIG_EUNSURE;
        int c = (tones.high + tones.low) / 2;
        if (!urh || abs(out->center - c) * 10 > tones.high - tones.low) out->center = (int16_t)c;
        out->offset_hz = (float)c * (float)rate_hz / 65536.0f;
        out->deviation_hz = (float)(tones.high - tones.low) * (float)rate_hz / 131072.0f;
        out->have |= LAP_SIG_HAVE_FSK;
        if (out->tolerance > 3) out->tolerance = 3;
        out->sps = lap_sig_fsk_period(iq, v, pairs, rate_hz, out, hist, urh);
    } else {
        if (env_structured && (out->mod == LAP_SIG_OOK || out->mod == LAP_SIG_ASK) &&
            (!urh || out->center < env.low + (env.high - env.low) / 6 ||
             out->center > env.high - (env.high - env.low) / 6)) out->center = (int16_t)mid;
        if (out->mod == LAP_SIG_PSK && (!urh || abs(out->center) > 4096)) out->center = 0;
        if (!urh && !env_structured && out->mod != LAP_SIG_PSK) return LAP_SIG_EUNSURE;
        if (lap_sig_amplitude(out->mod)) out->offset_hz = lap_sig_carrier(iq, v, pairs, out->center, rate_hz);
        lap_sig_run_hist(v, pairs, out, gap, false, hist);
        float seed = lap_sig_period_seed(hist, urh, 0);
        if (seed >= 2.0f) {
            out->sps = lap_sig_refine(v, pairs, out, gap, seed, urh);
            if (lap_sig_amplitude(out->mod) && !env_structured &&
                lap_sig_period_loss(hist, LAP_SIG_RUN_HIST - 1, out->sps) > 0.04f) out->sps = 0.0f;
        }
    }
    out->have |= LAP_SIG_HAVE_CENTER;
    if (urh) out->have |= LAP_SIG_HAVE_TOL;
    if (!(out->sps >= 2.0f)) {
        out->sps = 0.0f;
        return LAP_SIG_EUNSURE;
    }
    out->have |= LAP_SIG_HAVE_SPS | LAP_SIG_HAVE_TOL;
    out->baud = (float)rate_hz / out->sps;
    return LAP_SIG_OK;
}
