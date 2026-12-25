/* All memory of the board that can hold a pointer, for ls_mod_refs.h. */
#include "ls_mod_refs.h"

#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#endif
#if defined(ESP_PLATFORM) && defined(CONFIG_LS_APP_MODULES) && CONFIG_LS_APP_MODULES
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_memory_utils.h"
#include "esp_private/startup_internal.h"
#include "soc/soc.h"
#include "core/ls_mem_plain.h"
#include "core/ls_heap.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define PSRAM (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
#define SPARE_BLOCKS 1024   /* more than the last time */
#define MOST_TASKS 128
#define MOST_QUEUES 96
#define HEAP_LEAST 1024u

/* The linker names the statics by half on a P4 before revision 3 and as one
   on a later one; the other names are not there. */
#define EDGE(x) extern char x[] __attribute__((weak))
EDGE(_data_start); EDGE(_data_end); EDGE(_data_start_low); EDGE(_data_end_low); EDGE(_data_start_high); EDGE(_data_end_high);
EDGE(_bss_start); EDGE(_bss_end); EDGE(_bss_start_low); EDGE(_bss_end_low); EDGE(_bss_start_high); EDGE(_bss_end_high);
EDGE(_ext_ram_bss_start); EDGE(_ext_ram_bss_end); EDGE(_tcm_data_start); EDGE(_tcm_data_end);
EDGE(_rtc_noinit_start); EDGE(_rtc_noinit_end);      /* the stacks of four tasks: mesh, touch, settings, BOOT */
static const struct { char *from, *to; } STATICS[] = {
    {_data_start, _data_end}, {_data_start_low, _data_end_low}, {_data_start_high, _data_end_high},
    {_bss_start, _bss_end}, {_bss_start_low, _bss_end_low}, {_bss_start_high, _bss_end_high},
    {_ext_ram_bss_start, _ext_ram_bss_end}, {_tcm_data_start, _tcm_data_end},
    {_rtc_noinit_start, _rtc_noinit_end},
};
#define STATICS_N (sizeof(STATICS) / sizeof(STATICS[0]))
/* What LS_PLAIN_STATIC named (components/apps/linker.lf). */
extern const ls_plain_static_t _ls_plain_statics_start[], _ls_plain_statics_end[];
#define PLAIN_STATICS ((size_t)(_ls_plain_statics_end - _ls_plain_statics_start))

/* Constants that have to lie in RAM, because they are needed while flash cannot be read,
   are between the variables and look the same: "ue I" of some text is 0x49206575 and kept
   COMPASS in memory. Before there is a heap no word can be an address in it, so what looks
   like one then is noted, and not read for as long as it stays the same. */
#define CONSTANTS 24
static struct { const uint32_t *at; uint32_t was; } s_const[CONSTANTS];
static void note_constants(const uint32_t *w, const uint32_t *end)
{
    size_t n = 0;
    while (n < CONSTANTS && s_const[n].at) n++;
    for (; w < end && n < CONSTANTS; w++)
        if (*w >= SOC_EXTRAM_LOW && *w < SOC_EXTRAM_HIGH) s_const[n].at = w, s_const[n++].was = *w;
}
static size_t constants(ls_mem_t *skip)
{
    size_t n = 0;
    skip[n++] = (ls_mem_t){(uintptr_t)s_const, sizeof(s_const)};    /* the notes look like one too */
    for (size_t i = 0; i < CONSTANTS && s_const[i].at; i++)
        if (*(const volatile uint32_t *)s_const[i].at == s_const[i].was) skip[n++] = (ls_mem_t){(uintptr_t)s_const[i].at, 4};
    return n;
}
ESP_SYSTEM_INIT_FN(ls_mod_constants, CORE, BIT(0), 99)      /* the heap is 100 */
{
    for (size_t i = 0; i < 3; i++)          /* .data; .bss is still empty */
        if (STATICS[i].from) note_constants((const uint32_t *)STATICS[i].from, (const uint32_t *)STATICS[i].to);
    return ESP_OK;
}

