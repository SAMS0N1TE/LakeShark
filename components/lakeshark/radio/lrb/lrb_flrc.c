/* FLRC between the two LR2021s (`lrb flrc`): radio A sends, radio B receives.

   LakeShark's FLRC sessions (walkie voice, file transfer) were only ever run
   against one LR. With two on one board the link itself can be measured:
   A sends numbered packets of pseudo-random bytes through its FLRC session
   (ls_lora_fsk_begin with .flrc) at -9 dBm, while B runs the same FLRC
   packet engine from raw commands and checks every byte. The result is the
   packet loss, bit errors, goodput, RSSI and frequency offset of a real
   LR-to-LR FLRC link at each rate.

   B's setup follows LakeShark's FLRC session byte for byte: packet type 5,
   SetFlrcModulationParams (code, CR, no shaping), SetFlrcPacketParams (fixed
   length, 32-bit sync in slot 1, no CRC), SetFlrcSyncword slot 1, then
   continuous RX re-armed after each packet as the UAT receiver does.

   `rev` turns it around: B sends from raw commands (LF PA set as LakeShark
   sets it, -9 dBm, then FIFO write + SetTx a packet) and A receives through
   its own FLRC session. B's TX does not pass through ls_tx_protect; it is a
   -9 dBm ISM-band bench tool that stops after `count` packets. */
#include "../../core/ls_mem_plain.h"
#include "lrb.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_cpu.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_private/esp_clk.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "ls_lora.h"
#include "ls_lora_lr20xx.h"

bool ls_mesh_radio_hold_bg(bool hold);

#define F_HZ    915000000u
#define F_SYNC  0x5AC3E19Du
#define F_PRE   32u

static const uint8_t ALL[4] = { 0xFF, 0xFF, 0xFF, 0xFF };
static const uint8_t CONT[3] = { 0xFF, 0xFF, 0xFF };

static int put(uint16_t op, const uint8_t *a, size_t n)
{
    const lr2021_iq_hal *h = lrb_hal();
    return h->write(h->context, op, a, n);
}

/* Byte i of packet `seq`: bytes 0-1 carry the number, the rest a hash. */
static uint8_t pat(uint16_t seq, unsigned i)
{
    if (i == 0) return (uint8_t)(seq >> 8);
    if (i == 1) return (uint8_t)seq;
    uint32_t x = (uint32_t)seq * 0x9E3779B1u + i * 0x85EBCA6Bu;
    x ^= x >> 15; x *= 0x2C1B3C6Du; x ^= x >> 12;
    return (uint8_t)(x >> 24);
}

/* B's FLRC packet engine, without an RX or TX arm. */
static int b_flrc_params(uint8_t code0, uint8_t cr, uint16_t len)
{
    const uint8_t type = 0x05;
    const uint8_t mod[2] = { code0, (uint8_t)(cr << 4) };
    const unsigned pre = F_PRE >= 32 ? 7u : F_PRE / 4u - 1u;
    const uint8_t pkt[4] = { (uint8_t)((pre << 2) | 0x02), (uint8_t)((1u << 6) | (1u << 3) | (1u << 2)),
                             (uint8_t)(len >> 8), (uint8_t)len };
    const uint8_t sync[5] = { 1, (uint8_t)(F_SYNC >> 24), (uint8_t)(F_SYNC >> 16), (uint8_t)(F_SYNC >> 8), (uint8_t)F_SYNC };
    int e = lrb_hal()->standby(lrb_hal()->context);
    if (!e) e = put(0x0207, &type, 1);
    if (!e) e = put(0x0248, mod, 2);
    if (!e) e = put(0x0249, pkt, 4);
    if (!e) e = put(0x024C, sync, 5);
    if (!e) e = put(0x0116, ALL, 4);
    return e;
}

static int b_setup(uint8_t code0, uint8_t cr, uint16_t len)
{
    int e = b_flrc_params(code0, cr, len);
    if (!e) e = put(0x011E, NULL, 0);
    if (!e) e = lrb_raw_cmd(0x020C, CONT, 3);
    return e;
}

typedef struct {
    uint8_t code, cr;
    uint16_t len, count;
    bool keep_log, no_spin, fs;
    uint32_t a_ticks;                 /* BUSY waits that slept a tick during the run */
    /* A */
    volatile int a_state;            /* 0 running, 1 done, -1 failed */
    const char *a_why;
    int64_t a_t0, a_t1;
    unsigned a_sent;
    int64_t a_send_us, a_wait_us;     /* time in ls_lora_fsk_send, then waiting for the end */
    /* B */
    volatile bool b_stop, b_ready;
    volatile int b_state;
    unsigned got, exact, bits_bad, junk, dup, rearms, max_level;
    unsigned shift_n, shift_none;             /* junk packets whose bytes are a known packet moved */
    int16_t shifts[8];
    double rssi_sum, fo_sum;
    int64_t b_first, b_last;
    uint8_t seen[512];               /* one bit a packet number */
    /* ts: hardware event timestamps (SetTimestampSource 0x0216 /
       GetTimestampValue 0x0217) on both radios, put on one CPU clock */
    bool ts;
    unsigned ts_n, ts_miss;
    double f_b, f_a;                 /* measured tick rates, Hz */
    float *ts_d[5];
} flrc_run_t;
static flrc_run_t s_f;

