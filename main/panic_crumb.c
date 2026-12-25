/* What each core was doing when it entered the panic handler.

   The panic handler can hang before it prints or saves a core dump - two
   cores entering it together stall each other (IDF-12900) - and then the
   hardware watchdog resets the chip with nothing recorded but the handler's
   own PC. This notes the trap frame on entry, in RTC memory that survives
   the reset, before anything that can hang. */

#include "panic_crumb.h"
#include "list_check.h"
#include "ls_errlog.h"
#include "ls_heap.h"
#include "ls_mem_plain.h"

#include "esp_attr.h"
#include "esp_console.h"
#include "esp_cpu.h"
#include "esp_freertos_hooks.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_memory_utils.h"
#include "esp_private/cache_utils.h"
#include "esp_private/freertos_debug.h"
#include "esp_private/panic_internal.h"
#include "esp_rom_crc.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "riscv/rvruntime-frames.h"
#include "soc/assist_debug_reg.h"
#include "soc/soc.h"

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ls_textpack.h"

#define CRUMB_MAGIC 0x4C534352u

/* Each core's ticks and the task its last tick interrupted. The interrupt
   watchdog only says which core caught it: on 2026-10-04 the SX board's
   core 1 caught one sitting idle, and the LR2021 board's core 0 another from
   inside a ROM cache routine, each because the other core had stopped
   ticking. A core that stops ticking stops writing here, so after the reset
   the one with fewer ticks is the core that froze and its task is what it
   was running. */
typedef struct {
    uint32_t magic;
    uint32_t ticks;
    char task[CONFIG_FREERTOS_MAX_TASK_NAME_LEN];
} tick_crumb_t;

RTC_NOINIT_ATTR static tick_crumb_t s_tick[2];
static tick_crumb_t s_tick_last[2];
static TaskHandle_t s_tick_task[2];
static ls_ui_who_t s_who[2];
static volatile uint32_t s_who_frame;
void panic_crumb_who_frame(uint32_t frame) { s_who_frame = frame; }
const ls_ui_who_t *panic_crumb_who(void) { return s_who; }

static void IRAM_ATTR tick_note(void)
{
    const int core = esp_cpu_get_core_id() & 1;
    tick_crumb_t *t = &s_tick[core];
    const uint32_t frame = s_who_frame;
    /* Count ticks without touching task state while cache is already off.
       This check alone is not a safety boundary: the other core can suspend
       shared cache after it. The P4 build also puts both lookups below in
       IRAM via ls_freertos_cache_safe.h; TCB names and the fallback are DRAM. */
    if (!spi_flash_cache_enabled()) {
        if (frame) ls_ui_who_tick(&s_who[core], frame, NULL, NULL);
        t->ticks++;
        return;
    }
    const TaskHandle_t h = xTaskGetCurrentTaskHandleForCore(core);
    if (h != s_tick_task[core] || t->magic != CRUMB_MAGIC) {
        s_tick_task[core] = h;
        const char *name = h ? pcTaskGetName(h) : DRAM_STR("-");
        for (int i = 0; i < CONFIG_FREERTOS_MAX_TASK_NAME_LEN; i++) {
            t->task[i] = name[i];
            if (!name[i]) break;
        }
        t->task[CONFIG_FREERTOS_MAX_TASK_NAME_LEN - 1] = 0;
        t->magic = CRUMB_MAGIC;
    }
    if (frame && h) ls_ui_who_tick(&s_who[core], frame, h, t->task);
    t->ticks++;
}

