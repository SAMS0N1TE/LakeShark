/* The SUB-GHZ analyser's look, shared: the same bands, palettes and column
   glyphs, as the operator chose them in settings, for any plot that wants to
   read like it. Shared by SUB-GHZ and the experiments. */
#pragma once
#include <stdint.h>

#define LS_SCAN_WINDOW_DB 45.0f   /* what a full-height column means, in dB */

void    ls_scan_look_load(void);
/* `over` is the reading in the same units as `span`; a plot that is not in
   dB passes its fraction scaled by LS_SCAN_WINDOW_DB. */
uint8_t ls_scan_colour(float over, float span);
uint8_t ls_scan_hue(float over);
int     ls_scan_level(float over, float span);
/* `eighths` is how much of the top cell is filled, 1..8. */
char    ls_scan_glyph(int level, int eighths);

/* Chart grains. Stored values include the retired SHADE slot. */
enum {
    SCAN_GRAIN_ASCII=1, SCAN_GRAIN_WATERFALL, SCAN_GRAIN_LIVE_IQ, SCAN_GRAINS,
    SCAN_GRAIN_WATERFALL_STORED=3, SCAN_GRAIN_LIVE_IQ_STORED=4,
};
#define SCAN_LOOKS (1 + LS_WF_PAL__COUNT)
extern int ls_scan_palette, ls_scan_grain;