static void a_task(void *arg)
{
    flrc_run_t *f = arg;
    bool held = ls_mesh_radio_hold_bg(true);
    const int64_t dl = esp_timer_get_time() + 1000000;
    while (!held && esp_timer_get_time() < dl) { vTaskDelay(1); held = ls_mesh_radio_hold_bg(true); }
    if (!held) { f->a_why = "mesh holds radio A"; ls_mesh_radio_hold_bg(false); f->a_state = -1; vTaskDelete(NULL); return; }
    const ls_fsk_cfg_t cfg = {
        .freq_hz = F_HZ, .sync_word = F_SYNC, .sync_bits = 32, .payload_bytes = (uint8_t)f->len,
        .preamble_bits = F_PRE, .power_dbm = -9, .flrc = f->code, .flrc_cr = f->cr,
    };
    esp_err_t e = ls_lora_fsk_begin(&cfg);
    if (e != ESP_OK) f->a_why = esp_err_to_name(e);
    /* The driver logs three INFO lines a packet ("FSK TX behind ...", the
       byte count, "TX finished"); on the serial console that is ~16 ms a
       packet, which capped every rate at ~120 kbps. Quiet unless `log`. */
    const esp_log_level_t lvl = esp_log_level_get("ls_lora_lr");
    if (!f->keep_log) esp_log_level_set("ls_lora_lr", ESP_LOG_WARN);
    if (!f->no_spin) ls_lora_set_burst_mode(true);
    const uint32_t ticks0 = ls_lora_busy_tick_waits();
    static uint8_t buf[255];
    const uint32_t air = ls_lora_flrc_airtime_us(f->code, f->cr, F_PRE, f->len);
    f->a_t0 = esp_timer_get_time();
    for (unsigned n = 0; e == ESP_OK && n < f->count; n++) {
        for (unsigned i = 0; i < f->len; i++) buf[i] = pat((uint16_t)n, i);
        const int64_t t0 = esp_timer_get_time();
        e = ls_lora_fsk_send(buf, f->len);
        const int64_t t1 = esp_timer_get_time();
        f->a_send_us += t1 - t0;
        if (e != ESP_OK) { f->a_why = esp_err_to_name(e); break; }
        const int64_t end = esp_timer_get_time() + air + 20000;
        if (f->no_spin) {
            while (!ls_lora_send_done() && esp_timer_get_time() < end) vTaskDelay(1);
        } else {
            /* Sleep through most of the air time, then poll closely. */
            if (air > 1500) vTaskDelay(pdMS_TO_TICKS((air - 500) / 1000));
            while (!ls_lora_send_done() && esp_timer_get_time() < end) esp_rom_delay_us(30);
        }
        if (!ls_lora_send_done()) { f->a_why = "TX did not finish"; e = ESP_ERR_TIMEOUT; break; }
        f->a_wait_us += esp_timer_get_time() - t1;
        f->a_sent++;
        if (!f->no_spin && (n & 15) == 15) vTaskDelay(1);   /* IDLE0 and the watchdog */
    }
    f->a_t1 = esp_timer_get_time();
    f->a_ticks = ls_lora_busy_tick_waits() - ticks0;
    ls_lora_set_burst_mode(false);
    esp_log_level_set("ls_lora_lr", lvl);
    (void)ls_lora_fsk_end();
    ls_mesh_radio_hold_bg(false);
    f->a_state = e == ESP_OK ? 1 : -1;
    vTaskDelete(NULL);
}

/* Where a junk packet's bytes came from: the offset s at which a real
   packet's header and next eight bytes start inside it (the read began s
   bytes before that packet). Tells a misaligned FIFO from noise. */
static void junk_shift(flrc_run_t *f, const uint8_t *p)
{
    for (unsigned s = 1; s + 10 <= f->len; s++) {
        const uint16_t q = (uint16_t)((p[s] << 8) | p[s + 1]);
        if (q >= f->count) continue;
        unsigned ok = 0;
        for (unsigned i = 2; i < 10; i++) ok += p[s + i] == pat(q, i);
        if (ok >= 7) {
            if (f->shift_n < 8) f->shifts[f->shift_n] = (int16_t)s;
            f->shift_n++;
            return;
        }
    }
    f->shift_none++;
}

static void check(flrc_run_t *f, const uint8_t *p, float rssi, int32_t fo)
{
    f->got++;
    const uint16_t seq = (uint16_t)((p[0] << 8) | p[1]);
    if (seq >= f->count) { junk_shift(f, p); f->junk++; return; }
    if (f->seen[seq >> 3] & (1u << (seq & 7))) { f->dup++; return; }
    unsigned bad = 0;
    for (unsigned i = 0; i < f->len; i++) bad += (unsigned)__builtin_popcount((unsigned)(p[i] ^ pat(seq, i)));
    if (bad > f->len) { junk_shift(f, p); f->junk++; return; }      /* a sync false hit, not a damaged packet */
    f->seen[seq >> 3] |= (uint8_t)(1u << (seq & 7));
    f->bits_bad += bad;
    if (!bad) f->exact++;
    f->rssi_sum += rssi;
    f->fo_sum += fo;
    const int64_t now = esp_timer_get_time();
    if (!f->b_first) f->b_first = now;
    f->b_last = now;
}

static void b_task(void *arg)
{
    flrc_run_t *f = arg;
    static uint8_t buf[1024];
    lrb_lock();
    int e = b_setup((uint8_t)(f->code - 1), f->cr, f->len);
    lrb_unlock();
    f->b_ready = !e;
    int64_t last_rx = esp_timer_get_time();
    unsigned idle = 0;
    while (!e && !f->b_stop) {
        uint32_t q = 0;
        lrb_lock();
        e = lrb_raw_irq(&q);
        if (!e && (q & LRB_IRQ_RX_DONE)) {
            uint8_t lv[2] = { 0 }, ps[8] = { 0 };
            e = lrb_raw_read(0x011C, lv, 2);
            unsigned level = ((unsigned)lv[0] << 8) | lv[1];
            if (level > f->max_level) f->max_level = level;
            if (level > sizeof(buf)) level = sizeof(buf);
            if (!e && level) e = lrb_raw_fifo_read(buf, level);
            if (!e) e = lrb_raw_read(0x024B, ps, 8);
            if (!e) e = lrb_raw_cmd(0x0116, ALL, 4);
            if (!e) e = lrb_raw_cmd(0x011E, NULL, 0);
            if (!e) e = lrb_raw_cmd(0x020C, CONT, 3);
            lrb_unlock();
            if (!e) {
                const float rssi = -(float)(((unsigned)ps[2] << 1) | ((ps[4] >> 2) & 1u)) / 2.0f;
                int32_t fo = (int32_t)(((uint32_t)ps[5] << 16) | ((uint32_t)ps[6] << 8) | ps[7]);
                if (fo & 0x800000) fo -= 0x1000000;
                for (unsigned o = 0; o + f->len <= level; o += f->len) check(f, buf + o, rssi, fo);
                last_rx = esp_timer_get_time();
            }
            if (++idle >= 16) { idle = 0; vTaskDelay(1); }
            continue;
        }
        /* Nothing for 20 ms while A sends (a packet every ~4 ms): put B back
           into RX. At 300 ms, two stalls cost 146 of 500 packets. */
        if (!e && f->a_state == 0 && esp_timer_get_time() - last_rx > 20000) {
            e = lrb_raw_cmd(0x0116, ALL, 4);
            if (!e) e = lrb_raw_cmd(0x011E, NULL, 0);
            if (!e) e = lrb_raw_cmd(0x020C, CONT, 3);
            f->rearms++;
            last_rx = esp_timer_get_time();
        }
        lrb_unlock();
        if (++idle >= 8) { idle = 0; vTaskDelay(1); }
    }
    lrb_lock();
    (void)lrb_hal()->standby(lrb_hal()->context);
    lrb_unlock();
    f->b_state = e ? -1 : 1;
    vTaskDelete(NULL);
}

