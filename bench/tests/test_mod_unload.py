"""Closed apps leave memory when it runs short, and only when nothing points into them.

Runs the production unload, trim and trim_poll (ls_mod.c) and the production pointer scan
(ls_mod_refs.c) on a small board: a heap that really fragments, statics, tasks with stacks. Fourteen
apps are opened, closed, given callbacks, tasks and services and unloaded in a random order for
thousands of rounds, with the undefined-behaviour sanitizer on. After every step each app that still
is pointed at must be in memory, and every other task's block must be untouched."""
import pathlib
import shutil
import subprocess
import tempfile
import unittest

from test_audio_reinit import ROOT, body

SHIM = r'''
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(c, ...) do { if (!(c)) { printf("line %d: ", __LINE__); printf(__VA_ARGS__); puts(""); exit(1); } } while (0)
#define KB 1024u
#define MB (1024u * 1024u)
#define LS_PSRAM_OPEN (5u << 20)
#define LS_PSRAM_LAST (2u << 20)
#define LS_KEEP_MS 60000u
#define pdMS_TO_TICKS(x) (x)
#define pdPASS 1
typedef int BaseType_t;
#define ESP_LOGW(tag, ...) ((void)snprintf(s_log, sizeof s_log, __VA_ARGS__))
static char s_log[256];

/* ---- the heap: first fit over one arena, freed neighbours join */
#define ARENA (10u * MB)     /* what HOME leaves free on a T-Display-P4 */
static _Alignas(16) uint8_t arena[ARENA];
#define MAXB 4000
typedef struct { size_t off, n; bool used; } blk_t;
static blk_t blk[MAXB];
static int nblk;
#include "core/ls_mem_plain.c"
static size_t rnd16(size_t n) { return (n + 15) & ~(size_t)15; }
static void *aalloc(size_t n) {
    n = rnd16(n ? n : 1);
    for (int i = 0; i < nblk; i++) {
        if (blk[i].used || blk[i].n < n) continue;
        if (blk[i].n > n) {
            CHECK(nblk < MAXB, "block table");
            memmove(&blk[i + 2], &blk[i + 1], (size_t)(nblk - i - 1) * sizeof(blk_t));
            blk[i + 1] = (blk_t){blk[i].off + n, blk[i].n - n, false};
            blk[i].n = n;
            nblk++;
        }
        blk[i].used = true;
        memset(arena + blk[i].off, 0, n);
        ls_mem_plain_new(arena + blk[i].off);       /* the heap's hook */
        return arena + blk[i].off;
    }
    return NULL;
}
static int find(const void *p) {
    for (int i = 0; i < nblk; i++) if (arena + blk[i].off == (const uint8_t *)p) return i;
    return -1;
}
static void afree(void *p) {
    if (!p) return;
    int i = find(p);
    CHECK(i >= 0 && blk[i].used, "freed twice or not a block");
    memset(p, 0xE5, blk[i].n);          /* whatever still runs in it reads rubbish */
    blk[i].used = false;
    ls_mem_plain_gone(p);               /* the heap's hook */
    if (i + 1 < nblk && !blk[i + 1].used) { blk[i].n += blk[i + 1].n; memmove(&blk[i + 1], &blk[i + 2], (size_t)(nblk - i - 2) * sizeof(blk_t)); nblk--; }
    if (i && !blk[i - 1].used) { blk[i - 1].n += blk[i].n; memmove(&blk[i], &blk[i + 1], (size_t)(nblk - i - 1) * sizeof(blk_t)); nblk--; }
}
static size_t afree_size(void) { size_t s = 0; for (int i = 0; i < nblk; i++) if (!blk[i].used) s += blk[i].n; return s; }
static size_t alargest(void) { size_t s = 0; for (int i = 0; i < nblk; i++) if (!blk[i].used && blk[i].n > s) s = blk[i].n; return s; }
static int aused(void) { int n = 0; for (int i = 0; i < nblk; i++) n += blk[i].used; return n; }
#define FREE_PSRAM() afree_size()
#define PIECE_PSRAM() alargest()
#define MALLOC_CAP_SPIRAM 0
#define MALLOC_CAP_8BIT 0
#define heap_caps_calloc(n, size, caps) aalloc((n) * (size))
#define heap_caps_free(p) list_free(p)
static void list_free(void *p);
static size_t heap_caps_get_allocated_size(void *p) { int i = find(p); return i < 0 ? 0 : blk[i].n; }

/* ---- the board: its statics, and tasks whose stacks are heap blocks */
#define TASKS 6
#define STACK (6u * KB)
static struct { void *slot[64]; } statics;
static struct { uint8_t *stack; size_t used; } task[TASKS];   /* the live part is at the top */

static uint32_t s_now = 1;
static int64_t esp_timer_get_time(void) { return (int64_t)s_now * 1000; }
static uint32_t now_ms(void) { return s_now; }
static void (*s_tick)(void);
static unsigned s_delays;
static void vTaskDelay(int t) { s_delays++; s_now += (uint32_t)(t > 0 ? t : 1); if (s_tick) s_tick(); }

/* ---- the log's levels as IDF 5.5 keeps them: a small table of the tags' addresses, and what
   somebody set, with a copy of the name. esp_log_level_set() reads the text behind each address. */
#define CONFIG_LOG_TAG_LEVEL_CACHE_BINARY_MIN_HEAP 1
#define CONFIG_LOG_TAG_LEVEL_IMPL_CACHE_SIZE 31
typedef enum { ESP_LOG_NONE, ESP_LOG_ERROR, ESP_LOG_WARN, ESP_LOG_INFO } esp_log_level_t;
#define TAGS CONFIG_LOG_TAG_LEVEL_IMPL_CACHE_SIZE
static struct { const char *tag; uint32_t level, generation; } tag_seen[TAGS];
static unsigned tags_seen, tag_generation, tag_misses;
static struct { char tag[16]; esp_log_level_t level; } tag_set[8];
static int tags_set, log_locks;
static bool log_locked;
static void esp_log_impl_lock(void) { CHECK(!log_locked, "the log's lock is taken twice"); log_locked = true; log_locks++; }
static void esp_log_impl_unlock(void) { CHECK(log_locked, "the log's lock is not taken"); log_locked = false; }
void esp_log_cache_clean(void) { CHECK(log_locked, "without the lock"); tags_seen = tag_generation = 0; }
void esp_log_cache_add(const char *tag, esp_log_level_t level) {
    CHECK(log_locked, "without the lock");
    unsigned at = tags_seen;
    if (at < TAGS) tags_seen++;
    else for (unsigned i = at = 0; i < TAGS; i++) if (tag_seen[i].generation < tag_seen[at].generation) at = i;
    tag_seen[at].tag = tag; tag_seen[at].level = level; tag_seen[at].generation = tag_generation++;
}
static esp_log_level_t log_level_of(const char *tag) {          /* every line that is logged */
    esp_log_level_t level = ESP_LOG_WARN;
    esp_log_impl_lock();
    for (unsigned i = 0; i < tags_seen; i++) if (tag_seen[i].tag == tag) { level = tag_seen[i].level; tag_seen[i].generation = tag_generation++; esp_log_impl_unlock(); return level; }
    tag_misses++;
    for (int i = 0; i < tags_set; i++) if (!strcmp(tag_set[i].tag, tag)) level = tag_set[i].level;
    esp_log_cache_add(tag, level);
    esp_log_impl_unlock();
    return level;
}
static bool freed(const void *p);
static void log_level_put(const char *tag, esp_log_level_t level) {     /* esp_log_level_set() */
    esp_log_impl_lock();
    int k = 0;
    while (k < tags_set && strcmp(tag_set[k].tag, tag)) k++;
    if (k == tags_set) { CHECK(k < 8, "levels"); snprintf(tag_set[tags_set++].tag, 16, "%s", tag); }
    tag_set[k].level = level;
    for (unsigned i = 0; i < tags_seen; i++) {
        CHECK(!freed(tag_seen[i].tag), "the log reads the tag of an app that is gone");
        if (!strcmp(tag_seen[i].tag, tag)) { tag_seen[i].level = level; break; }
    }
    esp_log_impl_unlock();
}

#define N 14
enum { M_UNKNOWN, M_STORED, M_ABSENT, M_LOADED, M_FAILED, M_LINKED, M_LEAVING };
typedef struct { void (*init)(void); bool (*release)(void); } ls_mod_desc_t;
#include "ls_mod_refs.h"
enum { ELF_SEC_TEXT };
enum { SHF_WRITE = 1, SHF_ALLOC = 2 };
typedef struct { uintptr_t addr; size_t size; } esp_elf_sec_t;
typedef struct { uint8_t *psegment; uintptr_t svaddr; esp_elf_sec_t sec[1]; } esp_elf_t;
#define ELF_TEXT ".text"
typedef struct { uint32_t shoff; uint16_t shnum, shstrndx; } elf32_hdr_t;
typedef struct { uint32_t name, flags, addr, offset, size; } elf32_shdr_t;
static struct { uint8_t state; bool resident, fetching; const ls_mod_desc_t *desc; esp_elf_t elf; } mods[N];
static struct { uint32_t used_ms, asked_ms, not_before; uint8_t held; uint32_t loads, unloads, front; uintptr_t holder, value, by; ls_mem_t in; const char *kept; } s_keep[N];
static struct { int m; } s_put = {-1};
static bool s_tv, s_rec, s_ota;
static uint32_t s_quiet = 100000;
bool ls_tv_running(void) { return s_tv; }
bool rec_active(void) { return s_rec; }
bool ls_ota_working(void) { return s_ota; }
uint32_t ls_console_quiet_ms(void) { return s_quiet; }
#define ls_rsel_untrack_in(p, n) ((void)0)
typedef struct { char id[8]; uint32_t size, mem; uint8_t preload; const char *stays; uint32_t elf_size; } info_t;
typedef info_t ls_mod_info_t;
static info_t LS_MODS[N];
static atomic_uint users[N];
#define LS_MOD_COUNT N
#define LS_MOD_SCREEN_COUNT N
static struct { int mod; } LS_MOD_SCREENS[N];
static struct { bool shown, entered; } screens[N];
static atomic_flag s_busy = ATOMIC_FLAG_INIT;
static atomic_int s_wanted;
static unsigned gen = 1;
static void came_or_went(void) { gen++; }
static uint8_t link_stack[3072];
static void ls_lap_link_stack(const void **p, size_t *n) { *p = link_stack; *n = sizeof link_stack; }
static void esp_elf_deinit(esp_elf_t *e) { afree(e->psegment); e->psegment = NULL; }
static bool trim(size_t bytes, size_t piece, uint32_t idle_ms, int only, bool urgent, int wait_ms);
#define xTaskCreate(fn, name, stack, arg, prio, out) (fn(arg), pdPASS)
#define vTaskDelete(x) ((void)0)
#include "ls_mod_refs.c"
static bool freed(const void *p) {
    if ((const uint8_t *)p < arena || (const uint8_t *)p >= arena + ARENA) return false;
    for (int i = 0; i < nblk; i++) if (blk[i].used && (const uint8_t *)p >= arena + blk[i].off && (const uint8_t *)p < arena + blk[i].off + blk[i].n) return false;
    return true;
}

static unsigned s_worlds;
static bool s_worlds_now;               /* a search has its list and reads */
static int s_stale = -1;                /* this table of the search is where an old word of the app leads */
static void **s_stale_at;
static bool no_table;
static int by_at(const void *a, const void *b) { uintptr_t x = ((const ls_mem_t *)a)->at, y = ((const ls_mem_t *)b)->at; return x < y ? -1 : x > y; }
bool ls_mod_world_take(ls_world_t *w, const ls_mem_t *skip, size_t skips) {
    if (no_table) return false;
    memset(w, 0, sizeof *w);
    const size_t cap = (size_t)nblk + 32;
    ls_mem_t *w_area = aalloc(5 * sizeof *w_area), *w_block = aalloc(cap * sizeof *w_block), *w_skip = aalloc((TASKS + skips + 7) * sizeof *w_skip);
    uint8_t *w_plain = aalloc(cap);
    w->area = w_area; w->block = w_block; w->skip = w_skip; w->plain = w_plain;
    w->mark = aalloc(cap); w->todo = aalloc(cap * sizeof *w->todo); w->by = aalloc(cap * sizeof *w->by);
    CHECK(w_area && w_block && w_skip && w_plain && w->mark && w->todo && w->by, "no room for the tables");
    const void *const own[] = {w_area, w_block, w_skip, w_plain, w->mark, w->todo, w->by};
    if (s_stale >= 0 && s_stale < 7) *s_stale_at = (void *)own[s_stale];
    s_worlds++; s_worlds_now = true;
    ls_mem_watch(true);
    w_area[w->areas++] = (ls_mem_t){(uintptr_t)tag_seen, sizeof tag_seen};
    w_area[w->areas++] = (ls_mem_t){(uintptr_t)&statics, sizeof statics};
    w_area[w->areas++] = (ls_mem_t){(uintptr_t)task, sizeof task};
    w_area[w->areas++] = (ls_mem_t){(uintptr_t)mods, sizeof mods};
    w_area[w->areas++] = (ls_mem_t){(uintptr_t)s_keep, sizeof s_keep};
    for (int i = 0; i < nblk; i++) if (blk[i].used) w_block[w->blocks++] = (ls_mem_t){(uintptr_t)(arena + blk[i].off), blk[i].n};
    CHECK(w->blocks <= cap, "blocks");
    if (s_stale >= 7)                   /* the list of what is to go: the block that is none of the above */
        for (size_t i = w->blocks; i-- > 0;) {
            uint8_t *const at = (uint8_t *)w_block[i].at;
            if (ls_mem_is_plain(at)) { *s_stale_at = at + (s_stale == 8 ? 8 : 0); break; }
        }
    for (size_t i = 0; i < w->blocks; i++) w_plain[i] = ls_mem_is_plain((void *)w_block[i].at);
    for (int i = 0; i < TASKS; i++) if (task[i].stack) w_skip[w->skips++] = (ls_mem_t){(uintptr_t)task[i].stack, STACK - task[i].used};
    for (size_t i = 0; i < skips; i++) w_skip[w->skips++] = skip[i];
    for (size_t i = 0; i < 7; i++) w_skip[w->skips++] = (ls_mem_t){(uintptr_t)own[i], blk[find(own[i])].n};
    qsort(w_skip, w->skips, sizeof *w_skip, by_at);
    return true;
}
/* What the search frees is somebody else's next, who may not clear it. */
static void list_free(void *p) {
    const int i = find(p);
    if (i >= 0)
        for (size_t at = 0; at + sizeof(uintptr_t) <= blk[i].n; at += sizeof(uintptr_t))
            for (int m = 0; m < N; m++)
                CHECK(!mods[m].elf.psegment || *(uintptr_t *)((uint8_t *)p + at) != (uintptr_t)mods[m].elf.psegment,
                      "the search left the address of a module in memory it freed");
    afree(p);
}
ls_refs_t ls_mod_world_since(const ls_world_t *w, const ls_mem_t *image, size_t images, ls_refs_result_t *out) {
    memset(out, 0, sizeof *out);
    for (int i = 0; i < nblk; i++) {
        void *at = arena + blk[i].off;
        if (!blk[i].used || !ls_mem_watched(at) || ls_mem_is_plain(at)) continue;
        const ls_refs_t r = ls_mod_refs_in(w, image, images, (ls_mem_t){(uintptr_t)at, blk[i].n}, out);
        if (r != LS_REFS_FREE) return r;
    }
    return LS_REFS_FREE;
}
void ls_mod_world_give(ls_world_t *w) { s_worlds_now = false; const void *const own[] = {w->area, w->block, w->skip, w->mark, w->todo, w->plain, w->by}; for (int i = 0; i < 7; i++) afree((void *)own[i]); memset(w, 0, sizeof *w); }
'''

