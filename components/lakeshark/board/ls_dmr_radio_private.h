/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef LS_DMR_RADIO_PRIVATE_H
#define LS_DMR_RADIO_PRIVATE_H

#include "ls_dmr_radio.h"

typedef struct {
    uint32_t timeout_hz;
    esp_err_t (*open)(uint32_t hz, int dbm);
    esp_err_t (*preload)(const uint8_t *packed);
    esp_err_t (*launch)(uint32_t timeout_ticks, int64_t latest_us);
    esp_err_t (*status)(bool *done);
    esp_err_t (*close)(void);
} ls_dmr_radio_driver_t;

extern const ls_dmr_radio_driver_t ls_dmr_radio_sx;
extern const ls_dmr_radio_driver_t ls_dmr_radio_lr;

#endif
