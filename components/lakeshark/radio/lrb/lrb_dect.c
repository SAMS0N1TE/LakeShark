/* DECT base scanner on radio B (`lrb dect`).

   DECT is GFSK at 1.152 Mbit/s (BT 0.5, about 288 kHz deviation), 10 ms
   frames of 24 slots. Every burst opens with a 32-bit S-field: preamble and
   sync 0xAAAAE98A from a base (RFP), the inverse 0x55551675 from a handset
   (PP). The A-field that follows is 64 bits, sent in clear: an 8-bit header
   (TA tail type, BA B-field type), a 40-bit tail and a 16-bit R-CRC. A base
   sends its RFPI in the tail of Nt bursts, system information in Qt and
   paging in Pt.

   Same raw-stream trick as `lrb bt`: GFSK with sync length 0 and an 8-bit
   preamble detector streams demodulated bits; the S-field is found by
   sliding a 32-bit window (one bit error allowed) and the R-CRC confirms the
   A-field. Handset bursts on a carrier mean a call or registration is live. */
#include "lrb.h"

#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "ls_lora.h"

bool ls_mesh_radio_hold_bg(bool hold);

#define DECT_BPS  1152000u
#define DECT_DEV  288000u
#define DECT_RXBW 8          /* 1538 kHz */
#define DECT_LEN  4000u      /* bytes per raw frame: 27.8 ms */

#define S_RFP 0xAAAAE98Au
#define S_PP  0x55551675u

/* US DECT 6.0: five carriers from 1921.536 MHz; EU: ten down from 1897.344. */
static uint32_t carrier_hz(bool eu, int c)
{
    return eu ? 1897344000u - (uint32_t)c * 1728000u : 1921536000u + (uint32_t)c * 1728000u;
}

static uint16_t rcrc(uint64_t a48)
{
    uint16_t c = 0;
    for (int i = 47; i >= 0; i--) {
        const unsigned fb = ((c >> 15) & 1u) ^ (unsigned)((a48 >> i) & 1u);
        c = (uint16_t)(c << 1);
        if (fb) c ^= 0x0589u;
    }
    return c;
}

typedef struct {
    uint64_t rfpi;           /* 40 bits, 0 until an Nt tail is seen */
    uint8_t carrier;
    unsigned rfp, pp, nt, qt, pt, mt, ct, crc_bad;
    float rssi;
    uint32_t first_s, last_s, pp_last_s;
    uint64_t fpc;            /* Qt type 3 tail: 20-bit FPC, 16-bit HLC */
    uint16_t qtypes;         /* Qt header nibbles seen */
    uint8_t by;              /* 1 radio A, 2 radio B */
} dect_base_t;

#define DECT_MAX 16
static dect_base_t s_b[DECT_MAX];
static int s_nb;
static unsigned s_crc_plain, s_crc_inv, s_sync_rfp, s_sync_pp, s_unnamed, s_unnamed_bad;

/* Bases are keyed by RFPI, which only Nt bursts carry. A burst without an
   identity (Qt, Pt, Mt, a bad CRC) goes to the base that the same radio last
   heard name itself on that carrier: a base sends its Nt, Qt and Pt tails in
   turn on one bearer, so that is nearly always the sender, even with two
   bases on one carrier. Only an Nt burst moves a base to another carrier. */
static int s_last[2][10];   /* [radio][carrier] -> table index + 1 */

static dect_base_t *base_for(int carrier, uint64_t rfpi, int by)
{
    int *last = &s_last[by - 1][carrier];
    if (!rfpi) return *last ? &s_b[*last - 1] : NULL;
    for (int i = 0; i < s_nb; i++)
        if (s_b[i].rfpi == rfpi) { *last = i + 1; s_b[i].carrier = (uint8_t)carrier; return &s_b[i]; }
    if (s_nb >= DECT_MAX) return NULL;
    dect_base_t *b = &s_b[s_nb++];
    memset(b, 0, sizeof(*b));
    b->carrier = (uint8_t)carrier;
    b->rfpi = rfpi;
    b->first_s = UINT32_MAX;
    *last = s_nb;
    return b;
}

typedef struct {
    uint32_t w;              /* last 32 bits, newest in bit 0 */
    uint64_t a;              /* A-field being collected */
    int need;                /* A-field bits still to come, 0 = searching */
    bool pp;
} dect_sr_t;

static SemaphoreHandle_t s_mx;

