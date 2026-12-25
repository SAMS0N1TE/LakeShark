"""MAP is open and there is no memory for its picture: others have to give theirs.

Runs make_room() of scr_map.c with the production ls_psram_room.c. On a board with a receiver on
and TIME MACHINE full, MAP asked nobody but itself: 36 tries in two minutes, 1,307,168 bytes free
before and after each, and a black map."""
import unittest

from test_audio_reinit import ROOT, body, run_c

TUI = ROOT / 'components/apps/tui'

SHIM = r'''
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(c, ...) do { if (!(c)) { printf("line %d: ", __LINE__); printf(__VA_ARGS__); puts(""); exit(1); } } while (0)
#define ESP_PLATFORM 1
#define MALLOC_CAP_SPIRAM 0
#define MALLOC_CAP_8BIT 0
#define ESP_LOGW(...) ((void)0)
#define KB 1024u
static size_t s_free, s_apps, s_radio, s_coming;    /* coming: promised, and there after a moment */
static int s_ms, s_waited, s_app_asks, s_radio_asks, s_retries;
static size_t heap_caps_get_free_size(unsigned caps) { (void)caps; return s_free; }
static size_t heap_caps_get_largest_free_block(unsigned caps) { (void)caps; return s_free; }
static int64_t esp_timer_get_time(void) { return (int64_t)s_ms * 1000; }
#define weak
#pragma GCC diagnostic ignored "-Waddress"
#pragma GCC diagnostic ignored "-Wunused-function"
'''

BOARD = r'''
#undef weak
static bool never(int ms) { s_waited += ms; CHECK(0, "a map that is open is asked for its own"); return false; }
bool ls_carto_closed(int ms) { return never(ms); }
bool ls_carto_give_back(int ms) { return never(ms); }
bool ls_globe_give_back(int ms) { return never(ms); }
bool ls_carto_in_use(void) { return true; }
void ls_globe_poll(bool keep) { (void)keep; }
bool ls_mod_give_back(size_t bytes, int ms) {
    s_waited += ms; s_app_asks++;
    CHECK(bytes > s_free, "asked for %zu with %zu free: nobody would go", bytes, s_free);
    s_coming += s_apps; s_apps = 0;
    return false;
}
bool ls_tm_give_back(int ms) {
    s_waited += ms; s_radio_asks++;
    s_coming += s_radio; s_radio = 0;
    return false;
}
static void ls_map_trim(void) {}
static void cells_free(void) {}
static void ls_carto_map_retry(void) { s_retries++; }
static int64_t s_room_us;
static unsigned s_room_tries;
'''

TESTS = r'''
/* MAP draws 20 times a second and calls it at each frame while it is short; its picture takes `need`. */
static int until_drawn(size_t free_now, size_t apps, size_t radio, size_t need) {
    s_free = free_now; s_apps = apps; s_radio = radio; s_coming = 0;
    s_waited = s_app_asks = s_radio_asks = s_retries = 0; s_room_us = 0; s_room_tries = 0; s_ms = 1000;
    for (int ms = 0; ms < 120000; ms += 50, s_ms += 50) {
        if (ms % 500 == 0) { s_free += s_coming; s_coming = 0; }
        if (s_free >= need) return ms;
        make_room(false);
    }
    return -1;
}
int main(void) {
    int ms = until_drawn(1307168, 0, 4608 * KB, 3000 * KB);
    CHECK(ms >= 0, "%u tries, %zu bytes free and still no map: TIME MACHINE has %zu", s_room_tries, s_free, s_radio);
    CHECK(ms <= 5000 && s_radio_asks == 1, "after %d ms, asked %d times", ms, s_radio_asks);
    CHECK(!s_waited, "the page stood still for up to %d ms", s_waited);
    /* closed apps are enough: the recorded radio stays */
    ms = until_drawn(1307168, 3500 * KB, 4608 * KB, 3000 * KB);
    CHECK(ms >= 0 && ms <= 1000 && s_app_asks == 1 && !s_radio_asks && s_radio, "after %d ms", ms);
    /* much is free, in small pieces: they are asked all the same (the board above says so) */
    CHECK(until_drawn(6000 * KB, 0, 4608 * KB, 7000 * KB) >= 0, "it stays black with 6 MB in pieces");
    /* there is none anywhere: it goes on trying, every three seconds, and never holds the page */
    CHECK(until_drawn(1307168, 0, 0, 3000 * KB) < 0 && !s_waited && s_retries >= 38 && s_retries <= 41, "%d tries", s_retries);
    return 0;
}
'''


