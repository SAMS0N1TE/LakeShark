/* The C6's rows made on a worker: start, stop, another span while a look is
   being worked on, and what happens when nobody reads. Real threads; the test
   plays the C6 and the few FreeRTOS calls the worker makes. */
#include "ls_test.h"
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static void nap(int ms) { nanosleep(&(struct timespec){ .tv_nsec = ms * 1000000L }, NULL); }

static struct { pthread_t thread; TaskFunction_t fn; void *arg; atomic_bool suspended; int core, prio; } T;
static atomic_int g_made, g_deleted, g_deleted_awake, g_rushed;
static bool g_no_task;
static atomic_uint g_tick;
static void *body(void *a) { (void)a; T.fn(T.arg); return NULL; }
static BaseType_t t_create(TaskFunction_t fn, const char *name, uint32_t stack, void *arg, UBaseType_t prio, TaskHandle_t *out,
                           BaseType_t core, UBaseType_t caps)
{
    (void)name; (void)stack; (void)caps;
    if (g_no_task) return pdFAIL;
    T.fn = fn; T.arg = arg; T.core = core; T.prio = (int)prio;
    atomic_store(&T.suspended, false);
    *out = (TaskHandle_t)&T;                     /* before the thread runs, as the kernel does */
    if (pthread_create(&T.thread, NULL, body, NULL)) return pdFAIL;
    atomic_fetch_add(&g_made, 1);
    return pdPASS;
}
static void t_suspend(TaskHandle_t t) { (void)t; atomic_store(&T.suspended, true); pthread_exit(NULL); }
static eTaskState t_state(TaskHandle_t t) { (void)t; return atomic_load(&T.suspended) ? eSuspended : eRunning; }
static void t_delete(TaskHandle_t t)
{
    (void)t;
    if (!atomic_load(&T.suspended)) atomic_fetch_add(&g_deleted_awake, 1);
    pthread_join(T.thread, NULL);
    atomic_fetch_add(&g_deleted, 1);
}
static void t_delay(TickType_t n) { if (!n) atomic_fetch_add(&g_rushed, 1); nap(1); }
static TickType_t t_ticks(void) { return atomic_load(&g_tick); }

#define LS_C6_RUN_TASK 1
#define xTaskCreatePinnedToCoreWithCaps t_create
#define vTaskSuspend t_suspend
#define vTaskDeleteWithCaps t_delete
#define eTaskGetState t_state
#define vTaskDelay t_delay
#define xTaskGetTickCount t_ticks
#include "ls_c6_run.c"

/* The C6: looks of the plan last asked for, as fast as they are taken. */
static pthread_mutex_t g_c6 = PTHREAD_MUTEX_INITIALIZER;
static ls_c6_wf_plan_t g_plan;
static double g_hz;
static unsigned g_number;
static int g_error;
static atomic_int g_polls, g_inside, g_hold;      /* g_hold: the poll waits, a look is running */

static int poll_c6(int16_t *iq, lap_c6_look_t *l)
{
    pthread_mutex_lock(&g_c6);
    const ls_c6_wf_plan_t p = g_plan;
    const double hz = g_hz;
    const unsigned number = g_number++;
    const int error = g_error;
    pthread_mutex_unlock(&g_c6);
    atomic_fetch_add(&g_polls, 1);
    if (error) return error == 1 ? 0 : error;
    const unsigned step = number % p.steps;
    *l = (lap_c6_look_t){ .device_us = 1000 + 6000 * number, .center_hz = p.centre + step * p.step, .rate_hz = p.rate,
                          .number = number, .step = (uint16_t)step, .gain = 42, .pairs = LAP_C6_PAIRS };
    const double off = hz - l->center_hz, w = 2 * M_PI * off / p.rate;
    const double amp = fabs(off) < p.rate / 2.0 ? 3000 : 0;
    for (int i = 0; i < LAP_C6_PAIRS; i++) { iq[2 * i] = (int16_t)(amp * cos(w * i)); iq[2 * i + 1] = (int16_t)(amp * sin(w * i)); }
    atomic_store(&g_inside, 1);
    while (atomic_load(&g_hold)) nap(1);
    return LAP_C6_PAIRS;
}
static void ask(const ls_c6_wf_plan_t *p, double hz)
{
    pthread_mutex_lock(&g_c6);
    g_plan = *p; g_hz = hz; g_number = 0; g_error = 0;
    pthread_mutex_unlock(&g_c6);
}
static bool wait_row(ls_c6_row_t *r) { for (int i = 0; i < 4000; i++) { if (ls_c6_run_row(r)) return true; nap(1); } return false; }
static int peak(const ls_c6_row_t *r, int n) { int at = 0; for (int i = 1; i < n; i++) if (r->db[i] > r->db[at]) at = i; return at; }
static int column(const ls_c6_wf_plan_t *p, double hz) { return (int)((hz - p->lo) / (p->hi - p->lo) * p->bins); }
static ls_c6_wf_plan_t live(uint32_t mhz, uint32_t span) { ls_c6_wf_plan_t p; LS_CHECK(ls_c6_wf_live(mhz * 1000000u, span, 568, &p, NULL)); return p; }
static void fresh(void) { atomic_store(&g_made, 0); atomic_store(&g_deleted, 0); atomic_store(&g_hold, 0); atomic_store(&g_inside, 0); g_no_task = false; }

