#include "sdkconfig.h"
#include "rtltcp_server.h"
#include "rtltcp_core.h"

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_wifi.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"
#include "lwip/inet.h"
#include "lwip/netif.h"
#include "lwip/sockets.h"
#include "lr_wf_session.h"
#include "ls_lora.h"
#include "ls_mesh.h"
#include "radio_endpoint.h"
#include "../ls_field.h"
#include "../ls_radio_borrow.h"

void ble_link_receiver(bool *running, bool *scanning, bool *failed);
bool ble_link_is_connected(void);
void ble_link_stop(void);
esp_err_t ble_link_start(void);

static const char *TAG = "rtltcp";

#define DEFAULT_PORT   1234u
#define LR_DEFAULT_HZ  433920000u
#define RTL_DEFAULT_HZ 100000000u
#define RTL_DEFAULT_RATE 2048000u
#define RING_BYTES     (256u * 1024u)
#define CHUNK_BYTES    8192u
#define SEND_MIN_BYTES 8192u
#define SEND_MAX_WAIT_US 30000
#define RTL_READ_BYTES 16384u
#define OUT_BYTES      53000u
#define GAIN_STEPS_MAX 64

static struct {
    atomic_bool want, ready;
    bool ps_held, ble_paused;
    wifi_ps_type_t ps_was;
    atomic_uint gaps, lost_pending;
    TaskHandle_t task;
    rtltcp_ring_t ring;
    uint8_t *ring_mem, *in_buf, *out_buf;
    int listen_fd, client_fd;
    uint16_t port;
    bool next_rtl, picked, rtl, streaming, held;   /* picked: the source was chosen by hand */
    rtltcp_request_t req;
    rtltcp_parser_t parser;
    rtltcp_level_t level;
    rtltcp_resampler_t rs;
    ls_radio_session_t *session;
    uint32_t lr_hz, rtl_hz;
    int gains[GAIN_STEPS_MAX];
    int gain_count;
    char peer[24], last_peer[24], note[48];
    int64_t t0_us, rate_us, fill_since_us;
    uint64_t sent, rate_sent, seen_lost, epoch, dropped;
    uint32_t peer_ip;
    uint32_t bps, refused_clients, commands;
} s = { .listen_fd = -1, .client_fd = -1, .port = DEFAULT_PORT,
        .lr_hz = LR_DEFAULT_HZ, .rtl_hz = RTL_DEFAULT_HZ };

EXT_RAM_BSS_ATTR static rtltcp_watch_t s_watch;
static atomic_uint s_only;          /* IPv4 address let in, 0 for anyone */

static const char *lora_name(void) { return lr_wf_sx() ? "SX1262" : "LR2021"; }
static uint32_t now_s(void) { return (uint32_t)(esp_timer_get_time() / 1000000); }

static void say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

static void say(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s.note, sizeof(s.note), fmt, ap);
    va_end(ap);
    ESP_LOGI(TAG, "%s", s.note);
}

static void consume(void *ctx, const uint8_t *data, size_t bytes, bool spare)
{
    (void)ctx;
    (void)spare;
    if (!data || !bytes) { atomic_fetch_add(&s.gaps, 1); return; }
    uint8_t u8[512];
    const int16_t *iq = (const int16_t *)data;
    size_t samples = bytes / 2;
    const int64_t now = esp_timer_get_time();
    while (samples) {
        const size_t n = samples < sizeof(u8) ? samples : sizeof(u8);
        rtltcp_iq16_to_u8(&s.level, now, iq, n, u8);
        if (!rtltcp_ring_write(&s.ring, u8, (uint32_t)n))
            atomic_fetch_add(&s.lost_pending, (uint32_t)n * s.req.rate_hz / RTLTCP_LR_RATE_HZ);
        iq += n;
        samples -= n;
    }
}

static void ip_text(char *out, size_t n, uint32_t a)
{
    snprintf(out, n, "%u.%u.%u.%u", (unsigned)(a & 255u), (unsigned)((a >> 8) & 255u),
             (unsigned)((a >> 16) & 255u), (unsigned)(a >> 24));
}

