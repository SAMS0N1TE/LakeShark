/* See ls_map_ink.h. */
#include "ls_map_ink.h"
#ifdef ESP_PLATFORM
#include "ls_board.h"
#endif

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "esp_attr.h"

#include "ls_tui.h"

/* The old underlay backup and byte-per-cell occupancy planes paid for
   this canvas. Rasterize each stroke and notify the remote observer once,
   independent of strip boundaries. Flush only the active part of each row. */
#define INK_CELLS (LS_INK_COLS * LS_INK_ROWS)
/* All ink producers use ranks 1..9. Pack adjacent ranks on the smaller
   boards and exercise the same layout in lssim. The Wi-Fi 6 desk has
   room for a byte per cell in its hot compositor path. As for s_attr,
   a priority is read only if that cell has ink in the current frame. */
#if defined(ESP_PLATFORM) && LS_MAP_BYTE_PRIORITY
EXT_RAM_BSS_ATTR static uint8_t s_bits[INK_CELLS], s_attr[INK_CELLS], s_prio[INK_CELLS];
#define ink_rank(i) s_prio[i]
#define set_rank(i, value) (s_prio[i] = (value))
#else
EXT_RAM_BSS_ATTR static uint8_t s_bits[INK_CELLS], s_attr[INK_CELLS], s_prio[(INK_CELLS+1)/2];
static inline uint8_t ink_rank(int i)
{
    return (s_prio[i>>1] >> ((i&1)*4)) & 15;
}
static inline void set_rank(int i, uint8_t value)
{
    unsigned shift=(i&1)*4;
    uint8_t *pair=&s_prio[i>>1];
    *pair=(*pair & ~(15u<<shift)) | ((value>15?15u:value)<<shift);
}
#endif
EXT_RAM_BSS_ATTR static uint8_t s_used[LS_INK_MASK], s_reserved[LS_INK_MASK];
EXT_RAM_BSS_ATTR static uint16_t first[LS_INK_ROWS], end[LS_INK_ROWS];
static tui_rect s_rect;
static bool     s_on, s_pulse, s_symbols;
/* Braille: two dots across and four down a cell instead of sextants. */
static bool     s_braille;
static int      s_dy = 3;
static uint8_t  s_tint;

void ls_ink_set_tint(uint8_t base) { s_tint = (uint8_t)(base & 7); }
void ls_ink_pulse(bool on) { s_pulse = on; }

static uint8_t tint_nibble(uint8_t n)
{
    const uint8_t c = n & 7, bright = n & 8;
    /* The ground stays the ground; the dim grey of furniture becomes the
       dim tint; every colour takes the tint at its own brightness. */
    if (c == 0) return bright ? s_tint : 0;
    return (uint8_t)(s_tint | bright);
}

uint8_t ls_ink_tinted(uint8_t attr)
{
    if (!s_tint) return attr;
    return TUI_ATTR(tint_nibble(TUI_ATTR_FG(attr)), tint_nibble(TUI_ATTR_BG(attr)));
}

bool ls_ink_begin(tui_rect cells)
{
    s_on = cells.w > 0 && cells.h > 0 && cells.w <= LS_INK_COLS && cells.h <= LS_INK_ROWS;
    s_rect = cells;
    s_symbols = false;
    s_braille = false; s_dy = 3;
    if (!s_on) return false;
    const size_t n = (size_t)cells.w * cells.h;
    memset(s_bits, 0, n);
    memset(s_used, 0, (n + 7) / 8);
    memset(s_reserved, 0, (n + 7) / 8);
    for (int r = 0; r < cells.h; r++) {
        first[r] = cells.w;
        end[r] = 0;
    }
    return true;
}

bool ls_ink_begin_braille(tui_rect cells)
{
    const bool ok = ls_ink_begin(cells);
    s_braille = true; s_dy = 4;
    return ok;
}

void ls_ink_protect_symbols(void) { s_symbols = true; }

void ls_ink_dot(int x, int y, uint8_t attr, uint8_t prio)
{
    if (!s_on || x < 0 || y < 0 || x >= s_rect.w * 2 || y >= s_rect.h * s_dy) return;
    const int col = x / 2, row = y / s_dy;
    const int i = row * s_rect.w + col;
    if (col < first[row]) first[row] = col;
    if (col >= end[row]) end[row] = col + 1;
    const uint8_t old = s_bits[i] ? ink_rank(i) : 0;
    /* Keep trails and range rings out of the winning symbol's silhouette.
       Equal-priority dots still make one continuous stroke. */
    if (s_symbols) {
        if (prio < old && old >= 4) return;
        if (prio > old && prio >= 4) s_bits[i] = 0;
    }
    /* Unicode braille numbers its dots down the left column, then the
       right, and the bottom pair last. */
    static const uint8_t BRAILLE[4][2] = { { 0, 3 }, { 1, 4 }, { 2, 5 }, { 6, 7 } };
    s_bits[i] |= (uint8_t)(1u << (s_braille ? BRAILLE[y % 4][x % 2] : (y % 3) * 2 + (x % 2)));
    const uint8_t bit = (uint8_t)(1u << (i & 7));
    if (!s_pulse) s_used[i >> 3] |= bit;
    if (!s_pulse && prio >= 3) s_reserved[i >> 3] |= bit;
    if (prio >= old) { set_rank(i, prio ? prio : 1); s_attr[i] = attr; }
}

