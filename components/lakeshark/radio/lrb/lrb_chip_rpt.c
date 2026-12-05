/* A MeshCore repeater on radio B's own CPU (`lrb chip rpt`).

   Alex Beal's mesh.bin (lr2021-re, MIT; pram-repeater.md) in radio B's
   Patch RAM. The chip receives, reads MeshCore's header, drops duplicates,
   adds its hash to a flood's path or takes it off a direct packet's, waits
   MeshCore's random retransmit delay and sends the packet again, all from
   the ROM's own radio event loop. Its CPU can't reach the TX FIFO, so it
   clocks WriteTxFifo into its own SPI slave through its NSS/SCK/MOSI pads:
   the P4 lets go of those three pins for as long as the repeater runs
   (lrb_pins_release) and takes them back only to read the counters or stop
   it. No task, no interrupt and no polling on the P4: radio A, the mesh and
   every app carry on as before.

     lrb chip rpt start [MHz] [sf N] [bw kHz] [cr 5..8] [pre N] [dbm N] [id HEX8] [hb N]
                        default: this board's mesh channel (radio A's LoRa
                        settings), 0 dBm, an ID made from the P4's MAC
     lrb chip rpt stat | stop
     lrb chip rpt test [MHz] [n] [dbm N]
                        A sends MeshCore-shaped packets (floods with 0-3
                        hops, directs through B, directs for others, repeats
                        of a flood with a longer path); each repeat B sends
                        is checked byte for byte against MeshCore's rules.
                        Default 915.000 MHz, -9 dBm.

   No adverts yet: MeshCore signs them (Ed25519) and the chip only sends a
   stored one; without it companions don't list the repeater by name, but
   it repeats. */
#include "lrb.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_mac.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "ls_lora.h"
#include "ls_lora_lr20xx.h"
#include "lr2021_mesh_image.h"

bool ls_mesh_radio_hold(bool hold);
int lrb_chip_load(const uint32_t *w, unsigned n, const uint8_t *hello, size_t hn, const char *magic);
bool lrb_chip_aprs_running(void);

/* mesh.bin's 20 status words */
enum { R_STATE, R_RX, R_CRC, R_HDR, R_FLOOD, R_DIRECT, R_DUP, R_IGN, R_BUSY, R_TXDONE, R_SPIFAIL,
       R_EVENTS, R_LASTLEN, R_QUSED, R_NEXT, R_IRQ, R_UP, R_ADV, R_TRACE, R_SNR, R_N };

typedef struct {
    uint32_t hz, bw_hz;
    uint8_t id[4], sf, bwc, cr, pre, hb;   /* cr: 1..4 = 4/5..4/8 */
    int dbm;
} rpt_cfg_t;

static struct {
    bool running;
    rpt_cfg_t c;
    lr2021_iq_rx saved;
    int64_t t0;
} s_r;

bool lrb_chip_rpt_running(void) { return s_r.running; }

static uint32_t le32(const uint8_t *b) { return b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24; }

static int bw_code(uint32_t bw_hz)
{
    switch (bw_hz) {
    case 62500: return 3;
    case 125000: return 4;
    case 250000: return 5;
    case 500000: return 6;
    default: return -1;
    }
}

/* A stable ID per board with nothing stored: FNV-1a over a tag and the MAC. */
static void default_id(uint8_t id[4])
{
    uint8_t mac[6] = { 0 };
    (void)esp_efuse_mac_get_default(mac);
    uint32_t h = 2166136261u;
    for (const char *t = "lrb chip rpt"; *t; t++) h = (h ^ (uint8_t)*t) * 16777619u;
    for (int i = 0; i < 6; i++) h = (h ^ mac[i]) * 16777619u;
    for (int i = 0; i < 4; i++) id[i] = (uint8_t)(h >> (24 - 8 * i));
    if (id[0] == 0x00 || id[0] == 0xFF) id[0] ^= 0x5A;
}

/* Entry 1: op, params; the 20-word reply. */
static int rpt_call(uint8_t op, const uint8_t *x, size_t xn, uint32_t v[R_N])
{
    uint8_t a[16] = { 1, op }, r[80];
    if (xn > 14) return -1;
    if (xn) memcpy(a + 2, x, xn);
    const int e = lrb_raw_read_args(0x012D, a, 2 + xn, r, sizeof r, NULL);
    if (!e && v) for (unsigned i = 0; i < R_N; i++) v[i] = le32(r + 4 * i);
    return e;
}