# The worker's side: a heap of pieces, as a T-Display-P4 had it with FM on, and a picture of 156x150 cells.
HEAP = r'''
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#define CHECK(c, ...) do { if (!(c)) { printf("line %d: ", __LINE__); printf(__VA_ARGS__); puts(""); exit(1); } } while (0)
#define MALLOC_CAP_SPIRAM 0
#define MALLOC_CAP_8BIT 0
#define KB 1024u
#pragma GCC diagnostic ignored "-Wunused-function"
#define PIECES 6
static size_t piece[PIECES], left_of[PIECES];       /* what is free in each */
static struct { char *p; size_t n; int at; } got[32];
static size_t largest(void) { size_t m = 0; for (int i = 0; i < PIECES; i++) if (left_of[i] > m) m = left_of[i]; return m; }
static void *take(size_t n) {
    int b = -1;
    for (int i = 0; i < PIECES; i++) if (left_of[i] >= n && (b < 0 || left_of[i] < left_of[b])) b = i;
    if (b < 0) return NULL;
    for (int k = 0; k < 32; k++) if (!got[k].p) { got[k].p = malloc(1); got[k].n = n; got[k].at = b; left_of[b] -= n; return got[k].p; }
    abort();
}
static void heap_caps_free(void *p) {
    if (!p) return;
    for (int k = 0; k < 32; k++) if (got[k].p == p) { left_of[got[k].at] += got[k].n; free(p); got[k].p = NULL; return; }
    CHECK(0, "freed twice");
}
#define heap_caps_malloc(n, caps) take(n)
#define ls_mem_plain(p) (p)
static int64_t s_us = 1;
static int64_t esp_timer_get_time(void) { return s_us; }
static struct { uint16_t *buf[2]; size_t cap[2]; unsigned front, count; bool valid; } pix;
typedef struct { int cols, rows; void *decoded, *cold; size_t arena; } render_state;
static render_state *shown, state;
static bool carto_memory_failed;
static int s_released;
static void release(render_state *s) { if (!s) return; s_released++; heap_caps_free(s->cold); heap_caps_free(s->decoded); s->cold = s->decoded = NULL; }
/* ls_cartocore_render.h, the lean plan: 1 MB, then the longest piece in steps of 256 KB */
static render_state *create(void) {
    state = (render_state){156, 150, take(1024 * KB), NULL, 0};
    if (!state.decoded) return NULL;
    state.arena = (largest() - 64 * KB) / (256 * KB) * (256 * KB);
    if (state.arena < 768 * KB || !(state.cold = take(state.arena))) { release(&state); s_released--; return NULL; }
    return &state;
}
'''

COMMIT = r'''
static bool commit(render_state *s) {
    @COMMIT@
    CHECK(pix.buf[back] && pix.cap[back] >= need, "it paints into nothing");
    pix.front = back; pix.valid = true;
    return true;
}
static int pictures(size_t long_one, int seconds) {
    for (int i = 0; i < PIECES; i++) left_of[i] = piece[i] = i ? 240 * KB : long_one;
    pix.buf[0] = pix.buf[1] = NULL; pix.cap[0] = pix.cap[1] = 0; pix.valid = false; shown = NULL; s_released = 0;
    int drawn = 0;
    for (int t = 0; t < seconds; t += 2, s_us += 2000000) {
        carto_memory_failed = false;
        (void)pix_make_way((size_t)156 * 2 * 150 * 4 * 2);
        if (!shown) shown = create();
        if (shown && commit(shown)) drawn++;
    }
    return drawn;
}
int main(void) {
    int n = pictures(4600 * KB, 60);            /* the arena ends just under the piece's end */
    CHECK(n >= 28, "%d of 30 pictures, %zu bytes in one piece, the arena has %zu", n, largest(), state.arena);
    CHECK(s_released <= 1 && state.arena >= 2048 * KB, "the arena went %d times and has %zu", s_released, state.arena);
    release(shown); heap_caps_free(pix.buf[0]); heap_caps_free(pix.buf[1]);
    s_us += 60000000;
    n = pictures(2048 * KB, 60);                /* there is no place for both: it does not start over all the time */
    CHECK(s_released <= 7, "the arena went %d times in a minute", s_released);
    return 0;
}
'''


