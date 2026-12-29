/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "star_dmr_encoder.h"

#include "../../../p25_phase2/upstream/ambe.h"

#include <math.h>
#include <string.h>

/* The decoder defines these wire quantizers. Reference the existing tables
 * so encoder and decoder use the same quantizers and share the module data. */
extern const float AmbeW0table[120];
extern const float AmbeLtable[120];
extern const int AmbeVuv[32][8];
extern const int AmbeLmprbl[57][4];
extern const float AmbeDg[32];
extern const float AmbePRBA24[512][3];
extern const float AmbePRBA58[128][4];
extern const float AmbeHOCb5[32][4];
extern const float AmbeHOCb6[16][4];
extern const float AmbeHOCb7[16][4];
extern const float AmbeHOCb8[8][4];

enum {
    FRAME = STAR_DMR_PCM_FRAME_SAMPLES,
    WINDOW = FRAME * 2,
    FFT = 512,
    BINS = FFT / 2,
    MIN_LAG = 19,
    MAX_LAG = 124,
    MAX_HARMONICS = 56,
    ALL_UNVOICED = 16,
    SILENCE = 124,
};

_Static_assert(FFT == sizeof(((star_dmr_encoder_t *)0)->real) / sizeof(float), "encoder FFT workspace");

static float minf(float a, float b) { return a < b ? a : b; }
static float maxf(float a, float b) { return a > b ? a : b; }
static float limitf(float value, float lo, float hi) { return minf(maxf(value, lo), hi); }
static float log_amplitude(float value) { return logf(value) * (float)M_LOG2E; }

void star_dmr_encoder_reset(star_dmr_encoder_t *encoder)
{
    if (!encoder) return;
    memset(encoder, 0, sizeof(*encoder));
    ls_p2_mbe_parms current, enhanced;
    ls_p2_mbe_initMbeParms(&current, &encoder->predictor, &enhanced);
}

static bool feed(star_dmr_encoder_t *encoder, const int16_t *pcm)
{
    memcpy(encoder->history, encoder->history + FRAME, FRAME * sizeof(float));
    float energy = 0, peak = 0;
    for (unsigned i = 0; i < FRAME; ++i) {
        const float value = pcm[i];
        const float filtered = value - encoder->dc_input + 0.99f * encoder->dc_output;
        encoder->dc_input = value;
        encoder->dc_output = filtered;
        encoder->history[FRAME + i] = filtered;
        energy += filtered * filtered;
        peak = maxf(peak, fabsf(filtered));
    }
    return energy < FRAME * 14.0f * 14.0f && peak < 64.0f;
}

static float analyze_pitch(star_dmr_encoder_t *encoder, float *confidence)
{
    /* Slightly whiten the waveform before correlation. Compare the same
     * recent interval at each lag so a falling envelope cannot favor long
     * periods merely by throwing away the louder part of the frame. */
    float *signal = encoder->imag;
    signal[0] = encoder->history[0];
    for (unsigned i = 1; i < WINDOW; ++i)
        signal[i] = encoder->history[i] - 0.65f * encoder->history[i - 1];
    enum { FIRST = WINDOW - FRAME - 16, LAST = WINDOW - 16 };
    float reference = 0;
    for (unsigned i = FIRST; i < LAST; i += 2) reference += signal[i] * signal[i];
    float corr[MAX_LAG + 2];
    for (unsigned lag = MIN_LAG - 1; lag <= MAX_LAG + 1; ++lag) {
        float dot = 0, past = 0;
        for (unsigned i = FIRST; i < LAST; i += 2) {
            const float x = signal[i - lag];
            dot += signal[i] * x;
            past += x * x;
        }
        corr[lag] = dot / sqrtf(reference * past + 1.0f);
    }
    float strongest = 0;
    for (unsigned i = MIN_LAG; i <= MAX_LAG; ++i) {
        if (corr[i] >= corr[i - 1] && corr[i] >= corr[i + 1]) strongest = maxf(strongest, corr[i]);
    }
    unsigned winner = 0;
    float score = 0;
    for (unsigned i = MIN_LAG; i <= MAX_LAG; ++i) {
        const float at = corr[i];
        if (at < maxf(0.43f, strongest - 0.10f) || at < corr[i - 1] || at < corr[i + 1]) continue;
        /* Prefer an earlier comparable peak over a multiple of the true
         * period. A small continuity term settles near octave crossings. */
        float rank = at - 0.00115f * (float)i;
        if (encoder->pitch > 0) {
            const float relative = fabsf((float)i - encoder->pitch) / encoder->pitch;
            rank += 0.065f * maxf(0.0f, 1.0f - 4.0f * relative);
        }
        if (rank > score) {
            score = rank;
            winner = i;
        }
    }
    if (!winner) {
        *confidence = 0;
        encoder->pitch = encoder->pitch ? 0.75f * encoder->pitch + 15.0f : 60.0f;
        return encoder->pitch;
    }
    const float curvature = corr[winner - 1] - 2.0f * corr[winner] + corr[winner + 1];
    const float shift = curvature < -0.0001f ?
        limitf(0.5f * (corr[winner - 1] - corr[winner + 1]) / curvature, -0.5f, 0.5f) : 0;
    *confidence = corr[winner];
    encoder->pitch = (float)winner + shift;
    return encoder->pitch;
}

