#ifndef FM_LR_DSP_H
#define FM_LR_DSP_H
#include "fm_dsp.h"
#include <stddef.h>
/* 125 kS/s signed LE IQ -> channel FIR /4 -> polar discriminator -> 32k.
 * Then use the existing FM squelch, tone and 16k de-emphasis/audio stages.
 * Caller owns this state in PSRAM. No allocation or waits in process. */
#define FM_LR_TAPS 81
typedef struct {
    float taps[FM_LR_TAPS], noise_scale;
    bool dc_block;                /* setting: kept across fm_lr_reset    */
    float i[FM_LR_TAPS], q[FM_LR_TAPS];
    float noise_power;
    float prev_i, prev_q, prev_d;
    float am_dc, am_acc;          /* AM: carrier level and the 32k -> 16k pair */
    float dc_i, dc_q;             /* the DC blocker's running mean        */
    unsigned pos, decim, phase, am_n;
    bool have;
} fm_lr_dsp_t;
/* The narrow (source 2) path puts the chip's LO, and its DC leakage, at
 * 0 Hz in the channel. A one-pole DC blocker on the 125k input takes it
 * out: corner about 2.4 Hz, 65 ms to settle, a few multiplies a sample.
 * Off after init; app_fm turns it on for narrow runs only, since the wide
 * path's down-converter already left the LO 144 kHz away. */
#define FM_LR_DC_SHIFT 13          /* mean += (x - mean) / 2^13 */
void fm_lr_set_dc_block(fm_lr_dsp_t *s, bool on);
/* Modes the LR2021's I/Q carries: narrowband FM listening, AM voice (airband),
   and the decoders that read the FM discriminator: pagers, APRS, SAME and
   ACARS. (The chip's own FSK engine heard nothing of a +61 dB pager at
   152.6 MHz that this path decodes.) */
static inline bool fm_lr_mode(int mode) {
    return mode == FM_MODE_WFM || mode == FM_MODE_LISTEN || mode == FM_MODE_AM || mode == FM_MODE_APRS ||
           mode == FM_MODE_SAME || mode == FM_MODE_ACARS ||
           mode == FM_MODE_POCSAG || mode == FM_MODE_FLEX;
}
/* RECEIVER lost lock at 84.0 to 84.6 MHz. Leave the other radio
   applications on their own tuning limits. */
#define FM_LR_MIN_HZ 85000000u
static inline bool fm_lr_supported(uint32_t hz, int mode) {
    if (mode == FM_MODE_WFM) return hz >= 87500000u && hz <= 108000000u;
    return fm_lr_mode(mode) && hz >= FM_LR_MIN_HZ && hz <= 2740000000u;
}
void fm_lr_reset(fm_lr_dsp_t *s);
void fm_lr_init(fm_lr_dsp_t *s, unsigned channel_hz);
int fm_lr_demod(fm_lr_dsp_t *s, fm_dsp_t *fm, const uint8_t *iq,
                size_t bytes, float *out, int capacity);
/* AM envelope through the same channel filter, levelled like fm_demod_am:
   16 kHz PCM straight out. Returns samples written. */
int fm_lr_demod_am(fm_lr_dsp_t *s, fm_dsp_t *fm, const uint8_t *iq,
                   size_t bytes, int16_t *pcm16k, int capacity);
/* The AM envelope at 32 kHz as a float, carrier removed and divided by it
   (100% modulation swings +-1): what ACARS's MSK tones ride on. */
int fm_lr_demod_env(fm_lr_dsp_t *s, fm_dsp_t *fm, const uint8_t *iq,
                    size_t bytes, float *out32k, int capacity);
#endif
