#include "ls_psram_room.h"

#include "esp_heap_caps.h"
#include "esp_log.h"

/* Each gives back what it holds, waiting up to wait_ms for its own task to do
   it; false: still held. Weak: not every build has all of them. */
bool ls_carto_closed(int wait_ms) __attribute__((weak));
bool ls_carto_give_back(int wait_ms) __attribute__((weak));
bool ls_globe_give_back(int wait_ms) __attribute__((weak));
bool ls_tm_give_back(int wait_ms) __attribute__((weak));
bool ls_carto_in_use(void) __attribute__((weak));
void ls_globe_poll(bool keep) __attribute__((weak));
/* The closed apps (ls_mod.c): until this much is free. */
bool ls_mod_give_back(size_t bytes, int wait_ms) __attribute__((weak));
static size_t s_want;       /* only the last caller's matters: it is a hint how many may go */
static bool closed_apps(int wait_ms) { return !ls_mod_give_back || ls_mod_give_back(s_want, wait_ms); }

static bool map_open(void) { return ls_carto_in_use && ls_carto_in_use(); }

static size_t room(size_t want, size_t last, int close_ms)
{
    static const struct { bool (*give)(int); int wait_ms; } KEEP[] = {
        { ls_carto_closed, 0 }, { ls_carto_give_back, 250 }, { ls_globe_give_back, 100 },
        { closed_apps, 1500 }, /* about half a second for each app */
        { ls_tm_give_back, 500 },
    };
    enum { GLOBE = 2, APPS = 3, N = sizeof(KEEP) / sizeof(KEEP[0]) };
    const size_t before = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    size_t now = before;
    s_want = want;
    /* The UI task has a moment only, and a look through memory for closed apps takes longer:
       155 ms were lost at every opening and nothing came of it. ls_mod.c looks by itself. */
    const bool hurry = close_ms < 500;
    for (int i = 0; i < N && now < (i == N - 1 || (i == APPS && hurry) ? last : want); i++) {
        if (!KEEP[i].give) continue;
        if (i == GLOBE && map_open()) continue;     /* a map in another window would load them again */
        const int wait_ms = !close_ms || !i || (i == APPS && hurry) ? close_ms : KEEP[i].wait_ms;
        const bool gone = KEEP[i].give(wait_ms);
        now = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
        if (!i && !gone && last < want && now >= last) break;    /* its megabytes are on their way */
    }
    if (now != before) ESP_LOGW("psram", "room: %u KB free, was %u", (unsigned)(now >> 10), (unsigned)(before >> 10));
    return now;
}

size_t ls_psram_make_room(size_t bytes) { return room(bytes, bytes, 500); }
void ls_psram_open(int close_ms) { (void)room(LS_PSRAM_OPEN, LS_PSRAM_LAST, close_ms); }
void ls_psram_ask(bool radio_too)
{
    /* Whoever asks could not get its memory, however much is free: it may be in small pieces. */
    const size_t now = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    if (ls_mod_give_back) (void)ls_mod_give_back(now < LS_PSRAM_OPEN ? LS_PSRAM_OPEN : now + LS_PSRAM_LAST, 0);
    if (radio_too && ls_tm_give_back) (void)ls_tm_give_back(0);
}
void ls_psram_poll(void)
{
    if (ls_globe_poll) ls_globe_poll(map_open());
}
