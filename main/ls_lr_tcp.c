#include "sdkconfig.h"
#include "ls_lr_tcp.h"
#include <stdio.h>
#include <string.h>

#if CONFIG_LS_LR_TCP
#include <stdatomic.h>
#include <errno.h>
#include <stdlib.h>
#include <inttypes.h>
#include <fcntl.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/stream_buffer.h"
#include "lwip/sockets.h"
#include "lwip/inet.h"
#include "lr_wf_session.h"
#include "ls_lora.h"
#include "ls_mesh.h"
#include "tui/ls_field.h"
#include "radio_endpoint.h"
#include "nvs.h"
#include "ls_nvs_safe.h"

/* The LR2021 session hands out 125k IQ16 with the channel at 0 Hz (the same
 * checked stream FM and P25 use). rtl_tcp wants unsigned 8-bit interleaved
 * I/Q at the rate the client asked for, so each block becomes u8 here and the
 * sender resamples it to that rate. The RF bandwidth stays 125 kHz whatever
 * the client asks: a wider rate only pads the picture.
 *
 * The session owner must never block, so it only converts and copies into a
 * PSRAM stream buffer; a full buffer drops the block and counts it. One
 * client at a time, and nothing authenticates: anyone who can reach the port
 * can tune the receiver. Receive only - no transmit command exists here. */

static const char *TAG = "lrtcp";
#define LR_RATE        125000u
#define DEFAULT_PORT   1234
#define DEFAULT_HZ     433920000u
#define RING_BYTES     (256u * 1024u)        /* ~1 s of u8 I/Q at 125k */
#define CHUNK_BYTES    2048u                 /* u8 I/Q per send pass */
#define MAX_OUT_RATE   3200000u
#define OUT_BYTES      ((size_t)(((uint64_t)CHUNK_BYTES * MAX_OUT_RATE + LR_RATE - 1) / LR_RATE) + 64u)

static struct {
    atomic_bool want;
    atomic_uint drops, dropped_bytes, gaps, blocks;
    atomic_ullong in_bytes;
    int port;
    TaskHandle_t task;
    StreamBufferHandle_t ring;
    StaticStreamBuffer_t ring_tcb;
    uint8_t *ring_mem, *in_buf, *out_buf;
    /* Owned by the server task. */
    int listen_fd, client_fd;
    bool streaming, held;
    uint32_t hz, out_rate, step_q16, frac_q16;
    int prev_i, prev_q;
    uint8_t cmd[5]; unsigned cmd_n;
    uint64_t sent_bytes, client_t0;
    uint32_t commands, ignored, retunes, rate_sets, restarts;
    /* Where the sender's time goes: waiting for samples, resampling, in send(). */
    uint64_t us_wait, us_resample, us_send, passes, send_calls;
    char peer[24];
    esp_err_t last_err;
    /* The source a client gets: the LR2021, or an RTL-SDR on the USB host
       port through the radio endpoint service (native rtl_tcp: real rate,
       gain and tuning, no resampling). Fixed while a client is connected. */
    bool rtl, next_rtl;
    ls_radio_session_t *rtl_session;
    uint32_t rtl_rate;
    bool rtl_manual;
    int rtl_gain;
    ls_radio_err_t rtl_err;
    /* Where each source was last tuned: a client of one never starts the
       other off its range (98.5 MHz is fine on an RTL-SDR, not the LR2021). */
    uint32_t lr_hz, rtl_hz;
} s = { .listen_fd = -1, .client_fd = -1, .port = DEFAULT_PORT, .hz = DEFAULT_HZ,
        .rtl_rate = 2048000, .lr_hz = DEFAULT_HZ, .rtl_hz = 100000000 };
#define RTL_READ_BYTES 16384u

/* ---- the session side (owner task: copy and return) ------------------- */

/* IQ16 is int8 * 256 on chip wide, but not full scale on the narrow route: on
   the bench its samples sat within +-250 (rms 35 to 75), and the top byte left
   a client three values, a blank waterfall at any frequency. So the shift
   follows the stream: one bit less gain at once when a block would clip, one
   bit more after GAIN_UP_US of blocks with a bit to spare. Owner task only;
   reset for each stream (radio_start). */
