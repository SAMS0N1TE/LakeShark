#include "ls_braille.h"
#include "../../lakeshark/core/ls_mem_plain.h"
#include "ls_box.h"
/* See ls_tui.h for why the TUI bypasses LVGL entirely. */
#include "ls_tui.h"
#include "ls_tui_inset.h"

#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "ls_font.h"
#include "ls_theme.h"

#include "ls_panel.h"
#include "ls_board.h"
#include "ls_cold.h"
#include "ls_textpack.h"
#include "ls_slide.h"
#include "ls_pull.h"
#include "ls_sheet.h"

static const char *TAG = "ls_tui";

/* The active face. Everything downstream reads its metrics rather
   than a constant, so changing size is one call and a re-begin. */
static const ls_font_t *s_font = &ls_font_mono_16;
static tui_surface  s_surface;
static tui_cell    *s_back, *s_front;
static bool s_rows_all;              /* see ls_tui_front_rows_take */
static int          s_cols, s_rows, s_cw, s_ch;
/* The panel's corners are physically rounded and were cutting the edge
   cells off. A terminal can simply start further in: the grid is inset by a
   whole number of cells on every side, so no cell can ever land under the
   arc.
   How far in is ls_tui_corner_inset's answer, not the radius. */
static int          s_ox, s_oy;
/* The camera hole in native portrait pixels; zero radius is none. */
static int          s_cutout_cx, s_cutout_cy, s_cutout_r;
/* The corner radius in pixels. A physical fact of the glass, so whoever
   assembles the interface sets it from the board header; 40 is what this
   file assumed for the panel it was written on. */
static int          s_corner_r = 40;
/* Air a square glass keeps beside and above its text; a rounded one has it
   from its corners, a terminal has none. */
static int          s_edge_x, s_edge_y;
EXT_RAM_BSS_ATTR static uint32_t s_edge_was[128];   /* what paint_edges last put beside each row */
/* The radius the grid on the glass was laid out against. 'tui corner'
   changes s_corner_r at once and the grid only at the regrid that follows,
   and the chrome's corner padding has to describe the grid it is drawn on. */
static int          s_grid_r = 40;
static int          s_screen_w, s_screen_h;      /* logical, landscape aware */
static bool         s_landscape, s_cw_rotation = true;
enum { HEM_ROWS = 192 };
typedef struct { uint16_t left, right; } hem_span_t;
typedef struct {
    tui_rect rect;
    hem_span_t span[HEM_ROWS];
} hem_cover_t;
EXT_RAM_BSS_ATTR static hem_cover_t s_cover[2];
static struct {
    uint16_t *pixels, *frame;
    tui_rect rect;
    int height;
    hem_cover_t *cover;
} s_pull_under;
static uint16_t *s_pull_stage;
/* Keep the app's cells before the tray covers them. Its image and glass layers
   stay registered during a pull. Only newly exposed cells need rasterizing. */
static struct {
    tui_cell *cells;
    const void *owner;
    tui_rect area;
    size_t capacity;
    bool ready, pending, frozen;
} s_tray_ground;
static bool s_tray_fast = true;
static void tray_ground_release(void)
{
    free(s_tray_ground.cells);
    memset(&s_tray_ground, 0, sizeof(s_tray_ground));
}
static void tell_orientation(void);
/* Logical pixels to native portrait storage. */
static inline uint32_t landscape_index(int x, int y, int native_w)
{
    return s_cw_rotation ? (uint32_t)(s_screen_w - 1 - x) * native_w + y
                         : (uint32_t)x * native_w + s_screen_h - 1 - y;
}

/* The lowest address of a constant-colour logical column. */
static inline uint32_t landscape_run(int x, int y, int n, int native_w)
{
    return landscape_index(x, s_cw_rotation ? y : y + n - 1, native_w);
}

/* Slide controls (ls_slide.h): while a sheet is out the app is presented into
   its own picture, and whoever set the target puts the rows on the glass. */
#if LS_HAS_SLIDES
static uint16_t *s_target;
static void (*s_target_rows)(int y0, int y1);
void ls_tui_set_target(uint16_t *pixels, void (*rows)(int y0, int y1))
{
    s_target = pixels;
    s_target_rows = pixels ? rows : NULL;
}
static bool out_fb(ls_panel_fb_t *fb)
{
    if (!ls_panel_fb(fb)) return false;
    if (s_target && fb->pixels) fb->pixels = s_target;
    return true;
}
static void out_rows(int y0, int y1)
{
    if (s_target_rows) s_target_rows(y0, y1);
    else ls_panel_fb_present_rows(y0, y1);
}
#else
#define out_fb   ls_panel_fb
#define out_rows ls_panel_fb_present_rows
#endif

static uint32_t     s_last_us, s_max_us;
static int          s_last_cells;

static const ls_tui_theme_t *s_theme = &ls_theme_terminal_bay;
/* Daylight rides over s_theme instead of replacing it, so turning it
   off gives back whatever was chosen - including a theme chosen while it was
   on. s_draw is the palette the blitter actually indexes, and it changes only
   in look_apply at the top of a present: the console sets looks from its own
   task, and swapping the palette under a present half way through a frame
   would leave cells marked drawn in colours that are no longer the theme. */
static bool                  s_daylight;
static bool                  s_crisp_text;
static bool                  s_draw_crisp;
static const ls_tui_theme_t *s_draw = &ls_theme_terminal_bay;
static volatile bool         s_look_dirty;
#define PALETTE (s_draw->palette)
/* MAP snapshots only the basemap cells. Overlay replacements use the ordinary
 * theme. All per-cell storage and both ramp banks live in PSRAM. */
static uint16_t s_base_palette[16];
static const uint16_t *s_cell_palette;
static tui_rect s_base_rect;
static tui_cell *s_base_rec;
static uint8_t *s_base_front, *s_base_changed;
static bool s_base_dirty;
/* Recorded since the desk last copied a window (ls_tui_follow_copy). */
static bool s_base_fresh, s_glass_fresh;
#define CELL_PALETTE (s_cell_palette ? s_cell_palette : PALETTE)
#if defined(LS_SWIPE_TRIAL)
/* The status bar as the front of the drop-down: its glass, light words, its
   line and the bar to pull it by. The cells are what they always were (black
   on cyan); only their ink on this panel is another. */
static bool s_bar_glass;
static uint16_t s_bar_fg[16], s_bar_bg[16], s_bar_line, s_bar_grip;
#define BAR_CELL(row, attr) (s_bar_glass && (row) == 0 && !s_full_grid && TUI_ATTR_BG(attr) == TUI_CYAN)
/* Ramp bank: 0 theme, 1 clean basemap, 2 the bar. Glass blends over any. */
#define RAMP_BANKS 3
#define RAMP_BANK (s_cell_palette ? (s_cell_palette == s_bar_fg ? 2 : 1) : 0)
#define BG_PALETTE (s_cell_palette == s_bar_fg ? s_bar_bg : CELL_PALETTE)
#else
/* Ramp bank: 0 theme, 1 clean basemap. Glass blends over either. */
#define RAMP_BANKS 2
#define RAMP_BANK (s_cell_palette != NULL)
#define BG_PALETTE CELL_PALETTE
#endif

/* Panel white balance (panel wb), r << 16 | g << 8 | b percent; 0 = none.
   Boards without a runtime panel have no setting. */
__attribute__((weak)) uint32_t ls_panel_white_balance(void) { return 0; }
static inline uint16_t wb565(uint16_t c)
{
    const uint32_t w = ls_panel_white_balance();
    if (!w) return c;
    const uint32_t r = ((c >> 11) & 31) * (w >> 16 & 0xFF) / 100;
    const uint32_t g = ((c >> 5) & 63) * (w >> 8 & 0xFF) / 100;
    const uint32_t b = (c & 31) * (w & 0xFF) / 100;
    return (uint16_t)(r << 11 | g << 5 | b);
}
static inline uint16_t attr_fg(uint8_t a)
{
    uint8_t fg = TUI_ATTR_FG(a) & 0x0F;
    /* Daylight's light inks are dark ones: words on a coloured face take the
       paper's white instead. */
    if (s_draw == &ls_theme_daylight && !s_cell_palette && ls_theme_on_colour(a)) fg = TUI_BLACK;
    return wb565(CELL_PALETTE[fg]);
}
static inline uint16_t attr_bg(uint8_t a)
{
    return wb565(BG_PALETTE[TUI_ATTR_BG(a) & 0x0F]);
}

/* Blend fg over bg in RGB565, no division.

   The obvious form divides each channel by 255 and that was three integer
   divides per anti-aliased pixel. RISC-V divide is multi-cycle and the font
   is 4 bpp, so most glyph pixels were paying it. Shifting by 256 instead is
   off by one part in 255 - under half a step of a 5-bit channel, invisible -
   and turns three divides into three shifts. */
#include "ls_key_ink.h"

/* Word-at-a-time run fill, falling back to halfwords at an odd start or a
   trailing pixel. The framebuffer base is aligned, so the odd case only comes
   up when a cell starts on an odd pixel. */
static inline void fill_run(uint16_t *run, int n, uint16_t bg, uint32_t bg2)
{
    int i = 0;
    if (((uintptr_t)run & 3u) && n > 0) { run[0] = bg; i = 1; }
    uint32_t *w = (uint32_t *)(void *)(run + i);
    for (; i + 1 < n; i += 2) *w++ = bg2;
    for (; i < n; i++) run[i] = bg;
}

/* A braille pixel belongs to at most one of the eight dots. The halo
 * belongs to the union of the surrounding nine masks. Compute both once
 * per font geometry, independent of glyph, ink, orientation and backing. */
static EXT_RAM_BSS_ATTR struct { uint8_t dot,halo; } s_dots[32*32];
static void dot_geometry(int w,int h)
{
    static int last_w,last_h;
    if(w==last_w && h==last_h) return;
    last_w=w; last_h=h;
    memset(s_dots,0,sizeof(s_dots));
    for(int y=0;y<h;y++) for(int x=0;x<w;x++) {
        uint8_t bit=ls_braille_mask(x,y,w,h);
        s_dots[32*y+x].dot=bit;
        if(bit) for(int r=y-1;r<=y+1;r++) for(int c=x-1;c<=x+1;c++)
            if(r>=0 && r<h && c>=0 && c<w) s_dots[32*r+c].halo|=bit;
    }
}

static inline void paint_logical(uint16_t *fb, int native_w, int x, int y,
                                 int w, int h, uint16_t c, bool dirty);

/* Each band has two flat halves. Use native scanline fills for the opening
   sweep, map half-blocks and the other procedural mosaics. */
static void blit_mosaic(uint16_t *fb, int native_w, int x, int y, unsigned mask,
                        int bands, uint16_t fg, uint16_t bg)
{
    if (mask == 0 || mask == (1u << (2 * bands)) - 1) {
        paint_logical(fb, native_w, x, y, s_cw, s_ch, mask ? fg : bg, false);
        return;
    }
    const int left = s_cw / 2;
    for (int band = 0; band < bands; band++, mask >>= 2) {
        const int top = s_ch * band / bands;
        const int height = s_ch * (band + 1) / bands - top;
        const uint16_t a = mask & 1 ? fg : bg;
        const uint16_t b = mask & 2 ? fg : bg;
        if (a == b) {
            paint_logical(fb, native_w, x, y + top, s_cw, height, a, false);
        } else {
            paint_logical(fb, native_w, x, y + top, left, height, a, false);
            paint_logical(fb, native_w, x + left, y + top, s_cw - left, height, b, false);
        }
    }
}

static bool blit_block(uint16_t *fb, int native_w, int x0, int y0,
                       uint16_t ch, uint16_t fg, uint16_t bg)
{
    if(ch>=0xff00) ch=(uint8_t)ch;
    if(ch>=0x2800 && ch<=0x28ff) {
        bool small=s_ch<=32 && s_cw<=32;
        if(small) dot_geometry(s_cw,s_ch);
        for(int y=0;y<s_ch && y0+y<s_screen_h;y++)
            for(int x=0;x<s_cw && x0+x<s_screen_w;x++) {
                uint32_t idx=s_landscape ? landscape_index(x0+x,y0+y,native_w)
                                         : (uint32_t)(y0+y)*native_w+x0+x;
                fb[idx]=(small?(s_dots[32*y+x].dot&ch):ls_braille_pixel(ch,x,y,s_cw,s_ch))?fg:bg;
            }
        return true;
    }
    if (ch >= 0x2000 && ls_box_is(ch)) {
        ls_box_mask_t m;
        ls_box_mask(ch, s_cw, s_ch, &m);
        for (int y = 0; y < s_ch && y0 + y < s_screen_h; y++) {
            const uint32_t bits = y < 32 ? m.r[y] : 0;
            for (int x = 0; x < s_cw && x0 + x < s_screen_w; x++) {
                const uint32_t idx = s_landscape ? landscape_index(x0 + x, y0 + y, native_w)
                                                 : (uint32_t)(y0 + y) * native_w + x0 + x;
                fb[idx] = (x < 32 && (bits >> x & 1)) ? fg : bg;
            }
        }
        return true;
    }
    if (ch < 0x80 || (ch > 0xA7 && ch < 0xC0)) return false;

    if (ch >= 0xC0) {
        blit_mosaic(fb, native_w, x0, y0, ch & 0x3f, 3, fg, bg);
        return true;
    }

    if (ch >= 0xA0) {
        /* Thin trace, eighth-height. Solid blocks read as bars and a
           spectrum wants a line: two pixels wide, centred, rising from the
           bottom in eighths of a cell. That keeps the fine look of a drawn
           character while giving eight times the vertical precision a
           character can express, which is the whole reason to leave text
           behind for plots. */
        /* The cell's ground first, then the line. */

        {
            const uint32_t bg2 = ((uint32_t)bg << 16) | bg;
            if (s_landscape) {
                int n = s_ch;
                if (y0 + n > s_screen_h) n = s_screen_h - y0;
                for (int x = 0; x < s_cw && x0 + x < s_screen_w; x++)
                    fill_run(fb + landscape_run(x0+x,y0,n,native_w),
                             n, bg, bg2);
            } else {
                int n = s_cw;
                if (x0 + n > s_screen_w) n = s_screen_w - x0;
                for (int y = 0; y < s_ch && y0 + y < s_screen_h; y++)
                    fill_run(fb + (uint32_t)(y0 + y) * native_w + x0, n, bg, bg2);
            }
        }
        int eighths = (ch - 0xA0) + 1;
        int h = s_ch * eighths / 8;
        if (h < 1) h = 1;
        int cx = x0 + s_cw / 2 - 1;
        for (int x = cx; x < cx + 2 && x < s_screen_w; x++) {
            if (x < 0) continue;
            for (int y = s_ch - h; y < s_ch; y++) {
                int py = y0 + y;
                if (py < 0 || py >= s_screen_h) continue;
                uint32_t idx = s_landscape
                    ? landscape_index(x,py,native_w)
                    : (uint32_t)py * native_w + x;
                fb[idx] = fg;
            }
        }
        return true;
    }

    if (ch >= 0x90) {
        /* Shades: one flat colour, mixed. 0x93 is a solid fill. */
        static const uint8_t mix[4] = { 64, 128, 191, 255 };
        uint16_t c = blend565(fg, bg, mix[ch - 0x90]);
        const uint32_t c2 = ((uint32_t)c << 16) | c;
        if (s_landscape) {
            int n = s_ch;
            if (y0 + n > s_screen_h) n = s_screen_h - y0;
            for (int x = 0; x < s_cw && x0 + x < s_screen_w; x++)
                fill_run(fb + landscape_run(x0+x,y0,n,native_w),
                         n, c, c2);
        } else {
            int n = s_cw;
            if (x0 + n > s_screen_w) n = s_screen_w - x0;
            for (int y = 0; y < s_ch && y0 + y < s_screen_h; y++)
                fill_run(fb + (uint32_t)(y0 + y) * native_w + x0, n, c, c2);
        }
        return true;
    }

    blit_mosaic(fb, native_w, x0, y0, ch & 0x0f, 2, fg, bg);
    return true;
}

/* A coverage ramp instead of a blend per pixel. */

/* Alternating attributes used to rebuild the same sixteen colours hundreds
   of times on a screen switch. The table and validity bits live in PSRAM. */
static EXT_RAM_BSS_ATTR uint16_t s_ramps[RAMP_BANKS][256][16];
LS_PLAIN_STATIC(s_ramps);
static EXT_RAM_BSS_ATTR bool s_ramp_valid[RAMP_BANKS][256];
static const uint16_t *s_ramp;

/* sRGB decode/encode over the 5- and 6-bit channels, small enough to inline
   and only run sixteen times per attribute. */
static inline uint32_t srgb_to_lin(uint32_t v, uint32_t max)
{
    uint32_t x = v * 255u / max;               /* 0..255 */
    return (x * x * 255u) / (255u * 255u) * 255u / 255u + (x * 30u) / 255u;
}

/* Audited for Daylight and left as it is. Both ends of the ramp come
   from the cell's own attribute - its foreground over its own background -
   so dark ink on a white ground blends toward white exactly as light ink on
   black blends toward black, and nothing here knows which way round the
   theme is. test_tui_render_dump draws a glyph in both polarities and holds
   every pixel of it to lie between the two colours of its cell. */
static void ramp_build(uint8_t attr)
{
    const uint16_t fg = attr_fg(attr), bg = attr_bg(attr);
    const uint32_t fr = (fg >> 11) & 0x1F, fgn = (fg >> 5) & 0x3F, fb = fg & 0x1F;
    const uint32_t br = (bg >> 11) & 0x1F, bgn = (bg >> 5) & 0x3F, bb = bg & 0x1F;
    for (uint32_t i = 0; i < 16; i++) {
        /* Perceptual weighting: square the coverage into light and back out
           again. Cheap approximation of decode-lerp-encode that keeps thin
           stems from disappearing on a dark ground. */
        uint32_t a = i * 17u;                      /* 0..255 */
        uint32_t lin = (a * a + 127u) / 255u;      /* a^2 in 0..255 */
        uint32_t w = (a + lin) / 2u;               /* halfway to linear */
        uint32_t iw = 255u - w;
        uint32_t r = (fr * w + br * iw + 128u) >> 8;
        uint32_t g = (fgn * w + bgn * iw + 128u) >> 8;
        uint32_t b = (fb * w + bb * iw + 128u) >> 8;
        if (r > 0x1F) r = 0x1F;
        if (g > 0x3F) g = 0x3F;
        if (b > 0x1F) b = 0x1F;
        s_ramps[RAMP_BANK][attr][i] = (uint16_t)((r << 11) | (g << 5) | b);
    }
    s_ramp_valid[RAMP_BANK][attr] = true;
}

static uint32_t s_prof_ramps;

static inline void ramp_for(uint8_t attr)
{
    if (!s_ramp_valid[RAMP_BANK][attr]) { ramp_build(attr); s_prof_ramps++; }
    s_ramp = s_ramps[RAMP_BANK][attr];
}

static tui_rect s_image_rect;
static const uint16_t *s_image;
static int s_image_w, s_image_h;
static uint32_t s_image_serial;
static bool s_image_dirty;
static uint16_t *s_image_previous;
static bool s_image_previous_valid;
/* A scrolling picture kept as a ring (ls_tui_image_ring): column x0 / row y0
   of the source is the picture's left / top edge, and dx / dy is how far it
   has moved left / down since the last present. What was on the glass when
   that present finished, so the next one can tell whether moving those
   pixels is enough. */
static bool s_image_ring,s_image_pan,s_image_fit;
static uint32_t s_pan_epoch;
static int32_t s_pan_left,s_pan_top;
static uint16_t s_pan_ground;
static uint32_t s_ring_epoch,s_ring_columns,s_ring_rows;
static int s_image_x0, s_image_y0, s_image_dx, s_image_dy;
static bool s_image_shown;
static tui_rect s_image_shown_rect;
static const uint16_t *s_image_shown_src;
static int s_image_shown_w, s_image_shown_h;
/* This present moved the pixels: only the cells the new lines land in draw. */
static bool s_image_shifted;
static uint32_t s_image_copy_bytes, s_present_flush_bytes;
/* Running sums for `tui cost`, which turns them into per-second rates. */
static uint64_t s_total_copy_bytes, s_total_flush_bytes, s_total_present_us;
static uint32_t s_total_shifts;

void ls_tui_last_traffic(uint32_t *image_bytes, uint32_t *flush_bytes)
{
    if (image_bytes) *image_bytes = s_image_copy_bytes;
    if (flush_bytes) *flush_bytes = s_present_flush_bytes;
}

void ls_tui_traffic_totals(uint64_t *copy_bytes, uint64_t *flush_bytes,
                           uint32_t *shifts, uint64_t *present_us)
{
    if (copy_bytes) *copy_bytes = s_total_copy_bytes;
    if (flush_bytes) *flush_bytes = s_total_flush_bytes;
    if (shifts) *shifts = s_total_shifts;
    if (present_us) *present_us = s_total_present_us;
}

/* Glass: cells whose glyph is drawn over the image instead of on a solid
   ground. The mark records the cell as it was written, and a present honours
   it only while the back grid still holds exactly that, so anything drawn
   over the map afterwards (a picker, the keyboard) is solid again without
   having to know the map was there. */
static uint8_t  *s_glass_back, *s_glass_front;   /* one bit per cell */

/* Where the surface being drawn sits in the grid (ls_tui_set_origin): the
   desk draws an app into a window's own surface, and the rects that app
   hands over for pixels it owns are in that surface's cells. */
static int s_org_x, s_org_y;
static const tui_surface *s_org_sf;

void ls_tui_set_origin(const tui_surface *sf, int dx, int dy)
{
    s_org_sf = sf;
    s_org_x = sf ? dx : 0;
    s_org_y = sf ? dy : 0;
}

void ls_tui_get_origin(int *dx, int *dy)
{
    if (dx) *dx = s_org_x;
    if (dy) *dy = s_org_y;
}

static inline tui_rect org_rect(tui_rect r)
{
    r.x += s_org_x;
    r.y += s_org_y;
    return r;
}
static tui_cell *s_glass_rec;

static inline bool glass_bit(const uint8_t *bits, size_t i)
{
    return bits && (bits[i >> 3] >> (i & 7)) & 1;
}

static inline void glass_set(uint8_t *bits, size_t i, bool on)
{
    if (!bits) return;
    if (on) bits[i >> 3] |= (uint8_t)(1u << (i & 7));
    else    bits[i >> 3] &= (uint8_t)~(1u << (i & 7));
}

void ls_tui_basemap(tui_surface *sf,tui_rect area,const uint16_t palette[16])
{
    if(!palette || !sf || !s_base_rec) {
        if(s_base_rect.w) s_base_dirty=true;
        s_base_rect=tui_rect_make(0,0,0,0);return;
    }
    area=org_rect(area);
    if(memcmp(s_base_palette,palette,sizeof(s_base_palette)) ||
       memcmp(&s_base_rect,&area,sizeof(area))) {
        memcpy(s_base_palette,palette,sizeof(s_base_palette));
        memset(s_ramp_valid[1],0,sizeof(s_ramp_valid[1]));
        s_base_dirty=true;
    }
    s_base_rect=area;s_base_fresh=true;
    for(int y=area.y;y<area.y+area.h;y++) for(int x=area.x;x<area.x+area.w;x++) {
        const int lx=x-s_org_x, ly=y-s_org_y;
        if(x>=0 && y>=0 && x<s_cols && y<s_rows && lx>=0 && ly>=0 && lx<sf->w && ly<sf->h) {
            /* A stationary glyph can cover moving roads. Remember that
               change until present, even across multiple desk copies. */
            size_t i = y*s_cols+x;
            tui_cell c = sf->back[ly*sf->w+lx];
            if (s_base_rec[i].ch != c.ch || s_base_rec[i].attr != c.attr || s_base_rec[i].face != c.face)
                glass_set(s_base_changed, i, true);
            s_base_rec[i] = c;
        }
    }
}
static bool basemap_live(int col,int row,size_t i)
{
    /* A blank key cell can match a patch of water in both character and
       colour index. Only the terrain cell uses the map's palette. */
    return s_base_rec && tui_rect_contains(s_base_rect,col,row) &&
           s_back[i].ch==s_base_rec[i].ch && s_back[i].attr==s_base_rec[i].attr &&
           s_back[i].face==s_base_rec[i].face;
}

