#ifndef LS_PANEL_H
#define LS_PANEL_H
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#ifdef __cplusplus
extern "C" {
#endif
/* Panel bring-up: scans a black framebuffer until the TUI draws. */
esp_err_t ls_panel_test_start(void);

/* The panel, brought up for the TUI and nothing else.

   This was ls_panel_ui_start, which handed the panel to LVGL - the port, its
   task, a 64-line draw buffer and a flush callback - and only then fetched
   the framebuffers the TUI actually paints. The TUI used none of the rest,
   and the rest kept a whole second interface alive underneath it (HANDOFF
   6.2). */
esp_err_t ls_panel_start(void);
/* 0 is dark; 1..4 are raised to 5, the dimmest lit level. */
esp_err_t ls_panel_set_brightness(unsigned percent);
/* Fade to black over fade_ms, then switch the panel off. For a restart: the
   glass stays dark through the reset. Later brightness writes do nothing. */
esp_err_t ls_panel_blank(unsigned fade_ms);

/* The refresh count, and how many the scan managed in the last second. Takes
   a second to answer. */
void ls_panel_diagnostics(void);
/* Nonblocking snapshot of the existing ISR refresh counter. */
uint32_t ls_panel_refresh_count(void);

/* Direct framebuffer access for the TUI backend. */

typedef struct {
    uint16_t *pixels;   /* RGB565, native orientation; NULL for a cells-only virtual panel */
    int width;          /* native, always the panel's own width  */
    int height;         /* native, always the panel's own height */
} ls_panel_fb_t;

bool ls_panel_fb(ls_panel_fb_t *out);
void ls_panel_fb_present(void);
/* Present only native rows [y0, y1). The cache writeback is what a present
   costs, and it is proportional to the rows handed over, so a frame that
   changed a strip should not pay for the whole 1.4 MB. */
void ls_panel_fb_present_rows(int y0, int y1);
/* Boards built with LS_SWIPE_TRIAL (ls_panel.c). */
/* Where the scan is: when the last frame's fetch ended, and the frame's shape. */
typedef struct { int64_t end_us; uint32_t frame_us; int lines, blank_lines; } ls_panel_scan_t;
void ls_panel_scan(ls_panel_scan_t *out);
/* The frame the apps never draw in, and which of the two the panel shows
   from its next refresh (1: the apps' own). */
uint16_t *ls_panel_fb_spare(void);
void ls_panel_fb_show(int which);
#ifdef __cplusplus
}
#endif
#endif
