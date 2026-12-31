/* SPDX-License-Identifier: GPL-3.0-only */
#include "receiver.h"
#include "history.h"
#include "lakeshark_app.h"
#include "lap_fft.h"
#include "lap_rxwhy.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <math.h>

enum { PROBE_MS = 2000, HANG_MS = 2200, READ_PAIRS = 2048 };
struct pager_receiver pager_rx;
#define rx pager_rx
static int radio_at = -1;               /* its index in lap_radio_list */
static int session, channel, replay, radio_cursor;
static lap_radio_info_t radio;
static unsigned decoder_rate, source_flags;
static uint32_t last_data, retry;
static uint64_t expected, received, last_evidence;
static bool started;
static int packet;
static uint32_t chip_open_ms, chip_last;
enum { CHIP_SYNC = 0x7CD215D8u, CHIP_DEVIATION = 4500, CHIP_BANDWIDTH = 11700, CHIP_BYTES = 64 };
#define replay_done rx.ended   /* a replay finished or failed: MODE goes back to live */
static int16_t iq[2*READ_PAIRS];
static int most_lanes, idle_looks[PAGER_LANES];
static uint32_t round_at, load_at, load_ms;
enum { BINS = 512, LINES = 24 };
static lap_fft_t fft;
static float line[BINS];
static int lines;
static lap_pager_t *ear[PAGER_LANES];     /* in the app's heap, 89 KB each */
static float fast_log2(float x);

static void page(void *user, const lap_pager_page_t *p);
static void drop_lanes(void)
{
    for (int i = 1; i < PAGER_LANES; ++i) { rx.lane_hz[i] = 0; idle_looks[i] = 0; }
    rx.lanes = 1;
    lines = 0;
    memset(line,0,sizeof(line));
}

static void reset_stream(void)
{
    drop_lanes();
    started = false;
    decoder_rate = 0;
    rx.holding = false;
    received = last_evidence = 0;
    memset(&rx.air,0,sizeof(rx.air));
    rx.peak_db = -150;
    last_data = lap_millis();
}

static void close_source(void)
{
    if (replay > 0) lap_replay_close(replay);
    if (channel > 0) lap_rx_channel_close(channel);
    if (session > 0) lap_rx_close(session);
    if (packet > 0) lap_packet_close(packet);
    replay = channel = session = packet = 0;
    rx.chip = false;
    reset_stream();
}

typedef struct { uint8_t version, source, polarity, mode, automatic, pad[3]; uint32_t hz; } saved_t;

static void save_settings(void)
{
    const saved_t s = { 2, (uint8_t)rx.source, (uint8_t)rx.polarity, (uint8_t)rx.mode, rx.automatic, {0}, rx.hz };
    lap_settings_set("pagers", &s, sizeof(s));
}

void pager_rx_enter(void)
{
    memset(&rx,0,sizeof(rx));
    rx.count = pager_plan_init();
    rx.automatic = true;
    rx.mode = LAP_PAGER_ALL;
    rx.hz = pager_plan[0].hz;
    rx.gain = LAP_GAIN_AUTO;
    rx.round = 1;
    round_at = lap_millis();
    most_lanes = 0;
    while (most_lanes < PAGER_LANES && (ear[most_lanes] = malloc(lap_pager_bytes()))) lap_pager_init(ear[most_lanes++],0,0,LAP_PAGER_ALL,page,NULL);
    load_at = load_ms = 0;
    lap_fft_init(&fft,BINS);
    saved_t s;
    if (lap_settings_get("pagers", &s, sizeof(s)) == (int)sizeof(s) && (s.version == 1 || s.version == 2)) {
        if (s.source <= PAGER_SRC_CHIP) rx.source = s.source;
        if (s.polarity <= PAGER_POL_INVERTED) rx.polarity = s.polarity;
        if (s.version == 2 && s.mode <= LAP_PAGER_6400_4) rx.mode = s.mode;
        rx.automatic = s.automatic != 0;
        if (!rx.automatic && s.hz) { rx.hz = s.hz; rx.index = pager_plan_find(s.hz); }
    }
    rx.inverted = rx.polarity == PAGER_POL_INVERTED;
    session = channel = replay = radio_cursor = packet = 0;
    replay_done = false;
    retry = 0;
    reset_stream();
    strcpy(rx.status,"Finding receiver");
}
void pager_rx_leave(void)
{
    close_source();
    for (int i = 0; i < PAGER_LANES; ++i) { free(ear[i]); ear[i] = NULL; }
}
const lap_pager_signal_t *pager_rx_signal(int lane)
{
    static const lap_pager_signal_t none;
    if (ear[lane]) return lap_pager_signal(ear[lane]);
    return &none;
}
static void set_frequency(uint32_t hz);

