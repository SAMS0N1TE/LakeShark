/* Keeps a core dump inside its partition.

   IDF's writer adds up every task first and saves nothing at all when the sum
   is larger than the partition: "Not enough space to save core dump!". The
   partition is 64 KB on every board and an update cannot grow it. With 50 to
   70 tasks alive the records alone are 32 to 44 KB, so whether a crash left a
   dump depended on how deep the waiting stacks happened to be.

   The writer asks xTaskGetNext for each task, once per pass, and nothing else
   in the firmware does (main/CMakeLists.txt wraps it). Here every task's bytes
   are counted, and one that no longer fits is left out. The crashed task does
   not come through here: it is always written, and its bytes are set aside
   first. Ready tasks come first, so what the other core was running is kept,
   then the waiting ones, and the tasks that wait for ever last: with 56 to 71
   tasks alive 46 or 47 fit, wherever their stacks are (three dumps, 12-24). */

#include "panic_crumb.h"

#include "esp_private/freertos_debug.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"

#include <stdbool.h>
#include <stdint.h>

#define DUMP_ROOM   (64u * 1024u)    /* boards/partitions_*.csv */
/* Headers, version and reason texts, the interrupt stack (2,096), the padding
   and the checksum: 2.9 KB at most, the rest is for a longer reason. */
#define DUMP_FIXED  4096u
/* Per task: its TCB, its registers as a note (224), two segment headers (32
   each) and rounding. 636 measured in a dump. */
#define DUMP_TASK   (sizeof(StaticTask_t) + 224u + 64u + 16u)
#define DUMP_WILD   256u             /* a broken stack pointer: IDF writes a made-up frame */

static uint32_t s_used;
static TaskHandle_t s_crashed;

/* A stack is written from where it stood to its end. A running task's saved
   pointer is old: the crashed one stands at its trap frame, and when there is
   none on its stack, all of it is counted. */
static uint32_t stack_bytes(TaskHandle_t h, bool crashed)
{
    TaskSnapshot_t s = { 0 };
    if (vTaskGetSnapshot(h, &s) != pdTRUE) return DUMP_WILD;
    const uintptr_t top = (uintptr_t)s.pxTopOfStack, end = (uintptr_t)s.pxEndOfStack;
    const uintptr_t start = (uintptr_t)pxTaskGetStackStart(h);
    uintptr_t low = top >= start && top < end ? top : 0;
    if (crashed) {
        bool found = false;
        for (int core = 0; core < 2; core++) {
            const uintptr_t f = panic_crumb_frame(core);
            if (f < start || f >= end) continue;
            if (!low || f < low) low = f;
            found = true;
        }
        if (!found) low = start < end ? start : 0;
    }
    return low ? (uint32_t)(end - low) : DUMP_WILD;
}

int __real_xTaskGetNext(TaskIterator_t *it);

int __wrap_xTaskGetNext(TaskIterator_t *it)
{
    if (it && !it->pxNextListItem && !it->uxCurrentListIndex) {      /* a new pass */
        s_crashed = xTaskGetCurrentTaskHandle();
        s_used = DUMP_FIXED + DUMP_TASK + (s_crashed ? stack_bytes(s_crashed, true) : DUMP_WILD);
    }
    for (;;) {
        const int list = __real_xTaskGetNext(it);
        if (list < 0) return list;
        const TaskHandle_t h = it->pxTaskHandle;
        if (!h || h == s_crashed) return list;                       /* the writer skips these itself */
        const uint32_t need = DUMP_TASK + stack_bytes(h, false);
        if (s_used + need > DUMP_ROOM) continue;
        s_used += need;
        return list;
    }
}
