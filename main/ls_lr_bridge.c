#include "sdkconfig.h"
#include "ls_lr_bridge.h"
#include <stdio.h>
#include <string.h>

#if CONFIG_LS_LR_BRIDGE
#include <stdatomic.h>
#include <errno.h>
#include <stdlib.h>
#include <inttypes.h>
#include <fcntl.h>
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "lwip/inet.h"
#include "lr2021_bridge.h"
#include "ls_lora.h"
#include "ls_lora_lr20xx.h"
#include "ls_mesh.h"
#include "tui/ls_field.h"
#include "nvs.h"
#include "ls_nvs_safe.h"

/* The device side of lr2021-sdr's bridge protocol (src/lr2021_bridge_server.c
 * there), ported onto LakeShark's own live stream. What differs from that
 * server:
 *   - RX_START runs lr20xx_stream_live, the checked continuous session FM, P25
 *     and lrtcp use, on a capture task placed as theirs is (core 0, top
 *     priority, internal stack). Routes: 0 = source 2 at BW 31.25k (125k
 *     IQ16, CS16 or CS12 on the wire), 1 = source 0 (576k IQ8), 2 = source 1
 *     at the input code's rate (IQ8). Source 6 is not offered.
 *   - One network task on core 1 reads requests and sends everything. The
 *     capture task never touches the socket: its blocks and its RX_END go
 *     through a PSRAM ring this task drains.
 *   - Gain is set before a stream (SET_GAIN while one runs answers EBUSY,
 *     which the Soapy driver handles by restarting); no live gain, no gain
 *     readback.
 *   - TX goes through lr20xx_iq_tx, the console's I/Q playback (OOK engine,
 *     0x0293, FIFO refills), on the network task: MeshCore's radio lease is
 *     per task and lrtx checks the caller's, and nothing streams during a
 *     burst, so the burst blocks that task alone. Like a HackRF: no
 *     band or legal check, only the hardware's own limits (the LF PA up to
 *     960 MHz, -9..22 dBm, ls_tx_protect's heat and duty budget). A host
 *     that sets TX_CHECKED gets the bench-measured envelope instead. No timed
 *     TX, no HF PA. RX and TX take turns: each answers EBUSY while the other
 *     runs, under the one radio hold the connection took.
 * One client at a time. Nothing authenticates: anyone who reaches the port
 * can tune the receiver and transmit, so it is off until 'lrbridge on'. */

static const char *TAG = "lrbridge";
#define DEFAULT_PORT   LR2021_BRIDGE_TCP_PORT
#define DEFAULT_HZ     433920000u
#define SLOTS          128u                  /* power of two; ~0.5 s at 125k CS16 */
#define MASK           (SLOTS - 1u)
#define BATCH_FRAMES   4u                    /* frames per send() */
#define REQ_FRAME      (LR2021_BRIDGE_HEADER + 128u + 4u)
/* lr2021_iq's status codes, which the bridge passes through. */
#define LR2021_IQ_ARGUMENT (-1)
#define LR2021_IQ_IO       (-5)
#define LR2021_IQ_TX_CHECKED 1u   /* TX_BEGIN flags bit 0 (lr2021_iq_tx.h) */

typedef struct {
    uint8_t type;
    uint16_t seq, len;
    uint8_t payload[LR2021_BRIDGE_RX_DATA_HEADER + LR2021_BRIDGE_RX_MAX_BYTES];
} slot_t;

static struct {
    atomic_bool want;
    int port;
    TaskHandle_t task;
    /* PSRAM, allocated once with the task. */
    slot_t *slots;
    lr2021_bridge_parser *parser;
    uint8_t *out, *staging;
    atomic_uint head, tail;
    /* Network task. */
    int listen_fd, client_fd;
    uint32_t bound_ip;
    bool held, bye;
    int64_t bye_at;
    char peer[24];
    uint64_t sent_bytes, frames_out, client_t0;
    uint32_t requests, refused, send_failures, sessions_total;
    esp_err_t last_err;
    /* The receive setting SET_RX/SET_GAIN keep for the next RX_START. */
    lr20xx_iq_config_t cfg;
    uint32_t bw_hz, rate_hz;
    uint8_t route, boost, path_req, pair_bytes;
    lr20xx_iq_format_t iq_format;
    /* The running stream: written by the network task before the capture
       task starts, by the capture task while it runs. */
    atomic_bool streaming, stop, cap_running;
    uint32_t generation, ms;
    int64_t t0;
    uint8_t format;
    slot_t *cur;
    uint64_t cur_first, start_time;
    size_t cur_pairs;
    uint16_t seq_data, seq_rx_end;
    atomic_uint dropped, queue_high, retries;
    lr20xx_stream_result_t result;
    esp_err_t cap_err;
    /* Totals across this client's streams. */
    uint64_t pairs_total;
    uint32_t streams, stream_errors, dropped_total;
    /* TX: the upload (PSRAM, LR2021_BRIDGE_TX_CAPACITY bytes) and the burst. */
    uint8_t *tx_buf;
    lr2021_bridge_tx_begin tx;
    uint32_t tx_next;
    atomic_int tx_state;           /* 0 none, 1 uploading or uploaded, 2 transmitting */
    atomic_bool tx_running;
    int tx_dbm;
    uint16_t seq_tx_end;
    lr20xx_iq_tx_result_t tx_result;
    uint32_t tx_bursts, tx_errors;
    uint64_t tx_samples;
} s = { .listen_fd = -1, .client_fd = -1, .port = DEFAULT_PORT };

static void cfg_default(void)
{
    s.cfg = (lr20xx_iq_config_t){ .route = LR20XX_IQ_SOURCE2, .frequency_hz = DEFAULT_HZ,
        .gain = 13, .path = lr20xx_path_for_hz(DEFAULT_HZ) };
    s.bw_hz = 31250; s.rate_hz = 125000; s.route = 0; s.boost = 0; s.path_req = 2;
    s.pair_bytes = 4; s.iq_format = LR20XX_IQ16;
}

