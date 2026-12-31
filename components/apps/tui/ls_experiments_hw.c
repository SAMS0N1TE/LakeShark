/* The board's half of ls_experiments.h: who may have the LoRa socket, taking
   it from MeshCore, and the worker task that runs the experiment. */
#include "esp_heap_caps.h"
#include "ls_experiments.h"

#include "esp_attr.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "ls_field.h"
#include "ls_lora.h"
#include "ls_mesh.h"
#include "ls_meters.h"
#include "experiments/rs41_store.h"

const char *ls_exp_hw_radio_busy(void)
{
    /* Parking drops the binding but retains the fitted capabilities. The
       experiment worker can wake that chip before checking its owners. */
    if (!ls_lora_present()) {
        if (!(ls_lora_fitted_caps() & LS_LORA_CAP_LORA))
            return "No LoRa chip answered in the socket";
        if (ls_lora_start() != ESP_OK || !ls_lora_present())
            return "LoRa radio did not wake";
    }
    if (ls_field_owned()) return "LoRa Labs owns the radio; turn DIRECT off first";
    /* P25 or ADS-B left listening on the chip gives it up to the take below. */
    const bool bg = ls_mesh_radio_bg();
    if (!bg && ls_lora_modes_active()) return "ADS-B has the LoRa chip in a Mode S session";
    if (ls_lora_scanning()) return "A sweep is using the LoRa chip";
    if (!bg && ls_lora_fsk_active()) return "An FSK session is using the LoRa chip";
    if (ls_lora_ook_active()) return "An OOK session is using the LoRa chip";
    return NULL;
}

/* A mesh node transmits for tens of milliseconds at a time, so the first
   ask often lands mid-frame: wait it out for a second, as `lora scan`
   does. */
bool ls_exp_hw_radio_take(void)
{
    const int64_t deadline = esp_timer_get_time() + 1000000;
    while (!ls_mesh_radio_hold(true) && esp_timer_get_time() < deadline)
        vTaskDelay(pdMS_TO_TICKS(10));
    if (ls_mesh_radio_held()) return true;
    ls_mesh_radio_hold(false);
    return false;
}

void ls_exp_hw_radio_give(void) { ls_mesh_radio_hold(false); }

/* The stack in PSRAM and the TCB in DRAM, created once and never deleted:
   a dynamic WithCaps task would take its TCB from the internal heap, which
   is nearly gone by the time the TUI runs. */
#define EXP_STACK_WORDS (6144 / sizeof(StackType_t))
/* Allocated at first wake, not static: built as an app module (ls_mod), this
   file's statics live in PSRAM, and FreeRTOS asserts on a PSRAM TCB. */
static StackType_t *s_stack;
static StaticTask_t *s_tcb; /* mod-lint: ok pointer only, the TCB is heap_caps INTERNAL */
static TaskHandle_t s_task;
/* 0 none yet, 1 being created, 2 running, 3 could not be created. */
static int s_task_state;
/* 0 working, 1 asked to end, 2 it has. */
static int s_end;

static void worker(void *arg)
{
    (void)arg;
    for (;;) {
        int asked = 1;
        if (__atomic_compare_exchange_n(&s_end, &asked, 2, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
            for (;;) vTaskSuspend(NULL);        /* ls_exp_release deletes it */
        if (ls_exp_service()) vTaskDelay(pdMS_TO_TICKS(2));
        else ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    }
}

bool ls_exp_hw_wake(void)
{
    int expect = 0;
    if (__atomic_compare_exchange_n(&s_task_state, &expect, 1, false,
                                    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        if (!s_tcb) s_tcb = heap_caps_calloc(1, sizeof(StaticTask_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT); /* mod-lint: ok internal TCB */
        if (!s_stack) s_stack = heap_caps_malloc(EXP_STACK_WORDS * sizeof(StackType_t), MALLOC_CAP_SPIRAM);
        s_task = s_tcb && s_stack
                     ? xTaskCreateStaticPinnedToCore(worker, /* mod-lint: ok internal TCB, PSRAM stack never writes flash */ "exp", EXP_STACK_WORDS, NULL, 2,
                                                     s_stack, s_tcb, tskNO_AFFINITY)
                     : NULL;
        __atomic_store_n(&s_task_state, s_task ? 2 : 3, __ATOMIC_RELEASE);
    }
    while (__atomic_load_n(&s_task_state, __ATOMIC_ACQUIRE) == 1) vTaskDelay(1);
    if (!s_task) return false;
    xTaskNotifyGive(s_task);
    return true;
}

/* The module is about to be taken out of memory (ls_mod.c): not while an
   experiment runs, nor while MAP can show a sonde kept here. The worker, which
   otherwise waits for good, is ended; the next wake makes another. */
bool ls_exp_release(void)
{
    if (ls_exp_running() || ls_exp_wanted() || ls_exp_busy() || rs41_store_any() || ls_mesh_radio_held()) return false;
    if (__atomic_load_n(&s_task_state, __ATOMIC_ACQUIRE) == 1) return false;
    if (s_task) {
        __atomic_store_n(&s_end, 1, __ATOMIC_RELEASE);
        xTaskNotifyGive(s_task);
        for (int i = 0; i < 100 && __atomic_load_n(&s_end, __ATOMIC_ACQUIRE) != 2; i++) vTaskDelay(pdMS_TO_TICKS(10));
        int asked = 1;
        if (__atomic_compare_exchange_n(&s_end, &asked, 0, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
            return false;                       /* saving to a slow card: another time */
        while (eTaskGetState(s_task) != eSuspended) vTaskDelay(1);
        vTaskDelete(s_task);
        s_task = NULL;
        heap_caps_free(s_stack); s_stack = NULL;
        heap_caps_free(s_tcb); s_tcb = NULL;
        s_end = 0;
    }
    ls_meters_end();
    ls_exp_screen_end();
    __atomic_store_n(&s_task_state, 0, __ATOMIC_RELEASE);
    return true;
}