static void afield_locked(const dect_sr_t *s, int carrier, float rssi, uint32_t now, int by);
static void afield(const dect_sr_t *s, int carrier, float rssi, uint32_t now, int by)
{
    xSemaphoreTake(s_mx, portMAX_DELAY);
    afield_locked(s, carrier, rssi, now, by);
    xSemaphoreGive(s_mx);
}

static void afield_locked(const dect_sr_t *s, int carrier, float rssi, uint32_t now, int by)
{
    const uint64_t a = s->a;
    const uint16_t got = (uint16_t)a, want = rcrc(a >> 16);
    /* R-CRC with its last bit inverted (ETSI EN 300 175-3 6.2.5.2); the plain
       form never matched on air (0 of 905). */
    const bool plain = false, inv = got == (uint16_t)(want ^ 1u);
    (void)want;
    if (plain) s_crc_plain++;
    if (inv) s_crc_inv++;
    const unsigned ta = (unsigned)(a >> 61) & 7u;
    const uint64_t tail = (a >> 16) & 0xFFFFFFFFFFull;
    dect_base_t *b = base_for(carrier, (plain || inv) && !s->pp && ta == 3 ? tail : 0, by);
    if (!b) { if (!plain && !inv) s_unnamed_bad++; else s_unnamed++; return; }
    if (!plain && !inv) { b->crc_bad++; return; }
    b->by |= (uint8_t)by;
    if (b->first_s == UINT32_MAX) b->first_s = now;
    b->last_s = now;
    b->rssi = rssi;
    if (s->pp) { b->pp++; b->pp_last_s = now; return; }
    b->rfp++;
    switch (ta) {
    case 3: b->nt++; break;
    case 4:
        b->qt++;
        b->qtypes |= (uint16_t)(1u << (unsigned)(tail >> 36));
        if ((tail >> 36) == 3) b->fpc = tail;
        break;
    case 7: b->pt++; break;
    case 6: b->mt++; break;
    case 0: case 1: b->ct++; break;
    default: break;
    }
}

static void feed(dect_sr_t *s, const uint8_t *d, size_t n, int carrier, float rssi, uint32_t now)
{
    for (size_t i = 0; i < n; i++) {
        const unsigned byte = d[i];
        for (int k = 7; k >= 0; k--) {          /* first air bit is bit 7 */
            const unsigned bit = (byte >> k) & 1u;
            if (s->need) {
                s->a = (s->a << 1) | bit;
                if (--s->need == 0) afield(s, carrier, rssi, now, 2);
                continue;
            }
            s->w = (s->w << 1) | bit;
            const int er = __builtin_popcount(s->w ^ S_RFP), ep = __builtin_popcount(s->w ^ S_PP);
            if (er <= 1 || ep <= 1) {
                s->pp = ep <= 1;
                if (s->pp) s_sync_pp++; else s_sync_rfp++;
                s->a = 0;
                s->need = 64;
                s->w = 0;
            }
        }
    }
}

static int setup(uint32_t hz)
{
    lr2021_iq_rx rx = lrb_dev()->rx;
    rx.frequency_hz = hz;
    rx.gain_step = 0;
    rx.boost = 7;
    int e = lrb_configure(&rx);
    if (e) return e;
    const lr2021_iq_hal *h = lrb_hal();
    const uint8_t type = 0x02, stby = 1, all[4] = { 0xFF, 0xFF, 0xFF, 0xFF }, cont[3] = { 0xFF, 0xFF, 0xFF };
    const uint8_t mod[9] = { (uint8_t)(DECT_BPS >> 24), (uint8_t)(DECT_BPS >> 16), (uint8_t)(DECT_BPS >> 8), (uint8_t)DECT_BPS, 0,
                             DECT_RXBW, (uint8_t)(DECT_DEV >> 16), (uint8_t)(DECT_DEV >> 8), (uint8_t)DECT_DEV };
    const uint8_t pkt[7] = { 0, 8, 8, 0, (uint8_t)(DECT_LEN >> 8), (uint8_t)DECT_LEN, 0 };
    const uint8_t sync[9] = { 0, 0, 0, 0, 0, 0, 0, 0, 0x80 };   /* sync length 0: raw stream */
    lrb_lock();
    e = lrb_raw_cmd(0x0128, &stby, 1);
    if (!e) e = h->write(h->context, 0x0207, &type, 1);
    if (!e) e = h->write(h->context, 0x0240, mod, 9);
    if (!e) e = h->write(h->context, 0x0241, pkt, 7);
    if (!e) e = h->write(h->context, 0x0244, sync, 9);
    if (!e) e = lrb_raw_cmd(0x0116, all, 4);
    if (!e) e = lrb_raw_cmd(0x011E, NULL, 0);
    if (!e) e = lrb_raw_cmd(0x020C, cont, 3);
    lrb_unlock();
    return e;
}