/* ---- output ring: the capture task produces, the network task sends ----- */

/* Stream data keeps one slot free so the RX_END that follows always fits. */
static slot_t *slot_begin(unsigned reserve)
{
    const unsigned h = atomic_load_explicit(&s.head, memory_order_relaxed);
    const unsigned t = atomic_load_explicit(&s.tail, memory_order_acquire);
    if (h - t + reserve >= SLOTS) return NULL;
    if (h - t + 1 > atomic_load_explicit(&s.queue_high, memory_order_relaxed))
        atomic_store_explicit(&s.queue_high, h - t + 1, memory_order_relaxed);
    return &s.slots[h & MASK];
}

static void slot_commit(void)
{
    const unsigned h = atomic_load_explicit(&s.head, memory_order_relaxed);
    atomic_store_explicit(&s.head, h + 1, memory_order_release);
    if (s.task) xTaskNotifyGive(s.task);
}

/* ---- the capture side (core 0, top priority: copy and return) ----------- */

static void flush(void)
{
    slot_t *b = s.cur;
    if (!b) return;
    s.cur = NULL;
    if (!s.cur_pairs) return;
    lr2021_bridge_rx_data d = { s.generation, s.rate_hz, s.cur_first, s.start_time,
        atomic_load(&s.dropped), (uint16_t)s.cur_pairs, s.format, 0 };
    const size_t m = lr2021_bridge_pack_samples(b->payload + LR2021_BRIDGE_RX_DATA_HEADER, s.format,
                                                s.staging, s.cur_pairs, &d.shift);
    lr2021_bridge_pack_rx_data(b->payload, &d);
    b->type = LR2021_BRIDGE_RX_DATA; b->seq = s.seq_data++;
    b->len = (uint16_t)(LR2021_BRIDGE_RX_DATA_HEADER + m);
    slot_commit();
}

/* Pairs gather in the open slot up to a frame (480 IQ16 or 960 IQ8), then
   are packed in the stream's wire format. A full ring drops whole blocks and
   counts them; the host sees the jump in first_pair. */
static bool sink(void *ctx, const uint8_t *data, size_t n, uint64_t first,
                 uint32_t rate, lr20xx_iq_format_t format)
{
    (void)ctx; (void)rate; (void)format;
    if (atomic_load(&s.stop)) return false;
    const int64_t now = esp_timer_get_time();
    if (s.ms && now - s.t0 >= (int64_t)s.ms * 1000) return false;
    const size_t size = s.pair_bytes, cap = LR2021_BRIDGE_RX_MAX_BYTES / size;
    const size_t pairs = n / size;
    if (!s.start_time && s.rate_hz)
        s.start_time = (uint64_t)now - (uint64_t)pairs * 1000000u / s.rate_hz;
    size_t i = 0;
    while (i < pairs) {
        if (s.cur && s.cur_first + s.cur_pairs != first + i) flush();
        if (!s.cur) {
            if (!(s.cur = slot_begin(1))) {
                atomic_fetch_add(&s.dropped, (unsigned)(pairs - i));
                return true;
            }
            s.cur_first = first + i; s.cur_pairs = 0;
        }
        size_t take = cap - s.cur_pairs;
        if (take > pairs - i) take = pairs - i;
        memcpy(s.staging + size * s.cur_pairs, data + size * i, size * take);
        s.cur_pairs += take; i += take;
        if (s.cur_pairs == cap) flush();
    }
    return true;
}

/* lr2021_iq's codes, which the host tools print by name. */
static int32_t iq_code(esp_err_t e)
{
    switch (e) {
    case ESP_OK: return 0;
    case ESP_ERR_INVALID_ARG: case ESP_ERR_NOT_SUPPORTED: return -1;
    case ESP_ERR_INVALID_STATE: return -2;
    case ESP_ERR_TIMEOUT: return -3;
    case ESP_ERR_INVALID_RESPONSE: case ESP_ERR_INVALID_SIZE: return -4;
    default: return -5;
    }
}

static void capture(void *arg)
{
    (void)arg;
    esp_err_t e = ESP_ERR_INVALID_STATE;
    /* The receiver that let the radio go may still be ending its own run. */
    for (int i = 0; i < 40 && !atomic_load(&s.stop); i++) {
        e = lr20xx_stream_live(&s.cfg, sink, NULL, &s.result);
        if (e != ESP_ERR_INVALID_STATE || s.result.bytes) break;
        atomic_fetch_add(&s.retries, 1);
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    flush();
    atomic_store(&s.streaming, false);
    s.cap_err = e;
    const lr20xx_stream_result_t *r = &s.result;
    /* The sink ending it (RX_STOP, BYE, the duration) or a cancel with no
       samples pending is a requested end; FIFO loss or a radio fault is not. */
    const bool asked = atomic_load(&s.stop) || r->stopped_by_sink;
    const bool failed = (e != ESP_OK && !asked) || (r->fifo_flags & 0x30);
    lr2021_bridge_rx_end end = { s.generation,
        failed ? (iq_code(r->capture_error) ? iq_code(r->capture_error) : iq_code(e)) : 0,
        iq_code(r->recovery_error),
        (uint8_t)(failed ? LR2021_BRIDGE_END_ERROR : LR2021_BRIDGE_END_REQUEST), r->fifo_flags,
        (uint16_t)r->max_fifo_level, atomic_load(&s.dropped), 0,
        r->validated_bytes / (s.pair_bytes ? s.pair_bytes : 4),
        s.start_time, (uint64_t)(r->elapsed_us > 0 ? r->elapsed_us : 0),
        (uint64_t)(r->max_service_gap_us > 0 ? r->max_service_gap_us : 0) };
    if (failed && !end.capture_error && !end.recovery_error) end.capture_error = -5;
    s.pairs_total += end.pairs; s.dropped_total += end.dropped;
    if (failed) s.stream_errors++;
    uint8_t buf[64];
    const size_t len = lr2021_bridge_pack_rx_end(buf, &end);
    /* The one slot the stream kept free; a stalled sender gets 2 s. */
    slot_t *b = NULL;
    for (int i = 0; i < 2000 && !(b = slot_begin(0)); i++) vTaskDelay(1);
    if (b) {
        b->type = LR2021_BRIDGE_RX_END; b->seq = s.seq_rx_end++; b->len = (uint16_t)len;
        memcpy(b->payload, buf, len);
        slot_commit();
    }
    ESP_LOGI(TAG, "stream %" PRIu32 " ended: %s, %" PRIu64 " pairs, dropped %" PRIu32 ", fifo 0x%02x",
             s.generation, esp_err_to_name(e), (uint64_t)end.pairs, end.dropped, r->fifo_flags);
    atomic_store(&s.cap_running, false);
    if (s.task) xTaskNotifyGive(s.task);
    vTaskDelete(NULL);
}

/* ---- network helpers ----------------------------------------------------- */

/* The wired port when it has an address, else Wi-Fi (ls_cast.c wifi_ip()). */
static uint32_t pick_ip(void)
{
    static const char *const keys[] = {"ETH_DEF", "WIFI_STA_DEF"};
    for (int i = 0; i < 2; i++) {
        esp_netif_t *nif = esp_netif_get_handle_from_ifkey(keys[i]);
        esp_netif_ip_info_t ip = {0};
        if (nif && esp_netif_is_netif_up(nif) && esp_netif_get_ip_info(nif, &ip) == ESP_OK && ip.ip.addr)
            return ip.ip.addr;
    }
    return 0;
}

static int tcp_listen(uint32_t ip, int port)
{
    if (!ip) return -1;               /* no address yet: lwIP may not be up */
    const int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd < 0) return -1;
    const int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(port), .sin_addr.s_addr = ip};
    if (bind(fd, (struct sockaddr *)&a, sizeof(a)) || listen(fd, 1)) { close(fd); return -1; }
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
    return fd;
}

