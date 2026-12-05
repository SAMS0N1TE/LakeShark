/* LR2021 round-trip time-of-flight ranging (`lrb rng`).

   The LR2021 measures distance in hardware: the initiator sends a LoRa
   ranging request to an address, the responder answers a fixed delay later,
   and the initiator's modem times the round trip to a fraction of a chip.
   LakeShark never used it. With two LR2021s on one board the whole exchange
   runs here: A is the initiator, B the responder, a few cm apart, so the
   mean of many exchanges is this hardware's zero offset (the calibration a
   field measurement subtracts) and the spread is the per-exchange noise.
   `lrb rng resp [secs]` leaves B answering, so another LakeShark with an
   LR2021 can range to this box.

   Commands (LR2021 datasheet RTToF section; formats as in the open lr2021
   Rust driver): packet type 4; SetRangingAddr 0x0278 {addr32, check len};
   SetRangingReqAddr 0x0279 {addr32}; SetRangingTxRxDelay 0x027B {u32};
   SetRangingParams 0x027C {ext<<7 | spy<<6 | symbols}; GetRangingResult
   0x027A {0} -> rng (s24) + rssi; IRQ 28 response done (responder), 30
   exchange valid and 31 timeout (initiator). Distance = rng * 150 /
   (4096 * BW in MHz) metres. While ranging the low 7 bits of the PLL
   fraction (0xF40144) must be zero: the ROM's PRAM patch does it, a bare
   part needs the host to (the Rust driver's patch_ranging_rf).

   Radio A runs inside a LakeShark FSK session (which sets frequency, PA and
   calibration and tells the driver the radio is busy); its packet engine
   is then switched to ranging by raw commands and given back by
   ls_lora_fsk_end. Both radios at -9 dBm, 915 MHz. */
#include "lrb.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "ls_lora.h"
#include "ls_lora_lr20xx.h"

bool ls_mesh_radio_hold_bg(bool hold);

#define R_HZ      915000000u
#define R_ADDR    0x4C53524Eu          /* "LSRN" */
#define R_DBM     (-9)
#define IRQ_RESP_DONE (1u << 28)
#define IRQ_REQ_DIS   (1u << 29)
#define IRQ_EXCH_VLD  (1u << 30)
#define IRQ_RNG_TO    (1u << 31)
#define PLL_FRAC_REG  0xF40144u

static const uint8_t ALL[4] = { 0xFF, 0xFF, 0xFF, 0xFF };

/* Base TX-RX delay, calibrated by the lr2021 Rust driver per BW (rows
   1000, 812, 500, 406, 250, 203, 125 kHz) and SF (columns 5..12). */
static const uint32_t DELAY[7][8] = {
    { 21711, 21729, 21733, 21715, 21669, 21577, 21391, 21016 },
    { 25547, 25596, 25599, 25652, 25683, 25765, 25918, 26283 },
    { 20616, 20607, 20567, 20480, 20307, 19959, 19258, 17860 },
    { 24460, 24548, 24547, 24624, 24936, 25264, 26084, 27689 },
    { 20149, 20141, 20100, 20013, 19837, 19486, 18787, 17386 },
    { 23975, 24087, 24089, 24191, 24356, 24806, 25560, 27153 },
    { 19688, 19649, 19560, 19387, 19043, 18350, 16967, 14191 },
};

static int delay_row(uint32_t bw)
{
    switch (bw) {
    case 1000000: return 0;
    case 500000: return 2;
    case 250000: return 4;
    case 125000: return 6;
    default: return -1;
    }
}

static void be32(uint8_t *p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = (uint8_t)v; }

static int b_put(uint16_t op, const uint8_t *a, size_t n)
{
    const lr2021_iq_hal *h = lrb_hal();
    return h->write(h->context, op, a, n);
}

