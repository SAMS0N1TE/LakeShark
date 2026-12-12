/* Programs on radio B's own CPU (`lrb chip`).

   The LR2021 has a 32 MHz ARCv2 core whose 4 KB Patch RAM runs code (Alex
   Beal, lr2021-re, MIT). Radio A already runs his FFT, channel scanner and
   down-converter there. This puts his APRS receiver, demod.bin, on radio B:
   B then decodes 1200 baud AFSK by itself. Raw I/Q (250 kS/s, the LoRa
   62.5 kHz setting) goes into B's RX FIFO, which sits in chip RAM as two
   480-byte buffers; the FIFO's own "full" flag interrupts the chip's CPU,
   which switches buffers and demodulates the full one (FM discriminator,
   1200/2200 Hz correlators, bit clock, HDLC, CRC). Good frames wait in Patch
   RAM. Nothing streams over SPI: the host asks for frames a few times a
   second, so B keeps an APRS channel while A and the P4 do anything else.

   Frames go to LakeShark's APRS store (the APRS app's station list and map)
   and are printed as TNC2 text.

     lrb chip aprs listen [MHz] [secs]       print and store what B decodes
                                             (default: the APRS app's channel)
     lrb chip aprs start [MHz] / stop / stat the same in the background
     lrb chip aprs test [MHz] [n] [dbm N] [pre F] [dev Hz] [off Hz] [emph]
                                             A sends n packets as an I/Q burst
                                             (FM AFSK), B's CPU decodes them

   Radio B is held for as long as its CPU receives; `stop` (or the end of
   `listen`) resets it, which clears Patch RAM, and gives it back to its
   receive setup. */
#include "lrb.h"

#include <ctype.h>
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "driver/uart.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "ls_lora_lr20xx.h"
#include "lr2021_demod_image.h"
#include "../../apps/fm/aprs.h"
#include "../../apps/fm/aprs_store.h"

bool ls_mesh_radio_hold(bool hold);
size_t lrb_aprs_ui(uint8_t *f, const char *src, const char *path, const char *info);
size_t lrb_aprs_tnc2(char *out, size_t cap, const uint8_t *f, size_t n);
int16_t *lrb_aprs_audio(const uint8_t *frame, size_t len, unsigned pre, bool flat, size_t *n);

#define PRAM_HOST   0x801000u     /* write window */
#define PRAM_CPU    0x101000u     /* where it runs and reads back (never read the window after ActivatePram) */
#define OUT_ADDR    0x101A00u     /* {u16 length LE, AX.25 without FCS} ... */
#define OUT_MAX     512u
#define BUF_A       0x807800u     /* the two FIFO buffers, in free chip RAM */
#define T_BYTES     480u          /* bytes a buffer: 240 pairs, 0.96 ms */
#define OP_READ_REG 0x0106u
#define TX_RATE     25000u        /* A's test burst, one pair per audio sample */
static float s_dev = 3000.0f;   /* test: peak deviation of the AFSK */
static int s_off;              /* test: A this many Hz off B */
static bool s_emph;            /* test: pre-emphasized tones, as a radio's microphone path sends them */
#define TX_DEV      s_dev
#define TX_R        50.0f

typedef struct {
    uint32_t bufs, max_bytes, vbase, isr_max, overruns, samples, flags, frames, bad_fcs, lost, out_len;
} dem_stat_t;

static uint32_t le32(const uint8_t *b) { return b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24; }

static bool key_pressed(void)
{
    uint8_t b;
    return uart_read_bytes((uart_port_t)CONFIG_ESP_CONSOLE_UART_NUM, &b, 1, 0) > 0;
}

/* ReadRegMem32 as a raw frame (B is in RX with an IRQ pending, which the
   checked HAL refuses): up to 16 words, bytes in memory order. */
static int mem_read(uint32_t addr, uint8_t *out, unsigned words)
{
    const uint8_t a[4] = { (uint8_t)(addr >> 16), (uint8_t)(addr >> 8), (uint8_t)addr, (uint8_t)words };
    uint8_t r[64];
    if (!words || words > 16) return -1;
    const int e = lrb_raw_read_args(OP_READ_REG, a, 4, r, 4 * words, NULL);
    if (e) return e;
    for (unsigned i = 0; i < words; i++)
        for (unsigned b = 0; b < 4; b++) out[4 * i + b] = r[4 * i + 3 - b];   /* words come big-endian */
    return 0;
}

