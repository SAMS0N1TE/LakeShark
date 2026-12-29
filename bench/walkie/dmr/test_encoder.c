/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "star_dmr_encoder.h"

#include "ambe_vcw.h"
#include "../../../components/p25_phase2/upstream/ambe.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

enum { FRAME = 160, RATE = 8000, BURSTS = 18, SAMPLES = BURSTS * 3 * FRAME, WARMUP = 9 * FRAME };

static star_dmr_encoder_t encoder;
static int16_t input[SAMPLES], output[SAMPLES];

typedef struct {
    float mean_pitch, voiced_share;
    unsigned speech, silence, clipped;
} roundtrip_t;

static roundtrip_t transcode(void)
{
    star_dmr_pcm_t decoder;
    ls_p2_mbe_parms feedback, decoded, enhanced;
    ls_p2_mbe_initMbeParms(&decoded, &feedback, &enhanced);
    star_dmr_encoder_reset(&encoder);
    star_dmr_pcm_reset(&decoder);
    roundtrip_t result = {0};
    float sum_pitch = 0;
    unsigned pitch_frames = 0, uv_samples = 0, harmonic_count = 0;
    for (unsigned burst = 0; burst < BURSTS; ++burst) {
        star_dmr_event_t voice = { .kind = STAR_DMR_VOICE, .first_voice = burst == 0 };
        for (unsigned j = 0; j < 3; ++j) {
            const unsigned at = (burst * 3u + j) * FRAME;
            assert(star_dmr_encode(&encoder, input + at, &voice.frames[j]));
            int indices[9], e0, e1;
            assert(ambe_vcw_decode(voice.frames[j].bytes, indices, &e0, &e1) == 0);
            assert(e0 == 0 && e1 == 0);
            ls_p2_mbe_errs errors = {0};
            assert(ls_p2_mbe_dequantizeAmbe2250Parms(&decoded, &feedback, &errors, indices) == 0);
            assert(decoded.L == encoder.predictor.L && decoded.gamma == encoder.predictor.gamma);
            assert(memcmp(decoded.log2Ml + 1, encoder.predictor.log2Ml + 1,
                          (unsigned)decoded.L * sizeof(float)) == 0);
            ls_p2_mbe_moveMbeParms(&decoded, &feedback);
            if (indices[0] == 124) ++result.silence;
            else {
                assert(indices[0] < 120);
                ++result.speech;
            }
            if (at < WARMUP || indices[0] == 124) continue;
            if (encoder.predictor.Vl[1]) {
                sum_pitch += encoder.predictor.w0 * (float)RATE / (float)(2 * M_PI);
                ++pitch_frames;
            }
            for (int k = 1; k <= encoder.predictor.L; ++k) {
                uv_samples += (unsigned)encoder.predictor.Vl[k];
                ++harmonic_count;
            }
        }
        assert(star_dmr_pcm_decode(&decoder, &voice, output + burst * 3u * FRAME));
    }
    if (pitch_frames) result.mean_pitch = sum_pitch / (float)pitch_frames;
    if (harmonic_count) result.voiced_share = (float)uv_samples / (float)harmonic_count;
    for (unsigned i = WARMUP; i < SAMPLES; ++i)
        if (output[i] >= 32760 || output[i] <= -32760) ++result.clipped;
    return result;
}

static double rms(const int16_t *x, unsigned begin, unsigned end)
{
    double sum = 0;
    for (unsigned i = begin; i < end; ++i) sum += (double)x[i] * x[i];
    return sqrt(sum / (end - begin));
}

static double average(const int16_t *x, unsigned begin, unsigned end)
{
    double sum = 0;
    for (unsigned i = begin; i < end; ++i) sum += x[i];
    return sum / (end - begin);
}

static double goertzel(const int16_t *x, unsigned n, double hz)
{
    const double twice_cos = 2.0 * cos(2.0 * M_PI * hz / RATE);
    double last = 0, older = 0;
    for (unsigned i = 0; i < n; ++i) {
        const double v = x[i] + twice_cos * last - older;
        older = last;
        last = v;
    }
    return last * last + older * older - twice_cos * last * older;
}