typedef struct {
    uint32_t magic;
    uint32_t entries;   /* times this core entered the handler */
    uint32_t how;       /* 1 = interrupt-raised (watchdog, cache error), 2 = exception */
    uint32_t mepc, mcause, mtval, ra, sp;
    /* The other core's PC and SP from the assist-debug PC record
       (ESP_SYSTEM_HW_PC_RECORD): when it froze with interrupts masked, or
       hung on the bus, this is the only place its PC survives. */
    uint32_t other_pc, other_sp;
    /* The task running on the other core right now. The tick crumbs only
       name the task its last tick interrupted: on 2026-11-17 that said
       'meshcore' (an LP-RAM stack) while the frozen core's SP was in PSRAM,
       so another task had been switched in after that tick. */
    char other_task[CONFIG_FREERTOS_MAX_TASK_NAME_LEN];
    /* abort()/assert text: an mcause 2 at panic_abort is all the PCs say
       (lap_io, 2026-11-15). */
    char why[64];
    /* The code in internal RAM checked against its boot copy (text_check):
       0 not checked, 1 intact, 2 changed at text_at. */
    uint32_t text, text_at;
    char task[CONFIG_FREERTOS_MAX_TASK_NAME_LEN];   /* the task that crashed */
    /* Who called: the first words on the stack that point into code. On 12-24 one core
       walked a kernel list that never ended, and the record could not say whose. */
    uint32_t from[5];
    /* Stopped in vListInsert: the list (how many, next, last), the place it had come to
       (next, whose, which list it says it is in), and the item to be put in. */
    uint32_t list, list_n, list_next, list_last, at, at_next, at_whose, at_in, item;
} crumb_t;

/* Not CRUMB_MAGIC: a record laid out by an older build reads as none. */
#define CRUMB_REC_MAGIC 0x4C534336u

/* The code in internal RAM, one CRC32 per 4 KB taken at boot. A 3.4.0
   crash report died on an assert inside tlsf_malloc that
   no heap contents can reach: 1 << n is always a power of two, so either
   the SDIO task's registers or the instructions there had changed. PMP
   stops the CPU writing this code, not a DMA or a flipped bit. At a panic
   the blocks are summed again, so the next report says which it was. */
#define TEXT_BLOCK 4096u
#define TEXT_BLOCKS 32
extern int _iram_start, _iram_end, _text_start, _text_end;
static uint32_t s_text_crc[TEXT_BLOCKS];
static uint32_t s_text_blocks;

static uint32_t IRAM_ATTR text_block_crc(uint32_t i)
{
    const uintptr_t start = (uintptr_t)&_iram_start, end = (uintptr_t)&_iram_end;
    const uintptr_t a = start + i * TEXT_BLOCK;
    const uint32_t len = end - a > TEXT_BLOCK ? TEXT_BLOCK : (uint32_t)(end - a);
    return esp_rom_crc32_le(0, (const uint8_t *)a, len);
}

static void IRAM_ATTR text_check(crumb_t *c)
{
    c->text = 0;
    c->text_at = 0;
    if (!s_text_blocks) return;
    c->text = 1;
    for (uint32_t i = 0; i < s_text_blocks; i++)
        if (text_block_crc(i) != s_text_crc[i]) {
            c->text = 2;
            c->text_at = (uint32_t)(uintptr_t)&_iram_start + i * TEXT_BLOCK;
            return;
        }
}

RTC_NOINIT_ATTR static crumb_t s_crumb[2];
EXT_RAM_BSS_ATTR static crumb_t s_last[2];   /* read at boot and by the console only */
LS_PLAIN_STATIC(s_last);                     /* addresses of the boot before this one */

void __real_panicHandler(void *frame);
void __real_xt_unhandled_exception(void *frame);

/* Bounded copy from a pointer the panicking code handed over: only when it
   can be read without the cache, or the cache is up. */
static void IRAM_ATTR copy_text(char *dst, size_t n, const char *src)
{
    dst[0] = '\0';
    if (!src || !(esp_ptr_internal(src) || spi_flash_cache_enabled())) return;
    size_t i = 0;
    for (; i + 1 < n && src[i]; i++) dst[i] = src[i] >= ' ' && src[i] < 127 ? src[i] : ' ';
    dst[i] = '\0';
}

static bool IRAM_ATTR readable(uintptr_t at, size_t n)
{
    return !(at & 3) && esp_ptr_internal((void *)at) && esp_ptr_internal((void *)(at + n - 1));
}

