"""The heap's blocks are listed in slices, so no list of them keeps interrupts off for long.

Runs the production core/ls_heap.c on IDF's own heap (multi_heap.c and tlsf.c) while other tasks
allocate, grow and free between the slices. Every block that was there all the time must be in the
list exactly once, no hold of the lock goes over more than a slice, and with nobody else about the
figures are those of IDF's own heap_caps_get_info(). The source checks see to it that nothing in the
firmware goes around this file."""
import os
import pathlib
import re
import shutil
import subprocess
import tempfile
import unittest

from test_audio_reinit import ROOT

IDF = next((p for p in (pathlib.Path(os.environ.get('IDF_PATH', '')), pathlib.Path('C:/esp/v5.5.4/esp-idf'))
            if (p / 'components/heap/multi_heap.c').is_file()), None)

CODE = r'''
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include "multi_heap.h"
#include "multi_heap_internal.h"
#include "multi_heap_platform.h"
typedef void *multi_heap_lock_t;
static void t_lock(multi_heap_handle_t h);
static void t_unlock(multi_heap_handle_t h);
#define multi_heap_internal_lock t_lock
#define multi_heap_internal_unlock t_unlock
#include "ls_heap.c"
#undef multi_heap_internal_lock
#undef multi_heap_internal_unlock
struct registered_heap_ll registered_heaps;
bool heap_caps_match(const heap_t *h, uint32_t caps) { return h->heap && (h->caps[0] & caps) == caps; }
#define CHECK(c, ...) do { if (!(c)) { printf("line %d: ", __LINE__); printf(__VA_ARGS__); puts(""); exit(1); } } while (0)

static uint32_t seed = 7;
static uint32_t rnd(uint32_t n) { seed = seed * 1103515245u + 12345u; return (seed >> 8) % n; }
#define N 6000
#define SIZE (9u << 20)     /* an even number of size classes: 64-bit pointers stay aligned */
static heap_t H[2];
static _Alignas(16) uint8_t area[2][SIZE];
static struct { void *p; int heap; bool stays; } b[N];
static bool held;
static unsigned locks, busy, seen_in_hold, longest;
static int target = N / 2;
static size_t size_of(void) { return rnd(8) ? 1 + rnd(600) : 1 + rnd(9000); }
static void others(unsigned times)
{
    while (times--) {
        const uint32_t i = rnd(N);
        if (b[i].stays) continue;
        if (!b[i].p) { b[i].heap = (int)rnd(2); b[i].p = multi_heap_malloc(H[b[i].heap].heap, size_of()); if (b[i].p) memset(b[i].p, 0xA5, 1); }
        else if (rnd(3) == 0) { void *q = multi_heap_realloc(H[b[i].heap].heap, b[i].p, size_of()); if (q) b[i].p = q; }
        else { multi_heap_free(H[b[i].heap].heap, b[i].p); b[i].p = NULL; }
    }
}
/* The block the last slice ended on goes, with what lies around it, and others come into its place. */
static ls_heap_block_t row[2 * N];
static unsigned covered;
static void at_the_edge(void)
{
    static size_t filled;
    if (!row[0].at) filled = 0;
    while (filled < 2 * N && row[filled].at) filled++;
    const uintptr_t edge = filled ? row[filled - 1].at : 0;
    int heap = -1;
    for (size_t k = filled > 4 ? filled - 4 : 0; k < filled; k++)
        for (int i = 1; i < N; i += 2)
            if (b[i].p == (void *)row[k].at) { heap = b[i].heap; multi_heap_free(H[heap].heap, b[i].p); b[i].p = NULL; break; }
    if (heap < 0) return;
    void *got[60];
    int n = 0, i = 1;
    while (n < 60) {
        const size_t size = 40 + rnd(700);
        got[n] = multi_heap_malloc(H[heap].heap, size);
        if (!got[n]) break;
        memset(got[n], 0x5A, size);
        if ((uintptr_t)got[n] <= edge && (uintptr_t)got[n] + size > edge) covered++;
        n++;
    }
    while (n--) {                                   /* some of them stay */
        while (i < N && (b[i].p || b[i].stays)) i++;
        if (i < N && rnd(2)) { b[i].p = got[n]; b[i].heap = heap; } else multi_heap_free(H[heap].heap, got[n]);
    }
}
static void t_lock(multi_heap_handle_t h) { (void)h; CHECK(!held, "locked twice"); if (busy && rnd(4) == 0) { others(1 + rnd(busy)); if (rnd(2)) at_the_edge(); } held = true; seen_in_hold = 0; locks++; }
static void t_unlock(multi_heap_handle_t h) { (void)h; held = false; if (seen_in_hold > longest) longest = seen_in_hold; }

typedef struct { size_t n; } probe_t;
static void probe(void *ctx, void *block, size_t size, bool used) { (void)size; (void)used; CHECK(!block || held, "read without the lock"); if (block) { seen_in_hold++; ((probe_t *)ctx)->n++; } else ((probe_t *)ctx)->n = 0; }
static int by(const void *x, const void *y) { const uintptr_t p = ((const ls_heap_block_t *)x)->at, q = ((const ls_heap_block_t *)y)->at; return p < q ? -1 : p > q; }

int main(void)
{
    for (int i = 1; i >= 0; i--) {
        H[i].caps[0] = i ? 4 : 1;
        H[i].heap = multi_heap_register(area[i], SIZE);
        SLIST_INSERT_HEAD(&registered_heaps, &H[i], next);
    }
    others(target * 3);
    for (int i = 0; i < N; i += 2) { if (!b[i].p) { b[i].heap = (int)rnd(2); b[i].p = multi_heap_malloc(H[b[i].heap].heap, size_of()); } b[i].stays = b[i].p != NULL; }

    /* nobody else about: IDF's own figures */
    for (int round = 0; round < 50; round++) {
        others(500);
        for (int c = 0; c < 3; c++) {
            const uint32_t caps = c == 0 ? 0 : c == 1 ? 1 : 4;
            multi_heap_info_t a, idf = {0};
            __wrap_heap_caps_get_info(&a, caps);
            for (int i = 0; i < 2; i++) {
                if (!heap_caps_match(&H[i], caps)) continue;
                multi_heap_info_t one;
                multi_heap_get_info(H[i].heap, &one);
                idf.total_free_bytes += one.total_free_bytes; idf.total_allocated_bytes += one.total_allocated_bytes;
                if (one.largest_free_block > idf.largest_free_block) idf.largest_free_block = one.largest_free_block;
                idf.minimum_free_bytes += one.minimum_free_bytes; idf.allocated_blocks += one.allocated_blocks;
                idf.free_blocks += one.free_blocks; idf.total_blocks += one.total_blocks;
            }
            CHECK(!memcmp(&a, &idf, sizeof a), "not IDF's figures: free %zu/%zu largest %zu/%zu blocks %zu/%zu used %zu/%zu", a.total_free_bytes, idf.total_free_bytes, a.largest_free_block, idf.largest_free_block, a.total_blocks, idf.total_blocks, a.total_allocated_bytes, idf.total_allocated_bytes);
            CHECK(__wrap_heap_caps_get_largest_free_block(caps) == idf.largest_free_block, "largest");
        }
    }
    probe_t p = {0};
    longest = 0;
    CHECK(slices(H[0].heap, probe, &p) && p.n > 1000, "%zu blocks", p.n);
    CHECK(longest < LS_HEAP_SLICE + 8, "%u blocks in one hold", longest);

    /* others at work between the slices */
    unsigned gave_up = 0, lists = 0;
    for (busy = 1; busy < 40; busy += 3)
        for (int round = 0; round < 60; round++) {
            size_t n = 0;
            lists++;
            memset(row, 0, sizeof row);
            if (!ls_heap_used(0, row, 2 * N, &n)) { gave_up++; continue; }
            CHECK(n <= 2 * N, "%zu", n);
            qsort(row, n, sizeof *row, by);
            for (size_t i = 0; i + 1 < n; i++) CHECK(row[i].at + row[i].n <= row[i + 1].at, "blocks lie in each other");
            for (int i = 0; i < N; i += 2) {
                if (!b[i].stays) continue;
                const ls_heap_block_t k = {(uintptr_t)b[i].p, 0};
                CHECK(bsearch(&k, row, n, sizeof *row, by), "block %d is not in the list", i);
            }
        }
    CHECK(covered > 100, "only %u edges were written over", covered);
    CHECK(gave_up * 20 < lists, "gave up %u of %u", gave_up, lists);
    CHECK(ls_heap_begins_in((uintptr_t)area[1] - 5, 6) && !ls_heap_begins_in((uintptr_t)area[1] + 1, SIZE - 1), "where a heap begins");
    size_t n = 0;
    CHECK(ls_heap_used(1, row, 10, &n) && n > 1000, "with little room it still counts: %zu", n);
    printf("%zu blocks in one heap, %u at most in one hold; %u lists with others at work, %u given up, %u edges written over\n", p.n, longest, lists, gave_up, covered);
    return 0;
}
'''

