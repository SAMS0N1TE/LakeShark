#include "mesh_tx.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

static const struct { uint8_t duty, slices, power; } PA_LF[32] = {
    {1, 1, 8}, {2, 2, 1}, {2, 2, 3}, {2, 2, 5}, {1, 2, 13}, {2, 1, 13},
    {2, 2, 11}, {2, 2, 13}, {3, 1, 12}, {1, 1, 18}, {1, 1, 20}, {1, 1, 23},
    {1, 1, 27}, {1, 1, 33}, {1, 2, 26}, {1, 2, 31}, {1, 3, 27}, {1, 1, 37},
    {1, 2, 40}, {2, 1, 38}, {2, 2, 39}, {2, 4, 40}, {2, 7, 41}, {3, 2, 39},
    {3, 3, 39}, {3, 6, 38}, {4, 3, 37}, {4, 5, 37}, {4, 7, 38}, {5, 3, 37},
    {5, 6, 37}, {6, 7, 35},
};

void mtx_init(mtx_state *s)
{
    memset(s, 0, sizeof(*s));
    s->dbm = MTX_DBM_MIN;
    s->pa = NAN;
}

const char *mtx_why_name(mtx_why w)
{
    static const char *const N[] = {"go", "disarmed", "hot", "nojob", "nopa", "full", "band"};
    return (unsigned)w < sizeof(N) / sizeof(N[0]) ? N[w] : "?";
}

int mtx_parse_dbm(const char *arg, int *dbm)
{
    if(!arg) { *dbm = MTX_DBM_MIN; return 0; }
    char *e;
    const long x = strtol(arg, &e, 10);
    if(!*arg || *e || x < MTX_DBM_MIN || x > MTX_DBM_MAX) return -1;
    *dbm = (int)x;
    return 0;
}

static void seen(mtx_state *s, float c, uint32_t now)
{
    if(c != c) return;
    s->pa = c;
    s->pa_ms = now;
    s->pa_ok = true;
}

void mtx_job(mtx_state *s, bool live, uint32_t hz)
{
    s->live = live;
    s->hz = live ? hz : 0;
}

mtx_why mtx_arm(mtx_state *s, int dbm, bool by_link, unsigned gen, float c, uint32_t now)
{
    if(c != c) return MTX_NOPA;
    seen(s, c, now);
    if(c >= MTX_TRIP) s->latch = true;
    if(s->latch && c >= MTX_CLEAR) { s->armed = false; s->by_link = false; return MTX_HOT; }
    s->latch = false;
    s->dbm = dbm < MTX_DBM_MIN ? MTX_DBM_MIN : dbm > MTX_DBM_MAX ? MTX_DBM_MAX : dbm;
    s->by_link = by_link;
    s->gen = gen;
    s->armed = true;
    return MTX_GO;
}

bool mtx_disarm(mtx_state *s)
{
    const bool was = s->armed;
    s->armed = false;
    s->by_link = false;
    return was;
}

bool mtx_link_lost(const mtx_state *s, bool link_up, unsigned gen)
{
    return s->armed && s->by_link && (!link_up || gen != s->gen);
}

mtx_why mtx_ready(const mtx_state *s)
{
    if(s->latch) return MTX_HOT;
    if(!s->armed) return MTX_DISARMED;
    if(!s->live) return MTX_NOJOB;
    if(s->hz >= MTX_LF_MAX_HZ) return MTX_BAND;
    return MTX_GO;
}

mtx_why mtx_gate(mtx_state *s, float c, uint32_t now, bool *tripped)
{
    *tripped = false;
    const mtx_why w = mtx_ready(s);
    if(w != MTX_GO) return w;
    seen(s, c, now);
    if(c == c && c >= MTX_TRIP) {
        s->latch = true;
        s->armed = false;
        *tripped = true;
        return MTX_HOT;
    }
    if(c != c && (!s->pa_ok || now - s->pa_ms > MTX_STALE_MS)) return MTX_NOPA;
    return MTX_GO;
}

bool mtx_tick(mtx_state *s, float c, uint32_t now)
{
    if(c != c) return false;
    seen(s, c, now);
    if(c < MTX_TRIP || s->latch) return false;
    s->latch = true;
    s->armed = false;
    return true;
}

mtx_why mtx_push(mtx_state *s, const ml_asm *a)
{
    if(s->n >= MTX_QN) return MTX_FULL;
    mtx_frame *f = &s->q[(s->head + s->n) % MTX_QN];
    f->seq = a->seq;
    f->len = a->len > ML_FRAME_MAX ? ML_FRAME_MAX : a->len;
    memcpy(f->b, a->buf, f->len);
    s->n++;
    return MTX_GO;
}

