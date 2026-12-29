
#include "fm_dsp.h"
#include "esp_attr.h"
#include <limits.h>
#include <math.h>
#include <string.h>

#define FM_NBFM_PASSES   3

static inline void cmultiply(int ar, int aj, int br, int bj, int *cr, int *cj)
{
    *cr = ar * br - aj * bj;
    *cj = aj * br + ar * bj;
}

/* The largest magnitude pi4 can still be multiplied by inside an int. */
#define FM_ATAN_LIMIT (INT_MAX / (1 << 12))

static inline int fast_atan2_i(int y, int x)
{
    const int pi4 = (1 << 12), pi34 = 3 * (1 << 12);
    if (x == 0 && y == 0) return 0;

    /* The whole function is one ratio, so form it first and in a width that
       cannot wrap.  pi4 * numerator is what used to leave an int, and on the
       narrowband path it did so on any signal worth listening to: three
       interpolation passes bring an IQ sample to about +/-1024, and the dot
       product of two of those passes FM_ATAN_LIMIT.  The wrap put the angle
       out by up to a fifth of full scale - an impulse in the audio, arriving
       exactly when the signal got strong.

       yabs is taken here too rather than in an int, because negating INT_MIN
       in one is undefined in its own right. */
    const int64_t yabs = y < 0 ? -(int64_t)y : (int64_t)y;
    int64_t num = (x >= 0) ? (int64_t)x - yabs : (int64_t)x + yabs;
    int64_t den = (x >= 0) ? (int64_t)x + yabs : yabs - (int64_t)x;

    /* Halve the ratio until both halves fit, which leaves its value alone and
       costs only resolution - of which there is a large surplus, a thirteen
       bit result being read off a divisor still twenty bits wide.

       The test is on the numerator and the divisor themselves, not on x and
       yabs: two large values close together make a small difference, and
       that case never needed shifting.  Testing the quantity that actually
       has to fit is what makes every input that already worked come back
       bit-identical rather than merely close.

       It cannot divide its way to a zero divisor, because den >= |num| holds
       throughout - for either sign of x, |x -/+ yabs| <= |x| + yabs - so the
       loop stops while den is still at least half the limit. */
    while (num > FM_ATAN_LIMIT || num < -FM_ATAN_LIMIT || den > INT_MAX) {
        num /= 2;
        den /= 2;
    }

    const int base = (x >= 0) ? pi4 : pi34;
    const int angle = base - pi4 * (int)num / (int)den;
    return (y < 0) ? -angle : angle;
}

static inline int polar_disc_fast(int ar, int aj, int br, int bj)
{
    int cr, cj;
    cmultiply(ar, aj, br, -bj, &cr, &cj);
    return fast_atan2_i(cj, cr);
}

static void IRAM_ATTR fifth_order(int16_t *data, int length, int16_t *hist)
{
    int i;
    int16_t a, b, c, d, e, f;
    a = hist[1]; b = hist[2]; c = hist[3]; d = hist[4]; e = hist[5];
    f = data[0];
    data[0] = (a + (b + e) * 5 + (c + d) * 10 + f) >> 4;
    for (i = 4; i < length; i += 4) {
        a = c; b = d; c = e; d = f;
        e = data[i - 2];
        f = data[i];
        data[i / 2] = (a + (b + e) * 5 + (c + d) * 10 + f) >> 4;
    }
    hist[0] = a; hist[1] = b; hist[2] = c; hist[3] = d; hist[4] = e; hist[5] = f;
}

static void IRAM_ATTR low_pass_real(fm_dsp_t *s)
{
    int i = 0, i2 = 0;
    int fast = s->rate_out;
    int slow = s->rate_out2;
    while (i < s->result_len) {
        s->now_lpr += s->result[i];
        i++;
        s->prev_lpr_index += slow;
        if (s->prev_lpr_index < fast) continue;
        s->result[i2] = (int16_t)(s->now_lpr / (fast / slow));
        s->prev_lpr_index -= fast;
        s->now_lpr = 0;
        i2 += 1;
    }
    s->result_len = i2;
}