static bool send_all(const uint8_t *p, size_t n)
{
    if (s.client_fd < 0) return false;
    while (n) {
        const int w = send(s.client_fd, p, n, 0);
        if (w <= 0) { s.send_failures++; return false; }
        p += w; n -= (size_t)w; s.sent_bytes += (size_t)w;
    }
    return true;
}

static bool send_frame(uint8_t type, uint16_t seq, const uint8_t *payload, size_t n)
{
    uint8_t buf[REQ_FRAME];
    const size_t len = lr2021_bridge_encode(buf, sizeof(buf), type, seq, payload, n);
    return len && send_all(buf, len);
}

static void reply(uint8_t type, uint16_t seq, int32_t status, const uint8_t *extra, size_t n)
{
    uint8_t p[96];
    lr2021_bridge_put32(p, (uint32_t)status);
    if (n) memcpy(p + 4, extra, n);
    send_frame((uint8_t)(type | LR2021_BRIDGE_RESPONSE), seq, p, 4 + n);
    if (status) s.refused++;
}

static void reply_ack(uint8_t type, uint16_t seq, int32_t status)
{
    const lr2021_bridge_rx_ack a = { status, 0, s.rate_hz };
    uint8_t q[16];
    lr2021_bridge_pack_rx_ack(q, &a);
    send_frame((uint8_t)(type | LR2021_BRIDGE_RESPONSE), seq, q, 10);
    if (status) s.refused++;
}

/* Sends what the ring holds, a few frames per send(). */
static bool pump(void)
{
    unsigned t = atomic_load_explicit(&s.tail, memory_order_relaxed);
    const unsigned h = atomic_load_explicit(&s.head, memory_order_acquire);
    if (h == t) return false;
    size_t used = 0;
    unsigned k = 0;
    for (; k < BATCH_FRAMES && t + k != h; k++) {
        const slot_t *b = &s.slots[(t + k) & MASK];
        const size_t len = lr2021_bridge_encode(s.out + used, BATCH_FRAMES * LR2021_BRIDGE_MAX_FRAME - used,
                                                b->type, b->seq, b->payload, b->len);
        if (!len) break;
        used += len;
    }
    if (!k) { atomic_store_explicit(&s.tail, t + 1, memory_order_release); return true; }
    const bool ok = send_all(s.out, used);
    s.frames_out += k;
    atomic_store_explicit(&s.tail, t + k, memory_order_release);
    return ok;
}

/* ---- transmit (on the network task, which holds the radio lease) --------- */

/* SetTxParams half-dB units to whole dBm, rounded down (never more than
   asked), then clamped to what the LF PA takes. */
static int tx_dbm(int8_t half_db)
{
    int d = half_db >= 0 ? half_db / 2 : -((-half_db + 1) / 2);
    if (d < LR20XX_TX_POWER_MIN_DBM) d = LR20XX_TX_POWER_MIN_DBM;
    if (d > LR20XX_TX_POWER_MAX_DBM) d = LR20XX_TX_POWER_MAX_DBM;
    return d;
}

/* lr2021-sdr's "untested" bits: what lies outside the bench-measured
   envelope (it is still sent, unless the host asked for TX_CHECKED). */
static uint32_t tx_untested(const lr2021_bridge_tx_begin *b, int dbm, const uint8_t *iq)
{
    uint32_t u = 0;
    const uint32_t r = b->rate_hz;
    if (r != 4800 && r != 9600 && r != 19200 && r != 38400 && r != 76800 && r != 125000) u |= 1u;
    for (uint32_t i = 0; i + 1 < b->bytes; i += 2) {
        const int si = (int8_t)iq[i], sq = (int8_t)iq[i + 1];
        if (si * si + sq * sq > 56 * 56) { u |= 2u; break; }
    }
    if (r && (uint64_t)b->bytes / 2 * b->repeats * 1000000u / r > 900000u) u |= 4u;
    if (b->frequency_hz < 150000000u || b->frequency_hz > 960000000u) u |= 8u;
    if (dbm > 10) u |= 16u;
    if (b->repeats > 16) u |= 64u;
    return u;
}