/* Pins back, two GetStatus to settle the chip's SPI slave (Beal does the
   same), the call, pins free again while the repeater runs. */
static int rpt_call_pins(uint8_t op, uint32_t v[R_N])
{
    uint8_t st[2];
    (void)lrb_pins_take();
    (void)lrb_raw_read(0x0100, st, 2);
    (void)lrb_raw_read(0x0100, st, 2);
    const int e = rpt_call(op, NULL, 0, v);
    if (op != 0) (void)lrb_pins_release();
    return e;
}

/* Radio B as a LoRa radio on the repeater's channel. Lock held. */
static int b_lora_setup(const rpt_cfg_t *c)
{
    static const uint8_t ALL[4] = { 0xFF, 0xFF, 0xFF, 0xFF };
    const bool ldro = ((uint64_t)1 << c->sf) * 1000000ull >= 16000ull * c->bw_hz;
    const uint8_t type = 0, mod[2] = { (uint8_t)((c->sf << 4) | c->bwc), (uint8_t)((c->cr << 4) | (ldro ? 1 : 0)) };
    const uint8_t pkt[4] = { 0, c->pre, 255, 0x02 }, sync = 0x12, sel = 0;
    const lr20xx_pa_lf_t pa = lr20xx_pa_lf_for_dbm(c->dbm);
    const uint8_t pacfg[3] = { 0x00, (uint8_t)((pa.duty << 4) | pa.slices), 0x10 };
    const uint8_t txp[2] = { (uint8_t)pa.power, LR20XX_TX_RAMP_48US };
    const uint8_t f[4] = { (uint8_t)(c->hz >> 24), (uint8_t)(c->hz >> 16), (uint8_t)(c->hz >> 8), (uint8_t)c->hz };
    int e = lrb_hal()->standby(lrb_hal()->context);
    if (!e) e = lrb_raw_cmd(0x0207, &type, 1);
    if (!e) e = lrb_raw_cmd(0x0200, f, 4);
    if (!e) e = lrb_raw_cmd(0x0220, mod, 2);
    if (!e) e = lrb_raw_cmd(0x0221, pkt, 4);
    if (!e) e = lrb_raw_cmd(0x0223, &sync, 1);
    if (!e) e = lrb_raw_cmd(0x020F, &sel, 1);
    if (!e) e = lrb_raw_cmd(0x0202, pacfg, 3);
    if (!e) e = lrb_raw_cmd(0x0203, txp, 2);
    if (!e) e = lrb_raw_cmd(0x0116, ALL, 4);
    return e;
}

static void print_stat(const char *who, const uint32_t v[R_N])
{
    printf("%s: chip up %lu s, heard %lu (CRC errors %lu, header errors %lu)\n", who, (unsigned long)v[R_UP],
           (unsigned long)v[R_RX], (unsigned long)v[R_CRC], (unsigned long)v[R_HDR]);
    printf("  forwarded %lu floods, %lu directs, %lu traces; %lu duplicates, %lu not for us\n",
           (unsigned long)v[R_FLOOD], (unsigned long)v[R_DIRECT], (unsigned long)v[R_TRACE], (unsigned long)v[R_DUP],
           (unsigned long)v[R_IGN]);
    printf("  sent %lu, queue full %lu, SPI pad writes failed %lu, queued now %lu, last SNR %.2f dB, events %lu\n",
           (unsigned long)v[R_TXDONE], (unsigned long)v[R_BUSY], (unsigned long)v[R_SPIFAIL],
           (unsigned long)((v[R_STATE] >> 8) & 0xFF), (int32_t)v[R_SNR] / 4.0, (unsigned long)v[R_EVENTS]);
}

