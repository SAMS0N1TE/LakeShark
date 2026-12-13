#include "mesh_tx.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int checks, fails;
#define CHECK(c) do { checks++; if(!(c)) { fails++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } } while(0)

static unsigned rnd(void)
{
    static unsigned s = 777;
    s = s * 1103515245u + 12345u;
    return s >> 8;
}

static int split(char *s, char **argv, int max)
{
    int n = 0;
    while(*s && n < max) {
        while(*s == ' ') s++;
        if(!*s) break;
        argv[n++] = s;
        while(*s && *s != ' ') s++;
        if(*s) *s++ = 0;
    }
    return n;
}

static ml_res feed(ml_asm *a, const char *line)
{
    char b[300], *argv[8];
    snprintf(b, sizeof(b), "%s", line);
    return ml_tx_part(a, split(b, argv, 8), argv);
}

#define RECS 1500
enum { OP_LOCK, OP_UNLOCK, OP_W, OP_R, OP_STBY, OP_CLR, OP_FIFO, OP_SLEEP };
typedef struct { int kind; uint16_t op; uint8_t a[260]; unsigned n; } rec;
typedef struct {
    rec r[RECS];
    unsigned n;
    uint64_t us;
    int depth, max_depth;
    unsigned reads, done_after;
    int fail_op, fail_err, fail_fifo, fail_stby_n, stby_n;
    bool never_done;
} chip;

static rec *add(chip *c, int kind, uint16_t op, const uint8_t *a, size_t n)
{
    rec *x = &c->r[c->n < RECS ? c->n++ : RECS - 1];
    x->kind = kind;
    x->op = op;
    x->n = (unsigned)n;
    if(a && n) memcpy(x->a, a, n > sizeof(x->a) ? sizeof(x->a) : n);
    return x;
}
static void f_lock(void *p) { chip *c = p; add(c, OP_LOCK, 0, NULL, 0); if(++c->depth > c->max_depth) c->max_depth = c->depth; }
static void f_unlock(void *p) { chip *c = p; add(c, OP_UNLOCK, 0, NULL, 0); c->depth--; }
static int f_write(void *p, uint16_t op, const uint8_t *a, size_t n)
{
    chip *c = p;
    add(c, OP_W, op, a, n);
    c->us += 50;
    return c->fail_op == op ? c->fail_err : 0;
}
static int f_read(void *p, uint16_t op, uint8_t *a, size_t n)
{
    chip *c = p;
    add(c, OP_R, op, NULL, n);
    c->us += 80;
    memset(a, 0, n);
    if(op == 0x0117 && n == 4) {
        c->reads++;
        if(!c->never_done && c->reads >= c->done_after) a[1] = 0x08;
        a[3] = 0x20;
    }
    return 0;
}
static int f_stby(void *p)
{
    chip *c = p;
    add(c, OP_STBY, 0, NULL, 0);
    c->stby_n++;
    return c->fail_stby_n && c->stby_n == c->fail_stby_n ? -7 : 0;
}
static int f_clr(void *p) { add(p, OP_CLR, 0, NULL, 0); return 0; }
static int f_fifo(void *p, const uint8_t *a, size_t n) { chip *c = p; add(c, OP_FIFO, 0, a, n); return c->fail_fifo; }
static uint64_t f_now(void *p) { return ((chip *)p)->us; }
static void f_sleep(void *p, unsigned us) { chip *c = p; uint8_t b[4] = {(uint8_t)(us >> 24), (uint8_t)(us >> 16), (uint8_t)(us >> 8), (uint8_t)us}; add(c, OP_SLEEP, 0, b, 4); c->us += us; }

static lr2021_iq_hal hal_for(chip *c)
{
    lr2021_iq_hal h;
    memset(&h, 0, sizeof(h));
    h.context = c;
    h.lock = f_lock;
    h.unlock = f_unlock;
    h.write = f_write;
    h.read = f_read;
    h.standby = f_stby;
    h.clear_fifo = f_clr;
    h.write_fifo = f_fifo;
    h.now_us = f_now;
    h.sleep_us = f_sleep;
    return h;
}