static unsigned pitch_index(float period)
{
    const float frequency = 1.0f / period;
    unsigned best = 0;
    float score = 1.0f;
    for (unsigned i = 0; i < 120u; ++i) {
        const float distance = fabsf(AmbeW0table[i] - frequency);
        if (distance < score) {
            best = i;
            score = distance;
        }
    }
    return best;
}

static void spectrum(star_dmr_encoder_t *encoder)
{
    float *re = encoder->real, *im = encoder->imag;
    const float step = (float)(2 * M_PI) / (WINDOW - 1);
    const float rotate = 2.0f * cosf(step);
    float wave = 1.0f, previous = cosf(step);
    /* Initialize in FFT bit-reversed order, including zero padding. */
    for (unsigned i = 0, bitrev = 0; i < FFT; ++i) {
        re[bitrev] = i < WINDOW ? encoder->history[i] * 0.5f * (1.0f - wave) : 0;
        im[bitrev] = 0;
        const float next = rotate * wave - previous;
        previous = wave;
        wave = next;
        unsigned mask = FFT / 2;
        while (mask && (bitrev & mask)) {
            bitrev ^= mask;
            mask >>= 1;
        }
        bitrev ^= mask;
    }
    for (unsigned size = 2; size <= FFT; size *= 2) {
        const float angle = -(float)(2 * M_PI) / (float)size;
        const float cosine = cosf(angle), sine = sinf(angle);
        const unsigned half = size / 2;
        float wr = 1, wi = 0;
        for (unsigned j = 0; j < half; ++j) {
            for (unsigned i = j; i < FFT; i += size) {
                const unsigned k = i + half;
                const float r = wr * re[k] - wi * im[k];
                const float q = wr * im[k] + wi * re[k];
                re[k] = re[i] - r;
                im[k] = im[i] - q;
                re[i] += r;
                im[i] += q;
            }
            const float next = wr * cosine - wi * sine;
            wi = wr * sine + wi * cosine;
            wr = next;
        }
    }
    /* Use the imaginary work array for the integral of the power spectrum.
     * Shifting the integration edge by half a bin assigns its power around
     * the bin center rather than to the interval starting there. */
    float accumulated = 0;
    for (unsigned i = 0; i <= BINS; ++i) {
        re[i] = re[i] * re[i] + im[i] * im[i];
        im[i] = accumulated;
        accumulated += re[i];
    }
    im[BINS + 1] = accumulated;
}

static float integral(const star_dmr_encoder_t *encoder, float edge)
{
    const float shifted = limitf(edge + 0.5f, 0.0f, (float)BINS + 0.5f);
    const unsigned bin = (unsigned)shifted;
    return encoder->imag[bin] + encoder->real[bin] * (shifted - (float)bin);
}

static float band_power(const star_dmr_encoder_t *encoder, float center, float width)
{
    return maxf(0.0f, integral(encoder, center + width) - integral(encoder, center - width));
}

