/* FM's WFM mode on an SDR: the 256 kHz discriminator through the stereo
   and RDS decoder (dsp/wfm_mpx.c), mono to the speaker, the station card
   published for the screen (fm_bcast.h), and RDS clock time offered to the
   wall clock when nothing better has set it. Receive task only. */
#ifndef FM_WFM_H
#define FM_WFM_H

#include <stdint.h>
#include <stdbool.h>

#include "fm_dsp.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Mode entry and every retune: PLL, filters and card start over. */
void fm_wfm_reset(void);
/* One I/Q block in, 16 kHz mono out (at most `max`). */
int fm_wfm_block(fm_dsp_t *dsp, bool lr, uint32_t hz, const uint8_t *iq, int iq_len,
                 int16_t *pcm, int max);
/* Leaving WFM: the screen stops showing a station. */
void fm_wfm_idle(void);
/* For the stats line. */
const char *fm_wfm_summary(char *out, int n);

/* Bench capture of about ten seconds of RDS bits, MSB first. The RX task
   fills the fixed buffer and cancels an unfinished capture on retune. */
#define FM_RDS_CAPTURE_BYTES 1485
bool fm_wfm_capture_arm(void);
bool fm_wfm_capture_read(uint8_t bits[FM_RDS_CAPTURE_BYTES]);

#ifdef __cplusplus
}
#endif

#endif
