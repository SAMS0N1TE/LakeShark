/* See take.h. */
#include "take.h"
#include "lakeshark_app.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { RING = 262144, BLOCK = 512, HEAD = 48, LOAD = 16 };     /* pairs; a block of the file; blocks a write */
static struct {
    int16_t *ring, *held;
    uint64_t begin, next;       /* sample numbers in the ring: begin to next */
    uint32_t shift;             /* sample n lies at n + shift: a gap moves the numbers, the ring goes on */
    uint32_t rate, hz, held_rate, held_hz, pairs;
    int id;
    int step, job;              /* 0 idle, 1 folder, 2 header, 3 blocks */
    uint32_t at, seq;
    char path[64];
    uint8_t out[LOAD * (HEAD + BLOCK * 4)];
} k;

void take_start(uint32_t rate, uint32_t hz)
{
    if (!k.ring) k.ring = malloc((size_t)RING * 4);
    k.begin = k.next = k.shift = 0;
    k.rate = rate;
    k.hz = hz;
}
void take_end(void)
{
    free(k.ring);
    free(k.held);
    memset(&k, 0, sizeof(k));
}
static uint32_t place(uint64_t sample) { return ((uint32_t)sample + k.shift) % RING; }     /* RING is a power of two */
int16_t *take_room(int *pairs)
{
    if (!k.ring) return NULL;
    const uint32_t at = place(k.next);
    if ((uint32_t)*pairs > RING - at) *pairs = (int)(RING - at);
    return k.ring + 2 * at;
}
void take_put(int n, uint64_t first)
{
    if (!k.ring || n <= 0) return;
    if (first != k.next) {
        k.shift = place(k.next) - (uint32_t)first;
        k.begin = first;
    }
    k.next = first + (uint64_t)n;
    if (k.next - k.begin > RING) k.begin = k.next - RING;
}
bool take_grab(int64_t first, uint32_t pairs, int id)
{
    if (!k.ring || k.step || !pairs) return false;
    if (first < 0) first = 0;
    if ((uint64_t)first < k.begin) {
        const uint64_t less = k.begin - (uint64_t)first;
        if (less > pairs / 8) return false;             /* a bit of the quiet before it may be missing */
        first = (int64_t)k.begin;
        pairs -= (uint32_t)less;
    }
    if ((uint64_t)first >= k.next) return false;
    if (k.next - (uint64_t)first < pairs) pairs = (uint32_t)(k.next - (uint64_t)first);
    free(k.held);
    k.id = 0;
    k.held = malloc((size_t)pairs * 4);
    if (!k.held) return false;
    const uint32_t at = place((uint64_t)first), room = RING - at, a = pairs < room ? pairs : room;
    memcpy(k.held, k.ring + 2 * at, (size_t)a * 4);
    if (a < pairs) memcpy(k.held + 2 * a, k.ring, (size_t)(pairs - a) * 4);
    k.pairs = pairs;
    k.held_rate = k.rate;
    k.held_hz = k.hz;
    k.id = id;
    return true;
}
int take_id(void) { return k.held ? k.id : 0; }

static void le(uint8_t *p, uint64_t v, int n) { for (int i = 0; i < n; i++, v >>= 8) p[i] = (uint8_t)v; }

bool take_save(const char *name)
{
    if (!k.held || k.step) return false;
    snprintf(k.path, sizeof(k.path), "/sdcard/apps_data/burst/%s", name);
    k.job = lap_sd_mkdir("/sdcard/apps_data/burst");
    if (k.job < 0) return false;
    k.step = 1;
    k.at = k.seq = 0;
    return true;
}
int take_work(void)
{
    if (!k.step) return 0;
    const int r = lap_sd_poll(k.job);
    if (r == LAP_SD_PENDING) return 1;
    if (r < 0 && k.step > 1) { k.step = 0; return r; }  /* a folder that is there already is no fault */
    if (k.step == 1) {
        memset(k.out, 0, 128);
        memcpy(k.out, "LSR2", 4);
        le(k.out + 4, 1, 2); le(k.out + 6, 128, 2); le(k.out + 8, 1, 4);
        le(k.out + 12, k.held_rate, 4); le(k.out + 16, k.held_hz, 8);
        k.job = lap_sd_write(k.path, 0, k.out, 128);
        k.step = 2;
    } else {
        if (k.at >= k.pairs) { k.step = 0; return 2; }
        uint32_t n = 0;
        for (int b = 0; b < LOAD && k.at < k.pairs; b++) {
            const uint32_t m = k.pairs - k.at < BLOCK ? k.pairs - k.at : BLOCK;
            uint8_t *h = k.out + n;
            memset(h, 0, HEAD);
            le(h, m * 4, 4); le(h + 8, (uint64_t)k.at * 1000000u / k.held_rate, 8); le(h + 16, k.held_hz, 8);
            le(h + 24, 0x8000, 2); le(h + 26, 0x8000, 2); le(h + 28, k.seq++, 4); le(h + 40, k.held_rate, 4);
            memcpy(h + HEAD, k.held + 2 * k.at, (size_t)m * 4);
            k.at += m;
            n += HEAD + m * 4;
        }
        k.job = lap_sd_write(k.path, LAP_SD_APPEND, k.out, n);
        k.step = 3;
    }
    if (k.job < 0) { const int e = k.job; k.step = 0; return e; }
    return 1;
}
