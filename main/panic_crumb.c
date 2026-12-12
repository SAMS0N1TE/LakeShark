/* What each core was doing when it entered the panic handler.

   The panic handler can hang before it prints or saves a core dump - two
   cores entering it together stall each other (IDF-12900) - and then the
   hardware watchdog resets the chip with nothing recorded but the handler's
   own PC. This notes the trap frame on entry, in RTC memory that survives
   the reset, before anything that can hang. */

#include "panic_crumb.h"
#include "ls_errlog.h"

#include "esp_attr.h"
#include "esp_console.h"
#include "esp_cpu.h"
#include "esp_freertos_hooks.h"
#include "esp_log.h"
#include "esp_memory_utils.h"
#include "esp_private/cache_utils.h"
#include "esp_private/panic_internal.h"
#include "esp_rom_crc.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "riscv/rvruntime-frames.h"
#include "soc/assist_debug_reg.h"
#include "soc/soc.h"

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

static void IRAM_ATTR tick_note(void)
{
    const int core = esp_cpu_get_core_id() & 1;
    tick_crumb_t *t = &s_tick[core];
    /* Count ticks without touching task state while cache is already off.
       This check alone is not a safety boundary: the other core can suspend
       shared cache after it. The P4 build also puts both lookups below in
       IRAM via ls_freertos_cache_safe.h; TCB names and the fallback are DRAM. */
    if (!spi_flash_cache_enabled()) {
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
} crumb_t;

/* Not CRUMB_MAGIC: a record laid out by an older build reads as none. */
#define CRUMB_REC_MAGIC 0x4C534334u

/* The code in internal RAM, one CRC32 per 4 KB taken at boot. A 3.4.0
   crash report died on an assert inside tlsf_malloc that
   no heap contents can reach: 1 << n is always a power of two, so either
   the SDIO task's registers or the instructions there had changed. PMP
   stops the CPU writing this code, not a DMA or a flipped bit. At a panic
   the blocks are summed again, so the next report says which it was. */
#define TEXT_BLOCK 4096u
#define TEXT_BLOCKS 32
extern int _iram_start, _iram_end;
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

static void IRAM_ATTR note(void *frame, uint32_t how)
{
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
        c->other_pc = REG_READ(other ? ASSIST_DEBUG_CORE_1_RCD_PDEBUGPC_REG : ASSIST_DEBUG_CORE_0_RCD_PDEBUGPC_REG);
        c->other_sp = REG_READ(other ? ASSIST_DEBUG_CORE_1_RCD_PDEBUGSP_REG : ASSIST_DEBUG_CORE_0_RCD_PDEBUGSP_REG);
        /* TCBs are internal (IDF allocates them there even for WithCaps
           tasks), and both lookups are IRAM on the P4 build. */
        const TaskHandle_t h = xTaskGetCurrentTaskHandleForCore(other);
        copy_text(c->other_task, sizeof(c->other_task), h && esp_ptr_internal(h) ? pcTaskGetName(h) : NULL);
        copy_text(c->why, sizeof(c->why), g_panic_abort ? g_panic_abort_details : NULL);
        text_check(c);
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
        printf("core%d %s mcause=0x%08lx mepc=0x%08lx mtval=0x%08lx ra=0x%08lx sp=0x%08lx entries=%lu\n",
               core, c->how == 1 ? "interrupt" : "exception",
               (unsigned long)c->mcause, (unsigned long)c->mepc, (unsigned long)c->mtval,
               (unsigned long)c->ra, (unsigned long)c->sp, (unsigned long)c->entries);
        if (c->why[0]) printf("core%d abort: %.*s\n", core, (int)sizeof(c->why), c->why);
        if (c->text == 1) printf("core%d code in internal RAM: intact\n", core);
        else if (c->text == 2) printf("core%d code in internal RAM: CHANGED in the 4 KB at 0x%08lx\n", core, (unsigned long)c->text_at);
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
        LS_SNPRINTF(t_panic_crumb_core_d_s_mcause, line, sizeof(line), "core%d %s mcause %lx pc %08lx tval %lx ra %08lx sp %08lx\n", core,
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

static int cmd_crumb(int argc, char **argv)
{
    if (argc >= 3 && !strcmp(argv[1], "selftest")) {
        if (!strcmp(argv[2], "panic") || !strcmp(argv[2], "hang")) selftest(!strcmp(argv[2], "hang"));
        printf("crumb selftest panic|hang: ends this run on purpose\n");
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
        .hint = LS_TXT(con_panic_crumb_crumb_hint, "[log|clear|selftest panic|hang]"),
        .func = &cmd_crumb,
    };
    esp_console_cmd_register(&cmd);
}
