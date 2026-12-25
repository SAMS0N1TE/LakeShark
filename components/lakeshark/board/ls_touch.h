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
/* The M5Stack Tab5's ST7121/ST7123 touch at 0x55: its firmware version
   (1 ST7121, 3 ST7123), which names the panel. */
esp_err_t ls_touch_st71xx_fw(uint8_t *fw);
enum { LS_ST_MAX_SLOTS = 10, LS_ST_RECORD_BYTES = 7 };
typedef struct {
    uint32_t seq; /* Completed reports since open. Zero until the first report. */
    uint8_t adv, slots;
    uint8_t records[LS_ST_MAX_SLOTS][LS_ST_RECORD_BYTES];
} ls_st_report_t;
/* Snapshot of the sampler's last report. Reading the chip here would
   acknowledge a report behind the sampler's back. */
esp_err_t ls_touch_st71xx_snapshot(ls_st_report_t *out);
/* RC4's five-record view of the same snapshot. max is the hardware slot count. */
esp_err_t ls_touch_st71xx_raw(uint8_t *adv, uint8_t *max, uint8_t rec[35]);
/* Runtime-chosen panels: poll and init counts since boot. */
typedef struct {
    uint32_t reads, fails;  /* ls_touch_read answered / failed */
    uint32_t events;        /* reports passed on: contacts or a lift */
    uint32_t opens;         /* controller found and opened */
    uint8_t  kind;          /* 0 none, 1 GT911, 2 ST7121/ST7123, 3 CST3530 */
    /* ST7121/ST7123: contacts in the last report (resting ones included),
       the first one's native position, and contacts set aside as resting. */
    uint8_t  contacts;
    uint16_t raw_x, raw_y;
    uint32_t rests;
    uint32_t presses, releases; /* transitions sent to the single-point reader */
} ls_touch_stats_t;
void ls_touch_stats(ls_touch_stats_t *out);
/* True once when the press that just lifted was a contact set aside as
   resting (it never left the glass): not a tap. */
bool ls_touch_cancel_take(void);
/* Forget the open controller; the next ls_touch_init probes again. */
void ls_touch_close(void);
#ifdef __cplusplus
}
#endif