static int find(const chip *c, int kind, uint16_t op, int from)
{
    for(unsigned i = (unsigned)from; i < c->n; i++)
        if(c->r[i].kind == kind && (kind != OP_W || c->r[i].op == op)) return (int)i;
    return -1;
}
static unsigned count(const chip *c, int kind, uint16_t op)
{
    unsigned k = 0;
    for(unsigned i = 0; i < c->n; i++)
        if(c->r[i].kind == kind && (kind != OP_W || c->r[i].op == op)) k++;
    return k;
}
static bool locks_ok(const chip *c)
{
    int d = 0;
    for(unsigned i = 0; i < c->n; i++) {
        const int k = c->r[i].kind;
        if(k == OP_LOCK) { if(d) return false; d = 1; }
        else if(k == OP_UNLOCK) { if(!d) return false; d = 0; }
        else if(k == OP_SLEEP) { if(d) return false; }
        else if(!d) return false;
    }
    return d == 0;
}
static bool restored(const chip *c, unsigned rx_pre)
{
    const int s = find(c, OP_W, 0x020C, 0);
    if(s < 0 || c->r[s].n != 3 || c->r[s].a[0] != 0xFF || c->r[s].a[1] != 0xFF || c->r[s].a[2] != 0xFF) return false;
    for(int i = s; i >= 0; i--)
        if(c->r[i].kind == OP_W && c->r[i].op == 0x0221)
            return c->r[i].a[0] == (uint8_t)(rx_pre >> 8) && c->r[i].a[1] == (uint8_t)rx_pre && c->r[i].a[2] == 255 && c->r[i].a[3] == 2;
    return false;
}

static const uint8_t REF[32][3] = {
    {1, 1, 8}, {2, 2, 1}, {2, 2, 3}, {2, 2, 5}, {1, 2, 13}, {2, 1, 13},
    {2, 2, 11}, {2, 2, 13}, {3, 1, 12}, {1, 1, 18}, {1, 1, 20}, {1, 1, 23},
    {1, 1, 27}, {1, 1, 33}, {1, 2, 26}, {1, 2, 31}, {1, 3, 27}, {1, 1, 37},
    {1, 2, 40}, {2, 1, 38}, {2, 2, 39}, {2, 4, 40}, {2, 7, 41}, {3, 2, 39},
    {3, 3, 39}, {3, 6, 38}, {4, 3, 37}, {4, 5, 37}, {4, 7, 38}, {5, 3, 37},
    {5, 6, 37}, {6, 7, 35},
};

static void t_parse(void)
{
    int d = 99;
    CHECK(!mtx_parse_dbm(NULL, &d) && d == -9);
    CHECK(!mtx_parse_dbm("-9", &d) && d == -9);
    CHECK(!mtx_parse_dbm("0", &d) && d == 0);
    CHECK(!mtx_parse_dbm("22", &d) && d == 22);
    const char *bad[] = {"-10", "23", "", "x", "5x", "1e1", "99999999999", "-"};
    for(unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) { d = 7; CHECK(mtx_parse_dbm(bad[i], &d) && d == 7); }
}

static void t_init(void)
{
    mtx_state s;
    memset(&s, 0x5A, sizeof(s));
    mtx_init(&s);
    CHECK(!s.armed && !s.latch && !s.live && !s.by_link && !s.pa_ok && s.n == 0);
    CHECK(s.dbm == -9 && s.pa != s.pa);
    CHECK(mtx_ready(&s) == MTX_DISARMED);
    mtx_job(&s, true, 910525000u);
    CHECK(mtx_ready(&s) == MTX_DISARMED);
    CHECK(!strcmp(mtx_why_name(MTX_GO), "go") && !strcmp(mtx_why_name(MTX_DISARMED), "disarmed"));
    CHECK(!strcmp(mtx_why_name(MTX_HOT), "hot") && !strcmp(mtx_why_name(MTX_NOJOB), "nojob"));
    CHECK(!strcmp(mtx_why_name(MTX_NOPA), "nopa") && !strcmp(mtx_why_name(MTX_FULL), "full"));
    CHECK(!strcmp(mtx_why_name(MTX_BAND), "band") && !strcmp(mtx_why_name((mtx_why)42), "?"));
}