static void image_set(tui_rect cells, const uint16_t *src, int w, int h,
                      uint32_t serial, bool ring);
void ls_tui_image(tui_rect cells, const uint16_t *src, int w, int h, uint32_t serial)
{
    s_image_pan=s_image_fit=false;
    cells = org_rect(cells);
    image_set(cells, src, w, h, serial, false);
    s_image_x0 = s_image_y0 = s_image_dx = s_image_dy = 0;
}

/* The spectrum plot (ls_tui_plot): what to show, what the glass shows, and
   which cells differ, a bit for each row of a text column. */
enum { PLOT_PX = 1600, PLOT_COLS = 160 };
static ls_tui_plot_t s_plot, s_plot_shown;
static tui_rect s_plot_rect, s_plot_shown_rect;
static int s_plot_w, s_plot_h;
static bool s_plot_all;         /* the whole of it is new to the glass */
static EXT_RAM_BSS_ATTR ls_tui_plot_col_t s_plot_col[PLOT_PX], s_plot_was[PLOT_PX];
static EXT_RAM_BSS_ATTR uint16_t s_plot_line[PLOT_PX], s_plot_fill[PLOT_PX];
static EXT_RAM_BSS_ATTR uint64_t s_plot_moved[PLOT_COLS];

ls_tui_plot_t *ls_tui_plot(tui_rect cells, int w, int h)
{
    cells = org_rect(cells);
    if (!s_back || w < 1 || h < 1 || w > PLOT_PX || h > PLOT_PX || cells.w > PLOT_COLS ||
        w != cells.w * s_cw || h != cells.h * s_ch) return NULL;
    s_plot_rect = cells;
    s_plot_w = w; s_plot_h = h;
    s_plot.col = s_plot_col; s_plot.line = s_plot_line; s_plot.fill = s_plot_fill;
    return &s_plot;
}

static inline bool plot_cell(int col, int row)
{
    return tui_rect_contains(s_plot_rect, col, row);
}

/* The rows from..to-1, as bits; everything past the last bit shares it. */
static uint64_t plot_rows(int from, int to)
{
    if (to <= from) return 0;
    int a = from / s_ch, b = (to - 1) / s_ch;
    if (a < 0) a = 0;
    if (a > 63) a = 63;
    if (b > 63) b = 63;
    return (~UINT64_C(0) >> (63 - b)) & (~UINT64_C(0) << a);
}

static bool plot_changed(void)
{
    if (!s_plot_rect.w) return false;
    const bool all = s_plot.repaint || memcmp(&s_plot, &s_plot_shown, sizeof(s_plot)) ||
                     memcmp(&s_plot_rect, &s_plot_shown_rect, sizeof(s_plot_rect));
    s_plot_all = all;
    if (!all && !memcmp(s_plot_col, s_plot_was, (size_t)s_plot_w * sizeof(*s_plot_col))) return false;
    for (int c = 0, x = 0; c < s_plot_rect.w; c++) {
        uint64_t m = all ? ~UINT64_C(0) : 0;
        for (int end = x + s_cw; x < end; x++) {
            const ls_tui_plot_col_t a = s_plot_col[x], b = s_plot_was[x];
            if (all || !memcmp(&a, &b, sizeof(a))) continue;
            m |= plot_rows(a.top < b.top ? a.top : b.top, a.end > b.end ? a.end : b.end);
            if (a.peak != b.peak || a.under != b.under) m |= plot_rows(a.peak, a.under) | plot_rows(b.peak, b.under);
        }
        s_plot_moved[c] = m;
    }
    return true;
}

static bool plot_moved(int col, int row)
{
    const int y = row - s_plot_rect.y;
    return s_plot_moved[col - s_plot_rect.x] >> (y > 63 ? 63 : y) & 1;
}

static void plot_done(void)
{
    s_plot.repaint = false;
    s_plot_shown = s_plot;
    s_plot_shown_rect = s_plot_rect;
    memcpy(s_plot_was, s_plot_col, (size_t)s_plot_w * sizeof(*s_plot_col));
}

/* Set while a cell is drawn whose glass still has the last picture: then only
   what moved in it is written. */
static bool s_plot_part;

/* The dial and the mark as draw_line has them in the picture below. */
static __attribute__((noinline)) void blit_plot_cell(uint16_t *fb, int native_w, int col, int row, int x0, int y0)
{
    const ls_tui_plot_t *p = &s_plot;
    const int left = (col - s_plot_rect.x) * s_cw, cell = (row - s_plot_rect.y) * s_ch;
    const int step = !s_landscape ? native_w : s_cw_rotation ? 1 : -1;
    const int foot = y0 + s_ch <= s_screen_h ? cell + s_ch : cell + s_screen_h - y0;
    int dots[4], ndots = 0;
    for (int g = 0; g < 4; g++) if (p->grid_y[g] >= cell && p->grid_y[g] < foot) dots[ndots++] = p->grid_y[g];
    for (int i = 0; i < s_cw && x0 + i < s_screen_w; i++) {
        const int x = left + i, d = x - p->dial, m = x - p->mark;
        const ls_tui_plot_col_t c = p->col[x];
        int y1 = cell, y2 = foot;
        if (s_plot_part) {
            const ls_tui_plot_col_t was = s_plot_was[x];
            if (!memcmp(&c, &was, sizeof(c))) continue;
            int from = c.top < was.top ? c.top : was.top, to = c.end > was.end ? c.end : was.end;
            if (c.peak != was.peak || c.under != was.under) {
                if (c.peak < c.under) { if (c.peak < from) from = c.peak; if (c.under > to) to = c.under; }
                if (was.peak < was.under) { if (was.peak < from) from = was.peak; if (was.under > to) to = was.under; }
            }
            if (from > y1) y1 = from;
            if (to < y2) y2 = to;
            if (y1 >= y2) continue;
        }
        const bool dial = p->dial >= 0 && d >= -2 && d <= 2;
        const bool mark = p->mark >= 0 && (p->slim ? m >= 0 && m < 2 : m >= -2 && m <= 2);
        uint16_t *px = fb + (s_landscape ? landscape_index(x0 + i, y0, native_w) : (uint32_t)y0 * native_w + x0 + i) + (y1 - cell) * step;
        const int line = c.top < y1 ? y1 : c.top > y2 ? y2 : c.top, fill = c.end < y1 ? y1 : c.end > y2 ? y2 : c.end;
        uint16_t *q = px;
        int y = y1;
        for (; y < line; y++, q += step) *q = p->ground;
        for (; y < fill; y++, q += step) *q = p->line[y];
        for (; y < y2; y++, q += step) *q = p->fill[y];
        if (!(x & 7)) for (int g = 0; g < ndots; g++) if (dots[g] >= y1 && dots[g] < line) px[(dots[g] - y1) * step] = p->grid;
        for (y = c.peak > y1 ? c.peak : y1; y < c.under && y < line; y++) px[(y - y1) * step] = p->peak;
        if (!mark && !dial) continue;
        for (y = y1, q = px; y < y2; y++, q += step) {
            if (mark && (!p->slim || !((y >> 1) & 1)))
                *q = !p->slim && (m == -2 || m == 2) ? 0x4000 : p->mark_colour;
            if (dial && y % 11 < 8) *q = d == -2 || d == 2 || y % 11 == 0 || y % 11 == 7 ? 0 : 0xffff;
        }
    }
}

void ls_tui_image_fit(void) { s_image_fit = s_image != NULL; }
void ls_tui_release_layers(void)
{
    /* A ring may outlive its app (shared RF history). Drop the binding,
       not the producer's storage. Keep front bits for the next diff. */
    ls_tui_image((tui_rect){0}, NULL, 0, 0, 0);
    ls_tui_basemap(NULL, (tui_rect){0}, NULL);
    s_plot_rect = (tui_rect){0};
    tray_ground_release();
    ls_tui_reserve((tui_rect){0});
    s_base_fresh = s_glass_fresh = false;
    s_image_shown = false;
}

void ls_tui_image_pan(tui_rect cells,const uint16_t *src,int w,int h,uint32_t serial,
                      uint32_t epoch,int32_t left,int32_t top,uint16_t ground) {
    ls_tui_image(cells,src,w,h,serial);
    s_image_pan=true;s_pan_epoch=epoch;s_pan_left=left;s_pan_top=top;s_pan_ground=ground;
}
bool ls_tui_image_pan_state(uint32_t *epoch,int32_t *left,int32_t *top,uint16_t *ground) {
    *epoch=s_pan_epoch;*left=s_pan_left;*top=s_pan_top;*ground=s_pan_ground;
    return s_image_pan && s_image;
}
void ls_tui_image_ring(tui_rect cells, const uint16_t *src, int w, int h,
                       int x0, int y0, int dx, int dy, uint32_t serial)
{
    cells = org_rect(cells);
    s_image_pan=s_image_fit=false;
    const bool same = s_image_ring && src == s_image && w == s_image_w && h == s_image_h &&
                      !memcmp(&cells, &s_image_rect, sizeof(cells));
    image_set(cells, src, w, h, serial, true);
    /* A negative move says the whole picture changed: draw every cell. */
    if (!same || dx < 0 || dy < 0) {
        s_image_dx = s_image_dy = 0;s_image_shown = false;
        s_ring_epoch++;s_ring_columns=s_ring_rows=0;
    }
    /* Moves since the last present add up; a present uses them once. */
    s_image_dx += dx > 0 ? dx : 0;
    s_image_dy += dy > 0 ? dy : 0;
    s_ring_columns += dx > 0 ? dx : 0;s_ring_rows += dy > 0 ? dy : 0;
    s_image_x0 = w > 0 ? ((x0 % w) + w) % w : 0;
    s_image_y0 = h > 0 ? ((y0 % h) + h) % h : 0;
}

bool ls_tui_has_images(void) { return s_back != NULL; }

void ls_tui_image_ring_offset(int *x0, int *y0)
{
    if (x0) *x0 = s_image_ring ? s_image_x0 : 0;
    if (y0) *y0 = s_image_ring ? s_image_y0 : 0;
}

bool ls_tui_image_ring_state(uint32_t *epoch,uint32_t *columns,uint32_t *rows)
{
    if(epoch) *epoch=s_ring_epoch;
    if(columns) *columns=s_ring_columns;
    if(rows) *rows=s_ring_rows;
    return s_image_ring && s_image && s_image_w>0 && s_image_h>0;
}

/* LAKE TV: continuous video changes every frame. Skip the comparison copy
   and recompute only source coordinates when dimensions change. Only
   ls_tui_tv_video() sets it, and only a LAKE TV firmware has that (the
   simulator draws the screen without the receiver's picture path). The
   renderer's bench test turns it on by itself. */
#if defined(LS_TUI_TV_VIDEO)
#elif LS_HAS_LAKE_TV && defined(CONFIG_IDF_TARGET_ESP32P4) && CONFIG_IDF_TARGET_ESP32P4
#define LS_TUI_TV_VIDEO 1
#else
#define LS_TUI_TV_VIDEO 0
#endif
static bool s_tv_video, s_image_prefilled;
#if LS_TUI_TV_VIDEO
void ls_tui_tv_video(bool on) { s_tv_video = on; }
#endif