static double peak_near(const int16_t *x, unsigned begin, unsigned end, double target)
{
    double power = 0, best = 0;
    for (double f = target - 9; f <= target + 9; f += 0.5) {
        const double candidate = goertzel(x + begin, end - begin, f);
        if (candidate > power) {
            power = candidate;
            best = f;
        }
    }
    return best;
}

static double spectral_error(const int16_t *in, const int16_t *out)
{
    static const unsigned edges[] = {120, 420, 750, 1100, 1650, 2300, 3000, 3800};
    enum { BANDS = sizeof(edges) / sizeof(edges[0]) - 1 };
    double total = 0;
    const double gain = rms(in, WARMUP, SAMPLES) / rms(out, WARMUP, SAMPLES);
    for (unsigned band = 0; band < BANDS; ++band) {
        double a = 1.0, b = 1.0;
        for (unsigned f = edges[band]; f < edges[band + 1]; ++f) {
            a += goertzel(in + WARMUP, SAMPLES - WARMUP, f);
            b += goertzel(out + WARMUP, SAMPLES - WARMUP, f);
        }
        /* Normalize overall gain to evaluate envelope shape independently. */
        const double error = 10 * log10(gain * gain * b / a);
        total += error * error;
    }
    return sqrt(total / BANDS);
}

static void voiced_fixture(double fundamental, double formant1, double formant2, double level)
{
    double weights[57];
    double variance = 0;
    const unsigned count = (unsigned)(3700 / fundamental);
    assert(count < sizeof(weights) / sizeof(weights[0]));
    for (unsigned k = 1; k <= count; ++k) {
        const double hz = fundamental * k;
        const double f1 = (hz - formant1) / 170.0, f2 = (hz - formant2) / 260.0;
        weights[k] = (0.15 + exp(-0.5 * f1 * f1) + 0.70 * exp(-0.5 * f2 * f2)) / sqrt(k);
        variance += weights[k] * weights[k] * 0.5;
    }
    const double gain = level / sqrt(variance);
    for (unsigned i = 0; i < SAMPLES; ++i) {
        const double phase = 2 * M_PI * fundamental * i / RATE;
        double sample = 0;
        for (unsigned k = 1; k <= count; ++k) sample += weights[k] * cos(phase * k + 0.21 * k * k);
        const long value = lround(sample * gain);
        input[i] = (int16_t)(value > INT16_MAX ? INT16_MAX : value < INT16_MIN ? INT16_MIN : value);
    }
}

static void test_voiced(void)
{
    const double fixtures[][3] = {{75, 560, 1400}, {105, 520, 1450}, {182, 360, 2100}, {260, 670, 1920}};
    for (unsigned i = 0; i < sizeof(fixtures) / sizeof(fixtures[0]); ++i) {
        const double f = fixtures[i][0];
        voiced_fixture(f, fixtures[i][1], fixtures[i][2], 2700);
        const roundtrip_t r = transcode();
        const double out_rms = rms(output, WARMUP, SAMPLES);
        const double out_pitch = peak_near(output, WARMUP, SAMPLES, f);
        const double envelope = spectral_error(input, output);
        printf("voiced %.0f Hz: pitch %.2f Hz, PCM peak band %.2f Hz, voiced %.2f, RMS %.0f, envelope %.2f dB\n",
               f, r.mean_pitch, out_pitch, r.voiced_share, out_rms, envelope);
        assert(r.speech == BURSTS * 3u && r.clipped == 0 && r.voiced_share > 0.60f);
        assert(fabs(r.mean_pitch - f) < f * 0.03 && fabs(out_pitch - f) < f * 0.03);
        assert(out_rms > 1700 && out_rms < 3800 && envelope < 6);
    }
}