static int32_t tx_code(esp_err_t e)
{
    return e == ESP_ERR_INVALID_ARG ? LR2021_BRIDGE_ERANGE : e == ESP_ERR_INVALID_STATE ? -2 :
           e == ESP_OK ? 0 : e == ESP_ERR_TIMEOUT ? -3 : e == ESP_FAIL ? -4 : -5;
}


static void tx_run(void)
{
    const lr2021_bridge_tx_begin *b = &s.tx;
    lr20xx_iq_tx_result_t *r = &s.tx_result;
    const uint32_t untested = tx_untested(b, s.tx_dbm, s.tx_buf);
    lr20xx_iq_tx(s.tx_buf, b->bytes, b->rate_hz, b->repeats, b->frequency_hz, s.tx_dbm,
                 (b->flags & LR2021_IQ_TX_CHECKED) ? LR20XX_TX_LIMITS_MEASURED : LR20XX_TX_LIMITS_HARDWARE, r);
    const lr2021_bridge_tx_end end = { tx_code(r->error), iq_code(r->stop_error), iq_code(r->recovery_error),
        r->tx_flags, r->final_level, r->min_level, r->irq, r->samples,
        (uint64_t)(r->started_us > 0 ? r->started_us : 0), (uint64_t)(r->elapsed_us > 0 ? r->elapsed_us : 0),
        (uint64_t)(r->max_poll_gap_us > 0 ? r->max_poll_gap_us : 0), untested };
    s.tx_bursts++; s.tx_samples += r->samples;
    if (r->error != ESP_OK) s.tx_errors++;
    ESP_LOGI(TAG, "burst %" PRIu32 " Hz %d dBm %" PRIu32 " S/s x%u: %s%s%s, %" PRIu32 " samples in %" PRId64 " us",
             b->frequency_hz, s.tx_dbm, b->rate_hz, b->repeats, esp_err_to_name(r->error),
             r->reason ? ", " : "", r->reason ? r->reason : "", r->samples, r->elapsed_us);
    /* The upload stays valid: TX_COMMIT again sends it again. */
    atomic_store(&s.tx_state, 1);
    atomic_store(&s.tx_running, false);
    uint8_t buf[64];
    send_frame(LR2021_BRIDGE_TX_END, s.seq_tx_end++, buf, lr2021_bridge_pack_tx_end(buf, &end));
}

static void tx_begin(const lr2021_bridge_frame *f)
{
    lr2021_bridge_tx_begin b;
    int32_t st = 0;
    if (lr2021_bridge_unpack_tx_begin(f->payload, f->length, &b)) st = LR2021_BRIDGE_ELENGTH;
    else if (atomic_load(&s.tx_state) == 2) st = LR2021_BRIDGE_EBUSY;
    else if (b.bytes < 2 || (b.bytes & 1u) || b.bytes > LR2021_BRIDGE_TX_CAPACITY || !b.repeats || b.pa > 2)
        st = LR2021_BRIDGE_ERANGE;
    /* This board's only transmitter is the LF PA (the HF path feeds a
       2.4 GHz module a high power would damage). Timed starts are not
       offered. The ROM counts a burst's samples in 16 bits. */
    else if (b.pa == 1 || b.start_time) st = LR2021_BRIDGE_EUNSUPPORTED;
    else if (b.frequency_hz < LR20XX_TX_UNLOCKED_MIN_HZ || b.frequency_hz >= LR20XX_TX_FREQ_LIMIT_HZ ||
             b.bytes / 2u * b.repeats > 32767u || !b.rate_hz || b.rate_hz > 1000000u)
        st = LR2021_BRIDGE_ERANGE;
    if (!st) { s.tx = b; s.tx_next = 0; s.tx_dbm = tx_dbm(b.power_half_db); atomic_store(&s.tx_state, 1); }
    else if (st != LR2021_BRIDGE_EBUSY) atomic_store(&s.tx_state, 0);
    uint8_t x[4] = {0};
    reply(f->type, f->sequence, st, x, 4);
}

static void tx_data(const lr2021_bridge_frame *f)
{
    const uint8_t *p = f->payload;
    const size_t n = f->length;
    int32_t st = 0;
    const uint32_t off = n >= 4 ? lr2021_bridge_get32(p) : 0;
    const size_t m = n >= 4 ? n - 4 : 0;
    if (atomic_load(&s.tx_state) != 1) st = LR2021_BRIDGE_ESTATE;
    else if (n < 6 || (m & 1u) || m > LR2021_BRIDGE_TX_CHUNK) st = LR2021_BRIDGE_ELENGTH;
    else if (off != s.tx_next || m > s.tx.bytes - s.tx_next) st = LR2021_BRIDGE_ERANGE;
    if (!st) { memcpy(s.tx_buf + off, p + 4, m); s.tx_next += (uint32_t)m; }
    uint8_t x[4];
    lr2021_bridge_put32(x, s.tx_next);
    reply(f->type, f->sequence, st, x, 4);
}

static void tx_commit(uint16_t seq)
{
    int32_t st = 0;
    if (atomic_load(&s.tx_state) != 1 || s.tx_next != s.tx.bytes) st = LR2021_BRIDGE_ESTATE;
    else if (lr2021_bridge_crc32(0, s.tx_buf, s.tx.bytes) != s.tx.crc32) st = LR2021_BRIDGE_ECRC;
    else if (atomic_load(&s.cap_running) || atomic_load(&s.tx_running)) st = LR2021_BRIDGE_EBUSY;
    if (st) {
        if (st != LR2021_BRIDGE_EBUSY) atomic_store(&s.tx_state, 0);
        reply(LR2021_BRIDGE_TX_COMMIT, seq, st, NULL, 0);
        return;
    }
    atomic_store(&s.tx_state, 2);
    atomic_store(&s.tx_running, true);
    reply(LR2021_BRIDGE_TX_COMMIT, seq, 0, NULL, 0);
    /* What an earlier stream left in the ring (its RX_END) goes first. */
    for (int i = 0; i < (int)SLOTS && s.client_fd >= 0 && pump(); i++) {}
    /* lrtx raises this task to 18 while it refills the FIFO. */
    tx_run();
}