static void IRAM_ATTR who_and_which(crumb_t *c, const RvExcFrame *f)
{
    memset(c->from, 0, sizeof(c->from));
    c->list = 0;
    size_t n = 0;
    for (uintptr_t at = f->sp; n < 5 && at < f->sp + 512 && (readable(at, 4) || (!(at & 3) && esp_ptr_external_ram((void *)at) && spi_flash_cache_enabled())); at += 4) {
        const uint32_t w = *(const volatile uint32_t *)at;
        if (w != f->ra && (esp_ptr_in_iram((void *)w) ? w < (uintptr_t)&_iram_end : w - (uintptr_t)&_text_start < (uintptr_t)&_text_end - (uintptr_t)&_text_start)) c->from[n++] = w;
    }
    if (f->mepc - (uintptr_t)vListInsert >= 64 || !readable(f->a0, sizeof(List_t))) return;
    const List_t *l = (const List_t *)f->a0;
    c->list = f->a0;
    c->list_n = l->uxNumberOfItems;
    c->list_next = (uint32_t)l->xListEnd.pxNext;
    c->list_last = (uint32_t)l->xListEnd.pxPrevious;
    c->at = f->a5;
    c->item = f->a1;
    c->at_next = c->at_whose = c->at_in = 0;
    if (!readable(f->a5, sizeof(ListItem_t))) return;
    const ListItem_t *i = (const ListItem_t *)f->a5;
    c->at_next = (uint32_t)i->pxNext;
    c->at_whose = (uint32_t)i->pvOwner;
    c->at_in = (uint32_t)i->pxContainer;
}

static uintptr_t s_frame[2];
uintptr_t panic_crumb_frame(int core) { return s_frame[core & 1]; }

static void IRAM_ATTR note(void *frame, uint32_t how)
{
    s_frame[esp_cpu_get_core_id() & 1] = (uintptr_t)frame;
    const RvExcFrame *f = (const RvExcFrame *)frame;
    crumb_t *c = &s_crumb[esp_cpu_get_core_id() & 1];
    if (c->magic != CRUMB_REC_MAGIC) {
        c->magic = CRUMB_REC_MAGIC;
        c->entries = 0;
    }
    if (c->entries++ == 0) {
        c->how = how;
        c->mepc = f->mepc;
        c->mcause = f->mcause;
        c->mtval = f->mtval;
        c->ra = f->ra;
        c->sp = f->sp;
        const int other = !(esp_cpu_get_core_id() & 1);
        const TaskHandle_t mine = xTaskGetCurrentTaskHandleForCore(!other);
        copy_text(c->task, sizeof(c->task), mine && esp_ptr_internal(mine) ? pcTaskGetName(mine) : NULL);
        c->other_pc = REG_READ(other ? ASSIST_DEBUG_CORE_1_RCD_PDEBUGPC_REG : ASSIST_DEBUG_CORE_0_RCD_PDEBUGPC_REG);
        c->other_sp = REG_READ(other ? ASSIST_DEBUG_CORE_1_RCD_PDEBUGSP_REG : ASSIST_DEBUG_CORE_0_RCD_PDEBUGSP_REG);
        /* TCBs are internal (IDF allocates them there even for WithCaps
           tasks), and both lookups are IRAM on the P4 build. */
        const TaskHandle_t h = xTaskGetCurrentTaskHandleForCore(other);
        copy_text(c->other_task, sizeof(c->other_task), h && esp_ptr_internal(h) ? pcTaskGetName(h) : NULL);
        copy_text(c->why, sizeof(c->why), g_panic_abort ? g_panic_abort_details : NULL);
        text_check(c);
        who_and_which(c, f);
    }
}

void IRAM_ATTR __wrap_panicHandler(void *frame)
{
    note(frame, 1);
    __real_panicHandler(frame);
}

void IRAM_ATTR __wrap_xt_unhandled_exception(void *frame)
{
    note(frame, 2);
    __real_xt_unhandled_exception(frame);
}

/* "core1 stopped first: 'p25_rx' at tick 2534990, core0 ran on 412 ticks
   ('IDLE0')", or nothing when the run before had no ticks recorded */