/* B: ranging responder at R_ADDR, continuous RX. Caller holds lrb_lock. */
static int b_responder(uint8_t sf, uint8_t bw_code, uint32_t delay, uint8_t syms)
{
    const uint8_t type = 4, mod[2] = { (uint8_t)((sf << 4) | bw_code), 0x10 };
    const lr20xx_pa_lf_t pa = lr20xx_pa_lf_for_dbm(R_DBM);
    const uint8_t sel = 0, pacfg[3] = { 0x00, (uint8_t)((pa.duty << 4) | pa.slices), 0x10 };
    const uint8_t txp[2] = { (uint8_t)pa.power, LR20XX_TX_RAMP_48US };
    uint8_t addr[5], dly[4], mask[11] = { PLL_FRAC_REG >> 16, PLL_FRAC_REG >> 8, (uint8_t)PLL_FRAC_REG,
                                          0, 0, 0, 0x7F, 0, 0, 0, 0 };
    be32(addr, R_ADDR); addr[4] = 4;
    be32(dly, delay);
    const uint8_t prm = syms;                    /* ext << 7 | symbols */
    static const uint8_t XFIX[11] = { 0xF3, 0x0B, 0x50, 0x07, 0, 0, 0, 0, 0, 0, 0 };
    static const uint8_t CONT[3] = { 0xFF, 0xFF, 0xFF };
    int e = lrb_hal()->standby(lrb_hal()->context);
    if (!e) e = b_put(0x0207, &type, 1);
    if (!e) e = b_put(0x0220, mod, 2);
    static const uint8_t PKT[4] = { 0, 12, 0, 0x02 };     /* preamble 12, explicit header, CRC on, IQ standard */
    if (!e) e = b_put(0x0221, PKT, 4);
    if (!e) e = b_put(0x020F, &sel, 1);
    if (!e) e = b_put(0x0202, pacfg, 3);
    if (!e) e = b_put(0x0203, txp, 2);
    if (!e) e = b_put(0x0278, addr, 5);
    if (!e) e = b_put(0x027B, dly, 4);
    if (!e) e = b_put(0x027C, &prm, 1);
    if (!e && (prm & 0x80)) e = b_put(0x0105, XFIX, 11);   /* 0xF30B50[26:24] = 0 */
    if (!e) e = b_put(0x0105, mask, 11);
    if (!e) e = b_put(0x0116, ALL, 4);
    if (!e) e = lrb_raw_cmd(0x020C, CONT, 3);
    return e;
}

/* A: initiator towards R_ADDR, inside an FSK session. */
static esp_err_t a_initiator(uint8_t sf, uint8_t bw_code, uint32_t delay, uint8_t syms)
{
    const uint8_t type = 4;
    uint8_t addr[4], dly[4];
    be32(addr, R_ADDR);
    be32(dly, delay);
    const uint8_t prm = syms;                    /* ext << 7 | symbols */
    esp_err_t e = lr20xx_set_standby(true);
    if (e == ESP_OK) e = lr20xx_write(0x0207, &type, 1);
    if (e == ESP_OK) e = lr20xx_lora_set_modulation(sf, bw_code, 1, false);
    if (e == ESP_OK) e = lr20xx_lora_set_packet(12, 0, false, true, false);
    if (e == ESP_OK) e = lr20xx_write(0x0279, addr, 4);
    if (e == ESP_OK) e = lr20xx_write(0x027B, dly, 4);
    if (e == ESP_OK) e = lr20xx_write(0x027C, &prm, 1);
    /* Extended mode: the Rust driver clears 0xF30B50[26:24] ("fix a bad
       default"), the field the ROM patch handles as a stuck second request. */
    if (e == ESP_OK && (prm & 0x80)) e = lr20xx_write_reg_mask32(0xF30B50u, 0x07000000u, 0);
    if (e == ESP_OK) e = lr20xx_write_reg_mask32(PLL_FRAC_REG, 0x7F, 0);
    return e;
}

typedef struct { float m; float rssi; float dop; } rng_hit_t;
static rng_hit_t s_hits[400];

static int cmp_f(const void *a, const void *b)
{
    const float x = ((const rng_hit_t *)a)->m, y = ((const rng_hit_t *)b)->m;
    return x < y ? -1 : x > y;
}

static int responder_only(unsigned secs, uint8_t sf, uint8_t bw_code, uint32_t delay, uint8_t syms)
{
    const lr2021_iq_rx saved = lrb_dev()->rx;
    lr2021_iq_rx rx = saved;
    rx.frequency_hz = R_HZ;
    rx.gain_step = 0;
    if (lrb_configure(&rx)) { printf("lrb rng: B configure failed\n"); return 1; }
    lrb_lock();
    int e = b_responder(sf, bw_code, delay, syms);
    lrb_unlock();
    if (e) { printf("lrb rng: B responder setup %d\n", e); (void)lrb_configure(&saved); return 1; }
    printf("lrb rng: B answers ranging requests to %08lX at 915.000 MHz for %u s\n", (unsigned long)R_ADDR, secs);
    unsigned answered = 0, discarded = 0;
    const int64_t end = esp_timer_get_time() + (int64_t)secs * 1000000;
    while (esp_timer_get_time() < end) {
        uint32_t q = 0;
        lrb_lock();
        e = lrb_raw_irq(&q);
        if (!e && (q & (IRQ_RESP_DONE | IRQ_REQ_DIS))) e = lrb_raw_cmd(0x0116, ALL, 4);
        lrb_unlock();
        if (e) break;
        if (q & IRQ_RESP_DONE) answered++;
        if (q & IRQ_REQ_DIS) discarded++;
        vTaskDelay(pdMS_TO_TICKS(2));
    }
    lrb_lock();
    (void)lrb_hal()->standby(lrb_hal()->context);
    lrb_unlock();
    (void)lrb_configure(&saved);
    printf("lrb rng: B answered %u requests, discarded %u for another address\n", answered, discarded);
    return e ? 1 : 0;
}