static bool board_ip(char *out, size_t n)
{
    const struct netif *nif = netif_default;
    const uint32_t a = nif && netif_is_up(nif) ? ip4_addr_get_u32(netif_ip4_addr(nif)) : 0;
    if (!a) {
        if (n) out[0] = 0;
        return false;
    }
    ip_text(out, n, a);
    return true;
}

static int tcp_listen(uint16_t port)
{
    const int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd < 0) return -1;
    const int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(port), .sin_addr.s_addr = htonl(INADDR_ANY) };
    if (bind(fd, (struct sockaddr *)&a, sizeof(a)) || listen(fd, 1)) { close(fd); return -1; }
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
    return fd;
}

static bool send_all(const uint8_t *p, size_t n)
{
    while (n) {
        const int w = send(s.client_fd, p, n, 0);
        if (w <= 0) return false;
        p += w;
        n -= (size_t)w;
        s.sent += (size_t)w;
    }
    return true;
}

static void rtl_release(void)
{
    if (!s.session) return;
    ls_radio_iq_stop(s.session);
    ls_radio_release(s.session);
    s.session = NULL;
}

static ls_radio_err_t rtl_configure(void)
{
    ls_radio_iq_config_t want = {
        .center_hz = s.req.hz, .sample_rate_hz = s.req.rate_hz, .bandwidth_hz = s.req.rate_hz,
        .gain_mode = s.req.gain_manual ? LS_RADIO_GAIN_MANUAL : LS_RADIO_GAIN_AUTO,
        .gain_tenths_db = s.req.gain_manual ? s.req.gain_tenths : 0,
    }, got = { 0 };
    ls_radio_err_t e = ls_radio_iq_configure(s.session, &want, &got);
    if (e == LS_RADIO_OK) e = ls_radio_iq_start(s.session);
    if (e == LS_RADIO_OK) {
        s.req.rate_hz = got.sample_rate_hz;
        s.req.hz = (uint32_t)got.center_hz;
    }
    return e;
}

static ls_radio_err_t rtl_open(void)
{
    const ls_radio_requirements_t need = {
        .required_caps = LS_RADIO_RX_IQ_U8, .min_hz = s.req.hz, .max_hz = s.req.hz,
        .sample_rate_hz = s.req.rate_hz, .iq_format = LS_RADIO_IQ_FORMAT_U8_INTERLEAVED,
        .preferred_endpoint_id = LS_RADIO_ENDPOINT_RTL_USB,
    };
    ls_radio_err_t e = ls_radio_acquire("rtltcp", &need, &s.session);
    if (e != LS_RADIO_OK) { s.session = NULL; return e; }
    e = rtl_configure();
    if (e != LS_RADIO_OK) rtl_release();
    s.epoch = UINT64_MAX;
    s.seen_lost = 0;
    return e;
}

static void lr_release(void)
{
    if (s.streaming) { lr_wf_stop_if(consume, &s); s.streaming = false; }
    if (s.held) { ls_mesh_radio_hold(false); s.held = false; }
}