static bool tick_line(char *out, size_t n)
{
    const tick_crumb_t *a = &s_tick_last[0], *b = &s_tick_last[1];
    if (a->magic != CRUMB_MAGIC || b->magic != CRUMB_MAGIC) return false;
    const int first = a->ticks <= b->ticks ? 0 : 1;
    const tick_crumb_t *f = &s_tick_last[first], *o = &s_tick_last[!first];
    snprintf(out, n, "core%d stopped first: '%.*s' at tick %lu, core%d ran on %lu ticks ('%.*s')",
             first, CONFIG_FREERTOS_MAX_TASK_NAME_LEN, f->task, (unsigned long)f->ticks, !first,
             (unsigned long)(o->ticks - f->ticks), CONFIG_FREERTOS_MAX_TASK_NAME_LEN, o->task);
    return true;
}

static void print_last(void)
{
    bool any = false;
    for (int core = 0; core < 2; core++) {
        const crumb_t *c = &s_last[core];
        if (c->magic != CRUMB_REC_MAGIC) continue;
        any = true;
        printf("core%d '%.*s' %s mcause=0x%08lx mepc=0x%08lx mtval=0x%08lx ra=0x%08lx sp=0x%08lx entries=%lu\n",
               core, (int)sizeof(c->task), c->task, c->how == 1 ? "interrupt" : "exception",
               (unsigned long)c->mcause, (unsigned long)c->mepc, (unsigned long)c->mtval,
               (unsigned long)c->ra, (unsigned long)c->sp, (unsigned long)c->entries);
        if (c->why[0]) printf("core%d abort: %.*s\n", core, (int)sizeof(c->why), c->why);
        if (c->text == 1) printf("core%d code in internal RAM: intact\n", core);
        else if (c->text == 2) printf("core%d code in internal RAM: CHANGED in the 4 KB at 0x%08lx\n", core, (unsigned long)c->text_at);
        if (c->from[0]) printf("core%d called from 0x%08lx 0x%08lx 0x%08lx 0x%08lx 0x%08lx\n", core, (unsigned long)c->from[0],
                               (unsigned long)c->from[1], (unsigned long)c->from[2], (unsigned long)c->from[3], (unsigned long)c->from[4]);
        if (c->list) printf("core%d list 0x%08lx: %lu in it, next 0x%08lx, last 0x%08lx; at 0x%08lx, next 0x%08lx, of 0x%08lx, in 0x%08lx; to put in 0x%08lx\n",
                            core, (unsigned long)c->list, (unsigned long)c->list_n, (unsigned long)c->list_next, (unsigned long)c->list_last,
                            (unsigned long)c->at, (unsigned long)c->at_next, (unsigned long)c->at_whose, (unsigned long)c->at_in, (unsigned long)c->item);
        if (c->other_pc)
            printf("core%d saw core%d at pc=0x%08lx sp=0x%08lx in '%.*s'\n", core, !core,
                   (unsigned long)c->other_pc, (unsigned long)c->other_sp,
                   (int)sizeof(c->other_task), c->other_task);
    }
    if (!any) printf("no panic recorded before this boot\n");
    char line[160];
    if (tick_line(line, sizeof(line))) printf("ticks: %s\n", line);
}