static void IRAM_ATTR fm_demod(fm_dsp_t *d)
{
    int i, pcm;
    int16_t *lp = d->lowpassed;
    pcm = polar_disc_fast(lp[0], lp[1], d->pre_r, d->pre_j);
    d->result[0] = (int16_t)pcm;
    for (i = 2; i < (d->lp_len - 1); i += 2) {
        pcm = polar_disc_fast(lp[i], lp[i + 1], lp[i - 2], lp[i - 1]);
        d->result[i / 2] = (int16_t)pcm;
    }
    d->pre_r = lp[d->lp_len - 2];
    d->pre_j = lp[d->lp_len - 1];
    d->result_len = d->lp_len / 2;
}

static void IRAM_ATTR deemph_filter(fm_dsp_t *fm)
{
    int i, d;
    int avg = fm->deemph_avg;
    for (i = 0; i < fm->result_len; i++) {
        d = fm->result[i] - avg;
        if (d > 0) avg += (d + fm->deemph_a / 2) / fm->deemph_a;
        else       avg += (d - fm->deemph_a / 2) / fm->deemph_a;
        fm->result[i] = (int16_t)avg;
    }
    fm->deemph_avg = avg;
}

static int IRAM_ATTR load_centered(fm_dsp_t *s, const uint8_t *iq, int iq_len, int bias)
{
    if (iq_len > FM_DSP_CHUNK) iq_len = FM_DSP_CHUNK;
    int ipeak = 0;
    for (int i = 0; i < iq_len; i++) {
        int v = (int)iq[i] - bias;
        s->lowpassed[i] = (int16_t)v;
        int a = v < 0 ? -v : v;
        if (a > ipeak) ipeak = a;
    }
    s->lp_len = iq_len;

    float peak = s->iq_peak * 0.98f;
    float now  = (float)ipeak / 127.0f;
    if (now > s->iq_block_peak) s->iq_block_peak = now;
    if (now > peak) peak = now;
    s->iq_peak = peak > 1.0f ? 1.0f : peak;
    return iq_len;
}

static inline int load_iq(fm_dsp_t *s, const uint8_t *iq, int iq_len)
{
    return load_centered(s, iq, iq_len, 127);
}

void fm_dsp_init(fm_dsp_t *s)
{
    memset(s, 0, sizeof(*s));
    s->squelch_settle_samples = FM_DEMOD_RATE * 64 / 1000;
    s->rate_out  = FM_RTL_RATE;
    s->rate_out2 = FM_AUDIO_RATE;

    s->deemph_a = (int)lround(1.0 / (1.0 - exp(-1.0 / (FM_RTL_RATE * 75e-6))));
    if (s->deemph_a < 1) s->deemph_a = 1;
}

int IRAM_ATTR fm_demod_wide(fm_dsp_t *s, const uint8_t *iq, int iq_len,
                            int16_t *pcm16k, int max)
{
    int out = 0, chunks = 0;
    float noise = 0.0f;
    for (int off = 0; off < iq_len && out < max; off += FM_DSP_CHUNK) {
        int n = iq_len - off;
        if (n > FM_DSP_CHUNK) n = FM_DSP_CHUNK;
        /* Keep the envelope meter alive when the multiplex decoder cannot allocate. */
        fm_demod_disc(s, iq + off, n, NULL, FM_DSP_CHUNK / 2);
        noise += s->demod_noise;
        chunks++;
        deemph_filter(s);
        low_pass_real(s);
        for (int i = 0; i < s->result_len && out < max; i++)
            pcm16k[out++] = s->result[i];
    }
    if (chunks) s->demod_noise = noise / (float)chunks;
    return out;
}

/* WFM'S NOISE READING: HOW FAR THE ENVELOPE IS FROM CONSTANT.

   An FM carrier has a constant envelope, and noise does not: its power is
   exponentially distributed, so the variance of |IQ|^2 over its mean squared
   is 1 with nothing on the dial and falls toward 0 as a carrier rises out of
   it, (2r + 1) / (r + 1)^2 at a carrier-to-noise power ratio r. It reads on
   the same 0 quiet to 1 hiss travel as NFM's discriminator noise.

   The discriminator's own noise above the multiplex was tried first, and on
   dead air it reads whatever the dongle's anti-alias filter leaves near the
   band edge: 1.0 for white noise, 0.44 behind a gentle FIR, which is where a
   weak station sits. The envelope is Gaussian noise's whatever the filter
   shape or the gain. Through synthesised broadcast in 8-bit I/Q
   (test_wfm_rds): dead air 0.96 to 1.0 short of ADC clipping (0.58 with a
   tenth of the samples clipped); a station 6 dB out of the noise 0.15 to 0.36,
   at 12 dB 0.04 to 0.11, at 20 dB 0.02. Three integer multiplies a sample. */