/* ---- radio ownership ----------------------------------------------------- */

static void stream_stop(void)
{
    if (!atomic_load(&s.cap_running)) return;
    atomic_store(&s.stop, true);
    /* The sink alone cannot stop a run that gets no samples. */
    if (atomic_load(&s.streaming)) lr20xx_stream_live_cancel();
}

static void stream_join(void)
{
    stream_stop();
    for (int i = 0; i < 300 && atomic_load(&s.cap_running); i++) vTaskDelay(pdMS_TO_TICKS(10));
    if (atomic_load(&s.cap_running)) ESP_LOGW(TAG, "capture task still running after 3 s");
}

static esp_err_t radio_take(void)
{
    if (ls_lora_chip() != LS_LORA_CHIP_LR20XX) return ESP_ERR_NOT_SUPPORTED;
    if (ls_field_owned() || ls_lora_scanning()) return ESP_ERR_INVALID_STATE;
    /* A foreground hold, as lrtcp takes it: MeshCore and the background
       receivers let go within a pass or two and take it back after. */
    if (!s.held) { ls_mesh_radio_hold(true); s.held = true; }
    for (int i = 0; i < 40 && !ls_mesh_radio_held(); i++) {
        ls_mesh_radio_hold(true);
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    return ls_mesh_radio_held() ? ESP_OK : ESP_ERR_TIMEOUT;
}

static void radio_give(void)
{
    stream_join();
    atomic_store(&s.tx_state, 0);
    if (s.held) { ls_mesh_radio_hold(false); s.held = false; }
}

static void client_close(const char *why)
{
    radio_give();
    if (s.client_fd >= 0) {
        ESP_LOGI(TAG, "%s disconnected (%s): %" PRIu64 " bytes sent", s.peer, why, s.sent_bytes);
        close(s.client_fd);
        s.client_fd = -1;
    }
    atomic_store(&s.head, 0); atomic_store(&s.tail, 0);
    s.bye = false;
}

/* ---- requests ------------------------------------------------------------ */

static int32_t set_rx(const lr2021_bridge_rx *m)
{
    lr20xx_iq_config_t c = { .frequency_hz = m->frequency_hz, .gain = m->gain_step };
    uint32_t bw = s.bw_hz;
    if (m->gain_step > 13 || m->boost > 7 || m->path > 2) return LR2021_IQ_ARGUMENT;
    if (m->frequency_hz < LR20XX_FREQ_MIN_HZ || m->frequency_hz > LR20XX_FREQ_MAX_HZ) return LR2021_IQ_ARGUMENT;
    switch (m->route) {
    case 0:
        /* Source 2 through lr20xx_stream_live is LoRa BW 31.25k: 125k pairs. */
        if (m->bandwidth_hz != 31250) return LR2021_IQ_ARGUMENT;
        c.route = LR20XX_IQ_SOURCE2; bw = m->bandwidth_hz;
        break;
    case 1: c.route = LR20XX_IQ_SOURCE0_576; c.code = 0x11; break;
    case 2: c.route = LR20XX_IQ_SOURCE1; c.code = m->input_code; break;
    default: return LR2021_BRIDGE_EUNSUPPORTED;   /* source 6 */
    }
    c.path = m->path == 2 ? lr20xx_path_for_hz(m->frequency_hz) : (lr20xx_rx_path_t)m->path;
    uint8_t route_bytes[11];
    uint32_t rate = 0;
    lr20xx_iq_format_t fmt;
    if (!lr20xx_iq_route_build(c.route, c.code, 125000, route_bytes, &rate, &fmt) || !rate)
        return LR2021_IQ_ARGUMENT;
    /* Raw routes stream at the input code's own rate; a host that names
       another one is told the real one in the ack. */
    s.cfg = c; s.bw_hz = bw; s.route = m->route; s.boost = m->boost; s.path_req = m->path;
    s.rate_hz = rate; s.iq_format = fmt; s.pair_bytes = fmt == LR20XX_IQ8 ? 2 : 4;
    return 0;
}

static void rx_start(uint16_t seq, const uint8_t *p, size_t n)
{
    if (n != 6 && n != 7) { reply(LR2021_BRIDGE_RX_START, seq, LR2021_BRIDGE_ELENGTH, NULL, 0); return; }
    const unsigned cap = lr2021_bridge_get16(p);
    const uint32_t ms = lr2021_bridge_get32(p + 2);
    uint8_t format = n == 7 ? p[6] : LR2021_BRIDGE_CS16;
    if ((cap != 256 && cap != 1024) || ms > 60000 || format > LR2021_BRIDGE_CS12) {
        reply(LR2021_BRIDGE_RX_START, seq, LR2021_IQ_ARGUMENT, NULL, 0); return;
    }
    if (atomic_load(&s.cap_running) || atomic_load(&s.tx_running)) {
        reply(LR2021_BRIDGE_RX_START, seq, LR2021_BRIDGE_EBUSY, NULL, 0); return;
    }
    /* Two-byte routes travel as the radio delivers them. The FIFO is always
       the extended 1024 bytes: the live session needs it. */
    if (s.iq_format == LR20XX_IQ8) format = LR2021_BRIDGE_IQ8;
    s.generation++;
    s.ms = ms; s.format = format; s.cur = NULL; s.cur_pairs = 0; s.start_time = 0;
    atomic_store(&s.dropped, 0); atomic_store(&s.stop, false);
    memset(&s.result, 0, sizeof(s.result));
    s.cap_err = ESP_OK;
    uint8_t ack[8];
    lr2021_bridge_put32(ack, s.generation); lr2021_bridge_put32(ack + 4, s.rate_hz);
    reply(LR2021_BRIDGE_RX_START, seq, 0, ack, 8);
    s.t0 = esp_timer_get_time();
    atomic_store(&s.streaming, true);
    atomic_store(&s.cap_running, true);
    s.streams++;
    /* Where FM's and lrtcp's narrow capture runs: core 0 at the top
       priority, an internal-RAM stack (the live session's rule). */
    if (xTaskCreatePinnedToCore(capture, "lrb_iq_rx", 4096, NULL, configMAX_PRIORITIES - 1, NULL, 0) != pdPASS) {
        atomic_store(&s.streaming, false); atomic_store(&s.cap_running, false);
        s.cap_err = ESP_ERR_NO_MEM; s.stream_errors++;
        const lr2021_bridge_rx_end end = { s.generation, LR2021_IQ_IO, 0, LR2021_BRIDGE_END_ERROR };
        uint8_t buf[64];
        send_frame(LR2021_BRIDGE_RX_END, s.seq_rx_end++, buf, lr2021_bridge_pack_rx_end(buf, &end));
    }
}

static void request(void *ctx, const lr2021_bridge_frame *f)
{
    (void)ctx;
    const uint8_t *p = f->payload;
    const size_t n = f->length;
    uint8_t x[8];
    s.requests++;
    switch (f->type) {
    case LR2021_BRIDGE_HELLO: {
        lr2021_bridge_hello h = { 0, LR2021_BRIDGE_VERSION,
            LR2021_BRIDGE_CAP_RX | LR2021_BRIDGE_CAP_CS12 | LR2021_BRIDGE_CAP_RAW_ROUTES |
            LR2021_BRIDGE_CAP_TX | LR2021_BRIDGE_CAP_TX_CHECKED,
            1, 24, LR2021_BRIDGE_MAX_PAYLOAD, 1000000, LR2021_BRIDGE_TX_CAPACITY, {0}, {0} };
        snprintf(h.name, sizeof(h.name), "LakeShark %s", esp_app_get_description()->version);
        snprintf(h.id, sizeof(h.id), "%s", "T-Display-P4 LR2021");
        uint8_t buf[96];
        send_frame(LR2021_BRIDGE_HELLO | LR2021_BRIDGE_RESPONSE, f->sequence, buf, lr2021_bridge_pack_hello(buf, &h));
        break;
    }
    case LR2021_BRIDGE_GET_TIME:
        lr2021_bridge_put64(x, (uint64_t)esp_timer_get_time());
        reply(f->type, f->sequence, 0, x, 8);
        break;
    case LR2021_BRIDGE_SET_RX: {
        lr2021_bridge_rx m;
        if (lr2021_bridge_unpack_rx(p, n, &m)) { reply(f->type, f->sequence, LR2021_BRIDGE_ELENGTH, NULL, 0); break; }
        reply_ack(f->type, f->sequence, atomic_load(&s.cap_running) ? LR2021_BRIDGE_EBUSY : set_rx(&m));
        break;
    }
    case LR2021_BRIDGE_SET_GAIN:
        if (n != 2) { reply(f->type, f->sequence, LR2021_BRIDGE_ELENGTH, NULL, 0); break; }
        if (p[0] > 13 || p[1] > 7) { reply(f->type, f->sequence, LR2021_IQ_ARGUMENT, NULL, 0); break; }
        /* lr20xx_stream_live has no live gain hook: the host stops, sets
           it and restarts, as it does for a boost change upstream. */
        if (atomic_load(&s.cap_running)) { reply(f->type, f->sequence, LR2021_BRIDGE_EBUSY, NULL, 0); break; }
        s.cfg.gain = p[0]; s.boost = p[1];
        reply_ack(f->type, f->sequence, 0);
        break;
    case LR2021_BRIDGE_RX_START: rx_start(f->sequence, p, n); break;
    case LR2021_BRIDGE_RX_STOP:
        stream_stop();
        reply(f->type, f->sequence, 0, NULL, 0);
        break;
    case LR2021_BRIDGE_BYE:
        stream_stop();
        reply(f->type, f->sequence, 0, NULL, 0);
        s.bye = true; s.bye_at = esp_timer_get_time();
        break;
    case LR2021_BRIDGE_TX_BEGIN: tx_begin(f); break;
    case LR2021_BRIDGE_TX_DATA: tx_data(f); break;
    case LR2021_BRIDGE_TX_COMMIT: tx_commit(f->sequence); break;
    case LR2021_BRIDGE_GET_GAIN:
        reply(f->type, f->sequence, LR2021_BRIDGE_EUNSUPPORTED, NULL, 0);
        break;
    default:
        if (!(f->type & LR2021_BRIDGE_RESPONSE)) reply(f->type, f->sequence, LR2021_BRIDGE_EUNKNOWN, NULL, 0);
        break;
    }
}

static void client_open(int fd, const struct sockaddr_in *from)
{
    s.client_fd = fd;
    inet_ntoa_r(from->sin_addr, s.peer, sizeof(s.peer));
    const struct timeval tv = {.tv_sec = 2};
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    const int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    /* A client that vanishes is noticed in ~11 s and lets the radio go. */
    const int idle = 5, intvl = 2, cnt = 3;
    setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof(one));
    setsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE, &idle, sizeof(idle));
    setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, &intvl, sizeof(intvl));
    setsockopt(fd, IPPROTO_TCP, TCP_KEEPCNT, &cnt, sizeof(cnt));
    lr2021_bridge_parser_init(s.parser);
    atomic_store(&s.head, 0); atomic_store(&s.tail, 0); atomic_store(&s.queue_high, 0);
    atomic_store(&s.retries, 0);
    s.sent_bytes = s.frames_out = 0; s.client_t0 = esp_timer_get_time();
    s.requests = s.refused = s.send_failures = 0;
    s.pairs_total = 0; s.streams = s.stream_errors = s.dropped_total = 0;
    s.seq_data = s.seq_rx_end = s.seq_tx_end = 0; s.bye = false;
    atomic_store(&s.tx_state, 0); s.tx_next = 0;
    s.tx_bursts = s.tx_errors = 0; s.tx_samples = 0;
    s.sessions_total++;
    cfg_default();
    s.last_err = radio_take();
    if (s.last_err != ESP_OK) {
        ESP_LOGW(TAG, "%s refused: LR2021 %s", s.peer, esp_err_to_name(s.last_err));
        client_close("radio busy");
        return;
    }
    ESP_LOGI(TAG, "%s connected", s.peer);
}

