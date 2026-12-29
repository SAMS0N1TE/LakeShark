#include "voice_said.h"

#include "esp_heap_caps.h"

#include <fcntl.h>
#include <string.h>
#include <unistd.h>

#ifndef O_BINARY
#define O_BINARY 0
#endif

#define HEARD   64                      /* sentences remembered as said once */
#define NEW     8
#define NEW_MAX (256 * 1024)            /* samples in memory until the rest, 512 KB */
#define STEP    (16 * 1024)             /* bytes */
#define MAGIC   0x3144534Cu             /* "LSD1" */

typedef struct { uint64_t key; uint32_t samples, used; } place_t;      /* key 0: free */
typedef struct { uint32_t magic, clock, places, max; place_t p[VOICE_SAID_PLACES]; } table_t;
#define DATA 4096                       /* where the first place begins */
_Static_assert(sizeof(table_t) <= DATA, "the table has 4 KB");

static struct {
    int      fd;
    bool     open, tried, changed;
    table_t *t;
    int16_t *pcm;                       /* new sounds, one after the other */
    struct { uint64_t key; int at, n; } fresh[NEW];
    int      count, full;               /* of fresh[], of pcm */
    bool     making;
    int      found, found_new;          /* what voice_said_find() found, or -1 */
} s = { .fd = -1, .found = -1, .found_new = -1 };
static uint32_t s_heard[HEARD];
static unsigned s_heard_at;

static void *psram(size_t n) { return heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); }

static bool move(bool out, uint32_t off, void *buf, size_t n)
{
    if (lseek(s.fd, (off_t)off, SEEK_SET) != (off_t)off) return false;
    for (size_t done = 0; done < n; ) {
        const size_t step = n - done < STEP ? n - done : STEP;
        const ssize_t r = out ? write(s.fd, (uint8_t *)buf + done, step) : read(s.fd, (uint8_t *)buf + done, step);
        if (r <= 0) return false;
        done += (size_t)r;
    }
    return true;
}
static uint32_t place_at(int i) { return DATA + (uint32_t)i * VOICE_SAID_MAX * 2; }

static void shut(void)
{
    if (s.fd >= 0) close(s.fd);
    heap_caps_free(s.t);
    s.t = NULL;
    s.fd = -1;
    s.open = false;
}
/* A file that is damaged or of another build is begun again. */
static bool ready(bool make)
{
    if (s.open) return true;
    if (s.tried && !make) return false;
    s.tried = true;
    if (!(s.t = psram(sizeof(table_t)))) return false;
    s.fd = open(VOICE_SAID_FILE, O_RDWR | O_BINARY);
    if (s.fd >= 0 && move(false, 0, s.t, sizeof(table_t)) && s.t->magic == MAGIC && s.t->places == VOICE_SAID_PLACES && s.t->max == VOICE_SAID_MAX) {
        s.open = true;
        return true;
    }
    if (s.fd >= 0) close(s.fd);
    s.fd = make ? open(VOICE_SAID_FILE, O_RDWR | O_CREAT | O_TRUNC | O_BINARY, 0666) : -1;
    if (s.fd >= 0) {
        memset(s.t, 0, sizeof(table_t));
        s.t->magic = MAGIC;
        s.t->places = VOICE_SAID_PLACES;
        s.t->max = VOICE_SAID_MAX;
        if (move(true, 0, s.t, sizeof(table_t))) return s.open = true;
    }
    shut();
    return false;
}

int voice_said_find(uint64_t key)
{
    s.found = s.found_new = -1;
    for (int i = 0; i < s.count; i++)
        if (s.fresh[i].key == key) { s.found_new = i; return s.fresh[i].n; }
    if (!ready(false)) return 0;
    for (int i = 0; i < VOICE_SAID_PLACES; i++) {
        place_t *p = &s.t->p[i];
        if (p->key != key || !p->samples || p->samples > VOICE_SAID_MAX) continue;
        p->used = ++s.t->clock;
        s.changed = true;
        s.found = i;
        return (int)p->samples;
    }
    return 0;
}
bool voice_said_read(int at, int16_t *pcm, int n)
{
    if (s.found_new >= 0) { memcpy(pcm, s.pcm + s.fresh[s.found_new].at + at, (size_t)n * 2); return true; }
    if (s.found >= 0 && move(false, place_at(s.found) + (uint32_t)at * 2, pcm, (size_t)n * 2)) return true;
    shut();                             /* the card is gone: this one is made again */
    return false;
}

bool voice_said_begin(uint64_t key)
{
    const uint32_t h = (uint32_t)(key ^ key >> 32) | 1u;
    s.making = false;
    bool again = false;
    for (int i = 0; i < HEARD; i++) again |= s_heard[i] == h;
    if (!again) { s_heard[s_heard_at++ % HEARD] = h; return false; }
    if (s.count == NEW || (!s.pcm && !(s.pcm = psram(NEW_MAX * 2)))) return false;
    s.fresh[s.count].key = key;
    s.fresh[s.count].at = s.full;
    s.fresh[s.count].n = 0;
    return s.making = true;
}
void voice_said_add(const int16_t *pcm, int n)
{
    if (!s.making) return;
    const int have = s.fresh[s.count].n;
    if (have + n > VOICE_SAID_MAX || s.full + have + n > NEW_MAX) { s.making = false; return; }
    memcpy(s.pcm + s.full + have, pcm, (size_t)n * 2);
    s.fresh[s.count].n += n;
}
void voice_said_end(bool whole)
{
    if (s.making && whole && s.fresh[s.count].n) s.full += s.fresh[s.count++].n;
    s.making = false;
}

/* The place is free in the file before its sound changes, and taken again only
   after all of it is there: a cut in between costs that one sentence. */
static bool store(int i)
{
    int k = 0;
    for (int j = 1; j < VOICE_SAID_PLACES; j++)
        if (!s.t->p[k].key) break;
        else if (!s.t->p[j].key || s.t->p[j].used < s.t->p[k].used) k = j;
    place_t *p = &s.t->p[k];
    if (p->key) {
        p->key = 0;
        if (!move(true, 0, s.t, sizeof(table_t)) || fsync(s.fd)) return false;
    }
    if (!move(true, place_at(k), s.pcm + s.fresh[i].at, (size_t)s.fresh[i].n * 2) || fsync(s.fd)) return false;
    *p = (place_t){ .key = s.fresh[i].key, .samples = (uint32_t)s.fresh[i].n, .used = ++s.t->clock };
    s.changed = true;
    return true;
}
void voice_said_rest(void)
{
    if (s.count && ready(true))
        for (int i = 0; i < s.count && store(i); i++) { }
    if (s.open && s.changed) (void)move(true, 0, s.t, sizeof(table_t));
    shut();
    heap_caps_free(s.pcm);
    s.pcm = NULL;
    s.count = s.full = 0;
    s.making = s.changed = s.tried = false;
    s.found = s.found_new = -1;
}
