/* see ls_nvs_safe.h for why this exists. */

#include "ls_nvs_safe.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_memory_utils.h"
#include "esp_timer.h"
#include "ls_flash_task.h"

static const char *TAG = "ls_nvs";

typedef struct {
    ls_nvs_fn_t       fn;
    void             *ctx;
    esp_err_t         err;
    SemaphoreHandle_t done;
} ls_nvs_job_t;

static StackType_t s_worker_stack[LS_NVS_WORKER_STACK_BYTES]
    __attribute__((aligned(16)));
static StaticTask_t s_worker_tcb;
static StaticSemaphore_t s_worker_lock_storage;
static SemaphoreHandle_t s_worker_lock;

static unsigned s_active;
bool ls_nvs_active(void)
{
    return __atomic_load_n(&s_active, __ATOMIC_RELAXED) != 0;
}

static esp_err_t invoke(ls_nvs_fn_t fn, void *ctx)
{
    __atomic_add_fetch(&s_active, 1, __ATOMIC_RELAXED);
    esp_err_t err = fn(ctx);
    __atomic_sub_fetch(&s_active, 1, __ATOMIC_RELAXED);
    return err;
}

static void ls_nvs_worker(void *arg)
{
    ls_nvs_job_t *j = (ls_nvs_job_t *)arg;
    j->err = j->fn ? invoke(j->fn, j->ctx) : ESP_ERR_INVALID_ARG;
    xSemaphoreGive(j->done);
    /* Suspend after publishing the result so the caller can safely delete the
       transient task before another dispatch reuses its static storage. */
    vTaskSuspend(NULL);
}

esp_err_t ls_nvs_init(void)
{
    if (s_worker_lock) return ESP_OK;
    s_worker_lock = xSemaphoreCreateMutexStatic(&s_worker_lock_storage);
    if (!s_worker_lock) {
        ESP_LOGE(TAG, "static NVS dispatch lock initialization failed");
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

/* The timed task's own counters: written and taken by that task only. A
   DRAM-stack task (the UI's) runs its jobs inline in ls_nvs_run, so both
   ways in are timed, and the outer one alone when they nest. */
static void *volatile s_timed_task;
static uint32_t s_timed_us;
static bool s_timed_in;
void ls_nvs_time_task(void *task) { s_timed_task = task; }
uint32_t ls_nvs_time_take_us(void)
{
    const uint32_t us = s_timed_us;
    s_timed_us = 0;
    return us;
}
static bool timed_begin(int64_t *t0)
{
    if (!s_timed_task || s_timed_in || xTaskGetCurrentTaskHandle() != (TaskHandle_t)s_timed_task)
        return false;
    s_timed_in = true;
    *t0 = esp_timer_get_time();
    return true;
}
static void timed_end(int64_t t0)
{
    s_timed_us += (uint32_t)(esp_timer_get_time() - t0);
    s_timed_in = false;
}
static esp_err_t nvs_call(ls_nvs_fn_t fn, void *ctx, unsigned stack_bytes);
esp_err_t ls_nvs_call(ls_nvs_fn_t fn, void *ctx, unsigned stack_bytes)
{
    int64_t t0;
    if (!timed_begin(&t0)) return nvs_call(fn, ctx, stack_bytes);
    const esp_err_t err = nvs_call(fn, ctx, stack_bytes);
    timed_end(t0);
    return err;
}
static esp_err_t nvs_call(ls_nvs_fn_t fn, void *ctx, unsigned stack_bytes)
{
    if (!fn) return ESP_ERR_INVALID_ARG;
    if (!s_worker_lock) {
        ESP_LOGE(TAG, "NVS worker used before ls_nvs_init - not persisted");
        return ESP_ERR_INVALID_STATE;
    }
    if (stack_bytes == 0) stack_bytes = LS_NVS_WORKER_STACK_BYTES;
    if (stack_bytes > sizeof(s_worker_stack)) return ESP_ERR_INVALID_SIZE;

    /* Background probes use this stack for file reads too. At priority
       5 a wait on FAT lent carto-idle that priority over ls_tui (4).
       Stay below the UI and on sd_txn's background path (ls_sdcard.c).
       Check before taking the lock, which can itself lend priority. */
    const UBaseType_t priority = uxTaskPriorityGet(NULL) < 4 ? 3 : 5;
    if (xSemaphoreTake(s_worker_lock, portMAX_DELAY) != pdTRUE)
        return ESP_ERR_INVALID_STATE;

    /* The job lives on the caller's stack and the caller blocks until the
       worker is finished with it, so it cannot go out of scope underneath.
       The worker only ever touches it before giving the semaphore. */
    ls_nvs_job_t j = { .fn = fn, .ctx = ctx, .err = ESP_FAIL };
    StaticSemaphore_t done_storage;

    j.done = xSemaphoreCreateBinaryStatic(&done_storage);
    if (!j.done) {
        xSemaphoreGive(s_worker_lock);
        return ESP_ERR_NO_MEM;
    }

    /* INTERNAL alone includes P4 TCM (0x30100000-0x30102000), but
       IDF 5.4.3's cache-off assertion accepts DRAM (0x4ff00000-0x4ffc0000),
       not TCM. The complete statically reserved stack range is checked by
       ls_flash_task_create_static before every dispatch. */
    TaskHandle_t worker = ls_flash_task_create_static(
        ls_nvs_worker, "ls_nvs", stack_bytes, &j, priority, s_worker_stack,
        &s_worker_tcb, tskNO_AFFINITY);
    if (!worker) {
        vSemaphoreDelete(j.done);
        xSemaphoreGive(s_worker_lock);
        ESP_LOGW(TAG, "cache-safe static NVS worker unavailable - not persisted");
        return ESP_ERR_NO_MEM;
    }

    xSemaphoreTake(j.done, portMAX_DELAY);
    /* Completion can wake this caller on the other core before the worker
       reaches vTaskSuspend. IDF defers deletion of a running task to idle;
       reusing its static TCB/stack then corrupts the termination list. Wait
       until it is no longer running, so deletion completes synchronously.
       This private worker is never resumed by another task. */
    while (eTaskGetState(worker) != eSuspended) vTaskDelay(1);
    ls_flash_task_delete_static(worker);
    vSemaphoreDelete(j.done);
    xSemaphoreGive(s_worker_lock);
    return j.err;
}

bool __attribute__((noinline)) ls_nvs_stack_is_flash_safe(void)
{
    volatile int marker = 0;
    return esp_ptr_in_dram((const void *)&marker);
}

esp_err_t ls_nvs_run(ls_nvs_fn_t fn, void *ctx, unsigned stack_bytes)
{
    if (!fn) return ESP_ERR_INVALID_ARG;
    int64_t t0;
    const bool timed = timed_begin(&t0);
    const esp_err_t err = ls_nvs_stack_is_flash_safe() ? invoke(fn, ctx) : nvs_call(fn, ctx, stack_bytes);
    if (timed) timed_end(t0);
    return err;
}
