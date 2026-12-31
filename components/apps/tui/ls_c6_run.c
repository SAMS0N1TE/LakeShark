/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "ls_c6_run.h"

#include <stdlib.h>
#include <string.h>

#define ROWS    4                        /* a slow frame loses none */
#define LOOKS_A_FRAME 2                  /* without tasks: what the UI task did itself */

#if defined(ESP_PLATFORM) || defined(LS_C6_RUN_TASK)
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#define TASKS 1
#define UNREAD_TICKS pdMS_TO_TICKS(1000)
#else
#define TASKS 0
#endif

typedef struct {
    ls_c6_wf_t w;                        /* the worker's alone, but for w.cancel */
    ls_c6_poll_fn poll;
    unsigned at;                         /* the order the worker is on */
    /* From here on under the lock. */
    unsigned order;                      /* counts the plans asked for */
    ls_c6_wf_plan_t plan;
    ls_c6_run_status_t st;
    ls_c6_row_t row[ROWS];
    unsigned head, count;
#if TASKS
    TickType_t read;                     /* when the UI last looked for a row */
    SemaphoreHandle_t lock;
    TaskHandle_t task;
    atomic_bool quit, parked;
#endif
} run_t;
static run_t *R;

#if TASKS
static void take(run_t *r) { xSemaphoreTake(r->lock, portMAX_DELAY); }
static void give(run_t *r) { xSemaphoreGive(r->lock); }
#else
static void take(run_t *r) { (void)r; }
static void give(run_t *r) { (void)r; }
#endif

/* One look. False when there was none, or no reason to ask for one. */
static bool step(run_t *r)
{
    take(r);
    if (r->at != r->order) {
        r->at = r->order;
        atomic_store(&r->w.cancel, false);
        ls_c6_wf_begin(&r->w, &r->plan);
    }
    bool wanted = r->count < ROWS;
#if TASKS
    wanted = wanted && (TickType_t)(xTaskGetTickCount() - r->read) < UNREAD_TICKS;
#endif
    give(r);
    if (!wanted) return false;

    lap_c6_look_t l;
    const int n = r->poll(r->w.iq, &l);
    const bool row = n > 0 && ls_c6_wf_look(&r->w, &l);

    take(r);
    if (r->at == r->order) {             /* else it belongs to a plan that is gone */
        r->st = (ls_c6_run_status_t){ .looks = r->w.looks, .row_us = r->w.row_us, .gain = r->w.gain, .error = n < 0 ? n : 0 };
        if (row) {
            ls_c6_row_t *o = &r->row[(r->head + r->count++) % ROWS];
            memcpy(o->db, r->w.row, sizeof(o->db));
            o->row_us = r->w.row_us;
            o->clipped = r->w.clip_row;
        }
    }
    give(r);
    return n > 0;
}

#if TASKS
static void worker(void *arg)
{
    run_t *r = arg;
    /* A tick after every look: with looks always waiting this never slept, and
       the idle task of its core never ran. */
    while (!atomic_load(&r->quit)) vTaskDelay(step(r) ? 1 : pdMS_TO_TICKS(4) + 1);
    atomic_store(&r->parked, true);
    for (;;) vTaskSuspend(NULL);         /* deleted from outside: this code may be unloaded after that */
}

static run_t *run_new(void)
{
    run_t *r = heap_caps_calloc(1, sizeof(*r), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (r && !(r->lock = xSemaphoreCreateMutex())) { heap_caps_free(r); r = NULL; }
    return r;
}
static void run_free(run_t *r) { vSemaphoreDelete(r->lock); heap_caps_free(r); }

/* Core 0 and under the C6's own task (3): the UI has core 1. The stack may be
   PSRAM, nothing on it writes flash or NVS. */
static bool run_go(run_t *r)
{
    return xTaskCreatePinnedToCoreWithCaps(worker, "c6_rows", 4096, r, 2, &r->task, 0,
                                           MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS;
}
static void run_end(run_t *r)
{
    atomic_store(&r->quit, true);
    atomic_store(&r->w.cancel, true);
    /* No giving up here: what the worker still reads is never freed. */
    while (!atomic_load(&r->parked) || eTaskGetState(r->task) != eSuspended) vTaskDelay(1);
    vTaskDeleteWithCaps(r->task);
}
#else
static run_t *run_new(void) { return calloc(1, sizeof(run_t)); }
static void run_free(run_t *r) { free(r); }
static bool run_go(run_t *r) { (void)r; return true; }
static void run_end(run_t *r) { (void)r; }
#endif

bool ls_c6_run_start(const ls_c6_wf_plan_t *plan, ls_c6_poll_fn poll)
{
    run_t *r = R ? R : run_new();
    if (!r) return false;
    take(r);
    r->plan = *plan;
    r->order++;
    atomic_store(&r->w.cancel, true);    /* the worker clears it with the order */
    r->st = (ls_c6_run_status_t){ 0 };
    r->head = r->count = 0;
#if TASKS
    r->read = xTaskGetTickCount();
#endif
    give(r);
    if (R) return true;
    r->poll = poll;
    if (!run_go(r)) { run_free(r); return false; }
    R = r;
    return true;
}

void ls_c6_run_stop(void)
{
    if (!R) return;
    run_end(R);
    run_free(R);
    R = NULL;
}

bool ls_c6_run_row(ls_c6_row_t *out)
{
    run_t *r = R;
    if (!r) return false;
    take(r);
#if TASKS
    r->read = xTaskGetTickCount();
#endif
    const bool have = r->count > 0;
    if (have) {
        *out = r->row[r->head];
        r->head = (r->head + 1) % ROWS;
        r->count--;
    }
    give(r);
    return have;
}

bool ls_c6_run_status(ls_c6_run_status_t *out)
{
    run_t *r = R;
    if (!r) return false;
    take(r);
    *out = r->st;
    give(r);
    return true;
}

#if !TASKS
void ls_c6_run_turn(void) { for (int i = 0; R && i < LOOKS_A_FRAME && step(R); i++) { } }
#endif