static unsigned voicing(const star_dmr_encoder_t *encoder, float f0, unsigned count,
                        float confidence, float *powers)
{
    const float spacing = f0 * FFT;
    float votes[8] = {0};
    const float floor = encoder->imag[BINS + 1] * 0.000001f + 1.0f;
    for (unsigned i = 0; i < count; ++i) {
        const float center = (float)(i + 1u) * spacing;
        const float band = band_power(encoder, center, 0.50f * spacing);
        powers[i] = band;
        if (confidence < 0.43f) continue;
        const float core = band_power(encoder, center, 0.27f * spacing);
        const float flank = band_power(encoder, center - 0.5f * spacing, 0.135f * spacing) +
                            band_power(encoder, center + 0.5f * spacing, 0.135f * spacing);
        const float contrast = (core - flank) / (core + flank + floor);
        const float vote = limitf(contrast + 1.15f * (confidence - 0.64f) - 0.25f, -1, 1);
        const unsigned group = (unsigned)((float)(i + 1u) * 16.0f * f0);
        votes[group] += vote * sqrtf(band + floor);
    }
    unsigned winner = ALL_UNVOICED;
    float score = 0;
    for (unsigned i = 0; i < 32u; ++i) {
        float total = 0;
        for (unsigned j = 0; j < 8u; ++j) total += (float)AmbeVuv[i][j] * votes[j];
        if (total > score) {
            score = total;
            winner = i;
        }
    }
    return winner;
}

/* Calculate one DCT-II coefficient with the same normalization as the
 * decoder's inverse transform. The recurrence needs two cosines per row. */
static float coefficient(const float *v, unsigned n, unsigned order)
{
    const float angle = (float)M_PI * (float)order / (float)n;
    const float rotate = 2.0f * cosf(angle);
    float wave = cosf(0.5f * angle), prev = wave, sum = 0;
    for (unsigned i = 0; i < n; ++i) {
        sum += wave * v[i];
        const float next = rotate * wave - prev;
        prev = wave;
        wave = next;
    }
    return sum / (float)n;
}

static unsigned nearest(const float *target, const void *table, unsigned entries,
                        unsigned stride, unsigned count)
{
    unsigned best = 0;
    float cost = INFINITY;
    for (unsigned i = 0; i < entries; ++i) {
        const unsigned char *bytes = table;
        const float *row = (const float *)(bytes + i * stride * sizeof(float));
        float distance = 0;
        for (unsigned j = 0; j < count; ++j) {
            const float error = target[j] - row[j];
            distance += error * error;
        }
        if (distance < cost) {
            cost = distance;
            best = i;
        }
    }
    return best;
}

static float previous_log(const ls_p2_mbe_parms *predictor, unsigned harmonic, unsigned count)
{
    const float at = (float)predictor->L * (float)harmonic / (float)count;
    const unsigned i = (unsigned)at;
    const float left = predictor->log2Ml[i ? i : 1u];
    const float right = predictor->log2Ml[i < (unsigned)predictor->L ? i + 1u : i];
    return left + (right - left) * (at - (float)i);
}

static void envelope_indices(const float *residual, unsigned count, int *indices)
{
    static const void *const codebook[] = { &AmbeHOCb5, &AmbeHOCb6, &AmbeHOCb7, &AmbeHOCb8 };
    static const unsigned entries[] = {32, 16, 16, 8};
    float pair[8];
    unsigned start = 0;
    for (unsigned j = 0; j < 4u; ++j) {
        const unsigned length = (unsigned)AmbeLmprbl[count][j];
        const float *block = residual + start;
        const float mean = coefficient(block, length, 0);
        const float edge = (float)M_SQRT2 * coefficient(block, length, 1);
        pair[2u * j] = mean + edge;
        pair[2u * j + 1u] = mean - edge;
        const unsigned order = length < 6u ? length : 6u;
        float detail[4];
        for (unsigned k = 2; k < order; ++k) detail[k - 2u] = coefficient(block, length, k);
        indices[5u + j] = (int)nearest(detail, codebook[j], entries[j], 4u, order - 2u);
        start += length;
    }
    float shape[7];
    for (unsigned k = 0; k < 7u; ++k) shape[k] = coefficient(pair, 8u, k + 1u);
    indices[3] = (int)nearest(shape, &AmbePRBA24, 512u, 3u, 3u);
    indices[4] = (int)nearest(shape + 3, &AmbePRBA58, 128u, 4u, 4u);
}