#define GAIN_UP_US 200000
static atomic_int s_shift = 8;
static int64_t s_fit_since;

static void consume(void *ctx, const uint8_t *data, size_t bytes, bool spare)
{
    (void)ctx; (void)spare;
    if (!data || !bytes) { atomic_fetch_add(&s.gaps, 1); return; }
    uint8_t u8[512];
    const int16_t *iq = (const int16_t *)data;
    size_t samples = bytes / 2;
    atomic_fetch_add(&s.blocks, 1);
    int peak = 0;
    for (size_t k = 0; k < samples; k++) {
        const int v = iq[k] < 0 ? -(int)iq[k] : iq[k];
        if (v > peak) peak = v;
    }
    int shift = atomic_load(&s_shift);
    while (shift < 8 && (peak >> shift) > 127) shift++;
    if (shift > 0 && (peak >> (shift - 1)) <= 100) {
        const int64_t now = esp_timer_get_time();
        if (!s_fit_since) s_fit_since = now;
        else if (now - s_fit_since >= GAIN_UP_US) { shift--; s_fit_since = 0; }
    } else s_fit_since = 0;
    atomic_store(&s_shift, shift);
    while (samples) {
        const size_t n = samples < sizeof(u8) ? samples : sizeof(u8);
        for (size_t k = 0; k < n; k++) {
            int v = iq[k] >> shift;
            if (v > 127) v = 127;
            if (v < -128) v = -128;
            u8[k] = (uint8_t)(v + 128);
        }
        if (xStreamBufferSpacesAvailable(s.ring) >= n) {
            xStreamBufferSend(s.ring, u8, n, 0);
            atomic_fetch_add(&s.in_bytes, n);
        } else {
            atomic_fetch_add(&s.drops, 1);
            atomic_fetch_add(&s.dropped_bytes, n);
        }
        iq += n; samples -= n;
    }
}

/* ---- network helpers --------------------------------------------------- */

static bool netif_has_ip(void)
{
    const char *keys[] = {"ETH_DEF", "WIFI_STA_DEF", "WIFI_AP_DEF"};
    for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
        esp_netif_t *nif = esp_netif_get_handle_from_ifkey(keys[i]);
        esp_netif_ip_info_t ip = {0};
        if (nif && esp_netif_is_netif_up(nif) && esp_netif_get_ip_info(nif, &ip) == ESP_OK && ip.ip.addr)
            return true;
    }
    return false;
}

static int tcp_listen(int port)
{
    if (!netif_has_ip()) return -1;   /* no address yet: lwIP may not be up */
    const int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd < 0) return -1;
    const int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(port),
                            .sin_addr.s_addr = htonl(INADDR_ANY)};
    if (bind(fd, (struct sockaddr *)&a, sizeof(a)) || listen(fd, 1)) { close(fd); return -1; }
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
    return fd;
}

static bool send_all(const uint8_t *p, size_t n)
{
    while (n) {
        const int w = send(s.client_fd, p, n, 0);
        if (w <= 0) return false;
        p += w; n -= (size_t)w; s.sent_bytes += (size_t)w; s.send_calls++;
    }
    return true;
}

/* ---- radio ownership ---------------------------------------------------- */

static void set_rate(uint32_t rate)
{
    s.out_rate = rate;
    s.step_q16 = (uint32_t)(((uint64_t)LR_RATE << 16) / rate);
    s.frac_q16 = 0; s.prev_i = s.prev_q = 0;
}

static void rtl_stop(void)
{
    if (!s.rtl_session) return;
    ls_radio_iq_stop(s.rtl_session);
    ls_radio_release(s.rtl_session);
    s.rtl_session = NULL;
}

