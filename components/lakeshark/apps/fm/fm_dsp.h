
#ifndef FM_DSP_H
#define FM_DSP_H

#include <stdint.h>
#include "fm_state.h"

#ifdef __cplusplus
extern "C" {
#endif

#define FM_DSP_CHUNK   4096

typedef struct {

    int16_t lowpassed[FM_DSP_CHUNK];
    int16_t result[FM_DSP_CHUNK / 2 + 4];
    int     lp_len;
    int     result_len;

    int16_t lp_i_hist[6][6];
    int16_t lp_q_hist[6][6];

    int     pre_r, pre_j;

    int     deemph_a;
    int     deemph_avg;

    int     now_lpr;
    int     prev_lpr_index;
    int     rate_out;
    int     rate_out2;

    float   f_deemph;
    float   f_acc;
    int     f_n;

    float   iq_peak;
    float   iq_block_peak;
    /* RMS of the demodulated stream above the voice band, which is what an
       FM noise squelch actually measures: with no carrier the discriminator
       output is loud hiss, and a carrier quietens it. Carrier level alone
       cannot do this job on a wideband IQ block, where a 12.5 kHz channel
       barely moves the peak. */
    float   demod_noise;
    float   noise_hp;
    int     squelch_samples;
    int     squelch_settle_samples;
    /* Hysteresis. Opening and closing on the same number makes one noisy
       block shut the audio and cost a whole qualify window to get back, and
       every one of those splices a silence into the speaker. */
    bool    squelch_is_open;
    uint8_t squelch_setting;
    int     squelch_release_samples;
    float   am_dc;
    /* fm_demod_env's own channel filter: the 256k -> 32k binomial chain the
       other paths use droops unevenly around an off-tune carrier, which bends
       ACARS's AM envelope enough to break frames. */
#define FM_ENV_TAPS 64
    float   env_i[FM_ENV_TAPS], env_q[FM_ENV_TAPS];
    int     env_pos, env_dec;
} fm_dsp_t;

/* The HF meter saturates at full scale, so 100 needs an explicit stop. */
static inline bool fm_level_squelch(float level, int sql)
{
    return sql <= 0 || (sql < 100 && level * 1000.0f >= (float)sql);
}

void fm_dsp_init(fm_dsp_t *s);
int fm_nfm_squelch(fm_dsp_t *s, int threshold_pct, int samples);
/* WFM counts 16 kHz output samples. NFM counts 32 kHz discriminator samples. */
int fm_wfm_squelch(fm_dsp_t *s, int setting, int audio_samples);

/* Both gates open below the threshold. Keep the NFM default and every
   stricter threshold unchanged. The relaxed end stays below the noise floor. */
static inline float fm_nfm_squelch_gate(int sql)
{
    if (sql <= 0) return 99.0f;
    if (sql < 30) return 0.70f + (30 - sql) * 0.003f;
    return sql >= 100 ? 0.0f : (100 - sql) * 0.01f;
}

/* Keep the lower half between the noisy input (0.58) and the measured
   floor (0.96). Allow 0.02 for the release threshold at the loose end. */
static inline float fm_wfm_squelch_gate(int sql)
{
    if (sql <= 0) return 99.0f;
    if (sql <= 50) return 0.92f - sql * 0.004f;
    return sql >= 100 ? 0.0f : (100 - sql) * 0.0144f;
}

/* Inverse for a finger on the quieting trace, whose axis is 1 - noise. */
static inline int fm_squelch_setting(bool wide, float noise)
{
    if (noise >= 1.0f) return 0;
    float sql = wide ? (noise >= 0.72f ? (0.92f - noise) / 0.004f
                                       : 100.0f - noise / 0.0144f)
              : noise > 0.70f ? 30.0f - (noise - 0.70f) / 0.003f
              : 100.0f - noise * 100.0f;
    return sql < 1 ? 1 : sql > 100 ? 100 : (int)(sql + 0.5f);
}

int  fm_demod_iq(fm_dsp_t *s, const uint8_t *iq, int iq_len,
                 float *demod_out, int max);

int  fm_demod_to_audio(fm_dsp_t *s, const float *demod, int n,
                       int16_t *pcm16k, int max);

int  fm_demod_wide(fm_dsp_t *s, const uint8_t *iq, int iq_len,
                   int16_t *pcm16k, int max);
/* The raw wideband discriminator at FM_RTL_RATE (pi = 16384), before
   de-emphasis or decimation: the stereo multiplex wfm_mpx.c reads. It also
   leaves WFM's noise reading in demod_noise, on the same 0 quiet to 1 hiss
   travel NFM's has: how far the envelope is from constant (see fm_dsp.c). */
int  fm_demod_disc(fm_dsp_t *s, const uint8_t *iq, int iq_len,
                   int16_t *disc, int max);

/* Data-only channels use the NFM default for their carrier indicator.
   The WFM reference separates clipped noise and a 6 dB station in tests. */
#define FM_NFM_CARRIER_NOISE 0.70f
#define FM_WFM_CARRIER_NOISE 0.45f

/* The AM envelope at FM_DEMOD_RATE as a float, carrier removed and divided
   by it (100% modulation swings +-1). ACARS's MSK tones ride an AM carrier,
   so this, not the discriminator, is what its decoder reads. */
int fm_demod_env(fm_dsp_t *s, const uint8_t *iq, int iq_len,
                 float *out, int max);
int fm_demod_am(fm_dsp_t *s, const uint8_t *iq, int iq_len,
                int16_t *pcm16k, int max);

float fm_iq_rms(const uint8_t *iq, int iq_len);

#ifdef __cplusplus
}
#endif

#endif