static void fault(int e, const char *reason)
{
    rx.error = e;
    if (reason) snprintf(rx.status,sizeof(rx.status),"%s",reason);
    else lap_rx_why(rx.status,sizeof(rx.status),e,radio_at);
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
    if (packet > 0) {
        lap_packet_close(packet);
        packet = 0;
        rx.chip = false;
        retry = lap_millis();
    }
    if (session > 0) {
        int e = lap_rx_tune(session,hz);
        if (e < 0) fault(e,NULL);
    }
}

void pager_rx_manual(uint32_t hz, int mode)
{
    rx.automatic = false;
    rx.mode = mode;
    set_frequency(hz);
    save_settings();
}

void pager_rx_auto(void)
{
    rx.automatic = true;
    set_frequency(pager_plan[rx.index < 0 ? 0 : rx.index].hz);
    save_settings();
}

void pager_rx_set_source(int source)
{
    rx.source = source < PAGER_SRC_AUTO || source > PAGER_SRC_CHIP ? PAGER_SRC_AUTO : source;
    if (!rx.replay) close_source();
    rx.error = 0;
    retry = lap_millis();
    save_settings();
}

void pager_rx_set_polarity(int polarity)
{
    rx.polarity = polarity < PAGER_POL_BOTH || polarity > PAGER_POL_INVERTED ? PAGER_POL_BOTH : polarity;
    rx.inverted = rx.polarity == PAGER_POL_INVERTED;
    if (packet > 0) { close_source(); retry = lap_millis(); }
    save_settings();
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

/* user: the number of the lane it came from. */
static void page(void *user, const lap_pager_page_t *p)
{
    const int lane = (int)(intptr_t)user;
    const uint32_t hz = lane ? rx.lane_hz[lane] : rx.hz;
    pager_history_add(p,hz,source_flags);
    const int i = lane ? pager_plan_find(hz) : rx.index;
    if (i < 0) return;
    ++pager_plan[i].pages;
    if (p->protocol == LAP_PAGER_FLEX) pager_plan[i].flex = true; else pager_plan[i].pocsag = true;
}

/* The next channel worth a stop: this round has not measured it, or it measured
   a carrier there that no lane had time for. */
static void next_stop(void)
{
    int i = rx.index;
    ++rx.stops;
    for (int k = 0; k < rx.count; ++k) {
        if (++i >= rx.count) {
            i = 0;
            ++rx.round;
            rx.round_ms = lap_since(lap_millis(),round_at);
            rx.round_stops = rx.stops;
            rx.stops = 0;
            round_at = lap_millis();
        }
        if (pager_plan[i].round != rx.round) break;
    }
    set_frequency(pager_plan[i].hz);
}

static void open_lane(int lane, uint32_t hz)
{
    rx.lane_hz[lane] = hz;
    idle_looks[lane] = 0;
    lap_pager_init(ear[lane],decoder_rate,(int)((int64_t)hz-(int64_t)rx.hz),rx.automatic || rx.replay ? LAP_PAGER_ALL : rx.mode,page,(void *)(intptr_t)lane);
    const int i = pager_plan_find(hz);
    if (i >= 0) ++pager_plan[i].visits;
}

/* The channels of the plan inside the stream, each against the noise between
   them: 24 lines of 512 make one look, about a tenth of the time. The strongest
   two beside the tuned one get a decoder of their own. */
static void look_around(int n)
{
    static float power[BINS], sorted[64];
    for (int at = 0; at + BINS <= n && lines < LINES; at += 4*BINS, ++lines) {
        lap_fft_power(&fft,iq+2*at,power);
        for (int k = 0; k < BINS; ++k) line[k] += power[k];
    }
    if (lines < LINES) return;
    lines = 0;
    const float hz = (float)decoder_rate/BINS;
    const int reach = (int)(0.42f*BINS), half = (int)(5000/hz) + 1;
    rx.reach = (uint32_t)(reach*hz);
    /* the noise: a low one of 64 places across the part that is flat */
    for (int i = 0; i < 64; ++i) {
        const int k = BINS/2 - reach + i*(2*reach - 3)/63;
        const float v = (line[k] + line[k+1] + line[k+2])/3;
        int at = i;
        while (at > 0 && sorted[at-1] > v) { sorted[at] = sorted[at-1]; --at; }
        sorted[at] = v;
    }
    const float noise = sorted[16]*1.12f;
    int near[PAGER_LANES] = {0};
    float level[PAGER_LANES] = {0};
    const uint32_t now = lap_millis();
    for (int i = 0; i < rx.count && noise > 0; ++i) {
        pager_channel_t *c = &pager_plan[i];
        const int64_t off = (int64_t)c->hz - (int64_t)rx.hz;
        const int mid = BINS/2 + (int)((float)off/hz + (off < 0 ? -0.5f : 0.5f));
        if (off > 2000000 || off < -2000000 || mid - half < BINS/2 - reach || mid + half > BINS/2 + reach) continue;
        float sum = 0;
        for (int k = -half; k <= half; ++k) if (mid + k != BINS/2) sum += line[mid+k];  /* without the radio's own DC */
        const float over = 3.0103f*fast_log2(sum/((float)(2*half + (off <= -half*hz || off >= half*hz))*noise));
        c->over = over > 0 ? over : 0;
        if (c->over > c->top) c->top = c->over;
        c->looks++;
        c->looked = now;
        if (i == rx.index) continue;
        bool open = false;
        for (int l = 1; l < PAGER_LANES; ++l) if (rx.lane_hz[l] == c->hz) { open = true; idle_looks[l] = c->over < 2 ? idle_looks[l] + 1 : 0; }
        if (open || c->over < 6) { c->round = rx.round; continue; }
        for (int l = 1; l < PAGER_LANES; ++l) if (c->over > level[l]) {
            for (int m = PAGER_LANES-1; m > l; --m) { level[m] = level[m-1]; near[m] = near[m-1]; }
            level[l] = c->over;
            near[l] = i;
            break;
        }
    }
    memset(line,0,sizeof(line));
    rx.lanes = 1;
    /* A sender that comes and goes keeps its lane: opened again with every
       burst it would miss the start each time. Only a new one takes an old one's. */
    for (int l = 1, take = 1; l < PAGER_LANES; ++l) {
        if (l >= most_lanes) { rx.lane_hz[l] = 0; }
        else if (take < PAGER_LANES && level[take] > 0 && (!rx.lane_hz[l] || idle_looks[l] > 100)) open_lane(l,pager_plan[near[take++]].hz);
        rx.lanes += rx.lane_hz[l] != 0;
    }
}

static unsigned chip_baud(void)
{
    if (rx.automatic) return 1200;
    return rx.mode == LAP_PAGER_512 ? 512 : rx.mode == LAP_PAGER_2400 ? 2400 : 1200;
}

static bool open_chip(const lap_radio_info_t *list, int n)
{
    if (!rx.automatic && rx.mode >= LAP_PAGER_1600_2) {
        strcpy(rx.status,"FLEX needs an I/Q radio");
        return false;
    }
    for (int i = 0; i < n; ++i) {
        const lap_radio_info_t *r = &list[i];
        lap_radio_modes_t m;
        if (!r->present || lap_radio_modes(i,&m) < 0 || !(m.modes & LAP_MODE_FSK)) continue;
        if (r->max_hz && (rx.hz < r->min_hz || rx.hz > r->max_hz)) continue;
        const lap_packet_config_t c = {.size=sizeof(c),.version=1,.frequency_hz=rx.hz,.bitrate=chip_baud(),
            .bandwidth_hz=CHIP_BANDWIDTH,.deviation_hz=CHIP_DEVIATION,
            .sync_word=rx.inverted ? ~(uint32_t)CHIP_SYNC : (uint32_t)CHIP_SYNC,.preamble=32,
            .modulation=LAP_MOD_FSK,.sync_bits=32,.payload_bytes=CHIP_BYTES};
        const int h = lap_packet_open(i,&c);
        if (h <= 0) { rx.error = h; continue; }
        packet = h;
        radio = *r;
        rx.chip = true;
        rx.waiting = false;
        rx.error = 0;
        rx.rate = 0;
        snprintf(rx.radio,sizeof(rx.radio),"%s",r->name);
        snprintf(rx.status,sizeof(rx.status),"LoRa chip, POCSAG %u%s",chip_baud(),rx.inverted ? " inv" : "");
        source_flags = PAGER_FROM_CHIP;
        lap_pager_init(ear[0],0,0,LAP_PAGER_ALL,page,NULL);
        decoder_rate = chip_baud();
        started = true;
        if (rx.index >= 0) { ++pager_plan[rx.index].visits; pager_plan[rx.index].round = rx.round; }
        chip_open_ms = chip_last = lap_millis();
        return true;
    }
    return false;
}

static void chip_tick(uint32_t now)
{
    uint8_t b[LAP_PACKET_MAX];
    bool heard = false;
    for (int k = 0; k < 8; ++k) {
        lap_packet_meta_t m = {.size=sizeof(m),.version=1};
        const int n = lap_packet_read(packet,b,sizeof(b),&m);
        if (n == 0 || n == LAP_RX_EAGAIN) break;
        if (n < 0) { fault(n,"The LoRa chip stopped answering"); return; }
        if (m.rssi_tenths_dbm != INT16_MIN) rx.peak_db = m.rssi_tenths_dbm/10;
        received += (uint64_t)n;
        lap_pager_batch(ear[0],b,n,(int)chip_baud(),rx.inverted);
        heard = true;
    }
    if (heard) {
        if (!rx.holding && rx.index >= 0) ++pager_plan[rx.index].holds;
        rx.holding = true;
        chip_last = now;
    } else if (rx.holding && lap_since(now,chip_last) > HANG_MS) {
        lap_pager_flush(ear[0]);
        rx.holding = false;
    }
    snprintf(rx.status,sizeof(rx.status),"%s on the LoRa chip%s",rx.holding ? "Pager activity" : "Listening",rx.inverted ? ", inv" : "");
    if (rx.holding) return;
    const uint32_t open = lap_since(now,chip_open_ms);
    const uint32_t flip = rx.automatic ? PROBE_MS/2 : 4000;
    if (rx.polarity == PAGER_POL_BOTH && open >= flip && (!rx.automatic || !rx.inverted)) {
        rx.inverted = !rx.inverted;
        close_source();
        retry = now;
        return;
    }
    if (rx.automatic && open >= (rx.polarity == PAGER_POL_BOTH ? PROBE_MS/2 : PROBE_MS)) {
        if (rx.polarity == PAGER_POL_BOTH) rx.inverted = false;
        next_stop();
    }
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
    strcpy(rx.status,rx.source == PAGER_SRC_CHIP ? "Waiting for the LoRa chip" : "Waiting for a free I/Q radio");
    rx.waiting = true;
    for (int k = 0; rx.source != PAGER_SRC_CHIP && k < n; ++k) {
        int i = (radio_cursor+k)%n;
        lap_radio_info_t *r = &list[i];
        if (!r->present || r->busy || !(r->features & LAP_RXF_IQ) || rx.hz < r->min_hz || rx.hz > r->max_hz) continue;
        cfg.rate_hz = r->min_rate;
        if (r->min_rate <= 256000 && r->max_rate >= 256000) cfg.rate_hz = 256000;
        cfg.flags = cfg.rate_hz > 512000 ? LAP_RX_SPECTRUM_ONLY : 0;
        session = lap_rx_open(i,&cfg);
        if (session > 0) {
            radio = *r;
            radio_at = i;
            rx.gain = cfg.gain_tenths_db;
            rx.rate = cfg.rate_hz;
            rx.error = 0;
            rx.waiting = false;
            radio_cursor = i+1;
            snprintf(rx.radio,sizeof(rx.radio),"%s",r->name);
            strcpy(rx.status,"Opening receiver");
            source_flags = 0;
            last_data = lap_millis();
            return;
        }
        rx.error = session;
    }
    if (rx.source != PAGER_SRC_IQ && !open_chip(list,n) && rx.source == PAGER_SRC_AUTO && !rx.error)
        strcpy(rx.status,"No free I/Q radio or LoRa chip");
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
    return e + (-0.34484843f * m + 2.02466578f) * m - 1.67487759f;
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
        const bool same = started && decoder_rate == m.rate_hz && !(m.flags & LAP_IQ_RETUNED);
        if (started) ++rx.gaps;
        else if (rx.index >= 0) ++pager_plan[rx.index].visits;
        if (same) for (int l = 0; l < PAGER_LANES; ++l) if (!l || rx.lane_hz[l]) lap_pager_cut(ear[l]);
        decoder_rate = m.rate_hz;
        if (!same) lap_pager_init(ear[0],decoder_rate,0,rx.automatic || rx.replay ? LAP_PAGER_ALL : rx.mode,page,NULL);
        started = true;
        rx.lane_hz[0] = rx.hz;
        if (rx.index >= 0) pager_plan[rx.index].round = rx.round;
        for (int l = 1; l < PAGER_LANES; ++l) if (!same && rx.lane_hz[l]) open_lane(l,rx.lane_hz[l]);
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
    look_around(n);
    bool evidence = lap_pager_iq(ear[0],iq,n);
    for (int l = 1; l < PAGER_LANES; ++l) if (rx.lane_hz[l] && lap_pager_iq(ear[l],iq,n)) {
        const int i = pager_plan_find(rx.lane_hz[l]);
        if (i >= 0 && !pager_plan[i].holds) pager_plan[i].holds = 1;
        evidence = true;
    }
    if (evidence) {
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
    if (!ear[0]) { rx.error = LAP_RX_ENOMEM; strcpy(rx.status,"No memory for a decoder"); return; }
    if (replay_done) return;
    if (packet > 0) { chip_tick(now); return; }
    if (session <= 0) {
        if ((int32_t)(now-retry) >= 0) {
            retry = now+250;
            open_source();
        }
        return;
    }
    int st = lap_rx_state(session);
    if (st < 0) { fault(st,NULL); return; }
    if (st != LAP_RX_RUNNING) return;
    if (rx.replay && replay <= 0) {
        replay = lap_replay_open("fixture.lsr");
        if (replay < 0) fault(replay,"fixture.lsr does not open");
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
        else if (h != LAP_RX_EAGAIN && h != LAP_RX_EBUSY) fault(h,NULL);
        return;
    }
    if (!channel) lap_rx_status(session,&rx.air);
    int n = 0;
    for (int blocks = 0; blocks < 32; ++blocks) {
        lap_iq_meta_t m;
        n = read_block(&m);
        if (n <= 0) break;
        consume(n,m);
    }
    /* Decoding for a second takes more than 400 ms of it: one channel less. */
    load_ms += lap_since(lap_millis(),now);
    if (lap_since(now,load_at) >= 1000) {
        if (load_at && load_ms > 400 && most_lanes > 1) --most_lanes;
        load_at = now;
        load_ms = 0;
    }
    if (n < 0 && n != LAP_RX_EAGAIN) { fault(n,NULL); return; }
    if (rx.replay) {
        lap_record_status_t rs;
        if (!lap_replay_status(replay,&rs)) {
            if (rs.error || (rs.format && rs.format != LAP_RECORD_IQ16)) {
                fault(rs.error ? rs.error : LAP_IO_EFORMAT,"fixture.lsr is not a recording"); return;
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
    if ((int32_t)(now-last_data) > 3000) { fault(LAP_RX_EIO,"The radio gives no samples here"); return; }
    /* The level comes from the samples themselves: asking the LR2021 for a
       spectrum while it streamed stopped its I/Q after three blocks. */
    if (rx.holding && (received-last_evidence)*1000 >= (uint64_t)decoder_rate*HANG_MS)
        rx.holding = false;
    strcpy(rx.status,!started ? "Tuning" : rx.holding ? "Pager activity" : "Listening");
    if (rx.automatic && started && !rx.holding && received*1000 >= (uint64_t)decoder_rate*PROBE_MS)
        next_stop();
}