/* lrb rng [count] [sf N] [bw 125|250|500|1000] [sym N] [resp secs] [z metres] */
int lrb_rng_command(int argc, char **argv)
{
    if (!lrb_ready()) { printf("lrb rng: radio B %s\n", lrb_status()); return 1; }
    if (lrb_uat_running()) { printf("lrb rng: radio B is receiving UAT for AIR; leave AIR first\n"); return 1; }
    unsigned count = 50, resp_secs = 0;
    uint8_t sf = 9, syms = 12;
    bool ext = false;
    uint32_t bw = 250000;
    float zero = 0;
    for (int i = 2; i < argc; i++) {
        const bool more = i + 1 < argc;
        if (!strcmp(argv[i], "sf") && more) sf = (uint8_t)atoi(argv[++i]);
        else if (!strcmp(argv[i], "bw") && more) bw = (uint32_t)atoi(argv[++i]) * 1000u;
        else if (!strcmp(argv[i], "sym") && more) syms = (uint8_t)atoi(argv[++i]);
        else if (!strcmp(argv[i], "ext")) ext = true;
        else if (!strcmp(argv[i], "resp") && more) resp_secs = (unsigned)atoi(argv[++i]);
        else if (!strcmp(argv[i], "z") && more) zero = strtof(argv[++i], NULL);
        else count = (unsigned)atoi(argv[i]);
    }
    const int row = delay_row(bw);
    if (sf < 5 || sf > 12 || row < 0 || syms < 1 || syms > 63 || count < 1 || count > 400) {
        printf("lrb rng: sf 5..12, bw 125|250|500|1000, sym 1..63, count 1..400\n");
        return 1;
    }
    const lr20xx_lora_bw_t b = lr20xx_lora_bw_nearest(bw);
    const uint32_t delay = DELAY[row][sf - 5];
    const uint8_t prm = (uint8_t)((ext ? 0x80 : 0) | (syms & 0x3F));
    if (resp_secs) return responder_only(resp_secs, sf, b.code, delay, prm);

    const double m_per = 150.0 / (4096.0 * (bw / 1e6));
    printf("lrb rng: A ranges B %u times%s, SF%u BW%lu, %u symbols, 915.000 MHz %d dBm, delay %lu (%.3f m a count)\n",
           count, ext ? " (extended)" : "", sf, (unsigned long)(bw / 1000), syms, R_DBM, (unsigned long)delay, m_per);

    const lr2021_iq_rx saved = lrb_dev()->rx;
    lr2021_iq_rx rx = saved;
    rx.frequency_hz = R_HZ;
    rx.gain_step = 0;
    if (lrb_configure(&rx)) { printf("lrb rng: B configure failed\n"); return 1; }
    lrb_lock();
    int be = b_responder(sf, b.code, delay, prm);
    lrb_unlock();
    if (be) { printf("lrb rng: B responder setup %d\n", be); (void)lrb_configure(&saved); return 1; }

    bool held = ls_mesh_radio_hold_bg(true);
    for (int i = 0; i < 100 && !held; i++) { vTaskDelay(pdMS_TO_TICKS(10)); held = ls_mesh_radio_hold_bg(true); }
    if (!held) { ls_mesh_radio_hold_bg(false); printf("lrb rng: mesh holds radio A\n"); (void)lrb_configure(&saved); return 1; }
    const ls_fsk_cfg_t cfg = { .freq_hz = R_HZ, .bitrate = 50000, .deviation_hz = 25000, .bandwidth_hz = 117300,
                               .sync_word = 0x2DD4, .sync_bits = 16, .payload_bytes = 16, .preamble_bits = 32,
                               .power_dbm = R_DBM };
    esp_err_t e = ls_lora_fsk_begin(&cfg);
    if (e == ESP_OK) e = a_initiator(sf, b.code, delay, prm);
    if (e != ESP_OK) printf("lrb rng: A initiator setup %s\n", esp_err_to_name(e));

    unsigned ok = 0, timeouts = 0, lost = 0, n_resp = 0;
    uint32_t b_irq_or = 0;
    int64_t t_sum = 0;
    for (unsigned n = 0; e == ESP_OK && n < count; n++) {
        (void)lr20xx_clear_irq(0xFFFFFFFFu);
        const int64_t t0 = esp_timer_get_time();
        e = lr20xx_set_tx();
        if (e != ESP_OK) { printf("lrb rng: SetTx %s\n", esp_err_to_name(e)); break; }
        uint32_t irq = 0;
        while (esp_timer_get_time() - t0 < 1000000) {
            lr20xx_status_t st;
            if (lr20xx_get_status(&st) == ESP_OK && (st.irq & (IRQ_EXCH_VLD | IRQ_RNG_TO))) { irq = st.irq; break; }
            vTaskDelay(1);
        }
        t_sum += esp_timer_get_time() - t0;
        if (irq & IRQ_EXCH_VLD) {
            const uint8_t kind = ext ? 1 : 0;
            uint8_t r[8] = { 0 };
            if (lr20xx_read(0x027A, &kind, 1, r, ext ? 8 : 4) == ESP_OK) {
                int32_t raw = (int32_t)(((uint32_t)r[0] << 16) | ((uint32_t)r[1] << 8) | r[2]);
                if (raw & 0x800000) raw -= 0x1000000;
                int32_t raw2 = (int32_t)(((uint32_t)r[4] << 16) | ((uint32_t)r[5] << 8) | r[6]);
                if (raw2 & 0x800000) raw2 -= 0x1000000;
                /* Extended: the second exchange runs the other way; the mean
                   cancels Doppler and the difference measures it. */
                s_hits[ok].m = (float)((ext ? (raw + raw2) / 2.0 : raw) * m_per) - zero;
                s_hits[ok].dop = ext ? (float)((raw2 - raw) * m_per) : 0.0f;
                s_hits[ok].rssi = -(float)r[3] / 2.0f;
                ok++;
            }
        } else if (irq & IRQ_RNG_TO) timeouts++;
        else lost++;
        /* B's side: count its answers and keep it listening. */
        uint32_t q = 0;
        lrb_lock();
        if (!lrb_raw_irq(&q) && q) (void)lrb_raw_cmd(0x0116, ALL, 4);
        lrb_unlock();
        if (q & IRQ_RESP_DONE) n_resp++;
        b_irq_or |= q;
        vTaskDelay(pdMS_TO_TICKS(5));
    }
    {
        uint8_t as[10] = { 0 }, bs[10] = { 0 };
        (void)lr20xx_read(0x027D, NULL, 0, as, 10);
        lrb_lock();
        (void)lrb_raw_read(0x027D, bs, 10);
        lrb_unlock();
        printf("lrb rng: stats exch/req/resp/timeout/discard  A %u/%u/%u/%u/%u  B %u/%u/%u/%u/%u; B irq seen %08lX\n",
               as[0] << 8 | as[1], as[2] << 8 | as[3], as[4] << 8 | as[5], as[6] << 8 | as[7], as[8] << 8 | as[9],
               bs[0] << 8 | bs[1], bs[2] << 8 | bs[3], bs[4] << 8 | bs[5], bs[6] << 8 | bs[7], bs[8] << 8 | bs[9],
               (unsigned long)b_irq_or);
    }    (void)lr20xx_set_standby(true);
    (void)ls_lora_fsk_end();
    ls_mesh_radio_hold_bg(false);
    lrb_lock();
    (void)lrb_hal()->standby(lrb_hal()->context);
    lrb_unlock();
    (void)lrb_configure(&saved);

    printf("lrb rng: %u valid, %u timeouts, %u no answer; B answered %u; %.1f ms an exchange\n",
           ok, timeouts, lost, n_resp, count ? t_sum / 1000.0 / count : 0.0);
    if (!ok) return 1;
    /* Robust numbers: a rare exchange reads kilometres off (seen at SF9
       BW250), so the spread is the interquartile range scaled to a sigma
       and anything over 10 sigma from the median is counted, not averaged. */
    qsort(s_hits, ok, sizeof(s_hits[0]), cmp_f);
    const float med = s_hits[ok / 2].m;
    const float sig = (s_hits[(ok * 3) / 4].m - s_hits[ok / 4].m) / 1.349f;
    unsigned out = 0, kept = 0;
    double sum = 0, dop = 0;
    for (unsigned i = 0; i < ok; i++) {
        if (fabsf(s_hits[i].m - med) > 10.0f * (sig > 0.05f ? sig : 0.05f)) { out++; continue; }
        sum += s_hits[i].m;
        dop += s_hits[i].dop;
        kept++;
    }
    if (ext && kept) printf("lrb rng: extended: second-minus-first exchange %.2f m on average (Doppler and asymmetry)\n", dop / kept);
    printf("lrb rng: distance median %.2f m, mean of the rest %.2f m, sigma (IQR) %.2f m, %u outliers, range %.2f..%.2f\n",
           med, kept ? sum / kept : 0.0, sig, out, s_hits[0].m, s_hits[ok - 1].m);
    printf("lrb rng: (A and B are a few cm apart: the median is this box's zero offset; pass z %.2f to subtract it)\n",
           med + zero);    return 0;
}
