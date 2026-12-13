#include "ls_scan_look.h"
#include "ls_tui.h"
#include "ls_waterfall.h"
#include "rec_watch.h"
#include "settings.h"

/* A negative value means the saved setting has yet to be read. */
int ls_scan_palette=-1;
int ls_scan_grain=-1;

void ls_scan_look_load(void)
{
    if(ls_scan_palette<0) ls_scan_palette=settings_get_subghz_colour();
    /* The stored value once counted SHADE 0, ASCII 1, BARS 2. */
    if(ls_scan_grain<0) {
        const int st=settings_get_subghz_style();
        ls_scan_grain=st==SCAN_GRAIN_ASCII?SCAN_GRAIN_ASCII:st==SCAN_GRAIN_WATERFALL_STORED?SCAN_GRAIN_WATERFALL:
                   st==SCAN_GRAIN_LIVE_IQ_STORED?SCAN_GRAIN_LIVE_IQ:0;
    }
    if(ls_scan_palette>=SCAN_LOOKS) ls_scan_palette=0;
}

/* Colour IS the reading, not decoration: each band is a real number of dB
   above the measured noise floor, and the legend on screen says which. A
   palette chosen to look busy would make a quiet band look like a find. */
uint8_t ls_scan_hue(float over_floor)
{
    if (over_floor < rec_watch_scan_threshold())
        return over_floor >= 4.0f ? TUI_BLUE : TUI_CYAN;
    if (over_floor >= 40.0f) return TUI_RED;       /* very close, or strong */
    if (over_floor >= 25.0f) return TUI_YELLOW;    /* comfortably readable  */
    if (over_floor >= rec_watch_scan_threshold()) return TUI_GREEN;   /* a detection */
    if (over_floor >= 4.0f)  return TUI_BLUE;      /* something, under the gate */
    return TUI_CYAN;                               /* noise */
}

/* Sixteen levels, which is what the shared palettes are indexed by. */
int ls_scan_level(float over_floor, float span)
{
    int l = (int)(over_floor / (span < 1.0f ? 1.0f : span) * 15.0f + 0.5f);
    if (l < 0) l = 0;
    if (l > 15) l = 15;
    return l;
}
uint8_t ls_scan_colour(float over_floor, float span)
{
    if (!ls_scan_palette) return ls_scan_hue(over_floor);
    return ls_wf_level_colour(ls_scan_palette - 1, ls_scan_level(over_floor, span), false);
}
/* `eighths` is how much of the top cell is filled, 1..8, and only the BARS
   grain can express it - which is the point of having it. */
char ls_scan_glyph(int level, int eighths)
{
    if (ls_scan_grain == SCAN_GRAIN_ASCII) {
        static const char RAMP[] = " .:-=+*#%@";
        int i = level * 10 / 16;
        if (i < 0) i = 0;
        if (i > 9) i = 9;
        return RAMP[i];
    }
    if (eighths > 0) return LS_TUI_TRACE(eighths > 8 ? 8 : eighths);
    return LS_TUI_TRACE(8);
}
