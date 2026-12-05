/* GPS on the dual-LR Nano (`lrb gps`): the NMEA reader in ls_gps.c on the
   pins `pin set gps.rx` / `gps.tx` name (wired 12-03: GPS TX -> GPIO26,
   GPS RX <- GPIO25), and the module's one-pulse-per-second line
   (CONFIG_LS_LRB_PPS, GPIO27). The pulse's rising edge is the top of the UTC
   second that the RMC sentence after it names; an edge interrupt stamps it on
   the esp_timer clock.

   What the pulse gives:
     - UTC on the board's clock, set at the edge and kept within a
       millisecond, for FT8/FT4/WSPR slots: the board has no network time.
     - the P4's own crystal error: esp_timer microseconds per GPS second.
     - each radio's crystal error: its 32 MHz count (0xF22024, running once
       SetTimestampSource is on) read every 100 ms against esp_timer, a
       straight line through the reads, and the P4's error from the pulses
       taken out. ppm x 915 is the hertz off at 915 MHz.

     lrb gps                      start the reader and the pulse, one status block
     lrb gps diag|sky|raw|baud|off
     lrb gps pps                  pulse statistics
     lrb gps cal [secs N] [a|b]   the radios' crystals against the pulse (30 s) */
#include "lrb.h"
#include "ls_gps.h"
#include "ls_lora_lr20xx.h"
#include "ls_pins.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

#include "driver/gpio.h"
#include "esp_attr.h"
#include "esp_cpu.h"
#include "esp_heap_caps.h"
#include "esp_private/esp_clk.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define PPS_RING    128
#define PPS_TOL_US  2000        /* an interval more than 2 ms off 1 s is not a pulse pair */
#define SET_TOL_US  1000        /* re-set the board's clock past 1 ms of error */
#define RADIO_HZ    32000000.0  /* the LR2021's count, nominal */

float lrb_gps_ppm[2];           /* last `lrb gps cal`: A, B; 0 = none */
extern float lrb_fref_ppm_a;    /* lrb_fref.c, the paging-transmitter check */

/* ---- the pulse ------------------------------------------------------- */

/* PSRAM: every internal byte is DMA pool here, and radio A's capture fails
   to restart its stream with ~1 KB less of it (12-03). The interrupt is not
   IRAM-only, so it never runs with the cache off. */
static EXT_RAM_BSS_ATTR int64_t s_edge[PPS_RING];   /* esp_timer us of each rising edge */
static volatile uint32_t s_edges;
static bool              s_armed;
static TaskHandle_t      s_clock_task;

/* The board's clock against the pulse. */
static volatile uint32_t s_sets;            /* settimeofday calls */
static volatile int32_t  s_last_err_us;     /* clock minus UTC at the latest locked edge */
static volatile uint32_t s_locked_edge;     /* edge count when UTC was last matched, 0 never */
static volatile uint32_t s_utc_at_lock;     /* Unix seconds of that edge */

static void IRAM_ATTR pps_isr(void *arg)
{
    (void)arg;
    const int64_t t = esp_timer_get_time();
    const uint32_t n = s_edges;
    s_edge[n % PPS_RING] = t;
    s_edges = n + 1;
    BaseType_t woke = pdFALSE;
    if (s_clock_task) vTaskNotifyGiveFromISR(s_clock_task, &woke);
    if (woke) portYIELD_FROM_ISR();
}

/* The RMC for second T arrives some hundreds of ms after T's edge. At each
   new edge, find which of the last two edges the latest RMC followed; that
   one is utc_s, and the clock is checked at the newest. */
static EXT_RAM_BSS_ATTR ls_gps_state_t s_clk_st;