static int stream(int carrier, unsigned ms, dect_sr_t *sr, unsigned *bytes, float *rssi, int64_t t0)
{
    static uint8_t buf[1024];
    const uint8_t all[4] = { 0xFF, 0xFF, 0xFF, 0xFF }, cont[3] = { 0xFF, 0xFF, 0xFF };
    const int64_t end = esp_timer_get_time() + (int64_t)ms * 1000;
    unsigned spin = 0;
    int err = 0;
    while (!err && esp_timer_get_time() < end) {
        uint8_t lv[2] = { 0 }, rs[2] = { 0 };
        uint32_t q = 0;
        lrb_lock();
        int e = lrb_raw_read(0x011C, lv, 2);
        unsigned level = ((unsigned)lv[0] << 8) | lv[1];
        if (level > 1020) level = 1020;
        if (!e && level) e = lrb_raw_fifo_read(buf, level);
        if (!e && (++spin & 7) == 0 && !lrb_raw_read(0x020B, rs, 2)) {
            const float r = -(float)((((unsigned)rs[0]) << 1) | (rs[1] & 1u)) / 2.0f;
            if (r > *rssi) *rssi = r;     /* peak over the dwell: bursts are 0.4 ms */
        }
        if (!e) e = lrb_raw_irq(&q);
        if (!e && (q & LRB_IRQ_RX_DONE)) {
            e = lrb_raw_cmd(0x0116, all, 4);
            if (!e) e = lrb_raw_cmd(0x020C, cont, 3);
            sr->need = 0;                 /* restart: a burst cannot span it */
        }
        lrb_unlock();
        if (e) { err = e; break; }
        if (level) {
            *bytes += level;
            feed(sr, buf, level, carrier, *rssi, (uint32_t)((esp_timer_get_time() - t0) / 1000000));
        }
        if (level < 256) vTaskDelay(1);
    }
    return err;
}

/* ---- radio A: base search (dual) -------------------------------------------
   A packet FSK session on LakeShark's main LR2021: the part itself matches
   the base sync 0xE98A behind the 0xAAAA preamble and hands over the 8-byte
   A-field, re-arming on its own, so A hops every carrier at 120 ms a step
   (twelve frames, each with at least one beacon from every base on it). */
typedef struct {
    bool eu;
    int ncar;
    volatile bool run;
    volatile int state;      /* 0 starting, 1 running, 2 done, -1 refused */
    const char *why;
    unsigned pkts, steps;
    int64_t t0;
    TaskHandle_t task;
} dect_a_t;
static dect_a_t s_a;

static void a_task(void *arg)
{
    dect_a_t *a = arg;
    bool held = ls_mesh_radio_hold_bg(true);
    const int64_t deadline = esp_timer_get_time() + 1000000;
    while (!held && esp_timer_get_time() < deadline) { vTaskDelay(1); held = ls_mesh_radio_hold_bg(true); }
    esp_err_t e = ESP_FAIL;
    if (!held) a->why = "mesh holds radio A";
    else {
        const ls_fsk_cfg_t cfg = {
            .freq_hz = carrier_hz(a->eu, 0), .bitrate = DECT_BPS, .deviation_hz = DECT_DEV,
            .bandwidth_hz = ls_lora_fsk_bw_snap(DECT_BPS + 2 * DECT_DEV), .sync_word = 0xE98A0000u, .sync_bits = 16,
            .payload_bytes = 8, .preamble_bits = 16, .rssi_at_sync = true,
        };
        e = ls_lora_fsk_begin(&cfg);
        if (e != ESP_OK) a->why = esp_err_to_name(e);
    }
    if (e != ESP_OK) {
        if (held) ls_mesh_radio_hold_bg(false);
        a->state = -1;
        a->task = NULL;
        vTaskDelete(NULL);
        return;
    }
    a->state = 1;
    int c = 0;
    int64_t next = esp_timer_get_time() + 120000;
    while (a->run) {
        uint8_t pkt[8];
        float rssi = NAN;
        const int n = ls_lora_fsk_poll(pkt, sizeof(pkt), &rssi);
        if (n == 8) {
            dect_sr_t sr = { 0 };
            for (int i = 0; i < 8; i++) sr.a = (sr.a << 8) | pkt[i];
            a->pkts++;
            afield(&sr, c, rssi, (uint32_t)((esp_timer_get_time() - a->t0) / 1000000), 1);
            continue;
        }
        if (esp_timer_get_time() >= next) {
            c = (c + 1) % a->ncar;
            if (ls_lora_fsk_retune(carrier_hz(a->eu, c)) != ESP_OK) { a->why = "retune failed"; break; }
            a->steps++;
            next = esp_timer_get_time() + 120000;
        }
        vTaskDelay(1);
    }
    (void)ls_lora_fsk_end();
    ls_mesh_radio_hold_bg(false);
    a->state = 2;
    a->task = NULL;
    vTaskDelete(NULL);
}