bool panic_crumb_text(char *out, size_t n)
{
    if (!out || n == 0) return false;
    out[0] = '\0';
    size_t k = 0;
    bool any = false;
    char line[160];
    for (int core = 0; core < 2; core++) {
        const crumb_t *c = &s_last[core];
        if (c->magic != CRUMB_REC_MAGIC) continue;
        any = true;
        LS_SNPRINTF(t_panic_crumb_core_d_s_mcause, line, sizeof(line), "core%d '%.*s' %s mcause %lx pc %08lx tval %lx ra %08lx sp %08lx\n", core,
                 (int)sizeof(c->task), c->task,
                 c->how == 1 ? "int" : "exc", (unsigned long)c->mcause, (unsigned long)c->mepc,
                 (unsigned long)c->mtval, (unsigned long)c->ra, (unsigned long)c->sp);
        k += (size_t)snprintf(out + k, n - k, "%s", line);
        if (k >= n) return any;
        /* The record keeps 256 bytes: the abort text is cut to fit the ticks line. */
        if (c->why[0]) {
            k += (size_t)snprintf(out + k, n - k, "abort: %.48s\n", c->why);
            if (k >= n) return any;
        }
        /* Before the other core's line and the ticks: when the record is
           full those are cut, and this one decides heap versus code. */
        if (c->text) {
            if (c->text == 1) k += (size_t)snprintf(out + k, n - k, "text ok\n");
            else k += (size_t)snprintf(out + k, n - k, "text CHANGED %08lx\n", (unsigned long)c->text_at);
            if (k >= n) return any;
        }
        if (c->from[0]) {
            k += (size_t)snprintf(out + k, n - k, "by %lx %lx %lx %lx\n", (unsigned long)c->from[0], (unsigned long)c->from[1],
                                  (unsigned long)c->from[2], (unsigned long)c->from[3]);
            if (k >= n) return any;
        }
        if (c->list) {
            k += (size_t)snprintf(out + k, n - k, "list %lx n%lu >%lx at %lx >%lx in %lx\n", (unsigned long)c->list,
                                  (unsigned long)c->list_n, (unsigned long)c->list_next, (unsigned long)c->at,
                                  (unsigned long)c->at_next, (unsigned long)c->at_in);
            if (k >= n) return any;
        }
        /* only when the other core never reached the handler: the hung one */
        if (c->other_pc && s_last[!core].magic != CRUMB_REC_MAGIC) {
            k += (size_t)snprintf(out + k, n - k, "core%d saw core%d at pc %08lx sp %08lx in '%.*s'\n", core, !core,
                                  (unsigned long)c->other_pc, (unsigned long)c->other_sp,
                                  (int)sizeof(c->other_task), c->other_task);
            if (k >= n) return any;
        }
    }
    if (tick_line(line, sizeof(line)) && k < n) snprintf(out + k, n - k, "ticks: %s", line);
    return any;
}

static void __attribute__((noreturn)) task_ends(void) { abort(); }

/* `crumb selftest task NAME`: that task aborts, on its own stack, when it next
   runs. It is stopped, its saved address changed, and let go. */
static int selftest_task(const char *name)
{
    const TaskHandle_t h = xTaskGetHandle(name);
    TaskSnapshot_t s = { 0 };
    if (!h || h == xTaskGetCurrentTaskHandle()) {
        printf("crumb: no other task '%s' ('heap tasks' lists them)\n", name);
        return 1;
    }
    ESP_LOGW("crumb", "self test: ending this run in '%s'", name);
    fflush(stdout);
    vTaskDelay(pdMS_TO_TICKS(200));
    vTaskSuspend(h);
    vTaskDelay(pdMS_TO_TICKS(50));      /* the other core lets go of it */
    if (vTaskGetSnapshot(h, &s) != pdTRUE) return 1;
    ((RvExcFrame *)s.pxTopOfStack)->mepc = (uint32_t)(uintptr_t)task_ends;
    vTaskResume(h);
    vTaskDelay(pdMS_TO_TICKS(2000));
    printf("crumb: '%s' did not run\n", name);
    return 1;
}

/* `crumb selftest panic|hang` ends this run on purpose, to watch the error
   log catch it: panic aborts, hang stops this core with its interrupts
   masked so that only the interrupt watchdog ends it. */
static void selftest(bool hang)
{
    ESP_LOGW("crumb", "self test: ending this run with a %s", hang ? "hang" : "panic");
    fflush(stdout);
    vTaskDelay(pdMS_TO_TICKS(200));
    if (!hang) abort();
    portDISABLE_INTERRUPTS();
    for (;;) { }
}

/* `crumb check [TASK]`, for the bench: is internal RAM's heap whole, and does every
   task stand in the kernel's lists as it says. A task's record is a block of the
   kernel's own size whose two items name it as their owner (ls_mod_world.c finds
   them the same way); the few with a record of their own are seen when they stand
   in a list with another. Nothing is locked for the lists: a list caught in the
   middle of a change looks broken, so only what is broken five times over counts.
   With a TASK it also prints the blocks beside the lists that task waits in. */
