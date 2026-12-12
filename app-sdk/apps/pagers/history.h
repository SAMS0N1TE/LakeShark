/* SPDX-License-Identifier: GPL-3.0-only */
#ifndef PAGERS_HISTORY_H
#define PAGERS_HISTORY_H
#include "decoder.h"
typedef struct {
    pager_page_t page;
    uint32_t hz, ms;
    char time[24], source[12];
} pager_record_t;
typedef struct { uint64_t address; uint32_t count; int protocol; } pager_cap_t;
enum { PAGER_FROM_CHIP = 0x10000 };
void pager_history_init(void);
void pager_history_add(const pager_page_t *page, uint32_t hz, unsigned flags);
const pager_record_t *pager_history_get(int newest_first);
const pager_cap_t *pager_cap_get(int i);
void pager_log_pump(void);
void pager_log_status(char *out, int size);
#endif