static void t_arm(void)
{
    mtx_state s;
    mtx_init(&s);
    CHECK(mtx_arm(&s, 0, true, 3, NAN, 10) == MTX_NOPA && !s.armed);
    CHECK(mtx_arm(&s, 5, true, 3, 30.0f, 10) == MTX_GO && s.armed && s.by_link && s.gen == 3 && s.dbm == 5);
    CHECK(s.pa_ok && s.pa == 30.0f && s.pa_ms == 10);
    CHECK(mtx_disarm(&s) && !s.armed && !s.by_link);
    CHECK(!mtx_disarm(&s));
    CHECK(mtx_arm(&s, -50, false, 0, 30.0f, 20) == MTX_GO && s.dbm == -9 && !s.by_link);
    CHECK(mtx_arm(&s, 50, false, 0, 30.0f, 20) == MTX_GO && s.dbm == 22);
    mtx_disarm(&s);
    CHECK(mtx_arm(&s, 0, false, 0, 69.9f, 30) == MTX_GO && !s.latch);
    mtx_disarm(&s);
    CHECK(mtx_arm(&s, 0, false, 0, 70.0f, 40) == MTX_HOT && s.latch && !s.armed);
    CHECK(mtx_arm(&s, 0, false, 0, 60.0f, 50) == MTX_HOT && s.latch && !s.armed);
    CHECK(mtx_arm(&s, 0, false, 0, 55.0f, 60) == MTX_HOT && s.latch);
    CHECK(mtx_arm(&s, 0, false, 0, NAN, 70) == MTX_NOPA && s.latch);
    CHECK(mtx_arm(&s, 0, false, 0, 54.9f, 80) == MTX_GO && !s.latch && s.armed);
}

static void t_link(void)
{
    mtx_state s;
    mtx_init(&s);
    CHECK(!mtx_link_lost(&s, false, 0));
    mtx_arm(&s, 0, true, 7, 30.0f, 0);
    CHECK(!mtx_link_lost(&s, true, 7));
    CHECK(mtx_link_lost(&s, false, 7));
    CHECK(mtx_link_lost(&s, true, 8));
    CHECK(mtx_link_lost(&s, false, 8));
    mtx_disarm(&s);
    CHECK(!mtx_link_lost(&s, false, 8));
    mtx_arm(&s, 0, false, 7, 30.0f, 0);
    CHECK(!mtx_link_lost(&s, false, 9));
}

static void t_ready_gate(void)
{
    mtx_state s;
    bool tr = true;
    mtx_init(&s);
    mtx_arm(&s, 0, false, 0, 30.0f, 1000);
    CHECK(mtx_ready(&s) == MTX_NOJOB);
    CHECK(mtx_gate(&s, 30.0f, 1000, &tr) == MTX_NOJOB && !tr);
    mtx_job(&s, true, 1500000000u);
    CHECK(mtx_ready(&s) == MTX_BAND);
    mtx_job(&s, true, 2402000000u);
    CHECK(mtx_ready(&s) == MTX_BAND);
    mtx_job(&s, true, 1499999999u);
    CHECK(mtx_ready(&s) == MTX_GO);
    mtx_job(&s, true, 910525000u);
    CHECK(mtx_ready(&s) == MTX_GO);
    CHECK(mtx_gate(&s, 40.0f, 2000, &tr) == MTX_GO && !tr && s.pa == 40.0f && s.pa_ms == 2000);
    CHECK(mtx_gate(&s, NAN, 2000 + 60000, &tr) == MTX_GO);
    CHECK(mtx_gate(&s, NAN, 2000 + 60001, &tr) == MTX_NOPA && s.armed);
    CHECK(mtx_gate(&s, 41.0f, 70000, &tr) == MTX_GO);
    CHECK(mtx_gate(&s, 70.0f, 70001, &tr) == MTX_HOT && tr && s.latch && !s.armed);
    CHECK(mtx_ready(&s) == MTX_HOT);
    CHECK(mtx_gate(&s, 20.0f, 70002, &tr) == MTX_HOT && !tr);
    mtx_job(&s, false, 0);
    CHECK(mtx_ready(&s) == MTX_HOT);
    s.latch = false;
    CHECK(mtx_ready(&s) == MTX_DISARMED);
    mtx_state z;
    mtx_init(&z);
    z.armed = true;
    mtx_job(&z, true, 910525000u);
    CHECK(mtx_gate(&z, NAN, 5, &tr) == MTX_NOPA);
}

