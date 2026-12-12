/* The production radio lease (components/meshcore/ls_mesh.cpp) for
   test_radio_release. Which task is asking is the test's choice, not the
   host thread's: every app in a case is a task id on one thread. */
#define xTaskGetCurrentTaskHandle rr_current_task
extern "C" {
#include "esp_timer.h"
#include "esp_random.h"
}
#include "freertos/task.h"
#include <sys/stat.h>
#include <mutex>
extern "C" UBaseType_t uxTaskGetStackHighWaterMark(TaskHandle_t);
static int rr_mkdir(const char *, int) { return 0; }
#define mkdir(path, mode) rr_mkdir(path, mode)
static std::recursive_mutex rr_mutex;
#undef portENTER_CRITICAL
#undef portEXIT_CRITICAL
#define portENTER_CRITICAL(mux) rr_mutex.lock()
#define portEXIT_CRITICAL(mux) rr_mutex.unlock()
#include "../../../components/meshcore/ls_mesh.cpp"
#undef mkdir

extern "C" UBaseType_t uxTaskGetStackHighWaterMark(TaskHandle_t) { return 8192; }
extern "C" void ls_radios_test_lock(void) { rr_mutex.lock(); }
extern "C" void ls_radios_test_unlock(void) { rr_mutex.unlock(); }

/* No MeshCore task: a paused mesh is one somebody holds the radio from. */
extern "C" void rr_lease_reset(void)
{
    s_task = nullptr;
    ls_radios_reset();
}
extern "C" bool rr_mesh_paused(void) { return ls_radio_claimed(ls_radio_main()); }
/* MeshCore has just sent (an advert, a DM and its retries): it wants the
   chip for MESH_TX_WANT_US. */
extern "C" void rr_mesh_sent(void) { ls_radio_want_for(ls_radio_main(), MESH_TX_WANT_US); }
static bool rr_in(const ls_radio_holders_t *h, uintptr_t task)
{
    for (unsigned i = 0; i < h->count; i++) if (h->task[i] == task) return true;
    return false;
}
/* 1 foreground, 2 background, 0 neither. */
extern "C" int rr_lease_of(uintptr_t task)
{
    ls_radio_holders_t fg, bg;
    ls_radio_holders_copy(ls_radio_main(), &fg, &bg);
    return rr_in(&fg, task) ? 1 : rr_in(&bg, task) ? 2 : 0;
}
extern "C" void rr_lease_describe(char *out, size_t len)
{
    ls_radio_t *r = ls_radio_main();
    ls_radio_holders_t fg, bg;
    ls_radio_holders_copy(r, &fg, &bg);
    snprintf(out, len, "fg=%u bg=%u paused=%d front=%d bg_allowed=%d", fg.count, bg.count,
             (int)ls_radio_claimed(r), (int)ls_radio_front_wanted(r), (int)ls_radio_bg_allowed(r));
}
