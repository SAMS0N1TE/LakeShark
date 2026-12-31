/* The task that holds the RTL-SDR for FALLS: rows come, a sweep's first pass
   fills from the left, another view is taken up at once, the gain is the
   user's or automatic, and the dongle is let go. Real threads; the test plays
   the dongle, which goes on giving the old tune for a moment after a new one. */
#include "ls_test.h"
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "ls_wf_source.h"
#include "radio_endpoint.h"

static void nap(int ms) { nanosleep(&(struct timespec){ .tv_nsec = ms * 1000000L }, NULL); }
static struct { pthread_t thread; TaskFunction_t fn; void *arg; atomic_bool suspended; } T;
static atomic_int g_tasks;
static void *body(void *a) { (void)a; T.fn(T.arg); return NULL; }
static BaseType_t t_create(TaskFunction_t fn, const char *name, uint32_t stack, void *arg, UBaseType_t prio, TaskHandle_t *out,
                           BaseType_t core, UBaseType_t caps)
{
    (void)name; (void)stack; (void)caps;
    LS_EQ_INT(0, core);
    LS_CHECK(prio <= 2);
    T.fn = fn; T.arg = arg;
    atomic_store(&T.suspended, false);
    *out = (TaskHandle_t)&T;
    if (pthread_create(&T.thread, NULL, body, NULL)) return pdFAIL;
    atomic_fetch_add(&g_tasks, 1);
    return pdPASS;
}
static void t_suspend(TaskHandle_t t) { (void)t; atomic_store(&T.suspended, true); pthread_exit(NULL); }
static eTaskState t_state(TaskHandle_t t) { (void)t; return atomic_load(&T.suspended) ? eSuspended : eRunning; }
static void t_delete(TaskHandle_t t) { (void)t; pthread_join(T.thread, NULL); atomic_fetch_sub(&g_tasks, 1); }
static void t_delay(TickType_t n) { (void)n; nap(1); }
static int64_t t_us(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (int64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000; }

#define LS_RTL_RUN_TEST 1
#define xTaskCreatePinnedToCoreWithCaps t_create
#define vTaskSuspend t_suspend
#define vTaskDeleteWithCaps t_delete
#define eTaskGetState t_state
#define vTaskDelay t_delay
#define esp_timer_get_time t_us
#include "ls_rtl_run.c"

/* The dongle. */
static atomic_bool g_busy, g_dead;
static atomic_int g_held, g_streaming, g_hops, g_configs, g_gain, g_gains, g_hop_mode;
static atomic_uint g_rate, g_center, g_old, g_stale, g_lost;
static double g_hz = 155250700;
static int g_amp = 20;
static ls_radio_session_t *const S = (ls_radio_session_t *)&g_held;
ls_radio_err_t ls_radio_acquire(const char *owner, const ls_radio_requirements_t *need, ls_radio_session_t **out)
{
    LS_EQ_STR("falls", owner);
    LS_EQ_STR(LS_RADIO_ENDPOINT_RTL_USB, need->preferred_endpoint_id);
    if (atomic_load(&g_busy)) return LS_RADIO_ERR_BUSY;
    LS_EQ_INT(0, atomic_exchange(&g_held, 1));
    *out = S;
    return LS_RADIO_OK;
}
void ls_radio_release(ls_radio_session_t *s) { (void)s; atomic_store(&g_streaming, 0); atomic_store(&g_hop_mode, 0); LS_EQ_INT(1, atomic_exchange(&g_held, 0)); }
ls_radio_err_t ls_radio_iq_configure(ls_radio_session_t *s, const ls_radio_iq_config_t *c, ls_radio_iq_config_t *got)
{
    (void)s;
    LS_EQ_INT(0, atomic_load(&g_streaming));
    atomic_store(&g_rate, c->sample_rate_hz); atomic_store(&g_center, (unsigned)c->center_hz); atomic_store(&g_gain, c->gain_tenths_db);
    atomic_fetch_add(&g_configs, 1);
    *got = *c;
    got->gain_tenths_db -= 4;            /* the tuner has steps of its own */
    return LS_RADIO_OK;
}
ls_radio_err_t ls_radio_iq_set_gain(ls_radio_session_t *s, ls_radio_gain_mode_t m, int t, int *got)
{ (void)s; LS_EQ_INT(LS_RADIO_GAIN_MANUAL, m); atomic_store(&g_gain, t); atomic_fetch_add(&g_gains, 1); *got = t - 4; return LS_RADIO_OK; }
ls_radio_err_t ls_radio_iq_start(ls_radio_session_t *s) { (void)s; atomic_store(&g_streaming, 1); atomic_store(&g_stale, 0); return LS_RADIO_OK; }
ls_radio_err_t ls_radio_iq_stop(ls_radio_session_t *s) { (void)s; atomic_store(&g_streaming, 0); atomic_store(&g_hop_mode, 0); return LS_RADIO_OK; }
static rx_meter_t g_meter;
rx_meter_t *rx_rtl_meter(void) { return &g_meter; }
void rtl_adapter_hop_mode(bool on) { atomic_store(&g_hop_mode, on); }
ls_radio_err_t ls_radio_iq_retune(ls_radio_session_t *s, uint64_t hz, bool fast, uint64_t *at)
{
    (void)s; (void)fast;
    LS_CHECK(atomic_load(&g_hop_mode));
    atomic_store(&g_old, atomic_load(&g_center)); atomic_store(&g_center, (unsigned)hz); atomic_store(&g_stale, 16384);
    atomic_fetch_add(&g_hops, 1);
    *at = hz;
    return LS_RADIO_OK;
}
ls_radio_err_t ls_radio_iq_read_observed(ls_radio_session_t *s, void *dst, size_t bytes, uint32_t ms, size_t *got, ls_radio_iq_read_receipt_t *r)
{
    (void)s; (void)ms;
    static uint32_t seed = 3;
    static double n;
    memset(r, 0, sizeof(*r));
    if (atomic_load(&g_dead)) { nap(1); return LS_RADIO_ERR_DISCONNECTED; }
    LS_CHECK(atomic_load(&g_streaming));
    if (bytes > 6000) bytes = 6000;
    unsigned stale = atomic_load(&g_stale);
    if (stale && bytes > stale) bytes = stale;
    const unsigned mid = stale ? atomic_load(&g_old) : atomic_load(&g_center);
    atomic_store(&g_stale, stale - (stale ? (unsigned)bytes : 0));
    const double off = g_hz - mid, rate = atomic_load(&g_rate);
    const float amp = fabs(off) < rate / 2 ? (float)g_amp : 0;
    uint8_t *o = dst;
    for (size_t i = 0; i + 1 < bytes; i += 2, n++) {
        const float a = (float)(2 * M_PI * fmod(off * n / rate, 1.0));
        float v[2] = { amp * cosf(a), amp * sinf(a) };
        for (int k = 0; k < 2; k++) {
            for (int j = 0; j < 4; j++) { seed = seed * 1664525u + 1013904223u; v[k] += ((float)(seed >> 8) / 16777216.f - .5f) * 6; }
            v[k] += 127.5f;
            o[i + (size_t)k] = (uint8_t)(v[k] < 0 ? 0 : v[k] > 255 ? 255 : v[k] + .5f);
        }
    }
    *got = bytes;
    r->transport.ring_rejected_bytes = atomic_load(&g_lost);
    return LS_RADIO_OK;
}

static const ls_wf_rtl_ops_t *O;
void ls_wf_source_rtl_register(const ls_wf_rtl_ops_t *ops) { O = ops; }

static ls_wf_rtl_row_t ROW;
static bool next(uint32_t lo, uint32_t hi, int gain, bool done)
{
    for (int i = 0; i < 4000; i++) {
        LS_CHECK(O->want(lo, hi, 568, gain));
        const int got = O->row(&ROW);
        if (got > 0 && ROW.done >= done) return true;
        nap(1);
    }
    return false;
}
static int top(void) { int b = 0; for (int i = 0; i < ROW.n; i++) if (ROW.db[i] > ROW.db[b]) b = i; return b; }
static void begin(void)
{
    ls_rtl_run_end();
    atomic_store(&g_busy, false); atomic_store(&g_dead, false); atomic_store(&g_lost, 0);
    g_amp = 20;
    ls_rtl_source_register(true);
}
static void gone(void) { O->stop(); ls_rtl_run_end(); LS_EQ_INT(0, atomic_load(&g_held)); LS_EQ_INT(0, atomic_load(&g_tasks)); }

LS_CASE(a_sweep_puts_a_carrier_in_one_place_and_not_where_the_last_tune_was)
{
    begin();
    for (int i = 0; i < 4; i++) {
        LS_CHECK(next(150000000, 162000000, 400, true));
        LS_EQ_INT(568, ROW.n);
        LS_CHECK_MSG(abs(top() - (int)(5250000.0 * 568 / 12e6)) <= 1, "column %d", top());
        int loud = 0;
        for (int c = 0; c < 568; c++) loud += ROW.db[c] > ROW.db[top()] - 20;
        LS_CHECK_MSG(loud <= 4, "%d loud columns", loud);
    }
    LS_EQ_INT(400, atomic_load(&g_gain));
    gone();
}

LS_CASE(another_view_is_taken_up_and_no_row_of_the_old_one_comes)
{
    begin();
    LS_CHECK(next(150000000, 162000000, 400, true));
    const int configs = atomic_load(&g_configs);
    for (int i = 0; i < 5; i++) {
        LS_CHECK(next(154050000, 156450000, 400, true));
        LS_EQ_UINT(154050000, ROW.lo);
        LS_CHECK(abs(top() - 284) <= 1);
    }
    LS_CHECK(atomic_load(&g_configs) > configs);           /* another rate */
    const int same = atomic_load(&g_configs);
    LS_CHECK(next(154250000, 156650000, 400, true));
    LS_EQ_INT(same, atomic_load(&g_configs));              /* only another tune */
    LS_CHECK_MSG(abs(top() - 236) <= 1, "column %d", top());
    /* A closer look at it. */
    LS_CHECK(next(155212500, 155287500, 400, true));
    LS_CHECK(abs(top() - 289) <= 1);
    LS_CHECK(ROW.points >= 568);
    gone();
}

LS_CASE(it_waits_for_the_dongle_and_says_so)
{
    begin();
    atomic_store(&g_busy, true);
    LS_CHECK(O->want(150000000, 162000000, 568, 0));
    nap(100);
    LS_CHECK(O->want(150000000, 162000000, 568, 0));
    LS_EQ_INT(-1, O->row(&ROW));
    LS_EQ_STR("RTL-SDR is changing over", ROW.note);
    atomic_store(&g_busy, false);
    LS_CHECK(next(150000000, 162000000, 0, true));
    atomic_store(&g_dead, true);                           /* pulled out and put back */
    nap(300);
    atomic_store(&g_dead, false);
    LS_CHECK(next(150000000, 162000000, 0, true));
    LS_CHECK(next(150000000, 162000000, 0, true));
    gone();
}

LS_CASE(automatic_gain_goes_down_where_the_converter_clips)
{
    begin();
    g_amp = 200;
    LS_CHECK(next(154050000, 156450000, 0, true));
    for (int i = 0; i < 12; i++) LS_CHECK(next(154050000, 156450000, 0, true));
    LS_CHECK_MSG(atomic_load(&g_gain) == 0, "gain %d", atomic_load(&g_gain));
    LS_CHECK(g_meter.automatic);
    /* A gain chosen by hand is that gain, clipping or not. */
    LS_CHECK(next(154050000, 156450000, 254, true));
    LS_CHECK(next(154050000, 156450000, 254, true));
    LS_CHECK(next(154050000, 156450000, 254, true));
    LS_EQ_INT(254, atomic_load(&g_gain));
    /* And is set once: each time costs a tenth of a second's samples. */
    LS_CHECK(!g_meter.automatic);
    const int sets = atomic_load(&g_gains);
    for (int i = 0; i < 6; i++) LS_CHECK(next(154050000, 156450000, 254, true));
    LS_EQ_INT(sets, atomic_load(&g_gains));
    gone();
}

LS_CASE(samples_usb_lost_are_said_and_the_dongle_rests_when_nobody_looks)
{
    begin();
    LS_CHECK(next(154050000, 156450000, 400, true));
    LS_CHECK_MSG(strstr(ROW.note, " dBFS") && !strstr(ROW.note, "lost"), "%s", ROW.note);
    /* A stray block is counted and no more; a real share is said while it lasts. */
    atomic_store(&g_lost, 16384);
    for (int64_t t = esp_timer_get_time(); esp_timer_get_time() - t < 4500000;) {
        LS_CHECK(next(154050000, 156450000, 400, true));
        LS_CHECK_MSG(!strstr(ROW.note, "lost"), "%s", ROW.note);
    }
    bool said = false;
    for (int64_t t = esp_timer_get_time(); esp_timer_get_time() - t < 4500000;) {
        atomic_fetch_add(&g_lost, 1 << 20);
        LS_CHECK(next(154050000, 156450000, 400, true));
        said |= strstr(ROW.note, " dBFS  lost ") != NULL;
    }
    LS_CHECK(said);
    for (int64_t t = esp_timer_get_time(); esp_timer_get_time() - t < 4500000;) LS_CHECK(next(154050000, 156450000, 400, true));
    LS_CHECK_MSG(!strstr(ROW.note, "lost"), "%s", ROW.note);
    char t[160];
    O->status(t, sizeof(t));
    LS_CHECK_MSG(strstr(t, "lost=") && !strstr(t, "lost=0"), "%s", t);
    for (int i = 0; i < 1500 && atomic_load(&g_held); i++) nap(1);
    LS_EQ_INT(0, atomic_load(&g_held));
    LS_CHECK(next(154050000, 156450000, 400, true));
    gone();
}

LS_CASE(it_stops_and_starts_again)
{
    begin();
    for (int i = 0; i < 6; i++) {
        LS_CHECK(next(150000000, 162000000, 400, i & 1));
        O->stop();
        ls_rtl_source_register(false);
        ls_rtl_source_register(true);
    }
    gone();
}