int fm_demod_disc(fm_dsp_t *s, const uint8_t *iq, int iq_len,
                  int16_t *disc, int max)
{
    int out = 0;
    uint64_t sum_p = 0, sum_p2 = 0;
    uint32_t pairs = 0;
    for (int off = 0; off < iq_len && out < max; off += FM_DSP_CHUNK) {
        int n = iq_len - off;
        if (n > FM_DSP_CHUNK) n = FM_DSP_CHUNK;
        load_centered(s, iq + off, n, 128);
        const int16_t *lp = s->lowpassed;
        for (int i = 0; i + 1 < s->lp_len; i += 2) {
            const uint32_t p = (uint32_t)(lp[i] * lp[i] + lp[i + 1] * lp[i + 1]);
            sum_p += p;
            sum_p2 += (uint64_t)p * p;
        }
        pairs += (uint32_t)(s->lp_len / 2);
        fm_demod(s);
        int take = s->result_len;
        if (take > max - out) take = max - out;
        if (disc) memcpy(disc + out, s->result, (size_t)take * sizeof(int16_t));
        out += take;
    }
    s->demod_noise = 1.0f;
    if (pairs > 0 && sum_p > 0)
        s->demod_noise = (float)((double)pairs * (double)sum_p2 /
                                 ((double)sum_p * (double)sum_p) - 1.0);
    /* Clipping can flatten even unmodulated white noise. In the ambiguous
       range check every fourth adjacent pair for a coherent carrier. Center
       at the ADC midpoint so tiny samples do not look correlated at DC. */
    if (pairs >= 512 && s->demod_noise > 0.30f && s->demod_noise < 0.95f) {
        int64_t re = 0, im = 0, power = 0;
        for (uint32_t i = 0; i + 1 < pairs; i += 4) {
            const uint8_t *p = iq + 2 * i;
            int a = 2 * p[0] - 255, b = 2 * p[1] - 255;
            int x = 2 * p[2] - 255, y = 2 * p[3] - 255;
            re += a*x + b*y;
            im += a*y - b*x;
            power += a*a + b*b;
        }
        if ((double)re*re + (double)im*im < 0.01 * (double)power*power)
            s->demod_noise = 1.0f;
    }
    return out;
}

int IRAM_ATTR fm_demod_iq(fm_dsp_t *s, const uint8_t *iq, int iq_len,
                          float *demod_out, int max)
{
    s->iq_block_peak = 0.0f;

    const float k = 3.14159265f / (float)(1 << 14);
    float noise_sum = 0.0f;
    int   noise_n = 0;
    int out = 0;
    for (int off = 0; off < iq_len && out < max; off += FM_DSP_CHUNK) {
        int n = iq_len - off;
        if (n > FM_DSP_CHUNK) n = FM_DSP_CHUNK;
        load_iq(s, iq + off, n);

        /* At minimum gain the ADC can toggle between just 127 and 128.
           Integer shifts in three decimators then turn hiss into DC. Centre
           small blocks on their I and Q means with seven fractional bits.
           At most 16 counts of swing times 128 times eight filter gain. */
        if (s->iq_block_peak <= 8.0f / 127.0f && n >= 2) {
            int si = 0, sq = 0;
            for (int i = 0; i + 1 < n; i += 2) {
                si += s->lowpassed[i];
                sq += s->lowpassed[i + 1];
            }
            si = si * 128 / (n / 2);
            sq = sq * 128 / (n / 2);
            for (int i = 0; i + 1 < n; i += 2) {
                s->lowpassed[i] = s->lowpassed[i] * 128 - si;
                s->lowpassed[i + 1] = s->lowpassed[i + 1] * 128 - sq;
            }
        }
        for (int p = 0; p < FM_NBFM_PASSES; p++) {
            fifth_order(s->lowpassed,     s->lp_len >> p,       s->lp_i_hist[p]);
            fifth_order(s->lowpassed + 1, (s->lp_len >> p) - 1, s->lp_q_hist[p]);
        }
        s->lp_len >>= FM_NBFM_PASSES;
        fm_demod(s);
        for (int i = 0; i < s->result_len && out < max; i++) {
            const float d = (float)s->result[i] * k;
            demod_out[out++] = d;
            /* One-pole high pass, then power. The pole sits well above speech
               so voice contributes little and hiss contributes nearly all. */
            s->noise_hp += 0.25f * (d - s->noise_hp);
            const float hp = d - s->noise_hp;
            noise_sum += hp * hp;
            noise_n++;
        }
    }
    if (noise_n > 0) s->demod_noise = sqrtf(noise_sum / (float)noise_n);
    return out;
}

