/* main/coredump_fit.c against a copy of how IDF 5.5.4 adds up a dump
   (core_dump_elf.c, core_dump_flash.c): it must always fit in 64 KB. */
#include "../../main/coredump_fit.c"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { int list; uintptr_t start, top, end; } task_t;
static task_t s_task[128];
static int s_n, s_now, s_bad;
static unsigned long s_checks;
static uintptr_t s_frame[2];
uintptr_t panic_crumb_frame(int core) { return s_frame[core]; }

#define CHECK(c) do { s_checks++; if (!(c)) { s_bad++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

TaskHandle_t xTaskGetCurrentTaskHandle(void) { return s_now < 0 ? NULL : &s_task[s_now]; }
uint8_t *pxTaskGetStackStart(TaskHandle_t h) { return (uint8_t *)((task_t *)h)->start; }
int vTaskGetSnapshot(TaskHandle_t h, TaskSnapshot_t *o)
{
    const task_t *t = h;
    o->pxTCB = h; o->pxTopOfStack = (uint32_t *)t->top; o->pxEndOfStack = (uint32_t *)t->end;
    return pdTRUE;
}
/* The kernel's walk: tasks lie in s_task by list; the last of a list moves on
   to the next list with no item, as xTaskGetNext does. */
int __real_xTaskGetNext(TaskIterator_t *it)
{
    int i = it->pxNextListItem ? (int)((task_t *)it->pxNextListItem - s_task) : -1;
    if (i < 0) for (i = 0; i < s_n && s_task[i].list < (int)it->uxCurrentListIndex; i++) { }
    if (i >= s_n) return -1;
    const int list = s_task[i].list;
    it->pxTaskHandle = &s_task[i];
    const int more = i + 1 < s_n && s_task[i + 1].list == list;
    it->uxCurrentListIndex = (unsigned)(more ? list : list + 1);
    it->pxNextListItem = more ? &s_task[i + 1] : NULL;
    return list;
}

typedef struct { uint32_t bytes; int tasks; bool has[128]; } dump_t;

static uint32_t of(const task_t *t, uint32_t len)      /* one task as IDF writes it */
{
    if (t->top < t->start || t->top >= t->end) len = 160;                 /* its made-up frame */
    return 352 + 224 + 2 * 32 + ((len + 3) & ~3u);
}
static dump_t write_dump(uint32_t crashed_depth, uint32_t reason, bool in_isr)
{
    dump_t d = { 0 };
    for (int pass = 0; pass < 6; pass++) {                /* registers and data, three stages */
        TaskIterator_t it = { 0 };
        dump_t p = { .bytes = 24 + 52 + 2 * 32 + 252 + reason + (in_isr ? 2096 + 32 : 0), .tasks = 1 };
        if (s_now >= 0) { p.bytes += of(&s_task[s_now], crashed_depth); p.has[s_now] = true; }
        while (__wrap_xTaskGetNext(&it) != -1) {
            task_t *t = it.pxTaskHandle;
            if (!t || t == xTaskGetCurrentTaskHandle()) continue;
            CHECK(!p.has[t - s_task]);
            p.has[t - s_task] = true;
            p.bytes += of(t, (uint32_t)(t->end - t->top));
            p.tasks++;
        }
        if (pass) CHECK(!memcmp(&p, &d, sizeof(p)));      /* every pass writes the same tasks */
        d = p;
    }
    d.bytes += (32 - d.bytes % 32) % 32 + 4;
    return d;
}
static void add(int list, uint32_t size, uint32_t used)
{
    task_t *t = &s_task[s_n];
    t->list = list; t->start = 0x48000000u + (uintptr_t)s_n * 0x10000u; t->end = t->start + size; t->top = t->end - used;
    s_n++;
}