static void t_tick(void)
{
    mtx_state s;
    mtx_init(&s);
    mtx_job(&s, true, 869525000u);
    mtx_arm(&s, 0, true, 1, 30.0f, 0);
    CHECK(!mtx_tick(&s, NAN, 5000) && s.armed && s.pa == 30.0f && s.pa_ms == 0);
    CHECK(!mtx_tick(&s, 69.9f, 10000) && s.armed && s.pa == 69.9f && s.pa_ms == 10000);
    CHECK(mtx_tick(&s, 70.0f, 15000) && !s.armed && s.latch);
    CHECK(!mtx_tick(&s, 80.0f, 20000) && s.latch && s.pa == 80.0f);
    CHECK(mtx_arm(&s, 0, true, 1, 56.0f, 25000) == MTX_HOT);
    CHECK(mtx_arm(&s, 0, true, 1, 50.0f, 30000) == MTX_GO && !s.latch);
}

static void t_queue(void)
{
    mtx_state s;
    ml_asm a;
    mtx_frame f;
    mtx_init(&s);
    memset(&a, 0, sizeof(a));
    CHECK(!mtx_pop(&s, &f));
    for(unsigned i = 0; i < MTX_QN; i++) {
        a.seq = (uint16_t)(100 + i);
        a.len = (uint16_t)(1 + i);
        memset(a.buf, (int)(0xA0 + i), sizeof(a.buf));
        CHECK(mtx_push(&s, &a) == MTX_GO);
    }
    a.seq = 999;
    CHECK(mtx_push(&s, &a) == MTX_FULL && s.n == MTX_QN);
    for(unsigned i = 0; i < MTX_QN; i++) {
        CHECK(mtx_pop(&s, &f) && f.seq == 100 + i && f.len == 1 + i && f.b[0] == 0xA0 + i && f.b[f.len - 1] == 0xA0 + i);
    }
    CHECK(!mtx_pop(&s, &f) && s.n == 0);
    a.len = 300;
    a.seq = 5;
    CHECK(mtx_push(&s, &a) == MTX_GO && mtx_pop(&s, &f) && f.len == ML_FRAME_MAX);
    uint16_t model[64];
    unsigned mh = 0, mn = 0;
    for(unsigned k = 0; k < 20000; k++) {
        if(rnd() & 1) {
            a.seq = (uint16_t)rnd();
            a.len = (uint16_t)(1 + rnd() % ML_FRAME_MAX);
            for(unsigned j = 0; j < a.len; j++) a.buf[j] = (uint8_t)(a.seq + j);
            const mtx_why w = mtx_push(&s, &a);
            if(mn < MTX_QN) { CHECK(w == MTX_GO); model[(mh + mn++) % 64] = a.seq; }
            else CHECK(w == MTX_FULL);
        } else {
            const bool got = mtx_pop(&s, &f);
            CHECK(got == (mn > 0));
            if(got) {
                CHECK(f.seq == model[mh]);
                bool ok = true;
                for(unsigned j = 0; j < f.len; j++) ok &= f.b[j] == (uint8_t)(f.seq + j);
                CHECK(ok);
                mh = (mh + 1) % 64;
                mn--;
            }
        }
        CHECK(s.n == mn);
    }
}

