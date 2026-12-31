/* SPDX-License-Identifier: GPL-3.0-only */
#ifndef PAGERS_CHANNELS_H
#define PAGERS_CHANNELS_H
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint32_t hz, visits, holds, pages;
    float over;                 /* measured: dB over the noise, 0 and more */
    float top;                  /* the most of it so far */
    uint32_t looks, looked;     /* measurements, and when the last one was */
    uint32_t round;             /* the AUTO round that measured it */
    bool pocsag, flex;          /* what was heard there */
} pager_channel_t;
enum { PLAN_MAX = 128 };
extern pager_channel_t pager_plan[PLAN_MAX];
int pager_plan_init(void);
int pager_plan_find(uint32_t hz);
#endif
