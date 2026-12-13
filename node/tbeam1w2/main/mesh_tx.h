#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "mesh_line.h"
#include "lr2021_iq.h"

#define MTX_QN 4
#define MTX_TRIP 70.0f
#define MTX_CLEAR 55.0f
#define MTX_STALE_MS 60000u
#define MTX_SEND_AGE_MS 2000u
#define MTX_TICK_MS 5000u
#define MTX_LBT_MAX_MS 3000u
#define MTX_DBM_MIN (-9)
#define MTX_DBM_MAX 22
#define MTX_LF_MAX_HZ 1500000000u
#define MTX_E_TIMEOUT (-116)

#define MTX_IRQ_PREAMBLE (1u << 5)
#define MTX_IRQ_HDR_ERR (1u << 9)
#define MTX_IRQ_RX_DONE (1u << 18)
#define MTX_IRQ_TX_DONE (1u << 19)
#define MTX_IRQ_CRC_ERR (1u << 22)

typedef enum { MTX_GO, MTX_DISARMED, MTX_HOT, MTX_NOJOB, MTX_NOPA, MTX_FULL, MTX_BAND } mtx_why;

typedef struct { uint16_t seq, len; uint8_t b[ML_FRAME_MAX]; } mtx_frame;

typedef struct {
    bool armed, by_link, latch, live, pa_ok;
    unsigned gen;
    int dbm;
    uint32_t hz, pa_ms;
    float pa;
    mtx_frame q[MTX_QN];
    unsigned head, n;
} mtx_state;

typedef struct { bool busy; uint32_t until, wait_from; } mtx_lbt;

void mtx_init(mtx_state *s);
const char *mtx_why_name(mtx_why w);
int mtx_parse_dbm(const char *arg, int *dbm);
void mtx_job(mtx_state *s, bool live, uint32_t hz);
mtx_why mtx_arm(mtx_state *s, int dbm, bool by_link, unsigned gen, float c, uint32_t now);
bool mtx_disarm(mtx_state *s);
bool mtx_link_lost(const mtx_state *s, bool link_up, unsigned gen);
mtx_why mtx_ready(const mtx_state *s);
mtx_why mtx_gate(mtx_state *s, float c, uint32_t now, bool *tripped);
bool mtx_tick(mtx_state *s, float c, uint32_t now);
mtx_why mtx_push(mtx_state *s, const ml_asm *a);
bool mtx_pop(mtx_state *s, mtx_frame *f);

void mtx_lbt_start(mtx_lbt *l, uint32_t now);
void mtx_lbt_irq(mtx_lbt *l, uint32_t irq, uint32_t now, uint32_t hold_ms);
bool mtx_lbt_go(const mtx_lbt *l, uint32_t now);

void mtx_pa_lf(int dbm, uint8_t cfg[3], uint8_t txp[2]);
int mtx_send(const lr2021_iq_hal *h, const mtx_frame *f, const ml_lora *lo, int dbm, unsigned rx_pre, uint32_t *took_ms);
