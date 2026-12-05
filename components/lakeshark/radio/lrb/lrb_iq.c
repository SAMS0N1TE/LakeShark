/* `lrb iq <MHz> [rate R] [gain G] [secs S] [baud B]`: radio B's raw I/Q down the
   console, for the bench controller's SDR view. Receive only.

   The console UART switches to B baud (default 4000000) for the run and back
   to the configured rate after it, the way `term serial` does. While it runs
   the console carries frames only (plus whatever other tasks log, which the
   host skips by resyncing on the magic):
       A5 5A 49 51 | flags u8 | 0 | len u16 | seq u32 | crc16 u16 | len bytes
   flags bit0: samples were lost before this frame; bit1: last frame. The
   payload is IQ8, I then Q, signed. crc16 is CCITT (0xFFFF start) over flags
   through seq and the payload. Little-endian.

   The host sends any byte at least every 5 s to keep the stream going, and
   'q' to end it; the run also ends after S seconds (default 300, at most 3600).
   The capture runs in its own task on core 1 (lrb urh's arrangement) and hands
   blocks to this task through a stream buffer; when the UART falls behind,
   blocks are dropped whole and the next frame says so.

   `tcp <port> from <ip>` sends the same frames over the network instead (the
   wired port): the board listens for one connection, from that address only,
   for the length of the run, and the console stays at its normal rate. The
   run goes on in its own task and the command returns, so the console is free
   for radio A while radio B streams; 'q' on the socket, the client leaving, or
   `lrb iq stop` ends it, and the "lrb iq: done" line comes when it has.
   250000 pairs/s needs this. */
#include "lrb.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "driver/uart.h"
#include "esp_heap_caps.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/stream_buffer.h"
#include "freertos/task.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"

#define IQ_PORT     ((uart_port_t)CONFIG_ESP_CONSOLE_UART_NUM)
#define IQ_RING     (96 * 1024)     /* ~0.38 s at 125k pairs/s */
#define IQ_FRAME    2040            /* payload per frame: one checked block */
#define IQ_HDR      14

static StreamBufferHandle_t s_sb;
static StaticStreamBuffer_t s_sb_ctl;
static uint8_t *s_ring;
static volatile bool s_stop;
static volatile uint32_t s_drops, s_restarts;
static volatile int s_cap_err;
static volatile bool s_cap_done;
static uint32_t s_blocks;
static volatile bool s_running;     /* a run (either kind) holds radio B */
static volatile bool s_asked;       /* `lrb iq stop` */

bool lrb_iq_running(void) { return s_running; }

static uint16_t crc16(uint16_t c, const uint8_t *p, size_t n)
{
    static uint16_t t[256];
    if (!t[1]) for (int i = 0; i < 256; i++) {
        uint16_t v = (uint16_t)(i << 8);
        for (int b = 0; b < 8; b++) v = (uint16_t)(v & 0x8000 ? (v << 1) ^ 0x1021 : v << 1);
        t[i] = v;
    }
    while (n--) c = (uint16_t)((c << 8) ^ t[((c >> 8) ^ *p++) & 0xFF]);
    return c;
}

static bool sink(void *ctx, const uint8_t *d, size_t n, uint64_t first)
{
    (void)ctx; (void)first;
    if (s_stop) return false;
    if (xStreamBufferSpacesAvailable(s_sb) >= n) xStreamBufferSend(s_sb, d, n, 0);
    else s_drops++;
    /* Give IDLE1 a tick now and then; at 250 kB/s one tick is a quarter of the FIFO. */
    if ((++s_blocks & 63) == 0) { vTaskDelay(1); esp_task_wdt_reset(); }
    return true;
}

/* A 300 us sleep on an ISR-dispatched one-shot timer: a 1 ms tick was too
   coarse for the 2 ms FIFO (195 overflows in 80 s). Falls back to the tick. */
static esp_timer_handle_t s_nap_timer;
static TaskHandle_t s_nap_task;
static void IRAM_ATTR nap_wake(void *arg)
{
    (void)arg;
    BaseType_t hp = pdFALSE;
    vTaskNotifyGiveFromISR(s_nap_task, &hp);
    if (hp) portYIELD_FROM_ISR();
}
static void nap(void *ctx)
{
    (void)ctx;
    if (!s_nap_timer || esp_timer_start_once(s_nap_timer, 300) != ESP_OK) { vTaskDelay(1); return; }
    if (!ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(2))) esp_timer_stop(s_nap_timer);
}
static void nap_init(void)
{
    s_nap_task = xTaskGetCurrentTaskHandle();
    if (s_nap_timer) return;
    const esp_timer_create_args_t a = { .callback = nap_wake, .dispatch_method = ESP_TIMER_ISR,
                                        .name = "lrb_nap", .skip_unhandled_events = true };
    if (esp_timer_create(&a, &s_nap_timer) != ESP_OK) s_nap_timer = NULL;
}

