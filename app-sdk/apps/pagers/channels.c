/* SPDX-License-Identifier: GPL-3.0-only */
#include "channels.h"
#include <string.h>

pager_channel_t pager_plan[PLAN_MAX];
static int count;

int pager_plan_find(uint32_t hz)
{
    for (int i = 0; i < count; ++i) if (pager_plan[i].hz == hz) return i;
    return -1;
}

static void add(uint32_t hz)
{
    if (count < PLAN_MAX && pager_plan_find(hz) < 0) pager_plan[count++].hz = hz;
}

int pager_plan_init(void)
{
    /* Common nationwide, high VHF and restaurant channels lead each pass.
       The two 900 MHz rasters follow PAGER RECON's UHF plan. */
    static const uint32_t priority[] = {
        929612500, 931937500, 929937500, 931312500, 931887500,
        152240000, 152840000, 158100000, 158700000,
        467750000, 457575000, 462750000, 462775000
    };
    memset(pager_plan,0,sizeof(pager_plan));
    count = 0;
    for (unsigned i = 0; i < sizeof(priority)/sizeof(priority[0]); ++i) add(priority[i]);
    for (int i = 0; i < 8; ++i) add(467750000u + 25000u*i);
    for (int i = 0; i < 4; ++i) add(457525000u + 25000u*i);
    for (int i = 0; i < 40; ++i) {
        add(929012500u + 25000u*i);
        add(931012500u + 25000u*i);
    }
    /* Part 22.561 paired VHF base channels can also carry one-way pages. */
    for (int i = 0; i < 7; ++i) add(152030000u + 30000u*i);
    for (int i = 0; i < 11; ++i) add(152510000u + 30000u*i);
    return count;
}