# All of MAP's memory together: the page's lease (ls_map.c), the engine's pictures, create() and the
# worker's own lines around it, all from the source, on a heap that searches the way the board's does.
ALL = r'''
#include <stdarg.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-variable"
#define CHECK(c, ...) do { if (!(c)) { fprintf(stdout, "line %d: ", __LINE__); fprintf(stdout, __VA_ARGS__); puts(""); exit(1); } } while (0)
#define KB 1024u
#define MALLOC_CAP_SPIRAM 1
#define MALLOC_CAP_8BIT 2
#define MALLOC_CAP_INTERNAL 4
#define EXT_RAM_BSS_ATTR
#define PIECES 12
static size_t piece[PIECES], left_of[PIECES];
static struct { char *p; size_t n; int at; } got[48];
static int s_allocs, s_tight;      /* 1: from the first larger tiles on nothing fits, 2, until the small pieces go back */
/* TLSF: a request goes up to its size class (1/32) before the search; 16 bytes of header, 16 to align */
static size_t searched(size_t n) { n += 32; size_t top = 1; while (top * 2 <= n) top *= 2; const size_t step = top / 32 ? top / 32 : 1; return (n + step - 1) / step * step; }
static void *take(size_t n, unsigned caps) {
    int b = -1; s_allocs++;
    if (caps & MALLOC_CAP_INTERNAL) return NULL;
    if (s_tight == 1 && n == 1024 * KB - 64) s_tight = 2;
    if (s_tight == 2) return NULL;
    for (int i = 0; i < PIECES; i++) if (left_of[i] >= searched(n) && (b < 0 || left_of[i] < left_of[b])) b = i;
    if (b < 0) return NULL;
    for (int k = 0; k < 48; k++) if (!got[k].p) { got[k].p = calloc(1, n < 16 * KB ? n : 16 * KB); got[k].n = n + 32; got[k].at = b; left_of[b] -= n + 32; return got[k].p; }
    abort();
}
static void heap_caps_free(void *p) {
    if (!p) return;
    for (int k = 0; k < 48; k++) if (got[k].p == p) { if (s_tight == 2 && got[k].n < 400 * KB) s_tight = 0; left_of[got[k].at] += got[k].n; free(p); got[k].p = NULL; return; }
    CHECK(0, "freed twice");
}
static size_t heap_caps_get_free_size(unsigned c) { if (c & MALLOC_CAP_INTERNAL) return 57975; size_t n = 0; for (int i = 0; i < PIECES; i++) n += left_of[i]; return n; }
static size_t heap_caps_get_largest_free_block(unsigned c) { (void)c; size_t m = 0; for (int i = 0; i < PIECES; i++) if (left_of[i] > m) m = left_of[i];
    size_t top = 1; while (top * 2 <= m) top *= 2; return top < 32 ? m : m / (top / 32) * (top / 32); }
#define heap_caps_malloc(n, caps) take(n, caps)
#define heap_caps_calloc(k, n, caps) take((k) * (n), caps)
#define heap_caps_aligned_alloc(a, n, caps) take(n, caps)
#define ls_mem_plain(p) (p)
static int64_t s_us = 1;
static int64_t esp_timer_get_time(void) { return s_us; }
#define async_field true
#define check_worker() ((void)0)
#define frame_take() true
#define frame_give() ((void)0)
#define vTaskDelay(n) ((void)0)
#define esp_ptr_internal(p) false
#define cells_cover(...) true
static int s_asked, s_ladders, s_ladder_most; static size_t s_giver;      /* what TIME MACHINE would give */
void ls_psram_ask(bool radio) { s_asked++; if (radio) { left_of[1] += s_giver; piece[1] += s_giver; s_giver = 0; } }
/* ls_globe.c in small: the outlines come while there is no picture, in one frame, and go in one when asked */
static void *s_shapes[4]; static int s_loads; static int64_t s_away_until;
static size_t ls_globe_bytes(void) { return s_shapes[0] ? 1546908 : 0; }
static void ls_globe_away(unsigned ms) { s_away_until = ms ? s_us + ms * 1000ll : 0; }
static void shapes_go(void) { for (int i = 0; i < 4; i++) { heap_caps_free(s_shapes[i]); s_shapes[i] = NULL; } }
static void shapes_frame(bool wanted) {
    if (s_us < s_away_until) shapes_go();
    else if (wanted && !s_shapes[0]) {
        static const size_t PART[4] = {518400, 500000, 400000, 128508};
        for (int i = 0; i < 4; i++) if (!(s_shapes[i] = take(PART[i], 1))) { shapes_go(); return; }
        s_loads++;
    }
}
static int note(const char *f, ...) {
    if (!strstr(f, "tries")) return 0;
    s_ladders++;
    if (getenv("LADDERS")) { va_list a; va_start(a, f); vprintf(f, a); va_end(a); }
    return 0;
}
#define printf(...) note(__VA_ARGS__)
typedef struct { int codepoint, a, b; } cc_cell;
typedef struct { int16_t ch; uint8_t attr; } tui_cell;
typedef struct { size_t used, size, peak; } cc_arena;
typedef struct { size_t mark; void *decoded_cache; int colors16, terrain_strength; } cc_renderer;
typedef struct { struct { uint8_t header[16]; } *source; void *cellset; struct { uint8_t *data; } bytes; } cc_ctile;
typedef struct { size_t size, peak; void *data; } cc_decoded_cache;
typedef struct { int terrain_strength, colors16, deferred; void *decoded_cache; } cc_cell_cache;
typedef struct {
    void *memory, *hot_memory, *decoded_memory, *cell_memory, *idle_memory;
    cc_arena idle_arena; cc_cell *cells; cc_arena arena, hot_arena; cc_renderer renderer; cc_ctile map;
    cc_decoded_cache decoded; cc_cell_cache tiles;
    int cols, rows, labels; unsigned z; int64_t left, top; char more[4900];
} render_state;
static struct { bool terrain_on; int terrain_strength; } saved;
static struct { uint16_t *buf[2]; size_t cap[2]; unsigned front, count; bool valid; } pix;
static struct { tui_cell *cells; size_t capacity; } frames[2];
static render_state *shown; static bool map_owned, carto_memory_failed; static atomic_bool carto_lean;
static int s_released, s_failures;
static uint8_t s_header[16] = {0, 0, 0, 0, 0, 0, 0, 0, 7};
static bool open_map(cc_ctile *m) { *m = (cc_ctile){(void *)s_header, s_header, {s_header}}; return true; }
static size_t cc_renderer_hot_bytes(int c, int r) { return (size_t)c * r * 6 + 2308; }
static void cc_arena_init(cc_arena *a, void *p, size_t n) { (void)p; *a = (cc_arena){0, n, 0}; }
static bool cc_renderer_init_split(cc_renderer *r, cc_arena *h, cc_arena *c, int w, int hh, cc_cell *o) { (void)r; (void)h; (void)w; (void)hh; return c->size && o; }
static bool cc_decoded_cache_init(cc_decoded_cache *d, void *p, size_t n) { *d = (cc_decoded_cache){n, 0, p}; return p != NULL; }
static bool cc_cell_cache_init(cc_cell_cache *t, void *p, size_t n) { (void)t; (void)n; return p != NULL; }
static void origin(int c, int r, unsigned z, int64_t *x, int64_t *y) { (void)c; (void)r; (void)z; *x = *y = 0; }
static void carto_failure(const char *a, int b, int c, unsigned d) { s_failures++; (void)a; (void)b; (void)c; (void)d; }
static void carto_hw_sample(render_state *s) { if (s->arena.size) s_released++; }
#define CELL_BYTES (4u*1024u*1024u)
#define CARTO_INTERNAL_KEEP (48u*1024u)
'''
RUN = r'''
#undef printf
static bool commit(render_state *s) {
    @COMMIT@
    pix.front = back; pix.valid = true;
    return true;
}
typedef struct { int cols, rows; unsigned z; bool pixels; } map_request;
static map_request want; static bool status_short, pixels_on;
static uint16_t *s_pic; static int s_pic_w, s_pic_h, view_w, view_h, painted_w, painted_h;
static void picture_release(void) { ls_map_buffer_release(LS_MAP_PICTURE); s_pic = NULL; s_pic_w = s_pic_h = 0; }
/* picture_prepare(): asks, keeps the old one until the new one is there, posts the request */
static void page(void) {
    if (pixels_on && (view_w != s_pic_w || view_h != s_pic_h || !s_pic)) {
        uint16_t *pair = ls_map_buffer(LS_MAP_PICTURE, (size_t)view_w * view_h * 4);
        if (pair) { uint16_t *old = s_pic; s_pic = pair; s_pic_w = view_w; s_pic_h = view_h; ls_map_buffer_return(old); }
    }
    want = (map_request){view_w / 2, view_h / 4, 6, pixels_on};
}
static void worker_map(void) {
    const map_request r = want;
    if (!r.cols) return;
    carto_memory_failed = false;
    @PAGE_WAY@
    if (r.pixels) (void)pix_make_way((size_t)r.cols * 2 * r.rows * 4 * 2);
    const bool grow = false;
    const int before = s_allocs;
    @OPEN@
    if (s_allocs - before > s_ladder_most) s_ladder_most = s_allocs - before;
    bool ok = shown && (!r.pixels || commit(shown));
    if (ok) carto_memory_failed = false;
    if (ok && r.pixels) { painted_w = r.cols * 2; painted_h = r.rows * 4; }
    status_short = !ok && carto_memory_failed;
}
static bool s_stand_in;
static void turn_once(void) { @SERVICE@ page(); if (s_stand_in) shapes_frame(!painted_w && status_short); worker_map(); s_us += 100000; }
/* Seconds until the picture of this view is on the page; -1: never. *silent: how long it waited unsaid. */
static double until_seen(int w, int h, double seconds, double *silent) {
    view_w = w; view_h = h; *silent = 0;
    double unsaid = 0;
    for (double t = 0; t < seconds; t += 0.1) {
        turn_once();
        if (s_pic && s_pic_w == w && s_pic_h == h && painted_w == w && painted_h == h) return t;
        unsaid = status_short || ls_map_buffers_short() ? 0 : unsaid + 0.1;
        if (unsaid > *silent) *silent = unsaid;
    }
    return -1;
}
/* MAP is left: every byte is back, or somebody kept something of a try */
static void leave(const char *when, int k) {
    release(shown); shown = NULL;
    for (int i = 0; i < 2; i++) { heap_caps_free(pix.buf[i]); pix.buf[i] = NULL; pix.cap[i] = 0; }
    heap_caps_free(pix_spare); pix_spare = NULL; pix_spare_cap = 0;
    picture_release(); (void)service_buffers(); shapes_go();
    for (int i = 0; i < PIECES; i++) CHECK(left_of[i] == piece[i], "%s, heap %d: %zu bytes stay behind", when, k, piece[i] - left_of[i]);
}
static void board(const size_t *heap, unsigned n) {
    for (int k = 0; k < 48; k++) if (got[k].p) { free(got[k].p); got[k].p = NULL; }
    for (unsigned i = 0; i < PIECES; i++) left_of[i] = piece[i] = i < n ? heap[i] : 0;
    memset(&pix, 0, sizeof(pix)); memset(&want, 0, sizeof(want)); memset(buffers, 0, sizeof(buffers)); atomic_store(&returned, NULL);
    pix_spare = NULL; pix_spare_cap = 0; pix_short = false; create_own = 0;
    memset(s_shapes, 0, sizeof(s_shapes)); s_loads = 0; s_away_until = 0; s_stand_in = false;
    shown = NULL; map_owned = false; s_pic = NULL; s_pic_w = s_pic_h = painted_w = painted_h = 0; pixels_on = true;
    s_released = s_asked = s_failures = s_ladders = 0; s_giver = 0; status_short = false; s_us += 100000000;
}
/* The referee: is there any way to lay the smallest map into these pieces? Tries them all. */
static bool lay(const size_t *item, int n, size_t *room) {
    if (!n) return true;
    for (int i = 0; i < PIECES; i++) {
        bool same = false;
        for (int k = 0; k < i; k++) same |= room[k] == room[i];
        if (same || room[i] < searched(*item)) continue;
        room[i] -= *item + 32;
        const bool ok = lay(item + 1, n - 1, room);
        room[i] += *item + 32;
        if (ok) return true;
    }
    return false;
}
static int by_size(const void *a, const void *b) { const size_t x = *(const size_t *)a, y = *(const size_t *)b; return x < y ? 1 : x > y ? -1 : 0; }
static bool can(int w, int h, size_t floor) {
    const size_t cells = (size_t)(w / 2) * (h / 4), picture = (size_t)w * h * 2;
    size_t item[] = {768 * KB - 64, 512 * KB - 64, 2 * picture + sizeof(scratch), picture, picture, cells * 12, cells * 6 + 2308, sizeof(render_state), 64 * KB};
    const int n = sizeof(item) / sizeof(item[0]); size_t room[PIECES], sum = floor;
    qsort(item, n, sizeof(item[0]), by_size);
    for (int i = 0; i < n; i++) sum += item[i];
    memcpy(room, left_of, sizeof(room));
    return heap_caps_get_free_size(MALLOC_CAP_SPIRAM) >= sum && lay(item, n, room);
}
static void opens(const char *name, const size_t *heap, unsigned n, int w, int h) {
    double silent;
    board(heap, n);
    CHECK(can(w, h, 512 * KB), "%s: the case itself has no place", name);
    const double t = until_seen(w, h, 8, &silent);
    CHECK(t >= 0, "%s: no map with %zu bytes free, %zu in one piece", name, heap_caps_get_free_size(1), heap_caps_get_largest_free_block(1));
    for (int i = 0; i < 40; i++) { turn_once(); CHECK(!status_short, "%s: short again at picture %d", name, i); }
    if (getenv("SHOW")) printf("%s: %.1f s, arena %zu, tiles %zu, %d ladders\n", name, t, shown->arena.size, shown->decoded.size, s_ladders);
    leave(name, 0);
}
#define OPENS(name, w, h, ...) do { if (getenv("CASE") && strcmp(getenv("CASE"), name)) break; const size_t heap[] = {__VA_ARGS__}; opens(name, heap, sizeof(heap) / sizeof(heap[0]), w, h); } while (0)
int main(int argc, char **argv) {
    double silent, t; (void)argc; (void)argv;
    if (getenv("PLANS") || getenv("HEAPS")) goto heaps;
    /* A T-Display-P4: the page came after the arena. 6,189,352 bytes free, 5,767,168 in one piece */
    OPENS("04:28", 312, 600, 5767168, 140728, 140728, 140728);
    /* judge run 2, 05:59: 4,986,480 free beside page and pictures, 2,555,904 in one piece; the arena took it
       whole and no 258 KB were left for the cells */
    OPENS("cells", 312, 552, 2555904, 1100000, 246000, 246000, 246000, 246000, 246000, 100576, 704512, 352256, 352256);
    /* 06:01: the longest piece is 786,432, just the smallest arena, and an aligned request looks for more */
    OPENS("cold", 312, 552, 786432, 640000, 640000, 500000, 704512, 352256, 352256);
    OPENS("06:05", 312, 552, 4194304, 274179, 274179, 274179, 274179, 704512, 352256, 352256);
    /* A T-Display-P4 after 25 apps, and with the radio off */
    OPENS("25 apps", 312, 600, 6335492, 741756, 194440, 90120);
    OPENS("no radio", 312, 552, 4926464, 741756, 245788, 194440, 184328, 157992, 144252);
    /* an M5 after a tour: 3,869,776 free, 1,703,936 in one piece */
    OPENS("M5", 282, 252, 1703936, 433168, 433168, 433168, 433168, 433168);
    /* an M5 with 2,502,692 free, 1,703,936 in one piece: the plan itself said no */
    OPENS("M5 h", 282, 252, 1703936, 266252, 266252, 266252, 286720, 143360, 143360);
    /* the arena's hole is there again and still too short for it: everything once more in the same order */
    s_tight = 1;
    OPENS("tight", 282, 252, 1703936, 433168, 433168, 433168, 433168, 433168);
    CHECK(getenv("CASE") || (s_tight == 0 && s_ladders == 1), "tight: %d ladders", s_ladders);
    /* and with the outlines in memory, 1,546,908 bytes that a refused MAP had taken from its own next try */
    { const size_t heap[] = {1703936, 433168, 433168, 433168, 433168, 433168};
      board(heap, 6); s_stand_in = true; status_short = true; shapes_frame(true);
      CHECK(s_shapes[0] && !can(282, 252, 512 * KB), "M5 with the outlines: no such case");
      t = until_seen(282, 252, 12, &silent);
      CHECK(t >= 0, "M5 with the outlines: no map, %zu bytes free", heap_caps_get_free_size(1));
      if (getenv("SHOW")) printf("M5 with the outlines: %.1f s, arena %zu, tiles %zu\n", t, shown->arena.size, shown->decoded.size);
      leave("M5 with the outlines", 0); }
    /* no place with or without them: they come back once and stay */
    { const size_t heap[] = {900 * KB, 600 * KB, 600 * KB, 600 * KB}; board(heap, 4); s_stand_in = true; }
    t = until_seen(312, 600, 60, &silent);
    CHECK(t < 0 && s_shapes[0] && s_loads <= 2, "refused for a minute: the outlines were loaded %d times, now %s", s_loads, s_shapes[0] ? "there" : "gone");
    /* turned, the keyboard on, off, and turned back: the old picture stays until the new one is there */
    { const size_t heap[] = {5767168, 140728, 140728, 140728}; board(heap, 4); }
    static const int VIEW[][2] = {{312, 600}, {568, 336}, {312, 420}, {312, 600}, {568, 336}, {312, 600}};
    for (unsigned i = 0; i < 6; i++) {
        s_us += 3000000;
        CHECK(!i || s_pic, "view %u: the old picture is gone", i);
        t = until_seen(VIEW[i][0], VIEW[i][1], 60, &silent);
        CHECK(t >= 0 && t <= 12 && silent <= 1.5, "view %u: %.1f s, unsaid %.1f s", i, t, silent);
    }
    /* another look and back: the engine still has its pictures, the page gave its own back, others took the place */
    pixels_on = false; picture_release();
    for (int i = 0; i < 5; i++) turn_once();
    { void *others[8]; int taken = 0;
      while (heap_caps_get_largest_free_block(1) > 480 * KB && taken < 8) others[taken++] = take(heap_caps_get_largest_free_block(1) - 100 * KB, 1);
      pixels_on = true;
      t = until_seen(312, 600, 60, &silent);
      CHECK(t >= 0 && t <= 12 && silent <= 1.5, "back from another look: %.1f s, unsaid %.1f", t, silent);
      while (taken) heap_caps_free(others[--taken]); }
    /* no place anywhere: it says so, asks, does not look for places all the time, and takes what TIME MACHINE gives */
    { const size_t heap[] = {1400 * KB, 100 * KB, 100 * KB, 100 * KB}; board(heap, 4); }
    t = until_seen(312, 600, 30, &silent);
    CHECK(t < 0 && silent <= 1.5 && s_asked >= 5, "no room: %.1f s unsaid, asked %d times", silent, s_asked);
    CHECK(s_ladders <= 11, "%d times in 30 s for the same memory", s_ladders);
    s_giver = 6000 * KB; s_us += 3000000;
    t = until_seen(312, 600, 30, &silent);
    CHECK(t >= 0 && t <= 10, "TIME MACHINE gave 6 MB and it took %.1f s", t);
heaps:;
    /* the property: whenever the smallest map can be laid into the pieces at all, MAP opens; nothing of a try stays */
    unsigned seed = 1, possible = 0, refused = 0, floor_only = 0, impossible = 0, at_once = 0, turned = 0; int most = 0, found = 0;
    for (int k = 0; k < (getenv("MANY") ? 200000 : 20000); k++) {
        size_t heap[8]; const unsigned n = 3 + k % 6;
        for (unsigned i = 0; i < n; i++) { seed = seed * 1103515245u + 12345u; heap[i] = (size_t)(seed >> 16) % (i ? 1700 : k % 3 ? 3000 : 9000) * KB; }
        board(heap, n);
        const bool yes = can(312, 552, 512 * KB), without_floor = yes || can(312, 552, 0);
        s_ladder_most = 0;
        t = until_seen(312, 552, yes ? 1 : 0.35, &silent);
        for (int i = 0; i < 3; i++) turn_once();
        if (s_ladder_most > most) most = s_ladder_most;
        if (yes && s_ladder_most > found) found = s_ladder_most;
        if (t >= 0 && !s_failures) at_once++;
        if (getenv("PLANS")) { printf("%d %zu %zu\n", k, t >= 0 && !s_released && s_failures == 0 ? shown->arena.size : 0, t >= 0 && !s_released && s_failures == 0 ? shown->decoded.size : 0); continue; }
        if (yes) { possible++; if (t < 0 || status_short) { refused++; if (getenv("LADDERS")) printf("heap %d refused, %d allocations\n", k, s_ladder_most); } }
        else if (without_floor) floor_only++;
        else impossible++;
        if (yes && t >= 0 && k % 4 == 0) {      /* and turned: there is a notice or there is a picture */
            s_us += 3000000; t = until_seen(568, 336, 13, &silent);
            CHECK(silent <= 1.5, "heap %d turned: %.1f s and not a word", k, silent);
            if (t >= 0) turned++;
        }
        leave("left", k);
    }
    if (getenv("PLANS")) return 0;
    if (getenv("SHOW") || refused) printf("%u heaps have a place for the smallest map: %u refused, %u open at the first try, %u of %u turn too; %u only without the 512 KB for the board; %u have none; at most %d allocations in one go, %d where there is a place\n",
        possible, refused, at_once, turned, possible / 4, floor_only, impossible, most, found);
    CHECK(possible >= 5000 && !refused, "MAP refuses %u of %u heaps (%.1f %%) that have a place for it", refused, possible, 100.0 * refused / possible);
    CHECK(most < 500, "%d allocations in one go", most);
    return 0;
}
'''