bool mtx_pop(mtx_state *s, mtx_frame *f)
{
    if(!s->n) return false;
    *f = s->q[s->head];
    s->head = (s->head + 1) % MTX_QN;
    s->n--;
    return true;
}

void mtx_lbt_start(mtx_lbt *l, uint32_t now)
{
    l->wait_from = now;
}

void mtx_lbt_irq(mtx_lbt *l, uint32_t irq, uint32_t now, uint32_t hold_ms)
{
    if(irq & (MTX_IRQ_RX_DONE | MTX_IRQ_CRC_ERR | MTX_IRQ_HDR_ERR)) l->busy = false;
    else if(irq & MTX_IRQ_PREAMBLE) { l->busy = true; l->until = now + hold_ms; }
}

bool mtx_lbt_go(const mtx_lbt *l, uint32_t now)
{
    return !l->busy || (int32_t)(now - l->until) >= 0 || now - l->wait_from > MTX_LBT_MAX_MS;
}

void mtx_pa_lf(int dbm, uint8_t cfg[3], uint8_t txp[2])
{
    const int i = (dbm < MTX_DBM_MIN ? MTX_DBM_MIN : dbm > MTX_DBM_MAX ? MTX_DBM_MAX : dbm) - MTX_DBM_MIN;
    cfg[0] = 0x00;
    cfg[1] = (uint8_t)(PA_LF[i].duty << 4 | PA_LF[i].slices);
    cfg[2] = 0x10;
    txp[0] = PA_LF[i].power;
    txp[1] = 0x05;
}

static int put(const lr2021_iq_hal *h, uint16_t op, const uint8_t *a, size_t n) { return h->write(h->context, op, a, n); }

int mtx_send(const lr2021_iq_hal *h, const mtx_frame *f, const ml_lora *lo, int dbm, unsigned rx_pre, uint32_t *took_ms)
{
    uint8_t cfg[3], txp[2];
    mtx_pa_lf(dbm, cfg, txp);
    const uint8_t sel = 0;
    const uint8_t pkt[4] = {(uint8_t)(lo->pre >> 8), (uint8_t)lo->pre, (uint8_t)f->len, 2};
    const uint8_t rxp[4] = {(uint8_t)(rx_pre >> 8), (uint8_t)rx_pre, 255, 2};
    const uint8_t t0[3] = {0, 0, 0}, all[4] = {0xFF, 0xFF, 0xFF, 0xFF}, cont[3] = {0xFF, 0xFF, 0xFF};
    const uint32_t air = ml_airtime_ms(lo, f->len);
    int e = f->len && f->len <= ML_FRAME_MAX ? 0 : -1;
    h->lock(h->context);
    if(!e) e = h->standby(h->context);
    if(!e) e = put(h, 0x020F, &sel, 1);
    if(!e) e = put(h, 0x0202, cfg, 3);
    if(!e) e = put(h, 0x0203, txp, 2);
    if(!e) e = put(h, 0x0221, pkt, 4);
    if(!e) e = put(h, 0x0116, all, 4);
    if(!e) e = put(h, 0x011F, NULL, 0);
    if(!e) e = h->write_fifo(h->context, f->b, f->len);
    const uint64_t t_us = h->now_us(h->context);
    if(!e) e = put(h, 0x020D, t0, 3);
    h->unlock(h->context);
    uint32_t q = 0;
    if(!e) {
        if(air > 20) h->sleep_us(h->context, (air - 10) * 1000u);
        const uint64_t end = t_us + (uint64_t)(air + 300) * 1000u;
        while(!(q & MTX_IRQ_TX_DONE) && h->now_us(h->context) < end) {
            uint8_t irq[4] = {0};
            h->lock(h->context);
            const int r = h->read(h->context, 0x0117, irq, 4);
            h->unlock(h->context);
            if(!r) q |= (uint32_t)irq[0] << 24 | (uint32_t)irq[1] << 16 | (uint32_t)irq[2] << 8 | irq[3];
            if(!(q & MTX_IRQ_TX_DONE)) h->sleep_us(h->context, 2000);
        }
        if(!(q & MTX_IRQ_TX_DONE)) e = MTX_E_TIMEOUT;
    }
    *took_ms = (uint32_t)((h->now_us(h->context) - t_us) / 1000u);
    h->lock(h->context);
    int r = h->standby(h->context);
    if(!r) r = put(h, 0x0221, rxp, 4);
    if(!r) r = put(h, 0x0116, all, 4);
    if(!r) r = h->clear_fifo(h->context);
    if(!r) r = put(h, 0x020C, cont, 3);
    h->unlock(h->context);
    return e ? e : r;
}