_Static_assert(sizeof(ls_mem_t) == sizeof(ls_heap_block_t) && offsetof(ls_mem_t, n) == offsetof(ls_heap_block_t, n), "one listing");
static int by_address(const void *a, const void *b)
{
    const uintptr_t x = ((const ls_mem_t *)a)->at, y = ((const ls_mem_t *)b)->at;
    return x < y ? -1 : x > y;
}

/* The heap marks a freed block in the word before it. */
#define HEAD(b) (*(const volatile uint32_t *)((b) - 4))
static bool still_there(const ls_mem_t *b) { const uint32_t h = HEAD(b->at); return !(h & 1u) && (h & ~3u) == b->n; }

/* A stack holds something from the saved stack pointer up. Below it lie the
   leavings of calls that have returned.

   uxTaskGetSystemState() would list the tasks, but it measures every stack's unused
   part with the kernel locked and interrupts off: milliseconds. A task's record is
   a block of internal RAM of the kernel's own size whose two list items name the
   block itself as their owner; nothing else looks like that. One that is not found
   costs nothing but time: all of its stack is read. */
#define OWNER(t, i) ((t)->xDummy3[i].pvDummy3[2])
/* The block an address lies in. A task's stack base is not where its block
   starts: the first decimal it works out puts the FPU's save area at the
   bottom and moves the base up behind it (132 bytes, port.c). */
static const ls_mem_t *block_of(const ls_mem_t *row, size_t n, uintptr_t at)
{
    size_t lo = 0, hi = n;
    while (lo < hi) {
        const size_t mid = (lo + hi) / 2;
        if (row[mid].at <= at) lo = mid + 1; else hi = mid;
    }
    return lo && at - row[lo - 1].at < row[lo - 1].n ? &row[lo - 1] : NULL;
}
static size_t stacks(ls_mem_t *skip, size_t room, const ls_mem_t *row, size_t n)
{
    size_t out = 0;
    const TaskHandle_t self = xTaskGetCurrentTaskHandle();
    for (size_t i = 0; i < n && out < room; i++) {
        if (row[i].n < sizeof(StaticTask_t) || row[i].n > sizeof(StaticTask_t) + 16 || !esp_ptr_internal((void *)row[i].at)) continue;
        const StaticTask_t *t = (const StaticTask_t *)row[i].at;
        const volatile uintptr_t *top_now = (const volatile uintptr_t *)row[i].at;     /* pxTopOfStack, its first word */
        if (OWNER(t, 0) != (void *)t || OWNER(t, 1) != (void *)t) continue;
        const uintptr_t base = (uintptr_t)t->pxDummy6;
        const ls_mem_t *stack = block_of(row, n, base);
        if (!stack) continue;
        uintptr_t top;
        /* The caller's own: only the loader's trim task calls this, and its
           frames are full of what it is looking for. */
        if ((TaskHandle_t)t == self) top = stack->at + stack->n;
        else {
            /* One that runs on the other core has no saved pointer: all of it is read. */
            const bool ran = xTaskGetCurrentTaskHandleForCore(0) == (TaskHandle_t)t || xTaskGetCurrentTaskHandleForCore(1) == (TaskHandle_t)t;
            top = *top_now;
            if (ran || xTaskGetCurrentTaskHandleForCore(0) == (TaskHandle_t)t ||
                xTaskGetCurrentTaskHandleForCore(1) == (TaskHandle_t)t || *top_now != top) continue;
        }
        if (top <= base || top > stack->at + stack->n || !still_there(&row[i]) || !still_there(stack)) continue;
        skip[out++] = (ls_mem_t){stack->at, top - stack->at};
    }
    return out;
}

static void done_with(const void *table)
{
    if (!table) return;
    ls_mod_world_forget((void *)table, heap_caps_get_allocated_size((void *)table));
    heap_caps_free((void *)table);
}
/* The same for tasks whose stack is an array of the program, the screen's among them. Their
   control block is found by what it holds: twice its own address, where FreeRTOS keeps the
   owner of its two list items. If two of them name one stack, that one is read whole. */