static void test_transitions(void)
{
    enum { SEGMENT = 18 * FRAME };
    int16_t first[SEGMENT];
    voiced_fixture(115, 520, 1580, 4000);
    memcpy(first, input, sizeof(first));
    voiced_fixture(239, 420, 1650, 8500);
    memcpy(input, first, sizeof(first));
    memset(input + 2 * SEGMENT, 0, SEGMENT * sizeof(*input));
    const roundtrip_t r = transcode();
    const double first_pitch = peak_near(output, WARMUP, SEGMENT, 115);
    const double second_pitch = peak_near(output, SEGMENT + WARMUP, 2 * SEGMENT, 239);
    const double first_rms = rms(output, WARMUP, SEGMENT);
    const double second_rms = rms(output, SEGMENT + WARMUP, 2 * SEGMENT);
    const double quiet = rms(output, 2 * SEGMENT + WARMUP, SAMPLES);
    printf("transition: %.2f -> %.2f Hz, RMS %.0f -> %.0f -> %.2f, clips %u\n",
           first_pitch, second_pitch, first_rms, second_rms, quiet, r.clipped);
    assert(fabs(first_pitch - 115) < 3 && fabs(second_pitch - 239) < 5);
    assert(first_rms > 2500 && second_rms > first_rms * 1.5 && quiet < 12);
    assert(r.silence >= 12 && r.clipped == 0);
}

static void test_unvoiced_and_silence(void)
{
    uint32_t state = UINT32_C(0x3188f4ce);
    int16_t previous = 0;
    for (unsigned i = 0; i < SAMPLES; ++i) {
        state = state * UINT32_C(1664525) + UINT32_C(1013904223);
        const int16_t white = (int16_t)((int)(state >> 19) - 4096);
        input[i] = (int16_t)(white - previous / 2);
        previous = white;
    }
    const roundtrip_t noise = transcode();
    const double noise_rms = rms(output, WARMUP, SAMPLES);
    const double noise_dc = average(output, WARMUP, SAMPLES);
    const double noise_ac = sqrt(noise_rms * noise_rms - noise_dc * noise_dc);
    printf("unvoiced: voiced %.3f, input RMS %.0f, output RMS %.0f, AC RMS %.0f, DC %.0f\n",
           noise.voiced_share, rms(input, WARMUP, SAMPLES), noise_rms, noise_ac, noise_dc);
    assert(noise.speech == BURSTS * 3u && noise.voiced_share < 0.08f && noise.clipped == 0);
    assert(fabs(noise_dc) < 45.0);
    assert(noise_ac > 1700 && noise_ac < 3700);

    memset(input, 0, sizeof(input));
    const roundtrip_t silence = transcode();
    const double silence_rms = rms(output, WARMUP, SAMPLES);
    printf("silence: %u frames, RMS %.2f\n", silence.silence, silence_rms);
    assert(silence.silence == BURSTS * 3u && silence_rms < 10);
}

static void test_reset(void)
{
    star_dmr_codeword_t first, second, unchanged = {{1}};
    star_dmr_encoder_reset(&encoder);
    assert(!star_dmr_encode(NULL, input, &unchanged));
    assert(!star_dmr_encode(&encoder, NULL, &unchanged));
    assert(!star_dmr_encode(&encoder, input, NULL));
    assert(unchanged.bytes[0] == 1);
    assert(star_dmr_encode(&encoder, input, &first));
    assert(star_dmr_encode(&encoder, input, &second));
    star_dmr_encoder_reset(&encoder);
    assert(star_dmr_encode(&encoder, input, &second));
    assert(memcmp(&first, &second, sizeof(first)) == 0);
}

static void benchmark_encoder(void)
{
    enum { REPEAT = 20 };
    voiced_fixture(140, 465, 1540, 3500);
    star_dmr_encoder_reset(&encoder);
    const clock_t start = clock();
    for (unsigned repetition = 0; repetition < REPEAT; ++repetition) {
        for (unsigned i = 0; i < SAMPLES; i += FRAME) {
            star_dmr_codeword_t codeword;
            assert(star_dmr_encode(&encoder, input + i, &codeword));
        }
    }
    const double elapsed = (double)(clock() - start) / CLOCKS_PER_SEC;
    printf("host encoder %.3f ms/frame, workspace %zu B\n",
           elapsed * 1000.0 / (REPEAT * SAMPLES / FRAME), sizeof(encoder));
}

int main(void)
{
    test_voiced();
    test_reset();
    test_transitions();
    test_unvoiced_and_silence();
    benchmark_encoder();
    puts("PASS: StarLight speech PCM to AMBE+2 wire codewords and back");
    return 0;
}
