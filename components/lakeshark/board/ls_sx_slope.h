#ifndef LS_SX_SLOPE_H
#define LS_SX_SLOPE_H

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#define LS_SX_VOICE_RATE 15625u

#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#endif
#if defined(ESP_PLATFORM) && CONFIG_IDF_TARGET_ESP32P4 && CONFIG_LS_TDP4_UNIVERSAL
#define LS_BOARD_DEVIATION 1
esp_err_t ls_sx_voice_open(uint32_t hz);
void ls_sx_voice_close(void);
/* cap counts pairs. gap marks a discontinuity before the returned block.
   Returns the available contiguous pairs without waiting. */
int ls_sx_voice_read(int16_t *pairs, int cap, bool *gap);
bool ls_sx_voice_active(void);
bool ls_sx_request_filter(int bw, int offset);
#else
#define LS_BOARD_DEVIATION 0
static inline esp_err_t ls_sx_voice_open(uint32_t hz)
{ (void)hz; return ESP_ERR_NOT_SUPPORTED; }
static inline void ls_sx_voice_close(void) {}
static inline int ls_sx_voice_read(int16_t *pairs, int cap, bool *gap)
{ (void)pairs; (void)cap; if (gap) *gap = false; return -1; }
static inline bool ls_sx_voice_active(void) { return false; }
static inline bool ls_sx_request_filter(int bw, int offset)
{ (void)bw; (void)offset; return false; }
#endif

#endif