static esp_err_t lr_open(void)
{
    if (!lr_wf_available()) return ESP_ERR_NOT_SUPPORTED;
    if (ls_field_owned() || ls_lora_scanning()) return ESP_ERR_INVALID_STATE;
    if (!s.held) { ls_mesh_radio_hold(true); s.held = true; }
    for (int i = 0; i < 40 && !ls_mesh_radio_held(); i++) {
        ls_mesh_radio_hold(true);
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    if (!ls_mesh_radio_held()) return ESP_ERR_TIMEOUT;
    rtltcp_ring_clear(&s.ring);
    rtltcp_level_reset(&s.level);
    esp_err_t e = ESP_ERR_INVALID_STATE;
    for (int i = 0; i < 40 && e == ESP_ERR_INVALID_STATE; i++) {
        e = lr_wf_start_consumer(s.req.hz, consume, &s);
        if (e == ESP_ERR_INVALID_STATE) vTaskDelay(pdMS_TO_TICKS(50));
    }
    if (e == ESP_OK) s.streaming = true;
    return e;
}

static void client_close(const char *why)
{
    if (s.client_fd < 0 && !s.session && !s.streaming && !s.held) return;
    if (s.session) s.rtl_hz = s.req.hz;
    else if (s.streaming) s.lr_hz = s.req.hz;
    rtl_release();
    ls_radio_borrow_leave(LS_BORROW_TCP);
    lr_release();
    if (s.client_fd >= 0) {
        ESP_LOGI(TAG, "%s disconnected (%s): %" PRIu64 " bytes sent", s.peer, why, s.sent);
        close(s.client_fd);
        s.client_fd = -1;
        rtltcp_watch_log(&s_watch, now_s(), RTLTCP_LOG_LEFT, 0, s.peer_ip);
        rtltcp_watch_visit(&s_watch, now_s(), s.peer_ip, (uint32_t)((esp_timer_get_time() - s.t0_us) / 1000000), s.sent);
        snprintf(s.last_peer, sizeof(s.last_peer), "%s", s.peer);
        snprintf(s.note, sizeof(s.note), "client left: %s", why);
    }
}

static void refresh_gains(void)
{
    s.gain_count = ls_radio_endpoint_fe_gains(LS_RADIO_ENDPOINT_RTL_USB, s.gains, GAIN_STEPS_MAX);
    if (s.gain_count < 0) s.gain_count = 0;
}

static void apply_tune(uint32_t old_hz)
{
    if (s.rtl) {
        uint64_t got = 0;
        const ls_radio_err_t e = ls_radio_iq_retune(s.session, s.req.hz, false, &got);
        if (e == LS_RADIO_OK) s.req.hz = (uint32_t)got;
        else { s.req.hz = old_hz; say("RTL-SDR retune failed: %s", ls_radio_err_name(e)); }
        return;
    }
    if (!s.streaming) return;
    esp_err_t e = lr_wf_retune(s.req.hz);
    if (e == ESP_ERR_INVALID_STATE) {
        lr_release();
        e = lr_open();
    }
    if (e != ESP_OK) { s.req.hz = old_hz; say("%s retune failed: %s", lora_name(), esp_err_to_name(e)); }
}

static void apply_rate(uint32_t old_rate)
{
    if (s.rtl) {
        ls_radio_iq_stop(s.session);
        if (rtl_configure() != LS_RADIO_OK) {
            s.req.rate_hz = old_rate;
            say("RTL-SDR refused the rate; staying at %" PRIu32, old_rate);
            rtl_configure();
        }
        return;
    }
    rtltcp_resampler_init(&s.rs, RTLTCP_LR_RATE_HZ, s.req.rate_hz);
}

static void apply_gain(void)
{
    if (!s.rtl) return;
    if (s.req.gain_index >= 0 && s.req.gain_index < s.gain_count) s.req.gain_tenths = s.gains[s.req.gain_index];
    int got = 0;
    const ls_radio_err_t e = ls_radio_iq_set_gain(s.session,
        s.req.gain_manual ? LS_RADIO_GAIN_MANUAL : LS_RADIO_GAIN_AUTO,
        s.req.gain_manual ? s.req.gain_tenths : 0, &got);
    if (e == LS_RADIO_OK && s.req.gain_manual) s.req.gain_tenths = got;
    else if (e != LS_RADIO_OK) say("RTL-SDR gain failed: %s", ls_radio_err_name(e));
}

static void apply_ppm(void)
{
    if (!s.rtl) return;
    ls_radio_iq_stop(s.session);
    const ls_radio_err_t e = ls_radio_iq_set_ppm(s.session, s.req.ppm);
    if (e != LS_RADIO_OK) say("RTL-SDR ppm failed: %s", ls_radio_err_name(e));
    rtl_configure();
}

static void on_command(void *ctx, const rtltcp_command_t *c)
{
    (void)ctx;
    s.commands++;
    const uint32_t old_hz = s.req.hz, old_rate = s.req.rate_hz;
    const rtltcp_action_t act = rtltcp_request_apply(&s.req, c);
    switch (act) {
    case RTLTCP_ACT_TUNE: apply_tune(old_hz); break;
    case RTLTCP_ACT_RATE: apply_rate(old_rate); break;
    case RTLTCP_ACT_GAIN: apply_gain(); break;
    case RTLTCP_ACT_PPM: apply_ppm(); break;
    case RTLTCP_ACT_REFUSED:
        if (c->id == RTLTCP_SET_FREQUENCY)
            say("%" PRIu32 " Hz is outside the %s", c->value, s.rtl ? "RTL-SDR range" : lr_wf_sx() ? "SX1262 range (150 to 960 MHz)" : "LR2021 range (84 MHz and up)");
        else
            say("rate %" PRIu32 " not offered by the %s", c->value, s.rtl ? "RTL-SDR" : lora_name());
        break;
    default: break;
    }
    /* What the radio did, not what was asked, where the two can differ. */
    const uint32_t did = act == RTLTCP_ACT_TUNE ? s.req.hz : act == RTLTCP_ACT_RATE ? s.req.rate_hz :
                         act == RTLTCP_ACT_GAIN && c->id == RTLTCP_SET_GAIN ? (uint32_t)s.req.gain_tenths : c->value;
    rtltcp_watch_log(&s_watch, now_s(), c->id, (uint8_t)act, did);
}

static bool read_commands(void)
{
    uint8_t b[64];
    for (;;) {
        const int r = recv(s.client_fd, b, sizeof(b), MSG_DONTWAIT);
        if (r == 0) return false;
        if (r < 0) return errno == EAGAIN || errno == EWOULDBLOCK;
        rtltcp_parse(&s.parser, b, (size_t)r, on_command, NULL);
    }
}

static void client_open(int fd, const struct sockaddr_in *from)
{
    s.client_fd = fd;
    s.peer_ip = from->sin_addr.s_addr;
    ip_text(s.peer, sizeof(s.peer), s.peer_ip);
    rtltcp_watch_log(&s_watch, now_s(), RTLTCP_LOG_CAME, 0, s.peer_ip);
    const struct timeval tv = { .tv_sec = 8 };
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    const int one = 1, idle = 5, intvl = 2, cnt = 3;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof(one));
    setsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE, &idle, sizeof(idle));
    setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, &intvl, sizeof(intvl));
    setsockopt(fd, IPPROTO_TCP, TCP_KEEPCNT, &cnt, sizeof(cnt));
    s.sent = s.rate_sent = 0;
    s.bps = 0;
    s.commands = 0;
    s.t0_us = s.rate_us = esp_timer_get_time();
    s.dropped = 0;
    atomic_store(&s.lost_pending, 0);
    atomic_store(&s.gaps, 0);
    rtltcp_parser_reset(&s.parser);
    s.rtl = s.next_rtl;
    rtltcp_request_init(&s.req, s.rtl ? RTLTCP_SOURCE_RTL : RTLTCP_SOURCE_LR,
                        s.rtl ? s.rtl_hz : s.lr_hz, s.rtl ? RTL_DEFAULT_RATE : RTLTCP_LR_RATE_HZ);
    rtltcp_resampler_init(&s.rs, RTLTCP_LR_RATE_HZ, RTLTCP_LR_RATE_HZ);
    uint32_t tuner = RTLTCP_TUNER_UNKNOWN, gains = 0;
    if (s.rtl) {
        ls_borrow_result_t borrowed = LS_BORROW_PENDING;
        const int64_t until = esp_timer_get_time() + 3000000;
        while (atomic_load(&s.want) && esp_timer_get_time() < until) {
            borrowed = ls_radio_borrow(LS_RADIO_ENDPOINT_RTL_USB, LS_BORROW_TCP, LS_BORROW_DIRECT);
            if (borrowed != LS_BORROW_PENDING) break;
            vTaskDelay(pdMS_TO_TICKS(20));
        }
        const ls_radio_err_t e = borrowed == LS_BORROW_READY && atomic_load(&s.want) ? rtl_open() : LS_RADIO_ERR_BUSY;
        if (e != LS_RADIO_OK) {
            say("RTL-SDR not available: %s", ls_radio_err_name(e));
            client_close("no RTL-SDR");
            return;
        }
        refresh_gains();
        gains = (uint32_t)s.gain_count;
        tuner = RTLTCP_TUNER_R820T;
    } else {
        const esp_err_t e = lr_open();
        if (e != ESP_OK) {
            say("%s not available: %s", lora_name(), esp_err_to_name(e));
            client_close("LoRa radio busy");
            return;
        }
    }
    uint8_t hdr[RTLTCP_HEADER_BYTES];
    rtltcp_header(hdr, tuner, gains);
    say("%s: %s %" PRIu32 ".%03" PRIu32 " MHz", s.peer, s.rtl ? "RTL-SDR" : lora_name(), s.req.hz / 1000000u, (s.req.hz / 1000u) % 1000u);
    if (!send_all(hdr, sizeof(hdr))) client_close("header");
}