/* Standby, the words into Patch RAM, ActivatePram, the image read back where
   it runs, and its hello. */
static int chip_load(const uint32_t *w, unsigned n, const uint8_t *hello, size_t hn, const char *magic)
{
    const lr2021_iq_hal *h = lrb_hal();
    void *c = h->context;
    const lr2021_iq_profile *p = &lrb_dev()->profile;
    if (p->fw_major != 1 || p->fw_minor != 24) {
        printf("lrb chip: radio B runs ROM %u.%u; the programs are built for 1.24\n", p->fw_major, p->fw_minor);
        return -60;
    }
    int e = h->standby(c);
    for (unsigned i = 0; !e && i < n; i++) e = h->write32(c, PRAM_HOST + 4u * i, w[i]);
    const uint8_t act = 0;
    if (!e) e = h->write(c, 0x012D, &act, 1);
    for (unsigned i = 0; !e && i < n; i++) {
        uint32_t v = 0;
        e = h->read32(c, PRAM_CPU + 4u * i, &v);
        if (!e && v != w[i]) {
            printf("lrb chip: word %u reads back 0x%08lX, not 0x%08lX\n", i, (unsigned long)v, (unsigned long)w[i]);
            e = -61;
        }
    }
    char r[4] = { 0 };
    if (!e) e = lrb_raw_read_args(0x012D, hello, hn, (uint8_t *)r, 4, NULL);
    if (!e && memcmp(r, magic, 4)) { printf("lrb chip: hello answered %.4s, not %s\n", r, magic); e = -62; }
    return e;
}

/* demod.bin entry 6: op 1 start (+ T, flags), 0 stop, 2 status, 3 drop n output bytes. */
static int dem_call(uint8_t op, const uint8_t *extra, size_t en, dem_stat_t *s)
{
    uint8_t a[8] = { 6, op }, r[44];
    if (en > 6) return -1;
    if (en) memcpy(a + 2, extra, en);
    const int e = lrb_raw_read_args(0x012D, a, 2 + en, r, sizeof r, NULL);
    if (!e && s) {
        uint32_t *v = (uint32_t *)s;
        for (unsigned i = 0; i < 11; i++) v[i] = le32(r + 4 * i);
    }
    return e;
}

/* ---- a receive session ---------------------------------------------------- */

typedef struct {
    uint32_t hz;
    lr2021_iq_rx saved;
    aprs_ctx_t *aprs;
    unsigned frames, stored;
    dem_stat_t st;
    uint8_t last[OUT_MAX];          /* the newest frame, without FCS */
    size_t last_n;
    bool print, store;
    uint32_t bh[128];               /* `both`: a hash of each frame B decoded */
    unsigned nbh;
} sess_t;

static uint32_t fnv(const uint8_t *p, size_t n)
{
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 16777619u;
    return h;
}

static void store_packet(const aprs_packet_t *p, void *user)
{
    sess_t *s = user;
    if (!s->store) return;              /* the bench test's own packets stay out of the station list */
    aprs_store_receive(p, &s->hz);
    s->stored++;
}

/* B tuned (LoRa 62.5 kHz: raw source 0 at 250 kS/s), the program loaded and
   running in the background. Takes the lrb lock and keeps it. */