/* ---- cross-radio timestamps (`ts`) ---------------------------------------- */

/* GetTimestampValue returns the HF clock ticks from the chosen event to the
   NSS falling edge of the request itself. Each read below also returns the
   CPU cycle count taken just before that request frame, so an event lands on
   the CPU clock at cycles - ticks / f_tick, for either radio. */
static uint32_t be32(const uint8_t *b) { return ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) | ((uint32_t)b[2] << 8) | b[3]; }
static int ts_b(uint8_t idx, uint32_t *v, uint32_t *c)
{
    uint8_t o[4] = { 0 };
    lrb_lock();
    const int e = lrb_raw_read_args(0x0217, &idx, 1, o, 4, c);
    lrb_unlock();
    *v = be32(o);
    return e;
}
static int ts_a(uint8_t idx, uint32_t *v, uint32_t *c)
{
    uint8_t o[4] = { 0 };
    const esp_err_t e = lr20xx_read_stamped(0x0217, &idx, 1, o, 4, c);
    *v = be32(o);
    return e == ESP_OK ? 0 : -1;
}
/* One event on the CPU clock: c0 cycles plus e ns. The stamp is taken just
   before the request frame, and the real NSS edge comes a little later, by a
   delay that varies (driver path, interrupts). Every read therefore places
   the event early by that delay. Reading the same event K times and keeping
   the latest estimate keeps the read with the least delay (as NTP keeps the
   fastest round trip). */
typedef struct { uint32_t c0; double e; uint32_t v, c; } ts_ev_t;
static int TS_K = 6;                     /* reads per event (`tsk N`) */
/* Two estimators, chosen per radio from the raw reads (`tsraw`):
   - B (lrb, SPI driver transaction): the host's delay before the request
     varies and only ever puts the event early, so the latest estimate of K
     (the fastest read) is the right one.
   - A (LakeShark driver, register-level frames in burst mode): the host path
     is steady, and the chip itself returns a tight bulk (about +-80 ns) with
     rare reads up to 0.8 us late. The latest estimate picks exactly those, so
     A uses the median of K. */
static int s_est_a = 1, s_est_b = 0;    /* 0 latest, 1 median (`tsest`) */
static int cmpd(const void *a, const void *b) { const double x = *(const double *)a, y = *(const double *)b; return (x > y) - (x < y); }
static int ts_best(int (*rd)(uint8_t, uint32_t *, uint32_t *), uint8_t idx, double f, ts_ev_t *out)
{
    const double cpu = (double)esp_clk_cpu_freq();
    const int median = rd == ts_a ? s_est_a : s_est_b;
    double es[64];
    uint32_t vs[64], cs[64];
    int k = 0;
    for (int tries = 0; k < TS_K && tries < 3 * TS_K; tries++) {
        uint32_t v, c;
        if (rd(idx, &v, &c)) continue;      /* an unanswered read: try again */
        if (!k) out->c0 = c;
        es[k] = (double)(int32_t)(c - out->c0) * 1e9 / cpu - (double)v * 1e9 / f;
        vs[k] = v; cs[k] = c;
        k++;
    }
    if (!k) return -1;
    int pick = 0;
    if (median) {
        double sorted[64];
        memcpy(sorted, es, sizeof(double) * (size_t)k);
        qsort(sorted, (size_t)k, sizeof(double), cmpd);
        const double m = sorted[k / 2];
        for (int i = 0; i < k; i++) if (es[i] == m) { pick = i; break; }
    } else {
        for (int i = 1; i < k; i++) if (es[i] > es[pick]) pick = i;
    }
    out->e = es[pick]; out->v = vs[pick]; out->c = cs[pick];
    return 0;
}static float ts_sub(const ts_ev_t *x, const ts_ev_t *y)
{
    return (float)((double)(int32_t)(x->c0 - y->c0) * 1e9 / (double)esp_clk_cpu_freq() + x->e - y->e);
}
/* Tick rate: the same latched event, best of K at each end, 200 ms apart. */
static double ts_rate(int (*rd)(uint8_t, uint32_t *, uint32_t *), uint8_t idx)
{
    ts_ev_t a, b;
    if (ts_best(rd, idx, 32e6, &a)) return 0;
    vTaskDelay(pdMS_TO_TICKS(200));
    if (ts_best(rd, idx, 32e6, &b)) return 0;
    const double dt = (double)(uint32_t)(b.c - a.c) / (double)esp_clk_cpu_freq();
    return dt > 0 ? (double)(uint32_t)(b.v - a.v) / dt : 0;
}
/* `tsraw`: one latched event per radio read 64 times back to back, in time
   order, as ns against the first read (event estimate e = cycles - ticks/f).
   A host delay shows as a one-sided floor; a coarse or jittery counter as a
   sawtooth or clusters. */
#define TS_RAW 64
static bool s_tsraw;
static float s_raw[2][TS_RAW];
static uint32_t s_rawv[2][TS_RAW];
static void ts_raw(int (*rd)(uint8_t, uint32_t *, uint32_t *), uint8_t idx, double f, float *out, uint32_t *vout)
{
    const double cpu = (double)esp_clk_cpu_freq();
    uint32_t c0 = 0;
    double e0 = 0;
    for (int k = 0; k < TS_RAW; k++) {
        uint32_t v = 0, c = 0;
        if (rd(idx, &v, &c)) { out[k] = 0; vout[k] = 0; continue; }
        if (!c0) { c0 = c; e0 = -(double)v * 1e9 / f; }
        out[k] = (float)((double)(int32_t)(c - c0) * 1e9 / cpu - (double)v * 1e9 / f - e0);
        vout[k] = v;
    }
}