static void accept_pending(void)
{
    struct sockaddr_in from;
    socklen_t fl = sizeof(from);
    const int fd = accept(s.listen_fd, (struct sockaddr *)&from, &fl);
    if (fd < 0) return;
    const uint32_t only = atomic_load(&s_only);
    if (s.client_fd >= 0 || (only && only != from.sin_addr.s_addr)) {
        close(fd);
        s.refused_clients++;
        rtltcp_watch_log(&s_watch, now_s(), RTLTCP_LOG_TURNED, 0, from.sin_addr.s_addr);
        return;
    }
    client_open(fd, &from);
}

static void rtl_lost(const ls_radio_iq_read_receipt_t *rc)
{
    if (!rc->known || !rc->transport.known) return;
    const uint64_t lost = rc->transport.ring_rejected_bytes;
    if (rc->transport.epoch != s.epoch) { s.epoch = rc->transport.epoch; s.seen_lost = 0; }
    if (lost > s.seen_lost) s.dropped += lost - s.seen_lost;
    s.seen_lost = lost;
}

static void serve_rtl(void)
{
    size_t got = 0;
    ls_radio_iq_read_receipt_t rc = { 0 };
    const ls_radio_err_t e = ls_radio_iq_read_observed(s.session, s.out_buf, RTL_READ_BYTES, 50, &got, &rc);
    if (e != LS_RADIO_OK && e != LS_RADIO_ERR_TIMEOUT) {
        say("RTL-SDR read failed: %s", ls_radio_err_name(e));
        client_close("RTL-SDR read failed");
        return;
    }
    rtl_lost(&rc);
    rtltcp_watch_iq(&s_watch, s.out_buf, got);
    if (got && !send_all(s.out_buf, got & ~(size_t)1)) client_close("send failed");
}