static void t_lbt(void)
{
    mtx_lbt l = {0};
    mtx_lbt_start(&l, 1000);
    CHECK(mtx_lbt_go(&l, 1000));
    mtx_lbt_irq(&l, MTX_IRQ_PREAMBLE, 1100, 200);
    CHECK(!mtx_lbt_go(&l, 1100) && !mtx_lbt_go(&l, 1299) && mtx_lbt_go(&l, 1300));
    mtx_lbt_irq(&l, MTX_IRQ_PREAMBLE, 1400, 200);
    mtx_lbt_irq(&l, MTX_IRQ_RX_DONE, 1450, 200);
    CHECK(mtx_lbt_go(&l, 1450));
    mtx_lbt_irq(&l, MTX_IRQ_PREAMBLE, 1500, 200);
    mtx_lbt_irq(&l, MTX_IRQ_HDR_ERR, 1510, 200);
    CHECK(mtx_lbt_go(&l, 1510));
    mtx_lbt_irq(&l, MTX_IRQ_PREAMBLE, 1600, 200);
    mtx_lbt_irq(&l, MTX_IRQ_CRC_ERR, 1610, 200);
    CHECK(mtx_lbt_go(&l, 1610));
    mtx_lbt_irq(&l, MTX_IRQ_PREAMBLE | MTX_IRQ_RX_DONE, 1700, 200);
    CHECK(mtx_lbt_go(&l, 1700));
    mtx_lbt_irq(&l, 0, 1800, 200);
    CHECK(mtx_lbt_go(&l, 1800));
    mtx_lbt_start(&l, 2000);
    for(uint32_t t = 2000; t <= 2000 + MTX_LBT_MAX_MS; t += 100) {
        mtx_lbt_irq(&l, MTX_IRQ_PREAMBLE, t, 200);
        CHECK(!mtx_lbt_go(&l, t));
    }
    mtx_lbt_irq(&l, MTX_IRQ_PREAMBLE, 2000 + MTX_LBT_MAX_MS + 1, 200);
    CHECK(mtx_lbt_go(&l, 2000 + MTX_LBT_MAX_MS + 1));
    mtx_lbt w = {0};
    mtx_lbt_start(&w, 0xFFFFFF00u);
    mtx_lbt_irq(&w, MTX_IRQ_PREAMBLE, 0xFFFFFF80u, 0x100);
    CHECK(!mtx_lbt_go(&w, 0xFFFFFFF0u) && !mtx_lbt_go(&w, 0x7Fu) && mtx_lbt_go(&w, 0x80u));
}

static void t_pa(void)
{
    uint8_t cfg[3], txp[2];
    for(int d = -9; d <= 22; d++) {
        mtx_pa_lf(d, cfg, txp);
        const uint8_t *r = REF[d + 9];
        CHECK(cfg[0] == 0x00 && cfg[1] == (uint8_t)(r[0] << 4 | r[1]) && cfg[2] == 0x10);
        CHECK(txp[0] == r[2] && txp[1] == 0x05);
    }
    mtx_pa_lf(-100, cfg, txp);
    CHECK(cfg[1] == 0x11 && txp[0] == 8);
    mtx_pa_lf(100, cfg, txp);
    CHECK(cfg[1] == 0x67 && txp[0] == 35);
}

static mtx_frame frame(unsigned len, uint16_t seq)
{
    mtx_frame f;
    memset(&f, 0, sizeof(f));
    f.seq = seq;
    f.len = (uint16_t)len;
    for(unsigned i = 0; i < len; i++) f.b[i] = (uint8_t)(i * 7 + 3);
    return f;
}

