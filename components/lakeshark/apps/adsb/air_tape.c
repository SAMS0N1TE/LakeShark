#include "air_tape.h"
#include "adsb_decode.h"
#include "ls_mem_plain.h"
#include "ls_time.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include <stdio.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#ifdef _WIN32
#include <direct.h>
#define mkdir(p, m) _mkdir(p)
static struct tm *gmtime_r(const time_t *t, struct tm *m) { return gmtime_s(m, t) ? NULL : m; }
#endif

#define RING 1024u
#define TEXT 32768u
#define FLUSH_US 10000000LL
#define CLOCK_MS 60000u

static EXT_RAM_BSS_ATTR struct {
    air_ring_t ring;
    air_frame_t *room;
    char *text;
    size_t n;
    char path[96];
    int64_t t0, flushed;
    uint32_t clock_at;
    bool want, open;             /* want: any task; the rest: the writing task */
    bool feed;                   /* the receive task may put */
    air_tape_status_t st;
} T;

static bool get(const bool *p) { return __atomic_load_n(p, __ATOMIC_ACQUIRE); }
static void set(bool *p, bool v) { __atomic_store_n(p, v, __ATOMIC_RELEASE); }

void air_tape_want(bool on) { if (on) T.st.trouble = NULL; set(&T.want, on); }
void air_tape_status(air_tape_status_t *out)
{
    *out = T.st;
    out->wanted = get(&T.want);
    out->open = get(&T.open);
    out->dropped = T.ring.dropped;
}
void air_tape_put(air_frame_t *f, int64_t now)
{
    if (!get(&T.feed)) return;
    f->ms = now > T.t0 ? (uint32_t)((now - T.t0) / 1000) : 0;
    (void)air_ring_put(&T.ring, f);
}