static void serve_lr(int64_t now, int64_t *check_at)
{
    if (now >= *check_at) {
        *check_at = now + 1000000;
        lr_wf_stats st;
        lr_wf_get_stats(&st);
        if (s.streaming && st.done) {
            ESP_LOGW(TAG, "%s run ended (%s); restarting", lora_name(), esp_err_to_name(st.error));
            lr_release();
            if (lr_open() != ESP_OK) { client_close("radio lost"); return; }
        }
    }
    s.dropped += atomic_exchange(&s.lost_pending, 0);
    const uint32_t out_hz = s.rs.out_hz;
    size_t take = rtltcp_ring_used(&s.ring);
    if (take > CHUNK_BYTES) take = CHUNK_BYTES;
    take &= ~(size_t)1;
    while (take > 2 && rtltcp_resample_capacity(take, RTLTCP_LR_RATE_HZ, out_hz) > OUT_BYTES) take = (take / 2) & ~(size_t)1;
    if (!take) {
        vTaskDelay(1);
        return;
    }
    if (rtltcp_resample_capacity(take, RTLTCP_LR_RATE_HZ, out_hz) < SEND_MIN_BYTES) {
        if (!s.fill_since_us) s.fill_since_us = now;
        if (now - s.fill_since_us < SEND_MAX_WAIT_US) {
            vTaskDelay(1);
            return;
        }
    }
    s.fill_since_us = 0;
    const size_t n = rtltcp_ring_read(&s.ring, s.in_buf, take);
    if (!n) return;
    const size_t o = rtltcp_resample(&s.rs, s.in_buf, n & ~(size_t)1, s.out_buf);
    rtltcp_watch_iq(&s_watch, s.out_buf, o);
    if (o && !send_all(s.out_buf, o)) client_close("send failed");
}