static int rpt_start(const rpt_cfg_t *c)
{
    if (s_r.running) { printf("lrb chip rpt: already repeating (stat / stop)\n"); return 1; }
    if (lrb_chip_aprs_running()) { printf("lrb chip rpt: the APRS receiver has radio B (lrb chip aprs stop)\n"); return 1; }
    if (!lrb_ready()) { printf("lrb chip rpt: radio B not ready\n"); return 1; }
    s_r.c = *c;
    s_r.saved = lrb_dev()->rx;
    lr2021_iq_rx rx = s_r.saved;
    rx.frequency_hz = c->hz;
    rx.gain_step = 0;
    rx.path = LR2021_IQ_PATH_AUTO;
    int e = lrb_configure(&rx);
    if (e) { printf("lrb chip rpt: B configure %d\n", e); return 1; }
    lrb_lock();
    static const uint8_t HELLO[1] = { 2 };
    const int64_t t = esp_timer_get_time();
    e = lrb_chip_load(lr2021_mesh_image, LR2021_MESH_WORDS, HELLO, 1, "MSH1");
    const long load_ms = (long)((esp_timer_get_time() - t) / 1000);
    if (!e) e = b_lora_setup(c);
    uint32_t v[R_N];
    if (!e) {
        const uint8_t p[13] = { c->id[0], c->id[1], c->id[2], c->id[3], c->pre, c->pre, c->hb, c->sf, c->bwc, c->cr,
                                5, 3, 64 };   /* MeshCore's delay factors 0.5 flood, 0.3 direct; 64 hops */
        e = rpt_call(1, p, sizeof p, v);
    }
    if (!e) e = lrb_pins_release();
    if (e) {
        printf("lrb chip rpt: start failed %d\n", e);
        (void)lrb_pins_take();
        (void)lrb_hal()->standby(lrb_hal()->context);
        (void)lrb_hal()->reset(lrb_hal()->context);
        lrb_unlock();
        (void)lrb_configure(&s_r.saved);
        return 1;
    }
    s_r.running = true;
    s_r.t0 = esp_timer_get_time();
    printf("lrb chip rpt: MeshCore repeater on radio B's CPU (%u words loaded in %ld ms)\n", (unsigned)LR2021_MESH_WORDS, load_ms);
    printf("  %.4f MHz SF%u BW%.1f kHz CR4/%u, preamble %u, %d dBm, ID %02X%02X%02X%02X (path hash %02X), pad half-bit %u cycles\n",
           c->hz / 1e6, c->sf, c->bw_hz / 1000.0, c->cr + 4, c->pre, c->dbm, c->id[0], c->id[1], c->id[2], c->id[3],
           c->id[0], c->hb);
    printf("  B's NSS/SCK/MOSI are released; the P4 does nothing for it until stat or stop\n");
    return 0;
}

static int rpt_stop(void)
{
    if (!s_r.running) { printf("lrb chip rpt: not running\n"); return 1; }
    uint32_t v[R_N];
    const int e = rpt_call_pins(0, v);    /* the ROM's handler and the pads back */
    if (!e) print_stat("lrb chip rpt", v);
    else printf("lrb chip rpt: stop call failed %d\n", e);
    (void)lrb_hal()->standby(lrb_hal()->context);
    (void)lrb_hal()->reset(lrb_hal()->context);   /* clears Patch RAM */
    s_r.running = false;
    lrb_unlock();
    (void)lrb_configure(&s_r.saved);
    printf("lrb chip rpt: stopped after %lld s; radio B back to its receive setup\n",
           (long long)((esp_timer_get_time() - s_r.t0) / 1000000));
    return e ? 1 : 0;
}

static int rpt_stat(uint32_t v[R_N], bool show)
{
    if (!s_r.running) { printf("lrb chip rpt: not running\n"); return 1; }
    const int e = rpt_call_pins(2, v);
    if (e) { printf("lrb chip rpt: status call failed %d\n", e); return 1; }
    if (show) print_stat("lrb chip rpt", v);
    return 0;
}

/* ---- the bench test --------------------------------------------------------- */

static bool hold_a(void)
{
    bool held = ls_mesh_radio_hold(true);
    for (int i = 0; i < 100 && !held; i++) { vTaskDelay(pdMS_TO_TICKS(10)); held = ls_mesh_radio_hold(true); }
    if (!held) ls_mesh_radio_hold(false);
    return held;
}

static uint8_t rnd8(void) { return (uint8_t)esp_random(); }

enum { K_FLOOD, K_DIRECT_US, K_DIRECT_OTHER, K_DUP, K_N };
static const char *const KIND[K_N] = { "flood", "direct via B", "direct, not B", "flood again" };

