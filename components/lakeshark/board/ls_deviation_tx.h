#ifndef LS_DEVIATION_TX_H
#define LS_DEVIATION_TX_H

#include <stddef.h>
#include <stdint.h>
#include "ls_sx_slope.h"

#define LS_DEVIATION_BIT_RATE 100000u
#define LS_DEVIATION_HZ 2500u
#define LS_DEVIATION_POWER_DBM (-9)
#define LS_DEVIATION_POWER_MAX_DBM 22

#if LS_BOARD_DEVIATION
/* MSB-first deviation bits at the nominal bit rate. Use from a TX worker.
   Hold the socket lock from start through end or abort. End sends
   any buffered bits. Abort discards them. */
esp_err_t ls_deviation_tx_start(uint32_t hz, int dbm);
esp_err_t ls_deviation_tx_feed(const uint8_t *packed, size_t len);
esp_err_t ls_deviation_tx_end(void);
void ls_deviation_tx_abort(void);
#else
static inline esp_err_t ls_deviation_tx_start(uint32_t hz, int dbm)
{ (void)hz; (void)dbm; return ESP_ERR_NOT_SUPPORTED; }
static inline esp_err_t ls_deviation_tx_feed(const uint8_t *packed, size_t len)
{ (void)packed; (void)len; return ESP_ERR_NOT_SUPPORTED; }
static inline esp_err_t ls_deviation_tx_end(void) { return ESP_ERR_NOT_SUPPORTED; }
static inline void ls_deviation_tx_abort(void) {}
#endif

#endif
