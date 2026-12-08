#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef struct { uint16_t id, x, y; } ls_touch_contact_t;
/* True only after the backend with stable multi-contact IDs initialized.
   Native frames use the optional internal ls_touch_frame hook. */
bool ls_touch_multitouch(void);
esp_err_t ls_touch_init(void);
/* Native portrait pixels. No-data preserves contact until a release report. */
bool ls_touch_read(uint16_t *x, uint16_t *y, bool *pressed);
/* Reads that failed on the bus or brought a report with a bad checksum,
   since boot. An idle poll returns false from ls_touch_read too and is not
   one of these. LS-1246. */
unsigned ls_touch_bus_errors(void);
/* Runtime-chosen DSI panels (LS_BOARD_PANEL_RUNTIME): a GT911 on the primary
   bus, its address, product ID and reported range. */
esp_err_t ls_touch_gt911_info(uint8_t *addr, char id[5], uint16_t *xres, uint16_t *yres);
#ifdef __cplusplus
}
#endif