/* B parks on the carrier of the base A hears most, to catch handsets. */
static int busiest_carrier(int fallback)
{
    unsigned best = 0;
    int c = fallback;
    xSemaphoreTake(s_mx, portMAX_DELAY);
    for (int i = 0; i < s_nb; i++)
        if (s_b[i].rfp > best) { best = s_b[i].rfp; c = s_b[i].carrier; }
    xSemaphoreGive(s_mx);
    return c;
}

static void print_table(uint32_t now, bool eu)
{
    xSemaphoreTake(s_mx, portMAX_DELAY);
    printf("\n== lrb dect t=%lus  B syncs base %u handset %u  A-fields ok %u  before any Nt %u (+%u bad)  bases %d\n",
           (unsigned long)now, s_sync_rfp, s_sync_pp, s_crc_inv, s_unnamed, s_unnamed_bad, s_nb);
    for (int i = 0; i < s_nb; i++) {
        const dect_base_t *b = &s_b[i];
        if (!b->rfp && !b->pp) continue;
        char id[16];
        snprintf(id, sizeof(id), "%010" PRIX64, b->rfpi);
        printf("  %s RFPI %-11s c%d %.3f MHz  rssi %4.0f  base %u (Nt %u Qt %u Pt %u Mt %u Ct %u)  handset %u%s  bad %u%s\n",
               b->by == 3 ? "AB" : b->by == 1 ? "A " : "B ", id, b->carrier, carrier_hz(eu, b->carrier) / 1e6, (double)b->rssi, b->rfp, b->nt, b->qt, b->pt,
               b->mt, b->ct, b->pp, b->pp && now - b->pp_last_s < 5 ? " CALL" : "", b->crc_bad,
               /* A 16-bit CRC passes about one junk A-field in 65536; radio A's
                  16-bit sync hands over thousands, so one sighting is not a base. */
               b->rfp + b->pp < 2 ? "  (once)" : "");
        if (b->fpc) {
            /* Higher-layer capabilities, bit layout as in the Linux DECT stack:
               0x8000 ADPCM voice, 0x4000 GAP speech, 0x0800 standard
               authentication, 0x0400 standard ciphering, 0x0200 location
               registration, 0x0008 access rights requests (handset pairing open). */
            const unsigned hlc = (unsigned)(b->fpc & 0xFFFFu), fpc = (unsigned)((b->fpc >> 16) & 0xFFFFFu);
            printf("      FPC %05X HLC %04X:%s%s%s%s%s%s  Qt types %04X\n", fpc, hlc,
                   hlc & 0x8000 ? " ADPCM" : "", hlc & 0x4000 ? " GAP" : "", hlc & 0x0800 ? " AUTH" : "",
                   hlc & 0x0400 ? " CIPHER" : " no-cipher", hlc & 0x0200 ? " LOCREG" : "",
                   hlc & 0x0008 ? " PAIRING-OPEN" : "", b->qtypes);
        }
    }
    xSemaphoreGive(s_mx);
    if (s_a.state) printf("  radio A: %s, %u A-fields, %u hops%s%s\n",
                          s_a.state == 1 ? "hopping all carriers" : s_a.state == 2 ? "done" : "refused",
                          s_a.pkts, s_a.steps, s_a.why ? ": " : "", s_a.why ? s_a.why : "");
}