typedef struct { lr2021_iq_rx rx; } iq_job_t;

static void cap_task(void *arg)
{
    iq_job_t *j = arg;
    esp_task_wdt_config_t wc = { .timeout_ms = CONFIG_ESP_TASK_WDT_TIMEOUT_S * 1000,
                                 .idle_core_mask = BIT(0), .trigger_panic = false };
    const bool swapped = esp_task_wdt_reconfigure(&wc) == ESP_OK && esp_task_wdt_add(NULL) == ESP_OK;
    int e = lrb_configure(&j->rx);
    nap_init();
    static uint8_t stage[3072];
    while (!e && !s_stop) {
        lr2021_iq_session s = { 0 };
        s.duration_ms = 0;           /* until the sink says stop */
        s.fifo_capacity = 1024;
        s.max_read = 1020;
        s.check_bytes = IQ_FRAME;
        s.buffer = stage;
        s.buffer_size = sizeof(stage);
        /* Nap while the FIFO is nearly empty instead of spinning core 1: radio
           A's waterfall owner and decoders live there too. 300 us is 150 bytes
           at 250k pairs, far under the 1024-byte FIFO. */
        s.idle = nap; s.idle_below = 256;
        lr2021_iq_result res;
        e = lr2021_iq_stream_session(lrb_hal(), &s, sink, NULL, &res);
        if (s_stop) { e = 0; break; }
        /* A FIFO overflow ends a session; start another and mark the gap. */
        if (e == LR2021_IQ_DATA) { s_restarts++; s_drops++; e = 0; vTaskDelay(1); }
    }
    if (swapped) {
        esp_task_wdt_delete(NULL);
        wc.idle_core_mask = BIT(0) | BIT(1);
        esp_task_wdt_reconfigure(&wc);
    }
    s_cap_err = e;
    s_cap_done = true;
    vTaskDelete(NULL);
}

static int s_sock = -1;     /* the network client, when the run is `tcp` */
static bool s_net_dead;

static void emit(const uint8_t *b, size_t n)
{
    if (s_sock < 0) { uart_write_bytes(IQ_PORT, b, n); return; }
    while (n && !s_net_dead) {
        const int w = send(s_sock, b, n, 0);
        if (w <= 0) { s_net_dead = true; break; }
        b += w; n -= (size_t)w;
    }
}