#define FM_NB_DEEMPH_A   0.30f
/* A tighter manual setting takes effect on this block. Only a fade gets
   the release interval. Keep all timers in discriminator samples so the
   small LR blocks and the USB blocks use the same time constants. */
static int noise_gate(fm_dsp_t *s, int sql, int samples, float gate, int release_ms)
{
    if (samples <= 0) return 0;
    const bool changed = sql != s->squelch_setting;
    s->squelch_setting = (uint8_t)sql;
    const bool settling = s->squelch_settle_samples > 0;
    if (settling) s->squelch_settle_samples -= samples;
    if (sql <= 0 || sql >= 100 || settling || (changed && s->demod_noise >= gate)) {
        s->squelch_samples = s->squelch_release_samples = 0;
        s->squelch_is_open = sql <= 0;
        return s->squelch_is_open;
    }
    if (s->squelch_is_open) {
        if (s->demod_noise <= gate + 0.02f) s->squelch_release_samples = 0;
        else if ((s->squelch_release_samples += samples) >= FM_DEMOD_RATE * release_ms / 1000) {
            s->squelch_is_open = false;
            s->squelch_samples = s->squelch_release_samples = 0;
        }
    } else if (s->demod_noise >= gate) {
        s->squelch_samples = 0;
    } else if ((s->squelch_samples += samples) >= FM_DEMOD_RATE * 64 / 1000) {
        s->squelch_is_open = true;
        s->squelch_release_samples = 0;
    }
    return s->squelch_is_open;
}

int fm_nfm_squelch(fm_dsp_t *s, int sql, int samples)
{
    return noise_gate(s, sql, samples, fm_nfm_squelch_gate(sql), 64);
}

int fm_wfm_squelch(fm_dsp_t *s, int sql, int audio_samples)
{
    return noise_gate(s, sql, audio_samples * (FM_DEMOD_RATE / FM_AUDIO_RATE),
                      fm_wfm_squelch_gate(sql), 160);
}

#define FM_NB_SCALE      9000.0f
int fm_demod_to_audio(fm_dsp_t *s, const float *demod, int n,
                      int16_t *pcm16k, int max)
{
    int out = 0;
    for (int i = 0; i < n; i++) {
        s->f_deemph += FM_NB_DEEMPH_A * (demod[i] - s->f_deemph);

        s->f_acc += s->f_deemph;
        if (++s->f_n < 2) continue;
        float a = (s->f_acc * 0.5f) * FM_NB_SCALE;
        s->f_acc = 0.0f; s->f_n = 0;
        if (a > 32767.0f) a = 32767.0f;
        if (a < -32768.0f) a = -32768.0f;
        if (out < max) pcm16k[out++] = (int16_t)a;
        else break;
    }
    return out;
}

/* Windowed-sinc low-pass, 10 kHz at FM_RTL_RATE, unity gain. */
static float s_env_taps[FM_ENV_TAPS];
static void env_taps_init(void)
{
    if (s_env_taps[FM_ENV_TAPS / 2] != 0.0f) return;
    const float fc = 10000.0f / (float)FM_RTL_RATE;
    float sum = 0.0f;
    for (int k = 0; k < FM_ENV_TAPS; ++k) {
        const float n = (float)k - (FM_ENV_TAPS - 1) * 0.5f;
        const float v = n != 0.0f ? sinf(2.0f * 3.14159265f * fc * n) / (3.14159265f * n)
                                  : 2.0f * fc;
        s_env_taps[k] = v * (0.54f - 0.46f * cosf(2.0f * 3.14159265f * k / (FM_ENV_TAPS - 1)));
        sum += s_env_taps[k];
    }
    for (int k = 0; k < FM_ENV_TAPS; ++k) s_env_taps[k] /= sum;
}