static bool on_dash(int dash, int k)
{
    if (!dash) return true;
    if (dash > 0) return (k / dash) % 2 == 0;
    return k % (-dash) == 0;
}

/* One contiguous, actually rasterized run. Preserve the original Bresenham
   error while marking ownership, so dashed/clipped lines hide exactly their
   own dots. The recorded path has the same endpoints as that board stroke. */
static void trace_run(int ax,int ay,int bx,int by,int error,int count,
                      int dx,int dy,int sx,int sy,uint8_t attr,uint8_t prio)
{
    tui_stroke_hook_fn hook=__atomic_load_n(&tui_stroke_hook,__ATOMIC_ACQUIRE);
    if(!hook || !count) return;
    uint8_t ink=ls_ink_tinted(attr);
    static const uint8_t bits[4][2]={{1,8},{2,16},{4,32},{64,128}};
    bool braille=s_braille || prio<=3;
    int rows=braille?4:3,ty=ay/s_dy*rows+ay%s_dy,uy=by/s_dy*rows+by%s_dy;
    if(!hook(1,NULL,s_rect,2,rows,ax,ty,bx,uy,ink)) return;
    for(int i=0;i<count;i++) {
        int mask=braille?bits[ay%s_dy][ax%2]:1u<<((ay%3)*2+ax%2);
        ty=ay/s_dy*rows+ay%s_dy;
        hook(2,NULL,s_rect,2,rows,ax,ty,mask,braille?0x2800:0xC0,ink);
        int e2=2*error;
        if(e2>=dy) {error+=dy;ax+=sx;}
        if(e2<=dx) {error+=dx;ay+=sy;}
    }
}