HARNESS = r'''
/* ---- fourteen apps */
static bool working[N];                 /* what release() answers */
static int asked_release[N], inits[N];
/* Its tables: one it holds, one more behind that. release() gives them back, the next opening makes them again. */
static void tables(int m, bool have) {
    void **const img = (void **)mods[m].elf.psegment, **a = img[4];
    if (have == (a != NULL)) return;
    img[4] = NULL;
    if (!have) { afree(a[7]); afree(a); return; }
    void **b;
    a = aalloc(150000 + (size_t)m * 1000); b = aalloc(4096);
    if (a && b) { img[4] = a; a[7] = b; b[3] = img; } else { afree(a); afree(b); }
}
#define REL(n) static bool rel##n(void) { asked_release[n]++; if (!working[n]) tables(n, false); return !working[n]; } static void ini##n(void) { inits[n]++; }
REL(0) REL(1) REL(2) REL(3) REL(4) REL(5) REL(6) REL(7) REL(8) REL(9) REL(10) REL(11) REL(12) REL(13)
#define D(n) {ini##n, rel##n}
static const ls_mod_desc_t DESC[N] = {D(0), D(1), D(2), D(3), D(4), D(5), D(6), D(7), D(8), D(9), D(10), D(11), D(12), D(13)};
static const uint32_t KBS[N] = {1302, 686, 495, 434, 403, 379, 298, 241, 226, 216, 187, 150, 130, 47};
static size_t s_kept_peak;

static bool load(int m) {
    if (mods[m].state == M_LOADED) return true;
    CHECK(!atomic_flag_test_and_set(&s_busy), "two at a time");
    room_for(m);
    void *file = aalloc(LS_MODS[m].size);
    uint8_t *img = file ? aalloc(LS_MODS[m].mem) : NULL;
    afree(file);
    if (img) {
        mods[m].elf.psegment = img;
        mods[m].elf.sec[ELF_SEC_TEXT].addr = (uintptr_t)img + 1024;
        mods[m].elf.sec[ELF_SEC_TEXT].size = LS_MODS[m].mem / 2;
        s_keep[m].front = 2048 + LS_MODS[m].mem / 2;
        mods[m].desc = &DESC[m];
        s_keep[m].used_ms = now_ms();
        s_keep[m].loads++;
        tables(m, true);
        ((void **)img)[9] = img + 100;                  /* a pointer to itself */
        ((void **)img)[10] = &statics.slot[1];          /* and one to the board */
        /* the linker leaves addresses in its stack */
        ((void **)link_stack)[5] = img + 40;
        mods[m].state = M_LOADED;
    }
    atomic_flag_clear(&s_busy);
    return img != NULL;
}
static void open_app(int m) { screens[m].shown = true; CHECK(load(m), "app %d does not load: %zu free, %zu in one piece", m, afree_size(), alargest()); tables(m, true); screens[m].entered = true; }
static void close_app(int m) { s_keep[m].used_ms = now_ms(); s_keep[m].not_before = now_ms(); s_keep[m].held = 0; s_closed = true; screens[m].shown = screens[m].entered = false; }
static void setup(void) {
    memset(blk, 0, sizeof blk); blk[0] = (blk_t){0, ARENA, false}; nblk = 1;
    memset(&statics, 0, sizeof statics); memset(mods, 0, sizeof mods); memset(s_keep, 0, sizeof s_keep);
    memset(screens, 0, sizeof screens); memset(working, 0, sizeof working); memset(task, 0, sizeof task);
    memset(asked_release, 0, sizeof asked_release); memset(inits, 0, sizeof inits);
    s_put.m = -1; s_tv = s_rec = s_ota = false; s_quiet = 100000; memset(&s_look, 0, sizeof s_look); s_closed = true;
    memset(tag_seen, 0, sizeof tag_seen); memset(tag_set, 0, sizeof tag_set); tags_seen = tag_generation = 0; tags_set = log_locks = 0;
    s_now += 10000; s_tick = NULL; no_table = false; atomic_store(&s_wanted, 0);
    for (int m = 0; m < N; m++) {
        snprintf(LS_MODS[m].id, sizeof LS_MODS[m].id, "app%d", m);
        LS_MODS[m].mem = KBS[m] * KB; LS_MODS[m].size = KBS[m] * KB / 2; LS_MODS[m].stays = NULL;
        LS_MOD_SCREENS[m].mod = m; mods[m].state = M_STORED;
    }
    for (int i = 0; i < TASKS; i++) { task[i].stack = aalloc(STACK); task[i].used = 512; }
}
static void **top(int t, int k) { return (void **)(task[t].stack + STACK - 8 * (size_t)(k + 1)); }
static bool gone(int m) { return mods[m].state == M_STORED; }
static bool unload_one(int m) { s_trimmed = 0; CHECK(trim(0, 0, 0, m, false, 10000), "still looking"); return s_trimmed; }

/* Open all once as on the bench: used to end with 1.3 MB. */
static void every_app_once(void) {
    setup();
    size_t low = ARENA, low_piece = ARENA;
    for (int round = 0; round < 40; round++)
        for (int m = 0; m < N; m++) {
            open_app(m);
            for (int i = 0; i < 30; i++) { s_now += 100; trim_poll(s_now); }
            close_app(m);
            s_now += 100;
            if (afree_size() < low) low = afree_size();
            if (alargest() < low_piece) low_piece = alargest();
        }
    /* On HOME for two minutes. */
    for (int i = 0; i < 1200; i++) { s_now += 100; trim_poll(s_now); }

    CHECK(afree_size() >= LS_PSRAM_OPEN, "HOME after 40 rounds: %zu KB free", afree_size() >> 10);
    CHECK(alargest() >= 2 * MB, "HOME after 40 rounds: %zu KB in one piece", alargest() >> 10);
    CHECK(low >= 2 * MB, "%zu KB at the lowest", low >> 10);
    printf("40 rounds of %d apps: %zu KB free on HOME, %zu KB in one piece, never below %zu and %zu\n", N,
           afree_size() >> 10, alargest() >> 10, low >> 10, low_piece >> 10);
    int left = 0;
    for (int m = 0; m < N; m++) left += !gone(m);
    CHECK(left > 0, "it threw out more than it had to");
    for (int m = 0; m < N; m++) if (!gone(m)) CHECK(unload_one(m), "app %d: %s", m, s_log);
    CHECK(afree_size() == ARENA - TASKS * rnd16(STACK) && aused() == TASKS, "%d blocks are left behind", aused() - TASKS);
}
static void the_one_used_longest_ago_goes_first(void) {
    setup();
    for (int m = 5; m < 9; m++) { open_app(m); close_app(m); s_now += 1000; }
    open_app(5); close_app(5); s_now += 5000;
    size_t given = 0;                                       /* what release() of the four brings */
    for (int m = 5; m < 9; m++) given += rnd16(150000 + (size_t)m * 1000) + 4096;
    trim(afree_size() + given + 1, 0, 0, -1, false, 1000);
    CHECK(gone(6) && !gone(5) && !gone(7) && !gone(8), "wrong one: %s", s_log);
}
static void what_is_pointed_at_stays(void) {
    setup();
    for (int where = 0; where < 5; where++) {
        for (int m = 5; m < 7; m++) if (gone(m)) { open_app(m); close_app(m); }
        s_now += 100000;
        uint8_t *img = mods[5].elf.psegment;
        void **heap = NULL, **deep = NULL;
        if (where == 0) statics.slot[20] = img + 1001 * 8 + 2;        /* a callback; functions lie on even addresses */
        if (where == 1) *top(2, 9) = img + 64;                        /* a return address in a sleeping task */
        if (where == 2) { heap = aalloc(64); statics.slot[3] = heap; heap[2] = img + LS_MODS[5].mem - 1; }
        if (where == 3) { heap = aalloc(64); deep = aalloc(64); statics.slot[3] = heap; heap[1] = deep; deep[7] = img; }
        if (where == 4) { heap = aalloc(64); heap[2] = img + 8; }     /* a block nobody seems to hold */
        const int inits_before = inits[5];
        CHECK(!unload_one(5) && mods[5].state == M_LOADED, "case %d was taken out", where);
        CHECK(inits[5] == inits_before + 1, "it was not started again");
        CHECK(!strncmp(s_log, "app5 stays: ", 12) && s_keep[5].holder, "%s", s_log);
        CHECK(unload_one(6), "the other one stays too: %s", s_log);
        statics.slot[20] = statics.slot[3] = NULL; *top(2, 9) = NULL;
        afree(heap); afree(deep);
        CHECK(unload_one(5), "case %d stays for good: %s", where, s_log);
    }
    /* below the live part of a stack, in the link stack: old and meaningless */
    open_app(5); close_app(5);
    *(void **)(task[1].stack + 256) = mods[5].elf.psegment;
    CHECK(unload_one(5), "%s", s_log);
}
/* Samples and pictures are full of words that look like addresses in the app: they must not
   keep it. One real pointer anywhere else must, also in a block at a place where samples were. */
static uint32_t seed = 12345;
static uint32_t rnd(uint32_t n) { seed = seed * 1103515245u + 12345u; return (seed >> 8) % n; }
static void samples(void **p, size_t n, int m) { for (size_t i = 0; i < n / sizeof *p; i++) p[i] = mods[m].elf.psegment + (rnd(LS_MODS[m].mem) & ~1u); }
/* An evening of pictures and buffers, each at another address: the last one is still taken down. */
static void freed_blocks_leave_room_for_new_ones(void) {
    setup();
    const unsigned missed = ls_mem_plain_missed();
    for (int i = 0; i < 4000; i++) {
        void *gap = aalloc(16 + 16 * rnd(2000)), *b = ls_mem_plain(aalloc(48));
        CHECK(b && ls_mem_is_plain(b), "block %d was not taken down", i);
        afree(b); afree(gap);
        CHECK(!ls_mem_is_plain(b), "block %d is free and still counts", i);
    }
    CHECK(ls_mem_plain_missed() == missed, "%u not taken down", ls_mem_plain_missed() - missed);
}
static void samples_keep_nothing_and_pointers_do(void) {
    setup();
    static const char *const WHERE[] = {"a static", "a block", "a block behind a block", "a stack", "a block nobody has", "where samples were"};
    for (int where = -1; where < 6; where++) {
        open_app(4); close_app(4);
        void **ring = ls_mem_plain(aalloc(600 * KB)), **pic = ls_mem_plain(aalloc(80 * KB)), **lost = ls_mem_plain(aalloc(8 * KB));
        statics.slot[10] = ring; statics.slot[11] = pic;
        samples(ring, 600 * KB, 4); samples(pic, 80 * KB, 4); samples(lost, 8 * KB, 4);
        uint8_t *const at = mods[4].elf.psegment + 2 * rnd(LS_MODS[4].mem / 2);
        void **b = NULL, **c = NULL;
        if (where == 0) statics.slot[30] = at;
        if (where == 1 || where == 2) { b = aalloc(200); statics.slot[30] = b; }
        if (where == 1) b[9] = at;
        if (where == 2) { c = aalloc(3000); b[24] = c; c[300] = at; }
        if (where == 3) *top(3, 20) = at;
        if (where == 4) { b = aalloc(5000); b[rnd(600)] = at; }
        if (where == 5) { afree(pic); pic = aalloc(80 * KB); CHECK((void *)pic == statics.slot[11], "not the same place"); pic[777] = at; }
        s_now += 300000;
        const bool went = unload_one(4);
        CHECK(went == (where < 0), "%s: %s", where < 0 ? "only samples" : WHERE[where], s_log);
        if (!went && where == 1) CHECK(s_keep[4].in.at == (uintptr_t)b && s_keep[4].by == (uintptr_t)&statics.slot[30] && s_keep[4].holder == (uintptr_t)&b[9], "the wrong holder is named");
        statics.slot[30] = NULL; *top(3, 20) = NULL;
        afree(b); afree(c); afree(ring); afree(pic); afree(lost);
        statics.slot[10] = statics.slot[11] = NULL;
        s_now += 300000;
        CHECK(gone(4) || unload_one(4), "%s", s_log);
    }
    /* the same samples in a block nobody named: it stays, nothing breaks */
    open_app(4); close_app(4);
    void **ring = aalloc(600 * KB);
    statics.slot[10] = ring; samples(ring, 600 * KB, 4);
    CHECK(!unload_one(4), "it went with 75000 words that look like pointers");
    /* and odd addresses in its code are nobody's */
    for (size_t i = 0; i < 600 * KB / sizeof *ring; i++) ring[i] = mods[4].elf.psegment + 1024 + 2 * rnd(LS_MODS[4].mem / 4) + 1;
    s_now += 300000;
    CHECK(unload_one(4), "%s", s_log);
    afree(ring);
}
/* A table that grows while memory is read: its new place was not in the list. */
static void **s_old, **s_new;
static int s_move_at;
static void moves(void) {
    if (--s_move_at) return;
    s_new = aalloc(4096); memcpy(s_new, s_old, 4096); statics.slot[30] = NULL; statics.slot[31] = s_new; afree(s_old); s_old = NULL;
}
static void a_table_that_moves_meanwhile(void) {
    int moved = 0;
    for (int at = 1; at < 120; at++) {
        setup();
        open_app(4); close_app(4);
        void *early = aalloc(4096), **big = aalloc(3 * MB);   /* the new place lies before what is read last */
        statics.slot[40] = big;
        s_old = aalloc(4096); s_old[100] = mods[4].elf.psegment + 640; statics.slot[30] = s_old; s_new = NULL;
        afree(early);
        s_move_at = at; s_tick = moves;
        const bool went = unload_one(4);
        s_tick = NULL;
        CHECK(!went, "move at tick %d: it went with a pointer to it", at);
        moved += s_new != NULL;
    }
    CHECK(moved > 60, "only %d moved", moved);
}
/* The search stands in nobody's way: small slices with a pause after each, not while something
   else runs, and not again and again for nothing. */
static void it_stays_out_of_the_way(void) {
    setup();
    void **hog = aalloc(4 * MB); statics.slot[12] = hog;
    int n = 0;
    while (n < 8 && afree_size() > LS_PSRAM_OPEN - MB) { const int m = 2 + n++; open_app(m); hog[4 * MB / sizeof *hog - 1 - (size_t)m] = mods[m].elf.psegment + 64; close_app(m); }
    CHECK(afree_size() < LS_PSRAM_OPEN && n > 1, "the case is not there");
    for (int busy = 0; busy < 5; busy++) {          /* memory is short all the time */
        s_worlds = 0;
        s_tv = busy == 0; s_rec = busy == 1; s_ota = busy == 2; s_put.m = busy == 3 ? 1 : -1; s_quiet = busy == 4 ? 1500 : 100000;
        for (int i = 0; i < 3000; i++) { s_now += 200; trim_poll(s_now); }
        CHECK(!s_worlds, "case %d: it read memory", busy);
    }
    s_quiet = 100000;
    s_delays = 0;
    for (int i = 0; i < 100 && !s_look.kb; i++) { s_now += 1000; trim_poll(s_now); }
    CHECK(s_worlds == 1 && s_look.apps == n && !s_look.went, "%u searches for %d apps", s_worlds, s_look.apps);
    CHECK(s_look.kb > 3 * KB && s_look.kb <= s_look.slices * 32 + 32 && s_delays >= s_look.slices, "%u KB in %u slices", s_look.kb, s_look.slices);
    printf("%d held apps: one search, %u KB in %u slices, a pause after each\n", n, s_look.kb, s_look.slices);
    s_worlds = 0;
    for (int i = 0; i < 3600; i++) { s_now += 1000; trim_poll(s_now); }
    CHECK(s_worlds && s_worlds <= 4, "%u searches in an hour for nothing", s_worlds);
    s_worlds = 0;
    open_app(12); close_app(12); s_now += 61000;
    for (int i = 0; i < 60; i++) { s_now += 1000; trim_poll(s_now); }
    CHECK(gone(12), "what was closed since stays: %s", s_log);
}
static void starts_tv(void) { static int k; if (++k % 9 == 0) s_tv = true; }
static void tv_starts_during_a_search(void) {
    setup();
    void **hog = aalloc(4 * MB); statics.slot[12] = hog;
    for (int m = 2; m < 5; m++) { open_app(m); close_app(m); }
    s_now += 100000;
    s_tick = starts_tv;
    trim(ARENA, 0, 0, -1, false, 1000);
    s_tick = NULL;
    CHECK(s_tv && s_look.kb < 1000 && mods[2].state == M_LOADED && mods[3].state == M_LOADED && mods[4].state == M_LOADED, "%u KB read", s_look.kb);
    CHECK(inits[2] == 1 && inits[3] == 1 && inits[4] == 1, "not started again");
    s_tv = false; s_now += 300000;
    trim(ARENA, 0, 0, -1, false, 1000);
    CHECK(gone(2) && gone(3) && gone(4), "%s", s_log);
}
static void a_block_somebody_else_has_is_not_freed(void) {
    setup();
    open_app(3); close_app(3);
    void **shared = aalloc(64), **theirs = aalloc(64);
    statics.slot[8] = shared; shared[1] = theirs;
    ((void **)mods[3].elf.psegment)[30] = shared;
    ((void **)mods[3].elf.psegment)[31] = theirs;
    void **lost = aalloc(64), **far = aalloc(64);           /* one nobody is seen to hold has the other */
    lost[1] = far;
    ((void **)mods[3].elf.psegment)[32] = far;
    s_now += 100000;
    CHECK(unload_one(3), "%s", s_log);
    CHECK(find(far) >= 0 && blk[find(far)].used, "it took a block with it that may be another's");
    CHECK(find(shared) >= 0 && blk[find(shared)].used && blk[find(theirs)].used, "it took another's block with it");
    CHECK(aused() == TASKS + 4, "%d blocks", aused());
}
/* A task that still waits in a lock of the app: the kernel has its record in the lock's list, and in
   the record where that list is. Nothing else on the board has to know the app. */
static void a_lock_somebody_waits_in(void) {
    setup();
    void **const record = aalloc(352);
    statics.slot[20] = record;                              /* the kernel's list of tasks */
    open_app(5); close_app(5); s_now += 100000;
    void **lock = (void **)(mods[5].elf.psegment + LS_MODS[5].mem - 256);   /* in the app's own variables */
    lock[2] = record + 6; record[6] = lock; record[10] = lock;              /* next, and the list it is in */
    CHECK(!unload_one(5) && s_keep[5].in.at == (uintptr_t)record, "%s", s_log);
    lock[2] = record[6] = record[10] = NULL;                /* it got the lock */
    CHECK(unload_one(5), "%s", s_log);

    open_app(5); close_app(5); s_now += 100000;
    lock = aalloc(96);                                      /* or in a block only the app has */
    ((void **)mods[5].elf.psegment)[33] = lock;
    lock[2] = record + 6; record[6] = lock; record[10] = lock;
    unload_one(5);
    CHECK(find(lock) >= 0 && blk[find(lock)].used && lock[2] == record + 6, "the lock was taken from under the task");
    afree(lock); afree(record);
}
static void a_service_in_the_background_keeps_its_app(void) {
    setup();
    open_app(1); working[1] = true;                         /* a drive is running */
    *top(4, 3) = mods[1].elf.psegment + 5000;               /* on a task of its own */
    close_app(1);
    uint8_t *img = mods[1].elf.psegment;
    for (int round = 0; round < 60; round++)
        for (int m = 0; m < N; m++) {
            if (m == 1) continue;
            open_app(m); s_now += 4000; trim_poll(s_now); close_app(m); s_now += 4000; trim_poll(s_now);
            CHECK(mods[1].state == M_LOADED && mods[1].elf.psegment == img && ((void **)img)[9] == img + 100, "the service lost its code");
        }
    const int asked = asked_release[1];
    CHECK(asked > 0 && asked < 60, "asked %d times", asked);
    working[1] = false;                                     /* it says it stopped, its task has not yet */
    CHECK(!unload_one(1), "taken from under its task");
    *top(4, 3) = NULL;
    CHECK(unload_one(1), "%s", s_log);
}
/* A leaving app points at what only the loader's own lists know: another app's image
   (ADS-B draws through TALK, and took its 39 KB with it on a board), the search's tables,
   the list of what is to go. None of that is its property. */
static void whole(int m, const char *what) {
    const int i = find(mods[m].elf.psegment);
    CHECK((mods[m].state == M_LOADED || mods[m].state == M_LINKED) && i >= 0 && blk[i].used && ((void **)mods[m].elf.psegment)[9] == mods[m].elf.psegment + 100, "%s: app %d lost its memory", what, m);
    void **a = ((void ***)mods[m].elf.psegment)[4];
    if (a) CHECK(find(a) >= 0 && blk[find(a)].used && find(a[7]) >= 0 && blk[find(a[7])].used, "%s: app %d lost its table", what, m);
}
static void another_apps_image_stays(void) {
    for (int how = 0; how < 3; how++) {
        setup();
        const int B = 13, A = 5, C = 6;
        open_app(B); close_app(B); open_app(A); close_app(A); open_app(C); close_app(C);
        if (how == 1) s_keep[B].front = 0;                      /* one without variables */
        if (how == 2) mods[B].state = M_LINKED;                 /* linked in the background, not started */
        uint8_t *const img = mods[B].elf.psegment;
        ((void **)mods[A].elf.psegment)[20] = img + 2048;       /* a function of B */
        ((void **)mods[A].elf.psegment)[21] = img;
        ((void **)mods[A].elf.psegment)[22] = ((void ***)img)[4];       /* and a table of B */
        ((void **)mods[C].elf.psegment)[20] = img;
        s_now += 100000;
        void **const back = (void **)(img + LS_MODS[B].mem - 64);       /* and B, in turn, has a function of A */
        *back = mods[A].elf.psegment + 640;
        CHECK(!unload_one(A) && s_keep[A].holder == (uintptr_t)back, "taken from under app %d: %s", B, s_log);
        *back = NULL; s_now += 300000;
        CHECK(unload_one(A), "%s", s_log); whole(B, "nobody else has it");
        CHECK(unload_one(C), "%s", s_log); whole(B, "the second one left");     /* two, one after the other */
        mods[B].state = M_LOADED;
        CHECK(unload_one(B), "%s", s_log);
        CHECK(aused() == TASKS, "%d blocks left", aused() - TASKS);
    }
}
static void three_that_point_at_each_other(void) {
    /* all are asked to go, and one may not: it is leaving while the first is looked at */
    setup();
    open_app(5); open_app(6); open_app(7);
    void **var[8];                                              /* one of each one's variables */
    for (int m = 5; m < 8; m++) { var[m] = (void **)(mods[m].elf.psegment + LS_MODS[m].mem - 64); *var[m] = mods[m == 7 ? 5 : m + 1].elf.psegment + 640; }
    close_app(5); close_app(6); close_app(7);
    *top(2, 9) = mods[7].elf.psegment + 64;                     /* 7 is held, 5 by 7 */
    s_now += 100000;
    trim(ARENA, 0, 0, -1, false, 1000);
    whole(7, "a round"); whole(5, "a round");
    *top(2, 9) = NULL;
    for (int m = 5; m < 8; m++) if (!gone(m)) *var[m] = NULL;
    s_now += 1000000;
    while (unload_one(5) || unload_one(6) || unload_one(7)) s_now += 300000;
    CHECK(gone(5) && gone(6) && gone(7) && aused() == TASKS, "%d blocks left: %s", aused() - TASKS, s_log);
}
static void the_searchs_own_tables_stay(void) {
    /* its tables and its list, wherever an old word of the app leads */
    for (int k = 0; k < 9; k++) {
        setup();
        open_app(5); close_app(5); s_now += 100000;
        s_stale = k; s_stale_at = &((void **)mods[5].elf.psegment)[20];
        CHECK(unload_one(5), "table %d: %s", k, s_log);
        s_stale = -1;
        CHECK(aused() == TASKS, "table %d: %d blocks left", k, aused() - TASKS);
    }
}
static void what_only_the_app_points_at_stays(void) {
    /* what only the app points at, at its start or into the middle, may be a download under way
       or have its owner's address in a register: it stays where it is */
    for (int in = 0; in < 2; in++) {
        setup();
        open_app(5); close_app(5);
        void **lost = aalloc(4096); lost[3] = lost;
        ((void **)mods[5].elf.psegment)[20] = lost + 100 * in;
        s_now += 100000;
        CHECK(unload_one(5), "%s", s_log);
        CHECK(find(lost) >= 0 && blk[find(lost)].used && lost[3] == lost, "it was freed with the app");
    }
}
/* An app comes in while the search for another one runs: it waits, and is whole. */
static int s_load_at;
static bool s_came;
static void loads(void) { if (--s_load_at == 0 && !atomic_flag_test_and_set(&s_busy)) { atomic_flag_clear(&s_busy); s_came = load(13); } }
static void one_that_loads_meanwhile(void) {
    for (int at = 1; at < 90; at++) {
        setup(); open_app(2); close_app(2); s_now += 9000;
        s_load_at = at; s_came = false; s_tick = loads;
        unload_one(2);
        s_tick = NULL;
        CHECK(!s_came || mods[13].state == M_LOADED, "state");
        CHECK(load(13), "does not load"); whole(13, "loaded meanwhile");
    }
}
/* Machine words look like addresses, by the thousand in a megabyte of code. */
static void code_of_a_loaded_app_holds_nobody(void) {
    setup();
    LS_MODS[2].stays = "HOME draws through it";
    open_app(2); close_app(2); open_app(6); close_app(6); s_now += 9000;
    uint8_t *const img = mods[2].elf.psegment, *const of = mods[6].elf.psegment;
    for (size_t i = 0; i + 8 <= s_keep[2].front; i += 8) *(uint8_t **)(img + i) = of + i % 4096;
    void **data = (void **)(img + LS_MODS[2].mem - 64);     /* behind that: its variables */
    data[0] = of + 200;
    CHECK(!unload_one(6) && s_keep[6].holder == (uintptr_t)data, "%s", s_log);
    data[0] = NULL;
    CHECK(unload_one(6), "%s", s_log);
    LS_MODS[2].stays = NULL;
}
static void where_the_sections_are(void) {
    static const char names[] = "\0.symtab\0.text\0.rodata\0.rodata.str\0.data";
    static struct { elf32_hdr_t h; elf32_shdr_t s[6]; char names[sizeof names]; } f;
    f.h = (elf32_hdr_t){offsetof(typeof(f), s), 6, 5};
    memcpy(f.names, names, sizeof names);
    f.s[1] = (elf32_shdr_t){9, SHF_ALLOC, 0x1100, 0, 700}; f.s[2] = (elf32_shdr_t){15, SHF_ALLOC, 0x1800, 0, 90};
    f.s[3] = (elf32_shdr_t){35, SHF_ALLOC | SHF_WRITE, 0x1b00, 0, 11}; f.s[4] = (elf32_shdr_t){35, SHF_ALLOC | SHF_WRITE, 0x1a00, 0, 12};
    f.s[5] = (elf32_shdr_t){0, 0, 0, offsetof(typeof(f), names), sizeof names};     /* not loaded: its address says nothing */
    setup();
    f.s[3].size = 0x24;                 /* its last variable ends at 0xb24 */
    uint8_t *const image = aalloc(0xb80), *const next = aalloc(64);
    esp_elf_t e = {.psegment = image, .svaddr = 0x1000, .sec = {{1, 1}}};
    uint32_t front = 1;
    memset(image, 0xE5, 0xb80); memset(next, 0xE5, 64);         /* as the block's last owner left it */
    note_sections(&e, (const uint8_t *)&f, &front);
    for (int i = 0; i < 0xb24; i++) CHECK(image[i] == 0xE5, "byte %x of the app was changed", i);
    for (int i = 0xb24; i < 0xb80; i++) CHECK(!image[i], "byte %x behind the app still has what was there before", i);
    for (int i = 0; i < 64; i++) CHECK(next[i] == 0xE5, "somebody else's block");
    CHECK(e.sec[ELF_SEC_TEXT].addr == (uintptr_t)image + 0x100 && e.sec[ELF_SEC_TEXT].size == 700, "code");
    CHECK(front == 0xa00, "its first variable");
    f.s[3].flags = f.s[4].flags = SHF_ALLOC;
    note_sections(&e, (const uint8_t *)&f, &front);
    CHECK(!front, "no variables: nothing is left out");
}
/* An app that logged: the log has the address of its tag. It leaves all the same, no level is
   forgotten, and nobody reads the tag afterwards. */
static const char FW[40][8] = {"wifi", "sdmmc", "mod", "lap"};
static const char *app_tag(int m, unsigned at) { char *t = (char *)mods[m].elf.psegment + at; snprintf(t, 16, "app%d_%u", m, at); return t; }
static void logs_meanwhile(void) { static unsigned k; log_level_of(FW[k++ % 40]); }
static int s_logs_at;
static void its_task_logs(void) { if (mods[5].state == M_LEAVING && s_worlds_now && --s_logs_at == 0) log_level_of((const char *)mods[5].elf.psegment + 4096); }
static void an_app_that_logged(void) {
    for (int others = 0; others <= 40; others += 5) {           /* the table is empty, half full, full */
        setup();
        log_level_put("wifi", ESP_LOG_ERROR); log_level_put("app5_4096", ESP_LOG_NONE);
        open_app(5); open_app(6);
        for (int i = 0; i < others / 2; i++) log_level_of(FW[i]);
        CHECK(log_level_of(app_tag(5, 4096)) == ESP_LOG_NONE && log_level_of(app_tag(5, 5000)) == ESP_LOG_WARN && log_level_of(app_tag(6, 4096)) == ESP_LOG_WARN, "levels");
        for (int i = others / 2; i < others; i++) log_level_of(FW[i]);
        close_app(5);                                           /* 6 is still open and its tag is in use */
        s_now += 100000; s_tick = logs_meanwhile;               /* and other tasks log all the time */
        CHECK(unload_one(5), "it stays with its tag in the log: %s", s_log);
        s_tick = NULL;
        for (int i = 0; i < TAGS; i++) CHECK(!freed(tag_seen[i].tag), "place %d has a tag of the app that is gone", i);
        log_level_put("sdmmc", ESP_LOG_INFO);                   /* it compares with every tag it has */
        CHECK(log_level_of(FW[0]) == ESP_LOG_ERROR && log_level_of(FW[1]) == ESP_LOG_INFO && log_level_of(FW[2]) == ESP_LOG_WARN, "a level was forgotten");
        CHECK(log_level_of(app_tag(6, 4096)) == ESP_LOG_WARN && !log_locked, "the other app");
        open_app(5);
        CHECK(log_level_of(app_tag(5, 4096)) == ESP_LOG_NONE, "the level of its own tag was forgotten");
        close_app(5);
    }
    /* somebody else has the tag: it stays, as with any other pointer */
    setup();
    open_app(5); log_level_of(app_tag(5, 4096)); close_app(5); s_now += 100000;
    statics.slot[20] = (void *)app_tag(5, 4096);
    CHECK(!unload_one(5) && s_keep[5].holder == (uintptr_t)&statics.slot[20], "%s", s_log);
    /* its last line comes while memory is read: before the log's table was, then it stays, or
       after that. Either way the log never has a tag that is gone. */
    statics.slot[20] = NULL; statics.slot[12] = aalloc(MB);
    int went = 0, stayed = 0;
    for (int at = 1; at < 200; at++) {
        if (gone(5)) { open_app(5); close_app(5); }
        app_tag(5, 4096);
        s_now += 300000; s_tick = its_task_logs; s_logs_at = at;
        const bool out = unload_one(5);
        s_tick = NULL;
        if (s_logs_at > 0) break;                               /* the search was over before that */
        out ? went++ : stayed++;
        CHECK(out == gone(5) && (out || (s_keep[5].holder >= (uintptr_t)tag_seen && s_keep[5].holder < (uintptr_t)(tag_seen + TAGS))), "%s", s_log);
        for (int i = 0; i < TAGS; i++) CHECK(!freed(tag_seen[i].tag), "place %d has the tag of its last line", i);
        log_level_put("sdmmc", ESP_LOG_INFO);
    }
    CHECK(went > 3, "its last line came %d times after the table was read, %d times before", went, stayed);
    printf("a line of the app while memory is read: %d times it went, %d times it stayed\n", went, stayed);
}
static int s_open_at;
static void opens_again(void) { if (!--s_open_at) screens[2].shown = true; }
static void coming_back_meanwhile(void) {
    for (int at = 1; at < 70; at++) {
        setup(); open_app(2); close_app(2); s_now += 9000;
        s_open_at = at; s_tick = opens_again;
        const bool out = unload_one(2);
        s_tick = NULL;
        CHECK(out == gone(2), "state");
        if (!out) CHECK(mods[2].state == M_LOADED && mods[2].desc, "half gone");
        CHECK(load(2), "does not come back");
    }
}
static void wants(void) { atomic_store(&s_wanted, 1); }
static void an_app_that_loads_does_not_wait_for_tidying(void) {
    setup();
    for (int m = 0; m < 6; m++) { open_app(m); close_app(m); }
    s_now += 100000;
    s_tick = wants;
    const uint32_t t0 = s_now;
    trim(ARENA, 0, 0, -1, false, 1000);
    s_tick = NULL; atomic_store(&s_wanted, 0);
    CHECK(s_now - t0 < 200 && !gone(0) && !gone(1) && !gone(2), "%u ms", s_now - t0);
}
static void without_room_to_look_it_stays(void) {
    setup();
    open_app(8); close_app(8);
    no_table = true;
    CHECK(!unload_one(8) && mods[8].state == M_LOADED && !strcmp(s_keep[8].kept, "no memory to look"), "%s", s_log);
}
/* Enough is free, but no piece an app fits in: closed ones go until there is. */
static void room_in_one_piece(void) {
    setup();
    static void *pin[200]; int n = 0;
    for (int m = 1; m < 13; m++) { open_app(m); close_app(m); pin[n++] = aalloc(64); }
    for (void *p; alargest() > 900 * KB && (p = aalloc(700 * KB)); ) { pin[n++] = p; }
    for (int i = 0; i < n; i++) statics.slot[2 + i] = pin[i];
    s_now += 100000;
    unload_one(4); unload_one(9);
    const size_t before = alargest(), free_before = afree_size();
    CHECK(before < LS_MODS[0].mem && free_before > LS_MODS[0].mem / 2, "the case is not there: %zu in %zu", before >> 10, free_before >> 10);
    open_app(0);
    printf("an app of %u KB with %zu KB free, %zu KB in one piece: opens\n", (unsigned)(LS_MODS[0].mem >> 10), free_before >> 10, before >> 10);
}
static void at_random(int steps) {
    setup();
    LS_MODS[13].stays = "it is part of HOME";
    struct { int kind, m; } hold[24] = {{0}};
    void **theirs[40] = {0};
    unsigned opened = 0, went = 0, kept = 0;
    for (int s = 0; s < steps; s++) {
        const int m = (int)rnd(N), h = (int)rnd(24), t = (int)rnd(40);
        switch (rnd(9)) {
        case 0: case 1: case 2: open_app(m); opened++; s_now += rnd(5000); close_app(m); break;
        case 3:                                     /* it registers something */
            if (hold[h].kind || mods[m].state != M_LOADED || afree_size() < 5 * MB) break;
            hold[h].kind = 1 + (int)rnd(2); hold[h].m = m;
            if (hold[h].kind == 1) statics.slot[2 + h] = mods[m].elf.psegment + (rnd(LS_MODS[m].mem) & ~1u);
            else *top(h % TASKS, 10 + h) = mods[m].elf.psegment + (rnd(LS_MODS[m].mem) & ~1u);
            break;
        case 4: case 5:                             /* and takes it back */
            if (hold[h].kind == 1) statics.slot[2 + h] = NULL;
            if (hold[h].kind == 2) *top(h % TASKS, 10 + h) = NULL;
            hold[h].kind = 0;
            break;
        case 6: working[m] = !working[m] && rnd(4) == 0; break;
        case 7:                                     /* somebody else's memory */
            if (theirs[t]) { CHECK(((uintptr_t)theirs[t][1] ^ 0x5a) == (uintptr_t)t, "another task's block"); statics.slot[30 + t % 30] = NULL; afree(theirs[t]); theirs[t] = NULL; }
            else if (!statics.slot[30 + t % 30] && (theirs[t] = aalloc(64 + rnd(60000)))) { theirs[t][1] = (void *)((uintptr_t)t ^ 0x5a); statics.slot[30 + t % 30] = theirs[t]; }
            break;
        case 8: s_now += rnd(90000); trim_poll(s_now); if (rnd(6) == 0) unload_one(m); break;
        }
        for (int i = 0; i < 24; i++) if (hold[i].kind) CHECK(mods[hold[i].m].state == M_LOADED, "step %d: app %d went while pointed at", s, hold[i].m);
        for (int i = 0; i < N; i++) if (mods[i].state == M_LOADED) CHECK(((void **)mods[i].elf.psegment)[9] == mods[i].elf.psegment + 100, "step %d: app %d was overwritten", s, i);
        for (int i = 0; i < 40; i++) if (theirs[i]) CHECK(((uintptr_t)theirs[i][1] ^ 0x5a) == (uintptr_t)i, "step %d: another task's block", s);
    }
    for (int i = 0; i < N; i++) { went += s_keep[i].unloads; kept += s_keep[i].unloads == 0; }
    CHECK(went > (unsigned)steps / 20 && !s_keep[13].unloads, "%u went", went);
    memset(&statics, 0, sizeof statics); memset(working, 0, sizeof working); LS_MODS[13].stays = NULL;
    for (int i = 0; i < TASKS; i++) memset(task[i].stack, 0, STACK);
    for (int i = 0; i < 40; i++) afree(theirs[i]);
    for (int i = 0; i < N; i++) if (mods[i].state == M_LOADED) CHECK(unload_one(i), "%s", s_log);
    CHECK(aused() == TASKS && nblk == TASKS + 1, "%d blocks left, %d pieces", aused() - TASKS, nblk);
    printf("%d random steps: %u opens, %u unloads, nothing left behind\n", steps, opened, went);
    (void)kept; (void)s_kept_peak;
}
int main(void) {
    every_app_once();
    the_one_used_longest_ago_goes_first();
    what_is_pointed_at_stays();
    samples_keep_nothing_and_pointers_do();
    a_table_that_moves_meanwhile();
    it_stays_out_of_the_way();
    tv_starts_during_a_search();
    a_block_somebody_else_has_is_not_freed();
    a_lock_somebody_waits_in();
    a_service_in_the_background_keeps_its_app();
    another_apps_image_stays();
    three_that_point_at_each_other();
    the_searchs_own_tables_stay();
    what_only_the_app_points_at_stays();
    one_that_loads_meanwhile();
    code_of_a_loaded_app_holds_nobody();
    freed_blocks_leave_room_for_new_ones();
    an_app_that_logged();
    where_the_sections_are();
    coming_back_meanwhile();
    an_app_that_loads_does_not_wait_for_tidying();
    without_room_to_look_it_stays();
    room_in_one_piece();
    at_random(20000);
    return 0;
}
'''


