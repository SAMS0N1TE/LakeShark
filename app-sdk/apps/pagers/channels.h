/* SPDX-License-Identifier: GPL-3.0-only */
#ifndef PAGERS_CHANNELS_H
#define PAGERS_CHANNELS_H
#include <stdint.h>

typedef struct {
    uint32_t hz, visits, holds, pages;
} pager_channel_t;
enum { PLAN_MAX = 128 };
extern pager_channel_t pager_plan[PLAN_MAX];
int pager_plan_init(void);
int pager_plan_find(uint32_t hz);
#endif
