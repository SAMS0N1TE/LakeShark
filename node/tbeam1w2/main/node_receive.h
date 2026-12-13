#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "node_cfg.h"
#include "../sdk/apps/pocsag/pg_dec.h"
#include "../../../components/apps/tui/ls_meters.h"

#define PAGER_KEEP 16

typedef struct {
    uint32_t capcode, hz, ms, day, seconds;
    uint16_t rate;
    uint32_t len;
    uint8_t func;
    char kind, text[PG_TEXT_MAX];
} node_page_t;

typedef struct {
    uint32_t hz, hits;
    bool scan;
} receive_tune_t;

receive_tune_t receive_tune(bool meter);

unsigned receive_pages(void);
bool receive_page(unsigned newest, node_page_t *out);
int receive_meter_order(uint8_t out[LSM_MAX]);
bool receive_meter(unsigned slot, lsm_meter_t *out);
static inline const char *receive_meter_proto(unsigned proto)
{
    switch(proto) {
    case LR433_P_ERT_SCM: return "SCM";
    case LR433_P_ERT_SCMPLUS: return "SCM+";
    case LR433_P_ERT_IDM: return "IDM";
    default: return "";
    }
}

void receive_pagers(const uint32_t *hz, unsigned n, unsigned rate, unsigned polarity, bool scan, bool counts,
                    const volatile bool *stop);
void receive_meters(uint32_t center, const volatile bool *stop);
void receive_stats(bool meters);
void receive_meter_channels(void);