static ls_radio_err_t rtl_configure(void)
{
    ls_radio_iq_config_t want = {
        .center_hz = s.hz, .sample_rate_hz = s.rtl_rate, .bandwidth_hz = s.rtl_rate,
        .gain_mode = s.rtl_manual ? LS_RADIO_GAIN_MANUAL : LS_RADIO_GAIN_AUTO,
        .gain_tenths_db = s.rtl_manual ? s.rtl_gain : 0,
    }, got = {0};
    ls_radio_err_t e = ls_radio_iq_configure(s.rtl_session, &want, &got);
    if (e == LS_RADIO_OK) e = ls_radio_iq_start(s.rtl_session);
    if (e == LS_RADIO_OK) { s.rtl_rate = got.sample_rate_hz; s.hz = (uint32_t)got.center_hz; }
    return s.rtl_err = e;
}

static ls_radio_err_t rtl_start(void)
{
    const ls_radio_requirements_t req = {
        .required_caps = LS_RADIO_RX_IQ_U8, .min_hz = s.hz, .max_hz = s.hz,
        .sample_rate_hz = s.rtl_rate, .iq_format = LS_RADIO_IQ_FORMAT_U8_INTERLEAVED,
        .preferred_endpoint_id = LS_RADIO_ENDPOINT_RTL_USB,
    };
    ls_radio_err_t e = ls_radio_acquire("lrtcp", &req, &s.rtl_session);
    if (e != LS_RADIO_OK) { s.rtl_session = NULL; return s.rtl_err = e; }
    e = rtl_configure();
    if (e != LS_RADIO_OK) rtl_stop();
    return e;
}

static void radio_stop(void)
{
    rtl_stop();
    if (s.streaming) { lr_wf_stop(); s.streaming = false; }
    if (s.held) { ls_mesh_radio_hold(false); s.held = false; }
}

