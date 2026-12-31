#ifndef LS_SX_SLOPE_H
#define LS_SX_SLOPE_H

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

/* SX1262 voice receive: complex samples, taken from the chip's sign pins. */
#define LS_SX_VOICE_RATE 31250u
/* The same receiver behind its widest filter: 125 kHz of band, the rate the
   shared I/Q session (lr_wf_session.h) hands out. */
#define LS_SX_WIDE_RATE 125000u

#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#endif
#if defined(LS_SX_IQ_HOST) || (defined(ESP_PLATFORM) && CONFIG_IDF_TARGET_ESP32P4 && CONFIG_LS_TDP4_UNIVERSAL)
#define LS_BOARD_DEVIATION 1
esp_err_t ls_sx_voice_open(uint32_t hz);
/* Read and closed like a voice session; only one of the two runs. */
esp_err_t ls_sx_wide_open(uint32_t hz);
void ls_sx_voice_close(void);
/* I/Q pairs; cap counts pairs. gap marks a discontinuity before the returned block.
   Returns the available contiguous pairs without waiting. */
int ls_sx_voice_read(int16_t *pairs, int cap, bool *gap);
bool ls_sx_voice_active(void);
#else
#define LS_BOARD_DEVIATION 0
static inline esp_err_t ls_sx_voice_open(uint32_t hz)
{ (void)hz; return ESP_ERR_NOT_SUPPORTED; }
static inline esp_err_t ls_sx_wide_open(uint32_t hz)
{ (void)hz; return ESP_ERR_NOT_SUPPORTED; }
static inline void ls_sx_voice_close(void) {}
static inline int ls_sx_voice_read(int16_t *pairs, int cap, bool *gap)
{ (void)pairs; (void)cap; if (gap) *gap = false; return -1; }
static inline bool ls_sx_voice_active(void) { return false; }
#endif

#endif
