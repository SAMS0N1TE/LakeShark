/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef LS_DMR_RADIO_H
#define LS_DMR_RADIO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "ls_sx_slope.h"

#define LS_DMR_RADIO_BIT_RATE 67200u
#define LS_DMR_RADIO_PACKET_BYTES 238u
#define LS_DMR_RADIO_AIRTIME_US ((LS_DMR_RADIO_PACKET_BYTES * 8000000u + LS_DMR_RADIO_BIT_RATE - 1u) / LS_DMR_RADIO_BIT_RATE)
#define LS_DMR_RADIO_DEVIATION_HZ 3600u
#define LS_DMR_RADIO_POWER_DBM (-9)
#define LS_DMR_RADIO_MIN_POWER_DBM (-9)
#define LS_DMR_RADIO_MAX_POWER_DBM 22

typedef bool (*ls_dmr_radio_cancel_fn)(void *context);

#if LS_BOARD_DEVIATION || defined(LS_DMR_RADIO_HOST_TEST)
/* Internal board transport. The worker holds the socket lock from begin to
 * end. Prepare preloads a complete MSB-first deviation packet in standby.
 * send_at starts the SetTx SPI command at the calibrated host launch time,
 * using the same monotonic microsecond clock as deadline. The cancellation
 * callback runs on this worker and must return promptly. On success the radio
 * returns to standby for another prepare. On failure the session is closed.
 * begin uses -9 dBm. begin_power accepts the inclusive DMR power range. */
esp_err_t ls_dmr_radio_begin(uint32_t hz);
esp_err_t ls_dmr_radio_begin_power(uint32_t hz, int dbm);
esp_err_t ls_dmr_radio_prepare(const uint8_t *packed, size_t len);
esp_err_t ls_dmr_radio_send_at(int64_t launch_us, int64_t deadline_us,
                              ls_dmr_radio_cancel_fn cancelled, void *context);
esp_err_t ls_dmr_radio_end(void);
#else
static inline esp_err_t ls_dmr_radio_begin(uint32_t hz)
{ (void)hz; return ESP_ERR_NOT_SUPPORTED; }
static inline esp_err_t ls_dmr_radio_begin_power(uint32_t hz, int dbm)
{ (void)hz; (void)dbm; return ESP_ERR_NOT_SUPPORTED; }
static inline esp_err_t ls_dmr_radio_prepare(const uint8_t *packed, size_t len)
{ (void)packed; (void)len; return ESP_ERR_NOT_SUPPORTED; }
static inline esp_err_t ls_dmr_radio_send_at(int64_t launch_us, int64_t deadline_us,
                                            ls_dmr_radio_cancel_fn cancelled, void *context)
{ (void)launch_us; (void)deadline_us; (void)cancelled; (void)context; return ESP_ERR_NOT_SUPPORTED; }
static inline esp_err_t ls_dmr_radio_end(void) { return ESP_OK; }
#endif

#endif