static bool dequantize(star_dmr_encoder_t *encoder, ls_p2_mbe_parms *decoded, const int *indices)
{
    ls_p2_mbe_errs errors = {0};
    return ls_p2_mbe_dequantizeAmbe2250Parms(decoded, &encoder->predictor, &errors, indices) == 0;
}

static bool emit(star_dmr_encoder_t *encoder, const int *indices, star_dmr_codeword_t *out)
{
    ls_p2_mbe_parms decoded = {0};
    if (!dequantize(encoder, &decoded, indices) || !star_dmr_ambe_pack(indices, out)) return false;
    encoder->predictor = decoded;
    return true;
}

static void analyze_envelope(star_dmr_encoder_t *encoder, float f0, unsigned count,
                             const float *powers, int *indices)
{
    float residual[MAX_HARMONICS];
    float total = 0;
    for (unsigned i = 0; i < count; ++i) total += powers[i];
    /* Parseval yields band RMS; the model uses peak sinusoid amplitudes.
     * Match the receiver's PCM gain and account for the random-phase
     * synthesis gain on unvoiced harmonics. */
    const float scale = 4.0f / (FFT * (0.375f * (WINDOW - 1)) * 49.0f);
    const float floor = maxf(1.0f, total * 0.00025f / (float)count);
    const float unvoiced_peak = 2.0f * 0.2046f / sqrtf((float)(2 * M_PI) * f0);
    const float unvoiced_log = log_amplitude(unvoiced_peak);
    float mean = 0;
    for (unsigned i = 0; i < count; ++i) {
        const unsigned band = (unsigned)((float)(i + 1u) * 16.0f * f0);
        float target = 0.5f * log_amplitude((powers[i] + floor) * scale);
        if (!AmbeVuv[indices[1]][band]) target -= unvoiced_log;
        residual[i] = target - 0.65f * previous_log(&encoder->predictor, i + 1u, count);
        mean += target;
    }
    envelope_indices(residual, count, indices);

    /* Correct overall gain after choosing the spectral-shape codewords.
     * This keeps a narrow spectral peak from being buried by the large
     * low-energy part of a geometric mean. */
    const float prior_gain = 0.5f * encoder->predictor.gamma;
    float target_gain = mean / (float)count + 0.5f * log_amplitude((float)count);
    float delta = target_gain - prior_gain;
    indices[2] = (int)nearest(&delta, &AmbeDg, 32u, 1u, 1u);
    ls_p2_mbe_parms decoded = {0};
    if (!dequantize(encoder, &decoded, indices)) return;
    float estimated = 0;
    for (unsigned i = 1; i <= count; ++i) {
        const float peak = decoded.Ml[i] * (decoded.Vl[i] ? 1.0f : 2.0f);
        estimated += peak * peak;
    }
    const float adjustment = 0.5f * log_amplitude(maxf(1.0f, total * scale) / maxf(0.001f, estimated));
    target_gain = decoded.gamma + limitf(adjustment, -2.0f, 3.0f);
    delta = target_gain - prior_gain;
    indices[2] = (int)nearest(&delta, &AmbeDg, 32u, 1u, 1u);
}

bool star_dmr_encode(star_dmr_encoder_t *encoder, const int16_t pcm[FRAME], star_dmr_codeword_t *out)
{
    if (!encoder || !pcm || !out || encoder->predictor.L < 9 || encoder->predictor.L > MAX_HARMONICS)
        return false;
    int indices[9] = {0};
    if (feed(encoder, pcm)) {
        indices[0] = SILENCE;
        encoder->pitch = 0;
        return emit(encoder, indices, out);
    }
    float confidence;
    indices[0] = (int)pitch_index(analyze_pitch(encoder, &confidence));
    const float f0 = AmbeW0table[indices[0]];
    const unsigned count = (unsigned)AmbeLtable[indices[0]];
    spectrum(encoder);
    float powers[MAX_HARMONICS];
    indices[1] = (int)voicing(encoder, f0, count, confidence, powers);
    analyze_envelope(encoder, f0, count, powers, indices);
    return emit(encoder, indices, out);
}