static void ts_step(flrc_run_t *f, unsigned got0)
{
    const int64_t dl = esp_timer_get_time() + 3000;
    while (f->got == got0 && esp_timer_get_time() < dl) esp_rom_delay_us(10);
    if (f->got == got0) { f->ts_miss++; return; }
    if (f->f_a == 0) {
        f->f_b = ts_rate(ts_b, 0);
        f->f_a = ts_rate(ts_a, 1);
        if (f->f_a < 1e6 || f->f_b < 1e6) { f->f_a = 0; f->ts_miss++; return; }
    }
    if (s_tsraw && f->ts_n == 0) {
        ts_raw(ts_a, 1, f->f_a, s_raw[0], s_rawv[0]);
        ts_raw(ts_b, 0, f->f_b, s_raw[1], s_rawv[1]);
    }
    ts_ev_t b1, a_s, a_d1, a_d2, b2;
    if (ts_best(ts_b, 0, f->f_b, &b1) || ts_best(ts_a, 0, f->f_a, &a_s) || ts_best(ts_a, 1, f->f_a, &a_d1) ||
        ts_best(ts_a, 1, f->f_a, &a_d2) || ts_best(ts_b, 0, f->f_b, &b2)) {
        f->ts_miss++;
        return;
    }
    if (f->ts_n >= f->count) return;
    const unsigned k = f->ts_n++;
    f->ts_d[0][k] = ts_sub(&a_s, &b1);     /* A sync    - B TX done */
    f->ts_d[1][k] = ts_sub(&a_d1, &b1);    /* A RX done - B TX done */
    f->ts_d[2][k] = ts_sub(&a_d1, &a_s);   /* A RX done - A sync */
    f->ts_d[3][k] = ts_sub(&a_d2, &a_d1);  /* A: one event, two best-of-K groups */
    f->ts_d[4][k] = ts_sub(&b2, &b1);      /* B: one event, two best-of-K groups */
}
static int cmpf(const void *a, const void *b) { const float x = *(const float *)a, y = *(const float *)b; return (x > y) - (x < y); }
static void ts_stat(const char *name, float *x, unsigned n)
{
    if (!n) return;
    qsort(x, n, sizeof(float), cmpf);
    const float med = x[n / 2], q1 = x[n / 4], q3 = x[(3 * n) / 4];
    printf("  %-26s median %10.1f ns  sigma(IQR) %7.1f ns  min %10.1f  max %10.1f\n",
           name, (double)med, (double)((q3 - q1) / 1.349f), (double)x[0], (double)x[n - 1]);
}

/* ---- reverse link: B sends, A receives ------------------------------------- */

/* B's transmitter from raw commands, as LakeShark's own LF PA setup does it:
   SelPa 0 (LF), SetPaConfig (LF, duty and slices from the RadioLib table),
   SetTxParams (power byte, 48 us ramp). Then per packet: IRQ clear, TX FIFO
   clear, the FIFO write, SetTx with no timeout, and a poll for TX_DONE. */
static int b_tx_setup(uint8_t code0, uint8_t cr, uint16_t len, int dbm)
{
    int e = b_flrc_params(code0, cr, len);
    const lr20xx_pa_lf_t pa = lr20xx_pa_lf_for_dbm(dbm);
    const uint8_t sel = 0x00;
    const uint8_t cfg[3] = { 0x00, (uint8_t)((pa.duty << 4) | pa.slices), 0x10 };
    const uint8_t txp[2] = { (uint8_t)pa.power, LR20XX_TX_RAMP_48US };
    if (!e) e = put(0x020F, &sel, 1);
    if (!e) e = put(0x0202, cfg, 3);
    if (!e) e = put(0x0203, txp, 2);
    return e;
}

static void b_tx_task(void *arg)
{
    flrc_run_t *f = arg;
    static const uint8_t TX0[3] = { 0, 0, 0 };
    static uint8_t buf[255];
    lrb_lock();
    int e = b_tx_setup((uint8_t)(f->code - 1), f->cr, f->len, -9);
    /* fs: fall back to FS after each TX, so the synthesizer keeps running
       between packets instead of restarting from standby RC. */
    const uint8_t fb = f->fs ? 3 : 1;
    if (!e) e = put(0x0206, &fb, 1);
    lrb_unlock();
    if (e) f->a_why = "B TX setup refused";
    if (!e && f->ts) {
        /* B: slot 0 = TX done. A: slot 0 = sync found, slot 1 = RX done. */
        const uint8_t b0 = 0x01, a0 = 0x03, a1 = 0x12;
        lrb_lock();
        e = put(0x0216, &b0, 1);
        lrb_unlock();
        if (!e && (lr20xx_write(0x0216, &a0, 1) != ESP_OK || lr20xx_write(0x0216, &a1, 1) != ESP_OK)) e = -1;
        if (e) f->a_why = "timestamp setup refused";
    }
    const uint32_t air = ls_lora_flrc_airtime_us(f->code, f->cr, F_PRE, f->len);
    f->a_t0 = esp_timer_get_time();
    for (unsigned n = 0; !e && n < f->count; n++) {
        for (unsigned i = 0; i < f->len; i++) buf[i] = pat((uint16_t)n, i);
        const unsigned got0 = f->got;
        const int64_t t0 = esp_timer_get_time();
        lrb_lock();
        e = lrb_raw_cmd(0x0116, ALL, 4);
        if (!e) e = lrb_raw_cmd(0x011F, NULL, 0);
        if (!e) e = lrb_raw_fifo_write(buf, f->len);
        if (!e) e = lrb_raw_cmd(0x020D, TX0, 3);
        lrb_unlock();
        const int64_t t1 = esp_timer_get_time();
        f->a_send_us += t1 - t0;
        if (e) { f->a_why = "B TX command refused"; break; }
        if (air > 1500) vTaskDelay(pdMS_TO_TICKS((air - 500) / 1000));
        const int64_t end = esp_timer_get_time() + air + 20000;
        uint32_t q = 0;
        for (;;) {
            lrb_lock();
            e = lrb_raw_irq(&q);
            lrb_unlock();
            if (e || (q & LRB_IRQ_TX_DONE) || esp_timer_get_time() > end) break;
            esp_rom_delay_us(30);
        }
        if (!e && !(q & LRB_IRQ_TX_DONE)) { f->a_why = "B TX did not finish"; e = -1; break; }
        f->a_wait_us += esp_timer_get_time() - t1;
        f->a_sent++;
        if (f->ts) ts_step(f, got0);
        if ((n & 15) == 15) vTaskDelay(1);
    }
    f->a_t1 = esp_timer_get_time();
    lrb_lock();
    static const uint8_t RC = 1;
    (void)lrb_raw_cmd(0x0206, &RC, 1);
    (void)lrb_hal()->standby(lrb_hal()->context);
    lrb_unlock();
    f->a_state = e ? -1 : 1;
    vTaskDelete(NULL);
}

