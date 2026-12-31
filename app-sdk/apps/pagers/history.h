/* SPDX-License-Identifier: GPL-3.0-only */
#ifndef PAGERS_HISTORY_H
#define PAGERS_HISTORY_H
#include "lap_pager.h"
typedef struct {
    lap_pager_page_t page;
    uint32_t hz, ms;
    char time[24], source[12];
    uint16_t times;             /* how often it was sent, the same words to the same number */
    uint16_t filled;            /* gaps another copy filled */
} pager_record_t;
/* A receiver that was paged. */
typedef struct {
    uint64_t address;
    uint32_t count, first_ms, last_ms, hz;
    uint32_t words, digits, tones;
    int protocol;
    uint16_t baud;
} pager_cap_t;
typedef struct { uint32_t ms; uint16_t cap; } pager_event_t;
enum { PAGER_FROM_CHIP = 0x10000 };
void pager_history_init(void);
void pager_history_add(const lap_pager_page_t *page, uint32_t hz, unsigned flags);
const pager_record_t *pager_history_get(int newest_first);
const pager_cap_t *pager_cap_get(int i);
int pager_cap_find(uint64_t address, int protocol);
/* Every page of the sitting (the last 2048), newest first. */
const pager_event_t *pager_event_get(int newest_first);
/* Paged together: the receiver that is called within 5 s of this one at least
   half the time, three times or more, and clearly more often than the traffic
   would make it by chance. -1 for none; times: how often. */
int pager_cap_with(int cap, int *times);
/* The usual time between two pages to it in ms, 0 for fewer than four. */
uint32_t pager_cap_every(int cap);
void pager_log_pump(void);
void pager_log_status(char *out, int size);
#endif
