#pragma once
#include <stdint.h>
#define pdTRUE 1
#define pdFALSE 0
typedef struct { uint8_t bytes[352]; } StaticTask_t;      /* the P4 build's TCB, read from a dump */