static bool write_out(void)
{
    if (!T.n) return true;
    FILE *f = fopen(T.path, "ab");
    if (!f) return false;
    bool ok = fwrite(T.text, 1, T.n, f) == T.n;
    if (fclose(f)) ok = false;
    if (ok) { T.st.bytes += (uint32_t)T.n; T.n = 0; }
    return ok;
}
static void clock_line(uint32_t ms)
{
    T.n += (size_t)snprintf(T.text + T.n, TEXT - T.n, "T %lu %lld\n", (unsigned long)ms,
                            ls_time_is_synced() ? (long long)time(NULL) : 0LL);
    T.clock_at = ms;
}
static bool begin(int64_t now)
{
    struct stat s;
    T.st.trouble = "NO MEMORY";
    if (!T.room) T.room = ls_mem_plain(heap_caps_malloc(RING * sizeof(*T.room), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!T.text) T.text = ls_mem_plain(heap_caps_malloc(TEXT, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!T.room || !T.text) return false;
    T.st.trouble = "NO CARD";
    mkdir(LS_ADSB_LOG_DIR, 0775);
    if (stat(LS_ADSB_LOG_DIR, &s)) return false;
    char stamp[24] = "";
    if (ls_time_is_synced()) {
        const time_t t = time(NULL);
        struct tm g;
        if (gmtime_r(&t, &g)) strftime(stamp, sizeof(stamp), "%Y%m%d_%H%M%S", &g);
    }
    /* UTC can repeat after a clock adjustment or a quick stop and start.
       This task is the only log writer. Never append a second time base. */
    for (int i = stamp[0] ? 0 : 1; ; i++) {
        if (i > 999) { T.st.trouble = "LOG NAMES FULL"; return false; }
        if (!stamp[0]) snprintf(T.st.name, sizeof(T.st.name), "air_%03d.log", i);
        else if (!i) snprintf(T.st.name, sizeof(T.st.name), "air_%s.log", stamp);
        else snprintf(T.st.name, sizeof(T.st.name), "air_%s_%03d.log", stamp, i);
        snprintf(T.path, sizeof(T.path), "%s/%s", LS_ADSB_LOG_DIR, T.st.name);
        if (stat(T.path, &s)) {
            if (errno == ENOENT) break;
            T.st.trouble = "CARD READ ERROR";
            return false;
        }
    }
    T.n = (size_t)snprintf(T.text, TEXT, "# air log 1\n");
    T.t0 = T.flushed = now;
    clock_line(0);
    T.st.bytes = T.st.ms = T.st.frames = 0;
    if (!write_out()) return false;
    T.st.trouble = NULL;
    air_ring_init(&T.ring, T.room, RING);
    set(&T.open, true);
    set(&T.feed, true);
    return true;
}
/* What is in the ring, as text; written when it is time or the text is full. */
static bool drain(int64_t now, bool all)
{
    static EXT_RAM_BSS_ATTR air_frame_t f;
    while (air_ring_take(&T.ring, &f)) {
        if (T.n + 2 * LAP_AIR_LINE_MAX > TEXT && !write_out()) return false;
        if (f.ms - T.clock_at >= CLOCK_MS && f.ms > T.clock_at) clock_line(f.ms);
        T.n += (size_t)lap_air_log_line(&f, T.text + T.n, TEXT - T.n);
        T.st.frames++;
    }
    T.st.ms = now > T.t0 ? (uint32_t)((now - T.t0) / 1000) : 0;
    if (!all && now - T.flushed < FLUSH_US && T.n < TEXT * 3 / 4) return true;
    T.flushed = now;
    return write_out();
}
void air_tape_tick(int64_t now, bool last)
{
    const bool want = get(&T.want) && !last;
    if (!get(&T.open)) {
        if (want && !begin(now)) set(&T.want, false);
        return;
    }
    const bool full = T.st.bytes >= AIR_TAPE_BYTES_MAX;
    if (!want || full) set(&T.feed, false);          /* a frame on its way in now is still taken or lost, never half */
    if (!drain(now, !want || full)) {
        set(&T.feed, false);
        T.st.trouble = "CARD FULL OR GONE";
        set(&T.want, false);
        set(&T.open, false);
        return;
    }
    if (want && !full) return;
    set(&T.open, false);
    if (want && full && !begin(now)) set(&T.want, false);
}

/* ---- replay -------------------------------------------------------------- */

#define CHUNK 4096u
#define QUIET_MS 10000u
static EXT_RAM_BSS_ATTR struct {
    FILE *f;
    char *text;
    size_t n, at;
    int64_t zero;                /* when the log's first millisecond was, on our clock */
    int64_t unix0;               /* Unix ms of the log's first millisecond, 0 unknown */
    air_frame_t next;
    bool have;
    uint32_t skip;
    air_replay_status_t st;
} R;

/* The next whole line, in place; NULL at the end. A line without its end is not one. */
static char *line(void)
{
    for (;;) {
        char *e = R.at < R.n ? memchr(R.text + R.at, '\n', R.n - R.at) : NULL;
        if (e) { char *l = R.text + R.at; *e = 0; R.at = (size_t)(e - R.text) + 1; return l; }
        const size_t left = R.n - R.at;
        if (left == CHUNK) { R.at = R.n = 0; R.st.bad++; continue; }     /* no log line is that long */
        memmove(R.text, R.text + R.at, left);
        R.at = 0;
        const size_t got = fread(R.text + left, 1, CHUNK - left, R.f);
        R.n = left + got;
        if (!got) return NULL;
    }
}
static bool take(void)
{
    char *l;
    int64_t u;
    while ((l = line())) {
        air_frame_t f;
        const lap_air_line_t k = lap_air_log_read(l, &f, &u);
        if (k == LAP_AIR_LINE_FRAME) { R.next = f; return R.have = true; }
        if (k == LAP_AIR_LINE_CLOCK && u) R.unix0 = u * 1000 - f.ms;
        if (k == LAP_AIR_LINE_BAD) R.st.bad++;
    }
    return R.have = false;
}
/* The time of the last whole frame or clock line, from the file's end. */
static uint32_t length_of(FILE *f)
{
    uint32_t ms = 0;
    if (fseek(f, 0, SEEK_END)) return 0;
    const long size = ftell(f), from = size > (long)CHUNK ? size - (long)CHUNK : 0;
    if (fseek(f, from, SEEK_SET)) return 0;
    const size_t n = fread(R.text, 1, CHUNK, f);
    char *p = R.text, *e;
    if (from) { p = memchr(R.text, '\n', n); if (!p) return 0; p++; }
    while ((e = memchr(p, '\n', n - (size_t)(p - R.text)))) {
        air_frame_t g;
        *e = 0;
        const lap_air_line_t k = lap_air_log_read(p, &g, NULL);
        if (k == LAP_AIR_LINE_FRAME || k == LAP_AIR_LINE_CLOCK) ms = g.ms;
        p = e + 1;
    }
    return ms;
}
bool air_replay_open(const char *path, int64_t now)
{
    air_replay_close();
    memset(&R.st, 0, sizeof(R.st));
    R.st.failed_until_us = now + 5000000;
    if (!R.text) R.text = ls_mem_plain(heap_caps_malloc(CHUNK, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!R.text || !path || !(R.f = fopen(path, "rb"))) return false;
    const char *base = strrchr(path, '/');
    snprintf(R.st.name, sizeof(R.st.name), "%s", base ? base + 1 : path);
    R.st.all_ms = length_of(R.f);
    R.n = R.at = 0;
    R.unix0 = 0;
    __atomic_store_n(&R.skip, 0, __ATOMIC_RELAXED);
    if (fseek(R.f, 0, SEEK_SET) || !take()) { air_replay_close(); return false; }
    R.zero = now - (int64_t)R.next.ms * 1000;       /* the first frame at once */
    R.st.at_ms = R.next.ms;
    R.st.failed_until_us = 0;
    R.st.open = true;
    return true;
}
int air_replay_next(int64_t now, air_frame_t *f)
{
    if (!R.f) return -1;
    const uint32_t skip = __atomic_exchange_n(&R.skip, 0, __ATOMIC_ACQ_REL);
    if (skip && R.have) {
        const uint32_t to = skip > UINT32_MAX - R.st.at_ms ? UINT32_MAX : R.st.at_ms + skip;
        while (R.have && R.next.ms < to) (void)take();
        R.zero -= (int64_t)skip * 1000;
    }
    if (!R.have) { R.st.ended = true; R.st.at_ms = R.st.all_ms; return -1; }
    int64_t due = R.zero + (int64_t)R.next.ms * 1000;
    if (R.next.ms > R.st.at_ms && R.next.ms - R.st.at_ms > QUIET_MS && due > now + 2000000) {
        const int64_t cut = due - now - 2000000;
        R.zero -= cut; due -= cut;
        R.st.cut_ms += (uint32_t)(cut / 1000);
    }
    if (due > now) return 0;
    *f = R.next;
    R.st.at_ms = R.next.ms;
    R.st.unix_s = R.unix0 ? (R.unix0 + R.next.ms) / 1000 : 0;
    R.st.frames++;
    (void)take();
    return 1;
}
bool air_replay_decode(const air_frame_t *f)
{
    if (f->band == LAP_AIR_BAND_1090)
        return adsb_on_bytes(f->data, f->n, f->level10, f->level10 == LAP_AIR_LEVEL_NONE ? 0 : f->flags & LAP_AIR_F_DBFS ? 2 : 1) == ADSB_FRAME_OK;
    uint8_t wire[48];
    uat_fix_t fix;
    if (!uat_rs_encode(f->data, f->n, wire) || !uat_frame_decode(wire, f->n == 18 ? 30 : 48, &fix, NULL)) return false;
    adsb_decode_on_uat(&fix);
    return true;
}
void air_replay_close(void)
{
    if (R.f) fclose(R.f);
    R.f = NULL;
    R.have = false;
    R.st.open = false;
}
void air_replay_skip(uint32_t ms) { __atomic_store_n(&R.skip, ms, __ATOMIC_RELEASE); }
void air_replay_status(air_replay_status_t *out) { *out = R.st; }
void air_tape_free(void)
{
    if (!get(&T.open)) { heap_caps_free(T.room); heap_caps_free(T.text); T.room = NULL; T.text = NULL; }
    if (!R.f) { heap_caps_free(R.text); R.text = NULL; }
}
