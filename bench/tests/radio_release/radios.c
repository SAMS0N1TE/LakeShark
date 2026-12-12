#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
TaskHandle_t rr_current_task(void);
#define xTaskGetCurrentTaskHandle rr_current_task
#include "../radios_host.c"