static void t_send_ok(void)
{
    const ml_lora mc = {7, 62500, 5, 0x12, 32};
    static chip c;
    memset(&c, 0, sizeof(c));
    c.done_after = 2;
    lr2021_iq_hal h = hal_for(&c);
    const mtx_frame f = frame(40, 9);
    uint32_t took = 12345;
    CHECK(mtx_send(&h, &f, &mc, -9, 32, &took) == 0);
    CHECK(locks_ok(&c) && c.max_depth == 1 && c.depth == 0);
    const int sel = find(&c, OP_W, 0x020F, 0), cfg = find(&c, OP_W, 0x0202, 0), txp = find(&c, OP_W, 0x0203, 0);
    const int pkt = find(&c, OP_W, 0x0221, 0), clr = find(&c, OP_W, 0x0116, 0), tclr = find(&c, OP_W, 0x011F, 0);
    const int fifo = find(&c, OP_FIFO, 0, 0), go = find(&c, OP_W, 0x020D, 0), rx = find(&c, OP_W, 0x020C, 0);
    CHECK(c.r[0].kind == OP_LOCK && c.r[1].kind == OP_STBY);
    CHECK(sel > 1 && sel < cfg && cfg < txp && txp < pkt && pkt < clr && clr < tclr && tclr < fifo && fifo < go && go < rx);
    CHECK(c.r[sel].n == 1 && c.r[sel].a[0] == 0);
    CHECK(c.r[cfg].n == 3 && c.r[cfg].a[0] == 0 && c.r[cfg].a[1] == 0x11 && c.r[cfg].a[2] == 0x10);
    CHECK(c.r[txp].n == 2 && c.r[txp].a[0] == 8 && c.r[txp].a[1] == 0x05);
    CHECK(c.r[pkt].n == 4 && c.r[pkt].a[0] == 0 && c.r[pkt].a[1] == 32 && c.r[pkt].a[2] == 40 && c.r[pkt].a[3] == 2);
    CHECK(c.r[tclr].n == 0);
    CHECK(c.r[fifo].n == 40 && !memcmp(c.r[fifo].a, f.b, 40));
    CHECK(c.r[go].n == 3 && !c.r[go].a[0] && !c.r[go].a[1] && !c.r[go].a[2]);
    CHECK(count(&c, OP_W, 0x020D) == 1 && count(&c, OP_FIFO, 0) == 1 && count(&c, OP_STBY, 0) == 2);
    CHECK(count(&c, OP_W, 0x0202) == 1 && count(&c, OP_W, 0x0203) == 1);
    CHECK(restored(&c, 32));
    CHECK(c.reads == 2);
    const uint32_t air = ml_airtime_ms(&mc, 40);
    CHECK(air > 20);
    const int sl = find(&c, OP_SLEEP, 0, 0);
    CHECK(sl > go && ((uint32_t)c.r[sl].a[0] << 24 | (uint32_t)c.r[sl].a[1] << 16 | (uint32_t)c.r[sl].a[2] << 8 | c.r[sl].a[3]) == (air - 10) * 1000u);
    CHECK(took >= air - 10 && took <= air + 1);
}

static void t_send_power(void)
{
    const ml_lora lf = {11, 250000, 5, 0x2B, 16};
    for(int d = -9; d <= 22; d++) {
        static chip c;
        memset(&c, 0, sizeof(c));
        c.done_after = 1;
        lr2021_iq_hal h = hal_for(&c);
        const mtx_frame f = frame(20, 1);
        uint32_t took;
        CHECK(mtx_send(&h, &f, &lf, d, 16, &took) == 0);
        const int cfg = find(&c, OP_W, 0x0202, 0), txp = find(&c, OP_W, 0x0203, 0);
        CHECK(cfg >= 0 && txp >= 0);
        CHECK(c.r[cfg].a[1] == (uint8_t)(REF[d + 9][0] << 4 | REF[d + 9][1]) && c.r[txp].a[0] == REF[d + 9][2]);
        const int pkt = find(&c, OP_W, 0x0221, 0);
        CHECK(c.r[pkt].a[1] == 16 && c.r[pkt].a[2] == 20);
    }
}

static void t_send_short(void)
{
    const ml_lora fast = {7, 500000, 5, 0x2B, 16};
    static chip c;
    memset(&c, 0, sizeof(c));
    c.done_after = 3;
    lr2021_iq_hal h = hal_for(&c);
    const mtx_frame f = frame(5, 2);
    uint32_t took;
    CHECK(ml_airtime_ms(&fast, 5) <= 20);
    CHECK(mtx_send(&h, &f, &fast, 0, 16, &took) == 0);
    const int go = find(&c, OP_W, 0x020D, 0), sl = find(&c, OP_SLEEP, 0, 0);
    CHECK(sl > go);
    CHECK(c.r[sl].a[0] == 0 && c.r[sl].a[1] == 0 && c.r[sl].a[2] == 0x07 && c.r[sl].a[3] == 0xD0);
    CHECK(locks_ok(&c) && restored(&c, 16));
}

static void t_send_timeout(void)
{
    const ml_lora mc = {7, 62500, 5, 0x12, 32};
    static chip c;
    memset(&c, 0, sizeof(c));
    c.never_done = true;
    lr2021_iq_hal h = hal_for(&c);
    const mtx_frame f = frame(30, 3);
    uint32_t took = 0;
    CHECK(mtx_send(&h, &f, &mc, -9, 32, &took) == MTX_E_TIMEOUT);
    const uint32_t air = ml_airtime_ms(&mc, 30);
    CHECK(took >= air + 300 && took <= air + 303);
    CHECK(locks_ok(&c) && restored(&c, 32) && count(&c, OP_W, 0x020D) == 1);
    CHECK(c.reads > 100);
}