/* One test packet and what B must send for it (exp_n 0: nothing). */
static size_t make(unsigned kind, const uint8_t id[4], uint8_t *last, size_t *last_n, uint8_t *p, uint8_t *exp, size_t *exp_n,
                   unsigned *hops)
{
    *exp_n = 0;
    if (kind == K_DUP && *last_n) {        /* the last flood one hop further on: same type and payload */
        const unsigned cnt = last[1] & 63, pay = 2 + cnt;
        size_t n = 0;
        p[n++] = last[0];
        p[n++] = (uint8_t)(cnt + 1);
        memcpy(p + n, last + 2, cnt); n += cnt;
        p[n++] = (uint8_t)(rnd8() | 1);
        memcpy(p + n, last + pay, *last_n - pay); n += *last_n - pay;
        *hops = cnt + 1;
        return n;
    }
    if (kind == K_DUP) kind = K_FLOOD;
    const unsigned plen = 20 + esp_random() % 121;
    size_t n = 0;
    if (kind == K_FLOOD) {
        const unsigned type = esp_random() % 9, cnt = esp_random() % 4;
        p[n++] = (uint8_t)((type << 2) | 1);
        p[n++] = (uint8_t)cnt;
        for (unsigned i = 0; i < cnt; i++) { uint8_t h = rnd8(); if (h == id[0]) h ^= 0x80; p[n++] = h; }
        for (unsigned i = 0; i < plen; i++) p[n++] = rnd8();
        *hops = cnt;
        /* expected: our hash after the path, path length + 1 */
        size_t m = 0;
        exp[m++] = p[0]; exp[m++] = (uint8_t)(cnt + 1);
        memcpy(exp + m, p + 2, cnt); m += cnt;
        exp[m++] = id[0];
        memcpy(exp + m, p + 2 + cnt, plen); m += plen;
        *exp_n = m;
        memcpy(last, p, n); *last_n = n;
        return n;
    }
    /* direct: TXT_MSG-like payload type 2, route 2, 1..3 hops left */
    const unsigned cnt = 1 + esp_random() % 3;
    p[n++] = (uint8_t)((2 << 2) | 2);
    p[n++] = (uint8_t)cnt;
    for (unsigned i = 0; i < cnt; i++) { uint8_t h = rnd8(); if (h == id[0]) h ^= 0x80; p[n++] = h; }
    if (kind == K_DIRECT_US) p[2] = id[0];
    for (unsigned i = 0; i < plen; i++) p[n++] = rnd8();
    *hops = cnt;
    if (kind == K_DIRECT_US) {                /* expected: our hash off the front */
        size_t m = 0;
        exp[m++] = p[0]; exp[m++] = (uint8_t)(cnt - 1);
        memcpy(exp + m, p + 3, n - 3); m += n - 3;
        *exp_n = m;
    }
    return n;
}

