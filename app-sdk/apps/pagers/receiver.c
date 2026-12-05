/* SPDX-License-Identifier: GPL-3.0-only */
#include "receiver.h"
#include "history.h"
#include "lakeshark_app.h"
#include <string.h>
#include <stdio.h>
#include <math.h>

enum { PROBE_MS = 2000, HANG_MS = 2200, READ_PAIRS = 2048 };
struct pager_receiver pager_rx;
#define rx pager_rx
static int session, channel, replay, radio_cursor;
static lap_radio_info_t radio;
static unsigned decoder_rate, source_flags;
static uint32_t last_data, retry, spectrum_at;
static uint64_t expected, received, last_evidence;
static bool started;
#define replay_done rx.ended   /* a replay finished or failed: MODE goes back to live */
static int16_t iq[2*READ_PAIRS];

static void reset_stream(void)
{
    started = false;
    decoder_rate = 0;
    rx.holding = false;
    received = last_evidence = 0;
    rx.peak_db = -150;
    last_data = lap_millis();
}

static void close_source(void)
{
    if (replay > 0) lap_replay_close(replay);
    if (channel > 0) lap_rx_channel_close(channel);
    if (session > 0) lap_rx_close(session);
    replay = channel = session = 0;
    reset_stream();
}

void pager_rx_enter(void)
{
    memset(&rx,0,sizeof(rx));
    rx.count = pager_plan_init();
    rx.automatic = true;
    rx.mode = PAGER_1200;
    rx.hz = pager_plan[0].hz;
    rx.gain = LAP_GAIN_AUTO;
    session = channel = replay = radio_cursor = 0;
    replay_done = false;
    retry = 0;
    reset_stream();
    strcpy(rx.status,"Finding receiver");
}
void pager_rx_leave(void) { close_source(); }

static void fault(int e, const char *reason)
{
    rx.error = e;
    snprintf(rx.status,sizeof(rx.status),"%s",reason);
    close_source();
    if (rx.replay) replay_done = true;
    retry = lap_millis()+750;
}

static void set_frequency(uint32_t hz)
{
    if (rx.replay) close_source();
    rx.replay = replay_done = false;
    rx.index = pager_plan_find(hz);
    rx.hz = hz;
    reset_stream();
    if (session > 0) {
        int e = lap_rx_tune(session,hz);
        if (e < 0) fault(e,"Tune failed");
    }
}

void pager_rx_manual(uint32_t hz, int mode)
{
    rx.automatic = false;
    rx.mode = mode;
    set_frequency(hz);
}

void pager_rx_auto(void)
{
    rx.automatic = true;
    set_frequency(pager_plan[rx.index < 0 ? 0 : rx.index].hz);
}

void pager_rx_fixture(void)
{
    close_source();
    rx.replay = true;
    rx.waiting = false;
    replay_done = rx.automatic = false;
    rx.index = -1;
    rx.hz = 929612500;
    rx.error = 0;
    retry = lap_millis();
    strcpy(rx.radio,"LSR2");
    strcpy(rx.status,"Opening fixture.lsr");
}

static void page(void *unused, const pager_page_t *p)
{
    (void)unused;
    pager_history_add(p,rx.hz,source_flags);
    if (rx.index >= 0) ++pager_plan[rx.index].pages;
}

