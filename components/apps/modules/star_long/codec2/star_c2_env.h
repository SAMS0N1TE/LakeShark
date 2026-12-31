/* Force-included: Codec 2 in single precision, its memory from PSRAM on the
   board. The bits and the sound stay within rounding of upstream. */
#pragma once
#include <math.h>
#include <stdlib.h>
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#define malloc(n) heap_caps_malloc(n,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT)
#endif
#define cos(x) cosf(x)
#define sin(x) sinf(x)
#define exp(x) expf(x)
#define log(x) logf(x)
#define log10(x) log10f(x)
#define pow(x,y) powf(x,y)
#define sqrt(x) sqrtf(x)
#define fabs(x) fabsf(x)
#define floor(x) floorf(x)
#define atan2(x,y) atan2f(x,y)
#define round(x) roundf(x)
#define ceil(x) ceilf(x)