static int rpt_test(uint32_t hz, unsigned n, int dbm, unsigned hb)
{
    bool started = false;
    if (!s_r.running) {
        rpt_cfg_t c = { .hz = hz, .bw_hz = 62500, .sf = 7, .bwc = 3, .cr = 1, .pre = 16, .hb = (uint8_t)hb, .dbm = dbm };
        default_id(c.id);
        if (rpt_start(&c)) return 1;
        started = true;
    } else if (s_r.c.dbm > 0 || s_r.c.hz < 902000000u || s_r.c.hz > 928000000u) {
        printf("lrb chip rpt test: the running repeater is on %.4f MHz at %d dBm; the bench test is 902-928 MHz at 0 dBm or less\n",
               s_r.c.hz / 1e6, s_r.c.dbm);
        return 1;
    }
    const rpt_cfg_t *c = &s_r.c;
    if (!hold_a()) { printf("lrb chip rpt test: mesh holds radio A\n"); if (started) rpt_stop(); return 1; }
    ls_lora_cfg_t saved, cfg;
    const ls_lora_cfg_t *cur = ls_lora_cfg();
    if (cur) saved = *cur; else ls_lora_cfg_default(&saved);
    cfg = saved;
    cfg.freq_hz = c->hz; cfg.sf = c->sf; cfg.bw_hz = c->bw_hz; cfg.cr = (uint8_t)(c->cr + 4); cfg.power_dbm = (int8_t)dbm;
    cfg.preamble = c->pre; cfg.sync_word = 0x12; cfg.crc_on = true; cfg.invert_iq = false; cfg.implicit_rx_bytes = 0;
    uint32_t v0[R_N], v1[R_N];
    int rc = 1;
    if (ls_lora_configure(&cfg) != ESP_OK) { printf("lrb chip rpt test: radio A LoRa setup failed\n"); goto out; }
    if (rpt_stat(v0, false)) goto out;
    printf("lrb chip rpt test: A sends %u MeshCore-shaped packets on %.4f MHz at %d dBm; B (path hash %02X) repeats\n",
           n, c->hz / 1e6, dbm, c->id[0]);
    static uint8_t p[256], exp[256], last[256], got[256];
    size_t last_n = 0;
    unsigned want = 0, exact = 0, wrong = 0, missed = 0, quiet = 0, extra = 0;
    for (unsigned k = 0; k < n; k++) {
        static const uint8_t ORDER[5] = { K_FLOOD, K_DIRECT_US, K_FLOOD, K_DIRECT_OTHER, K_DUP };
        const unsigned kind = ORDER[k % 5];
        size_t en = 0;
        unsigned hops = 0;
        const size_t pn = make(kind, c->id, last, &last_n, p, exp, &en, &hops);
        const uint32_t air = ls_lora_airtime_ms((int)pn);
        if (ls_lora_send(p, pn) != ESP_OK) { printf("  #%u: A send refused\n", k); break; }
        const int64_t t_tx = esp_timer_get_time(), tx_end = t_tx + (air + 300) * 1000LL;
        while (!ls_lora_send_done() && esp_timer_get_time() < tx_end) vTaskDelay(1);
        if (!ls_lora_send_done()) { printf("  #%u: A's send did not finish\n", k); break; }
        (void)ls_lora_receive();
        const int64_t t_rx = esp_timer_get_time();
        /* B waits up to 5 x airtime x factor, then sends for an airtime */
        const uint32_t out_air = ls_lora_airtime_ms(en ? (int)en : (int)pn + 1);
        const int64_t end = t_rx + (int64_t)(out_air * 4 + 500) * 1000;
        int g = 0;
        float rssi = 0, snr = 0;
        while (esp_timer_get_time() < end) {
            g = ls_lora_poll(got, sizeof got, &rssi, &snr);
            if (g != 0) break;
            vTaskDelay(pdMS_TO_TICKS(5));
        }
        const long ms = (long)((esp_timer_get_time() - t_rx) / 1000);
        printf("  #%-2u %-14s %u hop%s %3u B: ", k, KIND[kind], hops, hops == 1 ? " " : "s", (unsigned)pn);
        if (en) {
            want++;
            if (g <= 0) {
                missed++;
                printf("MISSED (%s)\n", g < 0 ? "CRC or header error" : "nothing heard");
                uint32_t w[R_N];
                if (!rpt_stat(w, false))
                    printf("      B now: state %lu, queued %lu, next due in %.0f ms, IRQ 0x%08lX, heard %lu, sent %lu, header errors %lu\n",
                           (unsigned long)(w[R_STATE] & 0xFF), (unsigned long)((w[R_STATE] >> 8) & 0xFF),
                           (int32_t)w[R_NEXT] / 32.768, (unsigned long)w[R_IRQ], (unsigned long)w[R_RX],
                           (unsigned long)w[R_TXDONE], (unsigned long)w[R_HDR]);
            }
            else if ((size_t)g == en && !memcmp(got, exp, en)) {
                exact++;
                printf("repeated exactly after %ld ms (%u B, path %u, RSSI %.0f SNR %.1f)\n", ms, (unsigned)g, got[1] & 63, rssi, snr);
            } else {
                wrong++;
                size_t d = 0;
                while (d < (size_t)g && d < en && got[d] == exp[d]) d++;
                printf("WRONG repeat: %d B, expected %u, first difference at byte %u\n", g, (unsigned)en, (unsigned)d);
            }
        } else {
            if (g > 0) { extra++; printf("FAIL: B sent %d B, should stay silent\n", g); }
            else { quiet++; printf("silent, as it should be\n"); }
        }
        vTaskDelay(pdMS_TO_TICKS(150));
    }
    if (!rpt_stat(v1, false)) {
        printf("lrb chip rpt test: %u of %u repeats exact, %u wrong, %u missed; %u of %u correctly silent\n", exact, want,
               wrong, missed, quiet, quiet + extra);
        printf("  B's counters for the test: heard %lu, floods %lu, directs %lu, duplicates %lu, not for B %lu, sent %lu,\n"
               "  SPI pad writes failed %lu, CRC errors %lu, header errors %lu, last SNR %.2f dB\n",
               (unsigned long)(v1[R_RX] - v0[R_RX]), (unsigned long)(v1[R_FLOOD] - v0[R_FLOOD]),
               (unsigned long)(v1[R_DIRECT] - v0[R_DIRECT]), (unsigned long)(v1[R_DUP] - v0[R_DUP]),
               (unsigned long)(v1[R_IGN] - v0[R_IGN]), (unsigned long)(v1[R_TXDONE] - v0[R_TXDONE]),
               (unsigned long)(v1[R_SPIFAIL] - v0[R_SPIFAIL]), (unsigned long)(v1[R_CRC] - v0[R_CRC]),
               (unsigned long)(v1[R_HDR] - v0[R_HDR]), (int32_t)v1[R_SNR] / 4.0);
        rc = 0;
    }
out:
    (void)ls_lora_configure(&saved);
    ls_mesh_radio_hold(false);
    if (started) rpt_stop();
    return rc;
}