#define STATIC_STACK_MOST (128u << 10)
static size_t static_stacks(ls_mem_t *skip, size_t room, const ls_mem_t *area, size_t areas)
{
    size_t out = 0;
    const size_t own = offsetof(StaticTask_t, xDummy3[0].pvDummy3[2]);
    for (size_t i = 0; i < areas; i++) {
        if (area[i].n < sizeof(StaticTask_t) || !esp_ptr_internal((void *)area[i].at)) continue;
        const uintptr_t last = area[i].at + area[i].n - sizeof(StaticTask_t);
        for (uintptr_t a = (area[i].at + sizeof(void *) - 1) & ~(uintptr_t)(sizeof(void *) - 1); a <= last; a += sizeof(void *)) {
            if (*(const volatile uintptr_t *)(a + own) != a) continue;
            const StaticTask_t *t = (const StaticTask_t *)a;
            if (OWNER(t, 1) != (void *)t) continue;
            const uintptr_t base = (uintptr_t)t->pxDummy6, top = *(const volatile uintptr_t *)a;
            bool in = false;
            for (size_t k = 0; k < areas; k++) in |= base >= area[k].at && base < top && top <= area[k].at + area[k].n;
            if (!in || top - base > STATIC_STACK_MOST) continue;
            bool twice = false;
            for (size_t k = 0; k < out; k++)
                if (base < skip[k].at + STATIC_STACK_MOST && skip[k].at < top && (skip[k].at < base ? base - skip[k].at : skip[k].at - base) <= 256)
                    skip[k].n = 0, twice = true;
            const bool runs = xTaskGetCurrentTaskHandleForCore(0) == (TaskHandle_t)t || xTaskGetCurrentTaskHandleForCore(1) == (TaskHandle_t)t ||
                              *(const volatile uintptr_t *)a != top;
            if (out < room) skip[out++] = (ls_mem_t){base, twice || runs ? 0 : top - base};
        }
    }
    return out;
}
/* A block that is a heap of its own (the reserve for DMA): what was given out of it is in
   the list too, and between that is only the heap's bookkeeping and what was freed. */
static void heaps_inside(uint8_t *plain, const ls_mem_t *row, size_t n)
{
    for (size_t i = 0; i < n; i++)
        if (row[i].n >= HEAP_LEAST && ls_heap_begins_in(row[i].at, row[i].n)) plain[i] = true;
}
/* The places of an empty queue hold copies of what was taken out of it long ago. */
static size_t empty_queues(ls_mem_t *skip, size_t room, const ls_mem_t *row, size_t n)
{
    size_t out = 0;
    for (size_t i = 0; i < n && out < room; i++) {
        if (row[i].n <= sizeof(StaticQueue_t)) continue;
        const volatile uintptr_t *q = (const volatile uintptr_t *)row[i].at;        /* pcHead, pcWriteTo, pcTail, pcReadFrom */
        const uintptr_t head = row[i].at + sizeof(StaticQueue_t);
        if (q[0] != head || q[1] - head >= row[i].n || q[2] <= head || q[2] > row[i].at + row[i].n) continue;
        const volatile UBaseType_t *u = ((const StaticQueue_t *)row[i].at)->uxDummy4;    /* waiting, places, size of one */
        if (u[1] && u[2] && (q[2] - head) / u[2] == u[1] && !((q[2] - head) % u[2]) && !u[0])
            skip[out++] = (ls_mem_t){head, q[2] - head};
    }
    return out;
}

