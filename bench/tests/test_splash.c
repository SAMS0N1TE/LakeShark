/* The boot splash: the stripes are the progress, a frame drawn on from the
   last one is the picture drawn afresh, and nothing leaves the glass. */
#include "ls_test.h"
#include "ls_splash.h"
#include "ls_map_ink.h"
#include "esp_timer.h"

#include <stdlib.h>
#include <string.h>

static int g_cols, g_rows, g_cw, g_ch;
static bool g_images = true, g_paper;
static tui_surface g_sf;
static tui_cell g_back[160 * 100], g_front[160 * 100];
static struct { tui_rect at; const uint16_t *src; int w, h; uint32_t serial; } g_img;
static unsigned g_hues;

void ls_tui_geometry(int *c, int *r, int *w, int *h)
{
    if (c) *c = g_cols;
    if (r) *r = g_rows;
    if (w) *w = g_cw;
    if (h) *h = g_ch;
}
bool ls_tui_has_images(void) { return g_images; }
bool ls_tui_pixels_off(void) { return false; }
uint16_t ls_tui_ink565(int c)
{
    static const uint16_t DARK[16] = { [9] = 0xF800, [11] = 0xFFE0, [12] = 0x001F, [15] = 0xFFFF };
    static const uint16_t PAPER[16] = { [0] = 0xFFFF, [9] = 0xF800, [11] = 0xFFE0, [12] = 0x001F, [15] = 0x0000 };
    return (g_paper ? PAPER : DARK)[c & 15];
}
void ls_tui_image(tui_rect at, const uint16_t *src, int w, int h, uint32_t serial)
{
    g_img.at = at; g_img.src = src; g_img.w = w; g_img.h = h; g_img.serial = serial;
}
void ls_tui_put_glass(tui_surface *sf, tui_rect clip, int x, int y, int16_t ch, uint8_t attr)
{
    LS_CHECK(x >= 0 && y >= 0 && x < g_cols && y < g_rows);
    if (ch >= 0x2800) g_hues |= 1u << (TUI_ATTR_FG(attr) & 7);
    tui_put_char(sf, clip, x, y, '*', attr);
}

static void grid(int cols, int rows, int cw, int ch)
{
    ls_splash_end();
    g_cols = cols; g_rows = rows; g_cw = cw; g_ch = ch; g_hues = 0;
    tui_surface_setup(&g_sf, g_back, g_front, cols, rows);
}
static void draw(int frame) { ls_splash_draw(&g_sf, g_cols, g_rows, frame, 93); }
static int count(uint16_t c)
{
    int n = 0;
    for (int i = 0; i < g_img.w * g_img.h; i++) n += g_img.src[i] == c;
    return n;
}

LS_CASE(the_stripes_are_the_progress)
{
    grid(56, 72, 10, 17);
    draw(0);
    LS_EQ_INT(count(0xF800), 0);
    const int letters = count(0xFFFF);
    LS_CHECK(letters > 5000);
    int last = 0;
    for (int f = 1; f <= 93; f++) {
        draw(f);
        const int red = count(0xF800);
        LS_CHECK(red >= last);
        LS_EQ_INT(count(0xFFFF), letters);
        last = red;
    }
    /* All of each stripe at the end, and as much of one colour as another. */
    LS_CHECK(last > 1500);
    LS_EQ_INT(count(0xFFE0), last);
}

LS_CASE(a_frame_drawn_on_is_the_frame_drawn_afresh)
{
    static uint16_t kept[700 * 400];
    grid(123, 33, 10, 17);
    for (int f = 0; f <= 93; f += 7) draw(f);
    draw(60); draw(41);
    const size_t n = (size_t)g_img.w * g_img.h;
    LS_CHECK(n <= sizeof(kept) / 2);
    memcpy(kept, g_img.src, n * 2);
    ls_splash_end();
    LS_CHECK(!g_img.src);
    draw(41);
    LS_CHECK(!memcmp(kept, g_img.src, n * 2));
}

LS_CASE(the_globe_turns_through_every_continent)
{
    grid(56, 72, 10, 17);
    for (int i = 0; i < 30; i++) { draw(50); ls_shim_time_advance(500000); }
    for (int c = TUI_RED; c <= TUI_CYAN; c++) LS_CHECK(g_hues & 1u << c);
}

LS_CASE(it_fits_every_glass)
{
    static const int G[][4] = { { 56, 72, 10, 17 }, { 123, 33, 10, 17 }, { 48, 28, 10, 17 }, { 80, 28, 10, 17 }, { 72, 75, 10, 17 },
        { 128, 42, 10, 17 }, { 37, 47, 15, 26 }, { 82, 21, 15, 26 }, { 32, 18, 15, 26 }, { 160, 80, 7, 13 }, { 60, 16, 8, 14 },
        { 40, 12, 10, 17 }, { 20, 8, 10, 17 }, { 8, 4, 10, 17 }, { 3, 2, 10, 17 } };
    for (unsigned i = 0; i < sizeof(G) / sizeof(G[0]); i++)
        for (int k = 0; k < 4; k++) {
            g_images = k & 1; g_paper = k & 2;
            grid(G[i][0], G[i][1], G[i][2], G[i][3]);
            ls_splash_set_caption("3.6.1-g0123456789ab-dirty");
            ls_splash_set_status(k & 1 ? "BLUETOOTH" : NULL);
            for (int f = -1; f < 96; f += 19) {
                draw(f);
                if (!g_img.src) continue;
                const tui_rect a = g_img.at;
                LS_CHECK(g_images && a.x >= 0 && a.y >= 0 && a.x + a.w <= g_cols && a.y + a.h <= g_rows);
                LS_CHECK(g_img.w == a.w * g_cw && g_img.h == a.h * g_ch);
            }
        }
    g_images = true; g_paper = false;
    ls_splash_end();
    ls_splash_end();
}
