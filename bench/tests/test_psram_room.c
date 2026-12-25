/* Who gives outside memory back when an app is opened, in which order and how
   much, and when the map's catalog copies go and come back. */
#include "ls_test.h"
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include "esp_heap_caps.h"

#define KB 1024u
#define MB (1024u * 1024u)

/* ---- a board with five keepers */
static size_t s_free, s_holds[5], s_apps_want;
static bool s_stuck[5], s_map_open;
static int s_wait[5];
static char s_asked[16];
static size_t board_free(unsigned caps) { (void)caps; return s_free; }
#define heap_caps_get_free_size board_free
/* The keepers below are the board's, not optional ones; Windows' linker also
   mixes up weak functions that are defined in the file that names them. */
#define weak
#pragma GCC diagnostic ignored "-Waddress"
#include "../../components/apps/tui/ls_psram_room.c"
#undef weak
static bool give(int i, int wait_ms)
{
    const size_t n = strlen(s_asked);
    s_asked[n] = "PCGRA"[i]; s_asked[n + 1] = 0;
    s_wait[i] = wait_ms;
    if (s_stuck[i]) return false;
    s_free += s_holds[i]; s_holds[i] = 0;
    return true;
}
bool ls_carto_closed(int ms) { return give(0, ms); }
bool ls_carto_give_back(int ms) { return give(1, ms); }
bool ls_globe_give_back(int ms) { return give(2, ms); }
bool ls_tm_give_back(int ms) { return give(3, ms); }
bool ls_mod_give_back(size_t want, int ms) { s_apps_want = want; return give(4, ms); }
bool ls_carto_in_use(void) { return s_map_open; }
static int s_polls; static bool s_kept;
void ls_globe_poll(bool keep) { s_polls++; s_kept = keep; }

static void board(size_t free_now, size_t pictures, size_t catalogs, size_t globe, size_t rewind)
{
    s_free = free_now;
    s_holds[0] = pictures; s_holds[1] = catalogs; s_holds[2] = globe; s_holds[3] = rewind; s_holds[4] = 0;
    memset(s_stuck, 0, sizeof(s_stuck)); memset(s_wait, 0, sizeof(s_wait));
    s_asked[0] = 0;
}

LS_CASE(with_enough_free_nobody_is_asked)
{
    board(LS_PSRAM_OPEN, 1 * MB, 3 * MB, 2 * MB, 4 * MB);
    ls_psram_open(100);
    LS_CHECK_MSG(!s_asked[0], "asked %s", s_asked);
}

LS_CASE(a_map_that_is_closing_costs_nobody_their_copies)
{
    /* MAP was just left: its pictures alone make the room */
    board(2 * MB + 200 * KB, 8 * MB, 2900 * KB, 1700 * KB, 4 * MB);
    ls_psram_open(100);
    LS_CHECK_MSG(!strcmp(s_asked, "P"), "asked %s", s_asked);
    LS_CHECK(s_wait[0] == 100);
    /* still at it after the wait: the rest are left alone too */
    board(2 * MB, 8 * MB, 2900 * KB, 1700 * KB, 4 * MB);
    s_stuck[0] = true;
    ls_psram_open(100);
    LS_CHECK_MSG(!strcmp(s_asked, "P"), "asked %s", s_asked);
    /* nearly nothing left and it is still at it: the copies go, the radio stays */
    board(660 * KB, 8 * MB, 2900 * KB, 1700 * KB, 4 * MB);
    s_stuck[0] = true;
    ls_psram_open(100);
    LS_CHECK_MSG(!strcmp(s_asked, "PCG") && s_holds[3], "asked %s", s_asked);
}

LS_CASE(the_quickest_back_goes_first_and_only_as_much_as_needed)
{
    board(3 * MB, 0, 2900 * KB, 1700 * KB, 4 * MB);
    ls_psram_open(100);
    LS_CHECK_MSG(!strcmp(s_asked, "PC"), "asked %s", s_asked);
    LS_CHECK(s_holds[2] && s_holds[3]);
    board(660 * KB, 0, 2900 * KB, 1700 * KB, 4 * MB);          /* what HOME was left with on the bench */
    ls_psram_open(100);
    LS_CHECK_MSG(!strcmp(s_asked, "PCG"), "asked %s", s_asked);
    LS_CHECK(s_free >= 5 * MB);
}

LS_CASE(opening_an_app_takes_recorded_radio_only_when_nearly_out)
{
    board(LS_PSRAM_LAST, 0, 0, 0, 4 * MB);
    ls_psram_open(100);
    LS_CHECK_MSG(!strcmp(s_asked, "PCG") && s_holds[3], "asked %s", s_asked);
    board(LS_PSRAM_LAST - 1, 0, 0, 0, 4 * MB);
    ls_psram_open(100);
    LS_CHECK_MSG(!strcmp(s_asked, "PCGAR") && !s_holds[3], "asked %s", s_asked);
}

