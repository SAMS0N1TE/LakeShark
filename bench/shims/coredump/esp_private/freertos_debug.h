#pragma once
#include "freertos/task.h"
typedef struct { void *pxTCB; uint32_t *pxTopOfStack; uint32_t *pxEndOfStack; } TaskSnapshot_t;
typedef struct { unsigned uxCurrentListIndex; void *pxNextListItem; TaskHandle_t pxTaskHandle; } TaskIterator_t;
int vTaskGetSnapshot(TaskHandle_t h, TaskSnapshot_t *out);