LS_CASE(rows_come_from_the_worker)
{
    fresh();
    ls_c6_wf_plan_t p;
    LS_CHECK(ls_c6_wf_sweep(LS_C6_WF_LO, LS_C6_WF_HI, 568, &p, NULL));
    ask(&p, 2441e6);
    LS_CHECK(ls_c6_run_start(&p, poll_c6));
    LS_EQ_INT(T.core, 0); LS_CHECK(T.prio < 3);          /* the UI has core 1, the C6's own task is 3 */
    static ls_c6_row_t r;
    for (int i = 0; i < 6; i++) { LS_CHECK(wait_row(&r)); LS_CHECK(abs(peak(&r, p.bins) - column(&p, 2441e6)) <= 1); }
    LS_EQ_UINT(r.row_us, 18000);
    ls_c6_run_status_t st;
    LS_CHECK(ls_c6_run_status(&st)); LS_CHECK(st.looks >= 18); LS_EQ_INT(st.gain, 42); LS_EQ_INT(st.error, 0);
    ls_c6_run_stop();
    LS_CHECK(!ls_c6_run_row(&r)); LS_CHECK(!ls_c6_run_status(&st));
    LS_EQ_INT(atomic_load(&g_deleted), 1); LS_EQ_INT(atomic_load(&g_rushed), 0);
}

LS_CASE(stop_waits_for_the_look_and_no_poll_follows)
{
    fresh();
    const ls_c6_wf_plan_t p = live(2437, 80000000);
    static ls_c6_row_t r;
    for (int i = 0; i < 60; i++) {
        ask(&p, 2450e6);
        LS_CHECK(ls_c6_run_start(&p, poll_c6));
        if (i % 3 == 1) LS_CHECK(wait_row(&r));
        if (i % 3 == 2) nap(i % 7);
        ls_c6_run_stop();
        const int polls = atomic_load(&g_polls);
        if (i % 10 == 0) nap(5);
        LS_EQ_INT(atomic_load(&g_polls), polls);
        ls_c6_run_stop();                                 /* a second time is nothing */
    }
    LS_EQ_INT(atomic_load(&g_made), 60); LS_EQ_INT(atomic_load(&g_deleted), 60); LS_EQ_INT(atomic_load(&g_deleted_awake), 0);
}

LS_CASE(another_span_while_a_look_is_running)
{
    fresh();
    static ls_c6_row_t r;
    const ls_c6_wf_plan_t wide = live(2437, 80000000), narrow = live(2412, 16000000);
    ask(&wide, 2460e6);
    LS_CHECK(ls_c6_run_start(&wide, poll_c6));
    LS_CHECK(wait_row(&r));
    for (int i = 0; i < 40; i++) {
        const ls_c6_wf_plan_t *p = i & 1 ? &wide : &narrow;
        const double hz = i & 1 ? 2460e6 : 2415e6;
        atomic_store(&g_inside, 0); atomic_store(&g_hold, 1);
        for (int k = 0; !atomic_load(&g_inside) && k < 4000; k++) { (void)ls_c6_run_row(&r); nap(1); }
        LS_CHECK(atomic_load(&g_inside));                 /* it has a look of the old plan in hand */
        ask(p, hz);
        LS_CHECK(ls_c6_run_start(p, poll_c6));
        LS_CHECK(!ls_c6_run_row(&r));                     /* nothing of the old one waits */
        atomic_store(&g_hold, 0);
        LS_CHECK(wait_row(&r));                           /* and the first to come is the new one's */
        LS_CHECK(abs(peak(&r, p->bins) - column(p, hz)) <= 1);
    }
    LS_EQ_INT(atomic_load(&g_made), 1);                   /* one worker for all of it */
    ls_c6_run_stop();
}