/* A receives through LakeShark's own FLRC session, as LSX does. */
static void a_rx_task(void *arg)
{
    flrc_run_t *f = arg;
    bool held = ls_mesh_radio_hold_bg(true);
    const int64_t dl = esp_timer_get_time() + 1000000;
    while (!held && esp_timer_get_time() < dl) { vTaskDelay(1); held = ls_mesh_radio_hold_bg(true); }
    if (!held) { f->a_why = "mesh holds radio A"; ls_mesh_radio_hold_bg(false); f->b_state = -1; vTaskDelete(NULL); return; }
    const ls_fsk_cfg_t cfg = {
        .freq_hz = F_HZ, .sync_word = F_SYNC, .sync_bits = 32, .payload_bytes = (uint8_t)f->len,
        .preamble_bits = F_PRE, .power_dbm = -9, .flrc = f->code, .flrc_cr = f->cr,
    };
    const esp_log_level_t lvl = esp_log_level_get("ls_lora_lr");
    if (!f->keep_log) esp_log_level_set("ls_lora_lr", ESP_LOG_WARN);
    esp_err_t e = ls_lora_fsk_begin(&cfg);
    if (e != ESP_OK) f->a_why = esp_err_to_name(e);
    /* Packet reads at the 16 MHz capture clock too: at 2 MHz one poll that
       finds a packet costs over 1 ms, and back-to-back packets queue up. */
    if (!f->no_spin) ls_lora_set_burst_mode(true);
    f->b_ready = e == ESP_OK;
    static uint8_t buf[300];
    unsigned idle = 0;
    while (e == ESP_OK && !f->b_stop) {
        float rssi = 0;
        const int n = ls_lora_fsk_poll(buf, sizeof(buf), &rssi);
        if (n >= (int)f->len) { check(f, buf, rssi, 0); continue; }
        if (n < 0) { f->a_why = "A receive failed"; break; }
        if (++idle >= 64) { idle = 0; vTaskDelay(1); } else esp_rom_delay_us(20);
    }
    ls_lora_set_burst_mode(false);
    (void)ls_lora_fsk_end();
    esp_log_level_set("ls_lora_lr", lvl);
    ls_mesh_radio_hold_bg(false);
    f->b_state = e == ESP_OK ? 1 : -1;
    vTaskDelete(NULL);
}

