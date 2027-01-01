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
                                       unsigned radius, uint32_t min_runs, bool whole, uint32_t *hist)
{
    lap_sig_fit_t fit = {.loss = INFINITY};
    lap_sig_run_hist(v, n, &p, 0, whole, hist);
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

/* An estimate under way. Its passes over the samples are many, so it can
   stop after any of them and carry on later: at[] says where. Everything
   that has to outlive a stop is in here, and this is in the workspace. */
typedef struct {
    const int8_t *iq;
    int16_t *v;
    uint32_t *hist, *plateau;
    lap_sig_vote_t *votes;
    uint32_t pairs, rate;
    float floor;
    int at[2];
    lap_sig_params_t p;             /* what the caller gets */
    lap_sig_segments_t it;
    lap_sig_segment_t s, longest, span;
    lap_sig_fit_t phase, amplitude;
    lap_sig_levels_t env, raw, filtered;
    uint32_t nseg, gap, urh;
    int mid;
    bool use_floor, continuous, env_structured, env_pulses, off_level;
    bool phase_clock, phase_reversals, raw_fsk, filtered_fsk;
    bool one_tone;                  /* a carrier, keyed or not: no second tone */
    bool unbroken;                  /* and one that never stops or turns over */
    bool switched;                  /* the strength alone shows on/off keying */
    /* the modulation test's votes */
    unsigned tested, index, next, counts[LAP_SIG_CHIRP + 1];
    uint8_t order[LAP_SIG_CHIRP + 1];
    /* the step that is a loop of its own: radii tried, or tolerances */
    lap_sig_params_t slice, before; /* before: what the envelope's own slicing started from */
    unsigned k, radius;
    float period, clock, clock_score;
    unsigned spare;                 /* the slicing to fall back on, and how good it was */
    float spare_score, spare_times;
    uint16_t tolerance;
    bool settled;
} lap_sig_job_t;
_Static_assert(sizeof(lap_sig_job_t) <= LAP_SIG_JOB, "LAP_SIG_JOB is too small");

/* Stop here; the next call goes on from the line below. */
#define LAP_SIG_PAUSE(where) do { (where) = __LINE__; return LAP_SIG_MORE; case __LINE__:; } while (0)

/* Pulses whose strength swings: average it and slice a quarter of the way up. */
static int lap_sig_swinging_pulses(lap_sig_job_t *j)
{
    lap_sig_params_t *slice = &j->slice;
    lap_sig_fit_t fit;
    switch (j->at[1]) {
    case 0:
        *slice = j->p;
        slice->mod = LAP_SIG_OOK;
        slice->center = (int16_t)(j->env.low + (j->env.high - j->env.low) / 4);
        j->period = 0.0f;
        for (slice->tolerance = 12; slice->tolerance >= 4; slice->tolerance -= 4) {
            lap_sig_smooth_ask(j->iq, j->pairs, 0, lap_sig_ask_radius(slice), j->v);
            LAP_SIG_PAUSE(j->at[1]);
            fit = lap_sig_clock_fit(j->v, j->pairs, *slice, 0, 8, false, j->hist);
            if (fit.period > 3.0f * (float)slice->tolerance) {
                const uint32_t level = (uint32_t)(slice->center > 0 ? slice->center : 0) * 181u / 32768u;
                if (level * level > slice->noise_sq) slice->noise_sq = level * level;
                j->p = *slice;
                j->period = fit.period;
                break;
            }
            LAP_SIG_PAUSE(j->at[1]);
        }
    }
    j->at[1] = 0;
    return LAP_SIG_OK;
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
    fit = lap_sig_clock_fit(v + start, end - start, p, 2, 16, true, hist);
    fit.period *= LAP_SIG_PHASE_BLOCK;
    fit.levels = tones;
    return fit;
}

/* How well edges at a period line up, 0 to 1. Rising and falling edges are
   summed apart: a slicing center off to one side moves them against each
   other and stretches every other run, but leaves both in step. */
static float lap_sig_edge_score(const uint32_t *edge, unsigned n, float period, float *apart)
{
    uint32_t step = (uint32_t)(4294967296.0f / period);
    int32_t re[2] = {0}, im[2] = {0};
    for (unsigned i = 0; i < n; ++i) {
        uint32_t phase = edge[i] * step;
        re[i & 1] += lap_sig_sin_q15(phase + 0x40000000u);
        im[i & 1] += lap_sig_sin_q15(phase);
    }
    float a = sqrtf((float)re[0] * (float)re[0] + (float)im[0] * (float)im[0]);
    float b = sqrtf((float)re[1] * (float)re[1] + (float)im[1] * (float)im[1]);
    if (apart) {
        float dot = (float)re[0] * (float)re[1] + (float)im[0] * (float)im[1];
        *apart = a > 0.0f && b > 0.0f ? dot / (a * b) : -1.0f;
    }
    return (a + b) / (32767.0f * (float)n);
}

enum { LAP_SIG_EDGES = 128 };

/* The first edges of one packet, rising and falling in turn. */
static unsigned lap_sig_edges(const int16_t *v, uint32_t n, const lap_sig_params_t *p, uint32_t *edge)
{
    lap_sig_runs_t r = {0, 0, 0, -1, -1};
    unsigned count = 0;
    int state, last = -1;
    uint32_t start = 0, end;
    while (count < LAP_SIG_EDGES && lap_sig_run_next(&r, v, n, p, &state, &end)) {
        uint32_t length = end - start;
        start = end;
        /* Each packet starts its own clock: time one, not a row of them. */
        if (state < 0 && count > 2 && length / 4u > (edge[count - 1] - edge[0]) / (count - 1)) {
            if (count >= 24) break;
            count = 0;
            last = -1;
        }
        /* Edges beside a dropout say nothing; the clock carries on past it. */
        if (state < 0 || r.state < 0 || end >= n || state == last) continue;
        last = state;
        edge[count++] = end;
    }
    return count;
}

/* The best score within reach of a period, and where. */
static float lap_sig_edge_peak(const uint32_t *edge, unsigned n, float *period, float reach, float step)
{
    const float from = *period - reach, to = *period + reach;
    float best = 0.0f, apart;
    for (float t = from; t <= to; t += step) {
        float s = lap_sig_edge_score(edge, n, t, &apart);
        /* Alternating bits line up at two symbols too, half a period apart. */
        if (apart >= 0.0f && s > best) { best = s; *period = t; }
    }
    return best;
}

/* The period at which the edges line up, tried from whole cycles (rising to
   rising edge, two to four symbols), or 0 when none does. */
static float lap_sig_edge_clock(const uint32_t *edge, unsigned count, float least, float jitter, float *score)
{
    enum { FEW = 48, CYCLES = 12 };
    *score = 0.0f;
    if (count < 24) return 0.0f;
    /* A few edges place each candidate, all of them measure it. */
    const unsigned few = count < FEW ? count : FEW;
    const float span = (float)(edge[count - 1] - edge[0]), close = (float)(edge[few - 1] - edge[0]);
    uint32_t tried[CYCLES];
    unsigned ntried = 0;
    float best = 0.0f;
    for (unsigned j = 0; j < CYCLES; ++j) {
        unsigned i = j * (count - 3) / (CYCLES - 1);
        const uint32_t whole = edge[i + 2] - edge[i];
        bool again = false;
        for (unsigned k = 0; k < ntried; ++k) again |= whole + 1u >= tried[k] && whole <= tried[k] + 1u;
        if (again) continue;
        tried[ntried++] = whole;
        for (unsigned k = 2; k <= 4; ++k) {
            float period = (float)whole / (float)k;
            if (period < least) break;
            const float reach = jitter / (float)k + 0.01f * period, square = 0.2f * period * period;
            const float step = fmaxf(square / close, reach / 24.0f);
            if (lap_sig_edge_peak(edge, few, &period, reach, step) < 0.4f) continue;
            const float s = lap_sig_edge_peak(edge, count, &period, step, square / span);
            /* A half or a third of the period lines up as well: keep the longest. */
            if (s > *score * (period > 1.3f * best ? 0.92f : period < best / 1.3f ? 1.09f : 1.0f)) {
                *score = s;
                best = period;
            }
        }
    }
    return best;
}

static float lap_sig_edge_period(const int16_t *v, uint32_t n, const lap_sig_params_t *p,
                                 unsigned radius, uint32_t *edge, float *score)
{
    const unsigned count = lap_sig_edges(v, n, p, edge);
    return lap_sig_edge_clock(edge, count, fmaxf(4.0f, 3.0f * (float)radius), 2.5f, score);
}

/* Average the clock over the whole capture, on the runs that fit it. */
static float lap_sig_edge_refine(const int16_t *v, uint32_t n, const lap_sig_params_t *p, float period)
{
    const float first = period;
    for (unsigned pass = 0; pass < 2; ++pass) {
        uint64_t samples = 0, symbols = 0;
        uint32_t start = 0, end;
        int state, before = -1;
        lap_sig_runs_t r = {0, 0, 0, -1, -1};
        while (lap_sig_run_next(&r, v, n, p, &state, &end)) {
            uint32_t length = end - start;
            float units = (float)length / period, k = roundf(units);
            bool whole = state >= 0 && before >= 0 && r.state >= 0 && end < n;
            before = state;
            start = end;
            if (!whole || k < 1.0f || k > 32.0f || fabsf(units - k) > 0.3f) continue;
            samples += length;
            symbols += (uint32_t)k;
        }
        if (symbols < 16) break;
        period = lap_sig_u64_to_float(samples) / lap_sig_u64_to_float(symbols);
    }
    /* A long way from the edges' own answer, the runs were not this clock's. */
    return fabsf(period - first) <= 0.003f * first ? period : first;
}

static void lap_sig_shape_job(lap_sig_job_t *j, unsigned radius)
{
    memcpy(j->v, (const int16_t *)j->plateau, (size_t)j->pairs * sizeof(*j->v));
    lap_sig_shape_fsk(j->v, j->pairs, j->rate, &j->p, radius, (int32_t *)j->hist);
}

/* Leaves the period in j->period, 0 when there is none. */
static int lap_sig_fsk_period(lap_sig_job_t *j)
{
    static const unsigned radii[] = {0, 2, 5, 11, 21, 31};
    lap_sig_params_t *p = &j->p;
    const uint32_t n = j->pairs;
    float score, edges, seed;
    switch (j->at[1]) {
    case 0:
        j->period = j->clock = j->clock_score = 0.0f;
        j->tolerance = p->tolerance;
        /* Every radius starts from the same phase steps: work them out once.
           The plateaus and votes are counted: their half of the workspace is free. */
        lap_sig_prime_fsk(j->iq, n, p, (int16_t *)j->plateau);
        LAP_SIG_PAUSE(j->at[1]);
        for (j->k = 0; j->k < sizeof(radii) / sizeof(radii[0]); ++j->k) {
            j->radius = radii[j->k];
            if (j->radius && p->deviation_hz >= 0.06f * (float)j->rate) break;
            lap_sig_shape_job(j, j->radius);
            LAP_SIG_PAUSE(j->at[1]);
            p->tolerance = j->radius / 4 > j->tolerance ? (uint16_t)(j->radius / 4) : j->tolerance;
            edges = lap_sig_edge_period(j->v, n, p, j->radius, j->hist, &score);
            if (score > j->clock_score + 0.02f) { j->clock_score = score; j->clock = edges; }
            if (j->clock_score >= 0.9f) break;      /* settled: run lengths have no say */
            LAP_SIG_PAUSE(j->at[1]);
            lap_sig_run_hist(j->v, n, p, 0, false, j->hist);
            seed = lap_sig_period_seed(j->hist, j->urh, j->radius);
            if (!(seed < 2.0f || seed < 3.0f * (float)j->radius) &&
                (!j->radius || lap_sig_fsk_radius(seed, p->deviation_hz, j->rate) + 2 >= j->radius)) j->period = seed;
            LAP_SIG_PAUSE(j->at[1]);
        }
        /* Run lengths mislead when the center is off or noise splits runs; edges
           that agree on a period do not. Noise alone scores under 0.3. */
        j->settled = j->clock_score >= 0.6f;
        if (j->settled) {
            /* Two or three times the period is the clock if it lines up too, once
               filtered to suit it: a short filter can lean its edges out of step. */
            for (j->k = 3; j->k >= 2; --j->k) {
                LAP_SIG_PAUSE(j->at[1]);
                j->radius = lap_sig_fsk_radius(j->clock * (float)j->k, p->deviation_hz, j->rate);
                p->tolerance = j->radius / 4 > j->tolerance ? (uint16_t)(j->radius / 4) : j->tolerance;
                lap_sig_shape_job(j, j->radius);
                LAP_SIG_PAUSE(j->at[1]);
                const unsigned count = lap_sig_edges(j->v, n, p, j->hist);
                if (count < 24) continue;
                float longer = j->clock * (float)j->k;
                const float span = (float)(j->hist[count - 1] - j->hist[0]);
                if (lap_sig_edge_peak(j->hist, count, &longer, 0.004f * longer, 0.2f * longer * longer / span) <
                    0.92f * j->clock_score) continue;
                j->clock = longer;
                break;
            }
            j->period = j->clock;
        }
        p->tolerance = j->tolerance;
        if (j->period < 2.0f) { j->period = 0.0f; break; }
        LAP_SIG_PAUSE(j->at[1]);
        j->radius = lap_sig_fsk_radius(j->period, p->deviation_hz, j->rate);
        if (p->tolerance < j->radius / 4) p->tolerance = (uint16_t)(j->radius / 4);
        lap_sig_shape_job(j, j->radius);
        LAP_SIG_PAUSE(j->at[1]);
        if (j->settled) { j->period = lap_sig_edge_refine(j->v, n, p, j->period); break; }
        lap_sig_run_hist(j->v, n, p, 0, false, j->hist);
        seed = lap_sig_period_seed(j->hist, j->urh, j->radius);
        if (seed >= 2.0f) j->period = seed;
        LAP_SIG_PAUSE(j->at[1]);
        j->period = lap_sig_refine(j->v, n, p, 0, j->period, j->urh);
    }
    j->at[1] = 0;
    return LAP_SIG_OK;
}


/* Whether the frequency inside a stretch switches between two tones to a
   clock. A keyed carrier has one tone and only noise between its pulses. */
static int lap_sig_two_tones(lap_sig_job_t *j, bool *found)
{
    static const unsigned radii[] = {2, 5, 11};
    const uint32_t n = j->longest.end - j->longest.start;
    lap_sig_params_t *p = &j->slice;
    lap_sig_levels_t tones;
    float score;
    *found = false;
    switch (j->at[1]) {
    case 0:
        *p = j->p;
        p->mod = LAP_SIG_FSK;
        for (j->k = 0; j->k < sizeof(radii) / sizeof(radii[0]); ++j->k) {
            lap_sig_prime_fsk(j->iq + 2u * (size_t)j->longest.start, n, p, j->v);
            tones = lap_sig_levels(j->v, n, j->hist, false);
            p->center = (int16_t)((tones.low + tones.high) / 2);
            LAP_SIG_PAUSE(j->at[1]);
            lap_sig_filter_fsk(j->v, n, p->center, radii[j->k], (int32_t *)j->hist);
            tones = lap_sig_levels(j->v, n, j->hist, false);
            if (!((uint64_t)tones.minority * 7u < tones.total || tones.high - tones.low < 950 ||
                  tones.high - tones.low <= 3 * tones.spread)) {
                p->center = (int16_t)((tones.low + tones.high) / 2);
                p->tolerance = (uint16_t)(1 + radii[j->k] / 4);
                if (lap_sig_edge_period(j->v, n, p, radii[j->k], j->hist, &score) > 0.0f && score >= 0.8f) {
                    *found = true;
                    break;
                }
            }
            LAP_SIG_PAUSE(j->at[1]);
        }
    }
    j->at[1] = 0;
    return LAP_SIG_OK;
}

/* How far the phase turns from pair to pair, as a unit vector. Squared, a BPSK
   carrier turns on through its reversals. Signs alone turn by quarters or not at
   all, so the turn over 1 pair is only a start for the one over 2, and on to 16. */
static lap_sig_complex_t lap_sig_turn(const int8_t *iq, uint32_t n)
{
    enum { ENOUGH = 16384 };
    if (n > ENOUGH) {
        iq += 2u * (size_t)((n - ENOUGH) / 2u);
        n = ENOUGH;
    }
    float once_re = 0.0f, once_im = 0.0f, turn = 0.0f;
    for (unsigned lag = 1; lag <= 16 && lag < n; lag *= 2) {
        float re2 = 0.0f, im2 = 0.0f;
        for (uint32_t i = lag; i < n; ++i) {
            const int8_t *b = iq + 2u * (size_t)i, *a = b - 2u * lag;
            const float re = (float)(a[0] * b[0] + a[1] * b[1]), im = (float)(a[0] * b[1] - a[1] * b[0]);
            const float size = re * re + im * im;
            if (!(size > 0.0f)) continue;
            const float inv = 1.0f / sqrtf(size);
            re2 += (re * re - im * im) * inv;
            im2 += 2.0f * re * im * inv;
            if (lag == 1) {
                once_re += re;
                once_im += im;
            }
        }
        if (!(re2 * re2 + im2 * im2 > 0.0f)) return (lap_sig_complex_t){0.0f, 0.0f};
        const float way = (float)lag * turn, whole = 2.0f * LAP_SIG_PI;
        const float off = atan2f(im2, re2) - way;
        turn = (way + off - whole * roundf(off / whole)) / (float)lag;
    }
    /* Half of it has two answers: most pairs turn with the carrier. */
    float re = cosf(0.5f * turn), im = sinf(0.5f * turn);
    if (re * once_re + im * once_im < 0.0f) { re = -re; im = -im; }
    return (lap_sig_complex_t){re, im};
}

enum { LAP_SIG_TURNS = 32, LAP_SIG_FINE = 16 };

/* Edges to a sixteenth of a pair, where the line between two values crosses 0. */
static unsigned lap_sig_fine_edges(const int16_t *v, uint32_t n, uint32_t *edge, unsigned max)
{
    unsigned count = 0;
    for (uint32_t i = 1; i < n && count < max; ++i) {
        const int a = v[i - 1], b = v[i];
        if ((a > 0) == (b > 0)) continue;
        const uint32_t at = i * LAP_SIG_FINE - (uint32_t)(LAP_SIG_FINE * abs(b) / (abs(a) + abs(b) + 1));
        /* Noise near the crossing flips it there and back. */
        if (count && at - edge[count - 1] < LAP_SIG_FINE) { --count; continue; }
        edge[count++] = at;
    }
    return count;
}

/* BPSK, and its symbol period, or 0. Three things have to hold: one carrier
   runs through the whole stretch once its reversals are squared away, it does
   reverse, and the reversals keep a clock. The noise between the pulses of a
   keyed carrier has reversals of a kind but no carrier, two tones have no one
   carrier, and a bare carrier does not reverse. */
static float lap_sig_reversing(const int8_t *iq, uint32_t n, int16_t *v, uint32_t *edge, float *turn, bool *bare)
{
    const uint32_t blocks = n / LAP_SIG_TURNS;
    *bare = false;
    if (blocks < 8) return 0.0f;
    const lap_sig_complex_t step = lap_sig_turn(iq, n);
    if (!(lap_sig_abs(step) > 0.0f)) return 0.0f;
    uint32_t steady = 0, still = 0, high = 0;
    float power[2] = {0.0f, 0.0f};
    lap_sig_complex_t spin = {1.0f, 0.0f}, axis = {1.0f, 0.0f};
    for (uint32_t b = 0; b < blocks; ++b) {
        lap_sig_complex_t z[LAP_SIG_TURNS], w = {0.0f, 0.0f};
        float whole = 0.0f;
        for (unsigned k = 0; k < LAP_SIG_TURNS; ++k) {
            const int8_t *p = iq + 2u * (size_t)(b * LAP_SIG_TURNS + k);
            z[k] = (lap_sig_complex_t){p[0] * spin.re + p[1] * spin.im, p[1] * spin.re - p[0] * spin.im};
            w.re += z[k].re * z[k].re - z[k].im * z[k].im;
            w.im += 2.0f * z[k].re * z[k].im;
            whole += z[k].re * z[k].re + z[k].im * z[k].im;
            spin = lap_sig_mul(spin, step);
        }
        const float size = lap_sig_abs(w), trim = 1.0f / lap_sig_abs(spin);
        spin.re *= trim;
        spin.im *= trim;
        steady += size > 0.6f * whole;
        if (size > 0.0f) {
            /* Half the squared angle, on the side the block before was. */
            lap_sig_complex_t now = {sqrtf(0.5f * fmaxf(0.0f, 1.0f + w.re / size)),
                                     sqrtf(0.5f * fmaxf(0.0f, 1.0f - w.re / size))};
            if (w.im < 0.0f) now.im = -now.im;
            if (now.re * axis.re + now.im * axis.im < 0.0f) { now.re = -now.re; now.im = -now.im; }
            still += now.re * axis.re + now.im * axis.im > 0.95f;
            axis = now;
        }
        for (unsigned k = 0; k < LAP_SIG_TURNS; ++k) {
            const float side = z[k].re * axis.re + z[k].im * axis.im;
            const int value = (int)(128.0f * side);
            power[value > 0] += side * side;
            v[b * LAP_SIG_TURNS + k] = (int16_t)value;
            high += value > 0;
        }
    }
    const uint32_t used = blocks * LAP_SIG_TURNS, low = used - high;
    *turn = (float)lap_sig_angle((int)(step.re * 16384.0f), (int)(step.im * 16384.0f)) / 65536.0f;
    const bool turns = (low < high ? low : high) * 16u >= used;
    *bare = steady * 10u >= blocks * 9u && still * 10u >= blocks * 9u && !turns;
    if (steady * 10u < blocks * 9u || !turns) return 0.0f;
    /* Both ways round it is as strong. What a receiver's filter leaves of a
       mark in the space after it can turn over too, but it is weak. */
    const float a = power[0] * (float)high, b = power[1] * (float)low;
    if (a < 0.4f * b || b < 0.4f * a) return 0.0f;
    const unsigned count = lap_sig_fine_edges(v, used, edge, LAP_SIG_EDGES);
    if (count < 12) return 0.0f;
    /* Nearer two pairs to a symbol than this is jitter keeping the pair clock. */
    const float least = 2.4f * LAP_SIG_FINE;
    float score;
    const float best = lap_sig_edge_clock(edge, count, least, 8.0f, &score);
    return score >= 0.6f && best >= least ? best / LAP_SIG_FINE : 0.0f;
}

/* How steadily the phase turns on either side of a level: 1 for a clean
   carrier, near 0 for noise, whatever the strength of each. */
static void lap_sig_steadiness(const int8_t *iq, const int16_t *v, uint32_t n, int16_t center,
                               lap_sig_complex_t side[2])
{
    float count[2] = {0.0f, 0.0f};
    side[0] = side[1] = (lap_sig_complex_t){0.0f, 0.0f};
    for (uint32_t i = 1; i < n; ++i) {
        const unsigned k = v[i] > center;
        if (k != (v[i - 1] > center)) continue;
        const int8_t *b = iq + 2u * (size_t)i, *a = b - 2;
        const float re = (float)(a[0] * b[0] + a[1] * b[1]), im = (float)(a[0] * b[1] - a[1] * b[0]);
        const float size = re * re + im * im;
        if (!(size > 0.0f)) continue;
        const float inv = 1.0f / sqrtf(size);
        side[k].re += re * inv;
        side[k].im += im * inv;
        count[k] += 1.0f;
    }
    for (unsigned k = 0; k < 2; ++k) if (count[k] > 0.0f) {
        side[k].re /= count[k];
        side[k].im /= count[k];
    }
}

/* The shortest of every other run from one on, but for a stray eighth. */
static float lap_sig_short_run(const uint32_t *edge, unsigned count, unsigned from)
{
    const unsigned all = (count - from) / 2;
    uint32_t best = UINT32_MAX;
    for (unsigned i = from; i + 1 < count; i += 2) {
        const uint32_t run = edge[i + 1] - edge[i];
        unsigned as_short = 0;
        for (unsigned k = from; k + 1 < count; k += 2) as_short += edge[k + 1] - edge[k] <= run;
        if (as_short * 8u > all && run < best) best = run;
    }
    return best < UINT32_MAX ? (float)best : 0.0f;
}

/* The edges of a clock keep any whole part of it as well, and marks stretched
   by a receiver two thirds of it: how many times longer the real one is. What
   a mark gains the space after it loses, so the shortest of each are two
   symbols between them however far the marks are stretched. */
static float lap_sig_longer_clock(const uint32_t *edge, unsigned count, bool mark, float period, float score)
{
    const float on = lap_sig_short_run(edge, count, mark ? 0 : 1), off = lap_sig_short_run(edge, count, mark ? 1 : 0);
    for (unsigned k = 24; k >= 3; --k) {
        const float longer = 0.5f * (float)k * period;
        /* Two thirds is for a mark made longer. One chip on and two off looks
           the same, but for the few longer marks: let those decide. */
        const float enough = k & 1u && on < 0.95f * longer ? 0.99f : 0.92f;
        if (on >= 0.6f * longer && on + off >= 1.6f * longer &&
            lap_sig_edge_score(edge, count, longer, NULL) >= enough * score) return 0.5f * (float)k;
    }
    return 1.0f;
}

/* A keyed carrier where the spaces are not silent: a one-bit receiver keeps
   some of the strength in them, and one that levels its I/Q fills them with
   noise 6 dB under the marks. Averaged over part of a symbol the two sides
   part, and the phase says what each is: a mark turns steadily, a space does
   not. Leaves the period in j->period, 0 when the signal is not keyed. */
static int lap_sig_keyed(lap_sig_job_t *j)
{
    lap_sig_params_t *slice = &j->slice;
    lap_sig_complex_t side[2];
    lap_sig_levels_t env;
    lap_sig_fit_t fit;
    switch (j->at[1]) {
    case 0:
        j->period = j->spare_score = 0.0f;
        for (j->k = 0; j->k <= 12; ++j->k) {
            static const uint8_t tolerance[] = {16, 12, 8, 6, 4, 2};
            const bool last = j->k == 12;
            if (last) {
                if (!(j->spare_score > 0.0f)) break;
                j->k = j->spare;
                j->spare_score = -1.0f;
            }
            *slice = j->p;
            slice->mod = LAP_SIG_OOK;
            slice->tolerance = tolerance[j->k / 2];
            /* Halfway up, then a quarter for marks whose strength swings. */
            lap_sig_smooth_ask(j->iq, j->pairs, 0, lap_sig_ask_radius(slice), j->v);
            env = lap_sig_levels(j->v, j->pairs, j->hist, true);
            slice->center = (int16_t)(env.low + (env.high - env.low) / (j->k & 1u ? 4 : 2));
            LAP_SIG_PAUSE(j->at[1]);
            env = lap_sig_levels(j->v, j->pairs, j->hist, true);
            if ((uint64_t)env.minority * 12u < env.total || env.high - env.low <= 3 * env.spread) continue;
            lap_sig_steadiness(j->iq, j->v, j->pairs, slice->center, side);
            const float on = lap_sig_abs(side[1]), off = lap_sig_abs(side[0]);
            if (on < 0.75f) continue;
            if (off > 0.6f) {
                /* Still the carrier, only weaker? Another tone is not. Nor is the
                   ripple signs leave on a steady one, which has no clean step. */
                if (side[0].re * side[1].re + side[0].im * side[1].im < 0.95f * on * off ||
                    2 * (env.high - env.low) <= 11 * env.spread) continue;
                if (!j->env_structured || !j->off_level) slice->mod = LAP_SIG_ASK;
            } else if (j->k < 10 && lap_sig_edges(j->v, j->pairs, slice, j->hist) >= 8) {
                /* Several marks, that is: one burst may well be two tones, and
                   sliced this finely two tones leave gaps where they change. */
                j->one_tone = true;
            }
            LAP_SIG_PAUSE(j->at[1]);
            fit = lap_sig_clock_fit(j->v, j->pairs, *slice, 0, 8, true, j->hist);
            if (fit.period <= 2.0f * (float)slice->tolerance) {
                /* A few pairs to a symbol round the runs too much: ask the edges. */
                LAP_SIG_PAUSE(j->at[1]);
                fit.period = lap_sig_edge_period(j->v, j->pairs, slice, 0, j->hist, &fit.loss);
                if (fit.loss < 0.6f || fit.period <= 2.0f * (float)slice->tolerance) continue;
                /* Not a clean one: see whether another slicing does better. */
                if (fit.loss < 0.9f && j->spare_score >= 0.0f) {
                    if (fit.loss > j->spare_score) { j->spare_score = fit.loss; j->spare = j->k; }
                    continue;
                }
            }
            /* Marks come out longer than spaces, or shorter: rising and falling
               edges each keep the clock, so let them place it. Every repeat of a
               frame starts a clock of its own: take the one with most edges. */
            const unsigned all = lap_sig_edges(j->v, j->pairs, slice, j->hist);
            unsigned first = 0, count = 0;
            for (unsigned a = 0, b = 1; b <= all; ++b) {
                if (b < all && (float)(j->hist[b] - j->hist[b - 1]) <= 12.0f * fit.period) continue;
                if (b - a > count) { first = a; count = b - a; }
                a = b;
            }
            /* Noise around one long mark has edges too, but no eight symbols. */
            if (count < 8) continue;
            const uint32_t *edge = j->hist + first;
            const float span = (float)(edge[count - 1] - edge[0]);
            if (span < 8.0f * fit.period) continue;
            float period = fit.period;
            const float score = lap_sig_edge_peak(edge, count, &period, 0.1f * period, 0.2f * period * period / span);
            /* A handful of edges is near some clock by chance. */
            if (score < 0.6f + 3.0f / (float)count) continue;
            fit.period = period * lap_sig_longer_clock(edge, count, j->v[edge[0]] > slice->center, period, score);
            const uint32_t level = (uint32_t)(slice->center > 0 ? slice->center : 0) * 181u / 32768u;
            if (slice->mod == LAP_SIG_OOK && level * level > slice->noise_sq) slice->noise_sq = level * level;
            j->p = *slice;
            j->period = fit.period;
            break;
        }
    }
    j->at[1] = 0;
    return LAP_SIG_OK;
}

/* Whether the edges of the values in j->v, sliced as j->p says, keep its clock:
   1 when they do, more when they keep one that many times longer, else 0. */
static float lap_sig_clock_holds(lap_sig_job_t *j)
{
    for (uint32_t i = 0; i < j->pairs; ++i)
        if (j->v[i] == LAP_SIG_NOISE) j->v[i] = 0;      /* a space, not a dropout */
    const unsigned all = lap_sig_edges(j->v, j->pairs, &j->p, j->hist);
    const uint32_t *edge = j->hist;
    unsigned count = 0;
    for (unsigned a = 0, b = 1; b <= all; ++b) {
        if (b < all && (float)(j->hist[b] - j->hist[b - 1]) <= 12.0f * j->p.sps) continue;
        if (b - a > count) { edge = j->hist + a; count = b - a; }
        a = b;
    }
    if (count < 8) return 0.0f;
    const float span = (float)(edge[count - 1] - edge[0]);
    float period = j->p.sps;
    const float score = lap_sig_edge_peak(edge, count, &period, 0.02f * period, 0.2f * period * period / span);
    return score < 0.8f ? 0.0f : lap_sig_longer_clock(edge, count, j->v[edge[0]] > j->p.center, period, score);
}

/* Whether the strength itself goes up and down to a clock, in runs that are
   whole symbols: on/off keying, whatever the phase does where it is weak. The
   dips a filter puts at the reversals of a phase-keyed carrier keep its clock
   too, but a dip and the shortest run beside it make one symbol, not two. A
   one-bit receiver's beat near its own frequency goes up and down as evenly
   as a clock, and every run of it is as long as the next. */
static bool lap_sig_switched(lap_sig_job_t *j)
{
    /* A receiver that levels keeps every mark within some 7 dB of the noise. */
    if (!j->env_pulses || j->env.low * 2 > j->env.high || j->p.snr_db < 10.0f) return false;
    lap_sig_params_t p = j->p;
    p.mod = LAP_SIG_OOK;
    p.center = (int16_t)j->mid;
    p.tolerance = 2;
    lap_sig_smooth_ask(j->iq, j->pairs, 0, 2, j->v);
    const unsigned count = lap_sig_edges(j->v, j->pairs, &p, j->hist);
    if (count < 12) return false;
    const float on = lap_sig_short_run(j->hist, count, 0), off = lap_sig_short_run(j->hist, count, 1);
    float score;
    const float period = lap_sig_edge_clock(j->hist, count, 4.0f, 2.5f, &score);
    unsigned longer = 0;
    for (unsigned i = 1; i < count; ++i) longer += (float)(j->hist[i] - j->hist[i - 1]) >= 1.6f * (i & 1u ? on : off);
    return period > 0.0f && score >= 0.8f && on + off >= 1.6f * period && fminf(on, off) >= 0.5f * period &&
           longer * 12u >= count;
}

enum { LAP_SIG_OPPOSED = 26400 };       /* 145 degrees */

static int lap_sig_apart(int a, int b) { return abs((int16_t)(a - b)); }

/* One pair of a window: its phase, and nothing where it is quiet. */
static inline void lap_sig_step_add(int32_t sum[3], int16_t phase, int sign)
{
    if (phase == LAP_SIG_NOISE) return;
    sum[0] += sign * lap_sig_sin_q15((uint32_t)phase * 65536u + 0x40000000u);
    sum[1] += sign * lap_sig_sin_q15((uint32_t)phase * 65536u);
    sum[2] += sign;
}

/* The steps of the phases in v over windows of h pairs either side: where, and
   by how much. One packet's, as in lap_sig_edges. */
static unsigned lap_sig_steps(const int16_t *v, uint32_t n, unsigned h, uint32_t *edge, int32_t *by)
{
    int32_t sum[2][3] = {{0}};
    unsigned count = 0;
    uint32_t at = 0;
    int32_t best = 0;
    const int least = h >= 12 ? 4550 : 6400;    /* 25 degrees, 35 */
    for (uint32_t i = 0; i < 2 * h && i < n; ++i) lap_sig_step_add(sum[i >= h], v[i], 1);
    for (uint32_t i = h; i + h < n && count < LAP_SIG_EDGES; ++i) {
        /* Between the h pairs before i and the h from i on, 0.6 of each in step. */
        const int a = sum[0][0] / 128, b = sum[0][1] / 128, c = sum[1][0] / 128, d = sum[1][1] / 128;
        const int before = sum[0][2] * 153, after = sum[1][2] * 153;
        int32_t step = 0;
        if (2u * (unsigned)sum[0][2] >= h && 2u * (unsigned)sum[1][2] >= h &&
            a * a + b * b > before * before && c * c + d * d > after * after)
            step = lap_sig_angle((a * c + b * d) / 2048, (a * d - b * c) / 2048);
        if (abs(step) > abs(best)) { best = step; at = i; }
        if (i >= at + h) {
            if (abs(best) >= least) {
                /* A long stop starts a clock of its own. */
                if (count > 2 && (at - edge[count - 1]) / 4u > (edge[count - 1] - edge[0]) / (count - 1)) {
                    if (count >= 24) break;
                    count = 0;
                }
                edge[count] = at;
                by[count++] = best;
            }
            best = step;
            at = i;
        }
        lap_sig_step_add(sum[1], v[i + h], 1);
        lap_sig_step_add(sum[1], v[i], -1);
        lap_sig_step_add(sum[0], v[i], 1);
        lap_sig_step_add(sum[0], v[i - h], -1);
    }
    return count;
}

/* A mark and a space together always last as long, three symbols or more, or all
   the marks are one length and the spaces are not: pulse coding, which phase
   keying would have to do by chance. 0 when it is neither, else which run is
   the mark: 1 the first and every other, 2 the second. */
static unsigned lap_sig_pulse_coded(const uint32_t *edge, unsigned count, float period)
{
    for (unsigned first = 0; first < 2; ++first) {
        unsigned cells = 0, whole = 0, same = 0, kinds = 0;
        uint32_t cell = UINT32_MAX;
        for (unsigned i = first; i + 2 < count; i += 2) if (edge[i + 2] - edge[i] < cell) cell = edge[i + 2] - edge[i];
        const float units = roundf((float)cell / period);
        for (unsigned i = first; i + 2 < count; i += 2) {
            const float k = (float)(edge[i + 2] - edge[i]) / (units * period), run = roundf((float)(edge[i + 1] - edge[i]) / period);
            const float gap = roundf((float)(edge[i + 2] - edge[i + 1]) / period);
            ++cells;
            whole += fabsf(k - roundf(k)) * units < 0.3f;
            same += run == roundf((float)(edge[first + 1] - edge[first]) / period);
            kinds |= gap >= 1.0f && gap < 31.0f ? 1u << (unsigned)gap : 1u;
        }
        if (cells < 12 || !(kinds & (kinds - 1u))) continue;
        if (units >= 3.0f && whole == cells) return first + 1;
        if (same == cells) return first + 1;
    }
    return 0;
}

/* A keyed carrier heard by a receiver that limits: the little that leaks out of
   the transmitter in the spaces comes out as strong as the marks, and only the
   phase tells them apart, by any angle. Some marks come up the other way round
   as well, where the transmitter halves its oscillator anew for each. So look at
   twice the phase: there a phase-keyed carrier does not move, and this one steps
   away and back by turns. The leak is the less steady of the two. A leak half a
   turn from every mark does not show there: for that one look at the phase
   itself, and ask for pulse coding too: phase keying steps like that as well.
   Leaves the period in j->period and the signal in j->p, 0 when it is not so. */
static int lap_sig_leaky(lap_sig_job_t *j)
{
    static const uint8_t reach[] = {24, 12, 6, 3};
    lap_sig_params_t *p = &j->slice;
    switch (j->at[1]) {
    case 0:
        j->period = 0.0f;
        {
        const lap_sig_complex_t step = lap_sig_turn(j->iq + 2u * (size_t)j->longest.start, j->longest.end - j->longest.start);
        if (!(lap_sig_abs(step) > 0.0f)) break;
        j->clock = atan2f(step.im, step.re) / (2.0f * LAP_SIG_PI);
        }
        LAP_SIG_PAUSE(j->at[1]);
        for (j->k = 0; j->k < 2 * sizeof(reach); ++j->k) {
            {
            /* The phases off the carrier, twice or once, and the quiet. */
            const unsigned times = j->k < sizeof(reach) ? 2 : 1;
            const uint32_t turn = (uint32_t)(int32_t)(j->clock * 65536.0f * 32768.0f) * 2u;
            const int gate = (int)lap_sig_isqrt(j->p.noise_sq) * 8;
            int size = 0;
            for (uint32_t i = 0; i < j->pairs + 4; ++i) {
                for (unsigned k = 0; k < 2; ++k) {
                    const uint32_t at = k ? i - 8 : i;
                    if (at >= j->pairs) continue;
                    const int x = abs(j->iq[2u * (size_t)at]), y = abs(j->iq[2u * (size_t)at + 1u]);
                    const int s = x > y ? x + 3 * y / 8 : y + 3 * x / 8;
                    size += k ? -s : s;
                }
                if (i < 4) continue;
                const int8_t *q = j->iq + 2u * (size_t)(i - 4);
                int16_t angle = (int16_t)(times * ((uint32_t)lap_sig_angle(q[0], q[1]) * 65536u - (i - 4) * turn) >> 16);
                if (angle == LAP_SIG_NOISE) ++angle;
                j->v[i - 4] = size > gate ? angle : LAP_SIG_NOISE;
            }
            }
            LAP_SIG_PAUSE(j->at[1]);
            {
            const unsigned h = (unsigned)fminf(64.0f, fmaxf(3.0f, roundf((float)reach[j->k % sizeof(reach)] * (float)j->rate / 125000.0f)));
            const bool once = j->k >= sizeof(reach);
            uint32_t *edge = j->hist;
            int32_t *by = (int32_t *)j->hist + LAP_SIG_EDGES;
            unsigned count = lap_sig_steps(j->v, j->pairs, h, edge, by);
            if (count < 12) continue;
            /* One angle, there and back. */
            int32_t sum = 0;
            unsigned apart = 0, turns = 0;
            for (unsigned i = 0; i < count; ++i) sum += abs(by[i]);
            const int angle = sum / (int)count;
            for (unsigned i = 0; i < count; ++i) {
                apart += abs(abs(by[i]) - angle) > 4600;
                turns += i && (by[i] > 0) != (by[i - 1] > 0);
            }
            const bool opposed = angle >= LAP_SIG_OPPOSED;
            if (apart * 10u > count || (once && !opposed) || (!opposed && turns * 10u < (count - 1) * 8u)) continue;
            /* Two the same way: the one back was missed. */
            if (!opposed) {
                unsigned kept = 1;
                for (unsigned i = 1; i < count; ++i) {
                    if ((by[i] > 0) == (by[kept - 1] > 0)) continue;
                    edge[kept] = edge[i];
                    by[kept++] = by[i];
                }
                count = kept;
            }
            float score;
            const float period = lap_sig_edge_clock(edge, count, fmaxf(4.0f, 1.5f * (float)h), 2.5f, &score);
            if (score < 0.8f || !(period > 0.0f)) continue;
            /* Level between the steps: a tone would go on turning. And how steady. */
            uint32_t still = 0, longest[2] = {0};
            unsigned quieter[2] = {0}, deaf[2] = {0};
            float before = 0.0f;
            for (unsigned i = 0; i + 1 < count; ++i) {
                const uint32_t from = edge[i] + 2, to = edge[i + 1] - 2, length = edge[i + 1] - edge[i];
                if (to < from + 4) { ++still; continue; }
                unsigned quiet = 0;
                for (uint32_t x = edge[i] - h; x < to && x < from + h; ++x) quiet += j->v[x] == LAP_SIG_NOISE;
                deaf[i & 1] += quiet * 4u > h;
                int32_t re[2] = {0}, im[2] = {0};
                const uint32_t half = (to - from) / 2;
                for (uint32_t x = from; x < from + 2 * half; ++x) {
                    if (j->v[x] == LAP_SIG_NOISE) continue;
                    re[x >= from + half] += lap_sig_sin_q15((uint32_t)j->v[x] * 65536u + 0x40000000u) / 64;
                    im[x >= from + half] += lap_sig_sin_q15((uint32_t)j->v[x] * 65536u) / 64;
                }
                while (abs(re[0]) + abs(im[0]) + abs(re[1]) + abs(im[1]) > 32768)
                    for (unsigned k = 0; k < 2; ++k) { re[k] /= 2; im[k] /= 2; }
                const int a = lap_sig_angle(re[0], im[0]), b = lap_sig_angle(re[1], im[1]);
                still += lap_sig_apart(a, b) <= angle / 4 + 1820;
                /* Each run against the one before it: the strength drifts, and some are rough. */
                uint32_t jitter = 0;
                for (uint32_t x = from; x < from + 2 * half; ++x) if (j->v[x] != LAP_SIG_NOISE) jitter += (uint32_t)lap_sig_apart(j->v[x], x < from + half ? a : b);
                const float rough = (float)jitter / (float)(2 * half) + 64.0f;
                if (before > 1.3f * rough) ++quieter[i & 1];
                if (rough > 1.3f * before && before > 0.0f) ++quieter[!(i & 1)];
                before = rough;
                if (length > longest[i & 1]) longest[i & 1] = length;
            }
            if (still * 10u < (count - 1) * 7u) continue;
            /* Which is the mark: not the one a receiver that levels goes deaf in, or the
               steadier, or as the pulses say, or the one without the long pause. */
            const unsigned coded = lap_sig_pulse_coded(edge, count, period);
            unsigned mark = 0;
            if (deaf[1] * 4u > count && deaf[1] > 4u * deaf[0]) mark = 1;
            else if (deaf[0] * 4u > count && deaf[0] > 4u * deaf[1]) mark = 2;
            else if (quieter[0] * 2u > count && quieter[0] > 3u * quieter[1]) mark = 1;
            else if (quieter[1] * 2u > count && quieter[1] > 3u * quieter[0]) mark = 2;
            else if (coded) mark = coded;
            else if (!opposed && !once) mark = longest[0] > longest[1] + (uint32_t)period ? 2 : 1;
            if (!mark || (once && !coded)) continue;
            *p = j->p;
            p->mod = LAP_SIG_OOK;
            p->center = 8192;
            p->tolerance = (uint16_t)fminf(16.0f, fmaxf(1.0f, period / 6.0f));
            p->offset_hz = j->clock * (float)j->rate;
            p->sps = period;
            /* The step into the mark, backwards: from the mark to the leak. */
            const bool up = by[mark == 1 ? 0 : 1] > 0;
            p->leak = (int16_t)(up ? -angle : angle);
            p->leak_times = once ? 1 : 2;
            p->baud = (float)j->rate / period;
            }
            LAP_SIG_PAUSE(j->at[1]);
            lap_sig_leak_values(j->iq, j->pairs, p, (float)j->rate, j->v);
            LAP_SIG_PAUSE(j->at[1]);
            j->before = j->p;
            j->p = *p;
            j->period = lap_sig_clock_holds(j);
            if (j->period > 0.0f) {
                LAP_SIG_PAUSE(j->at[1]);
                lap_sig_leak_values(j->iq, j->pairs, p, (float)j->rate, j->v);
                j->period = lap_sig_edge_refine(j->v, j->pairs, p, j->period * p->sps);
                break;
            }
            j->p = j->before;
        }
    }
    j->at[1] = 0;
    return LAP_SIG_OK;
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

static lap_sig_job_t *lap_sig_job(const lap_sig_ws_t *ws, uint32_t pairs)
{
    return (lap_sig_job_t *)((uint8_t *)ws->buf + (((size_t)pairs * 4u + LAP_SIG_FIXED + 32u + 7u) & ~(size_t)7u));
}

int lap_sig_estimate_begin(const int8_t *iq, uint32_t pairs, uint32_t rate_hz,
                           float floor_power, uint32_t noise_given, lap_sig_ws_t *ws)
{
    if (!iq || !pairs || !rate_hz) return LAP_SIG_EINVAL;
    if (!lap_sig_workspace(ws, lap_sig_ws_need(pairs))) return LAP_SIG_ESPACE;
    lap_sig_job_t *j = lap_sig_job(ws, pairs);
    memset(j, 0, sizeof(*j));
    lap_sig_params_t *out = &j->p;
    out->bits_per_symbol = 1;
    out->pause_symbols = 8;
    j->iq = iq;
    j->pairs = pairs;
    j->rate = rate_hz;
    int16_t *v = (int16_t *)((uint8_t *)ws->buf + LAP_SIG_FIXED);
    memset(v, 0, (size_t)pairs * sizeof(*v));
    lap_sig_mark_gaps(iq, pairs, rate_hz, v);
    uint32_t chunk_noise = lap_sig_noise(iq, pairs, v, ws->buf);
    bool quiet_edge;
    out->noise_sq = lap_sig_edge_noise(iq, pairs, chunk_noise, v, &quiet_edge);
    if (floor_power > 0.0f && floor_power <= 32768.0f) {
        uint32_t peak = lap_sig_floor_peak(floor_power, pairs);
        /* A low ASK plateau can look quiet until compared with the trigger floor. */
        j->use_floor = !chunk_noise || !quiet_edge || out->noise_sq > 4u * peak;
        if (j->use_floor) out->noise_sq = peak;
    }
    if (noise_given) {
        out->noise_sq = noise_given;
        j->use_floor = floor_power > 0.0f && floor_power <= 32768.0f;
    }
    j->v = v;
    j->hist = ws->buf;
    j->plateau = (uint32_t *)(v + ((size_t)pairs + 3u) / 4u * 4u);
    j->votes = (lap_sig_vote_t *)(j->plateau + pairs / 4u + 1u);
    j->span = (lap_sig_segment_t){0, pairs};
    j->amplitude.loss = INFINITY;
    j->p.have = LAP_SIG_HAVE_NOISE;
    j->floor = floor_power;
    return LAP_SIG_OK;
}

static int lap_sig_estimate_run(lap_sig_job_t *j)
{
    float turn;
    int step;
    bool two;
    switch (j->at[0]) {
    case 0:
        j->p.mod = LAP_SIG_FSK;
        j->phase = lap_sig_phase_fit(j->iq, j->pairs, j->v, j->p, j->hist);
        LAP_SIG_PAUSE(j->at[0]);
        while (lap_sig_segment(&j->it, j->iq, j->pairs, j->p.noise_sq, &j->s)) {
            if (!j->nseg) j->span.start = j->s.start;
            j->span.end = j->s.end;
            if (j->s.end - j->s.start > j->longest.end - j->longest.start) j->longest = j->s;
            ++j->nseg;
        }
        j->p.segments = j->nseg < UINT16_MAX ? (uint16_t)j->nseg : UINT16_MAX;
        if (!j->nseg) {
            if (!j->phase.period) return LAP_SIG_ENOSIGNAL;
            j->longest = (lap_sig_segment_t){0, j->pairs};
        }
        j->continuous = j->use_floor && j->longest.start == 0 && j->longest.end == j->pairs;
        j->p.mod = LAP_SIG_ASK;
        LAP_SIG_PAUSE(j->at[0]);
        lap_sig_demod_values(j->iq, j->pairs, &j->p, j->v);
        for (uint32_t i = 0; i < j->pairs; ++i)
            if (j->v[i] == LAP_SIG_NOISE) j->v[i] = 0;
        lap_sig_mark_gaps(j->iq, j->pairs, j->rate, j->v);
        LAP_SIG_PAUSE(j->at[0]);
        j->env = lap_sig_levels(j->v, j->pairs, j->hist, true);
        j->mid = (j->env.high + j->env.low) / 2;
        {
        uint32_t above = 0, on_count = 0, off_runs = 0, off = 0;
        uint64_t signal = 0, noise = 0;
        uint32_t quiet_count = 0;
        for (uint32_t i = 0; i < j->pairs; ++i) {
            if (j->v[i] == LAP_SIG_NOISE) { above = off = 0; continue; }
            uint32_t pw = lap_sig_power(j->iq, i);
            if (j->v[i] > j->mid) {
                if (above && off >= 3) ++off_runs;
                above = i + 1;
                off = 0;
            } else ++off;
            if (pw <= j->p.noise_sq) {
                noise += pw;
                ++quiet_count;
            } else {
                signal += pw;
                ++on_count;
            }
        }
        if (j->use_floor && on_count) {
            float ratio = lap_sig_u64_to_float(signal) / ((float)on_count * j->floor);
            j->p.snr_db = 4.342944819f * logf(ratio);
        } else if (on_count && quiet_count && noise) {
            float ratio = lap_sig_u64_to_float(signal) * (float)quiet_count /
                          ((float)on_count * lap_sig_u64_to_float(noise));
            j->p.snr_db = 4.342944819f * logf(ratio);
        }
        j->env_structured = off_runs >= 3 && (uint64_t)j->env.minority * 12u >= j->env.total &&
                              j->env.high - j->env.low > 4 * j->env.spread;
        j->env_pulses = j->env_structured;
        }
        j->off_level = j->env.low * 181 / 32768 <= (int)lap_sig_isqrt(j->p.noise_sq) + 3 ||
                         (!j->use_floor && j->env.low * 5 < j->env.high);
        LAP_SIG_PAUSE(j->at[0]);
        if (j->env_structured) {
            lap_sig_params_t slice = j->p;
            slice.center = (int16_t)j->mid;
            slice.tolerance = 2;
            j->amplitude = lap_sig_clock_fit(j->v, j->pairs, slice, 0, 3, false, j->hist);
            j->env_structured = j->amplitude.period > 0.0f;
        }
        j->phase_clock = j->phase.period && j->phase.loss < j->amplitude.loss;
        {
        const float deviation = (float)(j->phase.levels.high - j->phase.levels.low) * (float)j->rate / 131072.0f;
        if (j->phase_clock && lap_sig_use_phase_blocks(j->phase.period, deviation, j->rate)) {
            j->p.mod = LAP_SIG_FSK;
            j->p.center = (int16_t)((j->phase.levels.low + j->phase.levels.high) / 2);
            j->p.offset_hz = (float)j->p.center * (float)j->rate / 65536.0f;
            j->p.deviation_hz = deviation;
            j->p.sps = j->phase.period;
            j->p.baud = (float)j->rate / j->p.sps;
            j->p.tolerance = LAP_SIG_PHASE_BLOCK;
            j->p.have |= LAP_SIG_HAVE_MOD | LAP_SIG_HAVE_FSK | LAP_SIG_HAVE_CENTER | LAP_SIG_HAVE_TOL | LAP_SIG_HAVE_SPS;
            return LAP_SIG_OK;
        }
        }
        j->p.mod = LAP_SIG_FSK;
        LAP_SIG_PAUSE(j->at[0]);
        lap_sig_prime_fsk(j->iq, j->pairs, &j->p, j->v);
        LAP_SIG_PAUSE(j->at[0]);
        if (lap_sig_chirp(j->v + j->longest.start, j->longest.end - j->longest.start, j->rate, j->hist, &j->p)) return LAP_SIG_OK;
        LAP_SIG_PAUSE(j->at[0]);
        j->phase_reversals = lap_sig_phase_reversals(j->v + j->longest.start, j->longest.end - j->longest.start, j->hist);
        j->raw = lap_sig_levels(j->v + j->longest.start, j->longest.end - j->longest.start, j->hist, false);
        LAP_SIG_PAUSE(j->at[0]);
        lap_sig_filter_fsk(j->v + j->longest.start, j->longest.end - j->longest.start, (int16_t)((j->raw.low + j->raw.high) / 2), 8, (int32_t *)j->hist);
        LAP_SIG_PAUSE(j->at[0]);
        j->filtered = lap_sig_levels(j->v + j->longest.start, j->longest.end - j->longest.start, j->hist, false);
        j->raw_fsk = (uint64_t)j->raw.minority * 7u >= j->raw.total && j->raw.high - j->raw.low > 5 * j->raw.spread &&
                       j->raw.high - j->raw.low >= 1200;
        j->filtered_fsk = (uint64_t)j->filtered.minority * 7u >= j->filtered.total &&
                            j->filtered.high - j->filtered.low > 4 * j->filtered.spread &&
                            j->filtered.high - j->filtered.low >= 950;
        if (j->env_structured && !j->phase_clock && j->longest.end - j->longest.start >= 256) {
            do {
                LAP_SIG_PAUSE(j->at[0]);
                step = lap_sig_two_tones(j, &two);
            } while (step == LAP_SIG_MORE);
            if (two) j->env_structured = false, j->raw_fsk = true;
        }
        if (!j->phase_clock) {
            LAP_SIG_PAUSE(j->at[0]);
            j->switched = lap_sig_switched(j);
        }
        if (!j->phase_clock && !j->switched) {
            do {
                LAP_SIG_PAUSE(j->at[0]);
                step = lap_sig_leaky(j);
            } while (step == LAP_SIG_MORE);
            if (j->period > 0.0f) {
                j->p.sps = j->period;
                j->p.baud = (float)j->rate / j->period;
                j->p.have |= LAP_SIG_HAVE_MOD | LAP_SIG_HAVE_CENTER | LAP_SIG_HAVE_TOL | LAP_SIG_HAVE_SPS;
                return LAP_SIG_OK;
            }
            LAP_SIG_PAUSE(j->at[0]);
            j->period = lap_sig_reversing(j->iq + 2u * (size_t)j->longest.start, j->longest.end - j->longest.start,
                                          j->v, j->hist, &turn, &j->one_tone);
            j->unbroken = j->one_tone && (j->longest.end - j->longest.start) / 9u >= j->pairs / 10u;
            if (j->period > 0.0f) {
                j->p.mod = LAP_SIG_PSK;
                j->p.center = 0;
                j->p.offset_hz = turn * (float)j->rate;
                j->p.sps = j->period;
                j->p.baud = (float)j->rate / j->period;
                j->p.have |= LAP_SIG_HAVE_MOD | LAP_SIG_HAVE_CENTER | LAP_SIG_HAVE_TOL | LAP_SIG_HAVE_SPS;
                return LAP_SIG_OK;
            }
        }
        if (!j->phase_clock && !j->env_structured) {
            do {
                LAP_SIG_PAUSE(j->at[0]);
                step = lap_sig_keyed(j);
            } while (step == LAP_SIG_MORE);
            if (j->period > 0.0f) {
                j->p.offset_hz = lap_sig_carrier(j->iq, j->v, j->pairs, j->p.center, j->rate);
                j->p.sps = j->period;
                j->p.baud = (float)j->rate / j->period;
                j->p.have |= LAP_SIG_HAVE_MOD | LAP_SIG_HAVE_CENTER | LAP_SIG_HAVE_TOL | LAP_SIG_HAVE_SPS;
                return LAP_SIG_OK;
            }
        }
        if (!j->phase_clock && !j->env_structured && !j->phase_reversals && !j->raw_fsk && !j->filtered_fsk && j->env_pulses && j->off_level) {
            do {
                LAP_SIG_PAUSE(j->at[0]);
                step = lap_sig_swinging_pulses(j);
            } while (step == LAP_SIG_MORE);
            if (j->period > 0.0f) {
                j->p.offset_hz = lap_sig_carrier(j->iq, j->v, j->pairs, j->p.center, j->rate);
                j->p.sps = j->period;
                j->p.baud = (float)j->rate / j->period;
                j->p.have |= LAP_SIG_HAVE_MOD | LAP_SIG_HAVE_CENTER | LAP_SIG_HAVE_TOL | LAP_SIG_HAVE_SPS;
                return LAP_SIG_OK;
            }
        }
        /* The transforms cost more than all the rest: only for a signal nothing above has named. */
        if (!j->phase_clock && !j->env_structured && !j->phase_reversals && !j->raw_fsk && !j->filtered_fsk) {
            j->it = (lap_sig_segments_t){0};
            /* A fragmented amplitude gate may isolate individual tones. In that case
             * place the FFT windows across the full observed span. */
            if (!j->nseg || j->nseg > 100) ++j->counts[lap_sig_detect_mod(j->iq, j->span, j->rate, j->hist)];
            while (j->tested < 100 && lap_sig_segment(&j->it, j->iq, j->pairs, j->p.noise_sq, &j->s)) {
                if (j->index++ != j->next) continue;
                uint8_t mod = lap_sig_detect_mod(j->iq, j->s, j->rate, j->hist);
                if (mod && !j->counts[mod]++) j->order[mod] = (uint8_t)j->tested;
                ++j->tested;
                j->next = j->nseg > 100 ? (unsigned)((uint64_t)j->tested * (j->nseg - 1) / 99) : j->tested;
                LAP_SIG_PAUSE(j->at[0]);
            }
            for (unsigned type = LAP_SIG_OOK; type <= LAP_SIG_PSK; ++type)
                if (j->counts[type] > j->counts[j->p.mod] ||
                    (j->counts[type] && j->counts[type] == j->counts[j->p.mod] && j->order[type] < j->order[j->p.mod]))
                    j->p.mod = (uint8_t)type;
        }
        j->before = j->p;
        {
        const uint8_t wavelet_mod = j->p.mod;
        if (j->phase_clock) j->p.mod = LAP_SIG_FSK;
        else if (j->env_structured) j->p.mod = j->off_level ? LAP_SIG_OOK : LAP_SIG_ASK;
        else if (j->phase_reversals || wavelet_mod == LAP_SIG_PSK) {
            /* Steps near half a turn, and no carrier or clock behind them. */
            j->p.mod = 0;
            return LAP_SIG_EUNSURE;
        }
        else if (j->raw_fsk || j->filtered_fsk || wavelet_mod == LAP_SIG_FSK) j->p.mod = LAP_SIG_FSK;
        else j->p.mod = wavelet_mod;
        }
        /* Its strength may step, but it is not switched off. */
        if (j->unbroken && (j->p.mod == LAP_SIG_OOK || (j->p.mod == LAP_SIG_ASK && 2 * (j->env.high - j->env.low) <= 11 * j->env.spread))) {
            j->p.mod = 0;
            return LAP_SIG_EUNSURE;
        }
        j->p.have |= LAP_SIG_HAVE_MOD;
        /* A steady carrier can have enough jitter to fool the period finder. */
        if (j->continuous && !j->phase_clock && !j->env_structured && !j->phase_reversals && !j->raw_fsk && !j->filtered_fsk)
            return LAP_SIG_EUNSURE;
        LAP_SIG_PAUSE(j->at[0]);
        if (j->p.mod == LAP_SIG_OOK && j->env_structured) {
            uint32_t amp = (uint32_t)(j->mid > 0 ? j->mid : 0) * 181u / 32768u;
            if (amp * amp > j->p.noise_sq) j->p.noise_sq = amp * amp;
        }
        if (j->p.mod == LAP_SIG_OOK) j->gap = lap_sig_ook_gap(j->iq, j->pairs, j->p.noise_sq);
        if (j->p.mod == LAP_SIG_FSK) lap_sig_prime_fsk(j->iq, j->pairs, &j->p, j->v);
        else {
            lap_sig_demod_values_at_rate(j->iq, j->pairs, &j->p, (float)j->rate, j->v);
        }
        LAP_SIG_PAUSE(j->at[0]);
        j->urh = lap_sig_urh_period(j->iq, j->v, j->pairs, j->gap, &j->p, j->hist, j->plateau, j->votes);
        LAP_SIG_PAUSE(j->at[0]);
        if (j->p.mod == LAP_SIG_FSK) {
            {
            const lap_sig_levels_t tones = j->raw_fsk || !j->filtered_fsk ? j->raw : j->filtered;
            if (!tones.minority || tones.high - tones.low < 256) return LAP_SIG_EUNSURE;
            int c = (tones.high + tones.low) / 2;
            if (!j->urh || abs(j->p.center - c) * 10 > tones.high - tones.low) j->p.center = (int16_t)c;
            j->p.offset_hz = (float)c * (float)j->rate / 65536.0f;
            j->p.deviation_hz = (float)(tones.high - tones.low) * (float)j->rate / 131072.0f;
            j->p.have |= LAP_SIG_HAVE_FSK;
            if (j->p.tolerance > 3) j->p.tolerance = 3;
            }
            do {
                LAP_SIG_PAUSE(j->at[0]);
                step = lap_sig_fsk_period(j);
            } while (step == LAP_SIG_MORE);
            /* One tone and no clock: noise between marks, or on a carrier. */
            if (j->one_tone && !j->settled) j->period = 0.0f;
            j->p.sps = j->period;
        } else {
            if (j->env_structured && (j->p.mod == LAP_SIG_OOK || j->p.mod == LAP_SIG_ASK) &&
                (!j->urh || j->p.center < j->env.low + (j->env.high - j->env.low) / 6 ||
                 j->p.center > j->env.high - (j->env.high - j->env.low) / 6)) j->p.center = (int16_t)j->mid;
            if (!j->urh && !j->env_structured) return LAP_SIG_EUNSURE;
            if (lap_sig_amplitude(j->p.mod)) j->p.offset_hz = lap_sig_carrier(j->iq, j->v, j->pairs, j->p.center, j->rate);
        LAP_SIG_PAUSE(j->at[0]);
            lap_sig_run_hist(j->v, j->pairs, &j->p, j->gap, false, j->hist);
            const float seed = lap_sig_period_seed(j->hist, j->urh, 0);
            if (seed >= 2.0f) {
                j->p.sps = lap_sig_refine(j->v, j->pairs, &j->p, j->gap, seed, j->urh);
                if (lap_sig_amplitude(j->p.mod) && !j->env_structured &&
                    lap_sig_period_loss(j->hist, LAP_SIG_RUN_HIST - 1, j->p.sps) > 0.04f) j->p.sps = 0.0f;
            }
        }
        if (j->env_structured && lap_sig_amplitude(j->p.mod)) {
            /* A receiver with a true envelope is done here. One that limits or
               levels leaves noise in the spaces, and its clock does not hold. */
            LAP_SIG_PAUSE(j->at[0]);
            j->spare_times = j->p.sps >= 2.0f ? lap_sig_clock_holds(j) : 0.0f;
            if (j->spare_times != 1.0f) {
                lap_sig_params_t sliced = j->p;
                j->p = j->before;
                j->before = sliced;
                do {
                    LAP_SIG_PAUSE(j->at[0]);
                    step = lap_sig_keyed(j);
                } while (step == LAP_SIG_MORE);
                if (j->period > 0.0f) {
                    j->p.offset_hz = lap_sig_carrier(j->iq, j->v, j->pairs, j->p.center, j->rate);
                    j->p.sps = j->period;
                } else {
                    j->p = j->before;
                    if (j->spare_times > 1.0f) j->p.sps *= j->spare_times;
                }
            }
        }
        else if (lap_sig_amplitude(j->p.mod)) {
            /* Named by its shape alone: only a clock that holds proves it. */
            LAP_SIG_PAUSE(j->at[0]);
            if (!(j->p.sps >= 2.0f) || !(lap_sig_clock_holds(j) > 0.0f)) j->p.sps = 0.0f;
        }
        j->p.have |= LAP_SIG_HAVE_CENTER;
        if (j->urh) j->p.have |= LAP_SIG_HAVE_TOL;
        if (!(j->p.sps >= 2.0f)) {
            j->p.sps = 0.0f;
            return LAP_SIG_EUNSURE;
        }
        j->p.have |= LAP_SIG_HAVE_MOD | LAP_SIG_HAVE_SPS | LAP_SIG_HAVE_TOL;
        j->p.baud = (float)j->rate / j->p.sps;
        return LAP_SIG_OK;
    }
    return LAP_SIG_EINVAL;
}

int lap_sig_estimate_step(lap_sig_ws_t *ws, uint32_t pairs, lap_sig_params_t *out)
{
    if (!out || !lap_sig_workspace(ws, lap_sig_ws_need(pairs))) return LAP_SIG_EINVAL;
    lap_sig_job_t *j = lap_sig_job(ws, pairs);
    const int r = lap_sig_estimate_run(j);
    if (r != LAP_SIG_MORE) *out = j->p;
    return r;
}

int lap_sig_estimate_level(const int8_t *iq, uint32_t pairs, uint32_t rate_hz,
                           float floor_power, uint32_t noise_given, lap_sig_ws_t *ws,
                           lap_sig_params_t *out)
{
    if (!out) return LAP_SIG_EINVAL;
    int r = lap_sig_estimate_begin(iq, pairs, rate_hz, floor_power, noise_given, ws);
    if (r != LAP_SIG_OK) return r;
    do r = lap_sig_estimate_step(ws, pairs, out); while (r == LAP_SIG_MORE);
    return r;
}

int lap_sig_estimate_known(const int8_t *iq, uint32_t pairs, uint32_t rate_hz,
                           float floor_power, lap_sig_ws_t *ws, lap_sig_params_t *p)
{
    if (!p || !(p->sps >= 2.0f)) return LAP_SIG_EINVAL;
    const int r = lap_sig_estimate_begin(iq, pairs, rate_hz, floor_power, 0, ws);
    if (r != LAP_SIG_OK) return r;
    lap_sig_job_t *j = lap_sig_job(ws, pairs);
    lap_sig_params_t *to = &j->p;
    to->mod = p->mod;
    to->sps = p->sps;
    to->baud = (float)rate_hz / p->sps;
    to->tolerance = (uint16_t)fminf(16.0f, p->sps * 0.2f);
    if (lap_sig_amplitude(p->mod)) {
        lap_sig_smooth_ask(iq, pairs, 0, lap_sig_ask_radius(to), j->v);
        /* Before and after the sending is silence, and what leaks in its
           spaces is not: take the levels again from the first mark to the last. */
        uint32_t from = 0, end = pairs;
        for (unsigned pass = 0; pass < 2; ++pass) {
            const lap_sig_levels_t env = lap_sig_levels(j->v + from, end - from, j->hist, true);
            if (!env.minority) return LAP_SIG_EUNSURE;
            to->center = (int16_t)((env.low + env.high) / 2);
            while (from < end && j->v[from] <= to->center) ++from;
            while (end > from && j->v[end - 1] <= to->center) --end;
            if (end - from < 2) return LAP_SIG_EUNSURE;
        }
        const uint32_t level = (uint32_t)(to->center > 0 ? to->center : 0) * 181u / 32768u;
        if (to->mod == LAP_SIG_OOK && level * level > to->noise_sq) to->noise_sq = level * level;
    } else lap_sig_demod_values(iq, pairs, to, j->v);
    p->center = to->center;
    p->noise_sq = to->noise_sq;
    p->tolerance = to->tolerance;
    p->leak = 0;
    p->leak_times = 0;
    if (!(lap_sig_clock_holds(j) > 0.0f)) return LAP_SIG_EUNSURE;
    p->sps = lap_sig_edge_refine(j->v, pairs, to, p->sps);
    p->baud = (float)rate_hz / p->sps;
    return LAP_SIG_OK;
}