static void t_send_errors(void)
{
    const ml_lora mc = {7, 62500, 5, 0x12, 32};
    const uint16_t ops[] = {0x020F, 0x0202, 0x0203, 0x0221, 0x0116, 0x011F};
    for(unsigned i = 0; i < sizeof(ops) / sizeof(ops[0]); i++) {
        static chip c;
        memset(&c, 0, sizeof(c));
        c.fail_op = ops[i];
        c.fail_err = -(int)(20 + i);
        lr2021_iq_hal h = hal_for(&c);
        const mtx_frame f = frame(12, 4);
        uint32_t took;
        const int e = mtx_send(&h, &f, &mc, -9, 32, &took);
        CHECK(e == c.fail_err);
        CHECK(count(&c, OP_W, 0x020D) == 0 && count(&c, OP_FIFO, 0) == 0 && c.reads == 0);
        CHECK(locks_ok(&c));
        if(ops[i] != 0x0221 && ops[i] != 0x0116) CHECK(restored(&c, 32));
    }
    {
        static chip c;
        memset(&c, 0, sizeof(c));
        c.fail_fifo = -33;
        lr2021_iq_hal h = hal_for(&c);
        const mtx_frame f = frame(12, 5);
        uint32_t took;
        CHECK(mtx_send(&h, &f, &mc, -9, 32, &took) == -33);
        CHECK(count(&c, OP_W, 0x020D) == 0 && locks_ok(&c) && restored(&c, 32));
    }
    {
        static chip c;
        memset(&c, 0, sizeof(c));
        c.fail_stby_n = 1;
        lr2021_iq_hal h = hal_for(&c);
        const mtx_frame f = frame(12, 6);
        uint32_t took;
        CHECK(mtx_send(&h, &f, &mc, -9, 32, &took) == -7);
        CHECK(count(&c, OP_W, 0x0202) == 0 && count(&c, OP_W, 0x020D) == 0 && locks_ok(&c) && restored(&c, 32));
    }
    {
        static chip c;
        memset(&c, 0, sizeof(c));
        c.done_after = 1;
        c.fail_stby_n = 2;
        lr2021_iq_hal h = hal_for(&c);
        const mtx_frame f = frame(12, 7);
        uint32_t took;
        CHECK(mtx_send(&h, &f, &mc, -9, 32, &took) == -7);
        CHECK(count(&c, OP_W, 0x020D) == 1 && count(&c, OP_W, 0x020C) == 0 && locks_ok(&c));
    }
    {
        static chip c;
        memset(&c, 0, sizeof(c));
        lr2021_iq_hal h = hal_for(&c);
        mtx_frame f = frame(0, 8);
        uint32_t took;
        CHECK(mtx_send(&h, &f, &mc, -9, 32, &took) == -1);
        CHECK(count(&c, OP_W, 0x020D) == 0 && count(&c, OP_W, 0x0202) == 0 && locks_ok(&c) && restored(&c, 32));
        f.len = 256;
        memset(&c, 0, sizeof(c));
        CHECK(mtx_send(&h, &f, &mc, -9, 32, &took) == -1 && count(&c, OP_W, 0x020D) == 0);
    }
}