/* lrb flrc [rate 2600|2080|1300|1040|650|520|325|260] [count] [len] [cr 1/2|3/4|2/3|none] [log] [nospin] [rev] [fs] [ts] */
int lrb_flrc_command(int argc, char **argv)
{
    if (!lrb_ready()) { printf("lrb flrc: radio B %s\n", lrb_status()); return 1; }
    if (lrb_uat_running()) { printf("lrb flrc: radio B is receiving UAT for AIR; leave AIR first\n"); return 1; }
    static const uint16_t K[8] = { 2600, 2080, 1300, 1040, 650, 520, 325, 260 };
    uint8_t code = 1, cr = LS_LORA_FLRC_CR_NONE;
    bool keep_log = false, no_spin = false, rev = false, fs = false, s_ts = false;
    TS_K = 6;
    s_tsraw = false;
    s_est_a = 1; s_est_b = 0;
    unsigned count = 200, len = 255;
    int pos = 0;
    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "1/2")) cr = LS_LORA_FLRC_CR_1_2;
        else if (!strcmp(argv[i], "3/4")) cr = LS_LORA_FLRC_CR_3_4;
        else if (!strcmp(argv[i], "2/3")) cr = LS_LORA_FLRC_CR_2_3;
        else if (!strcmp(argv[i], "none")) cr = LS_LORA_FLRC_CR_NONE;
        else if (!strcmp(argv[i], "log")) keep_log = true;
        else if (!strcmp(argv[i], "nospin")) no_spin = true;
        else if (!strcmp(argv[i], "rev")) rev = true;
        else if (!strcmp(argv[i], "fs")) fs = true;
        else if (!strcmp(argv[i], "ts")) { s_ts = true; rev = true; }
        else if (!strcmp(argv[i], "tsraw")) { s_ts = true; rev = true; s_tsraw = true; }
        else if (!strcmp(argv[i], "tsest") && i + 1 < argc) {
            /* tsest AB: one letter per radio, l = latest, m = median (default ml) */
            const char *s = argv[++i];
            if (strlen(s) == 2) { s_est_a = s[0] == 'm'; s_est_b = s[1] == 'm'; }
        }
        else if (!strcmp(argv[i], "tsk") && i + 1 < argc) { TS_K = atoi(argv[++i]); if (TS_K < 1) TS_K = 1; if (TS_K > 64) TS_K = 64; }
        else {
            const unsigned v = (unsigned)atoi(argv[i]);
            if (pos == 0) {
                uint8_t c = 0;
                for (unsigned k = 0; k < 8; k++) if (K[k] == v) c = (uint8_t)(k + 1);
                if (!c) { printf("lrb flrc: rate is one of 2600 2080 1300 1040 650 520 325 260 (kbps)\n"); return 1; }
                code = c;
            } else if (pos == 1) count = v;
            else len = v;
            pos++;
        }
    }
    if (count < 1 || count > 4000 || len < 8 || len > 255) { printf("lrb flrc: count 1..4000, len 8..255\n"); return 1; }
    memset(&s_f, 0, sizeof(s_f));
    s_f.ts = s_ts;
    if (s_ts) {
        float *m = ls_mem_plain(heap_caps_malloc(5u * count * sizeof(float), MALLOC_CAP_SPIRAM));
        if (!m) { printf("lrb flrc: no memory for timestamps\n"); return 1; }
        for (int k = 0; k < 5; k++) s_f.ts_d[k] = m + (size_t)k * count;
    }
    s_f.code = code; s_f.cr = cr; s_f.keep_log = keep_log; s_f.no_spin = no_spin; s_f.fs = fs; s_f.len = (uint16_t)len; s_f.count = (uint16_t)count;
    static const char *CRN[4] = { "1/2", "3/4", "none", "2/3" };
    const uint32_t air = ls_lora_flrc_airtime_us(code, cr, F_PRE, len);
    const char *tx = rev ? "B" : "A", *rxn = rev ? "A" : "B";
    printf("lrb flrc: %s sends %u x %u bytes at %u kbps FLRC, CR %s (%lu us on air each), 915.000 MHz -9 dBm; %s receives\n",
           tx, count, len, K[code - 1], CRN[cr], (unsigned long)air, rxn);

    const lr2021_iq_rx saved = lrb_dev()->rx;
    lr2021_iq_rx rx = saved;
    rx.frequency_hz = F_HZ;
    rx.gain_step = 0;              /* the chip's AGC for packets */
    int e = lrb_configure(&rx);
    if (e) { printf("lrb flrc: B configure %d\n", e); return 1; }
    if (rev) {
        /* The receiving side (A) here uses the b_* fields, the sender (B) the a_* ones. */
        s_f.a_state = 2;
        if (xTaskCreatePinnedToCore(a_rx_task, "flrc_arx", 4096, &s_f, 5, NULL, 0) != pdPASS) { printf("lrb flrc: no task\n"); return 1; }
        for (int i = 0; i < 200 && !s_f.b_ready && !s_f.b_state; i++) vTaskDelay(pdMS_TO_TICKS(5));
        if (!s_f.b_ready) {
            s_f.b_stop = true;
            for (int i = 0; i < 100 && !s_f.b_state; i++) vTaskDelay(pdMS_TO_TICKS(5));
            printf("lrb flrc: A did not start FLRC RX: %s\n", s_f.a_why ? s_f.a_why : "?");
            (void)lrb_configure(&saved);
            return 1;
        }
        s_f.a_state = 0;
        if (xTaskCreatePinnedToCore(b_tx_task, "flrc_btx", 4096, &s_f, 6, NULL, 1) != pdPASS) { s_f.a_state = -1; s_f.a_why = "no task"; }
    } else {
        s_f.a_state = 2;               /* not started: B must not re-arm on silence yet */
        if (xTaskCreatePinnedToCore(b_task, "flrc_b", 4096, &s_f, 6, NULL, 1) != pdPASS) { printf("lrb flrc: no task\n"); return 1; }
        for (int i = 0; i < 100 && !s_f.b_ready && !s_f.b_state; i++) vTaskDelay(pdMS_TO_TICKS(5));
        if (!s_f.b_ready) { s_f.b_stop = true; printf("lrb flrc: B did not start FLRC RX\n"); vTaskDelay(pdMS_TO_TICKS(50)); (void)lrb_configure(&saved); return 1; }
        s_f.a_state = 0;
        if (xTaskCreatePinnedToCore(a_task, "flrc_a", 4096, &s_f, 5, NULL, 0) != pdPASS) { s_f.a_state = -1; s_f.a_why = "no task"; }
    }
    const int64_t give_up = esp_timer_get_time() + 30000000;
    while (s_f.a_state == 0 && esp_timer_get_time() < give_up) vTaskDelay(pdMS_TO_TICKS(20));
    vTaskDelay(pdMS_TO_TICKS(60));     /* the last packet arrives */
    s_f.b_stop = true;
    for (int i = 0; i < 100 && !s_f.b_state; i++) vTaskDelay(pdMS_TO_TICKS(5));
    (void)lrb_configure(&saved);

    if (s_f.a_state < 0) printf("lrb flrc: %s stopped after %u packets: %s\n", tx, s_f.a_sent, s_f.a_why ? s_f.a_why : "?");
    const unsigned good = s_f.got - s_f.junk - s_f.dup;
    const double a_ms = (s_f.a_t1 - s_f.a_t0) / 1000.0;
    const double bits = (double)good * len * 8;
    printf("lrb flrc: %s sent %u in %.1f ms (%.0f kbps offered, air %u kbps raw); per packet %.0f us in send, %.0f us to the end of TX\n",
           tx, s_f.a_sent, a_ms, a_ms > 0 ? s_f.a_sent * len * 8.0 / a_ms : 0.0, K[code - 1],
           s_f.a_sent ? (double)s_f.a_send_us / s_f.a_sent : 0.0, s_f.a_sent ? (double)s_f.a_wait_us / s_f.a_sent : 0.0);
    if (!rev) printf("lrb flrc: B's RX FIFO held up to %u bytes\n", s_f.max_level);
    if (!rev) printf("lrb flrc: A's BUSY waits slept a tick %lu times (%s)\n", (unsigned long)s_f.a_ticks, s_f.no_spin ? "burst mode off" : "burst mode");
    printf("lrb flrc: %s got %u of %u (%.1f%%), %u exact, %u bit errors (BER %.2e), %u junk, %u repeats, %u re-arms\n",
           rxn, good, s_f.a_sent, s_f.a_sent ? 100.0 * good / s_f.a_sent : 0.0, s_f.exact, s_f.bits_bad,
           bits > 0 ? s_f.bits_bad / bits : 0.0, s_f.junk, s_f.dup, s_f.rearms);
    if (s_f.junk) {
        printf("lrb flrc: junk holding a shifted packet %u, none %u; first shifts", s_f.shift_n, s_f.shift_none);
        for (unsigned i = 0; i < s_f.shift_n && i < 8; i++) printf(" %d", s_f.shifts[i]);
        printf("\n");
    }
    if (good) printf("lrb flrc: goodput %.0f kbps, RSSI %.1f dBm, frequency offset %+.0f Hz\n",
                     a_ms > 0 ? s_f.exact * len * 8.0 / a_ms : 0.0, s_f.rssi_sum / good, s_f.fo_sum / good);
    if (s_f.ts) {
        printf("lrb flrc ts: %u packets timed, %u missed; tick B %.3f Hz, A %.3f Hz (%+.1f ppm apart)\n",
               s_f.ts_n, s_f.ts_miss, s_f.f_b, s_f.f_a, s_f.f_b > 0 ? (s_f.f_a / s_f.f_b - 1.0) * 1e6 : 0.0);
        ts_stat("A sync - B TX done", s_f.ts_d[0], s_f.ts_n);
        ts_stat("A RX done - B TX done", s_f.ts_d[1], s_f.ts_n);
        ts_stat("A RX done - A sync", s_f.ts_d[2], s_f.ts_n);
        ts_stat("A event read twice", s_f.ts_d[3], s_f.ts_n);
        ts_stat("B event read twice", s_f.ts_d[4], s_f.ts_n);
        if (s_tsraw) {
            for (int r = 0; r < 2; r++) {
                printf("lrb flrc tsraw %s (ns vs first read; ticks of first %lu):", r ? "B" : "A", (unsigned long)s_rawv[r][0]);
                for (int k = 0; k < TS_RAW; k++) printf("%s%.0f", (k % 16) ? " " : "\n  ", (double)s_raw[r][k]);
                printf("\n");
            }
        }
        heap_caps_free(s_f.ts_d[0]);
    }
    return good == s_f.a_sent && s_f.a_sent == count ? 0 : 1;
}