static void image_set(tui_rect cells, const uint16_t *src, int w, int h,
                      uint32_t serial, bool ring)
{
    if (s_glass_back) memset(s_glass_back, 0, ((size_t)s_cols * s_rows + 7) / 8);
    if (ring) {
        /* A ring is never compared against a copy of itself: the moves say
           what changed, and the copy would cost a full image every frame. */
        heap_caps_free(s_image_previous);
        s_image_previous = NULL;
        s_image_previous_valid = false;
    } else if (!src || s_image_ring || s_image_w != w || s_image_h != h ||
        memcmp(&s_image_rect, &cells, sizeof(cells))) {
        heap_caps_free(s_image_previous);
        s_image_previous = NULL;
        s_image_previous_valid = false;
        if (!s_tv_video && src && w > 0 && h > 0 && (size_t)w * h <= 256u * 1024u)
            s_image_previous = ls_mem_plain(heap_caps_malloc((size_t)w * h * sizeof(uint16_t),
                                                MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    }
    if (s_image != src || s_image_w != w || s_image_h != h || s_image_serial != serial ||
        memcmp(&s_image_rect, &cells, sizeof(cells)) || s_image_ring != ring) s_image_dirty = true;
    s_image_rect = cells;
    s_image = src;
    s_image_w = w; s_image_h = h;
    s_image_serial = serial;
    s_image_ring = ring;
}

bool ls_tui_image_now(tui_rect *cells, const uint16_t **src, int *w, int *h, uint32_t *serial)
{
    if (!s_image || s_image_w <= 0 || s_image_h <= 0) return false;
    if (cells)  *cells = s_image_rect;
    if (src)    *src = s_image;
    if (w)      *w = s_image_w;
    if (h)      *h = s_image_h;
    if (serial) *serial = s_image_serial;
    return true;
}

const uint8_t *ls_tui_glass_now(size_t *bytes)
{
    if (bytes) *bytes = ((size_t)s_cols * s_rows + 7) / 8;
    return s_glass_front;
}

static bool image_cell(int col, int row)
{
    return s_image && s_image_w > 0 && s_image_h > 0 &&
        col >= s_image_rect.x && row >= s_image_rect.y &&
        col < s_image_rect.x + s_image_rect.w && row < s_image_rect.y + s_image_rect.h;
}

void ls_tui_glass(int col, int row)
{
    const int lx = col, ly = row;
    col += s_org_x;
    row += s_org_y;
    if (!s_glass_back || !s_back || col < 0 || row < 0 || col >= s_cols || row >= s_rows) return;
    const size_t i = (size_t)row * s_cols + col;
    glass_set(s_glass_back, i, true);
    s_glass_fresh = true;
    /* The cell as it will be in the grid: from the surface being drawn. */
    if (s_org_sf && lx >= 0 && ly >= 0 && lx < s_org_sf->w && ly < s_org_sf->h)
        s_glass_rec[i] = s_org_sf->back[(size_t)ly * s_org_sf->w + lx];
    else
        s_glass_rec[i] = s_back[i];
}

void ls_tui_put_glass(tui_surface *sf, tui_rect clip, int x, int y, int16_t ch, uint8_t attr)
{
    if (x < clip.x || y < clip.y || x >= clip.x + clip.w || y >= clip.y + clip.h) return;
    if(!tui_rect_contains(tui_surface_rect(sf),x,y)) return;
    tui_cell *cell=&sf->back[y*sf->w+x];
    /* Glass shows what is under it. Over the picture that is the picture;
       anywhere else it is the ground already drawn in the cell, so a ring or
       a route over a character map keeps the map's colour behind it instead
       of a black block. */
    if(!image_cell(x+s_org_x,y+s_org_y)) attr=TUI_ATTR(TUI_ATTR_FG(attr),TUI_ATTR_BG(cell->attr));
    *cell=(tui_cell){ch,attr};
    ls_tui_glass(x, y);
}

void ls_tui_follow_copy(const tui_surface *app, tui_rect at, tui_rect clip)
{
    if (!app || !app->back || !s_back || !s_glass_rec || (!s_base_fresh && !s_glass_fresh)) return;
    const bool base_on = s_base_fresh, glass_on = s_glass_fresh;
    s_base_fresh = s_glass_fresh = false;
    const tui_rect r = tui_rect_intersect(tui_rect_intersect(at, clip), tui_rect_make(0, 0, s_cols, s_rows));
    for (int y = r.y; y < r.y + r.h; y++) {
        const int ly = y - at.y;
        if (ly < 0 || ly >= app->h) continue;
        const bool base_row = base_on && s_base_rec && s_base_rect.w > 0 && y >= s_base_rect.y && y < s_base_rect.y + s_base_rect.h;
        for (int x = r.x; x < r.x + r.w; x++) {
            const int lx = x - at.x;
            if (lx < 0 || lx >= app->w) continue;
            const tui_cell a = app->back[(size_t)ly * app->w + lx];
            const size_t i = (size_t)y * s_cols + x;
            if (base_row && x >= s_base_rect.x && x < s_base_rect.x + s_base_rect.w &&
                s_base_rec[i].ch == a.ch && s_base_rec[i].attr == a.attr && s_base_rec[i].face == a.face) {
                s_back[i] = a;
                continue;
            }
            if (glass_on && glass_bit(s_glass_back, i) && s_glass_rec[i].ch == a.ch &&
                s_glass_rec[i].attr == a.attr && s_glass_rec[i].face == a.face)
                s_glass_rec[i] = s_back[i];
        }
    }
}

/* A later opaque write (for example a selection plate over a range
   ring) owns both colours, even if the glass bit is still set. */
static inline bool glass_matches(size_t i)
{
    return glass_bit(s_glass_back, i) &&
           s_back[i].ch == s_glass_rec[i].ch && s_back[i].attr == s_glass_rec[i].attr &&
           s_back[i].face == s_glass_rec[i].face;
}

static bool glass_live(int col, int row, size_t i)
{
    return image_cell(col, row) && glass_matches(i);
}

static bool image_changed(int col, int row)
{
    if (s_image_shifted && image_cell(col, row)) {
        /* image_shift also copied the exact new pixel band. */
        return false;
    }
    if (s_tv_video || s_image_ring || !s_image_previous_valid || !image_cell(col, row)) return true;
    const int x = col - s_image_rect.x, y = row - s_image_rect.y;
    const int x0 = x * s_image_w / s_image_rect.w;
    const int x1 = ((x + 1) * s_image_w + s_image_rect.w - 1) / s_image_rect.w;
    const int y0 = y * s_image_h / s_image_rect.h;
    const int y1 = ((y + 1) * s_image_h + s_image_rect.h - 1) / s_image_rect.h;
    for (int r = y0; r < y1; r++) {
        const size_t off = (size_t)r * s_image_w + x0;
        if (memcmp(s_image + off, s_image_previous + off, (size_t)(x1 - x0) * sizeof(uint16_t)))
            return true;
    }
    return false;
}

/* Standalone panel tools can link the rasterizer without a screen router.
   Snapshot the layout once per present, including for dirty rectangles,
   pointer gaps and hit testing of the frame currently on the glass. */
extern bool ls_tui_screen_is_full(void) __attribute__((weak));
static bool s_full_grid, s_edge_image, s_fit_image;

/* THE BAR ROWS SIT IN A TALLER BAND THAN THEY ARE.

   paint_bar_ends floods the margin outside the grid with the bar's colour so
   the bar meets the glass instead of floating a cell inside it. That makes
   the painted top bar s_oy + s_ch tall - 38 px against a 17 px cell on this
   panel - with the text in the bottom 17.

   The grid itself cannot move: ls_tui_corner_inset picks s_oy so the corner
   CELLS clear the rounded arc, and that has its own suite. So the status
   row, and only that, rasterises centred in the band painted for it, and
   paint_bar_ends fills the rest of that band FULL WIDTH rather than only at
   the ends. Getting that second half wrong is what left an unpainted strip
   under the text the first time. */
static int bar_row_offset(int row)
{
    if (s_full_grid) return 0;
    /* Top bar: the band is 0 .. s_oy + s_ch, so a centred cell starts at
       s_oy / 2 instead of s_oy. */
    if (row == 0) return -(s_oy / 2);
    return 0;
}

/* The pixel rows the status row's own cells occupy, after the offset. */
static void bar_text_span(int *top, int *bottom)
{
    const int y = s_oy + bar_row_offset(0);
    *top = y;
    *bottom = y + s_ch;
}

static void blit_image_cell(uint16_t *fb, int native_w, int col, int row,
                            int x0, int y0)
{
    s_image_copy_bytes += (uint32_t)s_cw * s_ch * sizeof(uint16_t);
    if (s_image_prefilled) return;
#if LS_TUI_TV_VIDEO
    if (s_tv_video && s_landscape && !s_image_ring && !s_image_x0 && !s_image_y0 &&
        x0 + s_cw <= s_screen_w && y0 + s_ch <= s_screen_h) {
        /* Only the TV path in landscape. Coordinates are the same nearest
           source sample as the general cell painter. */
        const int iw = s_image_rect.w * s_cw, ih = s_image_rect.h * s_ch;
        static uint32_t *map;
        static int sw, sh, dw, dh;
        if (!map) map = ls_mem_plain(heap_caps_malloc(2 * 1280 * sizeof(*map), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (map && iw <= 1280 && ih <= 1280 && iw > 0 && ih > 0) {
            if (iw != dw || ih != dh || sw != s_image_w || sh != s_image_h) {
                dw = iw; dh = ih; sw = s_image_w; sh = s_image_h;
                for (int i = 0; i < iw; i++) map[i] = i * sw / iw;
                for (int i = 0; i < ih; i++) map[1280 + i] = (i * sh / ih) * sw;
            }
            const uint32_t *xx = map + (col - s_image_rect.x) * s_cw;
            const uint32_t *yy = map + 1280 + (row - s_image_rect.y) * s_ch;
            uint16_t *run = fb + landscape_index(x0, y0, native_w);
            const int dx = s_cw_rotation ? -native_w : native_w;
            for (int x = 0; x < s_cw; x++, run += dx) {
                const uint16_t *src = s_image + xx[x];
                if (s_cw_rotation) for (int y = 0; y < s_ch; y++) run[y] = src[yy[y]];
                else for (int y = 0; y < s_ch; y++) run[-y] = src[yy[y]];
            }
            return;
        }
    }
#endif
    /* Full-image paints used the scaled sampler even when source pixels
       already matched the panel. The same divides/modulos were repeated for
       every cell of RF/audio waterfalls and native map images. Keep exact
       pixel coordinates here; the scaled path below remains the fallback. */
    if (s_image_w == s_image_rect.w * s_cw && s_image_h == s_image_rect.h * s_ch) {
        int nx = s_cw < 32 ? s_cw : 32, ny = s_ch < 32 ? s_ch : 32;
        if (nx > s_screen_w - x0) nx = s_screen_w - x0;
        if (ny > s_screen_h - y0) ny = s_screen_h - y0;
        int sx = (col - s_image_rect.x) * s_cw + s_image_x0;
        int sy = (row - s_image_rect.y) * s_ch + s_image_y0;
        if (sx >= s_image_w) sx -= s_image_w;
        if (sy >= s_image_h) sy -= s_image_h;
        if (s_landscape) {
            for (int x = 0; x < nx; x++) {
                uint16_t *run = fb + landscape_index(x0 + x, y0, native_w);
                int source_x = sx + x;
                if (source_x >= s_image_w) source_x -= s_image_w;
                const uint16_t *src = s_image + (size_t)sy * s_image_w + source_x;
                const int first = ny < s_image_h - sy ? ny : s_image_h - sy;
                for (int y = 0; y < first; y++)
                    run[s_cw_rotation ? y : -y] = src[(size_t)y * s_image_w];
                src = s_image + source_x;
                for (int y = first; y < ny; y++)
                    run[s_cw_rotation ? y : -y] = src[(size_t)(y - first) * s_image_w];
            }
        } else if (nx > 0) {
            const int first = nx < s_image_w - sx ? nx : s_image_w - sx;
            for (int y = 0; y < ny; y++) {
                int source_y = sy + y;
                if (source_y >= s_image_h) source_y -= s_image_h;
                uint16_t *run = fb + (size_t)(y0 + y) * native_w + x0;
                const uint16_t *src = s_image + (size_t)source_y * s_image_w;
                memcpy(run, src + sx, (size_t)first * sizeof(*run));
                if (first < nx) memcpy(run + first, src, (size_t)(nx - first) * sizeof(*run));
            }
        }
        return;
    }
    {
        const int iw = s_image_rect.w * s_cw, ih = s_image_rect.h * s_ch;
        /* Source coordinates once per cell, not a divide per pixel, and the
           inner loop along the framebuffer's contiguous axis. */
        /* Cells in a scanline share source rows. Keep the complete key:
           a moving ring or a regrid can change the mapping mid-frame. */
        uint16_t sxs[32];
        static EXT_RAM_BSS_ATTR uint16_t sys[32];
        static int last_row, last_offset, last_height, last_h, last_ch;
        const int nx = s_cw < 32 ? s_cw : 32, ny = s_ch < 32 ? s_ch : 32;
        const int dy = row - s_image_rect.y;
        if (dy != last_row || s_image_y0 != last_offset || s_image_h != last_height ||
            ih != last_h || s_ch != last_ch) {
            for (int y = 0; y < ny; y++)
                sys[y] = (uint16_t)(((dy*s_ch+y)*s_image_h/ih+s_image_y0)%s_image_h);
            last_row=dy; last_offset=s_image_y0; last_height=s_image_h;
            last_h=ih; last_ch=s_ch;
        }
        /* Advance one exact rational sample at a time. The ring origin is
           normalized, so each source index can wrap at most once. */
        int num=(col-s_image_rect.x)*s_cw*s_image_w;
        int sx=num/iw+s_image_x0, rem=num%iw;
        int step=s_image_w/iw, frac=s_image_w%iw;
        for(int x=0;x<nx;x++) {
            sxs[x]=(uint16_t)(sx>=s_image_w?sx-s_image_w:sx);
            sx+=step;
            rem+=frac;
            if(rem>=iw) { rem-=iw; sx++; }
        }
        if (s_landscape) {
            for (int x = 0; x < nx && x0 + x < s_screen_w; x++) {
                uint16_t *run = fb + landscape_index(x0+x,y0,native_w);
                const uint16_t *src = s_image + sxs[x];
                for (int y = 0; y < ny && y0 + y < s_screen_h; y++)
                    run[s_cw_rotation ? y : -y] = src[(size_t)sys[y] * s_image_w];
            }
        } else {
            for (int y = 0; y < ny && y0 + y < s_screen_h; y++) {
                uint16_t *run = fb + (uint32_t)(y0 + y) * native_w + x0;
                const uint16_t *src = s_image + (size_t)sys[y] * s_image_w;
                for (int x = 0; x < nx && x0 + x < s_screen_w; x++)
                    run[x] = src[sxs[x]];
            }
        }
    }
}

/* Coverage, 0 to 15, of one cell's glyph at every pixel of the cell. The
   same shapes blit_block and the font path paint, but as a mask, so glass
   can put ink and a halo over whatever the image left there. */
EXT_RAM_BSS_ATTR static uint8_t s_cov[32 * 32];

static bool glass_coverage(uint16_t ch, bool *halo)
{
    const int cw = s_cw < 32 ? s_cw : 32, chh = s_ch < 32 ? s_ch : 32;
    memset(s_cov, 0, sizeof(s_cov));
    *halo = true;
    if(ch>=0xff00) ch=(uint8_t)ch;
    if(ch>=0x2800 && ch<=0x28ff) {
        for(int y=0;y<chh;y++) for(int x=0;x<cw;x++)
            s_cov[y*32+x]=ls_braille_pixel(ch,x,y,cw,chh)?15:0;
        return true;
    }
    if(ch>=0x2000 && ls_box_is(ch)) {
        ls_box_mask_t m;
        ls_box_mask(ch,cw,chh,&m);
        for(int y=0;y<chh;y++) for(int x=0;x<cw;x++)
            s_cov[y*32+x]=(m.r[y]>>x&1)?15:0;
        return true;
    }
    /* A Cyrillic letter has a byte the blocks would otherwise claim. */
    const ls_font_t *face = s_font;
    const int slot = tui_cyr_slot(ch);
    if (slot >= 0) {
        face = ls_font_cyr_page(s_font);
        ch = (uint16_t)slot;
        if (!face) return false;
        goto glyph;
    }
    if (ch == ' ') return false;
    if (ch >= 0xC0) {
        const int hw = cw / 2;
        for (int sy = 0; sy < 3; sy++)
            for (int sx = 0; sx < 2; sx++) {
                if (!(ch & (1u << (sy * 2 + sx)))) continue;
                const int ya = chh * sy / 3, yb = chh * (sy + 1) / 3;
                const int xa = sx ? hw : 0, xb = sx ? cw : hw;
                for (int y = ya; y < yb; y++) memset(s_cov + y * 32 + xa, 15, (size_t)(xb - xa));
            }
        return true;
    }
    if (ch >= 0xA0 && ch <= 0xA7) {
        int h = chh * ((ch - 0xA0) + 1) / 8;
        if (h < 1) h = 1;
        const int cx = cw / 2 - 1;
        for (int y = chh - h; y < chh; y++) { s_cov[y * 32 + cx] = 15; if (cx + 1 < cw) s_cov[y * 32 + cx + 1] = 15; }
        return true;
    }
    if (ch >= 0x90 && ch <= 0x93) {
        static const uint8_t mix[4] = { 4, 8, 12, 15 };
        for (int y = 0; y < chh; y++) memset(s_cov + y * 32, mix[ch - 0x90], (size_t)cw);
        *halo = false;
        return true;
    }
    if (ch >= 0x80 && ch <= 0x8F) {
        const int hw = cw / 2, hh = chh / 2;
        for (int q = 0; q < 4; q++) {
            if (!(ch & (1u << q))) continue;
            const int xa = (q & 1) ? hw : 0, xb = (q & 1) ? cw : hw;
            const int ya = (q & 2) ? hh : 0, yb = (q & 2) ? chh : hh;
            for (int y = ya; y < yb; y++) memset(s_cov + y * 32 + xa, 15, (size_t)(xb - xa));
        }
        return true;
    }
glyph:;
    const ls_font_glyph_t *dsc = ls_font_glyph(face, (uint8_t)ch);
    if (!dsc) return false;
    const uint8_t *bmp = &face->bitmap[dsc->bitmap_index];
    const int gx = dsc->ofs_x;
    const int gy = (s_ch - face->base_line) - dsc->box_h - dsc->ofs_y;
    for (int y = 0; y < dsc->box_h; y++) {
        const int py = gy + y;
        if (py < 0 || py >= chh) continue;
        for (int x = 0; x < dsc->box_w; x++) {
            const int px = gx + x;
            if (px < 0 || px >= cw) continue;
            const uint32_t bit = (uint32_t)y * dsc->box_w + x;
            uint8_t cov = (bit & 1) ? (bmp[bit >> 1] & 0x0F) : (bmp[bit >> 1] >> 4);
            if (s_draw_crisp) cov = cov >= 8 ? 15 : 0;
            s_cov[py * 32 + px] = cov;
        }
    }
    return true;
}

bool ls_tui_glass_mask(uint16_t glyph, uint8_t *mask, bool *halo)
{
    bool ink = glass_coverage(glyph, halo);
    for (int y = 0; y < s_ch; y++)
        for (int x = 0; x < s_cw; x++)
            mask[y * s_cw + x] = ink && y < 32 && x < 32 ? s_cov[y * 32 + x] : 0;
    return ink;
}

/* A glyph over the image: the picture shows through, the glyph is inked in
   its foreground, and a one pixel halo in its background colour keeps it
   readable over any part of the map. */
static void blit_glass(uint16_t *fb, int native_w, int x0, int y0, const tui_cell *cell)
{
    bool halo=false;
    const bool dots=cell->ch>=0x2800 && cell->ch<=0x28ff;
    if(!dots && !glass_coverage(cell->ch, &halo)) return;
    const uint16_t fg = attr_fg(cell->attr), bg = attr_bg(cell->attr);
    const int cw = s_cw < 32 ? s_cw : 32, chh = s_ch < 32 ? s_ch : 32;
    if(dots) dot_geometry(cw,chh);
    /* The halo test is the union of a 3x3 neighbourhood at coverage
       >= 6. Dilate once per row instead of rescanning for every blank. */
    static EXT_RAM_BSS_ATTR uint32_t rows[34];
    if(!dots && halo) {
        rows[0]=rows[chh+1]=0;
        for(int y=0;y<chh;y++) {
            uint32_t mask=0;
            for(int x=0;x<cw;x++)
                if(s_cov[32*y+x]>=6) mask|=UINT32_C(1)<<x;
            rows[y+1]=mask|(mask<<1)|(mask>>1);
        }
    }
    for (int y = 0; y < chh; y++) {
        const int py = y0 + y;
        if (py < 0 || py >= s_screen_h) continue;
        for (int x = 0; x < cw; x++) {
            const int px = x0 + x;
            if (px < 0 || px >= s_screen_w) continue;
            const int k=32*y+x;
            const uint8_t c=dots ? ((cell->ch&s_dots[k].dot)?15:0) : s_cov[k];
            if(dots) {
                if(!(cell->ch&s_dots[k].halo)) continue;
            } else if(!c && (!halo ||
                      !((rows[y]|rows[y+1]|rows[y+2]) & (UINT32_C(1)<<x)))) continue;
            const uint32_t idx = s_landscape
                ? landscape_index(px,py,native_w)
                : (uint32_t)py * native_w + px;
            fb[idx] = c ? blend565(fg, fb[idx], (uint8_t)(c * 17))
                        : blend565(bg, fb[idx], 200);
        }
    }
}

/* The desktop cursor is a transparent sprite over four cells. The outline's
   upper-left pixel is the tip, in the cell that receives the input. */
static const char s_pointer_mask[24][17] = {
    "##",
    "#+#",
    "#++#",
    "#+++#",
    "#++++#",
    "#+++++#",
    "#++++++#",
    "#+++++++#",
    "#++++++++#",
    "#+++++++++#",
    "#++++++++++#",
    "#+++++++++++#",
    "#++++++++++++#",
    "#+++++++######",
    "#+++++++#",
    "#+++##+++#",
    "#++# #+++#",
    "#+#   #+++#",
    "##    #+++#",
    "       #+++#",
    "       #+++#",
    "        #+#",
    "        ##",
    "        #",
};
static tui_rect s_pointer_next, s_pointer_front;

void ls_tui_pointer_overlay(int col, int row)
{
    const bool visible = col >= 0 && col < s_cols && row >= 0 && row < s_rows;
    s_pointer_next = tui_rect_make(col, row, visible ? 2 : 0, 2);
}

static int pointer_gap_after(int row)
{
    return row == 0 ? -bar_row_offset(0) : 0;
}

static void blit_pointer(uint16_t *fb, int native_w, int col, int row, int first_y, int last_y)
{
    const int x0 = s_ox + col * s_cw;
    const int y0 = s_oy + row * s_ch + bar_row_offset(row);
    const int sx = (col - s_pointer_next.x) * 8;
    const int sy = (row - s_pointer_next.y) * 12;
    const int height = s_ch + (sy ? 0 : pointer_gap_after(row));
    for (int y = first_y; y < last_y && y0 + y < s_screen_h; y++) {
        const char *mask = s_pointer_mask[sy + y * 12 / height];
        const int inset = first_y ? ls_tui_row_inset(y0 + y, s_screen_h, s_corner_r) : 0;
        for (int x = 0; x < s_cw && x0 + x < s_screen_w; x++) {
            const char mark = mask[sx + x * 8 / s_cw];
            if (mark != '#' && mark != '+') continue;
            const int px = x0 + x, py = y0 + y;
            if (px < inset || px >= s_screen_w - inset) continue;
            const uint32_t i = s_landscape ? landscape_index(px, py, native_w)
                                           : (uint32_t)py * native_w + px;
            fb[i] = mark == '+' ? 0xffe0 : 0;
        }
    }
}

static void blit_caption(uint16_t *fb, int stride, int x0, int y0, const tui_cell *cell)
{
    const int part = cell->ch & 0xff00;
    /* Align the capital line, not the font's descender space. Use the
       same baseline for every letter, including accents and punctuation. */
    int dy = 0;
    if (part == LS_FACE_TOP || part == LS_FACE_BOTTOM) {
        const ls_font_glyph_t *cap = ls_font_glyph(s_font, 'H');
        dy = cap ? s_font->base_line + cap->ofs_y + cap->box_h / 2 : s_ch / 2;
        if (part == LS_FACE_BOTTOM) dy -= s_ch;
    }
    const uint16_t ink = attr_fg(cell->attr), hue = attr_bg(cell->attr);
    const bool pair = ls_tui_caption_pair(cell->ch);
    const uint16_t paper = cell->face == TUI_PAPER_MEDIUM ? blend565(hue, attr_bg(0), 128)
                         : !pair && TUI_ATTR_FG(cell->attr) ? blend565(hue, attr_bg(0), 64) : hue;
    const int code = (uint16_t)cell->ch - LS_FACE_PAIR;
    const int split = pair ? (s_cw * (1 + code / LS_FACE_STEP) + 2) / 4 : 0;
    for (int side = pair ? 0 : 1; side <= 1; ++side) {
        const int start = side ? split : 0, end = side ? s_cw : split;
        const int glyph = !pair ? (uint8_t)cell->ch : side ? ls_tui_caption_byte(cell->ch)
                                                           : 32 + (code % LS_FACE_STEP) / 96;
        bool halo;
        glass_coverage(glyph, &halo);
        for (int y = 0; y < s_ch && y0 + y < s_screen_h; ++y) {
            const int sy = y - dy;
            for (int x = start; x < end && x0 + x < s_screen_w; ++x) {
                const int sx = x - split + (side ? 0 : s_cw);
                const int a = (unsigned)sy < 32 && sx < 32 ? s_cov[sy * 32 + sx] : 0;
                const uint32_t i = s_landscape ? landscape_index(x0+x, y0+y, stride)
                                               : (uint32_t)(y0+y)*stride + x0+x;
                fb[i] = a ? blend565(ink, paper, a * 17) : paper;
            }
        }
    }
}

/* A legacy signed byte is valid. A packed caption with the same low
   byte is still text, even on top of a live image. */
static inline bool image_byte(int16_t ch)
{
    return ch == (uint8_t)LS_TUI_IMAGE_CELL || ch == (int8_t)LS_TUI_IMAGE_CELL;
}

static inline void paint_logical(uint16_t *fb, int native_w, int x, int y,
                                 int w, int h, uint16_t c, bool dirty);

/* A cell of the full block behind the - or + of a level (ls_tray_end). The
   sign has the block on both sides. A name can touch the block on one. */
static inline bool block_ground(const tui_cell *cell)
{
    return (cell->face&(TUI_FACE|TUI_LIT|TUI_KEY_VALUE|TUI_LEFT|TUI_RIGHT|TUI_TEXT))==(TUI_FACE|TUI_LIT);
}
static inline bool face_block(const tui_cell *cell, int col)
{
    if ((cell->face&TUI_TEXT)!=TUI_TEXT) return block_ground(cell);
    return (cell->face&(TUI_FACE|TUI_LIT|TUI_KEY_VALUE))==(TUI_FACE|TUI_LIT) &&
           col>0 && col+1<s_cols && block_ground(cell-1) && block_ground(cell+1);
}

/* A half-cell label can reach the cell to its right and the one below.
   Clip the four possible source glyphs to this tile, including in a
   partially repainted sheet. The cell feed retains ordinary text. */
static void blit_face(uint16_t *fb, int stride, int x0, int y0, int col, int row, const tui_cell *cell)
{
    const unsigned flags = cell->face;
    /* Each outer tile is cropped independently. A plus or a side
       stroke can straddle a cell boundary on a fractional column. */
    int left=-s_cw,right=2*s_cw;
    if (flags&TUI_LEFT) left=TUI_ATTR_BG(cell->attr);
    else if (col && (cell[-1].face&(TUI_FACE|TUI_LEFT))==(TUI_FACE|TUI_LEFT))
        left=TUI_ATTR_BG(cell[-1].attr)-s_cw;
    if (flags&TUI_RIGHT) right=s_cw-TUI_ATTR_BG(cell->attr);
    else if (col+1<s_cols && (cell[1].face&(TUI_FACE|TUI_RIGHT))==(TUI_FACE|TUI_RIGHT))
        right-=TUI_ATTR_BG(cell[1].attr);
    const uint16_t hue=attr_fg(cell->attr), black=wb565(PALETTE[TUI_BLACK]);
    const ls_key_ink_t inkset=ls_key_ink(hue,black,wb565(PALETTE[TUI_WHITE|TUI_BRIGHT]),flags&TUI_LIT);
    const uint16_t paper=face_block(cell,col) ? hue : inkset.paper;
    const bool edge=left>-s_cw || right<2*s_cw;
    const bool text=(flags&TUI_TEXT)==TUI_TEXT;
    const bool square_panel=ls_tui_is_square();
    bool continuous=!text && (flags&TUI_KEY_VALUE);
    if (!square_panel && edge && text) {
        /* Text can start in the left frame tile on a fractional pitch.
           The right frame tile has no text start and keeps the frame style. */
        for (int i=1; col+i<s_cols; ++i) {
            const unsigned next=cell[i].face;
            if (!(next&TUI_FACE) || (next&TUI_LEFT)) break;
            if (next&TUI_RIGHT) {
                continuous=(next&TUI_KEY_VALUE)!=0;
                break;
            }
        }
    }
    const bool square=square_panel || continuous;
    const bool rail=(flags&TUI_TEXT) && (flags&TUI_TEXT)!=TUI_TEXT;
    /* With three large cells the first line starts halfway down the
       first tile. Text uses both rule bits, so identify its top edge
       by the paired lower rule. Leave 8 px between adjacent frames. */
    const bool compact_edge=square && s_cw==15 && (flags&TUI_HALF_Y) &&
        (rail || (!(flags&TUI_KEY_VALUE) && row+2<s_rows &&
         (cell[2*s_cols].face&(TUI_FACE|TUI_TEXT|TUI_HALF_Y))==(TUI_FACE|TUI_BOTTOM|TUI_HALF_Y)));
    bool halo;
    if (!edge && !rail && !compact_edge) {
        /* Interior tiles have no border pixels. Paint their paper in native
           runs before the same label strips and spill as the framed tiles. */
        paint_logical(fb, stride, x0, y0, s_cw, s_ch, paper, false);
    } else {
        /* The tall panels use the font's +---+, | and = rules. Keep the
           side stroke clear of words that take all but half a cell per side. */
        const int ch=rail ? (edge && cell->ch!='=' ? '+' : cell->ch) : '|';
        const bool ascii=!square && (rail || edge) && glass_coverage(ch,&halo);
        for (int y=0; y<s_ch; ++y) {
            const bool top=flags&TUI_TOP;
            const int inset=continuous ? 3 : 0;
            int line=compact_edge ? (top ? 4 : s_ch-5) : s_ch/2+(top?-inset:inset);
            if (continuous && (flags&TUI_BOTTOM) && s_screen_h>1202 && s_screen_w<s_screen_h &&
                y0+line>1202) line=1202-y0;
            const bool rule=(rail || compact_edge) && y==line;
            for (int x=0; x<s_cw; ++x) {
                const int u=x-left<right-1-x ? x-left : right-1-x;
                uint16_t colour=rail || u<s_cw/2 ? black : paper;
                if (square) {
                    const bool side=(!rail && !compact_edge) || (top ? y>=line : y<=line);
                    if (compact_edge || (continuous && rail))
                        colour=side && abs(y-line)>=5 && u>=s_cw/2 ? paper : black;
                    if ((u==0 && side) || (rule && u>=0)) colour=hue;
                } else if (ascii && u>=0 && y<32) {
                    int sx=x;
                    if (edge) {
                        int inset=rail ? 0 : s_cw/4;
                        sx=x-left<right-1-x ? u+inset : s_cw-1-u-inset;
                    }
                    /* Continue the dash beyond a corner that ends mid-cell. */
                    if (rail && u>=s_cw && edge) {
                        if (ch=='=') sx=u%s_cw;
                        else if (rule && (u%s_cw)>=2 && (u%s_cw)<s_cw-2) colour=hue;
                    }
                    if (sx>=0 && sx<s_cw && sx<32 && s_cov[y*32+sx])
                        colour=blend565(hue,black,s_cov[y*32+sx]*17);
                }
                const int px=x0+x, py=y0+y;
                if (px>=s_screen_w || py>=s_screen_h) continue;
                fb[s_landscape ? landscape_index(px,py,stride) : py*stride+px]=colour;
            }
        }
    }
    /* On a three-cell picker the lower half of a shifted value lands
       on the last tile. Do not discard it with the bottom border. */
    if (rail && (flags&TUI_TOP) && !compact_edge) return;
    for (int j=0; j<=1 && j<=row; j++) for (int i=0; i<=1 && i<=col; i++) {
        const tui_cell *g=cell-j*s_cols-i;
        if ((g->face&(TUI_FACE|TUI_TEXT))!=(TUI_FACE|TUI_TEXT) ||
            (j && !(g->face&TUI_HALF_Y))) continue;
        const int shift=TUI_ATTR_BG((g->face&TUI_LEFT) && col-i+1<s_cols ? g[1].attr : g->attr);
        if (i && !shift) continue;
        const bool block=face_block(g,col-i);
        const uint16_t ink=block ? black : g->face&TUI_KEY_VALUE ? inkset.value : inkset.name;
        const uint16_t base=block ? hue : inkset.strip;
        const int dx=shift-i*s_cw;
        const int dy=((g->face&TUI_HALF_Y) ? s_ch/2 : 0)-j*s_ch;
        const int x_start = dx < 0 ? -dx : 0;
        const int y_start = dy < 0 ? -dy : 0;
        int x_end = s_cw < 32 ? s_cw : 32;
        int y_end = s_ch < 32 ? s_ch : 32;
        if (x_end > s_cw - dx) x_end = s_cw - dx;
        if (y_end > s_ch - dy) y_end = s_ch - dy;
        if (x_end > s_screen_w - x0 - dx) x_end = s_screen_w - x0 - dx;
        if (y_end > s_screen_h - y0 - dy) y_end = s_screen_h - y0 - dy;
        if (x_start >= x_end || y_start >= y_end) continue;

        const int px = x0 + dx + x_start;
        const int py = y0 + dy + y_start;
        if (g->ch == ' ' || !glass_coverage(g->ch, &halo)) {
            paint_logical(fb, stride, px, py, x_end - x_start, y_end - y_start, base, false);
        } else if (s_landscape) {
            const int step = s_cw_rotation ? 1 : -1;
            for (int x = x_start; x < x_end; x++) {
                uint16_t *run = fb + landscape_index(px + x - x_start, py, stride);
                for (int y = y_start; y < y_end; y++)
                    run[(y - y_start) * step] = blend565(ink, base, s_cov[y * 32 + x] * 17);
            }
        } else {
            for (int y = y_start; y < y_end; y++) {
                uint16_t *run = fb + (size_t)(py + y - y_start) * stride + px;
                const uint8_t *coverage = s_cov + y * 32;
                for (int x = x_start; x < x_end; x++)
                    run[x - x_start] = blend565(ink, base, coverage[x] * 17);
            }
        }
    }
}

/* The right border can begin in the previous tile. Compare the
   next tile before the left-to-right diff replaces its old state. */
static bool face_neighbor_changed(const tui_cell *a,const tui_cell *b,int col)
{
    if (!(b->face&TUI_FACE) || col+1>=s_cols) return false;
    return ((a[1].face|b[1].face)&TUI_RIGHT || (b->face&TUI_LEFT)) &&
           (a[1].face!=b[1].face || a[1].attr!=b[1].attr);
}

static void invalidate_spill(tui_cell *front, const tui_cell *back, int col, int row)
{
    if (!((front->face | back->face) & TUI_FACE)) return;
    const unsigned shift = front->face | back->face;
    const bool spill=(shift&TUI_TEXT)==TUI_TEXT || (shift&TUI_LEFT);
    if (spill && col+1<s_cols) front[1].ch=-1;
    if ((shift&TUI_HALF_Y) && row+1<s_rows) {
        front[s_cols].ch=-1;
        if (spill && col+1<s_cols) front[s_cols+1].ch=-1;
    }
}

static inline void glyph_pixel(uint16_t *dst, const uint8_t *bitmap, unsigned bit)
{
    const uint8_t pair = bitmap[bit >> 1];
    uint8_t coverage = bit & 1 ? pair & 15 : pair >> 4;
    if (s_draw_crisp) coverage = coverage >= 8 ? 15 : 0;
    if (coverage) *dst = s_ramp[coverage];
}

static void blit_cell(uint16_t *fb, int native_w, int native_h,
                      int col, int row, const tui_cell *cell, bool image_under_ink, int dy)
{
    (void)native_h;
    const int x0 = s_ox + col * s_cw;
    const int y0 = s_oy + row * s_ch + bar_row_offset(row) + dy;
    if ((cell->face & ~1) == TUI_PLOT && plot_cell(col, row)) {
        blit_plot_cell(fb, native_w, col, row, x0, y0);
        if (cell->face == TUI_PLOT_TEXT) blit_glass(fb, native_w, x0, y0, cell);
        return;
    }
    if ((cell->ch >= LS_FACE_TEXT && cell->ch < LS_FACE_BOTTOM + 256) ||
        ls_tui_caption_pair(cell->ch) ||
        cell->face == TUI_PAPER_LIGHT || cell->face == TUI_PAPER_MEDIUM) {
        blit_caption(fb, native_w, x0, y0, cell);
        return;
    }
    if (image_under_ink || (image_byte(cell->ch) && image_cell(col, row))) {
        blit_image_cell(fb, native_w, col, row, x0, y0);
        return;
    }

    if (cell->face & TUI_FACE) {
        blit_face(fb,native_w,x0,y0,col,row,cell);
        return;
    }
    const uint16_t bg = attr_bg(cell->attr);
    if ((cell->face & TUI_DIAL) && cell->ch==':') {
        const uint16_t fg = attr_fg(cell->attr);
        const int d = cell->face & 63;
        for (int y=0; y<s_ch && y+y0<s_screen_h; y++)
            for (int x=0; x<s_cw && x+x0<s_screen_w; x++) {
                const int px=x+x0, py=y+y0;
                fb[s_landscape ? landscape_index(px,py,native_w) : py*native_w+px] =
                    (x>=d-1 && x<=d+1 && py%11<6) ? fg : bg;
            }
        return;
    }

    /* A Cyrillic letter comes from its face's Cyrillic page (tui_cyr.h);
       its byte is one the blocks below would otherwise claim. */
    const ls_font_t *face = s_font;
    const ls_font_glyph_t *dsc;
    const int slot = tui_cyr_slot(cell->ch);
    if (slot >= 0) {
        face = ls_font_cyr_page(s_font);
        dsc = face ? ls_font_glyph(face, (uint8_t)slot) : NULL;
    } else {
        /* Blocks paint the whole cell themselves, background included. */
        if ((uint16_t)cell->ch >= 0x80 &&
            blit_block(fb, native_w, x0, y0, cell->ch, attr_fg(cell->attr), bg)) return;
        dsc = ls_font_glyph(s_font, (uint8_t)cell->ch);
    }
    const uint8_t *bmp = dsc ? &face->bitmap[dsc->bitmap_index] : NULL;
    const bool have = dsc != NULL;
    if (have) ramp_for(cell->attr);

    /* Walk whichever axis is contiguous in the framebuffer. Portrait
       stores a row of pixels next to each other; landscape, because the grid
       is transposed onto a portrait panel, stores a *column* next to each
       other. Writing across the stride instead of along it was costing 12.9 us
       a cell for 170 pixels, which is most of a PSRAM burst thrown away per
       write. */
    /* Two pixels per store. The background is the bulk of the work -
       every cell fills all 170 px whether or not a glyph lands on them - and
       RGB565 means two fit in a word. Halves the store count on the run that
       dominates the blit. */
    const uint32_t bg2 = ((uint32_t)bg << 16) | bg;
    if (s_landscape) {
        int n = s_ch;
        if (y0 + n > s_screen_h) n = s_screen_h - y0;
        for (int x = 0; x < s_cw; x++) {
            int px = x0 + x;
            if (px >= s_screen_w) break;
            uint16_t *run = fb + landscape_run(px,y0,n,native_w);
            fill_run(run, n, bg, bg2);
        }
    } else {
        int n = s_cw;
        if (x0 + n > s_screen_w) n = s_screen_w - x0;
        for (int y = 0; y < s_ch; y++) {
            int py = y0 + y;
            if (py >= s_screen_h) break;
            fill_run(fb + (uint32_t)py * native_w + x0, n, bg, bg2);
        }
    }
    if (!have) return;

    const int gx = x0 + dsc->ofs_x;
    const int gy = y0 + (s_ch - face->base_line) - dsc->box_h - dsc->ofs_y;

    /* Clip the glyph once. Walk adjacent framebuffer pixels along rows in
       portrait and along logical columns in either quarter turn. */
    const int x0g = gx < 0 ? -gx : 0;
    const int y0g = gy < 0 ? -gy : 0;
    const int x1g = gx + dsc->box_w > s_screen_w ? s_screen_w - gx : dsc->box_w;
    const int y1g = gy + dsc->box_h > s_screen_h ? s_screen_h - gy : dsc->box_h;
    if (x0g >= x1g || y0g >= y1g) return;
    const unsigned pitch = dsc->box_w;
    if (s_landscape) {
        const int step = s_cw_rotation ? 1 : -1;
        for (int x = x0g; x < x1g; x++) {
            uint16_t *dst = fb + landscape_index(gx + x, gy + y0g, native_w);
            unsigned bit = y0g * pitch + x;
            for (int y = 0; y < y1g - y0g; y++, bit += pitch)
                glyph_pixel(dst + y * step, bmp, bit);
        }
    } else {
        for (int y = y0g; y < y1g; y++) {
            uint16_t *dst = fb + (uint32_t)(gy + y) * native_w + (gx + x0g);
            unsigned bit = y * pitch + x0g;
            for (int x = 0; x < x1g - x0g; x++, bit++)
                glyph_pixel(dst + x, bmp, bit);
        }
    }
}

/* What a sheet of dark glass looks like over nothing (ls_slide_ui.c). */
static uint16_t glass_of(const uint16_t *palette)
{
    const uint16_t rule = palette[TUI_BLACK | TUI_BRIGHT];
    return (uint16_t)(((rule >> 1 & 0x7BEF) + (rule >> 3 & 0x18E3)) | palette[TUI_BLACK]);
}
uint16_t ls_tui_glass565(void) { return wb565(glass_of(PALETTE)); }

/* The look, applied where it is safe to apply it: at the top of a
   present or in begin, on the task that owns the framebuffer. The palette
   the blitter indexes, the ramp built from it and the front grid all change
   together here, so no cell can be marked drawn in colours that have gone. */
LS_COLD static void look_apply(void)
{
    s_look_dirty = false;
    s_draw = ls_tui_theme_effective(s_theme, s_daylight);
    s_draw_crisp = s_crisp_text;
    memset(s_ramp_valid, 0, sizeof(s_ramp_valid));
#if defined(LS_SWIPE_TRIAL)
    memcpy(s_bar_fg, PALETTE, sizeof(s_bar_fg));
    memcpy(s_bar_bg, PALETTE, sizeof(s_bar_bg));
    s_bar_fg[TUI_BLACK] = PALETTE[TUI_WHITE | TUI_BRIGHT];
    s_bar_bg[TUI_CYAN] = glass_of(PALETTE);
    s_bar_line = wb565(PALETTE[TUI_WHITE]);
    s_bar_grip = wb565(PALETTE[TUI_YELLOW | TUI_BRIGHT]);
#endif
    ls_tui_invalidate();
}

#if defined(LS_SWIPE_TRIAL)
void ls_tui_bar_glass(bool on)
{
    if (s_bar_glass == on) return;
    s_bar_glass = on;
    s_look_dirty = true;                         /* every cell and the ends, in the next present */
}
bool ls_tui_bar_glass_on(void) { return s_bar_glass; }
#endif

/* Native rows written since the last present. The cache writeback that makes
   pixels visible costs in proportion to the rows handed to it, so a present
   hands over only these. In landscape a native row is a logical column. */
static int s_dirty_lo = INT32_MAX, s_dirty_hi = -1;
/* Native rows, including both rotations. Oversized hosts use the range
   fallback; the P4 needs only 1232 bits. No per-frame allocation. */
#define DIRTY_ROWS_MAX 2048
static uint8_t s_dirty_rows[DIRTY_ROWS_MAX / 8];

static void dirty_logical(int x, int y, int w, int h)
{
    if (w <= 0 || h <= 0) return;
    int lo, hi;
    if (s_landscape && s_cw_rotation) { lo = s_screen_w - (x + w); hi = s_screen_w - 1 - x; }
    else if (s_landscape) { lo = x; hi = x + w - 1; }
    else             { lo = y; hi = y + h - 1; }
    if (lo < s_dirty_lo) s_dirty_lo = lo;
    if (hi > s_dirty_hi) s_dirty_hi = hi;
    /* Once the range needs the full-span fallback, the bitset is unused. */
    if (s_dirty_lo < 0 || s_dirty_hi >= DIRTY_ROWS_MAX) return;
    const int first = lo >> 3, last = hi >> 3;
    const uint8_t head = (uint8_t)(0xffu << (lo & 7));
    const uint8_t tail = (uint8_t)(0xffu >> (7 - (hi & 7)));
    if (first == last) {
        s_dirty_rows[first] |= head & tail;
    } else {
        s_dirty_rows[first] |= head;
        if (last > first + 1) memset(s_dirty_rows + first + 1, 0xff, last - first - 1);
        s_dirty_rows[last] |= tail;
    }
}

/* Everything on the glass that is not a cell. */

static inline void paint_logical(uint16_t *fb, int native_w, int x, int y, int w, int h, uint16_t c, bool dirty)
{
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > s_screen_w) w = s_screen_w - x;
    if (y + h > s_screen_h) h = s_screen_h - y;
    if (w <= 0 || h <= 0) return;
    if (dirty) dirty_logical(x,y,w,h);
    const uint32_t c2 = ((uint32_t)c << 16) | c;
    if (s_landscape) {
        for (int px = x; px < x + w; px++)
            fill_run(fb + landscape_run(px,y,h,native_w),
                     h, c, c2);
    } else {
        for (int py = y; py < y + h; py++)
            fill_run(fb + (uint32_t)py * native_w + x, w, c, c2);
    }
}

static void fill_logical(uint16_t *fb, int native_w, int x, int y, int w, int h, uint16_t c)
{
    paint_logical(fb,native_w,x,y,w,h,c,true);
}

/* Consecutive changed spaces share a single flat fill and one dirty range.
   Flush before the next glyph so its spill still lands in the same order. */
static void fill_spaces(ls_panel_fb_t fb, int row_y, int first, int end, uint8_t attr)
{
    if (first < end)
        fill_logical(fb.pixels, fb.width, s_ox + first * s_cw, row_y,
                     (end - first) * s_cw, s_ch, attr_bg(attr));
}

static void paint_margin(uint16_t *fb, int native_w)
{
    const uint16_t g = PALETTE[0];
    const int gx1 = s_ox + s_cols * s_cw, gy1 = s_oy + s_rows * s_ch;
    fill_logical(fb, native_w, 0, 0, s_screen_w, s_oy, g);               /* top    */
    fill_logical(fb, native_w, 0, gy1, s_screen_w, s_screen_h - gy1, g); /* bottom */
    fill_logical(fb, native_w, 0, s_oy, s_ox, gy1 - s_oy, g);            /* left   */
    fill_logical(fb, native_w, gx1, s_oy, s_screen_w - gx1, gy1 - s_oy, g);
}

/* Bars reach the physical rounded edge; text remains inside corner_pad.
   Only the empty end caps and the margin outside them are painted here,
   never a word or a touch target.

   THIS USED TO BE LANDSCAPE ONLY, and portrait is the posture this board is
   held in. The grid stands its text off the corners - corner_pad is five
   cells at the top of a 72 px radius - and nothing put the bar back behind
   that standoff, so the status bar began fifty pixels in from the glass and
   the whole bar read as inset. The complaint is always that the border has
   been brought inside; what had been brought inside is the background, and
   the fix is to paint it back out rather than to move the text.

   The margin band outside the bar's own row goes with it. Filling the ends
   but not the strip above them leaves the bar floating a cell below the top
   edge, which is the same defect one axis over. */
/* What the bar's ends were last painted with, and whether the grid redrew any
   cell of its row since. They only change when one of those does, and in
   landscape repainting them is a scatter of single pixels across the whole
   panel, so unchanged ends are left alone. */
static uint32_t s_bar_sig = UINT32_MAX;
static bool     s_bar_row_drawn;

#if defined(LS_SWIPE_TRIAL)
/* Half the pull bar's length; past a camera that sits in the middle of it. */
static int bar_grip_half(int y)
{
    tui_rect h;
    if (!ls_tui_cutout(&h) || y + 4 <= s_oy + h.y * s_ch || y >= s_oy + (h.y + h.h) * s_ch) return 44;
    const int mid = s_screen_w / 2, a = mid - (s_ox + h.x * s_cw), b = s_ox + (h.x + h.w) * s_cw - mid;
    return a <= 0 || b <= 0 ? 44 : (a > b ? a : b) + 34;
}
bool ls_tui_bar_is_glass(void) { return s_bar_glass && !s_full_grid && (s_bar_sig >> 15 & 1); }
#endif

static bool paint_bar_ends(uint16_t *fb,int native_w)
{
    /* An immersive app owns every row, even if its cells use bar colours. */
    if (s_full_grid) return false;
    const int pad=ls_tui_corner_pad(0);
    const int left=s_ox+pad*s_cw;
    const int right=s_ox+(s_cols-pad)*s_cw;
    const uint8_t attr=s_back[pad].attr;
    /* Arbitrary surfaces (including pixel/touch calibration) do not have
       router bars. Their edge CELLS are never touched - but the margin
       outside the grid still has to be put back, because the last screen
       may have left this strip painted its bar colour and nothing else
       repaints the margin between look changes. */
    const bool is_bar=TUI_ATTR_BG(attr)==TUI_CYAN;
#if defined(LS_SWIPE_TRIAL)
    const bool lip=is_bar && s_bar_glass;
    const uint16_t color=lip?wb565(s_bar_bg[TUI_CYAN]):is_bar?attr_bg(attr):PALETTE[0];
#else
    const uint16_t color=is_bar?attr_bg(attr):PALETTE[0];
#endif
    const uint32_t sig=((uint32_t)color<<16)|((uint32_t)is_bar<<15)|
                       ((uint32_t)(pad&0x7F)<<8)|(uint32_t)(s_corner_r&0xFF);
    if(sig==s_bar_sig && !s_bar_row_drawn) return false;
    s_bar_sig=sig;
    s_bar_row_drawn=false;
    /* Out to the glass on the bar's own side, and no further: the rest of the
       panel is the grid's. */
    const int y1=s_oy+s_ch;
    for(int y=0;y<y1;y++) {
        const int inset=ls_tui_row_inset(y,s_screen_h,s_corner_r);
        int text_top, text_bottom;
        bar_text_span(&text_top, &text_bottom);
        if(y>=text_top && y<text_bottom) {
            if(!is_bar) continue;
            /* The grid has already drawn the middle of this row, text
               and all. Only the ends are ours. */
            if(left>inset) fill_logical(fb,native_w,inset,y,left-inset,1,color);
            if(s_screen_w-inset>right)
                fill_logical(fb,native_w,right,y,s_screen_w-inset-right,1,color);
#if defined(LS_SWIPE_TRIAL)
        } else if(lip && y>=text_bottom && s_screen_w-2*inset>0) {
            /* Under the words: the glass, the pull bar in it, the line it ends in. */
            const int room=y1-2-text_bottom, at=text_bottom+(room-4)/2;
            if(y>=y1-2) fill_logical(fb,native_w,inset,y,s_screen_w-2*inset,1,s_bar_line);
            else if(room<4 || y<at || y>=at+4) fill_logical(fb,native_w,inset,y,s_screen_w-2*inset,1,color);
            else {
                const int half=bar_grip_half(at), mid=s_screen_w/2;
                fill_logical(fb,native_w,inset,y,mid-half-inset,1,color);
                fill_logical(fb,native_w,mid-half,y,2*half,1,s_bar_grip);
                fill_logical(fb,native_w,mid+half,y,s_screen_w-inset-mid-half,1,color);
            }
#endif
        } else if(s_screen_w-2*inset>0) {
            /* Outside the grid entirely, so the bar takes the lot. */
            fill_logical(fb,native_w,inset,y,s_screen_w-2*inset,1,color);
        }
    }
    return true;
}

static inline bool reserved_cell(int col, int row);

/* The status row leaves a strip between two cells. Extend the pointer through that strip and restore only its old columns on moves. */
static void paint_pointer_gaps(uint16_t *fb, int native_w, bool painted)
{
    const int row = 0;
    const bool was = s_pointer_front.w && s_pointer_front.y == row;
    const bool now = s_pointer_next.w && s_pointer_next.y == row;
    if (!was && !now) return;
    const bool moved = was != now || s_pointer_front.x != s_pointer_next.x;
    const int gap = pointer_gap_after(row);
    if ((!moved && !painted) || gap <= 0) return;
    const int y = s_oy + row * s_ch + bar_row_offset(row) + s_ch;
    if (was && moved && !painted) {
        const int x = s_ox + s_pointer_front.x * s_cw;
        const int cols = s_cols - s_pointer_front.x;
        const int w = (cols < 2 ? cols : 2) * s_cw;
        for (int py = y; py < y + gap; py++) {
            const int inset = ls_tui_row_inset(py, s_screen_h, s_corner_r);
            const int left = x < inset ? inset : x;
            const int right = x + w > s_screen_w - inset ? s_screen_w - inset : x + w;
            fill_logical(fb, native_w, left, py, right - left, 1, (uint16_t)(s_bar_sig >> 16));
        }
    }
    if (now) {
        for (int col = s_pointer_next.x; col < s_cols && col < s_pointer_next.x + 2; col++)
            if (!reserved_cell(col, row)) {
                blit_pointer(fb, native_w, col, row, s_ch, s_ch + gap);
                dirty_logical(s_ox + col * s_cw, y, s_cw, gap);
            }
    }
}

LS_COLD bool ls_tui_begin(int screen_w, int screen_h)
{
    ls_panel_fb_t fb;
    if (!ls_panel_fb(&fb)) {
        ESP_LOGE(TAG, "no panel framebuffer");
        return false;
    }
    /* Logical size is the caller's business: it knows the rotation, and the
       point of this file is that it no longer asks LVGL anything. */
    s_screen_w = screen_w > 0 ? screen_w : fb.width;
    s_screen_h = screen_h > 0 ? screen_h : fb.height;
    /* "Landscape" here means turned a quarter from the glass: the logical
       size is the native size swapped. Judging it by w > h alone took a
       landscape-native panel (800x480) at rotation 0 for a turned one, and
       the turned blit then wrote rows far past its framebuffer. */
    s_landscape = s_screen_w != s_screen_h && s_screen_w == fb.height && s_screen_h == fb.width;
    tell_orientation();
    /* The chosen font becomes THE font here and nowhere else.

       This is the one moment the grid dimensions are settled, so it is the
       one moment the choice can take effect. Setting the index at any other
       time changes what the next session will build and nothing about this
       one, which is why changing it asks for a restart. */
    ls_tui_set_font(ls_tui_font_at(ls_tui_font_index()));
    s_cw = s_font->cell_w;
    s_ch = s_font->cell_h;

    ls_tui_corner_inset(s_screen_w, s_screen_h, s_cw, s_ch,
                        s_corner_r, &s_ox, &s_oy);
    if (!s_corner_r) ls_tui_edge_inset(s_screen_w, s_screen_h, s_cw, s_ch,
                                       s_edge_x, s_edge_y, &s_ox, &s_oy);
    memset(s_edge_was, 0xFF, sizeof(s_edge_was));
    s_grid_r = s_corner_r;
    s_cols = (s_screen_w - 2 * s_ox) / s_cw;
    s_rows = (s_screen_h - 2 * s_oy) / s_ch;
    if (s_cols < 8 || s_rows < 4) return false;

    ls_tui_end();
    size_t cells = (size_t)s_cols * s_rows;
    s_back  = ls_mem_plain(heap_caps_calloc(cells, sizeof(tui_cell), MALLOC_CAP_SPIRAM));
    s_front = ls_mem_plain(heap_caps_calloc(cells, sizeof(tui_cell), MALLOC_CAP_SPIRAM));
    s_glass_back  = ls_mem_plain(heap_caps_calloc((cells + 7) / 8, 1, MALLOC_CAP_SPIRAM));
    s_glass_front = ls_mem_plain(heap_caps_calloc((cells + 7) / 8, 1, MALLOC_CAP_SPIRAM));
    s_glass_rec   = ls_mem_plain(heap_caps_calloc(cells, sizeof(tui_cell), MALLOC_CAP_SPIRAM));
    s_base_rec = ls_mem_plain(heap_caps_calloc(cells,sizeof(tui_cell),MALLOC_CAP_SPIRAM));
    s_base_front = ls_mem_plain(heap_caps_calloc((cells+7)/8,2,MALLOC_CAP_SPIRAM));
    s_base_changed = s_base_front ? s_base_front + (cells+7)/8 : NULL;
    if (!s_back || !s_front || !s_glass_back || !s_glass_front || !s_glass_rec || !s_base_rec || !s_base_front) {
        ls_tui_end();
        return false;
    }

    /* Wipe the whole panel, not just the grid. The TUI paints cells and
       nothing else, so whatever LVGL left behind - the status bar, and the
       margin outside the inset - stayed on the glass underneath. One memset of
       the framebuffer is cheaper than teaching every path to own its border. */
    /* With the ground of the palette about to be drawn, which is no
       longer always zero. The look is settled first, so the fill, the ramp
       and the first present agree; a present that changes it afterwards
       repaints the margin itself, in paint_margin. */
    look_apply();
    {
        const uint16_t g = PALETTE[0];
        const size_t n = (size_t)fb.width * fb.height;
        if (!fb.pixels) { /* virtual panel: cells only until an on-demand paint */ }
        else if (g == 0) memset(fb.pixels, 0, n * sizeof(uint16_t));
        else        fill_run(fb.pixels, (int)n, g, ((uint32_t)g << 16) | g);
    }
    ls_panel_fb_present();

    /* Optional in renderer-only builds. Retain waterfall storage across visits. */
    extern void ls_wf_prepare(int, int) __attribute__((weak));
    if (ls_wf_prepare) ls_wf_prepare(screen_w, screen_h);
    tui_surface_setup(&s_surface, s_back, s_front, s_cols, s_rows);
    s_rows_all = true;
    ESP_LOGI(TAG, "grid %dx%d cells, %s at %dx%d px, inset %d,%d, %s",
             s_cols, s_rows, s_font->name, s_cw, s_ch, s_ox, s_oy,
             s_landscape ? "landscape" : "portrait");
    return true;
}

LS_COLD void ls_tui_end(void)
{
    free(s_pull_stage);
    s_pull_stage = NULL;
    free(s_pull_under.pixels);
    memset(&s_pull_under,0,sizeof(s_pull_under));
    tray_ground_release();
    s_edge_image = s_fit_image = false;
    s_pointer_next = s_pointer_front = (tui_rect){0};
    /* The marks first: begin calls this after the grid size has already
       changed, and clearing them at the new size would overrun the old. */
    free(s_glass_back);  s_glass_back = NULL;
    free(s_glass_front); s_glass_front = NULL;
    free(s_glass_rec);   s_glass_rec = NULL;
    free(s_base_rec); s_base_rec=NULL;
    free(s_base_front); s_base_front=s_base_changed=NULL;
    s_plot_rect=s_plot_shown_rect=(tui_rect){0};
    s_base_rect=tui_rect_make(0,0,0,0);s_cell_palette=NULL;
    ls_tui_image(tui_rect_make(0, 0, 0, 0), NULL, 0, 0, 0);
    free(s_back);  s_back = NULL;
    free(s_front); s_front = NULL;
    memset(&s_surface, 0, sizeof(s_surface));
}

#if LS_HAS_SLIDES
/* The cells of `r` that differ between back and front, into any picture of
   the panel's size. Answers the pixel rows touched. */
bool ls_tui_paint_cells(uint16_t *px, int w, int h, const tui_cell *back, tui_cell *front, tui_rect r, int *y0, int *y1)
{
    if (!px || !back || !front || !s_back) return false;
    r = tui_rect_intersect(r, tui_rect_make(0, 0, s_cols, s_rows));
    int lo = r.y + r.h, hi = -1, cl = r.x + r.w, ch = -1;
    for (int row = r.y; row < r.y + r.h; row++)
        for (int col = r.x; col < r.x + r.w; col++) {
            const size_t i = (size_t)row * s_cols + col;
            if (back[i].ch == front[i].ch && back[i].attr == front[i].attr && back[i].face == front[i].face &&
                !face_neighbor_changed(&front[i],&back[i],col)) continue;
            invalidate_spill(&front[i], &back[i], col, row);
            blit_cell(px, w, h, col, row, &back[i], false, 0);
            front[i] = back[i];
            if (row < lo) lo = row;
            if (row > hi) hi = row;
            if (col < cl) cl = col;
            if (col > ch) ch = col;
        }
    if (hi < 0) return false;
    if (s_landscape) {                   /* the panel's rows are this grid's columns */
        const int a = s_ox + cl * s_cw, b = s_ox + (ch + 1) * s_cw;
        if (y0) *y0 = s_cw_rotation ? s_screen_w - b : a;
        if (y1) *y1 = s_cw_rotation ? s_screen_w - a : b;
        return true;
    }
    if (y0) *y0 = s_oy + lo * s_ch + bar_row_offset(lo);
    if (y1) *y1 = s_oy + (hi + 1) * s_ch;
    return true;
}
/* Words straight onto a picture, on whatever is there: n cells' letters from
   the reader's pixel (x,y) of `s`, their ground left alone. */
void ls_tui_letters(const ls_sheet_t *s, int x, int y, const tui_cell *cells, int n, uint16_t ink)
{
    for (int k = 0; k < n; k++, x += s_cw) {
        const int slot = tui_cyr_slot(cells[k].ch);
        const ls_font_t *face = slot >= 0 ? ls_font_cyr_page(s_font) : s_font;
        const ls_font_glyph_t *d = face ? ls_font_glyph(face, (uint8_t)(slot >= 0 ? slot : cells[k].ch)) : NULL;
        if (!d) continue;
        const uint8_t *bmp = &face->bitmap[d->bitmap_index];
        const int gx = x + d->ofs_x, gy = y + (s_ch - face->base_line) - d->box_h - d->ofs_y;
        if (gx < 0 || gy < 0 || gx + d->box_w > s->w || gy + d->box_h > s->h) continue;
        for (int j = 0, bit = 0; j < d->box_h; j++) {
            uint16_t *p = s->px + s->o + gx * s->sx + (gy + j) * s->sy;
            for (int i = 0; i < d->box_w; i++, bit++, p += s->sx) {
                int a = bit & 1 ? bmp[bit >> 1] & 15 : bmp[bit >> 1] >> 4;
                if (s_draw_crisp) a = a >= 8 ? 15 : 0;
                if (!a) continue;
                const uint32_t u = (*p | (uint32_t)*p << 16) & 0x07E0F81Fu, v = (ink | (uint32_t)ink << 16) & 0x07E0F81Fu;
                const uint32_t m = (u + (((v - u) * (uint32_t)(a + (a >> 3)) * 2) >> 5)) & 0x07E0F81Fu;
                *p = (uint16_t)(m | m >> 16);
            }
        }
    }
}
void ls_tui_front_set(const tui_cell *cells)
{
    if (!s_front || !cells) return;
    memcpy(s_front, cells, (size_t)s_cols * s_rows * sizeof(tui_cell));
    s_rows_all = true;
}
/* The same for the cells of `r` only. */
void ls_tui_front_set_rect(const tui_cell *cells, tui_rect r)
{
    if (!s_front || !cells) return;
    r = tui_rect_intersect(r, tui_rect_make(0, 0, s_cols, s_rows));
    for (int y = r.y; y < r.y + r.h; y++)
        memcpy(&s_front[(size_t)y * s_cols + r.x], &cells[(size_t)y * s_cols + r.x], (size_t)r.w * sizeof(tui_cell));
    s_rows_all = true;
}
/* 0 upright, 1 and 2 the two ways on its side, and the size as it is read. */
int ls_tui_turned(int *w, int *h)
{
    if (w) *w = s_screen_w;
    if (h) *h = s_screen_h;
    return !s_landscape ? 0 : s_cw_rotation ? 1 : 2;
}
void ls_tui_inset(int *ox, int *oy)
{
    if (ox) *ox = s_ox;
    if (oy) *oy = s_oy;
}
#endif

/* A TUI_* colour as the panel stores it, in the look now on the glass. */
uint16_t ls_tui_ink565(int colour) { return wb565(PALETTE[colour & 0x0F]); }

tui_surface *ls_tui_surface(void) { return s_back ? &s_surface : NULL; }

void ls_tui_remote_geometry(void)
{
    LS_PRINTF(t_ls_tui_hubscreen_width_d_height, "HUBSCREEN width=%d height=%d x=%d y=%d cols=%d rows=%d cw=%d ch=%d\n",
           s_screen_w, s_screen_h, s_ox, s_oy, s_cols, s_rows, s_cw, s_ch);
}

void ls_tui_geometry(int *cols, int *rows, int *cw, int *ch)
{
    if (cols) *cols = s_cols;
    if (rows) *rows = s_rows;
    if (cw)   *cw = s_cw;
    if (ch)   *ch = s_ch;
}

/* No glass (a Nano whose screen is a terminal): the cells are the screen,
   and turning them into pixels nobody sees cost a game 5 ms a frame. */
static bool s_pixels_off;
void ls_tui_set_pixels_off(bool off)
{
    if (s_pixels_off && !off) {
        s_pixels_off = false;
        ls_tui_invalidate();
        s_look_dirty = true;            /* the margin too: nothing was painted */
        return;
    }
    s_pixels_off = off;
}
bool ls_tui_pixels_off(void) { return s_pixels_off; }

/* Which rows of the front buffer changed since a watcher last asked: the
   remote feed copies and encodes those rows instead of the whole grid (on a
   360x105 desktop a moving pointer changes two or three rows of 105).
   s_rows_all: anything may have (a new grid, an invalidate, a reserved
   rectangle handed back). Written and read by the UI task only. */
#define FRONT_ROWS_MAX 512
static uint8_t s_rows_changed[FRONT_ROWS_MAX / 8];
static bool s_rows_all = true;
static inline void front_row_changed(int row)
{
    if ((unsigned)row < FRONT_ROWS_MAX) s_rows_changed[row >> 3] |= (uint8_t)(1u << (row & 7));
    else s_rows_all = true;
}
bool ls_tui_front_rows_take(uint8_t *rows, size_t bytes)
{
    const bool known = !s_rows_all && rows && bytes * 8 >= (size_t)s_rows && s_rows <= FRONT_ROWS_MAX;
    if (known) {
        memset(rows, 0, bytes);
        memcpy(rows, s_rows_changed, (size_t)(s_rows + 7) / 8);
    }
    memset(s_rows_changed, 0, sizeof(s_rows_changed));
    s_rows_all = false;
    return known;
}

/* 'tui cost': how often the whole grid was thrown away, and by whom last. */
static uint32_t s_inval_n;
static void *s_inval_by;             /* 'tui cost' prints it, nobody goes there: it may be in an app that left */
LS_PLAIN_STATIC(s_inval_by);
void ls_tui_invalidate_stats(uint32_t *n, void **by) { *n = s_inval_n; *by = s_inval_by; s_inval_n = 0; }

void ls_tui_invalidate(void)
{
    s_inval_n++;
    s_inval_by = __builtin_return_address(0);
    /* A cell that cannot occur forces every comparison to differ. */
    if (s_front) memset(s_front, 0xFF, (size_t)s_cols * s_rows * sizeof(tui_cell));
    s_rows_all = true;
    s_bar_sig = UINT32_MAX;
}

/* Takes effect on the next begin(), like the font, and for the same
   reason: the inset settles the grid dimensions and the buffers are sized
   off those. Exposed so the number can be swept against the actual glass
   instead of inherited - a regrid re-runs begin() without a reflash. */
void ls_tui_set_corner_radius(int px)
{
    s_corner_r = px < 0 ? 0 : px;
}

void ls_tui_set_edge(int x, int y)
{
    s_edge_x = x < 0 ? 0 : x;
    s_edge_y = y < 0 ? 0 : y;
}

int ls_tui_corner_radius(void) { return s_corner_r; }

/* See ls_tui.h. The arithmetic is ls_tui_inset.c's; this file only
   supplies the pixels, which nothing above it is allowed to hold. */
int ls_tui_corner_pad(int row)
{
    if (!s_back) return 0;
    return ls_tui_grid_corner_cells(s_screen_w, s_screen_h, s_cw, s_ch,
                                    s_grid_r, s_ox, s_oy, s_cols, s_rows, row);
}

void ls_tui_set_cutout(int cx, int cy, int radius)
{
    s_cutout_cx = cx;
    s_cutout_cy = cy;
    s_cutout_r = radius > 0 ? radius : 0;
}

bool ls_tui_cutout(tui_rect *cells)
{
    int x = 0, y = 0, w = 0, h = 0, lx, ly;
    bool hit = false;
    if (s_back && s_cutout_r > 0) {
        ls_tui_native_to_logical(s_cutout_cx, s_cutout_cy,
                                 s_landscape ? (s_cw_rotation ? 1 : -1) : 0,
                                 s_screen_w, s_screen_h, &lx, &ly);
        hit = ls_tui_cutout_cells(lx, ly, s_cutout_r, s_ox, s_oy, s_cw, s_ch,
                                  s_cols, s_rows, bar_row_offset(0),
                                  bar_row_offset(s_rows - 1),
                                  &x, &y, &w, &h);
    }
    if (cells) *cells = tui_rect_make(x, y, w, h);
    return hit;
}

void ls_tui_set_rotation_cw(bool clockwise)
{
    s_cw_rotation = clockwise;
}

int ls_tui_native_turn(void)
{
    return s_landscape ? (s_cw_rotation ? 1 : -1) : 0;
}

static void (*s_orientation_fn)(int ux, int uy);
void ls_tui_set_orientation_listener(void (*fn)(int ux, int uy))
{
    s_orientation_fn = fn;
}
/* landscape_index: clockwise puts logical up at the panel's native left
   edge, counter-clockwise at its right edge. */
static void tell_orientation(void)
{
    if (!s_orientation_fn) return;
    if (!s_landscape) s_orientation_fn(0, 1);
    else s_orientation_fn(s_cw_rotation ? -1 : 1, 0);
}

/* Takes effect on the next begin(): the grid dimensions come from the
   cell size, so the buffers have to be reallocated to change it. */
/* Which font is current. The list of them, and which one is wanted,
   is in ls_font_list.c: this file owns the framebuffer and cannot come to
   the host bench, and the SETTINGS screen that offers the choice can. */
void ls_tui_set_font(const ls_font_t *font) { if (font) s_font = font; }
void ls_tui_set_crisp_text(bool on) {if(s_crisp_text!=on){s_crisp_text=on;s_look_dirty=true;}}
bool ls_tui_crisp_text(void) {return s_crisp_text;}

/* The ramp cache is keyed on the attribute byte, which does not change
   when the colours behind it do, so a theme swap has to drop it explicitly or
   the first cells drawn afterwards keep the old colours. */
/* Now recorded here and carried out by look_apply, on the task that
   presents, which drops the ramp and repaints the grid and the margin in one
   place. See s_draw. */
void ls_tui_set_theme(const ls_tui_theme_t *theme)
{
    if (!theme) return;
    if (theme == &ls_theme_daylight) {      /* a toggle, never the choice */
        ls_tui_set_daylight(true);
        return;
    }
    s_theme = theme;
    s_look_dirty = true;
}
const ls_tui_theme_t *ls_tui_get_theme(void) { return s_theme; }

void ls_tui_set_daylight(bool on)
{
    s_daylight = on;
    s_look_dirty = true;
}

bool ls_tui_daylight(void) { return s_daylight; }

const ls_tui_theme_t *ls_tui_active_theme(void)
{
    return ls_tui_theme_effective(s_theme, s_daylight);
}
const ls_font_t *ls_tui_font(void) { return s_font; }

/* The rectangle a screen has borrowed. See ls_tui.h. */
static tui_rect s_reserved;

static inline bool reserved_cell(int col, int row)
{
    return s_reserved.w > 0 && s_reserved.h > 0 &&
           col >= s_reserved.x && col < s_reserved.x + s_reserved.w &&
           row >= s_reserved.y && row < s_reserved.y + s_reserved.h;
}

tui_rect ls_tui_reserved(void) { return s_reserved; }

void ls_tui_reserve(tui_rect cells)
{
    cells = org_rect(cells);
    if (cells.w < 0) cells.w = 0;
    if (cells.h < 0) cells.h = 0;

    /* Handing a rectangle back has to repaint it. The front buffer still
       holds whatever the grid last had there, and the panel holds a map, so
       without this the two disagree and the diff renderer - which only pushes
       changed cells - would leave the map on screen under the next screen's
       chrome until something happened to change each cell. */
    if (s_front && s_reserved.w > 0 && s_reserved.h > 0) {
        for (int row = s_reserved.y; row < s_reserved.y + s_reserved.h; row++) {
            if (row < 0 || row >= s_rows) continue;
            for (int col = s_reserved.x; col < s_reserved.x + s_reserved.w; col++) {
                if (col < 0 || col >= s_cols) continue;
                /* An attribute no theme produces, so the cell differs from
                   whatever the back buffer holds and is redrawn once. */
                s_front[(size_t)row * s_cols + col].ch = 0;
                s_front[(size_t)row * s_cols + col].attr = 0xFF;
                s_rows_all = true;
            }
        }
    }
    s_reserved = cells;
}

void ls_tui_blit_rgb565(tui_rect cells, const uint16_t *src,
                        int src_w, int src_h)
{
    if (!src || src_w <= 0 || src_h <= 0) return;
    if (cells.w <= 0 || cells.h <= 0) return;
    cells = org_rect(cells);

    if (cells.x != s_reserved.x || cells.y != s_reserved.y ||
        cells.w != s_reserved.w || cells.h != s_reserved.h) return;

    ls_panel_fb_t fb;
    if (!out_fb(&fb) || !fb.pixels) return;

    const int x0 = s_ox + cells.x * s_cw;
    const int y0 = s_oy + cells.y * s_ch;
    int w = cells.w * s_cw;
    int h = cells.h * s_ch;
    if (w > src_w) w = src_w;
    if (h > src_h) h = src_h;
    if (x0 + w > s_screen_w) w = s_screen_w - x0;
    if (y0 + h > s_screen_h) h = s_screen_h - y0;
    if (w <= 0 || h <= 0) return;

    /* The same reasoning as the cell blitter: walk whichever axis is
       contiguous in the panel. Portrait stores a logical row next to itself;
       landscape stores a logical column next to itself, because the grid is
       transposed onto a portrait panel. */
    if (s_landscape) {
        for (int x = 0; x < w; x++) {
            const int px = x0 + x;
            uint16_t *run = fb.pixels +
                            landscape_index(px,y0,fb.width);
            const uint16_t *col = src + x;
            for (int y = 0; y < h; y++) run[s_cw_rotation ? y : -y] = col[(size_t)y * src_w];
        }
    } else {
        for (int y = 0; y < h; y++) {
            uint16_t *run = fb.pixels + (uint32_t)(y0 + y) * fb.width + x0;
            memcpy(run, src + (size_t)y * src_w, (size_t)w * sizeof(uint16_t));
        }
    }
    if (s_landscape && s_cw_rotation) out_rows(s_screen_w - (x0 + w), s_screen_w - x0);
    else if (s_landscape) out_rows(x0, x0 + w);
    else             out_rows(y0, y0 + h);
}

/* The worst frame since the last look, and where its time went: a full
   repaint lasts one frame, so the last frame alone never shows it. */
static struct { uint32_t us, sync_us, ramps; int cells; } s_peak;


void ls_tui_peak_cost(uint32_t *us, int *cells, uint32_t *sync_us, uint32_t *ramps)
{
    if (us)      *us = s_peak.us;
    if (cells)   *cells = s_peak.cells;
    if (sync_us) *sync_us = s_peak.sync_us;
    if (ramps)   *ramps = s_peak.ramps;
    memset(&s_peak, 0, sizeof(s_peak));
}

/* A RING PICTURE THAT MOVED IS MOVED ON THE GLASS, NOT DRAWN AGAIN.

   A scrolling waterfall changes every pixel of its picture every frame, and
   drawing all of its cells from the source cost 27 ms a present on the P4.
   Moving the pixels already in the framebuffer is one copy per line of the
   picture; then only the new pixel band is copied from the source. That is
   only right when the glass holds exactly the last picture: same source,
   size and cells, every cell of it an image cell now and at the last
   present, 1:1 pixels, and nothing reserved or painted over it. Anything
   else draws every cell, as before. */
static bool image_can_shift(void)
{
    if (!s_image_ring || !s_image || (!s_image_dx && !s_image_dy) || (s_image_dx && s_image_dy)) return false;
    const tui_rect r = s_image_rect;
    const tui_rect pointer = tui_rect_intersect(r, s_pointer_front);
    if (pointer.w > 0 && pointer.h > 0) return false;
    if (!s_image_shown || s_image_shown_src != s_image || s_image_shown_w != s_image_w ||
        s_image_shown_h != s_image_h || memcmp(&s_image_shown_rect, &r, sizeof(r))) return false;
    if (s_image_w != r.w * s_cw || s_image_h != r.h * s_ch) return false;
    if (s_image_dx < 0 || s_image_dy < 0 ||
        s_image_dx >= s_image_w || s_image_dy >= s_image_h) return false;
    if (r.x < 0 || r.y < 1 || r.x + r.w > s_cols || r.y + r.h > s_rows) return false;
    for (int row = r.y; row < r.y + r.h; row++)
        for (int col = r.x; col < r.x + r.w; col++) {
            const size_t i = (size_t)row * s_cols + col;
            if (reserved_cell(col, row) || glass_bit(s_glass_back, i) || glass_bit(s_glass_front, i))
                return false;
            if (!image_byte(s_back[i].ch) ||
                !image_byte(s_front[i].ch))
                return false;
        }
    return true;
}

/* Account at each actual copy site, so traffic tests catch extra copies. */
static inline void image_copy_run(uint16_t *dst, const uint16_t *src, size_t bytes)
{
    memmove(dst, src, bytes);
    s_image_copy_bytes += (uint32_t)bytes;
}

static void image_shift(uint16_t *fb, int native_w)
{
    const int X0 = s_ox + s_image_rect.x * s_cw, Y0 = s_oy + s_image_rect.y * s_ch;
    const int W = s_image_w, H = s_image_h, dx = s_image_dx, dy = s_image_dy;
    if (dx) {
        if (s_landscape) {
            /* A logical column is a native row: whole runs, oldest first. */
            for (int x = X0; x < X0 + W - dx; x++)
                image_copy_run(fb + landscape_run(x, Y0, H, native_w),
                       fb + landscape_run(x + dx, Y0, H, native_w), (size_t)H * sizeof(uint16_t));
        } else {
            for (int y = Y0; y < Y0 + H; y++)
                image_copy_run(fb + (size_t)y * native_w + X0, fb + (size_t)y * native_w + X0 + dx,
                        (size_t)(W - dx) * sizeof(uint16_t));
        }
    } else if (s_landscape) {
        /* Down the picture is along a native row: a move inside each run. */
        for (int x = X0; x < X0 + W; x++) {
            uint16_t *run = fb + landscape_run(x, Y0, H, native_w);
            if (s_cw_rotation) image_copy_run(run + dy, run, (size_t)(H - dy) * sizeof(uint16_t));
            else               image_copy_run(run, run + dy, (size_t)(H - dy) * sizeof(uint16_t));
        }
    } else {
        for (int y = Y0 + H - 1; y >= Y0 + dy; y--)
            image_copy_run(fb + (size_t)y * native_w + X0, fb + (size_t)(y - dy) * native_w + X0,
                   (size_t)W * sizeof(uint16_t));
    }
    /* The retained band moved once above. Copy only the new pixels, not
       whole cells (a two-row update formerly recopied a 17-row cell). */
    const int nx = dx ? W - dx : 0, ny = 0;
    const int nw = dx ? dx : W, nh = dx ? H : dy;
    if (s_landscape) {
        for (int x = nx; x < nx + nw; x++) {
            uint16_t *dst = fb + landscape_index(X0 + x, Y0 + ny, native_w);
            const int sx = (x + s_image_x0) % W;
            for (int y = ny; y < ny + nh; y++)
                dst[s_cw_rotation ? y - ny : ny - y] =
                    s_image[(size_t)((y + s_image_y0) % H) * W + sx];
            s_image_copy_bytes += (uint32_t)nh * sizeof(uint16_t);
        }
    } else {
        for (int y = ny; y < ny + nh; y++) {
            uint16_t *dst = fb + (size_t)(Y0 + y) * native_w + X0 + nx;
            const uint16_t *src = s_image + (size_t)((y + s_image_y0) % H) * W;
            const int sx = (nx + s_image_x0) % W;
            const int first = nw < W - sx ? nw : W - sx;
            image_copy_run(dst, src + sx, (size_t)first * sizeof(uint16_t));
            if (first < nw) image_copy_run(dst + first, src, (size_t)(nw - first) * sizeof(uint16_t));
        }
    }
    dirty_logical(X0, Y0, W, H);
}

/* A new or resized waterfall has no retained pixels to shift. Copy complete
   scanlines in portrait. For rotated panels transpose short strips so both
   source and destination stay local while crossing the ring seam. */
static bool ring_raster(ls_panel_fb_t fb)
{
    const tui_rect r = s_image_rect;
    const int w = s_image_w, h = s_image_h;
    const int x = s_ox + r.x * s_cw, y = s_oy + r.y * s_ch;
    if (!s_image || w <= 0 || h <= 0 || w != r.w * s_cw || h != r.h * s_ch ||
        r.x < 0 || r.y < 1 || r.x + r.w > s_cols || r.y + r.h > s_rows ||
        x < 0 || y < 0 || x + w > s_screen_w || y + h > s_screen_h) return false;
    for (int j = r.y; j < r.y + r.h; j++)
        for (int i = r.x; i < r.x + r.w; i++) {
            const size_t k = (size_t)j * s_cols + i;
            if (reserved_cell(i, j) || (!image_byte(s_back[k].ch) && !glass_live(i, j, k)))
                return false;
        }
    for (int row = 0; row < h;) {
        int sy = row + s_image_y0;
        if (sy >= h) sy -= h;
        const uint16_t *src = s_image + (size_t)sy * w;
        if (!s_landscape) {
            uint16_t *dst = fb.pixels + (size_t)(y + row) * fb.width + x;
            const int span = w - s_image_x0;
            memcpy(dst, src + s_image_x0, span * sizeof(*dst));
            if (span < w) memcpy(dst + span, src, (w - span) * sizeof(*dst));
            row++;
            continue;
        }
        int n = h - sy;
        if (n > h - row) n = h - row;
        if (n > 16) n = 16;
        for (int i = 0, sx = s_image_x0; i < w; i++) {
            uint16_t *dst = fb.pixels + landscape_index(x + i, y + row, fb.width);
            for (int j = 0; j < n; j++) dst[s_cw_rotation ? j : -j] = src[j * w + sx];
            if (++sx == w) sx = 0;
        }
        row += n;
    }
    return true;
}

/* No bit set in [start, start + n). */
static bool bits_clear(const uint8_t *bits, size_t start, size_t n)
{
    if (!bits) return true;
    size_t i = start, end = start + n;
    for (; i < end && (i & 7); i++) if (glass_bit(bits, i)) return false;
    for (; i + 8 <= end; i += 8) if (bits[i >> 3]) return false;
    for (; i < end; i++) if (glass_bit(bits, i)) return false;
    return true;
}

/* A learned trail can put transparent dots on every picture row.
 * With identical glyphs and an unchanged image, only glass ownership
 * can still change. Compare the effective mask, including cells covered
 * later by labels or window chrome. A mismatch uses normal presentation. */
static bool glass_row_same(int row,size_t start)
{
    if(!s_image || row<s_image_rect.y || row>=s_image_rect.y+s_image_rect.h ||
       !s_glass_back || !s_glass_rec)
        return bits_clear(s_glass_front,start,s_cols);
    size_t end=start+s_cols;
    for(size_t i=start;i<end;) {
        if(!(i&7) && i+8<=end && !s_glass_back[i>>3] &&
           (!s_glass_front || !s_glass_front[i>>3])) { i+=8; continue; }
        if(glass_live(i-start,row,i)!=glass_bit(s_glass_front,i)) return false;
        i++;
    }
    return true;
}

static volatile uint32_t s_present_count;

uint32_t ls_tui_present_count(void) { return s_present_count; }
/* The last present drew no cell and sent no row: the glass already held the frame. */
static bool s_last_clean;
bool ls_tui_present_clean(void) { return s_last_clean; }

/* 'tui idle why': the last presents that changed the glass, and where. A row
   number and a short excerpt of the first changed row is enough to name a
   clock, a spinner or a counter that keeps an idle screen awake. */
#define CHG_N 8
static struct { uint32_t at; uint16_t cells, nrows; uint8_t rows[3], col0; bool margin, flush; char txt[21]; } s_chg[CHG_N];
static uint32_t s_chg_n;
static uint16_t s_cur_cells, s_cur_nrows;
static uint8_t s_cur_rows[3], s_cur_col0;
static int s_cur_last_row;

static inline void chg_cell(int row, int col)
{
    if (row != s_cur_last_row) {
        s_cur_last_row = row;
        if (s_cur_nrows < 3) { s_cur_rows[s_cur_nrows] = (uint8_t)row; if (!s_cur_nrows) s_cur_col0 = (uint8_t)col; }
        s_cur_nrows++;
    }
    s_cur_cells++;
}

static void chg_end(bool margin, bool flush)
{
    typeof(s_chg[0]) *e = &s_chg[s_chg_n++ % CHG_N];
    memset(e, 0, sizeof(*e));
    e->at = s_present_count;
    e->cells = s_cur_cells;
    e->nrows = s_cur_nrows;
    memcpy(e->rows, s_cur_rows, sizeof(e->rows));
    e->col0 = s_cur_col0;
    e->margin = margin;
    e->flush = flush;
    if (s_cur_nrows && s_cur_rows[0] < s_rows) {
        const int c0 = s_cur_col0 > 6 ? s_cur_col0 - 6 : 0;
        for (int i = 0; i < 20 && c0 + i < s_cols; i++) {
            const unsigned ch = s_back[(size_t)s_cur_rows[0] * s_cols + c0 + i].ch;
            e->txt[i] = ch >= 32 && ch < 127 ? (char)ch : '.';
        }
    }
}

void ls_tui_changes_print(void)
{
    const int n = s_chg_n < CHG_N ? s_chg_n : CHG_N;
    printf("tui idle why: last %d presents that changed the glass (oldest first); grid %dx%d\n", n, s_cols, s_rows);
    uint32_t prev = 0;
    for (int k = 0; k < n; k++) {
        const int i = s_chg_n < CHG_N ? k : (s_chg_n + k) % CHG_N;
        printf("  present %lu (+%lu): %u cells in %u rows (r%u r%u r%u) from col %u%s%s |%s|\n",
               (unsigned long)s_chg[i].at, (unsigned long)(prev ? s_chg[i].at - prev : 0),
               (unsigned)s_chg[i].cells, (unsigned)s_chg[i].nrows,
               (unsigned)s_chg[i].rows[0], (unsigned)s_chg[i].rows[1], (unsigned)s_chg[i].rows[2],
               (unsigned)s_chg[i].col0, s_chg[i].margin ? " look-change" : "",
               s_chg[i].flush && !s_chg[i].cells ? " picture-only" : "", s_chg[i].txt);
        prev = s_chg[i].at;
    }
}

/* Text uses an inset rectangle. A single immersive picture owns the
   physical glass instead. Keep mixed layouts, overlays and panning maps
   in their original cell coordinate system. */
static bool edge_image_eligible(void)
{
    if (!s_full_grid || !s_image || s_image_pan || s_image_fit || s_reserved.w || s_pointer_next.w ||
        s_image_rect.x || s_image_rect.y || s_image_rect.w != s_cols || s_image_rect.h != s_rows)
        return false;
    for (int i = 0; i < s_cols * s_rows; i++)
        if (!image_byte(s_back[i].ch))
            return false;
    return true;
}

/* Tiles fit in the CPU cache even when reading a rotated source. Resolve
   each nearest-neighbour sample once, then use contiguous writes for all
   destination rows that share it. The rounded edge is clipped per row. */
static void paint_edge_image(uint16_t *fb, int stride)
{
    const int nw = s_landscape ? s_screen_h : s_screen_w;
    const int nh = s_landscape ? s_screen_w : s_screen_h;
    const int src_w = s_image_w, src_h = s_image_h;
    const bool turn = s_landscape, cw = s_cw_rotation;
    const int radius = s_corner_r;
    const int across = turn ? src_h : src_w, down = turn ? src_w : src_h;
    const int x0 = turn ? s_image_y0 : s_image_x0, y0 = turn ? s_image_x0 : s_image_y0;
    const uint32_t step = turn ? src_w : 1;
    const uint16_t *image = s_image;
    for (int left = 0; left < nw; left += 128) {
        uint32_t offset[128];
        uint16_t line[128] __attribute__((aligned(4)));
        const int width = nw-left < 128 ? nw-left : 128;
        for (int i = 0; i < width; ++i) {
            int u = turn && !cw ? nw-1-left-i : left+i;
            offset[i] = (uint32_t)(((int64_t)u * across / nw + x0) % across) * step;
        }
        int last = -1;
        for (int y = 0; y < nh; ++y) {
            const int v = turn && cw ? nh-1-y : y;
            const int sy = ((int64_t)v * down / nh + y0) % down;
            if (last != sy) {
                const uint16_t *src = image + (turn ? sy : sy * src_w);
                int i = 0;
                for (; i+3 < width; i += 4) {
                    line[i] = src[offset[i]];
                    line[i+1] = src[offset[i+1]];
                    line[i+2] = src[offset[i+2]];
                    line[i+3] = src[offset[i+3]];
                }
                for (; i < width; ++i) line[i] = src[offset[i]];
                last = sy;
            }
            uint16_t *dst = fb + (size_t)y * stride + left;
            if ((y >= radius && y < nh-radius) || (left >= radius && left+width <= nw-radius)) {
                memcpy(dst, line, (size_t)width * 2);
            } else {
                int inset = ls_tui_row_inset(y, nh, radius);
                if (inset > nw/2) inset = nw/2;
                for (int i = 0; i < width; ++i)
                    dst[i] = left+i < inset || left+i >= nw-inset ? 0 : line[i];
            }
        }
    }
    s_image_copy_bytes += (uint32_t)nw * nh * sizeof(uint16_t);
    dirty_logical(0, 0, s_screen_w, s_screen_h);
}

/* A fitted picture (ls_tui_image_fit) owns the glass while nothing but the
   picture, its glass marks and blank cells is on the grid. Anything else
   written there, such as a banner, puts it back in its cells. */
static bool fit_image_eligible(void)
{
    if (!s_full_grid || !s_image || !s_image_fit || s_image_ring || s_image_w <= 0 || s_image_h <= 0 ||
        s_reserved.w || s_pointer_next.w) return false;
    for (int row = 0, i = 0; row < s_rows; row++)
        for (int col = 0; col < s_cols; col++, i++) {
            const int16_t ch = s_back[i].ch;
            if (image_cell(col, row) ? !image_byte(ch) && !glass_live(col, row, i)
                                     : ch && ch != ' ')
                return false;
        }
    return true;
}

/* The largest picture of this shape the glass holds, centred on it. */
static tui_rect fit_rect(void)
{
    int w = s_screen_w, h = (w * s_image_h + s_image_w / 2) / s_image_w;
    if (h > s_screen_h) {
        h = s_screen_h;
        w = (h * s_image_w + s_image_h / 2) / s_image_h;
        if (w > s_screen_w) w = s_screen_w;
    }
    return tui_rect_make((s_screen_w - w) / 2, (s_screen_h - h) / 2, w, h);
}

enum { TV_TURNED_W = 576, TV_TURNED_H = 324 };

/* Draws `src` over the fitted rectangle, one native scanline at a time.
   `turned` is the same picture already in the panel's scan order, or NULL;
   without it a landscape line is gathered down a source column. Answers the
   native rows it covers. */
static void paint_fit_image(uint16_t *fb, int stride, const uint16_t *src, const uint16_t *turned,
                            bool bars, int *first, int *last)
{
    EXT_RAM_BSS_ATTR static uint32_t map[2048];
    const tui_rect r = fit_rect();
    const bool turn = s_landscape, cw = s_cw_rotation;
    const int nw = turn ? s_screen_h : s_screen_w, nh = turn ? s_screen_w : s_screen_h;
    const int rows = turn ? r.w : r.h, n = turn ? r.h : r.w;
    const int y0 = turn ? (cw ? s_screen_w - r.x - r.w : r.x) : r.y;
    const int x0 = turn ? (cw ? r.y : s_screen_h - r.y - r.h) : r.x;
    /* the turned copy is TV_TURNED_W x TV_TURNED_H whatever size the picture is */
    const int lines = turned ? TV_TURNED_W : turn ? s_image_w : s_image_h;
    const int dots = turned ? TV_TURNED_H : turn ? s_image_h : s_image_w;
    *first = y0;
    *last = y0 + rows;
    if (n > (int)(sizeof(map) / sizeof(map[0]))) return;
    /* where each pixel of a scanline sits in its source line */
    const uint32_t step = turn && !turned ? (uint32_t)s_image_w : 1;
    for (int j = 0; j < n; j++) {
        const int at = (turn && !cw ? n - 1 - j : j) * dots / n;
        map[j] = (uint32_t)(turned && !cw ? dots - 1 - at : at) * step;
    }
    if (bars)
        for (int y = 0; y < nh; y++) {
            uint16_t *line = fb + (size_t)y * stride;
            if (y < y0 || y >= y0 + rows) memset(line, 0, (size_t)nw * 2);
            else {
                memset(line, 0, (size_t)x0 * 2);
                memset(line + x0 + n, 0, (size_t)(nw - x0 - n) * 2);
            }
        }
    int was = -1;
    for (int i = 0; i < rows; i++) {
        uint16_t *dst = fb + (size_t)(y0 + i) * stride + x0;
        const int at = (turn && cw ? rows - 1 - i : i) * lines / rows;
        if (at == was) {                       /* a repeat of the line just drawn */
            memcpy(dst, dst - stride, (size_t)n * 2);
            continue;
        }
        was = at;
        const uint16_t *line = turned ? turned + (size_t)(cw ? lines - 1 - at : at) * dots
                                      : src + (size_t)at * (turn ? 1 : s_image_w);
        int j = 0;
        if (((uintptr_t)dst & 2) && n) { dst[0] = line[map[0]]; j = 1; }
        for (; j + 1 < n; j += 2) *(uint32_t *)(void *)(dst + j) = line[map[j]] | (uint32_t)line[map[j + 1]] << 16;
        if (j < n) dst[j] = line[map[j]];
    }
    s_image_copy_bytes += (uint32_t)rows * n * 2;
}

/* The glass marks over a fitted picture: the pixels under them are drawn. */
static void fit_glass(ls_panel_fb_t fb)
{
    const tui_rect r = s_image_rect;
    for (int y = r.y; y < r.y + r.h; y++)
        for (int x = r.x; x < r.x + r.w; x++) {
            const size_t k = (size_t)y * s_cols + x;
            if (glass_live(x, y, k))
                blit_glass(fb.pixels, fb.width, s_ox + x * s_cw, s_oy + y * s_ch + bar_row_offset(y), &s_back[k]);
        }
}

#if LS_TUI_TV_VIDEO
/* LAKE TV in landscape: copy whole native scanline spans of the turned
   picture. The regular overlay and dirty-cell accounting stay, glass and
   the pointer included. */
extern const uint16_t *tv_turned_picture(const uint16_t *src, int turn);
extern void tv_bulk_hit(int w, int h);
static void tv_raster(ls_panel_fb_t fb, const uint16_t *src, bool edge)
{
    s_image_prefilled = false;
    if (!s_tv_video || !s_landscape || !s_image || s_image_ring ||
        edge || s_pixels_off || s_image_x0 || s_image_y0) return;
    const tui_rect r = s_image_rect;
    const int w = r.w * s_cw, h = r.h * s_ch;
    const int x = s_ox + r.x * s_cw, y = s_oy + r.y * s_ch + bar_row_offset(r.y);
    if (!(w > 0 && h > 0 && h <= 324 && h >= 300 && x >= 0 && y >= 0 && x + w <= s_screen_w &&
          y + h <= s_screen_h && r.x >= 0 && r.y > 0 && r.x + r.w <= s_cols && r.y + r.h < s_rows)) return;
    const uint16_t *pic = tv_turned_picture(src, ls_tui_native_turn());
    if (!pic) return;
    for (int j = r.y; j < r.y + r.h; j++)
        for (int i = r.x; i < r.x + r.w; i++) {
            const size_t k = (size_t)j * s_cols + i;
            if (reserved_cell(i, j) || (!glass_live(i, j, k) && s_back[k].ch != (uint8_t)LS_TUI_IMAGE_CELL))
                return;
        }
    for (int i = 0; i < w; i++) {
        const int sx = i * 576 / w;
        uint16_t *dst = fb.pixels + landscape_run(x + i, y, h, fb.width);
        const uint16_t *col = pic + 324 * (s_cw_rotation ? 575 - sx : sx);
        if (h >= 323) memcpy(dst, col + (s_cw_rotation ? 0 : 324 - h), h * 2);
        else for (int j = 0; j < h; j++) {
            const int k = j * 324 / h;
            dst[s_cw_rotation ? j : h - 1 - j] = col[s_cw_rotation ? k : 323 - k];
        }
    }
    tv_bulk_hit(w, h);
    s_image_prefilled = true;
}

/* Between full UI draws, refresh only a complete TV picture, with the same
   image placement and glass renderer as a full redraw. Nothing is deferred
   when keys or touch wake the UI, or outside the picture view. */
bool ls_tui_video_step(const uint16_t *src)
{
    if (!s_tv_video || s_look_dirty || s_image_dirty || s_pointer_next.w ||
        !s_image || s_edge_image || s_pull_stage || !(s_landscape || s_fit_image) || s_pixels_off) return false;
    ls_panel_fb_t fb;
    if (!out_fb(&fb) || !fb.pixels) return false;
    if (s_fit_image) {
        const uint16_t *turned = s_landscape ? tv_turned_picture(src, ls_tui_native_turn()) : NULL;
        if (s_landscape && !turned) return false;
        int first, last;
        paint_fit_image(fb.pixels, fb.width, src, turned, false, &first, &last);
        tv_bulk_hit(s_landscape ? last - first : s_screen_w, s_landscape ? s_screen_h : last - first);
        fit_glass(fb);
        out_rows(first, last);
        return true;
    }
    tv_raster(fb, src, false);
    if (!s_image_prefilled) return false;
    const tui_rect r = s_image_rect;
    fit_glass(fb);
    s_image_prefilled = false;
    const int x0 = s_ox + r.x * s_cw, w = r.w * s_cw;
    const int start = s_cw_rotation ? s_screen_w - x0 - w : x0;
    out_rows(start, start + w);
    return true;
}
#endif

/* A glass with square corners is painted to its last pixel. The grid leaves a
   few at the sides and below: a bar, or a picture, that reaches
   the grid's edge is carried on over them. The status row does its own. */
/* Past the grid the picture folds back on itself: a line that reaches the
   margin goes on there. Repeating the last row instead draws a comb. */
static int fold(int v, int lo, int hi) { return v < lo ? 2 * lo - 1 - v : v >= hi ? 2 * hi - 1 - v : v; }

static int picture_u(int lx) { return ((lx - s_ox - s_image_rect.x * s_cw) * s_image_w / (s_image_rect.w * s_cw) + s_image_x0) % s_image_w; }
static int picture_v(int ly) { return ((ly - s_oy - s_image_rect.y * s_ch) * s_image_h / (s_image_rect.h * s_ch) + s_image_y0) % s_image_h; }

static bool picture_at(int col, int row)
{
    const size_t i = (size_t)row * s_cols + col;
    const int ch = s_back[i].ch;      /* a signed char on the bench, so below 0 there */
    return image_cell(col, row) && (image_byte(ch) || glass_matches(i));
}

/* A piece of margin h lines high, but for the pixels in [k0, k1): a side mark's. */
static void edge_run(uint16_t *fb, int native_w, int x0, int x1, int y, int h, int k0, int k1, uint16_t ink)
{
    if (k1 <= x0 || k0 >= x1) k0 = k1 = x1;
    if (k0 > x0) fill_logical(fb, native_w, x0, y, k0 - x0, h, ink);
    if (x1 > k1) fill_logical(fb, native_w, k1, y, x1 - k1, h, ink);
}

static void paint_edges(uint16_t *fb, int native_w, bool all, int first_row, int end_row)
{
    enum { GROUND = 1u << 16, LEFT = 1u << 17, RIGHT = 1u << 18, MARK = 80 };
    if (s_corner_r || !s_edge_x || s_rows > (int)(sizeof(s_edge_was) / sizeof(s_edge_was[0]))) return;
    const bool picture = s_image && s_image_w > 0 && s_image_h > 0 && !s_tv_video;
    const int gx1 = s_ox + s_cols * s_cw, gy1 = s_oy + s_rows * s_ch, w = s_screen_w, h = s_screen_h;
    /* Where the marks stand (ls_slide_ui.c), as this grid is turned: theirs,
       not the picture's. Out from the edge, and half their length each way
       from its middle. */
    const int in = s_ox < 8 ? 0 : 4, half = s_full_grid ? 0 : MARK / 2;
    const int sa = s_landscape ? 1 : in, sb = s_landscape ? 4 : in + 4;
    const int ba = s_landscape ? h - in - 4 : h - 4, bb = s_landscape ? h - in : h - 1;
    if (!s_full_grid && first_row == 0) first_row = 1;
    for (int row = first_row; row < end_row; row++) {
        const tui_cell *c = &s_back[(size_t)row * s_cols];
        uint32_t key = GROUND;
        if (picture) key |= (picture_at(0, row) ? LEFT : 0) | (picture_at(s_cols - 1, row) ? RIGHT : 0);
        /* Above and below, cell by cell: a name that stands on the picture has a plate of its own. */
        if (picture && (row == s_rows - 1 || (!row && s_full_grid))) {
            uint32_t which = 0;
            for (int col = 0; col < s_cols; col++) if (picture_at(col, row)) which = which * 31 + col + 1;
            if (which) key |= (which % 8191 + 1) << 19;
        }
        if (key == GROUND && TUI_ATTR_BG(c->attr)) {
            /* a bar may carry a badge, so both its ends decide */
            const int bg = TUI_ATTR_BG(c->attr);
            if (TUI_ATTR_BG(c[1].attr) == bg && TUI_ATTR_BG(c[s_cols - 2].attr) == bg &&
                TUI_ATTR_BG(c[s_cols - 1].attr) == bg) key = attr_bg(c->attr);
        }
        if (!all && key == s_edge_was[row] && !(key > GROUND && s_image_dirty)) continue;
        s_edge_was[row] = key;
        const int y0 = row || !s_full_grid ? s_oy + row * s_ch : 0;
        const int y1 = row == s_rows - 1 ? h : s_oy + (row + 1) * s_ch;
        const uint16_t flat = key < GROUND ? (uint16_t)key : PALETTE[0];
        /* The picture's dots are several pixels each way, so the margin goes on
           in blocks: lines that show the same row of it, and in them the pixels
           that show the same dot. */
        for (int y = y0, y2; y < y1; y = y2) {
#define SIDE(n) ((n) >= h / 2 - half && (n) < h / 2 + half)
#define FOOT(n) ((n) >= ba && (n) < bb)
#define OUT(n) ((n) < s_oy || (n) >= gy1)
            const int v = key > GROUND ? picture_v(fold(y, s_oy, gy1)) : 0, k = SIDE(y);
            for (y2 = y + 1; y2 < y1 && SIDE(y2) == k && FOOT(y2) == FOOT(y) && OUT(y2) == OUT(y) &&
                             (key <= GROUND || picture_v(fold(y2, s_oy, gy1)) == v); y2++) { }
            const uint16_t *dots = key > GROUND ? s_image + (size_t)v * s_image_w : NULL;
            edge_run(fb, native_w, 0, s_ox, y, y2 - y, k * sa, k * sb, dots && key & LEFT ? dots[picture_u(s_ox)] : flat);
            edge_run(fb, native_w, gx1, w, y, y2 - y, w - k * sb, w - k * sa,
                     dots && key & RIGHT ? dots[picture_u(gx1 - 1)] : flat);
            if (!OUT(y)) continue;
            const int m = FOOT(y) ? half : 0;
            if (!(key >> 19)) { edge_run(fb, native_w, s_ox, gx1, y, y2 - y, w / 2 - m, w / 2 + m, flat); continue; }
            for (int col = 0, x = s_ox, x2; col < s_cols; col++) {
                const bool shows = picture_at(col, row);
                for (const int end = x + s_cw; x < end; x = x2) {
                    const int u = shows ? picture_u(x) : 0;
                    for (x2 = x + 1; x2 < end && (!shows || picture_u(x2) == u); x2++) { }
                    edge_run(fb, native_w, x, x2, y, y2 - y, w / 2 - m, w / 2 + m, shows ? dots[u] : flat);
                }
            }
#undef SIDE
#undef FOOT
#undef OUT
        }
        dirty_logical(0, y0, w, y1 - y0);
    }
}

typedef struct {
    tui_rect pane;
    int shift, finger, travel, page, pages;
    bool lit;
} pull_rows_t;
static pull_rows_t pull;
static pull_rows_t shown_pull;
static bool shell_handle;
static ls_tui_tray_cost_t s_tray_cost;
static uint32_t s_tray_draw_us;
static bool s_tray_noted, s_tray_was_moving;

void ls_tui_tray_note(uint32_t draw_us)
{
    s_tray_draw_us = draw_us;
    s_tray_noted = true;
}

ls_tui_tray_cost_t ls_tui_tray_cost(void) { return s_tray_cost; }

void ls_tui_shell_handle(bool show) { shell_handle=show; }

bool ls_tui_tray_priority(void)
{
    if (!shown_pull.pane.w) return false;
    if (shown_pull.finger>=0) return true;
    extern bool ls_tui_touch_px(int *,int *,int *,int *,int64_t *) __attribute__((weak));
    int y;
    return ls_tui_touch_px && ls_tui_touch_px(NULL,NULL,NULL,&y,NULL) &&
           y>=shown_pull.pane.y*s_ch-(shown_pull.pane.h>1?16:51);
}

void ls_tui_slide_rows(tui_rect pane, int shift, int finger, int travel, bool lit, int page, int pages)
{
    pull=(pull_rows_t){pane,shift,finger,travel,page,pages,lit};
}

static bool pull_changed(pull_rows_t was)
{
    const tui_rect a=pull.pane, b=was.pane;
    if (!a.w && !b.w) return false;
    return a.x!=b.x || a.y!=b.y || a.w!=b.w || a.h!=b.h ||
        pull.shift!=was.shift || pull.finger!=was.finger || pull.travel!=was.travel ||
        pull.page!=was.page || pull.pages!=was.pages || pull.lit!=was.lit;
}

/* Save the pixels in native order, so both turns copy along the same
   contiguous runs as the blitter. Restore before moving the waterfall. */
static void pull_copy(ls_panel_fb_t fb, bool save, const hem_cover_t *keep, int limit)
{
    const tui_rect r=s_pull_under.rect;
    const int runs=s_landscape?r.w:r.h, n=s_landscape?r.h:r.w;
    for (int i=0;i<runs;i++) {
        /* A frozen row stays in the same underlay slot while the edge moves. */
        const int y=r.y+i;
        const int slot=s_pull_under.cover ? y%s_pull_under.height : i;
        uint16_t *under=s_pull_under.pixels+slot*n;
        uint16_t *pixels=fb.pixels+(s_landscape?landscape_run(r.x+i,r.y,n,fb.width)
                                               :(size_t)(r.y+i)*fb.width+r.x);
        int left = 0, right = n;
        if (s_pull_under.cover) {
            left = s_pull_under.cover->span[i].left;
            right = s_pull_under.cover->span[i].right;
            if (right <= left) continue;
        }
        uint16_t *dst=save?under:pixels, *src=save?pixels:under;
        /* Never erase and recapture bars common to consecutive frames on
           the scanned framebuffer. The app below them has not changed. */
        if (keep && y<limit && y>=keep->rect.y && y<keep->rect.y+keep->rect.h) {
            const hem_span_t span=keep->span[y-keep->rect.y];
            if (span.right>span.left && span.right>left && span.left<right) {
                if (span.left>left) memcpy(dst+left,src+left,(span.left-left)*sizeof(*src));
                left=span.right;
            }
        }
        if (right>left) memcpy(dst+left,src+left,(right-left)*sizeof(*src));
    }
}

/* The app between the bars is dimmed, as it is at a sheet's edge. It is read
   from the saved pixels: the glass may show it dimmed already. */
static void pull_gaps(ls_panel_fb_t fb, int left, int width, int top, int bottom)
{
    const tui_rect r=s_pull_under.rect;
    const uint16_t black=ls_tui_ink565(TUI_BLACK);
    if (left<r.x) { width-=r.x-left; left=r.x; }
    if (left+width>r.x+r.w) width=r.x+r.w-left;
    if (top<r.y) top=r.y;
    if (bottom>r.y+r.h) bottom=r.y+r.h;
    const int runs=s_landscape?width:bottom-top, n=s_landscape?r.h:r.w;
    const int count=s_landscape?bottom-top:width;
    if (count<=0) return;
    for (int i=0;i<runs;i++) {
        const int slot=s_landscape ? left+i-r.x
                     : s_pull_under.cover ? (top+i)%s_pull_under.height : top+i-r.y;
        const size_t at=s_landscape ? landscape_run(left+i,top,count,fb.width) : (size_t)(top+i)*fb.width+left;
        const size_t from=s_landscape ? landscape_run(left+i,r.y,n,fb.width) : (size_t)(top+i)*fb.width+r.x;
        const uint16_t *app=s_pull_under.pixels+(size_t)slot*n+(at-from);
        uint16_t *out=fb.pixels+at;
        for (int k=0;k<count;k++) out[k]=ls_slide_between(app[k],black);
    }
}

static bool pull_pane_valid(tui_rect r)
{
    return r.x>=0 && r.y>=0 && r.w>0 && r.h>0 &&
           r.x+r.w<=s_cols && r.y+r.h<=s_rows;
}

void ls_tui_tray_fast(bool enabled)
{
    s_tray_fast = enabled;
    tray_ground_release();
}

static void tray_cells(bool save)
{
    const tui_rect r = s_tray_ground.area;
    if (r.w == s_cols) {
        tui_cell *app = s_back + r.y * s_cols;
        tui_cell *cached = s_tray_ground.cells;
        memcpy(save ? cached : app, save ? app : cached, (size_t)r.w * r.h * sizeof(*app));
        return;
    }
    for (int y = 0; y < r.h; y++) {
        tui_cell *app = s_back + (r.y + y) * s_cols + r.x;
        tui_cell *saved = s_tray_ground.cells + y * r.w;
        memcpy(save ? saved : app, save ? app : saved, r.w * sizeof(*app));
    }
}

bool ls_tui_tray_freeze(tui_surface *sf, tui_rect area, const void *owner, bool moving)
{
    const size_t count = (size_t)area.w * area.h;
    if (!s_tray_fast || sf != &s_surface || s_pixels_off || !pull_pane_valid(area) ||
        count > 8192) return false;
    if (count > s_tray_ground.capacity) {
        free(s_tray_ground.cells);
        s_tray_ground.cells = ls_mem_plain(heap_caps_malloc(count * sizeof(tui_cell), MALLOC_CAP_SPIRAM));
        s_tray_ground.capacity = count; /* Keep the live path if this area did not fit. */
        s_tray_ground.ready = false;
    }
    if (!s_tray_ground.cells) return false;
    /* Land the tray on the frozen picture as well. The next frame can
       publish fresh app pixels without delaying the last motion frame. */
    const bool freeze = (moving || s_tray_was_moving) && !s_look_dirty && s_tray_ground.ready &&
        s_tray_ground.owner == owner && !memcmp(&s_tray_ground.area, &area, sizeof(area));
    s_tray_ground.area = area;
    s_tray_ground.owner = owner;
    s_tray_ground.pending = true;
    s_tray_ground.frozen = freeze;
    s_tray_ground.ready = false;
    if (freeze) tray_cells(false);
    return freeze;
}

void ls_tui_tray_save(void)
{
    if (s_tray_ground.pending && !s_tray_ground.frozen) tray_cells(true);
}

static void pull_redraw(tui_rect r)
{
    if (!pull_pane_valid(r)) return;
    for (int y=r.y;y<r.y+r.h;y++)
        memset(s_front+y*s_cols+r.x,0xff,r.w*sizeof(tui_cell));
}

/* The key rows are laid out relative to the lip. Reuse a matching run after
   the first row, which the unshifted lip can overlap. Face glyphs can read a
   neighbouring cell, so compare the surrounding tiles too. */
static __attribute__((noinline)) tui_rect pull_move_rows(ls_panel_fb_t fb, tui_rect pane, int shift,
                                                        tui_rect old, int old_shift)
{
    const tui_rect none = {0};
    if (s_landscape || old.x != pane.x || old.w != pane.w ||
        !pull_pane_valid(old) || !pull_pane_valid(pane)) return none;
    const int count = old.h < pane.h ? old.h : pane.h;
    const int end = pane.y + pane.h;
    const int old_end = old.y + old.h;
    const int first_col = pane.x ? pane.x - 1 : pane.x;
    const int cols = pane.w + pane.x - first_col + (pane.x + pane.w < s_cols);
    int first = 0, last = 0;
    for (int i = 2; i < count; i++) {
        const int src = old.y + i, dst = pane.y + i;
        if (dst + 2 >= end || src + 2 >= old_end) break;
        bool same = true;
        for (int d = -1; same && d <= 2; d++) {
            const int a = (src + d) * s_cols + first_col;
            const int b = (dst + d) * s_cols + first_col;
            same = !memcmp(s_front + a, s_back + b, cols * sizeof(tui_cell)) &&
                   bits_clear(s_base_front, a, cols) && bits_clear(s_glass_front, a, cols);
        }
        if (same) {
            if (!first) first = i;
            last = i + 1;
        } else if (first) break;
    }
    if (!first) return none;
    const int x = s_ox + pane.x * s_cw, w = pane.w * s_cw;
    const int src = s_oy + (old.y + first) * s_ch - old_shift;
    const int dst = s_oy + (pane.y + first) * s_ch - shift;
    const int h = (last - first) * s_ch;
    if (src != dst) {
        const int64_t at = esp_timer_get_time();
        for (int i = 0; i < h; i++) {
            const int y = src < dst ? h - 1 - i : i;
            memcpy(fb.pixels + (dst + y) * fb.width + x,
                   fb.pixels + (src + y) * fb.width + x, w * sizeof(uint16_t));
        }
        s_tray_cost.copy_us += (uint32_t)(esp_timer_get_time() - at);
        s_image_copy_bytes += (uint32_t)w * h * sizeof(uint16_t);
        dirty_logical(x, dst, w, h);
    }
    return tui_rect_make(pane.x, pane.y + first, pane.w, last - first);
}

static void slide_rows(ls_panel_fb_t fb, tui_rect r, int shift, bool moved, bool repaint_tail, bool shell, int reuse_to)
{
    const int x=s_ox+r.x*s_cw, y=s_oy+(r.y+1)*s_ch, w=r.w*s_cw;
    const int body=s_cw-2*LS_HEM_GAP;
    if (!pull_pane_valid(r) || body<=0) return;
    if (shift && repaint_tail) {
        /* This fractional row is inside the tray, below the visible keys. */
        fill_logical(fb.pixels,fb.width,x,y+(r.h-1)*s_ch-shift,w,shift,ls_tui_ink565(TUI_BLACK));
        const tui_rect overlap=tui_rect_intersect(r,s_image_rect);
        if (s_image_ring && overlap.w>0 && overlap.h>0) s_image_shown=false;
    }

    /* In the settled open position, start the hem on the header side
       of the seam. A closed hem starts on the glass and crosses the
       margin during the first cell of the pull. */
    const int margin=r.h==1 && r.y+1==s_rows ? (s_screen_h-y)*(s_ch-shift)/s_ch : 0;
    const int base=y-shift+margin+(r.h>1 && pull.finger<0 ? LS_TRAY_BARS : 0);
    const int left_edge=0, right_edge=s_screen_w, center=s_screen_w/2;
    const int pages=pull.finger<0 && pull.pages>1?pull.pages:0;
    const int first=center-pages*s_cw/2;
    const int max_height=ls_pull_peak(s_screen_h);
    const int strength=pull.travel*256/LS_PULL_TRAVEL;
    int finger=s_ox+pull.finger;
    if (finger<x) finger=x;
    if (finger>x+w) finger=x+w;
    const int room=shell?LS_TRAY_BARS:max_height;
    if (s_pull_under.height<room) {
        free(s_pull_under.pixels);
        s_pull_under.pixels=ls_mem_plain(heap_caps_malloc((size_t)s_screen_w*room*sizeof(uint16_t),MALLOC_CAP_SPIRAM));
        s_pull_under.height=s_pull_under.pixels?room:0;
    }
    if (!s_pull_under.pixels) return;

    const int height=ls_pull_step(8,max_height,strength);
    const tui_rect rect=tui_rect_intersect(tui_rect_make(left_edge,base-height,right_edge,height),
                                           tui_rect_make(0,0,s_screen_w,s_screen_h));
    const int start=(s_ox+r.x*s_cw)%s_cw;
    hem_cover_t *old=s_pull_under.cover, *next=NULL;
    if (s_tray_fast && !s_landscape && strength && !pages && rect.h<=HEM_ROWS && start>=0) {
        next=old==s_cover ? s_cover+1 : s_cover;
        next->rect=rect;
        for (int i=0;i<rect.h;i++) next->span[i]=(hem_span_t){right_edge,0};
        /* The hill is monotone on each side. Add each column at its tip,
           then extend its span down to the seam. Gaps stay on the same grid. */
        for (int left = start; left + s_cw <= right_edge; left += s_cw) {
            const int top = base - ls_pull_bar_height(left + s_cw/2,finger,s_screen_w,max_height,strength);
            const int i=top>rect.y?top-rect.y:0;
            if (i>=rect.h) continue;
            if (left<next->span[i].left) next->span[i].left=left;
            next->span[i].right=left+s_cw;
        }
        for (int i=1;i<rect.h;i++) {
            hem_span_t *row=&next->span[i];
            if (row[-1].left<row->left) row->left=row[-1].left;
            if (row[-1].right>row->right) row->right=row[-1].right;
        }
    }
    const int64_t ts = s_tray_cost.moving ? esp_timer_get_time() : 0;
    if (reuse_to) {
        /* Only the old rows above the changed cells were deferred. */
        s_pull_under.rect.h=reuse_to-s_pull_under.rect.y;
        pull_copy(fb,false,next,reuse_to);
    }
    s_pull_under.cover=next;
    s_pull_under.rect=rect;
    s_pull_under.frame=fb.pixels;
    pull_copy(fb,true,next?old:NULL,reuse_to);
    if (ts) s_tray_cost.copy_us += (uint32_t)(esp_timer_get_time() - ts);
    if (moved) dirty_logical(rect.x,rect.y,rect.w,rect.h);

    const bool lit=strength ? pull.lit : r.h>1;      /* grey while a lift would leave things as they are */
    const uint16_t bar=ls_tui_ink565(ls_slide_bar_colour(TUI_YELLOW,lit,false));
    const uint16_t tip=ls_tui_ink565(ls_slide_bar_colour(TUI_YELLOW,lit,true));
    for (int left=start;left+s_cw<=right_edge;left+=s_cw) {
        const int at=left+s_cw/2;
        if (pages && at>=first && at<first+pages*s_cw) continue;
        const int h=ls_pull_bar_height(at,finger,s_screen_w,max_height,strength);
        if (!h) continue;
        const int cap=ls_pull_step(2,LS_HEM_TIP,strength);
        const int tip_h=h<cap?h:cap;
        paint_logical(fb.pixels,fb.width,left+LS_HEM_GAP,base-h,body,tip_h,tip,false);
        paint_logical(fb.pixels,fb.width,left+LS_HEM_GAP,base-h+tip_h,body,h-tip_h,bar,false);
        if (strength) {
            pull_gaps(fb,left,LS_HEM_GAP,base-h,base);
            pull_gaps(fb,left+s_cw-LS_HEM_GAP,LS_HEM_GAP,base-h,base);
        }
    }
    for (int i=0;i<pages;i++) {
        const int height=i==pull.page?8:4;
        paint_logical(fb.pixels,fb.width,first+i*s_cw+LS_HEM_GAP,base-height,body,height,
                      ls_tui_ink565(i==pull.page?TUI_CYAN|TUI_BRIGHT:TUI_BLACK|TUI_BRIGHT),false);
    }
}

int ls_tui_present(void)
{
    const bool moving = s_tray_noted && pull.pane.w && pull.finger >= 0;
    s_tray_cost = (ls_tui_tray_cost_t){
        .tray_us = s_tray_draw_us,
        .moving = s_tray_noted && (pull_changed(shown_pull) || moving != s_tray_was_moving) &&
                  (moving || s_tray_was_moving),
        .frozen = s_tray_ground.frozen,
    };
    s_tray_ground.ready = s_tray_ground.pending && s_tray_noted && pull.pane.w;
    s_tray_ground.pending = s_tray_ground.frozen = false;
    s_tray_was_moving = moving;
    s_tray_draw_us = 0;
    s_tray_noted = false;
    if (!s_back || !s_front) return 0;
    ls_panel_fb_t fb;
    if (!out_fb(&fb) || (!s_pixels_off && !fb.pixels)) return 0;
    uint16_t *const glass = fb.pixels;
#if LS_HAS_SLIDES
    const bool shared_frame = s_target != NULL;
#else
    const bool shared_frame = false;
#endif
    /* Restoring the old hem and painting the new one must happen out of sight.
       Keep the composite between draws so only the finished dirty rows travel. */
    if (!shared_frame && !s_pixels_off && (pull.pane.w || s_pull_stage)) {
        if (!s_pull_stage) {
            const size_t bytes = (size_t)fb.width * fb.height * sizeof(*glass);
            s_pull_stage = ls_mem_plain(heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM));
            if (s_pull_stage) {
                memcpy(s_pull_stage, glass, bytes);
                if (s_pull_under.frame == glass) s_pull_under.frame = s_pull_stage;
            }
        }
        if (s_pull_stage) fb.pixels = s_pull_stage;
    } else if (s_pull_stage) {
        if (s_pull_under.frame == s_pull_stage) s_pull_under.frame = NULL;
        free(s_pull_stage);
        s_pull_stage = NULL;
    }

    uint64_t t0 = esp_timer_get_time();
    s_image_copy_bytes = s_present_flush_bytes = 0;
    uint32_t sync_us = 0;
    const uint32_t ramps0 = s_prof_ramps;
    const bool full = ls_tui_screen_is_full && ls_tui_screen_is_full();
    if (s_full_grid != full) {
        s_full_grid = full;
        /* Clear old bar extensions and invalidate cached cells on both edges
           of a mode change, even when the underlying cell data is identical. */
        s_look_dirty = true;
    }
    const bool edge = edge_image_eligible();
    if (edge != s_edge_image) {
        s_edge_image = edge;
        s_look_dirty = true;
    }
    const bool fit = fit_image_eligible();
    if (fit != s_fit_image) {
        s_fit_image = fit;
        s_look_dirty = true;
    }
    const bool whole = edge || fit;      /* the picture is drawn after the cells, not by them */
    static int was_shift;
    static bool was_shell;
    const pull_rows_t was=shown_pull;
    const tui_rect saved=s_pull_under.rect;
    const bool new_frame=s_pull_under.frame!=fb.pixels;
    const tui_rect pane=pull.pane;
    const bool shell=shell_handle && !full && !pane.w;
    const bool moved=pull_changed(was) || new_frame || shell!=was_shell;
    const int shift=!whole && !s_pixels_off && pull_pane_valid(pane) &&
                    pull.shift>0 && pull.shift<s_ch?pull.shift:0;
    const bool body_moved=shift!=was_shift || memcmp(&pane,&was.pane,sizeof(pane)) || new_frame;
    const bool plot_dirty = plot_changed();
    const bool frozen = s_tray_cost.frozen && !new_frame && !whole && !s_pixels_off &&
                        !s_look_dirty && !s_image_dirty && !s_base_dirty && !plot_dirty &&
                        !s_pointer_front.w && !s_pointer_next.w &&
                        pull_pane_valid(pane) && pull_pane_valid(was.pane);
    const int first_row = !frozen ? 0 : pane.y < was.pane.y ? pane.y : was.pane.y;
    const int end_row = !frozen ? s_rows :
        pane.y + pane.h > was.pane.y + was.pane.h ? pane.y + pane.h : was.pane.y + was.pane.h;
    /* A settled grip in a fixed margin stays on the scanned framebuffer.
       Erasing and republishing it during an unrelated redraw can flicker. */
    const bool keep_shell = shell && !moved && saved.w && !s_look_dirty &&
        (s_corner_r || !s_edge_x) && saved.y >= s_oy + s_rows * s_ch;
    const bool keep_hem = keep_shell || (frozen && !moved && !body_moved &&
        !memcmp(s_back + first_row * s_cols, s_front + first_row * s_cols,
                (size_t)(end_row - first_row) * s_cols * sizeof(tui_cell)));
    tui_rect copied = {0};
#if defined(CONFIG_LS_BOARD_M5_COREP4X) || defined(LSSIM_AIR)
    const bool redraw_keys=shift && body_moved && pane.h>1;
    const bool active_square_pull=ls_tui_is_square() && pull.finger>=0;
#endif
    bool restore_margin = false;
    int reuse_to=0;
    if (!keep_hem && saved.w && !s_pixels_off) {
        if (new_frame) {
            const int first=saved.y>s_oy?(saved.y-s_oy)/s_ch:0;
            const int end=(saved.y+saved.h-s_oy+s_ch-1)/s_ch;
            const int last=end<s_rows?end:s_rows;
            if (last>first) memset(s_front+first*s_cols,0xff,(last-first)*s_cols*sizeof(tui_cell));
            restore_margin = saved.y+saved.h>s_oy+s_rows*s_ch;
            s_image_shown=false;
        } else {
            const int64_t ts = s_tray_cost.moving ? esp_timer_get_time() : 0;
            if (frozen && s_pull_under.cover && pull.travel && pull.finger>=0 &&
                !s_landscape && s_cw>2*LS_HEM_GAP && s_oy+first_row*s_ch>saved.y) {
                reuse_to=s_oy+first_row*s_ch;
                if (reuse_to>saved.y+saved.h) reuse_to=saved.y+saved.h;
            }
            pull_copy(fb,false,s_pull_under.cover,reuse_to);
            if (ts) s_tray_cost.copy_us += (uint32_t)(esp_timer_get_time() - ts);
        }
        if (moved) dirty_logical(saved.x,saved.y,saved.w,saved.h);
    }
    if (!keep_hem && !reuse_to) s_pull_under.rect=(tui_rect){0};
    if (frozen && body_moved)
        copied = pull_move_rows(fb, pane, shift, was.pane, was_shift);
    if (!frozen && was_shift && body_moved) pull_redraw(was.pane);
#if defined(CONFIG_LS_BOARD_M5_COREP4X) || defined(LSSIM_AIR)
    if (!frozen && redraw_keys) {
        tui_rect keys=tui_rect_make(pane.x,pane.y+1,pane.w,pane.h-1);
        /* The old pane was already invalidated. With the same column span
           and bottom, only key rows above that pane can need marking. */
        if (active_square_pull && was_shift && keys.x==was.pane.x && keys.w==was.pane.w &&
            keys.y+keys.h==was.pane.y+was.pane.h)
            keys.h=was.pane.y-keys.y;
        pull_redraw(keys);
    }
#else
    if (!frozen && shift && body_moved && pane.h>1)
        pull_redraw(tui_rect_make(pane.x,pane.y+1,pane.w,pane.h-1));
#endif
    /* A theme or Daylight change lands here, where the palette, the
       ramp, every cell and the margin outside the grid change together. */
    bool margin = false;
    if (s_look_dirty) {
        look_apply();
        if (!s_pixels_off) {
            paint_margin(fb.pixels, fb.width);
            margin = true;
        }
    }
    if (restore_margin && !margin) {
        fill_logical(fb.pixels,fb.width,0,s_oy+s_rows*s_ch,s_screen_w,
                     s_screen_h-s_oy-s_rows*s_ch,PALETTE[0]);
        if (s_rows <= (int)(sizeof(s_edge_was)/sizeof(*s_edge_was))) s_edge_was[s_rows-1]=UINT32_MAX;
    }
    s_image_prefilled = false;
#if LS_TUI_TV_VIDEO
    if (s_image_dirty) tv_raster(fb, s_image, whole);
#endif
    s_image_shifted = !whole && !s_pixels_off && !margin && s_image_dirty && image_can_shift();
    if (s_image_shifted) {
        const int64_t ts = s_tray_cost.moving ? esp_timer_get_time() : 0;
        image_shift(fb.pixels, fb.width);
        if (ts) s_tray_cost.copy_us += (uint32_t)(esp_timer_get_time() - ts);
        s_total_shifts++;
    } else if (!whole && !s_pixels_off && !shift && !frozen && s_image_dirty && s_image_ring) {
        s_image_prefilled = ring_raster(fb);
    }
    const bool repaint_tail = body_moved || margin ||
        (s_image_dirty && tui_rect_intersect(pane, s_image_rect).w > 0);
    int drawn = 0;
    s_cur_cells = s_cur_nrows = 0; s_cur_last_row = -1;
    bool image_cell_invalidated = false;
    bool image_area_touched = false;
    const ls_font_glyph_t *space = ls_font_glyph(s_font, ' ');
    const bool flat_space = !space || !space->box_w || !space->box_h;
    for (int row = first_row; row < end_row; row++) {
        /* A row with the same cells and no glass, basemap or picture to
           weigh draws nothing: one compare instead of the per-cell tests,
           which cost ~2.5 ms a present on a still Nano screen. */
        const size_t r0 = (size_t)row * s_cols;
        const bool pointer_row = s_pointer_next.w && row >= s_pointer_next.y && row < s_pointer_next.y + s_pointer_next.h;
        const bool old_pointer_row = s_pointer_front.w && row >= s_pointer_front.y && row < s_pointer_front.y + s_pointer_front.h;
        const bool base_row = s_base_rect.w && row >= s_base_rect.y && row < s_base_rect.y + s_base_rect.h;
        const bool pointer_moved = pointer_row != old_pointer_row ||
            (pointer_row && (s_pointer_next.x != s_pointer_front.x || s_pointer_next.y != s_pointer_front.y));
        const int tray_dy=shift && row>pane.y && row<pane.y+pane.h?-shift:0;
        const bool erase_old = frozen && body_moved && was_shift &&
                               row >= was.pane.y && row < was.pane.y + was.pane.h;
        const bool move_keys = frozen && body_moved && tray_dy;
        const bool plot_row = plot_dirty && row >= s_plot_rect.y && row < s_plot_rect.y + s_plot_rect.h;
        /* A picture that moved is on the glass already, its new line too:
           only cells that changed are left to find, in it or beside it. */
        const bool image_row = s_image_dirty && !s_image_shifted;
        if (!erase_old && !move_keys && !pointer_moved && !image_row && !s_base_dirty && !margin && !plot_row &&
            !memcmp(&s_back[r0], &s_front[r0], (size_t)s_cols * sizeof(tui_cell)) &&
            (frozen || (!base_row &&
             glass_row_same(row,r0) && bits_clear(s_base_front, r0, s_cols))))
            continue;
        const bool plot_quick = !erase_old && !move_keys && !pointer_moved && !s_base_dirty && !margin && !base_row;
        const int row_y = s_oy + row * s_ch + bar_row_offset(row);
        int space_start = 0, space_end = 0;
        uint8_t space_attr = 0;
        for (int col = 0; col < s_cols; col++) {
            if (reserved_cell(col, row)) continue;
            size_t i = (size_t)row * s_cols + col;
            /* A cell of the plot shows no character: the bars kept in it for
               a reader without pixels may move and nothing is to be drawn.
               -1 is a neighbour's letter that reached into it. */
            const bool plot = s_back[i].face == TUI_PLOT && s_front[i].face == TUI_PLOT &&
                              s_front[i].ch != -1 && plot_cell(col, row);
            if (plot && plot_quick && !glass_bit(s_glass_front, i) && !glass_bit(s_glass_back, i) &&
                !glass_bit(s_base_front, i) && !(plot_row && plot_moved(col, row))) {
                if (memcmp(&s_back[i], &s_front[i], sizeof(tui_cell))) {
                    s_front[i] = s_back[i];
                    front_row_changed(row);
                    chg_cell(row, col);
                }
                continue;
            }
            const bool marked = glass_matches(i);
            const bool glass = marked && image_cell(col, row);
            const bool base=base_row && basemap_live(col,row,i);
            const bool on_base=base_row && !base && !glass && s_base_rec && marked &&
                               tui_rect_contains(s_base_rect,col,row);
            /* s_base_front: drawn with any basemap colour, ink or ground, so a
               cell redraws when it moves onto or off the basemap's palette. */
            const bool tinted = base || on_base;
            const bool pointer_here = pointer_row && col >= s_pointer_next.x && col < s_pointer_next.x + s_pointer_next.w;
            const bool old_pointer_here = old_pointer_row && col >= s_pointer_front.x && col < s_pointer_front.x + s_pointer_front.w;
            const bool same = (plot ||
                 (s_back[i].ch == s_front[i].ch && s_back[i].attr == s_front[i].attr)) && s_back[i].face == s_front[i].face &&
                !face_neighbor_changed(&s_front[i],&s_back[i],col) &&
                glass == glass_bit(s_glass_front, i) &&
                tinted == glass_bit(s_base_front,i) && !(tinted && (s_base_dirty || glass_bit(s_base_changed,i))) &&
                !(s_image_dirty && (glass || image_byte(s_back[i].ch)) &&
                  image_changed(col, row));
            const bool clean = same &&
                !(plot_row && (s_back[i].face & ~1) == TUI_PLOT && plot_cell(col, row) && plot_moved(col, row));
            const bool repaint = (erase_old && col >= was.pane.x && col < was.pane.x + was.pane.w) ||
                                 (move_keys && col >= pane.x && col < pane.x + pane.w);
            const bool reused = tui_rect_contains(copied, col, row);
            if (clean && (reused || !repaint) && !(pointer_moved && (pointer_here || old_pointer_here))) {
                if (s_back[i].face == TUI_PLOT && memcmp(&s_back[i], &s_front[i], sizeof(tui_cell))) {
                    s_front[i] = s_back[i];
                    front_row_changed(row);
                    chg_cell(row, col);
                }
                continue;
            }
            const int dy=tray_dy && col>=pane.x && col<pane.x+pane.w?tray_dy:0;
            if (!whole && !s_pixels_off && !reused) {
                const uint8_t attr = s_back[i].attr;
                const bool flat = flat_space && !dy && !glass && !tinted && !pointer_here &&
                                  s_back[i].ch == ' ' && !s_back[i].face
#if defined(LS_SWIPE_TRIAL)
                                  && !BAR_CELL(row, attr)
#endif
                                  ;
                if (!flat || col != space_end || TUI_ATTR_BG(attr) != TUI_ATTR_BG(space_attr)) {
                    fill_spaces(fb, row_y, space_start, space_end, space_attr);
                    space_start = space_end = col;
                    space_attr = attr;
                }
                if (flat) {
                    space_end = col + 1;
                } else {
                    /* Glass covers a complete terrain cell, including its road
                       dots. A later opaque plate still owns both colours. */
                    s_cell_palette = tinted ? s_base_palette : NULL;
#if defined(LS_SWIPE_TRIAL)
                    if (!tinted && BAR_CELL(row, attr)) s_cell_palette = s_bar_fg;
#endif
                    s_plot_part = same && !clean && !s_plot_all && !repaint && !dy && !glass && !on_base &&
                                  !pointer_moved && s_back[i].face == TUI_PLOT;
                    blit_cell(fb.pixels, fb.width, fb.height, col, row,
                              on_base ? &s_base_rec[i] : &s_back[i], glass, dy);
                    s_plot_part = false;
                    s_cell_palette = NULL;
                    if (glass || on_base)
                        blit_glass(fb.pixels, fb.width, s_ox + col*s_cw, row_y + dy, &s_back[i]);
                    if (pointer_here) blit_pointer(fb.pixels, fb.width, col, row, 0, s_ch);
                    dirty_logical(s_ox + col * s_cw, row_y + dy, s_cw, s_ch);
                }
                /* This unshifted cell can cover the top of the shifted key
                   below. Repaint that key only when its pixels were touched. */
                if (shift && pane.h>1 && row==pane.y && col>=pane.x && col<pane.x+pane.w
#if defined(CONFIG_LS_BOARD_M5_COREP4X) || defined(LSSIM_AIR)
                    && !(active_square_pull && redraw_keys)
#endif
                    )
                    memset(&s_front[i+s_cols],0xff,sizeof(tui_cell));
            }
            /* Once the ring was shown, only a changed cell inside it can
               invalidate that fact between image updates. Avoid rescanning
               the whole waterfall on every otherwise-idle present. */
            if (s_image_ring && tui_rect_contains(s_image_rect, col, row)) {
                image_area_touched = true;
                if (s_image_shown && (glass || !image_byte(s_back[i].ch))) {
                    s_image_shown = false;
                    image_cell_invalidated = true;
                }
            }
            glass_set(s_base_front,i,tinted);
            glass_set(s_glass_front, i, glass);
            if (!clean) {
                if (row == 0) s_bar_row_drawn = true;
                invalidate_spill(&s_front[i], &s_back[i], col, row);
                s_front[i] = s_back[i];
                front_row_changed(row);
            }
            chg_cell(row, col);
            drawn++;
        }
        fill_spaces(fb, row_y, space_start, space_end, space_attr);
    }
    if (edge && !s_pixels_off && (drawn || margin || s_image_dirty))
        paint_edge_image(fb.pixels, fb.width);
    if (fit && !s_pixels_off && (drawn || margin || s_image_dirty)) {
        const uint16_t *turned = NULL;
#if LS_TUI_TV_VIDEO
        if (s_tv_video && s_landscape) turned = tv_turned_picture(s_image, ls_tui_native_turn());
#endif
        int first, last;
        paint_fit_image(fb.pixels, fb.width, s_image, turned, margin, &first, &last);
        fit_glass(fb);
        if (margin) dirty_logical(0, 0, s_screen_w, s_screen_h);
        else {
            const tui_rect r = fit_rect();
            dirty_logical(r.x, r.y, r.w, r.h);
        }
    }
    if (!whole && !s_pixels_off && (drawn || margin || restore_margin || s_image_dirty))
        paint_edges(fb.pixels, fb.width, margin, first_row, end_row);
    if (s_image_dirty && s_image_previous && s_image && !s_tv_video) {
        const int64_t ts = s_tray_cost.moving ? esp_timer_get_time() : 0;
        memcpy(s_image_previous, s_image, (size_t)s_image_w * s_image_h * sizeof(uint16_t));
        if (ts) s_tray_cost.copy_us += (uint32_t)(esp_timer_get_time() - ts);
        s_image_previous_valid = true;
    }
    /* What the glass holds now, for the next present's move. */
    if (!frozen && s_image_ring && (s_image_dirty || s_image_shifted || image_area_touched)) {
        bool all = s_image != NULL && !image_cell_invalidated;
        const tui_rect r = s_image_rect;
        /* image_can_shift already checked every cell before a successful
           move. Otherwise validate only when a new image state is presented,
           not on every clean frame while the ring remains installed. */
        if (!s_image_shifted)
            for (int row = r.y; all && row < r.y + r.h; row++)
                for (int col = r.x; col < r.x + r.w; col++) {
                    if (col < 0 || row < 0 || col >= s_cols || row >= s_rows) { all = false; break; }
                    const tui_cell c = s_front[(size_t)row * s_cols + col];
                    all = image_byte(c.ch);
                }
        s_image_shown = all;
        s_image_shown_rect = r;
        s_image_shown_src = s_image;
        s_image_shown_w = s_image_w;
        s_image_shown_h = s_image_h;
    } else if (!s_image_ring) s_image_shown = false;
    s_image_dx = s_image_dy = 0;
    s_image_shifted = false;
    s_image_prefilled = false;
    s_image_dirty = false;
    if (s_base_rect.w || s_base_dirty)
        memset(s_base_changed, 0, ((size_t)s_cols*s_rows+7)/8);
    s_base_dirty = false;
    if (plot_dirty && !s_pixels_off) plot_done();
    if ((drawn || margin) && !s_pixels_off && !frozen) {
        if (margin) s_bar_sig = UINT32_MAX;
        const bool painted = paint_bar_ends(fb.pixels,fb.width);
        paint_pointer_gaps(fb.pixels, fb.width, painted);
    }
    if (!s_pixels_off && !keep_hem) {
        if (pane.w) slide_rows(fb,pane,shift,moved || margin,repaint_tail,false,reuse_to);
        else if (shell) slide_rows(fb,tui_rect_make(0,s_rows-1,s_cols,1),0,moved || margin,false,true,0);
    }
    bool grips_changed = false;
#if LS_HAS_SLIDES && !defined(LS_SWIPE_TRIAL)
    extern bool ls_slide_grips(uint16_t *, int *, int *) __attribute__((weak));
    if (!s_pixels_off && ls_slide_grips)
        grips_changed = ls_slide_grips(fb.pixels, &s_dirty_lo, &s_dirty_hi);
#endif
    shown_pull=pull;
    was_shift=shift;
    was_shell=shell;
    pull=(pull_rows_t){0};
    s_pointer_front = s_pointer_next;
    if (s_dirty_hi >= s_dirty_lo) {
        const int64_t ts = esp_timer_get_time();
        /* Publish the picture, the restored edge and the tray together.
           Separate runs let the panel start scanning part of an older frame. */
        const bool tray_frame=pane.h>1 || was.pane.h>1 || (moved && (pane.w || was.pane.w || saved.w || shell));
        if (fb.pixels != glass) {
            const int first = s_dirty_lo < 0 ? 0 : s_dirty_lo;
            const int last = s_dirty_hi < fb.height ? s_dirty_hi + 1 : fb.height;
            if (first < last) {
                const size_t begin = (size_t)first * fb.width;
                const size_t bytes = (size_t)(last - first) * fb.width * sizeof(*glass);
                memcpy(glass + begin, fb.pixels + begin, bytes);
                out_rows(first, last);
                s_present_flush_bytes = (uint32_t)bytes;
            }
        } else if (tray_frame || shared_frame || grips_changed || s_dirty_lo < 0 || s_dirty_hi >= DIRTY_ROWS_MAX) {
            out_rows(s_dirty_lo, s_dirty_hi + 1);
            s_present_flush_bytes = (uint32_t)(s_dirty_hi - s_dirty_lo + 1) * fb.width * 2;
        } else for (int y = s_dirty_lo; y <= s_dirty_hi;) {
            if (!(s_dirty_rows[y >> 3] & (1u << (y & 7)))) { y++; continue; }
            const int start = y++;
            while (y <= s_dirty_hi && (s_dirty_rows[y >> 3] & (1u << (y & 7)))) y++;
            out_rows(start, y);
            s_present_flush_bytes += (uint32_t)(y - start) * fb.width * 2;
        }
        memset(s_dirty_rows, 0, sizeof(s_dirty_rows));
        sync_us = (uint32_t)(esp_timer_get_time() - ts);
        s_dirty_lo = INT32_MAX;
        s_dirty_hi = -1;
    }
    if (s_pull_stage && !pane.w) {
        if (s_pull_under.frame == s_pull_stage) s_pull_under.frame = glass;
        free(s_pull_stage);
        s_pull_stage = NULL;
    }
    s_last_us = (uint32_t)(esp_timer_get_time() - t0);
    if (s_tray_cost.moving) {
        s_tray_cost.present_us = s_last_us;
        s_tray_cost.write_us = sync_us;
        s_tray_cost.rows = s_present_flush_bytes / (2u * fb.width);
    }
    s_total_copy_bytes += s_image_copy_bytes;
    s_total_flush_bytes += s_present_flush_bytes;
    s_total_present_us += s_last_us;
    if (s_last_us > s_max_us) s_max_us = s_last_us;
    s_last_cells = drawn;
    if (s_last_us > s_peak.us) {
        s_peak.us = s_last_us;
        s_peak.cells = drawn;
        s_peak.sync_us = sync_us;
        s_peak.ramps = s_prof_ramps - ramps0;
    }
    /* The renderer also builds without the app router in low-level tests. */
    extern void ls_tui_transition_present(uint32_t, int, uint32_t) __attribute__((weak));
    if (ls_tui_transition_present && s_present_flush_bytes && !s_pixels_off && !shared_frame)
        ls_tui_transition_present(s_last_us, drawn, sync_us);
    /* The opening animation advances per frame that actually reached the
       panel, not per frame drawn: the app loop discards a drawn frame when a
       font change forces a regrid. This is the only place that knows. */
    extern void ls_anim_presented(void) __attribute__((weak));
    if (ls_anim_presented) ls_anim_presented();
    s_present_count++;
    s_last_clean = !drawn && !margin && !s_present_flush_bytes;
    if (!s_last_clean) chg_end(margin, s_present_flush_bytes != 0);
    return drawn;
}

/* Native pixel to grid cell. */

bool ls_tui_pixel_to_cell(int native_x, int native_y, int *col, int *row)
{
    if (!s_back) return false;
    const int nw = s_landscape ? s_screen_h : s_screen_w;
    const int nh = s_landscape ? s_screen_w : s_screen_h;
    if (native_x < 0 || native_y < 0 || native_x >= nw || native_y >= nh) return false;
    int lx, ly;
    if (!s_landscape) {
        lx = native_x;
        ly = native_y;
    } else if (s_cw_rotation) {
        lx = s_screen_w - 1 - native_y;
        ly = native_x;
    } else {
        lx = native_y;
        ly = s_screen_h - 1 - native_x;
    }
    if (s_edge_image) {
        if (col) *col = lx * s_cols / s_screen_w;
        if (row) *row = ly * s_rows / s_screen_h;
        return true;
    }
    if (s_fit_image) {                   /* the picture reaches past the grid: so does a tap on it */
        const int c = (lx - s_ox) / s_cw, r = (ly - s_oy) / s_ch;
        if (col) *col = c < 0 ? 0 : c >= s_cols ? s_cols - 1 : c;
        if (row) *row = r < 0 ? 0 : r >= s_rows ? s_rows - 1 : r;
        return true;
    }
    lx -= s_ox;
    if (lx < 0) return false;
    int c = lx / s_cw;
    if (c >= s_cols) return false;
    /* Off the glass is still not a cell: the bands below widen what counts
       as a bar row, they do not widen the panel. */
    if (ly < 0 || ly >= s_screen_h) return false;

    /* The status row is rasterised centred in the taller band painted for
       it, so uniform row arithmetic would hand back a cell the pixel is not
       drawn in. The whole painted band belongs to it, which is what a thumb
       aiming at a bar expects anyway. */
    int r;
    if (!s_full_grid && ly < s_oy + s_ch) {
        r = 0;
    } else {
        const int gy = ly - s_oy;
        if (gy < 0) return false;
        r = gy / s_ch;
        /* The bottom margin belongs to the last cell, in either posture. */
        if (r >= s_rows) r = s_rows - 1;
    }
    if (r < 0 || r >= s_rows) return false;
    if (col) *col = c;
    if (row) *row = r;
    return true;
}

bool ls_tui_pixel_to_grid(int native_x, int native_y, int *gx, int *gy)
{
    if (!s_back) return false;
    int lx, ly;
    if (!s_landscape) {
        lx = native_x;
        ly = native_y;
    } else if (s_cw_rotation) {
        lx = s_screen_w - 1 - native_y;
        ly = native_x;
    } else {
        lx = native_y;
        ly = s_screen_h - 1 - native_x;
    }
    if (gx) *gx = s_edge_image ? lx * s_cols * s_cw / s_screen_w : lx - s_ox;
    if (gy) *gy = s_edge_image ? ly * s_rows * s_ch / s_screen_h : ly - s_oy;
    return true;
}

/* A printable stand-in for the procedural glyphs, so a dump of a waterfall
   still looks like one. The ramp runs light to dark the way the shades do. */
static char printable(int16_t ch)
{
    ch = ls_tui_caption_byte(ch);
    if(ch>=0x2800 && ch<=0x28ff) return '#';
    if(ch>=0x2000 && ls_box_is(ch)) return ls_box_ascii(ch);
    unsigned char c = (unsigned char)ch;
    if (c >= 0x20 && c < 0x7F) return ch;
    if (c >= 0x80 && c <= 0x8F) return '#';        /* quadrant blocks */
    if (c >= 0xC0) return '#';                     /* sextants        */
    if (c == 0x90) return '.';                     /* 25% shade       */
    if (c == 0x91) return ':';                     /* 50%             */
    if (c == 0x92) return '+';                     /* 75%             */
    if (c == 0x93) return '#';                     /* full            */
    if (c >= 0xA0 && c <= 0xA7) return "_.,-=+*|"[c - 0xA0];  /* traces */
    if (c == (uint8_t)LS_TUI_IMAGE_CELL) return '.';
    return '?';
}

struct ls_tui_shot {
    int cols, rows;
    const char *font;
    bool landscape;
    tui_cell cells[];
};

LS_COLD ls_tui_shot_t *ls_tui_shot_copy(void)
{
    if (!s_back) return NULL;
    const size_t bytes = (size_t)s_cols * s_rows * sizeof(tui_cell);
    ls_tui_shot_t *shot = heap_caps_malloc(sizeof(*shot) + bytes, MALLOC_CAP_SPIRAM);
    if (shot) {
        shot->cols = s_cols;
        shot->rows = s_rows;
        shot->font = s_font ? s_font->name : "?";
        shot->landscape = s_landscape;
        memcpy(shot->cells, s_back, bytes);
    }
    return shot;
}

static LS_COLD void dump_grid(const tui_cell *cells, int cols, int rows, const char *font, bool landscape)
{
    if (!cells) { printf("tui: no grid\n"); return; }

    LS_PRINTF(t_ls_tui_tui_dx_d_cells, "tui: %dx%d cells, %s, %s\n", cols, rows,
           font, landscape ? "landscape" : "portrait");

    /* A column ruler every ten, so a cell named by the touch diagnostics can
       be found here without counting across. */
    printf("     ");
    for (int x = 0; x < cols; x++)
        putchar(x % 10 ? ' ' : (char)('0' + (x / 10) % 10));
    putchar('\n');

    for (int y = 0; y < rows; y++) {
        printf("%3d  ", y);
        for (int x = 0; x < cols; x++) {
            const int16_t ch = cells[(size_t)y * cols + x].ch;
            /* A Cyrillic letter as the UTF-8 it is, two bytes, one column. */
            const uint32_t cp = tui_cyr_slot_codepoint(tui_cyr_slot(ch));
            if (cp) { putchar(0xC0 | (int)(cp >> 6)); putchar(0x80 | (int)(cp & 0x3F)); }
            else putchar(printable(ch));
        }
        putchar('\n');
    }
}

LS_COLD void ls_tui_dump(void)
{
    dump_grid(s_back, s_cols, s_rows, s_font ? s_font->name : "?", s_landscape);
}

LS_COLD void ls_tui_shot_print(const ls_tui_shot_t *shot)
{
    dump_grid(shot->cells, shot->cols, shot->rows, shot->font, shot->landscape);
}

uint32_t ls_tui_max_cost_take(void)
{
    uint32_t m = s_max_us; s_max_us = 0; return m;
}

void ls_tui_last_cost(uint32_t *us, int *cells)
{
    if (us)    *us = s_last_us;
    if (cells) *cells = s_last_cells;
}
