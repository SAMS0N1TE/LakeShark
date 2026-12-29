/* Compare the pixels actually submitted for a pull with an uncached render. */
#include "ls_test.h"
#include "ls_panel.h"
#include "ls_pull.h"
#include "ls_tui.h"
#include <stdlib.h>
#include <string.h>

static uint16_t fb[568 * 1232], scan[568 * 1232], image[71 * 103];
static int width, height, writes, first_row, last_row;
static bool square;

bool ls_tui_is_square(void) { return square; }
bool ls_panel_fb(ls_panel_fb_t *out)
{
    *out = (ls_panel_fb_t){.pixels = fb, .width = width, .height = height};
    return true;
}
void ls_panel_fb_present(void) { memcpy(scan, fb, width * height * sizeof(*fb)); }
void ls_panel_fb_present_rows(int y0, int y1)
{
    LS_CHECK(y0 >= 0 && y1 > y0 && y1 <= height);
    memcpy(scan + y0 * width, fb + y0 * width, (y1 - y0) * width * sizeof(*fb));
    writes++;
    first_row = y0;
    last_row = y1;
}

static void draw_app(tui_surface *sf, tui_rect area, bool updated)
{
    /* Distinct row and column detail, with ordinary text and glass over it. */
    const tui_rect picture = tui_rect_make(1, 2, area.w - 2, area.h - 3);
    if (square) ls_tui_image_ring(picture, image, 71, 103, 3, 9, 0, 0, 1);
    else ls_tui_image(picture, image, 71, 103, 1);
    tui_fill(sf, picture, LS_TUI_IMAGE_CELL, TUI_DEFAULT_ATTR);
    for (int y = picture.y; y < picture.y + picture.h; y++) {
        const int x = picture.x + y % picture.w;
        tui_put_char(sf, picture, x, y, 'A' + y % 26, TUI_ATTR(TUI_WHITE, TUI_BLACK));
        ls_tui_glass(x, y);
    }
    tui_put_str(sf, area, 2, area.y, updated ? "NEW FRAME" : "LAST FRAME", TUI_DEFAULT_ATTR);
}

static void draw_tray(tui_surface *sf, tui_rect pane)
{
    for (int i = 1; i < pane.h; i++) {
        tui_rect line = tui_rect_make(pane.x, pane.y + i, pane.w, 1);
        tui_fill(sf, line, ' ', TUI_DEFAULT_ATTR);
        tui_put_str(sf, line, pane.x + 4, line.y, "LEVEL 7", TUI_ATTR(TUI_YELLOW, TUI_BLACK));
        tui_put_char(sf, line, pane.x + 20, line.y, '0' + i % 10, TUI_ATTR(TUI_GREEN, TUI_BLACK));
    }
}

static void replay(bool fast, int turn, uint16_t *expected)
{
    /* Rest closed, hold and reverse during opening, settle open, reverse
       during closing and settle closed. The last frame updates the app. */
    static const int depth[] = {0, 1, 1, 3, 11, 11, 10, 9, 10, 11, 12, 12,
                               11, 10, 11, 8, 4, 0, 0, 0};
    static const int fractions[] = {0, 2, 2, 4, 4, 8, 6, 2, 4, 6, 0, 0,
                                   8, 2, 4, 6, 8, 4, 0, 0};
    const size_t pixels = (size_t)width * height;
    ls_tui_tray_fast(fast);
    ls_tui_set_corner_radius(square ? 32 : 0);
    ls_tui_set_edge(4, 4);
    ls_tui_set_rotation_cw(turn != 2);
    LS_CHECK(turn ? ls_tui_begin(height, width) : ls_tui_begin(width, height));
    tui_surface *sf = ls_tui_surface();
    int ch, oy;
    ls_tui_geometry(NULL, NULL, NULL, &ch);
    ls_tui_inset(NULL, &oy);
    const tui_rect area = tui_rect_make(0, 1, sf->w, sf->h - 1);
    for (size_t i = 0; i < sizeof(depth) / sizeof(*depth); i++) {
        const bool moving = i != 0 && i != 11 && i < 18;
        const tui_rect pane = tui_rect_make(0, sf->h - 1 - depth[i], sf->w, 1 + depth[i]);
        tui_frame_begin(sf);
        bool frozen = ls_tui_tray_freeze(sf, area, depth, moving);
        LS_EQ_INT(frozen, fast && (moving || i == 11 || i == 18));
        if (!frozen) {
            draw_app(sf, area, i == 19);
            ls_tui_tray_save();
        } else tui_put_str(sf, tui_surface_rect(sf), 2, 0, "STATUS TICK", TUI_DEFAULT_ATTR);
        draw_tray(sf, pane);
        /* Cover both edges and a reversal without losing the stationary hold at 1-2. */
        const int finger = i < 3 ? 120 : i % 3 == 0 ? 0 : i % 3 == 1 ? width - 1 : width / 2;
        ls_tui_slide_rows(pane, fractions[i] * ch / 10, moving ? finger : -1,
                          moving ? (i == 4 || i == 13 ? 17 : 40) : 0, moving, 0, 0);
        ls_tui_tray_note(0);
        writes = 0;
        ls_tui_present();
        LS_CHECK(writes <= 1);
        LS_CHECK(!memcmp(scan, fb, pixels * sizeof(*fb)));
        if (i == 2) LS_EQ_INT(writes, 0);
        if (fast && !turn && moving && writes) {
            const int deepest = depth[i] > depth[i-1] ? depth[i] : depth[i-1];
            const int max_hem = (height * 7 + 30) / 60;
            LS_CHECK(first_row >= oy + (sf->h - deepest - 1) * ch - max_hem);
            LS_EQ_INT(ls_tui_tray_cost().rows, last_row - first_row);
        }
        if (!fast) memcpy(expected + i * pixels, scan, pixels * sizeof(*scan));
        else {
            /* A failure reports the first pixel and the exact motion step. */
            for (size_t p = 0; p < pixels; p++) {
                if (scan[p] == expected[i * pixels + p]) continue;
                fprintf(stderr, "turn %d frame %zu pixel %zu,%zu\n", turn, i, p % width, p / width);
                LS_EQ_INT(scan[p], expected[i * pixels + p]);
                break;
            }
        }
        if (i == 18) LS_CHECK(!memcmp(scan, expected, pixels * sizeof(*scan)));
    }
    LS_CHECK(memcmp(scan, expected, pixels * sizeof(*scan)));
    ls_tui_end();
}

LS_CASE(pull_preserves_panel_pixels_in_both_directions)
{
    for (size_t i = 0; i < sizeof(image) / sizeof(*image); i++)
        image[i] = 1 + ((i * 3697 + i / 71 * 319) & 0x7ffe);
    uint16_t *expected = malloc(20 * sizeof(fb));
    LS_CHECK(expected != NULL);
    for (int i = 0; i < 4; i++) {
        square = i == 0;
        width = square ? 480 : 568;
        height = square ? 480 : 1232;
        int turn = i < 2 ? 0 : i - 1;
        replay(false, turn, expected);
        replay(true, turn, expected);
    }
    free(expected);
}