/* ---- `lrb tdoa`: both radios time one foreign packet ----------------------

   One transmitter, two receivers: the primitive behind locating a sender by
   time difference of arrival. Radio A stays with LakeShark's mesh receiver
   (it keeps hearing and handling packets as usual); radio B runs a raw LoRa
   receiver on the same channel. Both latch sync, header and RX done
   (SetTimestampSource slots 0, 1, 2). On every packet B receives, both
   radios' stamps are read and put on the CPU clock (A median of K, B latest
   of K, as `ts` measured), and A - B is printed per event. With the two
   antennas side by side it should be the fixed receiver offset; antennas
   apart add the path difference (3.3 ns a metre). */
int lrb_tdoa_command(int argc, char **argv)
{
    unsigned secs = 300, sf = 7, bw = 62500, sync = 0x12, ble = 0;
    double mhz = 910.525;
    TS_K = 16;
    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "ble")) {
            /* BLE advertising instead: A through LakeShark's BLE engine, B raw. */
            ble = 37;
            if (i + 1 < argc && atoi(argv[i + 1]) >= 37 && atoi(argv[i + 1]) <= 39) ble = (unsigned)atoi(argv[++i]);
            continue;
        }
        if (!strcmp(argv[i], "f") && i + 1 < argc) mhz = atof(argv[++i]);
        else if (!strcmp(argv[i], "sf") && i + 1 < argc) sf = (unsigned)atoi(argv[++i]);
        else if (!strcmp(argv[i], "bw") && i + 1 < argc) bw = (unsigned)atoi(argv[++i]);
        else if (!strcmp(argv[i], "sync") && i + 1 < argc) sync = (unsigned)strtoul(argv[++i], NULL, 16);
        else if (!strcmp(argv[i], "k") && i + 1 < argc) { TS_K = atoi(argv[++i]); if (TS_K < 1) TS_K = 1; if (TS_K > 64) TS_K = 64; }
        else if (atoi(argv[i]) > 0) secs = (unsigned)atoi(argv[i]);
    }
    if (secs > 7200) secs = 7200;
    if (sf < 5 || sf > 12) { printf("lrb tdoa: sf 5..12\n"); return 1; }
    if (!lrb_ready()) { printf("lrb tdoa: radio B %s\n", lrb_status()); return 1; }
    if (lrb_uat_running()) { printf("lrb tdoa: radio B is receiving UAT for AIR; leave AIR first\n"); return 1; }
    if (ble) mhz = ble == 37 ? 2402.0 : ble == 38 ? 2426.0 : 2480.0;
    const uint32_t hz = (uint32_t)(mhz * 1e6 + 0.5);
    const lr20xx_lora_bw_t bwc = lr20xx_lora_bw_nearest(bw);
    const double sym_ms = (double)(1u << sf) / (double)bw * 1000.0;
    if (ble) printf("lrb tdoa: BLE advertising channel %u (%.0f MHz, LE 1M) for %u s, K %d; A = LakeShark BLE engine, B = raw\n",
                    ble, mhz, secs, TS_K);
    else printf("lrb tdoa: %.4f MHz LoRa SF%u BW%u sync 0x%02X for %u s, K %d; A = mesh receiver, B = raw receiver\n",
                mhz, sf, bw, sync, secs, TS_K);
    const lr2021_iq_rx saved = lrb_dev()->rx;
    lr2021_iq_rx rx = saved;
    rx.frequency_hz = hz;
    rx.gain_step = 0;
    int e = lrb_configure(&rx);
    if (e) { printf("lrb tdoa: B configure %d\n", e); return 1; }
    const uint8_t type = 0, mod[2] = { (uint8_t)((sf << 4) | bwc.code), (uint8_t)(0x10 | (sym_ms >= 16.0 ? 1 : 0)) };
    static const uint8_t PKT[4] = { 0, 8, 0, 0x02 };    /* preamble 8, explicit header, CRC on */
    const uint8_t sw = (uint8_t)sync, fb = 3;
    static const uint8_t SRC[3] = { 0x03, 0x14, 0x22 };   /* slot 0 sync, 1 header, 2 RX done */
    /* BLE: channel index seeds the whitening (bit 6 set), bit reversed; CRC
       init 0x555555; access address 0x8E89BED6 (as LakeShark's BLE engine). */
    unsigned seed = 0x40u | ble, whit = 0;
    for (unsigned b = 0; b < 7; b++) whit |= ((seed >> b) & 1u) << (6 - b);
    const uint8_t btype = 3, bmod[2] = { 0, 0xFF };
    const uint8_t bchp[9] = { 0x00, (uint8_t)whit, 0x55, 0x55, 0x55, 0x8E, 0x89, 0xBE, 0xD6 };
    lrb_lock();
    e = lrb_hal()->standby(lrb_hal()->context);
    if (ble) {
        if (!e) e = put(0x0207, &btype, 1);
        if (!e) e = put(0x0260, bmod, 2);
        if (!e) e = put(0x0261, bchp, 9);
    } else {
        if (!e) e = put(0x0207, &type, 1);
        if (!e) e = put(0x0220, mod, 2);
        if (!e) e = put(0x0221, PKT, 4);
        if (!e) e = put(0x0223, &sw, 1);
    }
    if (!e) e = put(0x0206, &fb, 1);
    for (int s = 0; !e && s < 3; s++) e = put(0x0216, &SRC[s], 1);
    if (!e) e = lrb_raw_cmd(0x0116, ALL, 4);
    if (!e) e = lrb_raw_cmd(0x011E, NULL, 0);
    if (!e) e = lrb_raw_cmd(0x020C, CONT, 3);
    lrb_unlock();
    if (e) { printf("lrb tdoa: B setup %d\n", e); (void)lrb_configure(&saved); return 1; }
    bool held = false;
    if (ble) {
        held = ls_mesh_radio_hold_bg(true);
        for (int i = 0; i < 100 && !held; i++) { vTaskDelay(pdMS_TO_TICKS(10)); held = ls_mesh_radio_hold_bg(true); }
        const esp_err_t ae = held ? lr20xx_exp_begin(LR20XX_ENGINE_BLE, 0, ble, 0) : ESP_ERR_INVALID_STATE;
        if (ae != ESP_OK) {
            printf("lrb tdoa: A BLE engine %s\n", held ? esp_err_to_name(ae) : "mesh holds radio A");
            ls_mesh_radio_hold_bg(false);
            lrb_lock(); (void)lrb_hal()->standby(lrb_hal()->context); lrb_unlock();
            (void)lrb_configure(&saved);
            return 1;
        }
    }
    for (int s = 0; s < 3; s++)
        if (lr20xx_write(0x0216, &SRC[s], 1) != ESP_OK) { printf("lrb tdoa: A timestamp setup refused\n"); break; }
    enum { MAXP = 512 };
    float *d = ls_mem_plain(heap_caps_malloc(3u * MAXP * sizeof(float), MALLOC_CAP_SPIRAM));
    if (!d) { printf("lrb tdoa: no memory\n"); (void)lrb_configure(&saved); return 1; }
    unsigned n = 0, pk = 0, stale = 0, a_pk = 0;
    static uint8_t abuf[256];
    double f_a = 0, f_b = 0;
    static uint8_t buf[256];
    const int64_t t0 = esp_timer_get_time(), end = t0 + (int64_t)secs * 1000000;
    while (esp_timer_get_time() < end) {
        uint32_t q = 0;
        unsigned level = 0;
        lrb_lock();
        e = lrb_raw_irq(&q);
        if (!e && (q & LRB_IRQ_RX_DONE)) {
            uint8_t lv[2] = { 0 };
            e = lrb_raw_read(0x011C, lv, 2);
            level = ((unsigned)lv[0] << 8) | lv[1];
            if (level > sizeof(buf)) level = sizeof(buf);
            if (!e && level) e = lrb_raw_fifo_read(buf, level);
            if (!e) e = lrb_raw_cmd(0x0116, ALL, 4);
            if (!e) e = lrb_raw_cmd(0x011E, NULL, 0);
        }
        lrb_unlock();
        if (e) { printf("lrb tdoa: B read %d\n", e); break; }
        if (ble) {                       /* keep A's engine serviced; its stamps stay latched */
            lr20xx_engine_packet_t ap;
            if (lr20xx_exp_poll(abuf, sizeof(abuf), &ap) > 0) a_pk++;
        }
        if (!(q & LRB_IRQ_RX_DONE)) { vTaskDelay(1); continue; }
        pk++;
        if (f_a == 0) {                  /* tick rates on the first packet's RX done */
            f_b = ts_rate(ts_b, 2);
            f_a = ts_rate(ts_a, 2);
            printf("lrb tdoa: ticks B %.1f Hz, A %.1f Hz\n", f_b, f_a);
            if (f_a < 1e6 || f_b < 1e6) { f_a = 0; }
        }
        ts_ev_t ev[2][3];
        bool ok = f_a > 0;
        for (int s = 0; ok && s < 3; s++)
            ok = !ts_best(ts_b, (uint8_t)s, f_b, &ev[1][s]) && !ts_best(ts_a, (uint8_t)s, f_a, &ev[0][s]);
        lrb_lock();
        (void)lrb_raw_cmd(0x020C, CONT, 3);
        lrb_unlock();
        if (!ok) { printf("lrb tdoa: packet %u: timestamp read failed\n", pk); continue; }
        float x[3];
        for (int s = 0; s < 3; s++) x[s] = ts_sub(&ev[0][s], &ev[1][s]);
        const bool same = fabsf(x[2]) < 1e6f;    /* A heard this packet too (else its stamp is older) */
        if (ble) {
            /* Advertising payloads carry device addresses: lengths only, and only the first 40 lines. */
            if (pk <= 40) printf("  #%u t=%llds len %u  A-B sync %9.0f  done %9.0f ns%s\n", pk,
                                 (long long)((esp_timer_get_time() - t0) / 1000000), level, (double)x[0], (double)x[2],
                                 same ? "" : "  (A did not hear it)");
        } else
            printf("  #%u t=%llds len %u [%02X %02X %02X %02X]  A-B sync %9.0f  header %9.0f  done %9.0f ns%s\n",
                   pk, (long long)((esp_timer_get_time() - t0) / 1000000), level, buf[0], buf[1], buf[2], buf[3],
                   (double)x[0], (double)x[1], (double)x[2], same ? "" : "  (A did not hear it)");
        if (!same) { stale++; continue; }
        if (n < MAXP) { d[n] = x[0]; d[MAXP + n] = x[1]; d[2 * MAXP + n] = x[2]; n++; }
    }
    lrb_lock();
    (void)lrb_hal()->standby(lrb_hal()->context);
    lrb_unlock();
    (void)lrb_configure(&saved);
    static const uint8_t NONE[3] = { 0x00, 0x10, 0x20 };
    for (int s = 0; s < 3; s++) (void)lr20xx_write(0x0216, &NONE[s], 1);
    if (ble) { (void)lr20xx_exp_end(); ls_mesh_radio_hold_bg(false); }
    printf("lrb tdoa: done, B heard %u packets, A heard %u of them, %u not (A engine counted %u)\n", pk, n, stale, a_pk);
    ts_stat("A - B sync", d, n);
    ts_stat("A - B header", d + MAXP, n);
    ts_stat("A - B RX done", d + 2 * MAXP, n);
    heap_caps_free(d);
    return 0;
}