static void server_task(void *arg)
{
    (void)arg;
    int64_t retry_at = 0;
    uint8_t rx[512];
    for (;;) {
        if (!atomic_load(&s.want)) {
            client_close("server off");
            if (s.listen_fd >= 0) { close(s.listen_fd); s.listen_fd = -1; }
            vTaskDelay(pdMS_TO_TICKS(200));
            continue;
        }
        const int64_t now = esp_timer_get_time();
        if (s.listen_fd >= 0 && s.client_fd < 0 && now >= retry_at) {
            /* The wired port came up (or went away): listen where it says. */
            retry_at = now + 2000000;
            if (pick_ip() != s.bound_ip) { close(s.listen_fd); s.listen_fd = -1; retry_at = 0; }
        }
        if (s.listen_fd < 0) {
            if (now >= retry_at) {
                s.bound_ip = pick_ip();
                s.listen_fd = tcp_listen(s.bound_ip, s.port);
                retry_at = now + 2000000;
                if (s.listen_fd >= 0) {
                    char ip[16];
                    esp_ip4addr_ntoa((const esp_ip4_addr_t *)&s.bound_ip, ip, sizeof(ip));
                    ESP_LOGI(TAG, "listening on %s:%d", ip, s.port);
                }
            }
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }
        if (s.client_fd < 0) {
            struct sockaddr_in from; socklen_t fl = sizeof(from);
            const int fd = accept(s.listen_fd, (struct sockaddr *)&from, &fl);
            if (fd >= 0) client_open(fd, &from);
            else vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }
        bool busy = false;
        const int r = recv(s.client_fd, rx, sizeof(rx), MSG_DONTWAIT);
        if (r == 0 || (r < 0 && errno != EAGAIN && errno != EWOULDBLOCK)) { client_close("client closed"); continue; }
        if (r > 0) { lr2021_bridge_parse(s.parser, rx, (size_t)r, request, NULL); busy = true; }
        if (s.client_fd < 0) continue;
        /* A duration that ends with no samples arriving. */
        if (s.ms && atomic_load(&s.streaming) && now - s.t0 > (int64_t)s.ms * 1000 + 300000) stream_stop();
        for (int k = 0; k < 4 && s.client_fd >= 0; k++) {
            if (!pump()) break;
            busy = true;
        }
        if (s.client_fd >= 0 && s.send_failures) { client_close("send failed"); continue; }
        if (s.bye && ((!atomic_load(&s.cap_running) && !atomic_load(&s.tx_running) &&
                       atomic_load(&s.head) == atomic_load(&s.tail)) || now - s.bye_at > 1000000)) {
            client_close("bye");
            continue;
        }
        if (!busy) ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(2));
    }
}