int main(void)
{
    /* The stacks in a dump read off a board, 51 tasks: that one fitted with 28 B to spare. */
    static const uint16_t real[] = { 2992, 2560, 2320, 1248, 1104, 1008, 896, 880, 880, 768, 736, 736, 704, 704, 688, 640, 640, 592, 576,
        544, 528, 464, 448, 432, 432, 432, 432, 416, 416, 400, 400, 384, 384, 384, 368, 368, 368, 336, 320, 320, 320, 304, 304, 288, 288,
        288, 288, 272, 272, 272 };
    const int n_real = (int)(sizeof(real) / sizeof(real[0]));
    s_now = 0;
    for (int i = 0; i < n_real; i++) add(i < 4 ? i : 26, 16384, real[i]);
    s_task[0].top = s_task[0].end - 700;                 /* old: it ran on from there */
    s_frame[1] = s_task[0].end - real[0];
    dump_t d = write_dump(real[0], 0, false);
    CHECK(d.bytes <= DUMP_ROOM && d.tasks >= 44);
    printf("the board's own set, crashed task 3 KB deep: %d of %d tasks, %u B\n", d.tasks, s_n, (unsigned)d.bytes);
    s_task[0].start = s_frame[1] = s_task[0].end - 8192;
    d = write_dump(8192, 700, true);
    CHECK(d.bytes <= DUMP_ROOM && d.has[0] && d.has[1] && d.has[2] && d.has[3]);
    printf("the same, all 8 KB of the crashed stack used, inside an interrupt: %d of %d tasks, %u B\n", d.tasks, s_n, (unsigned)d.bytes);
    for (int i = 0; i < 19; i++) add(26, 4096, 640);                      /* 69 alive, as after a tour of the apps */
    d = write_dump(8192, 700, true);
    CHECK(d.bytes <= DUMP_ROOM);
    printf("69 tasks alive: %d of %d tasks, %u B\n", d.tasks, s_n, (unsigned)d.bytes);
    s_task[0].start = s_task[0].end - 32768;                              /* the largest stack in the firmware */
    s_frame[1] = 0x4ff00000;                                              /* no frame on it: all of it is counted */
    d = write_dump(32768, 700, true);
    CHECK(d.bytes <= DUMP_ROOM && d.has[0] && d.has[1] && d.has[2] && d.has[3] && d.tasks > 15);
    printf("a 32 KB stack used to the end: %d of %d tasks, %u B\n", d.tasks, s_n, (unsigned)d.bytes);

    /* Few tasks: nobody is left out. */
    s_n = 0;
    for (int i = 0; i < 20; i++) add(i / 3, 8192, 600);
    d = write_dump(4000, 100, false);
    CHECK(d.tasks == 20);
    /* A deep one does not cost the ones after it. */
    s_n = 0;
    add(0, 32768, 3000);
    for (int i = 0; i < 6; i++) add(1, 16384, i == 2 ? 16000 : 900);
    s_task[1].top = s_task[1].end - 14000;
    d = write_dump(32768, 100, false);
    CHECK(d.has[1] && !d.has[3] && d.has[6] && d.tasks == 6 && d.bytes <= DUMP_ROOM);

    /* Anything: sizes, depths, broken stack pointers, the crashed task anywhere or none. */
    srand(1);
    for (int r = 0; r < 20000; r++) {
        s_n = 0;
        const int n = 1 + rand() % 100;
        int list = 0;
        for (int i = 0; i < n; i++) {
            const uint32_t size = 1024u << (rand() % 6);
            list += rand() % 3 == 0;
            add(list, size, 160 + (uint32_t)rand() % (size - 160));
            if (rand() % 40 == 0) s_task[i].top = (uintptr_t)rand();
        }
        s_now = rand() % (n + 1) - 1;
        uint32_t own = s_now < 0 ? 0 : (uint32_t)(s_task[s_now].end - s_task[s_now].start);
        s_frame[0] = s_frame[1] = 0;
        if (own && rand() % 4) s_frame[rand() & 1] = s_task[s_now].end - (own = 160 + (uint32_t)rand() % (own - 160));
        d = write_dump(own, (uint32_t)rand() % 1000, rand() & 1);
        CHECK(d.bytes <= DUMP_ROOM);
        CHECK(s_now < 0 || d.has[s_now]);
    }
    printf("test_coredump_fit: %lu checks, %d failed\n", s_checks, s_bad);
    return s_bad != 0;
}