static int sess_open(sess_t *s, uint32_t hz)
{
    bool lrb_chip_rpt_running(void);
    if (lrb_chip_rpt_running()) { printf("lrb chip: the repeater has radio B (lrb chip rpt stop)\n"); return -63; }
    memset(s, 0, sizeof(*s));
    s->hz = hz;
    s->saved = lrb_dev()->rx;
    lr2021_iq_rx rx = s->saved;
    rx.frequency_hz = hz;
    rx.bandwidth_hz = 62500;
    rx.route = LR2021_IQ_ROUTE_RAW0B;
    rx.path = LR2021_IQ_PATH_AUTO;
    rx.gain_step = 0;                       /* the chip's AGC */
    int e = lrb_configure(&rx);
    if (e) { printf("lrb chip: B setup at %.4f MHz failed (%d)\n", hz / 1e6, e); return e; }
    lrb_lock();
    const lr2021_iq_hal *h = lrb_hal();
    void *c = h->context;
    const int64_t t0 = esp_timer_get_time();
    static const uint8_t hello = 2;
    e = chip_load(lr2021_demod_image, LR2021_DEMOD_WORDS, &hello, 1, "DEM1");
    const int64_t t_load = esp_timer_get_time() - t0;
    const uint8_t type = 0x0B, route[11] = { 0xFF, 0, 0, 0, 0, 0x08, 0, 0, 0, 0, 1 };
    const uint8_t clr[2] = { 0x3F, 0x3F }, rx_on[3] = { 0xFF, 0xFF, 0xFF };
    const uint8_t go[3] = { (uint8_t)(T_BYTES >> 8), (uint8_t)T_BYTES, 0 };
    if (!e) e = h->standby(c);
    if (!e) e = h->write(c, 0x0207, &type, 1);              /* raw */
    if (!e) e = h->write(c, 0x0290, route, sizeof route);   /* source 0, FIFO on */
    if (!e) e = h->write32(c, 0xF30028, BUF_A - 0x800000u); /* FIFO base in free RAM */
    if (!e) e = h->write32(c, 0xF30030, T_BYTES);
    if (!e) e = h->write(c, 0x0114, clr, 2);
    if (!e) e = lrb_raw_cmd(0x020C, rx_on, 3);              /* RX, no timeout */
    if (!e) e = lrb_raw_cmd(0x011E, NULL, 0);
    if (!e) e = lrb_raw_cmd(0x0114, clr, 2);
    uint32_t irq;
    if (!e) e = lrb_raw_irq(&irq);
    if (!e) e = dem_call(1, go, 3, &s->st);
    if (e) {
        printf("lrb chip: start failed (%d)\n", e);
        (void)h->standby(c);
        (void)h->reset(c);
        lrb_unlock();
        (void)lrb_configure(&s->saved);
        return e;
    }
    s->aprs = aprs_create(store_packet, s);
    printf("lrb chip: radio B's CPU receives APRS at %.4f MHz (program %u bytes loaded and checked in %lld ms, "
           "vector base 0x%06lX)\n", hz / 1e6, (unsigned)(LR2021_DEMOD_WORDS * 4), (long long)(t_load / 1000),
           (unsigned long)s->st.vbase);
    return 0;
}

/* Status, then any frames: print, store, drop them from the chip's buffer. */
static int sess_poll(sess_t *s)
{
    int e = dem_call(2, NULL, 0, &s->st);
    if (e || !s->st.out_len) return e;
    static uint8_t out[OUT_MAX + 64];
    uint32_t len = s->st.out_len > OUT_MAX ? OUT_MAX : s->st.out_len;
    for (uint32_t o = 0; !e && o < len; o += 64) {
        const uint32_t w = (len - o + 3) / 4;
        e = mem_read(OUT_ADDR + o, out + o, w > 16 ? 16 : w);
    }
    if (e) return e;
    uint32_t o = 0;
    while (o + 2 <= len) {
        const uint32_t n = out[o] | (uint32_t)out[o + 1] << 8;
        if (o + 2 + n > len) break;
        const uint8_t *f = out + o + 2;
        static uint8_t fr[OUT_MAX + 2];
        if (n + 2 <= sizeof fr) {
            memcpy(fr, f, n);
            const uint16_t fcs = aprs_crc(fr, n) ^ 0xFFFFu;
            fr[n] = (uint8_t)fcs; fr[n + 1] = (uint8_t)(fcs >> 8);
            char t[360];
            const size_t tl = lrb_aprs_tnc2(t, sizeof t, fr, n + 2);
            const bool parsed = aprs_frame(s->aprs, fr, n + 2);
            if (s->print)
                printf("  B chip %.1f s: %s%s\n", s->st.samples / 31250.0, tl ? t : "(not a UI frame)",
                       parsed ? "" : "  [not an APRS packet]");
            memcpy(s->last, f, n);
            s->last_n = n;
            if (s->nbh < 128) s->bh[s->nbh++] = fnv(f, n);
        }
        s->frames++;
        o += 2 + n;
    }
    const uint8_t drop[2] = { (uint8_t)(o >> 8), (uint8_t)o };
    return dem_call(3, drop, 2, NULL);
}