_Static_assert(offsetof(StaticTask_t, xDummy3) == 4 && sizeof(StaticListItem_t) == LC_ITEM && offsetof(ListItem_t, pvOwner) == LC_OWNER &&
               offsetof(ListItem_t, pxContainer) == LC_IN && offsetof(List_t, xListEnd) == LC_END && sizeof(List_t) == LC_LIST, "list_check.h knows another kernel");
static bool list_word(uint32_t at, uint32_t *word)
{
    /* queues may live in PSRAM; the console asks, so the cache is up */
    if (!readable(at, 4) && ((at & 3) || !esp_ptr_external_ram((void *)at))) return false;
    *word = *(const volatile uint32_t *)at;
    return true;
}

static int block_order(const void *a, const void *b)
{
    const uintptr_t x = ((const ls_heap_block_t *)a)->at, y = ((const ls_heap_block_t *)b)->at;
    return x < y ? -1 : x > y;
}

static const char *task_name(uintptr_t at) { return (const char *)((const StaticTask_t *)at)->ucDummy7; }
static bool is_task(const ls_heap_block_t *b)
{
    uint32_t a = 0, c = 0;
    return b->n >= sizeof(StaticTask_t) && b->n <= sizeof(StaticTask_t) + 16 && list_word(b->at + 4 + LC_OWNER, &a) &&
           list_word(b->at + 4 + LC_ITEM + LC_OWNER, &c) && (a == b->at || c == b->at);
}

static void print_beside(const ls_heap_block_t *row, size_t n, uint32_t at)
{
    size_t here = 0;
    while (here < n && row[here].at + row[here].n <= at) here++;
    for (size_t i = here > 3 ? here - 3 : 0; i < n && i <= here + 3; i++) {
        const char *whose = is_task(&row[i]) ? task_name(row[i].at) : NULL, *kind = "record of ";
        for (size_t t = 0; !whose && t < n; t++) {
            const uintptr_t base = is_task(&row[t]) ? (uintptr_t)((const StaticTask_t *)row[t].at)->pxDummy6 : 0;
            if (base >= row[i].at && base < row[i].at + row[i].n) whose = task_name(row[t].at), kind = "stack of ";
        }
        const uint32_t *w = (const uint32_t *)row[i].at;
        printf("  %c %08lx %6lu  %08lx %08lx %08lx %s%.15s\n", i == here ? '>' : ' ', (unsigned long)row[i].at, (unsigned long)row[i].n,
               (unsigned long)w[0], (unsigned long)w[1], (unsigned long)w[2], whose ? kind : "", whose ? whose : "");
    }
}

static int check(const char *only)
{
    const size_t room = 6000;
    size_t n = 0, tasks = 0, waiting = 0, bad = 0;
    const bool whole = heap_caps_check_integrity(MALLOC_CAP_INTERNAL, true);
    ls_heap_block_t *row = heap_caps_malloc(room * sizeof(*row), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!row) {
        printf("crumb check: internal heap %s, no memory for the lists\n", whole ? "whole" : "DAMAGED");
        return 1;
    }
    const bool all = ls_heap_used(MALLOC_CAP_INTERNAL, row, room, &n) && n <= room;
    if (n > room) n = room;
    qsort(row, n, sizeof(*row), block_order);
    for (size_t i = 0; i < n; i++) {
        if (!is_task(&row[i])) continue;
        const uint32_t tcb = (uint32_t)row[i].at;
        const bool asked = only && !strncmp(task_name(tcb), only, configMAX_TASK_NAME_LEN);
        tasks++;
        for (int k = 0; k < 2; k++) {
            const uint32_t item = tcb + 4 + k * LC_ITEM;
            list_check_t r = list_check(item, tcb, list_word);
            for (int again = 0; r.what && again < 4; again++) {
                vTaskDelay(pdMS_TO_TICKS(3));
                r = list_check(item, tcb, list_word);
            }
            if (r.what && !is_task(&row[i])) continue;      /* it ended while we looked */
            waiting += k && r.list;
            bad += r.what != NULL;
            if (r.what)
                printf("crumb check: %s of '%.15s' (%08lx): %s, list %08lx says %lu, at %08lx\n", k ? "wait" : "state", task_name(tcb),
                       (unsigned long)tcb, r.what, (unsigned long)r.list, (unsigned long)r.count, (unsigned long)r.at);
            if (k && r.list && (asked || r.what)) {
                printf("'%.15s' waits in %08lx, beside it:\n", task_name(tcb), (unsigned long)r.list);
                print_beside(row, n, r.list);
            }
        }
    }
    printf("crumb check: internal heap %s, %u blocks%s, %u tasks, %u waiting, %u lists broken\n", whole ? "whole" : "DAMAGED", (unsigned)n,
           all ? "" : " (not all seen)", (unsigned)tasks, (unsigned)waiting, (unsigned)bad);
    heap_caps_free(row);
    return whole && !bad ? 0 : 1;
}