LS_CASE(rows_waiting_for_a_slow_frame_go_with_their_plan)
{
    fresh();
    static ls_c6_row_t r;
    const ls_c6_wf_plan_t wide = live(2437, 80000000), narrow = live(2412, 16000000);
    ask(&wide, 2460e6);
    LS_CHECK(ls_c6_run_start(&wide, poll_c6));
    nap(400);                                             /* as many as there is room for */
    ask(&narrow, 2415e6);
    LS_CHECK(ls_c6_run_start(&narrow, poll_c6));
    LS_CHECK(wait_row(&r));
    LS_CHECK(abs(peak(&r, narrow.bins) - column(&narrow, 2415e6)) <= 1);
    ls_c6_run_stop();
}

LS_CASE(the_same_plan_again_starts_over)
{
    fresh();
    static ls_c6_row_t r;
    const ls_c6_wf_plan_t p = live(2437, 40000000);
    ask(&p, 2440e6);
    LS_CHECK(ls_c6_run_start(&p, poll_c6)); LS_CHECK(wait_row(&r));
    ls_c6_run_status_t st;
    atomic_store(&g_hold, 1);
    LS_CHECK(ls_c6_run_start(&p, poll_c6));               /* a gain change asks for this */
    LS_CHECK(ls_c6_run_status(&st)); LS_EQ_UINT(st.looks, 0); LS_CHECK(!ls_c6_run_row(&r));
    atomic_store(&g_hold, 0);
    LS_CHECK(wait_row(&r));
    ls_c6_run_stop();
}

LS_CASE(nobody_reads_so_the_c6_is_left_alone)
{
    fresh();
    static ls_c6_row_t r;
    const ls_c6_wf_plan_t p = live(2437, 80000000);
    ask(&p, 2440e6);
    LS_CHECK(ls_c6_run_start(&p, poll_c6)); LS_CHECK(wait_row(&r));
    nap(300);                                             /* four rows wait, no look is asked for */
    int polls = atomic_load(&g_polls); nap(30);
    LS_EQ_INT(atomic_load(&g_polls), polls);
    int n = 0; while (ls_c6_run_row(&r)) if (++n > 20) break;
    LS_CHECK(n >= 4); LS_CHECK(wait_row(&r));             /* and it goes on when read again */
    pthread_mutex_lock(&g_c6); g_error = 1; pthread_mutex_unlock(&g_c6);   /* a C6 that has nothing to say */
    nap(20); while (ls_c6_run_row(&r)) { }
    atomic_fetch_add(&g_tick, 5000); nap(20);
    polls = atomic_load(&g_polls); nap(30);
    LS_EQ_INT(atomic_load(&g_polls), polls);              /* so the C6 returns to Wi-Fi */
    ls_c6_run_stop();
}

LS_CASE(errors_and_no_memory)
{
    fresh();
    static ls_c6_row_t r;
    ls_c6_run_status_t st;
    const ls_c6_wf_plan_t p = live(2437, 80000000);
    g_no_task = true;
    LS_CHECK(!ls_c6_run_start(&p, poll_c6)); LS_CHECK(!ls_c6_run_status(&st));
    g_no_task = false;
    ask(&p, 2440e6);
    LS_CHECK(ls_c6_run_start(&p, poll_c6)); LS_CHECK(wait_row(&r));
    pthread_mutex_lock(&g_c6); g_error = LAP_RX_EIO; pthread_mutex_unlock(&g_c6);
    st.error = 0;
    for (int i = 0; i < 2000 && !st.error; i++) { while (ls_c6_run_row(&r)) { } LS_CHECK(ls_c6_run_status(&st)); nap(1); }
    LS_EQ_INT(st.error, LAP_RX_EIO);
    ask(&p, 2440e6);
    LS_CHECK(ls_c6_run_start(&p, poll_c6));
    LS_CHECK(wait_row(&r)); LS_CHECK(ls_c6_run_status(&st)); LS_EQ_INT(st.error, 0);
    ls_c6_run_stop();
}