class MapRoom(unittest.TestCase):
    def test_every_heap_with_a_place_gets_its_map(self):
        worker = (TUI / 'ls_cartocore_map_impl.h').read_text(encoding='utf-8')
        page = (TUI / 'ls_map.c').read_text(encoding='utf-8')
        render = (TUI / 'ls_cartocore_render.h').read_text(encoding='utf-8')
        slots = [x for x in (TUI / 'ls_map.h').read_text(encoding='utf-8').splitlines() if 'LS_MAP_PICTURE' in x][0]
        headroom = [x for x in render.splitlines() if x.startswith('#define CARTO_MAP_HEADROOM')][0]
        lease = page[page.index('typedef struct scratch {'):page.index('/* A map drawn for one given place')]
        create = render[render.index('static size_t create_own;'):render.index('static render_state *create(')]
        create += body(render, 'static render_state *create(')
        commit = worker[worker.index('const unsigned back=pix.front^1;const size_t need'):
                        worker.index('if(!pix_style_set) return false;')]
        opened = worker[worker.index('if(grow || !map_owned || !shown'):worker.index('    bool ok=false;\n    if(shown) {')]
        code = [x for x in worker.splitlines() if x.startswith('static uint16_t *pix_spare;')][0] + '\nstatic bool pix_short;\n'
        for name in ('pix_buffers(', 'pix_make_way(', 'picture_first(', 'pix_drop_old('):
            if 'static bool ' + name in worker:
                code += body(worker, 'static bool ' + name) + '\n'
        if 'static bool carto_place(' in worker:        # before: arithmetic on two numbers, and no second way
            code += worker[worker.index('typedef struct { size_t size; void **to;'):worker.index('/* The page asked later, with')]
        code += body(worker, 'static void page_make_way(')
        run = RUN.replace('@COMMIT@', commit).replace('@OPEN@', opened).replace('@SERVICE@', 'watch_buffers(service_buffers());')
        run = run.replace('@PAGE_WAY@', 'if (map_owned) page_make_way();\n    if (status_short) ls_map_ask_room();')
        run_c(ALL + slots + '\n' + lease + headroom + '\n' +
              (TUI / 'ls_carto_budget.h').read_text(encoding='utf-8') + '\nstatic carto_budget carto_last_budget;\n' +
              body(render, 'static void release(render_state *s)') + '\n' + create + '\n' + code + run)

    def test_the_arena_makes_way_for_the_picture(self):
        worker = (TUI / 'ls_cartocore_map_impl.h').read_text(encoding='utf-8')
        commit = worker[worker.index('const unsigned back=pix.front^1;const size_t need'):
                        worker.index('if(!pix_style_set) return false;')]
        make_way = 'static bool pix_make_way(size_t need) { (void)need; return false; }'     # before there was one
        if 'static bool pix_make_way(' in worker:
            spare = [x for x in worker.splitlines() if x.startswith('static uint16_t *pix_spare;')]
            make_way = ('\n'.join(spare) + '\n' + body(worker, 'static bool pix_buffers(') + '\nstatic bool pix_short;\n' +
                        body(worker, 'static bool pix_make_way('))
        run_c(HEAP + make_way + COMMIT.replace('@COMMIT@', commit))

    def test_others_give_theirs_and_nobody_waits(self):
        map_c = (TUI / 'screens/ext/scr_map.c').read_text(encoding='utf-8')
        room = (TUI / 'ls_psram_room.c').read_text(encoding='utf-8')
        for name in ('ls_psram_room.h', 'esp_heap_caps.h', 'esp_log.h'):
            room = room.replace(f'#include "{name}"', '')
        head = (TUI / 'ls_psram_room.h').read_text(encoding='utf-8')
        run_c(SHIM + head + room + BOARD + body(map_c, 'static void make_room(bool now_please)') + TESTS)


if __name__ == '__main__':
    unittest.main()