static int cmd_crumb(int argc, char **argv)
{
    if (argc >= 2 && !strcmp(argv[1], "check")) return check(argc >= 3 ? argv[2] : NULL);
    if (argc >= 3 && !strcmp(argv[1], "selftest")) {
        if (argc >= 4 && !strcmp(argv[2], "task")) return selftest_task(argv[3]);
        if (!strcmp(argv[2], "panic") || !strcmp(argv[2], "hang")) selftest(!strcmp(argv[2], "hang"));
        printf("crumb selftest panic|hang|task NAME: ends this run on purpose\n");
        return 1;
    }
    if (argc >= 2 && !strcmp(argv[1], "log")) {
        ls_errlog_print_all();
        return 0;
    }
    if (argc >= 2 && !strcmp(argv[1], "clear")) {
        printf(ls_errlog_clear() ? "error log cleared\n" : "error log: clear failed\n");
        return 0;
    }
    print_last();
    printf("errors saved: %d ('crumb log' prints them, 'crumb clear' empties the log)\n", ls_errlog_count());
    return 0;
}

void panic_crumb_boot(void)
{
    for (int core = 0; core < 2; core++) {
        s_last[core] = s_crumb[core];
        if (s_last[core].magic == CRUMB_REC_MAGIC)
            ESP_LOGW("crumb", "last panic, core%d: mcause=0x%08lx mepc=0x%08lx mtval=0x%08lx ra=0x%08lx",
                     core, (unsigned long)s_last[core].mcause, (unsigned long)s_last[core].mepc,
                     (unsigned long)s_last[core].mtval, (unsigned long)s_last[core].ra);
        memset(&s_crumb[core], 0, sizeof(s_crumb[core]));
    }
    /* the ticks matter after a panic: a clean restart leaves both cores level */
    for (int core = 0; core < 2; core++) {
        s_tick_last[core] = s_tick[core];
        memset(&s_tick[core], 0, sizeof(s_tick[core]));
    }
    char line[160];
    if ((s_last[0].magic == CRUMB_REC_MAGIC || s_last[1].magic == CRUMB_REC_MAGIC) && tick_line(line, sizeof(line)))
        ESP_LOGW("crumb", "ticks: %s", line);
    for (int core = 0; core < 2; core++)
        esp_register_freertos_tick_hook_for_cpu(tick_note, core);
    /* about 3 ms for 92 KB */
    const uint32_t len = (uint32_t)((uintptr_t)&_iram_end - (uintptr_t)&_iram_start);
    const uint32_t blocks = (len + TEXT_BLOCK - 1) / TEXT_BLOCK;
    for (uint32_t i = 0; i < blocks && i < TEXT_BLOCKS; i++) s_text_crc[i] = text_block_crc(i);
    s_text_blocks = blocks < TEXT_BLOCKS ? blocks : TEXT_BLOCKS;
}

void panic_crumb_register_command(void)
{
    const esp_console_cmd_t cmd = {
        .command = "crumb",
        .help = LS_TXT(con_panic_crumb_crumb_help, "Trap cause and PC of each core at the last panic, even one that hung; "
                "'log' prints the saved error records, 'clear' empties them"),
        .hint = LS_TXT(con_panic_crumb_crumb_hint, "[log|clear|check [TASK]|selftest panic|hang|task NAME]"),
        .func = &cmd_crumb,
    };
    esp_console_cmd_register(&cmd);
}