/* lrb dect [secs] [eu] [c N] [dwell S] [dual] */
int lrb_dect_command(int argc, char **argv)
{
    unsigned secs = 60, dwell = 2;
    int only = -1;
    bool eu = false, dual = false;
    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "eu")) eu = true;
        else if (!strcmp(argv[i], "dual")) dual = true;
        else if (!strcmp(argv[i], "c") && i + 1 < argc) only = atoi(argv[++i]);
        else if (!strcmp(argv[i], "dwell") && i + 1 < argc) dwell = (unsigned)atoi(argv[++i]);
        else if (atoi(argv[i]) > 0) secs = (unsigned)atoi(argv[i]);
    }
    const int ncar = eu ? 10 : 5;
    if (!lrb_ready()) { printf("lrb dect: radio B %s\n", lrb_status()); return 1; }
    if (lrb_uat_running()) { printf("lrb dect: radio B is receiving UAT for AIR; leave AIR first\n"); return 1; }
    if (only >= ncar || !dwell) { printf("usage: lrb dect [secs] [eu] [c 0..%d] [dwell S] [dual]\n", ncar - 1); return 1; }
    if (secs > 3600) secs = 3600;
    if (!s_mx) s_mx = xSemaphoreCreateMutex();
    if (!s_mx) return 1;
    if (s_a.task) { printf("lrb dect: radio A still finishing; try again\n"); return 1; }
    s_nb = 0;
    s_crc_plain = s_crc_inv = s_sync_rfp = s_sync_pp = s_unnamed = s_unnamed_bad = 0;
    memset(s_last, 0, sizeof(s_last));
    const lr2021_iq_rx saved = lrb_dev()->rx;
    const int64_t t0 = esp_timer_get_time();
    memset(&s_a, 0, sizeof(s_a));
    if (dual) {
        s_a.eu = eu; s_a.ncar = ncar; s_a.run = true; s_a.t0 = t0;
        if (xTaskCreatePinnedToCore(a_task, "dect_a", 4096, &s_a, 5, &s_a.task, 0) != pdPASS) {
            printf("lrb dect: no memory for the radio A task\n");
            return 1;
        }
        while (!s_a.state) vTaskDelay(pdMS_TO_TICKS(10));
        if (s_a.state < 0) printf("lrb dect: radio A refused (%s); B alone\n", s_a.why ? s_a.why : "?");
        else if (only < 0) vTaskDelay(pdMS_TO_TICKS(1500));   /* one A round before B picks */
    }
    const bool follow = dual && s_a.state == 1 && only < 0;
    if (follow) only = busiest_carrier(0);
    printf("lrb dect: %s DECT, %u s, radio B %s%s\n", eu ? "EU" : "US", secs,
           only >= 0 ? "parked on one carrier" : "cycling carriers",
           s_a.state == 1 ? ", radio A hopping all carriers for bases" : "");
    int64_t next_print = t0 + 10000000;
    int c = only >= 0 ? only : 0, err = 0;
    unsigned bytes = 0;
    while (!err && esp_timer_get_time() - t0 < (int64_t)secs * 1000000) {
        err = setup(carrier_hz(eu, c));
        if (err) { printf("lrb dect: setup at %.3f MHz failed %d\n", carrier_hz(eu, c) / 1e6, err); break; }
        dect_sr_t sr = { 0 };
        float rssi = -160.0f;
        const int64_t left = (int64_t)secs * 1000000 - (esp_timer_get_time() - t0);
        const unsigned slice = dwell * 1000u;
        err = stream(c, (unsigned)(left / 1000 < slice ? left / 1000 : slice), &sr, &bytes, &rssi, t0);
        if (esp_timer_get_time() >= next_print) {
            next_print += 10000000;
            print_table((uint32_t)((esp_timer_get_time() - t0) / 1000000), eu);
            if (follow) {
                const int nc = busiest_carrier(only);
                if (nc != only) { printf("lrb dect: radio B moves to c%d\n", nc); only = nc; }
            }
        }
        if (follow) c = only;
        if (only < 0) c = (c + 1) % ncar;
    }
    (void)lrb_hal()->standby(lrb_hal()->context);
    (void)lrb_configure(&saved);
    if (dual && s_a.state == 1) {
        s_a.run = false;
        for (int i = 0; i < 100 && s_a.task; i++) vTaskDelay(pdMS_TO_TICKS(10));
    }
    const double dt = (esp_timer_get_time() - t0) / 1e6;
    print_table((uint32_t)dt, eu);
    printf("lrb dect: done, %d bases, %.0f kbit/s raw, err %d\n", s_nb, bytes * 8.0 / dt / 1000.0, err);
    return err ? 1 : 0;
}