/* ---- console ---------------------------------------------------------------- */

static void usage(void)
{
    printf("usage: lrb chip rpt start [MHz] [sf N] [bw kHz] [cr 5..8] [pre N] [dbm N] [id HEX8] [hb N]\n"
           "       lrb chip rpt stat | stop\n"
           "       lrb chip rpt test [MHz] [n] [dbm N]   (A sends, B repeats, each repeat checked)\n");
}

int lrb_chip_rpt_command(int argc, char **argv)
{
    if (argc < 4) { usage(); return 1; }
    const char *sub = argv[3];
    uint32_t v[R_N];
    if (!strcmp(sub, "stat")) return rpt_stat(v, true);
    if (!strcmp(sub, "stop")) return rpt_stop();
    /* defaults: this board's mesh channel */
    const ls_lora_cfg_t *mesh = ls_lora_cfg();
    ls_lora_cfg_t def;
    if (!mesh) { ls_lora_cfg_default(&def); mesh = &def; }
    const bool test = !strcmp(sub, "test");
    uint32_t hz = test ? 915000000u : mesh->freq_hz, bw = test ? 62500u : mesh->bw_hz;
    unsigned sf = test ? 7 : mesh->sf, cr = test ? 5 : mesh->cr, pre = test ? 16 : mesh->preamble, hb = 32, n = 10;
    int dbm = test ? -9 : 0;
    uint8_t id[4];
    default_id(id);
    int np = 0;
    for (int i = 4; i < argc; i++) {
        const char *a = argv[i], *b = i + 1 < argc ? argv[i + 1] : NULL;
        if (!strcmp(a, "sf") && b) { sf = (unsigned)atoi(b); i++; }
        else if (!strcmp(a, "bw") && b) { bw = (uint32_t)(atof(b) * 1000 + 0.5); i++; }
        else if (!strcmp(a, "cr") && b) { cr = (unsigned)atoi(b); i++; }
        else if (!strcmp(a, "pre") && b) { pre = (unsigned)atoi(b); i++; }
        else if (!strcmp(a, "dbm") && b) { dbm = atoi(b); i++; }
        else if (!strcmp(a, "hb") && b) { hb = (unsigned)atoi(b); i++; }
        else if (!strcmp(a, "id") && b) {
            const uint32_t x = (uint32_t)strtoul(b, NULL, 16);
            for (int k = 0; k < 4; k++) id[k] = (uint8_t)(x >> (24 - 8 * k));
            i++;
        }
        else if (np == 0) { hz = (uint32_t)(atof(a) * 1e6 + 0.5); np++; }
        else if (np == 1) { n = (unsigned)atoi(a); np++; }
    }
    const int bwc = bw_code(bw);
    if (bwc < 0) { printf("lrb chip rpt: bandwidth 62.5, 125, 250 or 500 kHz\n"); return 1; }
    if (sf < 5 || sf > 12 || cr < 5 || cr > 8 || pre < 6 || pre > 255 || hb < 1 || hb > 255) {
        printf("lrb chip rpt: sf 5..12, cr 5..8, pre 6..255, hb 1..255\n");
        return 1;
    }
    if (dbm < -9 || dbm > 22) { printf("lrb chip rpt: dbm -9..22\n"); return 1; }
    if (!strcmp(sub, "start")) {
        const rpt_cfg_t c = { .hz = hz, .bw_hz = bw, .id = { id[0], id[1], id[2], id[3] }, .sf = (uint8_t)sf,
                              .bwc = (uint8_t)bwc, .cr = (uint8_t)(cr - 4), .pre = (uint8_t)pre, .hb = (uint8_t)hb, .dbm = dbm };
        return rpt_start(&c);
    }
    if (test) {
        if (hz < 902000000u || hz > 928000000u || dbm > 0) { printf("lrb chip rpt test: 902-928 MHz, 0 dBm or less\n"); return 1; }
        if (n < 1) n = 1;
        if (n > 60) n = 60;
        return rpt_test(hz, n, dbm, hb);
    }
    usage();
    return 1;
}
