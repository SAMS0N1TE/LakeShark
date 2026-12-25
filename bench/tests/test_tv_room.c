/* LAKE TV on a board short of outside memory: the picture slots
 * (components/lakeshark/board/tv_frames.inc) against a heap that ends early.
 * The first start after a tour of the apps found 3.5 MB free with 1.3 MB in
 * one piece and was refused; the page stayed empty. */
#include "ls_test.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"

#define SLOT_BYTES (576 * 324 * 2)
#define LATER (1200u * 1024u)          /* the decoder needs this much after the start */
static int s_room;                      /* slots the heap still has, beside what the decoder needs */
static void *board_alloc(size_t align, size_t n, unsigned caps)
{
    (void)align; (void)caps;
    if (n != SLOT_BYTES) return calloc(1, n);
    return s_room > 0 ? (s_room--, calloc(1, n)) : NULL;
}
static size_t board_free(unsigned caps) { (void)caps; return s_room * (size_t)SLOT_BYTES + LATER; }
#define heap_caps_aligned_alloc board_alloc
#define heap_caps_get_free_size board_free
static int64_t s_now = 1000000;
#define esp_timer_get_time() (s_now)

#include "tv_lab.h"
static tv_lab_config_t tv_knobs;
static bool ls_tui_video_step(const uint16_t *p) { return p != NULL; }
#pragma GCC diagnostic ignored "-Wunused-function"   /* the board's console reports */
#include "tv_frames.inc"
static void sync_present(uint16_t stamp, unsigned phase, int64_t now) { (void)stamp; (void)phase; (void)now; }

static uint16_t s_half[2][576 * 160];

static void clean(void)
{
    for (int i = 0; i < 10; i++) free(frames[i].pixels);
    memset(frames, 0, sizeof(frames));
    front = frame_serial = 0; frame_ready = false; staging_id = -1; staging_mask = 0; pace_late = 0;
}

/* Ten pictures a second, read at once: how many reach the page. */
static int play(int pictures)
{
    int shown = 0;
    for (int id = 0; id < pictures; id++) {
        for (int i = 0; i < 576 * 160; i++) s_half[0][i] = s_half[1][i] = (uint16_t)(id + 1);
        frame_stage(id, 0, 576, 160, s_half[0]);
        frame_stage(id, 1, 576, 160, s_half[1]);
        s_now += 100000;
        tv_lab_frame_t f;
        if (!tv_lab_frame_acquire(&f)) continue;
        if (f.pixels && f.width == 576 && f.height == 320 && f.pixels[0] == id + 1 && f.pixels[576 * 320 - 1] == id + 1) shown++;
        tv_lab_frame_release(&f);
    }
    return shown;
}

LS_CASE(ten_slots_with_room)
{
    clean(); s_room = 10;
    LS_CHECK(frame_buffers());
    LS_EQ_INT(s_room, 0);
    LS_EQ_INT(play(30), 30);
}

LS_CASE(plays_with_the_slots_it_got)
{
    for (int got = TV_SLOTS_MIN; got < 10; got++) {
        clean(); s_room = got;
        LS_CHECK(frame_buffers());
        LS_EQ_INT(play(30), 30);
        LS_EQ_INT(pace_late, 0);
    }
}

/* The heap could give more slots; then the decoder would have nothing. */
LS_CASE(the_decoder_keeps_its_share)
{
    LS_CHECK(TV_LATER_BYTES >= 10 * (16384 + 64 + 32) + 5 * (384 * 224 * 3 / 2 + 64) + 384 * 224 * 3 / 2);
    clean(); s_room = 7;
    LS_CHECK(frame_buffers());
    LS_EQ_INT(s_room, 0);
    LS_CHECK(board_free(0) >= TV_LATER_BYTES);
    LS_CHECK(frames[6].pixels != NULL && frames[7].pixels == NULL);
}

LS_CASE(a_slot_without_memory_is_never_taken)
{
    clean(); s_room = TV_SLOTS_MIN;
    LS_CHECK(frame_buffers());
    /* Everything it has is busy: the picture is dropped, not written nowhere. */
    for (int i = 0; i < TV_SLOTS_MIN; i++) frames[i].writing = true;
    LS_EQ_INT(play(3), 0);
    LS_EQ_INT(pace_late, 6);
}

LS_CASE(too_little_is_refused_and_the_next_start_goes_on_from_there)
{
    clean(); s_room = TV_SLOTS_MIN - 1;
    LS_CHECK(!frame_buffers());
    s_room = 10;
    LS_CHECK(frame_buffers());
    LS_EQ_INT(s_room, 10 - (10 - (TV_SLOTS_MIN - 1)));
    LS_EQ_INT(play(10), 10);
}