static void release_buffers(void)
{
    atomic_store(&s.ready, false);
    if (s.ps_held) {
        esp_wifi_set_ps(s.ps_was);
        s.ps_held = false;
    }
    if (s.ble_paused) {
        ble_link_start();
        s.ble_paused = false;
    }
    heap_caps_free(s.ring_mem);
    heap_caps_free(s.in_buf);
    heap_caps_free(s.out_buf);
    s.ring_mem = s.in_buf = s.out_buf = NULL;
}

static bool grab_buffers(void)
{
    const uint32_t caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    s.ring_mem = heap_caps_malloc(RING_BYTES, caps);
    s.in_buf = heap_caps_malloc(CHUNK_BYTES, caps);
    s.out_buf = heap_caps_malloc(OUT_BYTES, caps);
    if (!s.ring_mem || !s.in_buf || !s.out_buf) {
        release_buffers();
        return false;
    }
    rtltcp_ring_init(&s.ring, s.ring_mem, RING_BYTES);
    if (esp_wifi_get_ps(&s.ps_was) == ESP_OK && s.ps_was != WIFI_PS_NONE)
        s.ps_held = esp_wifi_set_ps(WIFI_PS_NONE) == ESP_OK;
    atomic_store(&s.ready, true);
    bool ble_on = false, ble_scan = false, ble_failed = false;
    ble_link_receiver(&ble_on, &ble_scan, &ble_failed);
    if (ble_on && !ble_link_is_connected()) {
        ble_link_stop();
        s.ble_paused = true;
    }
    return true;
}

static void server_task(void *arg)
{
    (void)arg;
    int64_t retry_at = 0, check_at = 0, accept_at = 0;
    for (;;) {
        if (!atomic_load(&s.want)) {
            client_close("server off");
            if (s.listen_fd >= 0) { close(s.listen_fd); s.listen_fd = -1; }
            release_buffers();
            s.bps = 0;
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }
        if (!s.ring_mem && !grab_buffers()) {
            say("no memory for the buffers");
            atomic_store(&s.want, false);
            continue;
        }
        const int64_t now = esp_timer_get_time();
        if (s.listen_fd < 0) {
            if (now >= retry_at) {
                s.listen_fd = tcp_listen(s.port);
                retry_at = now + 2000000;
                if (s.listen_fd >= 0) ESP_LOGI(TAG, "listening on port %u", s.port);
            }
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }
        if (s.client_fd < 0 || now >= accept_at) {
            accept_at = now + 100000;
            accept_pending();
        }
        if (s.client_fd < 0) {
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }
        if (!read_commands()) { client_close("client closed"); continue; }
        if (now - s.rate_us >= 1000000) {
            s.bps = (uint32_t)((s.sent - s.rate_sent) * 1000000ull / (uint64_t)(now - s.rate_us));
            s.rate_sent = s.sent;
            s.rate_us = now;
            rtltcp_watch_rate(&s_watch, s.bps);
        }
        if (s.rtl) serve_rtl();
        else serve_lr(now, &check_at);
    }
}