static void clock_task(void *arg)
{
    (void)arg;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        const uint32_t n = s_edges;
        if (n < 2) continue;
        const int64_t e1 = s_edge[(n - 1) % PPS_RING], e0 = s_edge[(n - 2) % PPS_RING];
        if (llabs(e1 - e0 - 1000000) > PPS_TOL_US) continue;
        ls_gps_get(&s_clk_st);
        if (!s_clk_st.utc_s) continue;
        const int32_t d1 = (int32_t)(s_clk_st.utc_ms - (uint32_t)(e1 / 1000));
        const int32_t d0 = (int32_t)(s_clk_st.utc_ms - (uint32_t)(e0 / 1000));
        uint32_t utc1;
        if (d1 >= 0 && d1 < 1000) utc1 = s_clk_st.utc_s;
        else if (d0 >= 0 && d0 < 1000) utc1 = s_clk_st.utc_s + 1;
        else continue;   /* no RMC in the last two seconds */

        struct timeval tv;
        gettimeofday(&tv, NULL);
        const int64_t now = esp_timer_get_time();
        const int64_t sys_at_e1 = (int64_t)tv.tv_sec * 1000000 + tv.tv_usec - (now - e1);
        const int64_t err = sys_at_e1 - (int64_t)utc1 * 1000000;
        s_last_err_us = (int32_t)(err > INT32_MAX ? INT32_MAX : err < INT32_MIN ? INT32_MIN : err);
        if (!s_sets || llabs(err) > SET_TOL_US) {
            const int64_t want = (int64_t)utc1 * 1000000 + (esp_timer_get_time() - e1);
            const struct timeval set = { .tv_sec = (time_t)(want / 1000000), .tv_usec = (suseconds_t)(want % 1000000) };
            settimeofday(&set, NULL);
            s_sets++;
        }
        s_utc_at_lock = utc1;
        s_locked_edge = n;
    }
}