/* Waits up to 15 s for the one allowed client. Returns the socket or -1. */
static int net_accept(unsigned port, uint32_t allow, char *why, size_t whyn)
{
    const int ls = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (ls < 0) { snprintf(why, whyn, "no socket"); return -1; }
    int one = 1;
    setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons((uint16_t)port), .sin_addr.s_addr = htonl(INADDR_ANY) };
    if (bind(ls, (struct sockaddr *)&a, sizeof a) || listen(ls, 1)) { close(ls); snprintf(why, whyn, "port %u busy", port); return -1; }
    struct timeval tv = { .tv_sec = 1 };
    setsockopt(ls, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    const int64_t end = esp_timer_get_time() + 15000000;
    int c = -1;
    while (esp_timer_get_time() < end) {
        size_t q = 0;
        if (uart_get_buffered_data_len(IQ_PORT, &q) == ESP_OK && q) { snprintf(why, whyn, "asked"); break; }
        struct sockaddr_in p; socklen_t pl = sizeof p;
        const int s = accept(ls, (struct sockaddr *)&p, &pl);
        if (s < 0) continue;
        if (p.sin_addr.s_addr != allow) { close(s); continue; }   /* only the bench PC */
        c = s;
        break;
    }
    close(ls);
    if (c < 0) { if (!why[0]) snprintf(why, whyn, "nobody connected"); return -1; }
    setsockopt(c, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    struct timeval st = { .tv_sec = 2 };
    setsockopt(c, SOL_SOCKET, SO_SNDTIMEO, &st, sizeof st);
    return c;
}

static void put_frame(uint8_t *f, size_t len, uint8_t flags, uint32_t seq)
{
    f[0] = 0xA5; f[1] = 0x5A; f[2] = 0x49; f[3] = 0x51;
    f[4] = flags; f[5] = 0;
    f[6] = (uint8_t)len; f[7] = (uint8_t)(len >> 8);
    f[8] = (uint8_t)seq; f[9] = (uint8_t)(seq >> 8); f[10] = (uint8_t)(seq >> 16); f[11] = (uint8_t)(seq >> 24);
    uint16_t c = crc16(0xFFFF, f + 4, 8);
    c = crc16(c, f + IQ_HDR, len);
    f[12] = (uint8_t)c; f[13] = (uint8_t)(c >> 8);
    emit(f, IQ_HDR + len);
}

static uint8_t filter_code(unsigned rate)
{
    /* About 0.77 of the pair rate, as lrb urh pairs 250k with the 192 kHz filter. */
    return rate <= 64000 ? 29 /* 48 kHz */ : rate <= 128000 ? 27 /* 96 kHz */ : 26 /* 192 kHz */;
}

typedef struct {
    bool net;
    unsigned secs;
    lr2021_iq_rx saved;
} iq_run_t;

static int run_loop(const iq_run_t *r);

static void net_task(void *arg)
{
    (void)run_loop((const iq_run_t *)arg);
    s_running = false;
    vTaskDelete(NULL);
}

int lrb_iq_command(int argc, char **argv)
{
    if (argc >= 3 && !strcmp(argv[2], "stop")) {
        if (!s_running) { printf("lrb iq: not running\n"); return 1; }
        s_asked = true;
        return 0;
    }
    if (s_running) { printf("lrb iq: already running\n"); return 1; }
    if (!lrb_ready()) { printf("lrb iq: radio B %s\n", lrb_status()); return 1; }
    if (lrb_uat_running()) { printf("lrb iq: radio B is busy with AIR's UAT receiver\n"); return 1; }
    if (argc < 3) { printf("usage: lrb iq <MHz> [rate 62500|125000|250000] [gain 0..13] [secs S] [baud B]\n"); return 1; }
    const double mhz = atof(argv[2]);
    unsigned rate = 125000, gain = 0, secs = 300, baud = 4000000, port = 0;
    uint32_t allow = 0;
    for (int i = 3; i + 1 < argc; i += 2) {
        const unsigned v = (unsigned)atoi(argv[i + 1]);
        if (!strcmp(argv[i], "rate")) rate = v;
        else if (!strcmp(argv[i], "gain")) gain = v;
        else if (!strcmp(argv[i], "secs")) secs = v;
        else if (!strcmp(argv[i], "baud")) baud = v;
        else if (!strcmp(argv[i], "tcp")) port = v;
        else if (!strcmp(argv[i], "from")) allow = inet_addr(argv[i + 1]);
    }
    if (mhz < 104.0 || mhz > 2700.0) { printf("lrb iq: 104-2700 MHz\n"); return 1; }
    if (rate != 62500 && rate != 125000 && rate != 250000) { printf("lrb iq: rate 62500, 125000 or 250000\n"); return 1; }
    const bool net = port != 0;
    if (net && (port < 1024 || port > 65535 || !allow || allow == IPADDR_NONE)) { printf("lrb iq: tcp <port 1024-65535> from <PC address>\n"); return 1; }
    if (baud < 115200 || baud > 4000000) { printf("lrb iq: baud 115200-4000000\n"); return 1; }
    /* Two bytes a pair, ten bits a byte on the wire, and room for framing. */
    if (!net && (uint64_t)rate * 2u * 10u * 105u / 100u > baud) { printf("lrb iq: %u pairs/s needs more than %u baud, or tcp\n", rate, baud); return 1; }
    if (gain > 13) gain = 13;
    if (secs < 1) secs = 1;
    if (secs > 3600) secs = 3600;

    if (!s_ring) {
        s_ring = heap_caps_malloc(IQ_RING + 1, MALLOC_CAP_SPIRAM);
        if (s_ring) s_sb = xStreamBufferCreateStatic(IQ_RING, 1, s_ring, &s_sb_ctl);
        if (!s_sb) { printf("lrb iq: no memory\n"); return 1; }
    }
    xStreamBufferReset(s_sb);
    s_stop = false; s_asked = false; s_cap_done = false; s_cap_err = 0; s_drops = 0; s_restarts = 0; s_blocks = 0;

    static iq_run_t run;
    run.net = port != 0;
    run.secs = secs;
    run.saved = lrb_dev()->rx;
    static iq_job_t job;
    job.rx = run.saved;
    job.rx.frequency_hz = (uint32_t)(mhz * 1e6 + 0.5);
    job.rx.route = LR2021_IQ_ROUTE_SOURCE0;
    job.rx.input_code = filter_code(rate);
    job.rx.rate_hz = rate;
    job.rx.gain_step = (uint8_t)gain;

    s_sock = -1; s_net_dead = false;
    if (net) {
        struct in_addr ia = { .s_addr = allow };
        printf("lrb iq: %.6f MHz rate %u filter %u gain %u tcp %u from %s secs %u\n", mhz, rate, job.rx.input_code, gain,
               port, inet_ntoa(ia), secs);
        fflush(stdout);
        char why[32] = "";
        s_sock = net_accept(port, allow, why, sizeof why);
        if (s_sock < 0) { uart_flush_input(IQ_PORT); printf("lrb iq: done, 0 bytes, 0 frames, 0 drops, 0 restarts, %s\n", why); return 1; }
        printf("lrb iq: client connected\n");
    } else {
        printf("lrb iq: %.6f MHz rate %u filter %u gain %u baud %u secs %u\n", mhz, rate, job.rx.input_code, gain, baud, secs);
        fflush(stdout);
        uart_wait_tx_done(IQ_PORT, pdMS_TO_TICKS(200));
        vTaskDelay(pdMS_TO_TICKS(30));
        uart_set_baudrate(IQ_PORT, baud);
    }
    uart_flush_input(IQ_PORT);

    s_running = true;
    if (xTaskCreatePinnedToCore(cap_task, "lrb_iq", 4096, &job, configMAX_PRIORITIES - 4, NULL, 1) != pdPASS) {
        s_cap_done = true; s_cap_err = -12;
    }
    if (net) {
        /* The sender runs on its own; the console goes back to the REPL. */
        if (xTaskCreatePinnedToCore(net_task, "lrb_iqnet", 4096, &run, 5, NULL, 0) == pdPASS) return 0;
        s_stop = true;
    }
    const int e = run_loop(&run);
    s_running = false;
    return e;
}

static int run_loop(const iq_run_t *r)
{
    static uint8_t frame[IQ_HDR + IQ_FRAME];
    const bool net = r->net;
    const int64_t end = esp_timer_get_time() + (int64_t)r->secs * 1000000;
    int64_t heard = esp_timer_get_time();
    uint32_t seq = 0, seen_drops = 0, bytes = 0;
    const char *why = "time";
    for (;;) {
        uint8_t in[16];
        int got;
        /* Over the network the console belongs to the REPL; only the socket speaks for the host. */
        while (!net && (got = uart_read_bytes(IQ_PORT, in, sizeof in, 0)) > 0) {
            heard = esp_timer_get_time();
            if (memchr(in, 'q', (size_t)got)) { s_stop = true; why = "asked"; }
        }
        if (s_asked) { s_stop = true; why = "asked"; }
        if (net) {
            while ((got = recv(s_sock, in, sizeof in, MSG_DONTWAIT)) > 0) {
                heard = esp_timer_get_time();
                if (memchr(in, 'q', (size_t)got)) { s_stop = true; why = "asked"; }
            }
            if (got == 0) { s_stop = true; why = "client left"; }
            if (s_net_dead && !s_stop) { s_stop = true; why = "network"; }
        }
        const int64_t now = esp_timer_get_time();
        if (!s_stop && now - heard > 5000000) { s_stop = true; why = "host silent"; }
        if (!s_stop && now > end) s_stop = true;
        if (s_cap_done && !s_stop) { s_stop = true; why = "radio error"; }
        const size_t n = xStreamBufferReceive(s_sb, frame + IQ_HDR, IQ_FRAME, pdMS_TO_TICKS(20));
        if (n) {
            const uint32_t d = s_drops;
            put_frame(frame, n, d != seen_drops ? 1 : 0, seq++);
            seen_drops = d;
            bytes += n;
        }
        if (s_stop && s_cap_done && !xStreamBufferBytesAvailable(s_sb)) break;
    }
    put_frame(frame, 0, 2, seq++);
    if (net) {
        shutdown(s_sock, SHUT_WR);
        vTaskDelay(pdMS_TO_TICKS(50));
        close(s_sock);
        s_sock = -1;
    } else {
        uart_wait_tx_done(IQ_PORT, pdMS_TO_TICKS(500));
        vTaskDelay(pdMS_TO_TICKS(60));          /* the host goes back to the normal rate on the last frame */
        uart_set_baudrate(IQ_PORT, CONFIG_ESP_CONSOLE_UART_BAUDRATE);
        vTaskDelay(pdMS_TO_TICKS(20));
        uart_flush_input(IQ_PORT);
    }
    (void)lrb_configure(&r->saved);
    if (s_cap_err)
        printf("lrb iq: done, %u bytes, %u frames, %u drops, %u restarts, %s (radio error %d)\n", (unsigned)bytes,
               (unsigned)seq, (unsigned)s_drops, (unsigned)s_restarts, why, s_cap_err);
    else
        printf("lrb iq: done, %u bytes, %u frames, %u drops, %u restarts, %s\n", (unsigned)bytes, (unsigned)seq,
               (unsigned)s_drops, (unsigned)s_restarts, why);
    return s_cap_err ? 1 : 0;
}
