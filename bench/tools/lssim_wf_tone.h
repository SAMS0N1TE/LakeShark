/* LSSIM_WF_TONE=HZ[,HZ..]: single carriers in front of whichever radio the
   screen uses, through that radio's own transform, over a quiet noise floor.
   LSSIM_WF_PROBE=1 then prints where they came out in the picture. */
#ifndef LSSIM_WF_TONE_H
#define LSSIM_WF_TONE_H
#include <stdbool.h>
#include <stdint.h>
#include "apps/fm/fm_spectrum.h"
#include "apps/p25/p25_spectrum.h"

bool lssim_tone_on(void);
int  lssim_tones(double hz[8]);
/* The receivers' spectra from made-up I/Q, in place of lssim_state's bands. */
bool lssim_tone_fm_read(float *out, int n, uint32_t now, fm_spectrum_snapshot_t *snap, uint32_t centre, unsigned zoom, uint32_t view);
bool lssim_tone_p25_read(float *out, int n, uint32_t now, uint32_t age, p25_spectrum_snapshot_t *snap, uint32_t centre, unsigned zoom, uint32_t view);
/* Once a frame: the sweep's next tunes and the LoRa chip's I/Q. */
void lssim_tone_tick(void);
void lssim_tone_feed(void);
void lssim_wf_probe_print(const char *what);
#endif