static int pps_arm(void)
{
    if (s_armed) return 0;
    const int g = CONFIG_LS_LRB_PPS;
    if (g < 0) return -1;
    const gpio_config_t c = {
        .pin_bit_mask = 1ULL << g, .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE, .pull_down_en = GPIO_PULLDOWN_ENABLE,
        .intr_type = GPIO_INTR_POSEDGE,
    };
    if (gpio_config(&c) != ESP_OK) return -2;
    const esp_err_t e = gpio_install_isr_service(0);
    if (e != ESP_OK && e != ESP_ERR_INVALID_STATE) return -3;
    if (!s_clock_task) {
#if defined(CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY) && CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY
        if (xTaskCreateWithCaps(clock_task, "lrb_pps", 3072, NULL, 6, &s_clock_task,
                                MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) return -4;
#else
        if (xTaskCreate(clock_task, "lrb_pps", 3072, NULL, 6, &s_clock_task) != pdPASS) return -4;
#endif
    }
    if (gpio_isr_handler_add(g, pps_isr, NULL) != ESP_OK) return -5;
    s_armed = true;
    return 0;
}

/* The intervals among the last k edges: how many are a clean second, their
   mean (us, which is the P4's error in ppm) and spread. */
typedef struct { unsigned good, bad; double mean, sd, lo, hi; } pps_stat_t;

static pps_stat_t pps_stats(unsigned k)
{
    pps_stat_t s = { 0 };
    const uint32_t n = s_edges;
    if (k > n) k = n;
    if (k > PPS_RING) k = PPS_RING;
    double sum = 0, sq = 0;
    s.lo = 1e9; s.hi = -1e9;
    for (unsigned i = 1; i < k; i++) {
        const int64_t d = s_edge[(n - i) % PPS_RING] - s_edge[(n - i - 1) % PPS_RING] - 1000000;
        if (llabs(d) > PPS_TOL_US) { s.bad++; continue; }
        s.good++; sum += (double)d; sq += (double)d * (double)d;
        if (d < s.lo) s.lo = (double)d;
        if (d > s.hi) s.hi = (double)d;
    }
    if (s.good) {
        s.mean = sum / s.good;
        s.sd = s.good > 1 ? sqrt(fmax(0, sq / s.good - s.mean * s.mean)) : 0;
    }
    return s;
}

static double pps_age_s(void)
{
    const uint32_t n = s_edges;
    if (!n) return -1;
    return (double)(esp_timer_get_time() - s_edge[(n - 1) % PPS_RING]) / 1e6;
}

/* ---- status ------------------------------------------------------------ */

static EXT_RAM_BSS_ATTR ls_gps_state_t s_st;

static void print_status(void)
{
    ls_gps_get(&s_st);
    printf("gps: %s on RX%d TX%d, %lu bytes, %lu sentences, %lu bad\n",
           ls_gps_running() ? (s_st.alive ? "talking" : "reading, nothing heard yet") : "off",
           ls_pin(LS_PIN_GPS_RX), ls_pin(LS_PIN_GPS_TX),
           (unsigned long)s_st.bytes, (unsigned long)s_st.sentences, (unsigned long)s_st.checksum_errors);
    if (s_st.alive)
        printf("     %s, %u satellites used, %u tracked, %u in view, best %u dB-Hz\n",
               s_st.fix ? "position fix" : "no position yet",
               s_st.sats_used, s_st.sats_tracked, s_st.sats_visible, s_st.cn0_best);
    if (s_st.fix)
        printf("     %.5f %c  %.5f %c  %.0f m  HDOP %.1f\n",
               fabs(s_st.lat_deg), s_st.lat_deg >= 0 ? 'N' : 'S',
               fabs(s_st.lon_deg), s_st.lon_deg >= 0 ? 'E' : 'W', s_st.alt_m, s_st.hdop);
    if (s_st.alive && s_st.year)
        printf("     module time %04u-%02u-%02u %02u:%02u:%02u UTC\n",
               s_st.year, s_st.month, s_st.day, s_st.hour, s_st.minute, s_st.second);

    if (CONFIG_LS_LRB_PPS < 0) { printf("pps: no pin in this build\n"); return; }
    const uint32_t n = s_edges;
    if (!n) { printf("pps: GPIO%d, no pulses yet (most modules pulse only once they have a fix)\n", CONFIG_LS_LRB_PPS); return; }
    const pps_stat_t p = pps_stats(64);
    printf("pps: GPIO%d, %lu pulses, last %.1f s ago", CONFIG_LS_LRB_PPS, (unsigned long)n, pps_age_s());
    if (p.good) printf(", P4 crystal %+.2f ppm over %u s", p.mean, p.good);
    printf("\n");
    if (s_locked_edge && n - s_locked_edge < 3) {
        struct timeval tv;
        gettimeofday(&tv, NULL);
        const time_t t = tv.tv_sec;
        struct tm u;
        gmtime_r(&t, &u);
        printf("time: board clock %04d-%02d-%02d %02d:%02d:%02d.%03ld UTC from the pulse, "
               "%+.3f ms at the last pulse, set %lu times\n",
               u.tm_year + 1900, u.tm_mon + 1, u.tm_mday, u.tm_hour, u.tm_min, u.tm_sec,
               (long)(tv.tv_usec / 1000), s_last_err_us / 1000.0, (unsigned long)s_sets);
    } else {
        printf("time: not set from GPS yet (needs pulses and a fix)\n");
    }
}

static void print_pps(void)
{
    const uint32_t n = s_edges;
    if (!n) { printf("pps: no pulses yet\n"); return; }
    const pps_stat_t p = pps_stats(PPS_RING);
    printf("pps: %lu pulses, last %.2f s ago; of the last %u gaps %u are a clean second, %u are not\n",
           (unsigned long)n, pps_age_s(), p.good + p.bad, p.good, p.bad);
    if (p.good)
        printf("     P4 clock: %+.2f us per second (= ppm), spread %.2f us, %+.0f..%+.0f\n",
               p.mean, p.sd, p.lo, p.hi);
}

/* ---- the radios' crystals ---------------------------------------------- */

typedef struct { double t; int64_t c; } samp_t;
typedef struct {
    samp_t *s; unsigned n, cap;
    uint32_t last; bool have; unsigned rejects;
} track_t;

static double s_cpu_mhz;

/* One read of 0xF22024, placed in time at the request frame: the CPU cycle
   count the driver takes just before the frame, against a pair taken first.
   A read that took too long, or moved core, is dropped. */
static void add(track_t *k, int64_t t0, uint32_t c0, uint32_t cyc, int64_t t1, const uint8_t *r)
{
    const double d = (double)(uint32_t)(cyc - c0) / s_cpu_mhz;
    if (t1 - t0 > 3000 || d < 0 || d > (double)(t1 - t0) + 1) { k->rejects++; return; }
    const uint32_t raw = (uint32_t)r[0] << 24 | (uint32_t)r[1] << 16 | (uint32_t)r[2] << 8 | r[3];
    int64_t c = raw;
    if (k->have) c = k->s[k->n - 1].c + (int64_t)(uint32_t)(raw - k->last);
    k->last = raw;
    k->have = true;
    if (k->n < k->cap) k->s[k->n++] = (samp_t){ (double)t0 + d, c };
}

static const uint8_t REG_COUNT[4] = { 0xF2, 0x20, 0x24, 1 };   /* ReadRegMem32, 1 word */

static int sample_b(track_t *k)
{
    uint8_t r[4];
    uint32_t cyc = 0;
    lrb_lock();
    const int64_t t0 = esp_timer_get_time();
    const uint32_t c0 = esp_cpu_get_cycle_count();
    const int e = lrb_raw_read_args(0x0106, REG_COUNT, 4, r, 4, &cyc);
    const int64_t t1 = esp_timer_get_time();
    lrb_unlock();
    if (e) return e;
    add(k, t0, c0, cyc, t1, r);
    return 0;
}

static int sample_a(track_t *k)
{
    uint8_t r[4];
    uint32_t cyc = 0;
    const int64_t t0 = esp_timer_get_time();
    const uint32_t c0 = esp_cpu_get_cycle_count();
    const esp_err_t e = lr20xx_read_stamped(0x0106, REG_COUNT, 4, r, 4, &cyc);
    const int64_t t1 = esp_timer_get_time();
    if (e != ESP_OK) return -1;
    add(k, t0, c0, cyc, t1, r);
    return 0;
}

/* Least squares: counts per esp_timer microsecond, and the scatter (us). */
static bool fit(const track_t *k, double *slope, double *rms_us)
{
    if (k->n < 20) return false;
    const double t0 = k->s[0].t, c0 = (double)k->s[0].c;
    double mt = 0, mc = 0;
    for (unsigned i = 0; i < k->n; i++) { mt += k->s[i].t - t0; mc += (double)k->s[i].c - c0; }
    mt /= k->n; mc /= k->n;
    double sxy = 0, sxx = 0;
    for (unsigned i = 0; i < k->n; i++) {
        const double x = k->s[i].t - t0 - mt, y = (double)k->s[i].c - c0 - mc;
        sxy += x * y; sxx += x * x;
    }
    if (sxx <= 0) return false;
    *slope = sxy / sxx;
    double r2 = 0;
    for (unsigned i = 0; i < k->n; i++) {
        const double x = k->s[i].t - t0 - mt, y = (double)k->s[i].c - c0 - mc;
        const double r = y - *slope * x;
        r2 += r * r;
    }
    *rms_us = sqrt(r2 / k->n) / *slope;
    return true;
}

static bool report(const char *name, int idx, const track_t *k, double p4_ppm)
{
    double slope, rms;
    if (!fit(k, &slope, &rms)) { printf("  radio %s: too few reads (%u, %u dropped)\n", name, k->n, k->rejects); return false; }
    /* esp_timer runs fast by p4_ppm: a true second is 1e6 + p4_ppm of its microseconds */
    const double per_s = slope * (1e6 + p4_ppm);
    const double ppm = (per_s / RADIO_HZ - 1.0) * 1e6;
    if (fabs(ppm) > 1000) {
        printf("  radio %s: the count runs at %.6f MHz, not 32 MHz; no crystal figure\n", name, per_s / 1e6);
        return false;
    }
    lrb_gps_ppm[idx] = (float)ppm;
    printf("  radio %s: %+.2f ppm  = %+.0f Hz at 915 MHz, %+.0f Hz at 433 MHz   (%u reads, scatter %.1f us)\n",
           name, ppm, ppm * 915.0, ppm * 433.0, k->n, rms);
    return true;
}

static int cmd_cal(int argc, char **argv)
{
    int secs = 30;
    bool want_a = true, want_b = true;
    for (int i = 3; i < argc; i++) {
        if (!strcmp(argv[i], "secs") && i + 1 < argc) secs = atoi(argv[++i]);
        else if (!strcmp(argv[i], "a")) want_b = false;
        else if (!strcmp(argv[i], "b")) want_a = false;
    }
    if (secs < 20) secs = 20;   /* fit() wants 20 pulses */
    if (secs > 600) secs = 600;
    if (pps_arm()) { printf("gps cal: no pulse input\n"); return 1; }
    const double age = pps_age_s();
    if (age < 0 || age > 1.5) { printf("gps cal: no pulse in the last second; is the GPS fixed?\n"); return 1; }
    s_cpu_mhz = (double)esp_clk_cpu_freq() / 1e6;

    /* Both counts run only with the timestamp block on (slot 0, source 3). */
    static const uint8_t TS_ON = 0x03;
    if (want_b) {
        lrb_lock();
        const int e = lrb_raw_cmd(0x0216, &TS_ON, 1);
        lrb_unlock();
        if (e) { printf("gps cal: radio B not ready (%d); `lrb open` first, or add `a`\n", e); want_b = false; }
    }
    if (want_a && lr20xx_write(0x0216, &TS_ON, 1) != ESP_OK) {
        printf("gps cal: radio A did not take SetTimestampSource\n"); want_a = false;
    }
    if (!want_a && !want_b) return 1;

    /* In standby RC the digital clock, and the count with it, runs on the
       chip's RC oscillator: 12-03 B read -191 ppm with 441 us of scatter
       that way. Put an idle radio on its crystal for the run, and back after. */
    bool a_back = false, b_back = false;
    if (want_a) {
        lr20xx_status_t st;
        if (lr20xx_get_status(&st) == ESP_OK && LR20XX_STAT_MODE(st.stat) == LR20XX_MODE_STBY_RC) {
            a_back = lr20xx_set_standby(true) == ESP_OK;
            if (a_back) printf("  radio A was idle on its RC clock: on its crystal for the run\n");
        }
    }
    if (want_b) {
        lrb_lock();
        uint8_t f[6] = { 0x01, 0x00, 0, 0, 0, 0 };   /* GetStatus; the reply's stat word holds the mode */
        const int e = lrb_raw_frame_blind(f, sizeof f);
        if (!e && (f[1] & 7u) == LR20XX_MODE_STBY_RC) {
            static const uint8_t XOSC = 1;
            b_back = lrb_raw_cmd(0x0128, &XOSC, 1) == 0;
        }
        lrb_unlock();
        if (b_back) printf("  radio B was idle on its RC clock: on its crystal for the run\n");
    }
    vTaskDelay(pdMS_TO_TICKS(50));   /* the crystal settles */

    const unsigned cap = (unsigned)secs * 10 + 20;
    track_t ta = { 0 }, tb = { 0 }, pe = { 0 };
    ta.cap = tb.cap = cap;
    pe.cap = (unsigned)secs + 8;
    ta.s = heap_caps_malloc(cap * sizeof(samp_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    tb.s = heap_caps_malloc(cap * sizeof(samp_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    pe.s = heap_caps_malloc(pe.cap * sizeof(samp_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!ta.s || !tb.s || !pe.s) { printf("gps cal: no memory\n"); goto back; }

    printf("gps cal: reading %s%s%s against the GPS pulse for %d s\n",
           want_a ? "radio A" : "", want_a && want_b ? " and " : "", want_b ? "radio B" : "", secs);
    /* The P4's rate comes from a line through every pulse of the run, not
       its two ends: each edge's stamp carries some tens of us of interrupt
       latency, which over two ends of 30 s was half a ppm (12-03). */
    uint32_t seen = s_edges - 1;
    const int64_t start = esp_timer_get_time(), stop = start + (int64_t)secs * 1000000;
    int64_t next_note = start + 10000000;
    int ea = 0, eb = 0;
    TickType_t wake = xTaskGetTickCount();
    while (esp_timer_get_time() < stop) {
        while (seen != s_edges) { if (pe.n < pe.cap) pe.s[pe.n++] = (samp_t){ (double)s_edge[seen % PPS_RING], 0 }; seen++; }
        if (want_a && !ea) ea = sample_a(&ta);
        if (want_b && !eb) eb = sample_b(&tb);
        if (esp_timer_get_time() >= next_note) {
            printf("  %d s\n", (int)((esp_timer_get_time() - start) / 1000000));
            next_note += 10000000;
        }
        vTaskDelayUntil(&wake, pdMS_TO_TICKS(100));
    }
    /* The pulse after the last read closes the P4's span. */
    const uint32_t n_end = s_edges;
    for (int i = 0; i < 15 && s_edges == n_end; i++) vTaskDelay(pdMS_TO_TICKS(100));
    while (seen != s_edges) { if (pe.n < pe.cap) pe.s[pe.n++] = (samp_t){ (double)s_edge[seen % PPS_RING], 0 }; seen++; }
    /* Number each edge by its whole second from the first, so a missed or
       doubled edge can't shift the count; an edge far off a whole second is
       not a pulse. */
    unsigned odd = 0, keep = 0;
    for (unsigned i = 0; i < pe.n; i++) {
        const double d = (pe.s[i].t - pe.s[0].t) / 1e6;
        const double w = floor(d + 0.5);
        if (fabs(d - w) * 1e6 > PPS_TOL_US) { odd++; continue; }
        pe.s[keep++] = (samp_t){ pe.s[i].t, (int64_t)w };
    }
    pe.n = keep;
    double us_per_s = 0, p4_rms = 0;
    /* fit() gives seconds per esp_timer us here, and the scatter in us */
    const bool p4_ok = fit(&pe, &us_per_s, &p4_rms) && us_per_s > 0;
    const double p4_ppm = p4_ok ? 1.0 / us_per_s - 1e6 : 0;
    if (!p4_ok || fabs(p4_ppm) > 200) {
        printf("gps cal: the pulses don't line up (%u kept, %u off a whole second)\n", pe.n, odd);
    } else {
        printf("gps cal: %u GPS pulses (%u odd); P4 crystal %+.3f ppm, pulse scatter %.1f us\n",
               pe.n, odd, p4_ppm, p4_rms);
        bool ok_a = false, ok_b = false;
        if (want_a) { if (ea) printf("  radio A: read failed (%d)\n", ea); else ok_a = report("A", 0, &ta, p4_ppm); }
        if (want_b) { if (eb) printf("  radio B: read failed (%d)\n", eb); else ok_b = report("B", 1, &tb, p4_ppm); }
        if (ok_a && ok_b)
            printf("  B - A: %+.2f ppm = %+.0f Hz at 915 MHz\n",
                   lrb_gps_ppm[1] - lrb_gps_ppm[0], (lrb_gps_ppm[1] - lrb_gps_ppm[0]) * 915.0);
        if (lrb_fref_ppm_a != 0)
            printf("  (the paging-transmitter check had A at %+.2f ppm)\n", lrb_fref_ppm_a);
        printf("  positive = that crystal runs fast, so the radio sits high by that much\n");
    }
back:
    if (a_back) (void)lr20xx_set_standby(false);
    if (b_back) {
        static const uint8_t RC = 0;
        lrb_lock();
        (void)lrb_raw_cmd(0x0128, &RC, 1);
        lrb_unlock();
    }
    free(ta.s);
    free(tb.s);
    free(pe.s);
    return 0;
}

/* ---- command ------------------------------------------------------------ */

int lrb_gps_command(int argc, char **argv)
{
    const char *sub = argc >= 3 ? argv[2] : "";
    if (!strcmp(sub, "off")) { ls_gps_app_demand(false); printf("gps: reader off (the pulse stays armed)\n"); return 0; }
    if (!strcmp(sub, "baud")) { ls_gps_scan_baud(); return 0; }

    const esp_err_t e = ls_gps_app_demand(true);
    if (e != ESP_OK) printf("gps: reader did not start: %s\n", esp_err_to_name(e));
    const int pe = pps_arm();
    if (pe && CONFIG_LS_LRB_PPS >= 0) printf("gps: pulse input did not arm (%d)\n", pe);

    if (!strcmp(sub, "diag")) { ls_gps_diagnostics(); return 0; }
    if (!strcmp(sub, "sky")) { ls_gps_print_sky(); return 0; }
    if (!strcmp(sub, "raw")) { ls_gps_print_raw(); return 0; }
    if (!strcmp(sub, "pps")) { print_pps(); return 0; }
    if (!strcmp(sub, "cal")) return cmd_cal(argc, argv);
    if (*sub) { printf("lrb gps [diag|sky|raw|baud|off|pps|cal [secs N] [a|b]]\n"); return 1; }
    print_status();
    return 0;
}
