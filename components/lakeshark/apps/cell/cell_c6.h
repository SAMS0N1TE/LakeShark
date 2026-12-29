/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "cell_look.h"

/* 100 kHz downlink centres. Keep the LR and RTL plans independent. */
static inline bool cell_c6_lte_hz(uint32_t hz)
{
    if(hz%100000)return false;
    unsigned f=hz/100000;
    return (f>=19500 && f<19950) || (f>=20100 && f<20250) ||
           (f>=21100 && f<22000) || (f>=23000 && f<24000) ||
           (f>=24960 && f<26900);
}

typedef struct {
    bool pause_allowed;
    bool (*stop)(void *);
    void *arg;
    void (*progress)(unsigned, unsigned, unsigned, uint32_t);
    void (*found)(uint32_t, const cell_look_t *);
} cell_c6_io_t;
const char *cell_c6_scan(uint32_t only, const cell_c6_io_t *io);
