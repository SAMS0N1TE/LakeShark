/* WARDRIVE's START on a full board: it gets one more block each time it is
   pressed, refuses while a needed one is missing, and a START after a refused
   one never writes to a block that is not there. */
#include "wardrive/wd_core.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "wardrive/wd_feed.h"

/* the feed: nothing heard, no card */
void wd_feed_start(const bool src[WD_KINDS], int pace) { (void)src; (void)pace; }
void wd_feed_stop(void) {}
void wd_feed_pace(int pace) { (void)pace; }
bool wd_feed_has(int kind) { (void)kind; return true; }
bool wd_feed_fix(wd_fix_t *out, uint32_t now) { (void)now; memset(out, 0, sizeof(*out)); return false; }
int wd_feed_poll(wd_obs_t *out, int cap, uint32_t now, unsigned *scans) { (void)out; (void)cap; (void)now; (void)scans; return 0; }
bool wd_feed_spawn(void) { return false; }
bool wd_feed_worker_alive(void) { return false; }
void wd_lock(void) {}
void wd_unlock(void) {}
/* the next `room` asks are granted, the rest refused */
static int room;
void *wd_feed_alloc(size_t bytes) { return room-- > 0 ? calloc(1, bytes) : NULL; }
void wd_feed_free(void *p) { free(p); }
bool wd_feed_card(void) { return false; }
const char *wd_feed_dir(void) { return ""; }
const char *wd_feed_board(void) { return "bench"; }
bool wd_feed_upload(const char *path) { (void)path; return false; }
bool wd_feed_hub(char *out, size_t cap, bool *busy) { (void)out; (void)cap; (void)busy; return false; }

int main(void)
{
    bool src[WD_KINDS];
    for (int k = 0; k < WD_KINDS; k++) src[k] = true;
    uint32_t t = 1000;
    int refused = 0;
    room = 0;
    while (!wd_begin(t, src, false)) {
        assert(!wd_stats()->running && wd_dev_count() == 0);
        assert(++refused < 10);
        room = 1;
        t += 1000;
    }
    assert(refused == 4);                       /* 0, 1, 2 and 3 of the four a drive needs */
    /* the drive runs without the two that only serve the estimated place */
    wd_obs_t o;
    for (int pass = 0; pass < 2; pass++) {
        assert(wd_stats()->running);
        for (int i = 0; i < 300; i++) {
            memset(&o, 0, sizeof(o));
            o.kind = WD_WIFI; o.rssi = -60;
            o.addr[0] = 2; o.addr[4] = (uint8_t)(i >> 8); o.addr[5] = (uint8_t)i;
            assert(wd_note(&o, t) == 1 && wd_note(&o, t + 10) == 0);
            t += 20;
        }
        assert(wd_dev_count() == 300);
        wd_end(t);
        wd_step(t + 10);
        t += 60000;
        room = 100;                             /* room again: the next START has them all */
        if (!pass) assert(wd_begin(t, src, false) && wd_dev_count() == 0);
    }
    puts("wd_begin: ok");
    return 0;
}