static esp_err_t radio_start(void)
{
    if (ls_lora_chip() != LS_LORA_CHIP_LR20XX) return ESP_ERR_NOT_SUPPORTED;
    if (ls_field_owned() || ls_lora_scanning()) return ESP_ERR_INVALID_STATE;
    /* A foreground hold: MeshCore and background receivers (FM, P25 or
       ADS-B left on the LR2021) let go within a pass or two, and take it
       back when this client leaves. */
    if (!s.held) { ls_mesh_radio_hold(true); s.held = true; }
    for (int i = 0; i < 40 && !ls_mesh_radio_held(); i++) {
        ls_mesh_radio_hold(true);
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    if (!ls_mesh_radio_held()) return ESP_ERR_TIMEOUT;
    xStreamBufferReset(s.ring);
    atomic_store(&s_shift, 8);   /* no consumer yet: the owner task starts below */
    s_fit_since = 0;
    esp_err_t e = ESP_ERR_INVALID_STATE;
    /* The receiver that let go may still be stopping its own session. */
    for (int i = 0; i < 40 && e == ESP_ERR_INVALID_STATE; i++) {
        e = lr_wf_start_consumer(s.hz, consume, NULL);
        if (e == ESP_ERR_INVALID_STATE) vTaskDelay(pdMS_TO_TICKS(50));
    }
    if (e == ESP_OK) s.streaming = true;
    return e;
}

static void client_close(const char *why)
{
    if (s.rtl_session) s.rtl_hz = s.hz;
    else if (s.streaming) s.lr_hz = s.hz;
    radio_stop();
    if (s.client_fd >= 0) {
        ESP_LOGI(TAG, "%s disconnected (%s): %" PRIu64 " bytes sent", s.peer, why, s.sent_bytes);
        close(s.client_fd);
        s.client_fd = -1;
    }
}

static void tune(uint32_t hz)
{
    if (s.rtl) {
        uint64_t got = 0;
        s.rtl_err = ls_radio_iq_retune(s.rtl_session, hz, false, &got);
        if (s.rtl_err == LS_RADIO_OK) { s.hz = (uint32_t)got; s.retunes++; }
        else ESP_LOGW(TAG, "RTL-SDR retune to %" PRIu32 ": %s", hz, ls_radio_err_name(s.rtl_err));
        return;
    }
    if (hz == s.hz && s.streaming) return;
    const uint32_t old = s.hz;
    s.hz = hz;
    if (!s.streaming) return;
    esp_err_t e = lr_wf_retune(hz);
    if (e == ESP_ERR_INVALID_STATE) {           /* the run ended: start it again there */
        radio_stop();
        e = radio_start();
        s.restarts++;
    }
    if (e == ESP_ERR_INVALID_ARG) {
        ESP_LOGW(TAG, "%" PRIu32 " Hz is outside the LR2021's range; staying on %" PRIu32, hz, old);
        s.hz = old;
        return;
    }
    s.retunes++;
    s.last_err = e;
}

/* rtl_tcp commands: 1 byte, then a big-endian u32. */
static void command(uint8_t c, uint32_t v)
{
    s.commands++;
    switch (c) {
    case 0x01: tune(v); break;
    case 0x02:
        if (s.rtl) {
            ls_radio_iq_stop(s.rtl_session);
            const uint32_t old = s.rtl_rate;
            s.rtl_rate = v;
            if (rtl_configure() != LS_RADIO_OK) { s.rtl_rate = old; rtl_configure(); }
            else s.rate_sets++;
            break;
        }
        if (v >= 1000 && v <= MAX_OUT_RATE) { set_rate(v); s.rate_sets++; }
        else { ESP_LOGW(TAG, "rate %" PRIu32 " not offered (1k..%u)", v, MAX_OUT_RATE); s.ignored++; }
        break;
    case 0x03: case 0x04:          /* gain mode (1 manual), gain in tenths of a dB */
        if (s.rtl) {
            if (c == 0x03) s.rtl_manual = v == 1; else { s.rtl_manual = true; s.rtl_gain = (int)v; }
            int got = 0;
            s.rtl_err = ls_radio_iq_set_gain(s.rtl_session, s.rtl_manual ? LS_RADIO_GAIN_MANUAL : LS_RADIO_GAIN_AUTO,
                                            s.rtl_manual ? s.rtl_gain : 0, &got);
            if (s.rtl_err == LS_RADIO_OK && s.rtl_manual) s.rtl_gain = got;
            break;
        }
        s.ignored++;
        break;
    default: s.ignored++; break;   /* AGC, ppm, bias-T; on the LR2021 the chip runs its own AGC */
    }
}

static bool read_commands(void)
{
    uint8_t b[64];
    for (;;) {
        const int r = recv(s.client_fd, b, sizeof(b), MSG_DONTWAIT);
        if (r == 0) return false;
        if (r < 0) return errno == EAGAIN || errno == EWOULDBLOCK;
        for (int i = 0; i < r; i++) {
            s.cmd[s.cmd_n++] = b[i];
            if (s.cmd_n == 5) {
                command(s.cmd[0], ((uint32_t)s.cmd[1] << 24) | ((uint32_t)s.cmd[2] << 16) |
                                  ((uint32_t)s.cmd[3] << 8) | s.cmd[4]);
                s.cmd_n = 0;
            }
        }
    }
}

/* Linear interpolation from 125k to out_rate, on centred values. */
static size_t resample(const uint8_t *in, size_t n, uint8_t *out)
{
    if (s.out_rate == LR_RATE) { memcpy(out, in, n); return n; }
    size_t o = 0;
    for (size_t k = 0; k + 1 < n; k += 2) {
        const int xi = (int)in[k] - 128, xq = (int)in[k + 1] - 128;
        while (s.frac_q16 < 65536u) {
            out[o++] = (uint8_t)(s.prev_i + (((xi - s.prev_i) * (int)s.frac_q16) >> 16) + 128);
            out[o++] = (uint8_t)(s.prev_q + (((xq - s.prev_q) * (int)s.frac_q16) >> 16) + 128);
            s.frac_q16 += s.step_q16;
        }
        s.frac_q16 -= 65536u;
        s.prev_i = xi; s.prev_q = xq;
    }
    return o;
}

static void client_open(int fd, const struct sockaddr_in *from)
{
    s.client_fd = fd;
    inet_ntoa_r(from->sin_addr, s.peer, sizeof(s.peer));
    const struct timeval tv = {.tv_sec = 2};
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    const int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    /* A client that vanishes (cable out, laptop asleep) is noticed in ~11 s
       and lets the radio go, rather than holding it until a send times out. */
    const int idle = 5, intvl = 2, cnt = 3;
    setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof(one));
    setsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE, &idle, sizeof(idle));
    setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, &intvl, sizeof(intvl));
    setsockopt(fd, IPPROTO_TCP, TCP_KEEPCNT, &cnt, sizeof(cnt));
    s.sent_bytes = 0; s.cmd_n = 0; s.client_t0 = esp_timer_get_time();
    s.commands = s.ignored = s.retunes = s.rate_sets = s.restarts = 0;
    s.us_wait = s.us_resample = s.us_send = s.passes = s.send_calls = 0;
    atomic_store(&s.drops, 0); atomic_store(&s.dropped_bytes, 0);
    atomic_store(&s.gaps, 0); atomic_store(&s.blocks, 0); atomic_store(&s.in_bytes, 0);
    set_rate(LR_RATE);
    s.rtl = s.next_rtl;
    s.hz = s.rtl ? s.rtl_hz : s.lr_hz;
    uint32_t tuner = 0, gains = 0;     /* LR2021: tuner unknown, no gain steps */
    if (s.rtl) {
        if (rtl_start() != LS_RADIO_OK) {
            ESP_LOGW(TAG, "%s refused: RTL-SDR %s", s.peer, ls_radio_err_name(s.rtl_err));
            client_close("RTL-SDR unavailable");
            return;
        }
        int t[64];
        gains = (uint32_t)ls_radio_endpoint_fe_gains(LS_RADIO_ENDPOINT_RTL_USB, t, 64);
        tuner = 5;                     /* R820T/R828D family: clients show its gain steps */
    } else {
        s.last_err = radio_start();
        if (s.last_err != ESP_OK) {
            ESP_LOGW(TAG, "%s refused: LR2021 %s", s.peer, esp_err_to_name(s.last_err));
            client_close("radio busy");
            return;
        }
    }
    const uint8_t hdr[12] = {'R', 'T', 'L', '0',
        (uint8_t)(tuner >> 24), (uint8_t)(tuner >> 16), (uint8_t)(tuner >> 8), (uint8_t)tuner,
        (uint8_t)(gains >> 24), (uint8_t)(gains >> 16), (uint8_t)(gains >> 8), (uint8_t)gains};
    ESP_LOGI(TAG, "%s connected to the %s, %" PRIu32 " Hz", s.peer, s.rtl ? "RTL-SDR" : "LR2021", s.hz);
    if (!send_all(hdr, sizeof(hdr))) client_close("header");
}