class ModUnloadTest(unittest.TestCase):
    def test_apps_come_and_go(self):
        tui = ROOT / 'components/apps/tui'
        src = (tui / 'ls_mod.c').read_text(encoding='utf-8')
        first = src.index('#define LEAVE_WAIT_MS')
        spare = src[src.index('#define LOAD_SPARE'):].split('\n')[0]
        code = '\n'.join([SHIM, src[first:src.index('/* ---- fetching a module', first)], spare,
                          body(src, 'static void room_for('), body(src, 'static void note_sections('), HARNESS])
        with tempfile.TemporaryDirectory() as tmp:
            c, exe = pathlib.Path(tmp) / 't.c', pathlib.Path(tmp) / 't.exe'
            c.write_text(code, encoding='utf-8')
            r = subprocess.run([shutil.which('gcc'), '-std=gnu11', '-O2', '-Wall', '-Wextra', '-Wno-unused-parameter', '-Wno-address',
                                '-fsanitize=undefined', '-fsanitize-undefined-trap-on-error', '-I', str(tui),
                                '-I', str(ROOT / 'components/lakeshark'), '-I', str(ROOT / 'components/lakeshark/core'), '-DLS_MEM_PLAIN_TEST',
                                str(c), '-o', str(exe)], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr[-4000:])
            r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=300)
            print(r.stdout, end='')
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)


if __name__ == '__main__':
    unittest.main()
