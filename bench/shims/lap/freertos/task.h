#pragma once
#include "FreeRTOS.h"
TaskHandle_t xTaskGetCurrentTaskHandle(void);
unsigned uxTaskGetStackHighWaterMark(TaskHandle_t task);
unsigned uxTaskPriorityGet(TaskHandle_t task);
int xPortGetCoreID(void);
/* Time only passes when somebody waits for it. */
static TickType_t s_shim_ticks __attribute__((unused));
static inline void vTaskDelay(TickType_t n) { s_shim_ticks += n; }
static inline TickType_t xTaskGetTickCount(void) { return s_shim_ticks; }
void vTaskSuspend(TaskHandle_t task);
void vTaskDelete(TaskHandle_t task);
typedef enum { eRunning, eReady, eBlocked, eSuspended, eDeleted, eInvalid } eTaskState;
eTaskState eTaskGetState(TaskHandle_t task);
unsigned ulTaskNotifyTake(int clear,unsigned wait);
void xTaskNotifyGive(TaskHandle_t task);
TaskHandle_t xTaskCreateStaticPinnedToCore(void (*fn)(void *),const char *name,unsigned stack,void *arg,unsigned priority,StackType_t *memory,StaticTask_t *tcb,int core);
