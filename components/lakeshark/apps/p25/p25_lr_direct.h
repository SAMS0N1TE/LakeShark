#ifndef P25_LR_DIRECT_H
#define P25_LR_DIRECT_H
#include "p25_lr_frontend.h"

/* The LR2021 front end and the demodulator's first filter as one filter.
 *
 * p25_lr_frontend takes IQ16LE at 125 kHz through a 65-tap channel filter
 * (optional) and a linear interpolator to 240 kHz; dsp_process_float_iq then
 * runs a 31-tap low-pass over that and keeps every fifth sample. All three
 * are linear and fixed, so each 48 kHz output is one weighted sum of 125 kHz
 * input samples: 82 of them with the channel filter, 18 without. The weights
 * repeat every 48 outputs (125 inputs), so there are 48 sets.
 *
 * This is that sum: 125 kHz in, the same 48 kHz float I/Q out (to float
 * rounding), for dsp_process_48k_iq. The 240 kHz stream is never made, so
 * only for a receiver that does not need it: C4FM. Phase II's demodulator
 * mixes at 240 kHz and keeps p25_lr_frontend.
 *
 * The weights are built at run time from the two filters they replace (the
 * front end's own taps and the demodulator's low-pass), not stored: 15.7 KB
 * of table would not fit the flash. Allocation-free; the caller owns the
 * struct (19 KB, PSRAM is fine). Single owner. Reset after every
 * discontinuity, as p25_lr_frontend. */
#define P25_LR_DIRECT_PHASES 48
#define P25_LR_DIRECT_TAPS   82
#define P25_LR_DIRECT_BLOCK  320
#define P25_LR_DIRECT_LPF    31     /* dsp_pipeline's DSP_FIR_TAPS, decimating by 5 */

typedef struct {
    unsigned taps;              /* weights in use, 0 until designed */
    unsigned pos, rem, phase, started;
    bool filtered, have_first;
    float fix[6], first[2];
    /* The newest TAPS-1 input pairs of the stream so far, then the block
       being worked on. */
    float hist[(P25_LR_DIRECT_TAPS - 1 + P25_LR_DIRECT_BLOCK) * 2];
    float coef[P25_LR_DIRECT_PHASES][P25_LR_DIRECT_TAPS];
} p25_lr_direct_t;

/* Builds the weights for this front end (as p25_lr_frontend_init left it;
   one that mixes is refused) and this low-pass (dsp_state_t.fir_coeffs),
   and resets. About 56,000 multiply-adds, in single precision (the P4 has
   no double FPU; the decoder's input is the same 1 LSB either way): call it
   when the front end changes kind, not on every retune. */
bool p25_lr_direct_design(p25_lr_direct_t *s, const p25_lr_frontend_t *front,
                          const float lpf[P25_LR_DIRECT_LPF]);
void p25_lr_direct_reset(p25_lr_direct_t *s);
/* Returns output PAIRS at 48 kHz. SIZE_MAX means invalid input or capacity;
   state and output are unchanged then. Max input per call is 125256 bytes.
   peak, when not NULL, gets the level of this input on p25_lr_frontend's
   scale: the largest |I| or |Q| after the channel filter, or of the input
   itself when there is no channel filter. */
size_t p25_lr_direct_process(p25_lr_direct_t *s, const uint8_t *iq, size_t bytes,
                             float *out, size_t capacity_pairs, float *peak);
#endif
