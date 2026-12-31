/* The globe's outlines given back and loaded again: the real ls_globe.c on an
   outline file written here, with the heap counted. */
#include "ls_test.h"
#include "ls_psram_room.h"
#include <stdint.h>
#include "esp_timer.h"
static int64_t s_us = 5000000;
#define esp_timer_get_time() s_us
#define LS_TILES_HOST 1
#include "../../components/apps/tui/ls_globe.c"
/* MAP lends the flat picture's buffer; without its worker that is the plain heap. */
static void *s_lent;
void *ls_map_buffer(unsigned slot, size_t bytes) { (void)slot; return s_lent = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM); }
void ls_map_buffer_return(void *old) { heap_caps_free(old); }
void ls_map_buffer_release(unsigned slot) { (void)slot; heap_caps_free(s_lent); s_lent = NULL; }

#define FILE_NAME "test_globe_keep.lso"
static void put32(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> 8 * i); }
static void put16(uint8_t *p, int v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
/* One country, a square of 20 degrees. */
static void outline_gone(void) { remove(FILE_NAME); }
static void outline_file(void)
{
    static bool once;
    if (!once) atexit(outline_gone);
    once = true;
    uint8_t d[20 + 58 + 8 + 5 * 4] = "LSOUT1\0";
    put32(d + 8, 1); put32(d + 12, 1); put32(d + 16, 5);
    uint8_t *r = d + 20;
    memcpy(r, "XX", 2);
    put16(r + 10, -1000); put16(r + 12, -1000); put16(r + 14, 1000); put16(r + 16, 1000);
    put16(r + 22, 1); memcpy(r + 26, "Square", 6);
    put32(r + 58, 0); put32(r + 62, 5);
    static const int xy[5][2] = { { -1000, -1000 }, { 1000, -1000 }, { 1000, 1000 }, { -1000, 1000 }, { -1000, -1000 } };
    for (int i = 0; i < 5; i++) { put16(r + 66 + 4 * i, xy[i][0]); put16(r + 68 + 4 * i, xy[i][1]); }
    FILE *f = fopen(FILE_NAME, "wb");
    LS_CHECK(f && fwrite(d, 1, sizeof(d), f) == sizeof(d));
    if (f) fclose(f);
}
static bool there(void) { char code[8]; return ls_globe_at(0, 0, 0, code) && !strcmp(code, "XX"); }
static int load(void) { s_us += 2100000; return ls_globe_load(FILE_NAME); }     /* the card is looked at every 2 s */
/* The cases run in any order. */
static void fresh(void)
{
    ls_globe_poll(true);                                        /* this thread is the UI */
    (void)ls_globe_give_back(0);
    outline_file();
    LS_CHECK(!ls_globe_has_shapes() && load() == LS_GLOBE_READY && there());
}

LS_CASE(outlines_go_when_asked_and_come_back_whole)
{
    fresh();
    const unsigned held = ls_shim_heap_outstanding();
    for (int i = 0; i < 3; i++) {
        LS_CHECK(ls_globe_give_back(0));
        LS_CHECK(!ls_globe_has_shapes() && !there() && ls_globe_state() == LS_GLOBE_LOADING);
        LS_CHECK_MSG(ls_shim_heap_outstanding() == held - 6, "%u blocks left of %u", ls_shim_heap_outstanding(), held);
        LS_CHECK(ls_globe_give_back(0));                         /* twice is once */
        LS_CHECK(load() == LS_GLOBE_READY && there());
        LS_CHECK(ls_shim_heap_outstanding() == held);
    }
}

LS_CASE(nothing_is_drawn_or_hit_from_outlines_that_are_gone)
{
    static tui_cell back[60 * 30];
    tui_surface sf = { .w = 60, .h = 30, .back = back };
    const tui_rect a = tui_rect_make(0, 0, 60, 30);
    char code[8] = ""; float la, lo;
    fresh();
    ls_globe_target(0, 0, 1);
    for (int i = 0; i < 40; i++) ls_globe_draw(&sf, a, NULL, NULL, NULL, LS_GLOBE_PACKS);
    LS_CHECK(ls_globe_hit(30, 15, code, &la, &lo) == 0 && !strcmp(code, "XX"));
    s_us += 1000;
    LS_CHECK(ls_globe_give_back(0));
    LS_CHECK(ls_globe_hit(30, 15, code, &la, &lo) == -1);
    LS_CHECK(!ls_globe_region("XX", NULL, 0, NULL, NULL));
    for (int m = LS_GLOBE_PACKS; m <= LS_GLOBE_DETAIL; m++) {
        s_us -= 1000;                                           /* before the card is looked at again */
        ls_globe_draw(&sf, a, NULL, NULL, "XX", (ls_globe_mode)m);
        LS_CHECK(!ls_globe_has_shapes());
    }
}

LS_CASE(pack_fill_matches_individual_hits_across_the_meridian)
{
    static tui_cell back[60 * 30];
    tui_surface sf = { .w = 60, .h = 30, .back = back };
    fresh();
    s_b.reg[0].level = 1;
    for (int w = 59; w <= 60; w++) {
        const tui_rect a = tui_rect_make(0, 0, w, 29);
        ls_globe_target(4, w == 59 ? -7 : 7, 2);
        for (int i = 0; i < 40; i++) ls_globe_draw(&sf, a, NULL, NULL, NULL, LS_GLOBE_PACKS);
        LS_CHECK(s_fill_valid && s_cellreg);
        if (!s_cellreg) break;
        int hits[2] = {0};
        for (int y = 0; y < a.h; y++) for (int x = 0; x < w; x++) {
            const bool hit = ls_globe_hit(x, y, NULL, NULL, NULL) == 1;
            LS_CHECK((s_cellreg[y * w + x] == 1) == hit);
            if (hit) hits[x >= w / 2]++;
        }
        LS_CHECK(hits[0] && hits[1] && hits[0] != hits[1]);
    }
    s_b.reg[0].level = 0;
}

LS_CASE(a_minute_unused_is_over_but_not_under_an_open_map)
{
    fresh();
    s_us += (LS_KEEP_MS - 1) * 1000LL;
    ls_globe_poll(false);
    LS_CHECK(ls_globe_has_shapes());
    LS_CHECK(there());                                          /* asked: another minute */
    s_us += (LS_KEEP_MS - 1) * 1000LL;
    ls_globe_poll(false);
    LS_CHECK(ls_globe_has_shapes());
    for (int i = 0; i < 5; i++) { s_us += 50000000; ls_globe_poll(true); }
    LS_CHECK(ls_globe_has_shapes());
    s_us += LS_KEEP_MS * 1000LL;
    ls_globe_poll(false);
    LS_CHECK(!ls_globe_has_shapes());
}

LS_CASE(a_load_nobody_came_back_for_is_freed_too)
{
    fresh();
    LS_CHECK(ls_globe_give_back(0));
    const unsigned held = ls_shim_heap_outstanding();
    /* PACKS starts a load and is left before it is done */
    snprintf(s_path, sizeof(s_path), "%s", FILE_NAME);
    s_check_shapes = false; s_loading = true;
    atomic_store(&s_next_ready, -1);
    LS_CHECK(!ls_globe_give_back(0) && s_loading);               /* running: hands off */
    load_work();
    LS_CHECK(ls_shim_heap_outstanding() == held + 6);
    s_us += LS_KEEP_MS * 1000LL;
    ls_globe_poll(false);
    LS_CHECK(ls_shim_heap_outstanding() == held && !s_loading && !ls_globe_has_shapes());
    LS_CHECK(load() == LS_GLOBE_READY && there());
}

LS_CASE(another_task_only_asks)
{
    fresh();
    s_ui = (TaskHandle_t)(uintptr_t)0x1234;                     /* the UI is somebody else */
    LS_CHECK(!ls_globe_give_back(30));
    LS_CHECK(ls_globe_has_shapes());                            /* not freed under the UI */
    ls_globe_poll(false);                                       /* the UI's next frame does it */
    LS_CHECK(!ls_globe_has_shapes());
}