static void open_source(void)
{
    lap_rx_config_t cfg = {.center_hz=rx.hz,.gain_tenths_db=LAP_GAIN_AUTO,.rate_hz=125000};
    if (rx.replay) {
        session = lap_rx_open(-1,&cfg);
        if (session < 0 && session != LAP_RX_EBUSY) fault(session,"Replay receiver");
        return;
    }
    lap_radio_info_t list[LAP_RADIOS_MAX];
    int n = lap_radio_list(list,LAP_RADIOS_MAX);
    strcpy(rx.status,"Waiting for a free I/Q radio");
    rx.waiting = true;
    for (int k = 0; k < n; ++k) {
        int i = (radio_cursor+k)%n;
        lap_radio_info_t *r = &list[i];
        if (!r->present || r->busy || !(r->features & LAP_RXF_IQ) || rx.hz < r->min_hz || rx.hz > r->max_hz) continue;
        cfg.rate_hz = r->min_rate;
        if (r->min_rate <= 256000 && r->max_rate >= 256000) cfg.rate_hz = 256000;
        cfg.flags = cfg.rate_hz > 512000 ? LAP_RX_SPECTRUM_ONLY : 0;
        session = lap_rx_open(i,&cfg);
        if (session > 0) {
            radio = *r;
            rx.gain = cfg.gain_tenths_db;
            rx.rate = cfg.rate_hz;
            rx.error = 0;
            rx.waiting = false;
            radio_cursor = i+1;
            snprintf(rx.radio,sizeof(rx.radio),"%s",r->name);
            strcpy(rx.status,"Opening receiver");
            last_data = lap_millis();
            return;
        }
        rx.error = session;
    }
}

void pager_rx_set_gain(int gain)
{
    if (rx.replay || session <= 0 || !(radio.features & LAP_RXF_GAIN)) { rx.error = LAP_RX_EUNSUPPORTED; return; }
    int e = lap_rx_gain(session,gain);
    if (e < 0) { rx.error = e; return; }
    rx.gain = gain;
    rx.error = 0;
}

void pager_rx_set_rate(unsigned rate)
{
    if (rx.replay || session <= 0 || !(radio.features & LAP_RXF_RATE)) { rx.error = LAP_RX_EUNSUPPORTED; return; }
    /* Keep the open session in its original raw or channelized configuration. */
    if ((rx.rate > 512000) != (rate > 512000)) { rx.error = LAP_RX_ERANGE; return; }
    int e = lap_rx_rate(session,rate);
    if (e < 0) { rx.error = e; return; }
    if (channel > 0) { lap_rx_channel_close(channel); channel = 0; }
    rx.rate = rate;
    rx.error = 0;
    reset_stream();
}

/* log2 from the float's own exponent and a two-term fit of its mantissa:
   about 0.1 dB, and no libm (card apps do not get log10f). */
static float fast_log2(float x)
{
    union { float f; uint32_t u; } v = { x };
    const float e = (float)(int)((v.u >> 23) & 255) - 127.0f;
    v.u = (v.u & 0x007FFFFFu) | 0x3F800000u;                 /* mantissa in [1, 2) */
    const float m = v.f;
    return e + (-0.34484843f * m + 2.02466578f) * m - 0.67487759f;
}

static void consume(int n, lap_iq_meta_t m)
{
    if (rx.replay) {
        if (!(m.flags & LAP_IQ_REPLAY)) return;
        if (!started || rx.hz != m.center_hz) {
            rx.hz = (uint32_t)m.center_hz;
            rx.index = pager_plan_find(rx.hz);
            reset_stream();
        }
    } else {
        /* A retune is asynchronous: blocks from the old frequency are skipped.
           Receivers report their centre on their own synthesizer step (the
           LR2021 was never exactly the asked-for hertz, and every block was
           thrown away), so near enough is the same channel: pager channels
           are 12.5 kHz apart at the closest. */
        const int64_t off = (int64_t)m.center_hz - (int64_t)rx.hz;
        if (off > 4000 || off < -4000) return;
    }
    if (m.rate_hz < 16000) return;
    bool seam = (m.flags & (LAP_IQ_GAP|LAP_IQ_RETUNED)) || expected != m.first_sample;
    if (!started || decoder_rate != m.rate_hz || seam) {
        if (started) ++rx.gaps;
        else if (rx.index >= 0) ++pager_plan[rx.index].visits;
        decoder_rate = m.rate_hz;
        pager_decoder_reset(decoder_rate,rx.automatic || rx.replay ? PAGER_ALL : rx.mode,page,NULL);
        started = true;
    }
    expected = m.first_sample+n;
    source_flags = m.flags;
    last_data = lap_millis();
    received += n;
    {
        float pw = 0;
        for (int i = 0; i < n; i += 8) { const float a = iq[2 * i], b = iq[2 * i + 1]; pw += a * a + b * b; }
        const float mean = pw / (float)((n + 7) / 8) / (32768.0f * 32768.0f);
        rx.peak_db = mean > 1e-12f ? (int)(3.0103f * fast_log2(mean)) : -120;
    }
    if (pager_decoder_iq(iq,n)) {
        if (!rx.holding && rx.index >= 0) ++pager_plan[rx.index].holds;
        rx.holding = true;
        last_evidence = received;
    }
}