LS_CASE(an_app_that_names_its_need_gets_everything_until_it_fits)
{
    board(4 * MB, 0, 2900 * KB, 1700 * KB, 4600 * KB);
    LS_CHECK(ls_psram_make_room(10 * MB) >= 10 * MB);
    LS_CHECK_MSG(!strcmp(s_asked, "PCGAR"), "asked %s", s_asked);
    board(6 * MB, 0, 2900 * KB, 1700 * KB, 4600 * KB);
    LS_CHECK(ls_psram_make_room(10 * MB) >= 10 * MB);
    LS_CHECK_MSG(!strcmp(s_asked, "PCG") && s_holds[3], "asked %s", s_asked);   /* the radio stays */
    /* more than there is: all of them once, and the truth comes back */
    board(1 * MB, 0, 1 * MB, 1 * MB, 1 * MB);
    LS_CHECK(ls_psram_make_room(32 * MB) == 4 * MB);
    LS_CHECK_MSG(!strcmp(s_asked, "PCGAR"), "asked %s", s_asked);
}

LS_CASE(closed_apps_go_before_recorded_radio_and_opening_does_not_wait_for_them)
{
    board(1 * MB, 0, 0, 0, 4 * MB);
    s_holds[4] = 5 * MB;
    ls_psram_open(200);                                         /* on the task that draws */
    LS_CHECK_MSG(!strcmp(s_asked, "PCGA") && s_holds[3], "asked %s", s_asked);
    LS_CHECK(s_wait[4] == 200 && s_apps_want == LS_PSRAM_OPEN);
    /* With 2 to 5 MB free it does not ask them at all: 155 ms at each opening, for nothing. */
    board(4 * MB, 0, 0, 0, 4 * MB);
    s_holds[4] = 5 * MB;
    ls_psram_open(200);
    LS_CHECK_MSG(!strchr(s_asked, 'A') && s_holds[4] && s_holds[3], "asked %s", s_asked);
    ls_psram_open(1000);                                        /* a task that has the time */
    LS_CHECK_MSG(strchr(s_asked, 'A') && !s_holds[4] && s_holds[3], "asked %s", s_asked);
    board(1 * MB, 0, 0, 0, 4 * MB);
    s_holds[4] = 5 * MB;
    LS_CHECK(ls_psram_make_room(6 * MB) == 6 * MB);
    LS_CHECK(s_wait[4] >= 1000 && s_apps_want == 6 * MB && s_holds[3]);
}

LS_CASE(slow_workers_hold_the_caller_for_two_seconds_and_a_half_at_most)
{
    board(0, 0, MB, MB, MB);
    memset(s_stuck, 1, sizeof(s_stuck));
    LS_CHECK(ls_psram_make_room(8 * MB) == 0);
    int all = 0;
    for (int i = 1; i < 5; i++) { LS_CHECK(s_wait[i] > 0); all += s_wait[i]; }
    LS_CHECK_MSG(all <= 2500, "%d ms", all);
}

LS_CASE(an_open_map_keeps_the_outlines)
{
    s_polls = 0; s_map_open = true;
    ls_psram_poll();
    LS_CHECK(s_polls == 1 && s_kept);
    /* an app opened in a window beside it */
    board(660 * KB, 0, 0, 1700 * KB, 4 * MB);
    ls_psram_open(100);
    LS_CHECK_MSG(!strcmp(s_asked, "PCAR") && s_holds[2], "asked %s", s_asked);
    s_map_open = false;
    ls_psram_poll();
    LS_CHECK(s_polls == 2 && !s_kept);
}

/* ---- the catalogs' copies (ls_cells_keep.h), on a clock of our own */
static int64_t s_us;
#define esp_timer_get_time() s_us
static int s_card_reads;
static bool s_card_ok = true;
static bool carto_sd_read_at(int fd, uint64_t size, uint64_t offset, void *dst, size_t n, void *bounce, size_t cap)
{
    (void)size; (void)offset; (void)bounce; (void)cap;
    s_card_reads++;
    if (s_card_ok) memset(dst, 0x40 + fd, n);
    return s_card_ok;
}
#include "../../components/apps/tui/ls_cells_keep.h"
static uint8_t *s_us_mem, *s_world_mem;
#define MOST (4u << 20)
static const uint8_t *row(bool owner, bool map) { return keep_rows(&s_world_mem, 5, 300 * KB, MOST, owner, map); }
static void later(uint32_t ms) { s_us += (int64_t)ms * 1000; }
static void fresh(void)
{
    s_us += 1000000000;
    atomic_store(&keep_ask, false); atomic_store(&keep_used_ms, keep_now());
    heap_caps_free(s_us_mem); heap_caps_free(s_world_mem); s_us_mem = s_world_mem = NULL;
    keep_held = false; s_free = 8 * MB; s_card_ok = true; s_card_reads = 0;
}