static void t_line_to_air(void)
{
    const ml_lora mc = {7, 62500, 5, 0x12, 32};
    uint8_t want[200];
    char hex[2 * ML_PART + 1], line[300];
    for(unsigned i = 0; i < sizeof(want); i++) want[i] = (uint8_t)(i ^ 0x5C);
    mtx_state s;
    ml_asm a;
    mtx_init(&s);
    memset(&a, 0, sizeof(a));
    mtx_job(&s, true, 910525000u);
    bool tr;
    CHECK(mtx_gate(&s, 30.0f, 0, &tr) == MTX_DISARMED);
    CHECK(mtx_arm(&s, -9, true, 2, 30.0f, 0) == MTX_GO);
    for(unsigned k = 0; k < ml_parts(sizeof(want)); k++) {
        const unsigned off = k * ML_PART, n = sizeof(want) - off < ML_PART ? (unsigned)sizeof(want) - off : ML_PART;
        ml_hex(hex, sizeof(hex), want + off, n);
        snprintf(line, sizeof(line), "mtx 77 %u/%u %s", k + 1, ml_parts(sizeof(want)), hex);
        CHECK(feed(&a, line) == (k + 1 == ml_parts(sizeof(want)) ? ML_DONE : ML_MORE));
    }
    CHECK(mtx_gate(&s, 31.0f, 100, &tr) == MTX_GO);
    CHECK(mtx_push(&s, &a) == MTX_GO);
    mtx_frame f;
    CHECK(mtx_pop(&s, &f) && f.seq == 77 && f.len == sizeof(want));
    static chip c;
    memset(&c, 0, sizeof(c));
    c.done_after = 1;
    lr2021_iq_hal h = hal_for(&c);
    uint32_t took;
    CHECK(mtx_ready(&s) == MTX_GO);
    CHECK(mtx_send(&h, &f, &mc, s.dbm, 32, &took) == 0);
    const int fifo = find(&c, OP_FIFO, 0, 0);
    CHECK(fifo >= 0 && c.r[fifo].n == sizeof(want) && !memcmp(c.r[fifo].a, want, sizeof(want)));
    const int txp = find(&c, OP_W, 0x0203, 0);
    CHECK(c.r[txp].a[0] == 8);
}

static void t_random(void)
{
    mtx_state s;
    mtx_init(&s);
    bool up = false;
    unsigned gen = 0;
    uint32_t t = 0;
    unsigned goes = 0, trips = 0, arms = 0;
    for(unsigned k = 0; k < 300000; k++) {
        t += rnd() % 3000;
        const float c = rnd() % 13 == 0 ? NAN : 20.0f + (float)(rnd() % 700) / 10.0f;
        const bool was_latch = s.latch;
        switch(rnd() % 8) {
        case 0: {
            const mtx_why w = mtx_arm(&s, (int)(rnd() % 40) - 15, rnd() & 1, gen, c, t);
            if(w == MTX_GO) {
                arms++;
                CHECK(c == c && c < MTX_TRIP && (!was_latch || c < MTX_CLEAR) && !s.latch && s.armed);
                CHECK(s.dbm >= -9 && s.dbm <= 22);
            }
            if(w == MTX_HOT) CHECK(s.latch && !s.armed);
            break;
        }
        case 1: mtx_disarm(&s); CHECK(!s.armed); break;
        case 2: if(mtx_link_lost(&s, up, gen)) { CHECK(s.by_link); mtx_disarm(&s); } break;
        case 3: {
            const int r = (int)(rnd() % 4);
            if(r == 0) up = !up;
            else if(r == 1) gen++;
            break;
        }
        case 4: {
            bool tr;
            const mtx_why w = mtx_gate(&s, c, t, &tr);
            if(tr) { trips++; CHECK(w == MTX_HOT && s.latch && !s.armed); }
            if(w == MTX_GO) { goes++; CHECK(s.armed && !s.latch && s.live && s.hz < MTX_LF_MAX_HZ && (c == c ? c < MTX_TRIP : t - s.pa_ms <= MTX_STALE_MS)); }
            break;
        }
        case 5: if(mtx_tick(&s, c, t)) { trips++; CHECK(!s.armed && s.latch && c >= MTX_TRIP && !was_latch); } break;
        case 6: {
            const unsigned j = rnd() % 4;
            mtx_job(&s, j != 0, j == 3 ? 2402000000u : 902000000u + rnd() % 26000000u);
            break;
        }
        default: break;
        }
        if(was_latch && s.latch == false) CHECK(s.armed);
        const mtx_why r = mtx_ready(&s);
        if(r == MTX_GO) CHECK(s.armed && !s.latch && s.live && s.hz < MTX_LF_MAX_HZ);
        if(s.latch) CHECK(r == MTX_HOT && !s.armed);
    }
    CHECK(goes > 1000 && trips > 100 && arms > 1000);
}

int main(void)
{
    t_parse();
    t_init();
    t_arm();
    t_link();
    t_ready_gate();
    t_tick();
    t_queue();
    t_lbt();
    t_pa();
    t_send_ok();
    t_send_power();
    t_send_short();
    t_send_timeout();
    t_send_errors();
    t_line_to_air();
    t_random();
    printf("mesh_tx: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