static bool ensure_started(void)
{
    if (s.task) return true;
    if (xTaskCreatePinnedToCoreWithCaps(server_task, "rtltcp", 6144, NULL, 5, &s.task, 0,
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        s.task = NULL;
        return false;
    }
    return true;
}

static void fail(char *why, size_t n, const char *text)
{
    if (why && n) snprintf(why, n, "%s", text);
}

bool rtltcp_set_source(bool rtl)
{
    if (s.client_fd >= 0) return false;
    s.next_rtl = rtl;
    s.picked = true;
    return true;
}

rtltcp_watch_t *rtltcp_watch(void) { return &s_watch; }

bool rtltcp_set_only(const char *ip)
{
    struct in_addr a = { 0 };
    if (ip && ip[0] && (!inet_aton(ip, &a) || !a.s_addr)) return false;
    atomic_store(&s_only, a.s_addr);
    return true;
}

bool rtltcp_set_port(uint16_t port)
{
    if (atomic_load(&s.want) || !port) return false;
    s.port = port;
    return true;
}

bool rtltcp_start(uint16_t port, bool rtl, char *why, size_t why_len)
{
    if (atomic_load(&s.want)) { fail(why, why_len, "already on"); return false; }
    char ip[20];
    if (!board_ip(ip, sizeof(ip))) { fail(why, why_len, "no network address yet (join Wi-Fi or plug Ethernet first)"); return false; }
    if (!rtl && !lr_wf_available()) { fail(why, why_len, "the LoRa radio on this board has no I/Q; use the RTL-SDR source"); return false; }
    if (!ensure_started()) { fail(why, why_len, "no memory for the server"); return false; }
    if (port) s.port = port;
    s.next_rtl = rtl;
    s.picked = true;
    s.refused_clients = 0;
    s.note[0] = 0;
    atomic_store(&s.want, true);
    for (int i = 0; i < 40 && atomic_load(&s.want) && !atomic_load(&s.ready); i++) vTaskDelay(pdMS_TO_TICKS(10));
    if (!atomic_load(&s.want)) { fail(why, why_len, s.note[0] ? s.note : "could not start"); return false; }
    return true;
}

void rtltcp_stop(void)
{
    atomic_store(&s.want, false);
}

bool ls_rtltcp_running(void)
{
    return atomic_load(&s.want);
}

static bool rtl_present(void)
{
    const ls_radio_requirements_t need = {
        .required_caps = LS_RADIO_RX_IQ_U8, .iq_format = LS_RADIO_IQ_FORMAT_U8_INTERLEAVED,
        .preferred_endpoint_id = LS_RADIO_ENDPOINT_RTL_USB,
    };
    return ls_radio_endpoint_available(&need);
}

void rtltcp_get_status(rtltcp_status_t *out)
{
    memset(out, 0, sizeof(*out));
    out->on = atomic_load(&s.want);
    out->listening = s.listen_fd >= 0;
    out->client = s.client_fd >= 0;
    out->streaming = s.streaming || s.session;
    /* Until someone picks, the source is one this board can have. */
    out->rtl = out->client ? s.rtl : out->on || s.picked ? s.next_rtl : !lr_wf_available();
    out->rtl_present = rtl_present();
    out->port = s.port;
    board_ip(out->ip, sizeof(out->ip));
    if (out->client) snprintf(out->peer, sizeof(out->peer), "%s", s.peer);
    snprintf(out->last_peer, sizeof(out->last_peer), "%s", s.last_peer);
    const uint32_t only = atomic_load(&s_only);
    if (only) ip_text(out->only, sizeof(out->only), only);
    snprintf(out->note, sizeof(out->note), "%s", s.note);
    out->hz = out->client ? s.req.hz : (out->rtl ? s.rtl_hz : s.lr_hz);
    out->rate_hz = out->client ? s.req.rate_hz : 0;
    out->gain_manual = s.req.gain_manual;
    out->gain_tenths = s.req.gain_tenths;
    out->ppm = s.req.ppm;
    out->bytes_per_s = out->client ? s.bps : 0;
    out->refused_clients = s.refused_clients;
    out->commands = s.commands;
    out->refused_commands = s.req.refused;
    out->gaps = atomic_load(&s.gaps);
    out->sent_bytes = s.sent;
    out->dropped_bytes = s.dropped + atomic_load(&s.lost_pending);
    out->seconds = out->client ? (uint64_t)((esp_timer_get_time() - s.t0_us) / 1000000) : 0;
}

int rtltcp_console_command(int argc, char **argv)
{
    if (argc >= 2 && !strcmp(argv[1], "on")) {
        uint16_t port = 0;
        bool rtl = false;
        for (int i = 2; i < argc; i++) {
            if (!strcmp(argv[i], "lr") || !strcmp(argv[i], "rtl")) { rtl = !strcmp(argv[i], "rtl"); continue; }
            const int p = atoi(argv[i]);
            if (p < 1 || p > 65535) { puts("rtltcp on [port] [lr|rtl]"); return 1; }
            port = (uint16_t)p;
        }
        char why[64];
        if (!rtltcp_start(port, rtl, why, sizeof(why))) { printf("rtltcp: %s\n", why); return 1; }
        char ip[20];
        board_ip(ip, sizeof(ip));
        printf("rtltcp: on, %s:%u, source %s. No password: anyone who can reach the port can tune this radio. 'rtltcp off' when done.\n",
               ip, s.port, rtl ? "RTL-SDR" : lora_name());
        return 0;
    }
    if (argc >= 2 && !strcmp(argv[1], "off")) {
        rtltcp_stop();
        puts("rtltcp: off");
        return 0;
    }
    if (argc >= 3 && !strcmp(argv[1], "source")) {
        if (strcmp(argv[2], "lr") && strcmp(argv[2], "rtl")) { puts("rtltcp source lr|rtl"); return 1; }
        if (!rtltcp_set_source(!strcmp(argv[2], "rtl"))) { puts("rtltcp: a client is connected; the source changes for the next one"); return 1; }
        printf("rtltcp: next client gets the %s\n", s.next_rtl ? "RTL-SDR" : lora_name());
        return 0;
    }
    if (argc >= 3 && !strcmp(argv[1], "only")) {
        if (!rtltcp_set_only(strcmp(argv[2], "any") ? argv[2] : NULL)) { puts("rtltcp only ADDRESS|any"); return 1; }
        printf("rtltcp: %s\n", strcmp(argv[2], "any") ? "only that address is let in" : "anyone on the network is let in");
        return 0;
    }
    if (argc >= 2 && !strcmp(argv[1], "log")) {
        rtltcp_seen_t *seen = heap_caps_malloc(sizeof(*seen), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!seen || !rtltcp_watch_read(&s_watch, seen)) { heap_caps_free(seen); puts("rtltcp: no log"); return 1; }
        for (int i = seen->logs - 1; i >= 0; i--) {
            char t[48];
            const bool did = rtltcp_log_text(&seen->log[i], t, sizeof(t));
            printf("%6" PRIu32 " s ago  %s%s\n", now_s() - seen->log[i].at_s, t, did || seen->log[i].id >= RTLTCP_LOG_CAME ? "" : "  not done");
        }
        heap_caps_free(seen);
        return 0;
    }
    if (argc >= 2 && strcmp(argv[1], "status")) { puts("rtltcp [on [port] [lr|rtl]|off|source lr|rtl|only ADDRESS|any|log|status]"); return 1; }
    rtltcp_status_t st;
    rtltcp_get_status(&st);
    printf("rtltcp: %s %s:%u listening=%s client=%s source=%s rtl_present=%d\n", st.on ? "on" : "off",
           st.ip[0] ? st.ip : "-", st.port, st.listening ? "yes" : "no", st.client ? st.peer : "none",
           st.rtl ? "rtl" : "lr", st.rtl_present);
    printf("rtltcp: hz=%" PRIu32 " rate=%" PRIu32 " gain=%s %d.%d dB ppm=%d streaming=%s\n", st.hz, st.rate_hz,
           st.gain_manual ? "manual" : "auto", (int)(st.gain_tenths / 10), abs((int)(st.gain_tenths % 10)), (int)st.ppm,
           st.streaming ? "yes" : "no");
    printf("rtltcp: sent=%" PRIu64 " B (%" PRIu32 " B/s, %" PRIu64 " s) dropped=%" PRIu64 " B gaps=%" PRIu32
           " commands=%" PRIu32 " refused_commands=%" PRIu32 " refused_clients=%" PRIu32 "\n", st.sent_bytes,
           st.bytes_per_s, st.seconds, st.dropped_bytes, st.gaps, st.commands, st.refused_commands, st.refused_clients);
    printf("rtltcp: last client %s, note: %s\n", st.last_peer[0] ? st.last_peer : "none", st.note[0] ? st.note : "-");
    lr_wf_stats ls;
    lr_wf_get_stats(&ls);
    printf("rtltcp: session lost_pairs=%" PRIu32 " gaps=%" PRIu32 " done=%d error=%s\n", ls.lost_pairs, ls.gaps,
           ls.done, esp_err_to_name(ls.error));
    return 0;
}

#include "esp_console.h"

void rtltcp_console_register(void)
{
    const esp_console_cmd_t c = {
        .command = "rtltcp",
        .help = "rtl_tcp server: on [port] [lr|rtl], off, source lr|rtl, status",
        .func = &rtltcp_console_command,
    };
    esp_console_cmd_register(&c);
}