LS_CASE(a_catalog_goes_a_minute_after_its_last_row_not_before)
{
    fresh();
    LS_CHECK(row(true, true) && s_card_reads == 1);
    later(LS_KEEP_MS - 1);
    LS_CHECK(!keep_due(true, false));
    LS_CHECK(row(true, false) && s_card_reads == 1);            /* looked up: another minute */
    later(LS_KEEP_MS - 1);
    LS_CHECK(!keep_due(true, false));
    later(1);
    LS_CHECK(!keep_due(true, true));                            /* a map is open */
    LS_CHECK(keep_due(true, false));
    LS_CHECK(!keep_due(false, false));                          /* nothing held */
}

LS_CASE(a_catalog_goes_at_once_when_asked_unless_a_map_reads_it)
{
    fresh();
    LS_CHECK(row(true, true) != NULL);
    atomic_store(&keep_ask, true);
    LS_CHECK(!keep_due(true, true) && !atomic_load(&keep_ask));  /* refused, and the caller hears so */
    atomic_store(&keep_ask, true);
    LS_CHECK(keep_due(true, false) && atomic_load(&keep_ask));   /* the caller waits until it is freed */
    keep_free(&s_us_mem, &s_world_mem);
    LS_CHECK(!s_world_mem && !atomic_load(&keep_ask));
}

LS_CASE(memory_given_to_an_app_is_not_taken_straight_back)
{
    fresh();
    (void)row(true, true);
    atomic_store(&keep_ask, true);
    keep_free(&s_us_mem, &s_world_mem);
    LS_CHECK(!row(true, false) && s_card_reads == 1);           /* a stopped download looks something up */
    later(KEEP_HOLD_MS - 1);
    LS_CHECK(!row(true, false));
    LS_CHECK(row(true, true) && s_card_reads == 2);             /* MAP is opened again: at once */
    LS_CHECK(s_world_mem[0] == 0x45 && s_world_mem[300 * KB - 1] == 0x45);
    atomic_store(&keep_ask, true);
    keep_free(&s_us_mem, &s_world_mem);
    later(KEEP_HOLD_MS);
    LS_CHECK(row(true, false) != NULL);
    /* one that only got old is read back by the next lookup */
    keep_free(&s_us_mem, &s_world_mem);
    LS_CHECK(row(true, false) != NULL);
}

LS_CASE(rows_come_from_the_card_when_there_is_no_copy_to_be_had)
{
    fresh();
    LS_CHECK(!row(false, true) && !s_card_reads);               /* not the worker: it never fills */
    s_free = 300 * KB + 1 * MB - 1;
    LS_CHECK(!row(true, true) && !s_card_reads);
    s_free = 300 * KB + LS_PSRAM_OPEN - 1;
    LS_CHECK(!row(true, false) && !s_card_reads);               /* no map open: the next app comes first */
    s_free = 300 * KB + 1 * MB;
    LS_CHECK(row(true, true) != NULL);
    fresh();
    s_card_ok = false;
    LS_CHECK(!row(true, true) && !s_world_mem);
    s_card_ok = true;
    LS_CHECK(!keep_rows(&s_world_mem, 5, MOST + 1, MOST, true, true));     /* too large a file */
    LS_CHECK(!keep_rows(&s_world_mem, -1, 300 * KB, MOST, true, true));    /* no file open */
    LS_CHECK(!keep_rows(&s_world_mem, 5, 0, MOST, true, true));            /* no catalog */
}

LS_CASE(the_clock_may_wrap)
{
    LS_CHECK(!ls_keep_over(10, UINT32_MAX - 10, false));
    LS_CHECK(ls_keep_over(LS_KEEP_MS, 0, false) && !ls_keep_over(LS_KEEP_MS - 1, 0, false) && ls_keep_over(5, 5, true));
    fresh();
    s_us = ((int64_t)UINT32_MAX - 5000) * 1000;
    (void)row(true, true);
    atomic_store(&keep_ask, true);
    keep_free(&s_us_mem, &s_world_mem);
    later(10000);
    LS_CHECK(!row(true, false));
    later(10000);
    LS_CHECK(row(true, false) != NULL);
}