static void sess_stats(const sess_t *s, const char *who)
{
    printf("%s: %lu buffers (%.1f s of air) demodulated on B's CPU, FIFO overruns %lu, handler up to %.2f ms of 0.96, "
           "HDLC flags %lu, frames %lu (bad FCS %lu, not stored %lu); host read %u frames, %u into the APRS store\n",
           who, (unsigned long)s->st.bufs, s->st.samples / 31250.0, (unsigned long)s->st.overruns,
           s->st.isr_max / 500.0, (unsigned long)s->st.flags, (unsigned long)s->st.frames,
           (unsigned long)s->st.bad_fcs, (unsigned long)s->st.lost, s->frames, s->stored);
}

static void sess_close(sess_t *s)
{
    const lr2021_iq_hal *h = lrb_hal();
    (void)dem_call(0, NULL, 0, &s->st);     /* the ROM's vector table back */
    (void)h->standby(h->context);
    (void)h->reset(h->context);             /* clears Patch RAM */
    lrb_unlock();
    (void)lrb_configure(&s->saved);
    if (s->aprs) aprs_destroy(s->aprs);
    s->aprs = NULL;
}

/* ---- background ----------------------------------------------------------- */

static sess_t *s_bg;
static TaskHandle_t s_bg_task;
static atomic_bool s_bg_quit, s_bg_done;

static void chip_bg_task(void *arg)
{
    sess_t *s = arg;
    unsigned errs = 0;
    while (!atomic_load(&s_bg_quit)) {
        if (sess_poll(s)) { if (++errs == 5) { printf("lrb chip aprs: B stopped answering\n"); break; } }
        else errs = 0;
        vTaskDelay(pdMS_TO_TICKS(250));
    }
    atomic_store(&s_bg_done, true);
    vTaskDelete(NULL);
}

static int bg_stop(void)
{
    if (!s_bg) { printf("lrb chip aprs: not running\n"); return 1; }
    atomic_store(&s_bg_quit, true);
    while (!atomic_load(&s_bg_done)) vTaskDelay(pdMS_TO_TICKS(20));
    (void)dem_call(2, NULL, 0, &s_bg->st);
    sess_stats(s_bg, "lrb chip aprs stop");
    sess_close(s_bg);
    heap_caps_free(s_bg);
    s_bg = NULL;
    s_bg_task = NULL;
    return 0;
}

static int bg_start(uint32_t hz)
{
    if (s_bg) { printf("lrb chip aprs: already running at %.4f MHz\n", s_bg->hz / 1e6); return 1; }
    sess_t *s = heap_caps_calloc(1, sizeof(*s), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s) return 1;
    if (sess_open(s, hz)) { heap_caps_free(s); return 1; }
    s->print = s->store = true;
    atomic_store(&s_bg_quit, false);
    atomic_store(&s_bg_done, false);
    s_bg = s;
    if (xTaskCreatePinnedToCore(chip_bg_task, "lrbchip", 4096, s, 4, &s_bg_task, 1) != pdPASS) {
        atomic_store(&s_bg_done, true);
        return bg_stop();
    }
    printf("lrb chip aprs: running in the background; `lrb chip aprs stop` gives radio B back\n");
    return 0;
}

/* ---- commands --------------------------------------------------------------- */

static int cmd_listen(uint32_t hz, unsigned secs)
{
    if (s_bg) { printf("lrb chip aprs: the background receiver has radio B (stop it first)\n"); return 1; }
    sess_t *s = heap_caps_calloc(1, sizeof(*s), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s) return 1;
    if (sess_open(s, hz)) { heap_caps_free(s); return 1; }
    s->print = s->store = true;
    printf("lrb chip aprs listen: %u s (any key ends)\n", secs);
    const int64_t t0 = esp_timer_get_time();
    int64_t next = t0 + 10000000;
    while (esp_timer_get_time() - t0 < (int64_t)secs * 1000000) {
        if (sess_poll(s)) { printf("lrb chip aprs: B poll failed\n"); break; }
        if (esp_timer_get_time() >= next) {
            next += 10000000;
            printf("  %.0f s: %lu flags, %lu frames, %lu overruns\n", (esp_timer_get_time() - t0) / 1e6,
                   (unsigned long)s->st.flags, (unsigned long)s->st.frames, (unsigned long)s->st.overruns);
        }
        vTaskDelay(pdMS_TO_TICKS(250));
        if (key_pressed()) break;
    }
    sess_stats(s, "lrb chip aprs listen");
    sess_close(s);
    heap_caps_free(s);
    return 0;
}

