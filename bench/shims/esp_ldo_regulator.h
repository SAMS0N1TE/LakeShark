/* Host shim: the on-chip LDO channel API, left to the test to define. */
#ifndef LS_SHIM_ESP_LDO_REGULATOR_H
#define LS_SHIM_ESP_LDO_REGULATOR_H

#include "esp_err.h"

typedef struct esp_ldo_channel_t *esp_ldo_channel_handle_t;

typedef struct {
    int chan_id;
    int voltage_mv;
    struct { unsigned adjustable : 1; unsigned owned_by_hw : 1; } flags;
} esp_ldo_channel_config_t;

esp_err_t esp_ldo_acquire_channel(const esp_ldo_channel_config_t *config, esp_ldo_channel_handle_t *out);
esp_err_t esp_ldo_release_channel(esp_ldo_channel_handle_t chan);

#endif