static void server_task(void *arg)
{
    (void)arg;
    int64_t retry_at = 0, check_at = 0;
    for (;;) {
        if (!atomic_load(&s.want)) {
            client_close("server off");
            if (s.listen_fd >= 0) { close(s.listen_fd); s.listen_fd = -1; }
            vTaskDelay(pdMS_TO_TICKS(200));
            continue;
        }
        const int64_t now = esp_timer_get_time();
        if (s.listen_fd < 0) {
            if (now >= retry_at) {
                s.listen_fd = tcp_listen(s.port);
                retry_at = now + 2000000;
                if (s.listen_fd >= 0) ESP_LOGI(TAG, "listening on port %d", s.port);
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
        if (!read_commands()) { client_close("client closed"); continue; }
        if (s.rtl) {
            size_t got = 0;
            const ls_radio_err_t e = ls_radio_iq_read(s.rtl_session, s.out_buf, RTL_READ_BYTES, 50, &got);
            if (e != LS_RADIO_OK && e != LS_RADIO_ERR_TIMEOUT) {
                s.rtl_err = e;
                client_close("RTL-SDR read failed");
                continue;
            }
            atomic_fetch_add(&s.in_bytes, got);
            if (got && !send_all(s.out_buf, got & ~(size_t)1)) client_close("send failed");
            continue;
        }
        /* A run that ended on its own (FIFO loss, radio fault) restarts. */
        if (now >= check_at) {
            check_at = now + 1000000;
            lr_wf_stats st;
            lr_wf_get_stats(&st);
            if (s.streaming && st.done) {
                ESP_LOGW(TAG, "LR2021 run ended (%s); restarting", esp_err_to_name(st.error));
                radio_stop();
                s.last_err = radio_start();
                s.restarts++;
                if (s.last_err != ESP_OK) { client_close("radio lost"); continue; }
            }
        }
        const int64_t t0 = esp_timer_get_time();
        const size_t n = xStreamBufferReceive(s.ring, s.in_buf, CHUNK_BYTES, pdMS_TO_TICKS(20));
        const int64_t t1 = esp_timer_get_time();
        s.us_wait += t1 - t0;
        if (!n) continue;
        const size_t o = resample(s.in_buf, n & ~(size_t)1, s.out_buf);
        const int64_t t2 = esp_timer_get_time();
        s.us_resample += t2 - t1;
        s.passes++;
        if (o && !send_all(s.out_buf, o)) client_close("send failed");
        s.us_send += esp_timer_get_time() - t2;
    }
}

static bool ensure_started(void)
{
    if (s.task) return true;
    s.ring_mem = heap_caps_malloc(RING_BYTES + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s.in_buf = heap_caps_malloc(CHUNK_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s.out_buf = heap_caps_malloc(OUT_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (s.ring_mem && s.in_buf && s.out_buf)
        s.ring = xStreamBufferCreateStatic(RING_BYTES, 1, s.ring_mem, &s.ring_tcb);
    /* Its stack in PSRAM: the task never writes flash (settings go through
       ls_nvs_run from the console) and used ~1 KB of 4, which internal RAM
       now spends on the Ethernet receive ring (t_display_p4_eth.defaults). */
    if (!s.ring || xTaskCreatePinnedToCoreWithCaps(server_task, "lrtcp", 4096, NULL, 5, &s.task, 0,
                                                   MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        heap_caps_free(s.ring_mem); heap_caps_free(s.in_buf); heap_caps_free(s.out_buf);
        s.ring_mem = s.in_buf = s.out_buf = NULL; s.ring = NULL; s.task = NULL;
        return false;
    }
    return true;
}

/* 'lrtcp on|off', the source and the port outlast a reboot. */
static esp_err_t store(void *unused)
{
    (void)unused;
    nvs_handle_t h;
    esp_err_t e = nvs_open("lrtcp", NVS_READWRITE, &h);
    if (e != ESP_OK) return e;
    e = nvs_set_u8(h, "on", atomic_load(&s.want));
    if (e == ESP_OK) e = nvs_set_u8(h, "rtl", s.next_rtl);
    if (e == ESP_OK) e = nvs_set_u16(h, "port", (uint16_t)s.port);
    if (e == ESP_OK) e = nvs_commit(h);
    nvs_close(h);
    return e;
}

void ls_lr_tcp_start(void)
{
    nvs_handle_t h;
    uint8_t on = 0, rtl = 0;
    uint16_t port = DEFAULT_PORT;
    if (nvs_open("lrtcp", NVS_READONLY, &h) == ESP_OK) {
        nvs_get_u8(h, "on", &on);
        nvs_get_u8(h, "rtl", &rtl);
        nvs_get_u16(h, "port", &port);
        nvs_close(h);
    }
    s.next_rtl = rtl;
    s.port = port ? port : DEFAULT_PORT;
    if (!on) return;
    if (!ensure_started()) { ESP_LOGE(TAG, "no memory for the server"); return; }
    atomic_store(&s.want, true);
    ESP_LOGI(TAG, "on at boot, port %d, source %s", s.port, s.next_rtl ? "RTL-SDR" : "LR2021");
}

int ls_lr_tcp_command(int argc, char **argv)
{
    if (argc >= 2 && !strcmp(argv[1], "on")) {
        for (int i = 2; i < argc; i++) {
            if (!strcmp(argv[i], "lr") || !strcmp(argv[i], "rtl")) {
                s.next_rtl = !strcmp(argv[i], "rtl");   /* the next client gets it */
                continue;
            }
            const int p = atoi(argv[i]);
            if (p < 1 || p > 65535) { puts("lrtcp on [port] [lr|rtl]"); return 1; }
            if (s.listen_fd < 0 || p == s.port) s.port = p;
            else { puts("lrtcp: 'lrtcp off' before changing the port"); return 1; }
        }
        if (!ensure_started()) { puts("lrtcp: no memory for the server"); return 1; }
        atomic_store(&s.want, true);
        const esp_err_t se = ls_nvs_run(store, NULL, 0);
        if (se != ESP_OK) printf("lrtcp: not saved (%s)\n", esp_err_to_name(se));
        printf("lrtcp: on, port %d, source %s (rtl_tcp; any client that can reach it can tune it)\n",
               s.port, s.next_rtl ? "RTL-SDR" : "LR2021");
        return 0;
    }
    if (argc >= 2 && !strcmp(argv[1], "off")) {
        atomic_store(&s.want, false);
        ls_nvs_run(store, NULL, 0);
        puts("lrtcp: off");
        return 0;
    }
    if (argc >= 2 && strcmp(argv[1], "status")) { puts("lrtcp [on [port] [lr|rtl]|off|status]"); return 1; }
    const bool want = atomic_load(&s.want);
    printf("lrtcp: %s port=%d listening=%s client=%s\n", want ? "on" : "off", s.port,
           s.listen_fd >= 0 ? "yes" : "no", s.client_fd >= 0 ? s.peer : "none");
    const double secs = s.client_fd >= 0 ? (esp_timer_get_time() - (int64_t)s.client_t0) / 1e6 : 0;
    printf("lrtcp: source=%s next=%s hz=%" PRIu32 " lr_rate=%u out_rate=%" PRIu32 " streaming=%s last=%s\n",
           s.client_fd >= 0 ? (s.rtl ? "rtl" : "lr") : "-", s.next_rtl ? "rtl" : "lr", s.hz, LR_RATE,
           s.rtl ? s.rtl_rate : (s.out_rate ? s.out_rate : LR_RATE),
           (s.streaming || s.rtl_session) ? "yes" : "no", esp_err_to_name(s.last_err));
    printf("lrtcp: rtl rate=%" PRIu32 " gain=%s %d.%d dB last=%s\n", s.rtl_rate,
           s.rtl_manual ? "manual" : "auto", s.rtl_gain / 10, abs(s.rtl_gain % 10),
           ls_radio_err_name(s.rtl_err));
    printf("lrtcp: in=%" PRIu64 " B sent=%" PRIu64 " B (%.0f B/s) blocks=%u gaps=%u drops=%u (%u B) "
           "ring=%u B lr_shift=%d\n", (uint64_t)atomic_load(&s.in_bytes), s.sent_bytes,
           secs > 0 ? s.sent_bytes / secs : 0.0, atomic_load(&s.blocks), atomic_load(&s.gaps),
           atomic_load(&s.drops), atomic_load(&s.dropped_bytes),
           s.ring ? (unsigned)xStreamBufferBytesAvailable(s.ring) : 0u, atomic_load(&s_shift));
    printf("lrtcp: commands=%" PRIu32 " retunes=%" PRIu32 " rate_sets=%" PRIu32 " ignored=%" PRIu32
           " restarts=%" PRIu32 "\n", s.commands, s.retunes, s.rate_sets, s.ignored, s.restarts);
    printf("lrtcp: sender passes=%" PRIu64 " send_calls=%" PRIu64 " wait=%" PRIu64 " ms resample=%" PRIu64
           " ms send=%" PRIu64 " ms\n", s.passes, s.send_calls, s.us_wait / 1000, s.us_resample / 1000,
           s.us_send / 1000);
    lr_wf_stats st;
    lr_wf_get_stats(&st);
    printf("lrtcp: session lost_pairs=%" PRIu32 " gaps=%" PRIu32 " done=%d error=%s\n",
           st.lost_pairs, st.gaps, st.done, esp_err_to_name(st.error));
    return 0;
}
#else
void ls_lr_tcp_start(void) {}
int ls_lr_tcp_command(int argc, char **argv)
{
    (void)argc; (void)argv;
    puts("lrtcp: requires CONFIG_LS_LR_TCP");
    return 1;
}
#endif
