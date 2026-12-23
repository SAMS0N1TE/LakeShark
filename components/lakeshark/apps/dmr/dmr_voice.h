/* DMR voice: an AMBE+2 codeword to 20 ms of speech, per slot.
 *
 * DMR is two-slot TDMA and the two slots are different conversations, so
 * each carries its own vocoder state - the speech parameters of one frame
 * are the starting point for the next, and crossing them produces noise.
 * Slots are 1-based, as everywhere else in this app.
 *
 * One burst holds three codewords, so a slot delivers 60 ms of audio every
 * 60 ms, in a 30 ms window. The caller is responsible for handing those to
 * the sink in order.
 */
#ifndef LS_DMR_VOICE_H
#define LS_DMR_VOICE_H

#include <stdbool.h>
#include <stdint.h>

#include "dmr.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DMR_PCM_SAMPLES 160u          /* 20 ms at 8 kHz */

/* Every codeword since the start, both slots: the bits Golay corrected in
 * them, and how many came out as a repeat or as silence. */
typedef struct { uint32_t frames, bits_fixed, repeated, silent; } dmr_voice_stats_t;
void dmr_voice_get_stats(dmr_voice_stats_t *out);

/* Drop a slot's vocoder state: at the start of a call, and at its end, so
 * the next call does not begin inside the last one's spectrum. */
void dmr_voice_reset(unsigned slot);

/* One codeword to one frame of PCM.
 *
 * `synthesise` false leaves the vocoder alone and writes silence: the frame
 * still counts towards the error estimate, because it is a measurement of
 * the channel whatever it carries. The caller passes false for an encrypted
 * call unless the operator has asked to hear it, in which case what comes
 * out is noise rather than speech - the bits went through a keystream and
 * the vocoder has no idea.
 *
 * Returns true when `pcm` holds vocoder output. False means silence was
 * written: an erasure the concealer could not cover, a tone frame, a
 * channel too rough to trust, or `synthesise` false. `pcm` is always
 * written either way. */
bool dmr_voice_decode(unsigned slot, const uint8_t frame[DMR_AMBE_BYTES],
                      bool synthesise, int16_t pcm[DMR_PCM_SAMPLES]);

/* A burst that never arrived. Repeats the last good frame, up to three in
 * a row, then returns false with silence - the same cap the P25 path uses,
 * past which a repeat is more recognisable as a stutter than as speech. */
bool dmr_voice_conceal(unsigned slot, int16_t pcm[DMR_PCM_SAMPLES]);

/* The running bit-error estimate for a slot, as the vocoder keeps it:
 * about 0.0 on a clean signal, and above 0.096 the audio is muted. */
float dmr_voice_error_rate(unsigned slot);

/* DMR Basic Privacy key the voice path descrambles with, 0..255. 0 is off
 * and the default. BP is a fixed keyless scramble, not encryption - this
 * only reverses an obfuscation a handset reverses too. Applies to both
 * slots. */
void     dmr_voice_set_bp_key(unsigned key);
unsigned dmr_voice_bp_key(void);

#ifdef __cplusplus
}
#endif

#endif /* LS_DMR_VOICE_H */