void ls_ink_line(int x0, int y0, int x1, int y1, uint8_t attr, uint8_t prio, int dash)
{
    if (!s_on) return;
    /* A line wholly off one side of the canvas draws nothing; long ones
       from far off the pane are clipped to a sane length first. */
    const int w = s_rect.w * 2, h = s_rect.h * s_dy;
    if ((x0 < 0 && x1 < 0) || (y0 < 0 && y1 < 0) || (x0 >= w && x1 >= w) || (y0 >= h && y1 >= h)) return;
    int dx = abs(x1 - x0), dy = -abs(y1 - y0);
    if (dx > 4 * w || -dy > 4 * h) return;
    const int sx = x0 < x1 ? 1 : -1, sy = y0 < y1 ? 1 : -1;
    int err = dx + dy, k = 0, ax=0,ay=0,bx=0,by=0,run_error=0,run_count=0;
    bool trace=__atomic_load_n(&tui_stroke_hook,__ATOMIC_ACQUIRE)!=NULL;
    for (;;) {
        bool drawn=on_dash(dash,k) && x0>=0 && y0>=0 && x0<w && y0<h;
        if (drawn) {
            ls_ink_dot(x0, y0, attr, prio);
            if(trace) {
                if(!run_count) {ax=x0;ay=y0;run_error=err;}
                bx=x0;by=y0;run_count++;
            }
        } else if(run_count) {
            trace_run(ax,ay,bx,by,run_error,run_count,dx,dy,sx,sy,attr,prio);run_count=0;
        }
        k++;
        if (x0 == x1 && y0 == y1) break;
        const int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
    trace_run(ax,ay,bx,by,run_error,run_count,dx,dy,sx,sy,attr,prio);
}

void ls_ink_ellipse(int cx, int cy, int rx, int ry, uint8_t attr, uint8_t prio, int dash)
{
    if (!s_on || rx < 1 || ry < 1) return;
    /* Enough steps that neighbouring dots touch, capped for a ring far
       larger than the pane. */
    int steps = (int)(2.0 * M_PI * (rx > ry ? rx : ry));
    if (steps < 12) steps = 12;
    if (steps > 1200) steps = 1200;
    /* A unit vector turned a step at a time: two multiplies and adds per
       dot instead of a sine and a cosine. Single precision, which is all
       this part has an FPU for. */
    const float c = cosf(6.2831853f / steps), s = sinf(6.2831853f / steps);
    float ux = 0.0f, uy = 1.0f;
    const int w = s_rect.w * 2, h = s_rect.h * s_dy;
    int px = 0x7FFFFFFF, py = 0, k = 0;
    bool previous=false;
    tui_stroke_hook_fn hook=__atomic_load_n(&tui_stroke_hook,__ATOMIC_ACQUIRE);
    for (int i = 0; i < steps; i++) {
        const int x = cx + (int)lrintf(rx * ux);
        const int y = cy - (int)lrintf(ry * uy);
        const float nx = ux * c + uy * s;
        uy = uy * c - ux * s;
        ux = nx;
        if (x == px && y == py) continue;
        bool drawn=on_dash(dash,k) && x>=0 && y>=0 && x<w && y<h;
        if(drawn) {
            ls_ink_dot(x,y,attr,prio);
            if(hook) {
                bool braille=s_braille || prio<=3;int rows=braille?4:3;
                int ax=previous?px:x,ay=previous?py:y;
                int a=ay/s_dy*rows+ay%s_dy,b=y/s_dy*rows+y%s_dy;
                uint8_t ink=ls_ink_tinted(attr);
                if(hook(1,NULL,s_rect,2,rows,ax,a,x,b,ink)) {
                    static const uint8_t bits[4][2]={{1,8},{2,16},{4,32},{64,128}};
                    int mask=braille?bits[y%s_dy][x%2]:1u<<((y%3)*2+x%2);
                    hook(2,NULL,s_rect,2,rows,x,b,mask,braille?0x2800:0xC0,ink);
                    mask=braille?bits[ay%s_dy][ax%2]:1u<<((ay%3)*2+ax%2);
                    hook(2,NULL,s_rect,2,rows,ax,a,mask,braille?0x2800:0xC0,ink);
                }
            }
        }
        previous=drawn;px=x;py=y;
        k++;
    }
}

bool ls_ink_cell_used(int col, int row)
{
    if (!s_on || col < 0 || row < 0 || col >= s_rect.w || row >= s_rect.h) return false;
    const int i = row * s_rect.w + col;
    return (s_used[i >> 3] >> (i & 7)) & 1;
}

void ls_ink_reserve(int x0, int x1, int y)
{
    if (!s_on || y < 0 || y >= s_rect.h) return;
    if (x0 < 0) x0 = 0;
    if (x1 >= s_rect.w) x1 = s_rect.w - 1;
    if (x0 > x1) return;
    if (first[y] > x0) first[y] = x0;
    if (end[y] <= x1) end[y] = x1 + 1;
    for (int i = y*s_rect.w + x0, stop = y*s_rect.w + x1; i <= stop; i++)
        s_reserved[i >> 3] |= 1u << (i & 7);
}

bool ls_ink_reserved(int x0, int x1, int y)
{
    if (!s_on || y < 0 || y >= s_rect.h || x1 < first[y] || x0 >= end[y]) return false;
    if (x0 < first[y]) x0 = first[y];
    if (x1 >= end[y]) x1 = end[y] - 1;
    for (int i = y * s_rect.w + x0, stop = y * s_rect.w + x1; i <= stop; i++)
        if (s_reserved[i >> 3] & (1u << (i & 7))) return true;
    return false;
}

int ls_ink_cell_prio(int col, int row)
{
    if (!s_on || col < 0 || row < 0 || col >= s_rect.w || row >= s_rect.h) return 0;
    const int i = row * s_rect.w + col;
    return s_bits[i] ? ink_rank(i) : 0;
}

static void flush(tui_surface *sf, tui_rect skip, bool cache)
{
    if (!s_on) return;
    for (int r = 0; r < s_rect.h; r++) {
        const int y = s_rect.y + r;
        for (int left = first[r]; left < end[r]; left += 160) {
          const int right = left + 160 < end[r] ? left + 160 : end[r];
          for (int c = left; c < right; c++) {
            const int i = r * s_rect.w + c;
            const uint8_t b = s_bits[i];
            if (!b) continue;
            const int x = s_rect.x + c;
            if (skip.h > 0 && x >= skip.x && x < skip.x + skip.w &&
                y >= skip.y && y < skip.y + skip.h) continue;
            uint16_t glyph=LS_TUI_SEXT(b);
            if (s_braille) glyph = (uint16_t)(0x2800 | b);
            else if(ink_rank(i)<=3) {
                static const uint8_t dots[6]={1,8,2,16,4,32};
                glyph=0x2800;for(int k=0;k<6;k++) if(b&(1u<<k)) glyph|=dots[k];
            }
            uint8_t attr = ls_ink_tinted(s_attr[i]);
            if (cache) sf->back[i] = (tui_cell){ glyph, attr };
            else ls_tui_put_glass(sf, s_rect, x, y, glyph, attr);
          }
        }
    }
}

void ls_ink_flush(tui_surface *sf, tui_rect skip) { flush(sf, skip, false); }
void ls_ink_flush_cache(tui_surface *cache) { flush(cache, (tui_rect){0}, true); }

void ls_ink_text(tui_surface *sf, tui_rect clip, int x, int y, const char *s, int n, uint8_t attr)
{
    attr = ls_ink_tinted(attr);
    /* `n` cells, one byte each (tui_utf8_to_cells), Cyrillic included. */
    for (int i = 0; i < n && s[i]; i++) {
        /* A space is see-through: the cell is left to the picture, which
           also clears anything the canvas put there. */
        ls_tui_put_glass(sf, clip, x + i, y, s[i], attr);
    }
}