/* Both radios on one channel: B's CPU decodes (demod.bin, flat tones, one
   phase), A's capture feeds LakeShark's own decoder on the P4 (de-emphasis,
   several phase lanes). Each frame is printed once with who heard it. */
bool lrb_aprs_a_start(uint32_t hz, void (*hook)(const uint8_t *, size_t, void *), void *user);
void lrb_aprs_a_stop(unsigned *blocks, unsigned *resets);

typedef struct { uint8_t f[8][340]; size_t n[8]; atomic_uint wr, rd, lost; } abox_t;

static void a_hook(const uint8_t *f, size_t n, void *user)
{
    abox_t *m = user;
    if (n > sizeof m->f[0]) return;
    const unsigned w = atomic_load(&m->wr);
    if (w - atomic_load(&m->rd) >= 8) { atomic_fetch_add(&m->lost, 1); return; }
    memcpy(m->f[w % 8], f, n);
    m->n[w % 8] = n;
    atomic_store(&m->wr, w + 1);
}

static int cmd_both(uint32_t hz, unsigned secs)
{
    if (s_bg) { printf("lrb chip aprs: the background receiver has radio B (stop it first)\n"); return 1; }
    sess_t *s = heap_caps_calloc(1, sizeof(*s), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    abox_t *m = heap_caps_calloc(1, sizeof(*m), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    static uint32_t ah[128];
    unsigned nah = 0;
    int rc = 1;
    if (!s || !m) goto done;
    if (sess_open(s, hz)) goto done;
    s->print = s->store = true;
    if (!lrb_aprs_a_start(hz, a_hook, m)) { printf("lrb chip aprs both: radio A's receiver did not start\n"); sess_close(s); goto done; }
    printf("lrb chip aprs both: B's CPU and A + the P4 on %.4f MHz, %u s (any key ends)\n", hz / 1e6, secs);
    const int64_t t0 = esp_timer_get_time();
    int64_t next = t0 + 30000000;
    while (esp_timer_get_time() - t0 < (int64_t)secs * 1000000) {
        if (sess_poll(s)) { printf("lrb chip aprs: B poll failed\n"); break; }
        while (atomic_load(&m->rd) != atomic_load(&m->wr)) {
            const unsigned r = atomic_load(&m->rd);
            const uint8_t *f = m->f[r % 8];
            const size_t n = m->n[r % 8];
            char t[360];
            const size_t tl = lrb_aprs_tnc2(t, sizeof t, f, n);
            printf("  A host %.1f s: %s\n", (esp_timer_get_time() - t0) / 1e6, tl ? t : "(not a UI frame)");
            if (nah < 128 && n > 2) ah[nah++] = fnv(f, n - 2);
            atomic_store(&m->rd, r + 1);
        }
        if (esp_timer_get_time() >= next) {
            next += 30000000;
            printf("  %.0f s: A %u frames, B %u frames (B flags %lu, bad FCS %lu, overruns %lu)\n",
                   (esp_timer_get_time() - t0) / 1e6, nah, s->nbh, (unsigned long)s->st.flags,
                   (unsigned long)s->st.bad_fcs, (unsigned long)s->st.overruns);
        }
        vTaskDelay(pdMS_TO_TICKS(250));
        if (key_pressed()) break;
    }
    unsigned blocks = 0, resets = 0;
    lrb_aprs_a_stop(&blocks, &resets);
    unsigned both = 0;
    for (unsigned i = 0; i < s->nbh; i++)
        for (unsigned j = 0; j < nah; j++) if (s->bh[i] == ah[j]) { both++; break; }
    printf("lrb chip aprs both: A (P4 decoder) %u frames, B (chip CPU) %u frames, %u heard by both, "
           "%u by A only, %u by B only; A blocks %u restarts %u, hand-off lost %u\n",
           nah, s->nbh, both, nah - both, s->nbh - both, blocks, resets, atomic_load(&m->lost));
    sess_stats(s, "lrb chip aprs both");
    sess_close(s);
    rc = 0;
done:
    heap_caps_free(m);
    heap_caps_free(s);
    return rc;
}

/* A foreground hold: A's I/Q transmitter refuses under a background one. */
static bool hold_a(void)
{
    bool held = ls_mesh_radio_hold(true);
    for (int i = 0; i < 100 && !held; i++) { vTaskDelay(pdMS_TO_TICKS(10)); held = ls_mesh_radio_hold(true); }
    if (!held) ls_mesh_radio_hold(false);
    return held;
}

/* A sends n packets as FM AFSK through its I/Q transmitter; B's CPU decodes. */
static int cmd_test(uint32_t hz, unsigned n, int dbm, unsigned pre)
{
    if (n < 1) n = 1;
    if (n > 50) n = 50;
    /* With the background receiver running, A only sends and the receiver's own task picks the frames up. */
    const bool bg = s_bg != NULL;
    sess_t *s = bg ? s_bg : heap_caps_calloc(1, sizeof(*s), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    int8_t *iq = heap_caps_malloc(2 * 32767, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    int rc = 1;
    if (!s || !iq) goto done;
    if (bg) hz = s->hz;
    if (!hold_a()) { printf("lrb chip aprs test: mesh holds radio A\n"); goto done; }
    if (!bg && sess_open(s, hz)) { ls_mesh_radio_hold(false); goto done; }
    const bool was_store = s->store;
    s->store = false;
    printf("lrb chip aprs test: A sends %u packets, FM AFSK +-%.0f Hz (%s) as I/Q at %u pairs/s, %d dBm, %+d Hz off; "
           "B's CPU decodes at %.4f MHz\n", n, (double)TX_DEV, s_emph ? "pre-emphasized" : "flat", TX_RATE, dbm, s_off,
           hz / 1e6);
    unsigned exact = 0;
    for (unsigned k = 0; k < n; k++) {
        char info[80];
        snprintf(info, sizeof info, ">LakeShark: APRS decoded by an LR2021's own CPU #%u", k);
        uint8_t frame[340];
        const size_t len = lrb_aprs_ui(frame, "N0CALL-7", "WIDE1-1", info);
        size_t np = 0;
        int16_t *pcm = len ? lrb_aprs_audio(frame, len, pre, !s_emph, &np) : NULL;
        if (!pcm) { printf("  #%u: no frame\n", k); break; }
        if (np > 32767) np = 32767;
        float ph = 0;
        const float kf = 2.0f * (float)M_PI * TX_DEV / (32767.0f * TX_RATE);
        for (size_t i = 0; i < np; i++) {
            ph += kf * pcm[i];
            if (ph > (float)M_PI) ph -= 2.0f * (float)M_PI;
            if (ph < -(float)M_PI) ph += 2.0f * (float)M_PI;
            iq[2 * i] = (int8_t)lrintf(TX_R * cosf(ph));
            iq[2 * i + 1] = (int8_t)lrintf(TX_R * sinf(ph));
        }
        heap_caps_free(pcm);
        const unsigned before = s->frames;
        s->last_n = 0;
        lr20xx_iq_tx_result_t r;
        const esp_err_t te = lr20xx_iq_tx((const uint8_t *)iq, 2 * np, TX_RATE, 1, (uint32_t)((int64_t)hz + s_off), dbm, LR20XX_TX_LIMITS_HARDWARE, &r);
        if (bg) {
            const int64_t until = esp_timer_get_time() + 800000;
            while (s->frames == before && esp_timer_get_time() < until) vTaskDelay(pdMS_TO_TICKS(20));
        } else {
            vTaskDelay(pdMS_TO_TICKS(150));
            if (sess_poll(s)) { printf("  #%u: B poll failed\n", k); break; }
        }
        const bool got = s->frames > before;
        const bool same = got && s->last_n == len - 2 && !memcmp(s->last, frame, len - 2);
        exact += same;
        printf("  #%u: %u bytes, %.0f ms on air%s -> B %s\n", k, (unsigned)len, np * 1000.0 / TX_RATE,
               te ? " (A SEND FAILED)" : "", same ? "decoded, identical" : got ? "decoded something else" : "MISSED");
        if (te && r.reason) printf("      A: %s\n", r.reason);
        if (key_pressed()) break;
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    printf("lrb chip aprs test: %u of %u packets decoded exactly by radio B's CPU%s\n", exact, n,
           bg ? " (background receiver)" : "");
    s->store = was_store;
    if (!bg) {
        (void)dem_call(2, NULL, 0, &s->st);
        sess_stats(s, "lrb chip aprs test");
        sess_close(s);
    } else sess_stats(s, "lrb chip aprs test");
    ls_mesh_radio_hold(false);
    rc = 0;
done:
    heap_caps_free(iq);
    if (!bg) heap_caps_free(s);
    return rc;
}

/* For the other chip programs (lrb_chip_rpt.c). */
int lrb_chip_load(const uint32_t *w, unsigned n, const uint8_t *hello, size_t hn, const char *magic)
{
    return chip_load(w, n, hello, hn, magic);
}
bool lrb_chip_aprs_running(void) { return s_bg != NULL; }

static void usage(void)
{
    printf("usage: lrb chip rpt start|stat|stop|test ...   (MeshCore repeater on B's CPU)\n"
           "       lrb chip aprs listen [MHz] [secs]\n"
           "       lrb chip aprs both [MHz] [secs]   (B's CPU and A + the P4 side by side)\n"
           "       lrb chip aprs start [MHz] | stop | stat\n"
           "       lrb chip aprs test [MHz] [n] [dbm N] [pre flags] [dev Hz] [off Hz] [emph]\n");
}

int lrb_chip_command(int argc, char **argv)
{
    if (argc >= 3 && !strcmp(argv[2], "rpt")) { int lrb_chip_rpt_command(int, char **); return lrb_chip_rpt_command(argc, argv); }
    if (argc < 4 || strcmp(argv[2], "aprs")) { usage(); return 1; }
    const char *sub = argv[3];
    int dbm = -9;
    unsigned pre = 30;
    s_dev = 3000.0f; s_off = 0; s_emph = false;
    const char *pos[4];
    int np = 0;
    for (int i = 4; i < argc; i++) {
        if (!strcmp(argv[i], "dbm") && i + 1 < argc) { dbm = atoi(argv[++i]); continue; }
        if (!strcmp(argv[i], "pre") && i + 1 < argc) { pre = (unsigned)atoi(argv[++i]); continue; }
        if (!strcmp(argv[i], "dev") && i + 1 < argc) { s_dev = (float)atof(argv[++i]); continue; }
        if (!strcmp(argv[i], "off") && i + 1 < argc) { s_off = atoi(argv[++i]); continue; }
        if (!strcmp(argv[i], "emph")) { s_emph = true; continue; }
        if (np < 4) pos[np++] = argv[i];
    }
    const uint32_t app_hz = aprs_frequency();
    const uint32_t hz = np > 0 ? (uint32_t)lrint(atof(pos[0]) * 1e6) : 0;
    if (!strcmp(sub, "listen")) return cmd_listen(hz ? hz : app_hz, np > 1 ? (unsigned)atoi(pos[1]) : 60);
    if (!strcmp(sub, "both")) return cmd_both(hz ? hz : app_hz, np > 1 ? (unsigned)atoi(pos[1]) : 120);
    if (!strcmp(sub, "start")) return bg_start(hz ? hz : app_hz);
    if (!strcmp(sub, "stop")) return bg_stop();
    if (!strcmp(sub, "stat")) {
        if (!s_bg) { printf("lrb chip aprs: not running\n"); return 1; }
        sess_stats(s_bg, "lrb chip aprs");   /* the task's last poll; no SPI from here */
        return 0;
    }
    if (!strcmp(sub, "test")) {
        if (dbm < -9 || dbm > 0) { printf("lrb chip aprs test: dbm -9..0\n"); return 1; }
        if (pre < 2) pre = 2;
        if (pre > 60) pre = 60;
        return cmd_test(hz ? hz : 915000000u, np > 1 ? (unsigned)atoi(pos[1]) : 5, dbm, pre);
    }
    usage();
    return 1;
}