# Listing every block, or every task's stack, with interrupts off. The files named use it on
# request only: a console command, or after the screen has stopped.
CALLS = {
    r'\bheap_caps_(walk|walk_all|check_integrity\w*|dump\w*)\s*\(|\bmulti_heap_(walk|get_info|check|dump)\s*\(': {'main/panic_crumb.c'},
    r'\bheap_caps_print_heap_info\s*\(': {'main/headless_main.c'},
    r'\b(uxTaskGetSystemState|vTaskList|vTaskGetRunTimeStats)\s*\(':
        {'main/headless_main.c', 'main/compact_ui.cpp', 'components/lakeshark/core/ls_ctl.c'},
}


class HeapSlicesTest(unittest.TestCase):
    @unittest.skipUnless(IDF, 'no ESP-IDF on this machine')
    def test_on_idfs_own_heap(self):
        heap, core = IDF / 'components/heap', ROOT / 'components/lakeshark/core'
        with tempfile.TemporaryDirectory() as tmp:
            t = pathlib.Path(tmp)
            (t / 'soc').mkdir()
            (t / 'soc/soc_memory_layout.h').write_text('#pragma once\n#define SOC_MEMORY_TYPE_NO_PRIOS 3\n')
            (t / 'esp_attr.h').write_text('#pragma once\n#define FORCE_INLINE_ATTR static inline\n#define IRAM_ATTR\n#define NOCLONE_ATTR\n')
            (t / 'sdkconfig.h').write_text('#pragma once\n#define CONFIG_HEAP_POISONING_DISABLED 1\n')
            (t / 'esp_heap_caps.h').write_text('#pragma once\n#include "multi_heap.h"\n')
            (t / 'sys').mkdir()
            # the PC's compiler has none, and IDF's for Linux only passes on to the PC's
            (t / 'sys/queue.h').write_text('#pragma once\n#define SLIST_HEAD(n, t) struct n { struct t *slh_first; }\n'
                                           '#define SLIST_ENTRY(t) struct { struct t *sle_next; }\n'
                                           '#define SLIST_FOREACH(v, h, f) for ((v) = (h)->slh_first; (v); (v) = (v)->f.sle_next)\n'
                                           '#define SLIST_INSERT_HEAD(h, v, f) ((v)->f.sle_next = (h)->slh_first, (h)->slh_first = (v))\n')
            (t / 't.c').write_text(CODE, encoding='utf-8')
            inc = [x for d in (t, core, heap, heap / 'include', heap / 'private_include', heap / 'tlsf', heap / 'tlsf/include') for x in ('-I', str(d))]
            r = subprocess.run([shutil.which('gcc'), '-std=gnu17', '-O1', '-DLS_HEAP_TEST', '-DMIN(a,b)=((a)<(b)?(a):(b))', '-w',
                                '-fsanitize=undefined', '-fno-sanitize=alignment,shift', '-fsanitize-undefined-trap-on-error', *inc, str(t / 't.c'), str(heap / 'multi_heap.c'),
                                str(heap / 'tlsf/tlsf.c'), '-o', str(t / 't.exe')], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr[-4000:])
            r = subprocess.run([str(t / 't.exe')], capture_output=True, text=True, timeout=200)
            print(r.stdout, end='')
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)

    def test_nobody_goes_around_it(self):
        found = []
        for top in ('main', 'components'):
            for f in (ROOT / top).rglob('*'):
                if f.suffix not in ('.c', '.cpp', '.inc', '.h') or f.name == 'ls_heap.c':
                    continue
                raw = f.read_text(encoding='utf-8', errors='replace')
                if not re.search('heap_caps_|multi_heap_|uxTaskGetS|vTaskList|vTaskGetRun', raw):
                    continue
                text = re.sub(r'/\*.*?\*/|//[^\n]*', '', raw, flags=re.S)
                name = f.relative_to(ROOT).as_posix()
                found += [f'{name}: {m.group(0)}' for call, may in CALLS.items() if name not in may for m in re.finditer(call, text)]
        self.assertEqual(found, [], 'these hold interrupts off over the whole heap or every stack: use core/ls_heap.h')
        link = (ROOT / 'components/lakeshark/CMakeLists.txt').read_text(encoding='utf-8')
        for call in ('heap_caps_get_info', 'heap_caps_get_largest_free_block'):
            self.assertIn(f'-Wl,--wrap={call}"', link)


if __name__ == '__main__':
    unittest.main()