int fm_demod_env(fm_dsp_t *s, const uint8_t *iq, int iq_len,
                 float *out_env, int max)
{
    env_taps_init();
    s->iq_block_peak = 0.0f;
    const int decim = FM_RTL_RATE / FM_DEMOD_RATE;
    int out = 0, ipeak = 0;
    for (int p = 0; p + 1 < iq_len && out < max; p += 2) {
        const int vi = (int)iq[p] - 127, vq = (int)iq[p + 1] - 127;
        const int a = vi < 0 ? -vi : vi;
        if (a > ipeak) ipeak = a;
        s->env_i[s->env_pos] = (float)vi;
        s->env_q[s->env_pos] = (float)vq;
        s->env_pos = (s->env_pos + 1) % FM_ENV_TAPS;
        if (++s->env_dec < decim) continue;
        s->env_dec = 0;
        float re = 0.0f, im = 0.0f;
        int j = s->env_pos;
        for (int k = 0; k < FM_ENV_TAPS; ++k) {
            re += s_env_taps[k] * s->env_i[j];
            im += s_env_taps[k] * s->env_q[j];
            if (++j == FM_ENV_TAPS) j = 0;
        }
        const float magnitude = sqrtf(re * re + im * im);
        if (s->am_dc <= 0.0f) s->am_dc = magnitude;
        s->am_dc += 0.002f * (magnitude - s->am_dc);
        out_env[out++] = (magnitude - s->am_dc) / (s->am_dc + 1e-3f);
    }
    const float now = (float)ipeak / 127.0f;
    s->iq_block_peak = now;
    if (now > s->iq_peak) s->iq_peak = now > 1.0f ? 1.0f : now;
    return out;
}

int fm_demod_am(fm_dsp_t *s, const uint8_t *iq, int iq_len,
                int16_t *pcm16k, int max)
{
    int out = 0;
    for (int off = 0; off < iq_len && out < max; off += FM_DSP_CHUNK) {
        int n = iq_len - off;
        if (n > FM_DSP_CHUNK) n = FM_DSP_CHUNK;
        n &= ~1;
        if (n < 16) break;
        load_iq(s, iq + off, n);
        for (int p = 0; p < FM_NBFM_PASSES; ++p) {
            fifth_order(s->lowpassed, s->lp_len >> p, s->lp_i_hist[p]);
            fifth_order(s->lowpassed + 1, (s->lp_len >> p) - 1, s->lp_q_hist[p]);
        }
        const int len = s->lp_len >> FM_NBFM_PASSES;
        for (int i = 0; i + 1 < len; i += 2) {
            const float re = s->lowpassed[i], im = s->lowpassed[i + 1];
            const float magnitude = sqrtf(re * re + im * im);
            if (s->am_dc <= 0.0f) s->am_dc = magnitude;
            s->am_dc += 0.002f * (magnitude - s->am_dc);
            s->f_acc += (magnitude - s->am_dc) * (10000.0f / (s->am_dc + 1.0f));
            if (++s->f_n < 2) continue;
            float sample = s->f_acc * 0.5f;
            s->f_acc = 0;
            s->f_n = 0;
            if (sample > 32767) sample = 32767;
            if (sample < -32768) sample = -32768;
            pcm16k[out++] = (int16_t)sample;
            if (out >= max) break;
        }
    }
    return out;
}

float fm_iq_rms(const uint8_t *iq, int iq_len)
{
    if (iq_len < 2) return 0.0f;
    uint64_t sumsq = 0;
    int n = 0;
    for (int p = 0; p + 1 < iq_len; p += 2) {
        int di = (int)iq[p]     - 128;
        int dq = (int)iq[p + 1] - 128;
        sumsq += (uint64_t)(di * di) + (uint64_t)(dq * dq);
        n++;
    }
    if (n == 0) return 0.0f;
    float ms = (float)sumsq / (float)(2 * n);
    float rms = sqrtf(ms) / 127.5f;
    return rms > 1.0f ? 1.0f : rms;
}