static bool ensure_started(void)
{
    if (s.task) return true;
    const uint32_t ps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    s.slots = heap_caps_calloc(SLOTS, sizeof(slot_t), ps);
    s.parser = heap_caps_calloc(1, sizeof(*s.parser), ps);
    s.out = heap_caps_malloc(BATCH_FRAMES * LR2021_BRIDGE_MAX_FRAME, ps);
    s.staging = heap_caps_malloc(LR2021_BRIDGE_RX_MAX_BYTES, ps);
    s.tx_buf = heap_caps_malloc(LR2021_BRIDGE_TX_CAPACITY, ps);
    /* The socket's task on core 1, under the capture task's priority and
       on the other core from it. */
    if (!s.slots || !s.parser || !s.out || !s.staging || !s.tx_buf ||
        /* Stack in PSRAM: no flash writes here (settings go through ls_nvs_run
           from the console), ~1 KB of 5 used; internal RAM is the Ethernet
           ring's. The capture task (lrb_iq_rx) stays internal for its timing. */
        xTaskCreatePinnedToCoreWithCaps(server_task, "lrbridge", 5120, NULL, 5, &s.task, 1,
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        heap_caps_free(s.slots); heap_caps_free(s.parser); heap_caps_free(s.out); heap_caps_free(s.staging);
        heap_caps_free(s.tx_buf);
        s.slots = NULL; s.parser = NULL; s.out = s.staging = s.tx_buf = NULL; s.task = NULL;
        return false;
    }
    return true;
}

/* 'lrbridge on|off' and the port outlast a reboot. */
static esp_err_t store(void *unused)
{
    (void)unused;
    nvs_handle_t h;
    esp_err_t e = nvs_open("lrbridge", NVS_READWRITE, &h);
    if (e != ESP_OK) return e;
    e = nvs_set_u8(h, "on", atomic_load(&s.want));
    if (e == ESP_OK) e = nvs_set_u16(h, "port", (uint16_t)s.port);
    if (e == ESP_OK) e = nvs_commit(h);
    nvs_close(h);
    return e;
}

void ls_lr_bridge_start(void)
{
    nvs_handle_t h;
    uint8_t on = 0;
    uint16_t port = DEFAULT_PORT;
    if (nvs_open("lrbridge", NVS_READONLY, &h) == ESP_OK) {
        nvs_get_u8(h, "on", &on);
        nvs_get_u16(h, "port", &port);
        nvs_close(h);
    }
    s.port = port ? port : DEFAULT_PORT;
    if (!on) return;
    if (!ensure_started()) { ESP_LOGE(TAG, "no memory for the server"); return; }
    atomic_store(&s.want, true);
    ESP_LOGI(TAG, "on at boot, port %d", s.port);
}

int ls_lr_bridge_command(int argc, char **argv)
{
    if (argc >= 2 && !strcmp(argv[1], "on")) {
        if (argc >= 3) {
            const int p = atoi(argv[2]);
            if (p < 1 || p > 65535) { puts("lrbridge on [port]"); return 1; }
            if (s.listen_fd < 0 || p == s.port) s.port = p;
            else { puts("lrbridge: 'lrbridge off' before changing the port"); return 1; }
        }
        if (!ensure_started()) { puts("lrbridge: no memory for the server"); return 1; }
        atomic_store(&s.want, true);
        const esp_err_t se = ls_nvs_run(store, NULL, 0);
        if (se != ESP_OK) printf("lrbridge: not saved (%s)\n", esp_err_to_name(se));
        printf("lrbridge: on, port %d (lr2021-sdr bridge; any client that can reach it can tune it)\n", s.port);
        return 0;
    }
    if (argc >= 2 && !strcmp(argv[1], "off")) {
        atomic_store(&s.want, false);
        ls_nvs_run(store, NULL, 0);
        puts("lrbridge: off");
        return 0;
    }
    if (argc >= 2 && strcmp(argv[1], "status")) { puts("lrbridge [on [port]|off|status]"); return 1; }
    char ip[16] = "-";
    if (s.listen_fd >= 0) esp_ip4addr_ntoa((const esp_ip4_addr_t *)&s.bound_ip, ip, sizeof(ip));
    printf("lrbridge: %s listening=%s:%d client=%s sessions=%" PRIu32 " last=%s\n",
           atomic_load(&s.want) ? "on" : "off", ip, s.port, s.client_fd >= 0 ? s.peer : "none",
           s.sessions_total, esp_err_to_name(s.last_err));
    const char *routes[] = {"source2", "source0", "source1"};
    printf("lrbridge: hz=%" PRIu32 " route=%s bw=%" PRIu32 " rate=%" PRIu32 " gain=%u path=%s format=%s\n",
           s.cfg.frequency_hz, s.route < 3 ? routes[s.route] : "?", s.bw_hz, s.rate_hz, s.cfg.gain,
           s.cfg.path == LR20XX_PATH_HF ? "HF" : "LF",
           s.format == LR2021_BRIDGE_CS12 ? "CS12" : s.format == LR2021_BRIDGE_IQ8 ? "IQ8" : "CS16");
    const double secs = s.client_fd >= 0 ? (esp_timer_get_time() - (int64_t)s.client_t0) / 1e6 : 0;
    printf("lrbridge: streaming=%s gen=%" PRIu32 " streams=%" PRIu32 " errors=%" PRIu32 " retries=%u "
           "pairs=%" PRIu64 " dropped=%" PRIu32 "+%u\n",
           atomic_load(&s.streaming) ? "yes" : "no", s.generation, s.streams, s.stream_errors,
           atomic_load(&s.retries), s.pairs_total, s.dropped_total, atomic_load(&s.dropped));
    const unsigned qh = atomic_load(&s.head), qt = atomic_load(&s.tail);
    printf("lrbridge: sent=%" PRIu64 " B (%.0f B/s) frames=%" PRIu64 " queue=%u/%u high=%u "
           "requests=%" PRIu32 " refused=%" PRIu32 " send_fail=%" PRIu32 "\n",
           s.sent_bytes, secs > 0 ? s.sent_bytes / secs : 0.0, s.frames_out, qh - qt, SLOTS,
           atomic_load(&s.queue_high), s.requests, s.refused, s.send_failures);
    const lr20xx_iq_tx_result_t *t = &s.tx_result;
    printf("lrbridge: tx state=%d bursts=%" PRIu32 " errors=%" PRIu32 " samples=%" PRIu64 " last %s%s%s "
           "hz=%" PRIu32 " dbm=%d rate=%" PRIu32 " elapsed=%" PRId64 " us min_level=%u gap=%" PRId64 " us\n",
           atomic_load(&s.tx_state), s.tx_bursts, s.tx_errors, s.tx_samples, esp_err_to_name(t->error),
           t->reason ? " " : "", t->reason ? t->reason : "", s.tx.frequency_hz, s.tx_dbm, s.tx.rate_hz,
           t->elapsed_us, t->min_level, t->max_poll_gap_us);
    const lr20xx_stream_result_t *r = &s.result;
    printf("lrbridge: last run %s bytes=%" PRIu64 " fifo=0x%02x max_level=%" PRIu32 " max_gap=%" PRId64
           " us overflows=%" PRIu32 " rec=%s\n", esp_err_to_name(s.cap_err), r->bytes, r->fifo_flags,
           r->max_fifo_level, r->max_service_gap_us, r->overflows, esp_err_to_name(r->recovery_error));
    /* Where a live run's time went, for the raw routes' FIFO budget (1024 B:
       889 us at 576k IQ8): the drain and its steps, and the sleeps' wakes. */
    printf("lrbridge: last run drain max=%" PRId64 " us (level %" PRId64 " read %" PRId64 " busy %" PRId64
           " publish %" PRId64 " agc %" PRId64 ") drain_gap=%" PRId64 " us polls=%" PRIu32 "\n",
           r->max_drain_us, r->max_level_us, r->max_read_us, r->max_busy_us, r->max_publish_us,
           r->max_agc_us, r->max_drain_gap_us, r->polls);
    printf("lrbridge: last run wakes=%" PRIu32 " late max=%" PRId64 " us (timer %" PRId64 " resume %" PRId64
           ", while '%s' ran; %" PRIu32 " resumes over 250 us) level at wake max=%" PRIu32 " B\n",
           r->wakes, r->max_wake_latency_us, r->max_wake_isr_lateness_us, r->max_wake_resume_us,
           r->max_wake_holder[0] ? r->max_wake_holder : "-", r->late_resumes, r->max_wake_fifo_level);
    return 0;
}
#else
void ls_lr_bridge_start(void) {}
int ls_lr_bridge_command(int argc, char **argv)
{
    (void)argc; (void)argv;
    puts("lrbridge: requires CONFIG_LS_LR_BRIDGE");
    return 1;
}
#endif