static int read_block(lap_iq_meta_t *m)
{
    if (!channel) return lap_rx_read(session,iq,READ_PAIRS,m);
    lap_iq_meta2_t cm;
    int n = lap_rx_channel_read(channel,iq,READ_PAIRS,&cm,sizeof(cm));
    if (n > 0) *m = (lap_iq_meta_t){cm.first_sample,cm.center_hz,cm.rate_hz,cm.flags};
    return n;
}

void pager_rx_tick(void)
{
    uint32_t now = lap_millis();
    if (replay_done) return;
    if (session <= 0) {
        if ((int32_t)(now-retry) >= 0) {
            retry = now+250;
            open_source();
        }
        return;
    }
    int st = lap_rx_state(session);
    if (st < 0) { fault(st,"Receiver failed"); return; }
    if (st != LAP_RX_RUNNING) return;
    if (rx.replay && replay <= 0) {
        replay = lap_replay_open("fixture.lsr");
        if (replay < 0) fault(replay,"Open fixture.lsr");
        return;
    }
    if (!rx.replay && rx.rate > 512000 && !channel) {
        lap_rx_status_t status;
        if (lap_rx_status(session,&status) < 0) return;
        unsigned rate = status.rate_hz;
        if (!rate) return;
        unsigned div = 1;
        for (unsigned d = 2; d <= 64 && rate/d >= 32000; ++d) if (!(rate%d)) div = d;
        lap_channel_config_t cfg = {sizeof(cfg),1,0,rate/div,15000};
        int h = lap_rx_channel_open(session,&cfg);
        if (h > 0) channel = h;
        else if (h != LAP_RX_EAGAIN && h != LAP_RX_EBUSY) fault(h,"I/Q channel failed");
        return;
    }
    int n = 0;
    for (int blocks = 0; blocks < 32; ++blocks) {
        lap_iq_meta_t m;
        n = read_block(&m);
        if (n <= 0) break;
        consume(n,m);
    }
    if (n < 0 && n != LAP_RX_EAGAIN) { fault(n,"I/Q read failed"); return; }
    if (rx.replay) {
        lap_record_status_t rs;
        if (!lap_replay_status(replay,&rs)) {
            if (rs.error || (rs.format && rs.format != LAP_RECORD_IQ16)) {
                fault(rs.error ? rs.error : LAP_IO_EFORMAT,"Invalid fixture.lsr"); return;
            }
            if (rs.state == LAP_IO_DONE && !n) {
                close_source(); replay_done = true; strcpy(rx.status,"Replay complete"); return;
            }
        }
        strcpy(rx.status,"Replaying fixture.lsr");
        return;
    }
    /* signed: a block read this tick sets last_data after `now` was taken,
       and the unsigned difference wrapped and faulted every live stream */
    if ((int32_t)(now-last_data) > 3000) { fault(LAP_RX_EIO,"No samples at requested tune"); return; }
    /* The level comes from the samples themselves: asking the LR2021 for a
       spectrum while it streamed stopped its I/Q after three blocks. */
    if (rx.holding && (received-last_evidence)*1000 >= (uint64_t)decoder_rate*HANG_MS)
        rx.holding = false;
    strcpy(rx.status,!started ? "Tuning" : rx.holding ? "Pager activity" : "Listening");
    if (rx.automatic && started && !rx.holding && received*1000 >= (uint64_t)decoder_rate*PROBE_MS)
        set_frequency(pager_plan[(rx.index+1)%rx.count].hz);
}
