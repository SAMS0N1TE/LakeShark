#ifndef LR_CHIP_WF_H
#define LR_CHIP_WF_H
#include "esp_err.h"
#include <stdbool.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
/* A band off the LoRa radio for a picture, on a task of its own: the LR2021's
 * FFT where the chip can (lr_wide.h), instant RSSI point by point where it
 * cannot. The task holds the radio a few milliseconds at a time and the caller
 * only takes finished rows, so no screen waits for a receiver. The caller has
 * the mesh's radio while this runs, until stop returns or try_stop says so. */
/* A column nothing has been measured in yet, and anything under it. */
#define LR_CHIP_WF_EMPTY (-190.0f)
#define LR_CHIP_WF_MAX 640
typedef struct {
    uint32_t lo_hz, hi_hz;
    int cols;                  /* columns from the chip's FFT; 0 sweeps RSSI */
    int points;                /* RSSI points, also when the chip refuses the FFT */
} lr_chip_wf_cfg_t;
typedef struct {
    uint32_t lo_hz, hi_hz, serial;
    uint32_t period_ms, gap_ms, passes;
    uint32_t points;           /* true points across the band */
    int n;                     /* values in the row */
    bool fft, done;            /* done: a whole row, else a slow one so far */
} lr_chip_wf_row_t;
/* Asked every frame: starts it, moves a running one in place, and says how the
   last one ended (ESP_OK while it runs). */
esp_err_t lr_chip_wf_start(const lr_chip_wf_cfg_t *cfg);
void lr_chip_wf_stop(void);
/* Request stop and reap only when the worker has finished. */
bool lr_chip_wf_try_stop(void);
/* The newest row in dBm, low frequency first, when it is not `seen`. */
bool lr_chip_wf_read(float *dbm, lr_chip_wf_row_t *row, uint32_t seen);
typedef struct {
    bool active; uint32_t hz, rows, frames, frames_per_row;
    esp_err_t error;
} lr_chip_wf_status_t;
void lr_chip_wf_status(lr_chip_wf_status_t *out);
#ifdef __cplusplus
}
#endif
#endif