void ls_mod_world_give(ls_world_t *w)
{
    done_with(w->area);
    done_with(w->block);
    done_with(w->skip);
    done_with(w->mark);
    done_with(w->todo);
    done_with(w->plain);
    done_with(w->by);
    memset(w, 0, sizeof(*w));
}
static size_t s_last = 3000;
static bool take(ls_world_t *w, const ls_mem_t *skip, size_t skips)
{
    memset(w, 0, sizeof(*w));
    const size_t cap = s_last + SPARE_BLOCKS;
    ls_mem_t *area = heap_caps_malloc(STATICS_N * sizeof(*area), PSRAM);
    ls_mem_t *sk = heap_caps_malloc((2 * MOST_TASKS + MOST_QUEUES + CONSTANTS + 1 + PLAIN_STATICS + skips + 7) * sizeof(*sk), PSRAM);
    ls_mem_t *row = heap_caps_malloc(cap * sizeof(*row), PSRAM);
    uint8_t *plain = heap_caps_malloc(cap, PSRAM);
    w->area = area;
    w->skip = sk;
    w->block = row;
    w->plain = plain;
    w->mark = heap_caps_malloc(cap, PSRAM);
    w->todo = heap_caps_malloc(cap * sizeof(*w->todo), PSRAM);
    w->by = heap_caps_malloc(cap * sizeof(*w->by), PSRAM);
    if (!plain || !w->by || !area || !sk || !row || !w->mark || !w->todo) return false;
    for (size_t i = 0; i < STATICS_N; i++)
        if (STATICS[i].from && STATICS[i].to > STATICS[i].from)
            area[w->areas++] = (ls_mem_t){(uintptr_t)STATICS[i].from, (size_t)(STATICS[i].to - STATICS[i].from)};
    size_t n = 0;
    ls_mem_watch(true);         /* before the list: what comes after it is noted */
    if (!ls_heap_used(0, (ls_heap_block_t *)row, cap, &n)) return false;
    s_last = n;
    if (n > cap) return false;
    qsort(row, n, sizeof(*row), by_address);
    w->blocks = n;
    w->skips = stacks(sk, MOST_TASKS, row, n);
    w->skips += static_stacks(sk + w->skips, MOST_TASKS, area, w->areas);
    w->skips += empty_queues(sk + w->skips, MOST_QUEUES, row, n);
    w->skips += constants(sk + w->skips);
    for (const ls_plain_static_t *p = _ls_plain_statics_start; p < _ls_plain_statics_end; p++)
        sk[w->skips++] = (ls_mem_t){(uintptr_t)p->at, p->n};
    memcpy(sk + w->skips, skip, skips * sizeof(*skip));
    w->skips += skips;
    /* This work's own tables hold every address there is. */
    const void *const own[] = {row, w->mark, w->todo, sk, area, plain, w->by};
    for (size_t i = 0; i < sizeof(own) / sizeof(own[0]); i++)
        sk[w->skips++] = (ls_mem_t){(uintptr_t)own[i], heap_caps_get_allocated_size((void *)own[i])};
    qsort(sk, w->skips, sizeof(*sk), by_address);
    for (size_t i = 0; i < n; i++) plain[i] = ls_mem_is_plain((void *)row[i].at);
    heaps_inside(plain, row, n);
    return true;
}
bool ls_mod_world_take(ls_world_t *w, const ls_mem_t *skip, size_t skips)
{
    const size_t thought = s_last;
    if (take(w, skip, skips)) return true;
    ls_mod_world_give(w);
    if (s_last <= thought) return false;        /* no memory for it */
    if (take(w, skip, skips)) return true;      /* more blocks than the last time */
    ls_mod_world_give(w);
    return false;
}

/* Anybody may have grown or moved a table since the list was made, and its old
   place is somebody else's by the time it is read. So what the heap gave out
   since then is read as well, and the list taken again for it. */
ls_refs_t ls_mod_world_since(const ls_world_t *w, const ls_mem_t *image, size_t images, ls_refs_result_t *out)
{
    memset(out, 0, sizeof(*out));
    const size_t cap = w->blocks + SPARE_BLOCKS;
    ls_mem_t *row = heap_caps_malloc(cap * sizeof(*row), PSRAM);
    ls_refs_t r = LS_REFS_STOPPED;
    size_t n = 0;
    if (row && ls_heap_used(0, (ls_heap_block_t *)row, cap, &n) && n <= cap) {
        r = LS_REFS_FREE;
        for (size_t i = 0; i < n && r == LS_REFS_FREE; i++) {
            void *const at = (void *)row[i].at;
            if (at == row || !ls_mem_watched(at) || ls_mem_is_plain(at)) continue;
            r = ls_mod_refs_in(w, image, images, row[i], out);
            if (r == LS_REFS_HELD) out->in = row[i];
        }
    }
    done_with(row);
    return r;
}

#endif
