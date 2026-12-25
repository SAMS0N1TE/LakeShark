#ifndef SCAN_ENGINE_H
#define SCAN_ENGINE_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "scan_feedback.h"

#ifdef __cplusplus
extern "C" {
#endif

void scan_engine_init(void);
bool scan_engine_audio_open(void);
/* One lap from the current carrier: NFM squelch or P25 sync, using the
   scan worker's existing per-mode settle/measure window.
   dir is -1 or +1. A stop cancels and locks the current carrier. */
bool scan_engine_seek(uint32_t from_hz, uint32_t step_hz, int dir,
                      uint32_t lo_hz, uint32_t hi_hz);
int scan_engine_seek_direction(void);
void scan_engine_start(void);
void scan_engine_stop(void);
bool scan_engine_active(void);
void scan_engine_set_mixed(bool enabled);
bool scan_engine_mixed(void);
bool scan_engine_decoder_handoff(void);
void scan_engine_set_location(bool enabled);
bool scan_engine_location(void);
bool scan_engine_location_ready(void);
/* A fix within the last 20 minutes: the last area still decides. */
bool scan_engine_location_held(void);
void scan_engine_receiver_status(ls_iq_control_status_t *out);
/**/
/* True while the engine is driving the tuner fast - scanning OR calibrating.
   This, not scan_engine_active(), is what a retune fast-path should test. */
bool scan_engine_sweeping(void);

/* NEXT releases a manual hold. SKIP also locks out this session position
   (a seek visits each position only once). HOLD works during seek too. */
void scan_engine_skip(void);
void scan_engine_next(void);
void scan_engine_hold(bool hold);
bool scan_engine_manual_hold(void);
int scan_engine_candidate(void);
void scan_engine_set_hang_ms(int ms);
/**/
void scan_engine_set_threshold_pct(int pct);
/**/
void scan_engine_set_zone(int zone);
/**/
void scan_engine_set_priority_ms(int ms);

int   scan_engine_current(void);
/* Where the scan stopped on a signal since power-up, newest first. held_ms is
   how long the signal was there, without the hang after it. A stop that HOLD
   made is not one. */
#define SCAN_STOPS_MAX 48
typedef struct { uint32_t hz, at_ms, held_ms; uint8_t mode; } scan_stop_t;
int   scan_engine_stops(scan_stop_t *out, int max);
int   scan_engine_get_hang_ms(void);
/**/
int   scan_engine_get_threshold_pct(void);
/**/
int   scan_engine_get_zone(void);
/**/
int   scan_engine_get_priority_ms(void);

void scan_engine_status(char *buf, size_t n);
scan_phase_t scan_engine_phase(void);

/**/
/* Two ways to scan, the way a handheld does it.
   CHANNELS - the stored list, filtered by zone. Presets.
   BAND     - a bare frequency grid, start/stop/step, no stored channels at
              all. This is the "scan every 12.5 kHz and stop on anything"
              behaviour of a Baofeng, and it is NOT the FM app's SWEEP:
              SWEEP measures a band and plots it, this one STOPS and lets
              you listen, reusing the same hold/hang/squelch path as the
              preset scanner. */
typedef enum {
    SCAN_SRC_CHANNELS = 0,
    SCAN_SRC_BAND     = 1,
} scan_src_t;

void       scan_engine_set_source(scan_src_t src);
scan_src_t scan_engine_get_source(void);
/* step_hz 0 keeps the current step. Returns false if the range is unusable.
   The grid is start, start+step, start+2*step ... up to stop, so the raster is
   fixed by start and step together: put start on the channel lattice you want
   to land on (a multiple of the step from 0 Hz), not on a round MHz. */
bool       scan_engine_set_band(uint32_t start_hz, uint32_t stop_hz, uint32_t step_hz);
void       scan_engine_get_band(uint32_t *start_hz, uint32_t *stop_hz, uint32_t *step_hz);
int        scan_engine_band_steps(void);

/**/
/* Measure the post-demod noise floor and set the NFM squelch (a noise gate in
   percent, higher is more squelch) so it sits margin points of noise below
   it. Runs asynchronously on the scan task (it tunes and blocks), so this
   returns immediately - watch scan_engine_status() for the result. margin < 0
   keeps the current margin. NFM only: squelch is not a P25 concept. */
void       scan_engine_autosquelch(int margin);
int        scan_engine_autosquelch_floor(void);

#ifdef __cplusplus
}
#endif

#endif
