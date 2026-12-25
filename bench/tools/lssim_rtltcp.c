#include "rtltcp_server.h"
#include "ls_lora.h"

#include "esp_timer.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static rtltcp_status_t st = { .port = 1234, .hz = 433920000u };
static rtltcp_watch_t watch;

/* A block as a receiver would send it: noise, a few steady carriers, one
   wide station that wanders with its sound. The watch and the spectrum are
   the firmware's own. */
rtltcp_watch_t *rtltcp_watch(void)
{
    if (!st.client) return &watch;
    static double ph[5], tone;
    static const double at[5] = { -0.36, -0.21, 0.0, 0.17, 0.41 }, amp[5] = { 9, 22, 40, 5, 14 };
    uint8_t iq[RTLTCP_FFT_N * 2];
    for (int i = 0; i < RTLTCP_FFT_N; i++) {
        double a = 0, b = 0;
        tone += 0.021;
        for (int k = 0; k < 5; k++) {
            ph[k] += 6.283185 * (at[k] + (k == 2 ? 0.045 * sin(tone) * sin(tone * 0.13) : 0));
            a += amp[k] * cos(ph[k]); b += amp[k] * sin(ph[k]);
        }
        a += rand() % 9 - 4; b += rand() % 9 - 4;
        iq[2 * i] = (uint8_t)(127.5 + a); iq[2 * i + 1] = (uint8_t)(127.5 + b);
    }
    rtltcp_watch_iq(&watch, iq, sizeof(iq));
    return &watch;
}
bool rtltcp_set_only(const char *ip)
{
    snprintf(st.only, sizeof(st.only), "%s", ip ? ip : "");
    return true;
}
static void seed_story(void)
{
    const uint32_t now = (uint32_t)(esp_timer_get_time() / 1000000), t0 = now > 74 ? now - 74 : 0;
    memset(&watch, 0, sizeof(watch));
    rtltcp_watch_visit(&watch, t0 > 9 ? t0 - 9 : 0, 0x3401a8c0u, 312, 611000000ull);
    rtltcp_watch_visit(&watch, t0 > 4 ? t0 - 4 : 0, 0x1401a8c0u, 1870, 7300000000ull);
    rtltcp_watch_log(&watch, t0, RTLTCP_LOG_CAME, 0, 0x1401a8c0u);
    rtltcp_watch_log(&watch, t0, RTLTCP_SET_SAMPLE_RATE, RTLTCP_ACT_RATE, st.rate_hz);
    rtltcp_watch_log(&watch, t0, RTLTCP_SET_GAIN_MODE, RTLTCP_ACT_GAIN, 1);
    rtltcp_watch_log(&watch, t0 + 1, RTLTCP_SET_GAIN, RTLTCP_ACT_GAIN, 296);
    rtltcp_watch_log(&watch, t0 + 20, RTLTCP_SET_BIAS_TEE, RTLTCP_ACT_IGNORED, 1);
    rtltcp_watch_log(&watch, t0 + 31, RTLTCP_LOG_TURNED, 0, 0x3401a8c0u);
    for (int i = 0; i < 14; i++) rtltcp_watch_log(&watch, t0 + 60, RTLTCP_SET_FREQUENCY, RTLTCP_ACT_TUNE, st.hz - 100000u * (13u - i));
    for (int i = 0; i < 74; i++) rtltcp_watch_rate(&watch, i < 2 ? 0 : i == 40 || i == 41 ? st.bytes_per_s / 3 : st.bytes_per_s - (uint32_t)(rand() % 90000));
}

void lssim_rtltcp_seed(const char *mode)
{
    memset(&st, 0, sizeof(st));
    st.port = 1234;
    st.hz = 433920000u;
    st.rtl_present = !mode || strcmp(mode, "none");
    st.rtl = ls_lora_chip() != LS_LORA_CHIP_LR20XX;     /* as the server: one this board can have */
    snprintf(st.ip, sizeof(st.ip), "192.168.1.57");
    if (!mode || !strcmp(mode, "off") || !strcmp(mode, "none")) return;
    st.on = true;
    st.listening = true;
    if (!strcmp(mode, "listen")) return;
    st.client = true;
    st.streaming = true;
    snprintf(st.peer, sizeof(st.peer), "192.168.1.20");
    st.seconds = 74;
    st.commands = 9;
    st.sent_bytes = 148000000ull;
    st.rate_hz = 1024000u;
    st.bytes_per_s = 1950000u;
    if (!strcmp(mode, "rtl")) {
        st.rtl = true;
        st.hz = 98500000u;
        st.rate_hz = 2048000u;
        st.bytes_per_s = 3900000u;
        st.gain_manual = true;
        st.gain_tenths = 296;
    }
    if (!strcmp(mode, "drops")) {
        st.dropped_bytes = 81920u;
        st.gaps = 3;
        st.refused_clients = 2;
        st.refused_commands = 1;
        snprintf(st.note, sizeof(st.note), "98500000 Hz is outside the LR2021 range");
    }
    seed_story();
}

bool rtltcp_start(uint16_t port, bool rtl, char *why, size_t why_len)
{
    if (port) st.port = port;
    st.on = true;
    st.listening = true;
    st.rtl = rtl;
    (void)why;
    (void)why_len;
    return true;
}

void rtltcp_stop(void)
{
    st.on = st.listening = st.client = st.streaming = false;
}

bool ls_rtltcp_running(void)
{
    return st.on;
}

bool rtltcp_set_source(bool rtl)
{
    if (st.client) return false;
    st.rtl = rtl;
    return true;
}

bool rtltcp_set_port(uint16_t port)
{
    if (st.on || !port) return false;
    st.port = port;
    return true;
}

void rtltcp_get_status(rtltcp_status_t *out)
{
    *out = st;
}
