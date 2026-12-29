/* A made-up coprocessor behind the real driver (c6_sdr.c) and the real
   registry. Its session code is the one that runs on the ESP32-C6
   (c6_firmware/sdr/ls_c6sdr.c); only the radio, the link and the clock are
   made up here. Time is virtual, so every run is the same.

   What the air holds is synthetic: nothing in here was received. */
#ifndef C6_SDR_SIM_H
#define C6_SDR_SIM_H
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "c6_sdr.h"
#include "ls_c6sdr.h"

#define SIM_Q 512
#define SIM_PAIRS 16380
typedef struct { uint64_t at; size_t n; uint8_t *m; } sim_msg_t;

/* ---- the air ---------------------------------------------------------- */
enum { AIR_TONE = 1, AIR_WIFI, AIR_BLE, AIR_ZIGBEE, AIR_OVEN };
typedef struct {
    int kind;
    double hz, dbfs;                     /* centre; level in the look at gain step 40 */
    uint64_t start_us, period_us, len_us;/* bursts; period 0: always */
} air_t;

typedef struct {
    /* two clocks that agree: what the P4 has seen, how far the C6 has worked */
    uint64_t now, c6;
    bool wake[2];
    /* C6 */
    ls_c6sdr_t s;
    ls_c6sdr_hello_t about;
    bool c6_dead, no_looks_code, fail_tune;
    uint32_t boots;
    void (*replay)(uint32_t *,unsigned,uint64_t);
    uint32_t words[SIM_PAIRS];
    uint32_t khz; int gain;
    /* state the C6 has to bring back */
    struct { bool monitor, taken; int channel, gain_forced; bool bank; } radio;
    int claims, restores, tones, points, packets;
    uint8_t payload[32];
    unsigned channel, backoff, extra;
    bool carrier, fail_tx, drop_pulses, drop_report;
    uint64_t off_at;
    uint32_t *cancel_at_tone;
    bool bank_in_use;
    int confirms;
    /* the link */
    sim_msg_t to_c6[SIM_Q], to_p4[SIM_Q];
    unsigned in_n, out_n;
    uint64_t link_free;
    double link_mbs;                     /* megabytes a second */
    uint64_t stall_every, stall_len;     /* the SD card has the controller */
    long looks_msgs;                     /* LOOK messages so far */
    long drop_piece, drop_from, drop_to, spoil_piece, swap_piece, dead_at_piece, restart_at_piece;
    int lose_run_answers, lose_credits;
    bool cable_cut;
    uint8_t major;                       /* what the C6 says it speaks */
    /* the board */
    ls_c6_sdr_claim_t claim; const char *who;
    int pauses, resumes;
    bool listening;                      /* Remote ID and WARDRIVE hear Bluetooth */
    /* the air */
    air_t air[8]; int airs;
    double noise_dbfs;
    uint32_t rnd;
} sim_t;
static sim_t S;

static uint32_t sim_rand(void) { S.rnd = S.rnd * 1664525u + 1013904223u; return S.rnd >> 8; }
static double sim_unit(void) { return (sim_rand() & 0xffff) / 65536.0; }
static double sim_gauss(void)
{
    const double u = sim_unit() + 1e-6, v = sim_unit();
    return sqrt(-2 * log(u)) * cos(2 * M_PI * v);
}

/* A Bluetooth advertisement on channel 37, whitened, with its CRC. */
#define BLE_BITS ((1 + 4 + 2 + 20 + 3) * 8)
static uint8_t sim_ble[BLE_BITS];
static const uint8_t SIM_PDU[22] = {0x42, 20, 0x11, 0x22, 0x33, 0x44, 0x55, 0xc6, 13, 0xff,
                                    'M', 'A', 'D', 'E', ' ', 'U', 'P', ' ', 'A', 'I', 'R', '!'};
static uint32_t ble_crc(const uint8_t *bits, int n)
{
    uint32_t c = 0x555555;
    for (int i = 0; i < n; i++) { const uint32_t f = (c >> 23 & 1) ^ bits[i]; c = (c << 1 & 0xffffff) ^ (f ? 0x65b : 0); }
    return c;
}
static void ble_white(uint8_t *bits, int n, int ch)
{
    uint8_t r[7] = {1};
    for (int i = 0; i < 6; i++) r[i + 1] = (uint8_t)(ch >> (5 - i) & 1);
    for (int i = 0; i < n; i++) {
        const uint8_t o = r[6];
        bits[i] ^= o;
        memmove(r + 1, r, 6);
        r[0] = o; r[4] ^= o;
    }
}
static void ble_make(void)
{
    static const uint8_t head[5] = {0xaa, 0xd6, 0xbe, 0x89, 0x8e};
    int k = 0;
    for (int i = 0; i < 5; i++) for (int b = 0; b < 8; b++) sim_ble[k++] = head[i] >> b & 1;
    uint8_t *const pdu = sim_ble + k;
    for (int i = 0; i < 22; i++) for (int b = 0; b < 8; b++) sim_ble[k++] = SIM_PDU[i] >> b & 1;
    const uint32_t c = ble_crc(pdu, 22 * 8);
    for (int b = 23; b >= 0; b--) sim_ble[k++] = (uint8_t)(c >> b & 1);
    ble_white(pdu, 22 * 8 + 24, 37);
}

/* One look: pairs samples from t0. The model front end passes what lies
   inside +-0.45 of the rate and nothing outside. */
static void sim_capture(uint32_t *out, unsigned pairs, double center, double rate, uint64_t t0_us, int gain)
{
    static double iq[SIM_PAIRS][2];
    const double g = pow(10, (gain - 40) / 20.0), nz = pow(10, S.noise_dbfs / 20) / sqrt(2);
    for (unsigned i = 0; i < pairs; i++) { iq[i][0] = nz * sim_gauss(); iq[i][1] = nz * sim_gauss(); }
    for (int a = 0; a < S.airs; a++) {
        const air_t *e = &S.air[a];
        const double off = e->hz - center, amp = pow(10, e->dbfs / 20);
        double sub[52] = {0}, ph = 2 * M_PI * sim_unit(), osc = 0;
        int sym = -1;
        for (unsigned i = 0; i < pairs; i++) {
            const double t = i / rate;                       /* s from the start of the look */
            double in = t0_us + t * 1e6;
            if (e->period_us) {
                if (in < e->start_us) continue;
                in = fmod(in - e->start_us, e->period_us);
                if (in >= e->len_us) continue;
            }
            double re = 0, im = 0;
            switch (e->kind) {
            case AIR_TONE:
                if (fabs(off) < .45 * rate) { re = cos(2 * M_PI * off * t + ph); im = sin(2 * M_PI * off * t + ph); }
                break;
            case AIR_WIFI: {                                 /* 52 carriers, 4 us symbols */
                if ((int)(in / 4) != sym) { sym = (int)(in / 4); for (int k = 0; k < 52; k++) sub[k] = (sim_rand() & 3) * M_PI / 2 + M_PI / 4; }
                for (int k = 0; k < 52; k++) {
                    const double f = off + ((k < 26 ? k - 26 : k - 25) * 312500.0);
                    if (fabs(f) > .45 * rate) continue;
                    re += cos(2 * M_PI * f * t + sub[k]) / sqrt(52); im += sin(2 * M_PI * f * t + sub[k]) / sqrt(52);
                }
                break;
            }
            case AIR_BLE: {
                const int b = (int)in;
                if (b >= BLE_BITS) continue;
                osc += 2 * M_PI * (off + (sim_ble[b] ? 250000.0 : -250000.0)) / rate;
                if (fabs(off) < .45 * rate) { re = cos(osc); im = sin(osc); }
                break;
            }
            case AIR_ZIGBEE: {                               /* half-sine chips, 2 Mchip/s */
                const double c = in * 2;
                const int n = (int)c;
                const double bi = (n / 2 * 2654435761u >> 13 & 1) ? 1 : -1, bq = ((n + 1) / 2 * 2246822519u >> 11 & 1) ? 1 : -1;
                const double x = bi * sin(M_PI * fmod(c, 2) / 2), y = bq * sin(M_PI * fmod(c + 1, 2) / 2);
                const double co = cos(2 * M_PI * off * t), si = sin(2 * M_PI * off * t);
                if (fabs(off) < .45 * rate) { re = x * co - y * si; im = x * si + y * co; }
                break;
            }
            case AIR_OVEN: {                                 /* a tone that drifts, half of every mains cycle */
                const double f = off + 4e6 * sin(2 * M_PI * in / 8333.0);
                osc += 2 * M_PI * f / rate;
                if (fabs(f) < .45 * rate) { re = cos(osc); im = sin(osc); }
                break;
            }
            }
            iq[i][0] += amp * re; iq[i][1] += amp * im;
        }
    }
    for (unsigned i = 0; i < pairs; i++) {
        long v[2];
        for (int k = 0; k < 2; k++) { v[k] = lround(iq[i][k] * g * 511); v[k] = v[k] > 511 ? 511 : v[k] < -511 ? -511 : v[k]; }
        out[i] = (uint32_t)(v[0] & 1023) | (uint32_t)(-v[1] & 1023) << 10 | (uint32_t)gain << 20;
    }
}

/* ---- the link ---------------------------------------------------------- */
static uint64_t sim_free_from(uint64_t t)        /* first moment the controller is not with the SD card */
{
    if (!S.stall_every) return t;
    const uint64_t in = t % S.stall_every;
    return in < S.stall_len ? t + S.stall_len - in : t;
}
static void sim_post(sim_msg_t *q, unsigned *n, const void *m, size_t len, uint64_t at)
{
    if (*n == SIM_Q) abort();
    q[*n] = (sim_msg_t){at, len, malloc(len)};
    memcpy(q[(*n)++].m, m, len);
}
static void sim_c6_start(void);
static bool c6_send(void *c, const void *m, size_t n)
{
    (void)c;
    ls_c6sdr_hdr_t h;
    memcpy(&h, m, sizeof(h));
    if (S.c6_dead) return false;
    /* 30 KB of transmit buffers, then the sender waits. */
    const uint64_t backlog = (uint64_t)(30000 / S.link_mbs);
    if (S.link_free > S.c6 + backlog) S.c6 = S.link_free - backlog;
    S.link_free = sim_free_from(S.link_free > S.c6 ? S.link_free : S.c6) + 60 + (uint64_t)(n / S.link_mbs);
    bool lost = false;
    uint8_t copy[LS_C6SDR_MSG_MAX];
    memcpy(copy, m, n);
    uint64_t at = S.link_free;
    if (h.op == LS_C6SDR_LOOK) {
        const long k = S.looks_msgs++;
        lost = k == S.drop_piece || (k >= S.drop_from && k < S.drop_to);
        if (k == S.spoil_piece) copy[n / 2] ^= 0x10;
        if (k == S.swap_piece) at += 3000;           /* overtaken by the next ones */
        if (k == S.dead_at_piece) { S.c6_dead = true; lost = true; }
        if (k == S.restart_at_piece) { S.c6_dead = true; lost = true; S.restart_at_piece = -2; }
    }
    if (h.op == (LS_C6SDR_RUN | LS_C6SDR_REPLY) && S.lose_run_answers > 0) { S.lose_run_answers--; lost = true; }
    if (S.major != LS_C6SDR_MAJOR) copy[0] = S.major;
    if (S.drop_report && h.op == (LS_C6SDR_TX|LS_C6SDR_REPLY)) lost = true;
    if (!lost && !S.cable_cut) sim_post(S.to_p4, &S.out_n, copy, n, at);
    return true;
}
static bool p4_send(void *c, const void *m, size_t n)
{
    (void)c;
    ls_c6sdr_hdr_t h;
    memcpy(&h, m, sizeof(h));
    if (S.drop_pulses && h.op == LS_C6SDR_PULSE) return true;
    if (h.op == LS_C6SDR_CREDIT && S.lose_credits > 0) { S.lose_credits--; return true; }
    if (!S.c6_dead && !S.cable_cut) sim_post(S.to_c6, &S.in_n, m, n, sim_free_from(S.now) + 200);
    return true;
}

/* ---- the C6 ------------------------------------------------------------- */
static uint64_t c6_now(void *c) { (void)c; return S.c6; }
static uint32_t c6_random(void *c) { (void)c; return sim_rand(); }
static void c6_pause(void *c, uint32_t us) { (void)c; S.c6 += us; }
static int c6_claim(void *c)
{
    (void)c;
    if (S.bank_in_use) return LS_C6SDR_E_MEMORY;
    S.claims++;
    S.radio.taken = S.radio.bank = true;
    S.radio.monitor = false;
    S.radio.channel = 0;
    return LS_C6SDR_OK;
}
static int c6_tune(void *c, uint32_t khz, uint32_t rate_khz, int gain, uint32_t filter_khz)
{
    (void)c;
    if (S.fail_tune) return LS_C6SDR_E_RADIO;
    (void)rate_khz; (void)filter_khz;
    S.khz = khz;
    /* Left alone up there, the C5's own control swings (esp-sdr issue 5). */
    const int b = ls_c6sdr_band(&S.about, khz, khz);
    const uint32_t wild = b < 0 ? 0 : S.about.band[b].fixed_khz;
    S.gain = gain >= 0 ? gain : wild && khz >= wild ? 20 + (int)(sim_rand() % 40) : 40;
    S.radio.gain_forced = gain >= 0;
    S.c6 += 3500;
    return LS_C6SDR_OK;
}
static int c6_capture(void *c, uint32_t rate_khz, unsigned pairs, const uint32_t **w, uint32_t *trigger_us)
{
    (void)c;
    const double hz = rate_khz * 1000.0;
    *trigger_us = (uint32_t)S.c6;
    if(S.replay) S.replay(S.words,pairs,S.c6);
    else sim_capture(S.words, pairs, S.khz * 1000.0, hz, S.c6, S.gain);
    S.c6 += (uint64_t)(pairs / hz * 1e6) + 1000;
    *w = S.words;
    return LS_C6SDR_OK;
}
static void sim_radio_home(void)
{
    S.radio.taken = S.radio.bank = false;
    S.radio.monitor = true;
    S.radio.channel = 6;
    S.radio.gain_forced = 0;
}
static void c6_restore(void *c) { (void)c; S.restores++; sim_radio_home(); }
static uint32_t c6_free(void *c) { (void)c; return 90000; }
static void c6_memory(void *c, ls_c6sdr_memory_t *m)
{
    (void)c;
    *m = (ls_c6sdr_memory_t){.free_now = 90000, .free_lowest = 70000, .largest = 65536, .static_end = 0x4082f000, .buffer_at = 0x40850000};
}
static int c6_confirm(void *c) { (void)c; S.confirms++; return LS_C6SDR_OK; }
static int sim_packet_claim(void *ctx,const ls_c6sdr_wave_t *w)
{
    S.channel=w->channel;
    S.backoff=w->power_dbm;
    return c6_claim(ctx);
}
static int sim_packet(void *ctx,const uint8_t *payload,unsigned n)
{
    (void)ctx;
    S.packets++;
    memcpy(S.payload,payload,n);
    S.c6+=400;
    return S.fail_tx;
}
static int sim_tone(void *ctx, unsigned ch, unsigned db)
{
    (void)ctx;
    S.tones++; S.channel=ch; S.backoff=db; S.carrier=true;
    if (S.cancel_at_tone) (*S.cancel_at_tone)++;
    return S.fail_tx;
}
static int sim_point(void *ctx, unsigned extra)
{
    (void)ctx;
    S.points++; S.extra=extra;
    return !S.carrier;
}
static void sim_off(void *ctx) { (void)ctx; if(S.carrier)S.off_at=S.c6; S.carrier=false; }
static uint8_t look_message[sizeof(ls_c6sdr_hdr_t) + sizeof(ls_c6sdr_look_t) + LS_C6SDR_BODY];
static const ls_c6sdr_hw_t C6_HW = {.packet_claim=sim_packet_claim,.packet=sim_packet,.tone=sim_tone,.off=sim_off,.attenuate=sim_point,.now_us = c6_now, .random = c6_random, .pause_us = c6_pause, .claim = c6_claim,
    .look_message = look_message,
    .tune = c6_tune, .capture = c6_capture, .restore = c6_restore, .send = c6_send, .free_bytes = c6_free, .memory = c6_memory, .confirm = c6_confirm};
static void sim_c6_start(void)
{
    S.c6_dead = false;
    S.carrier=false;
    sim_radio_home();
    for (unsigned i = 0; i < S.in_n; i++) free(S.to_c6[i].m);
    S.in_n = 0;
    S.about.boot = 1000 + ++S.boots;
    ls_c6sdr_init(&S.s, &C6_HW, &S.about);
}

/* ---- time ---------------------------------------------------------------- */
static void sim_c6_until(uint64_t t)
{
    while (S.c6 < t) {
        if (S.c6_dead) {
            S.c6 = t;
            if (S.restart_at_piece == -2) { S.restart_at_piece = -1; S.c6 += 400000; sim_c6_start(); }
            return;
        }
        bool did = false;
        for (unsigned i = 0; i < S.in_n && !S.no_looks_code; i++) if (S.to_c6[i].at <= S.c6) {
            const sim_msg_t m = S.to_c6[i];
            memmove(S.to_c6 + i, S.to_c6 + i + 1, (--S.in_n - i) * sizeof(m));
            ls_c6sdr_message(&S.s, m.m, m.n);
            free(m.m);
            did = true;
            break;
        }
        if (did || ls_c6sdr_step(&S.s)) { S.c6 += 20; continue; }
        S.c6 += 200;
    }
}
static void p4_wait(void *c, int who, uint32_t ms)
{
    (void)c;
    const uint64_t until = S.now + ms * 1000ull;
    for (;;) {
        if (S.wake[who]) { S.wake[who] = false; return; }
        /* Let the C6 work a little ahead, then hand over what has arrived. */
        const uint64_t t = S.now + 1000 < until ? S.now + 1000 : until;
        sim_c6_until(t);
        int first = -1;
        for (unsigned i = 0; i < S.out_n; i++)
            if (S.to_p4[i].at <= t && (first < 0 || S.to_p4[i].at < S.to_p4[first].at)) first = (int)i;
        if (first >= 0) {
            const sim_msg_t m = S.to_p4[first];
            memmove(S.to_p4 + first, S.to_p4 + first + 1, (--S.out_n - (unsigned)first) * sizeof(m));
            if (m.at > S.now) S.now = m.at;
            ls_c6_sdr_rx(m.m, m.n);
            free(m.m);
            continue;
        }
        S.now = t;
        if (S.now >= until) return;
    }
}
static void p4_wake(void *c, int who) { (void)c; S.wake[who] = true; }
static uint64_t p4_now(void *c) { (void)c; return S.now; }
static ls_c6_sdr_claim_t p4_claim(void *c, char who[32]) { (void)c; snprintf(who, 32, "%s", S.who ? S.who : ""); return S.claim; }
static bool p4_pause(void *c) { (void)c; S.pauses++; S.listening = false; return true; }
static void p4_resume(void *c) { (void)c; S.resumes++; S.listening = true; }
static const ls_c6_sdr_board_t BOARD = {.send = p4_send, .wait = p4_wait, .wake = p4_wake, .now_us = p4_now,
    .claim = p4_claim, .pause = p4_pause, .resume = p4_resume};

static void sim_sleep(uint32_t ms)
{
    for (const uint64_t until = S.now + ms * 1000ull; S.now < until;) {
        S.wake[1] = false;
        p4_wait(NULL, 1, (uint32_t)((until - S.now + 999) / 1000));
    }
}
/* What the two chips will say: ranges, rates and filters as the esp-sdr
   authors measured them on one board each. */
static const ls_c6sdr_hello_t SIM_C6 = {.chip = 6, .caps = LS_C6SDR_CAP_TIMED | LS_C6SDR_CAP_LOOKS | LS_C6SDR_CAP_MEMORY,
    .max_pairs = SIM_PAIRS, .formats = 3, .max_gain = 79, .image = "sim", .band = {{1950000, 2850000, 0, 0, 0}},
    .rate_khz = {80000, 40000, 16000}, .filter_100khz = {540, 480, 390, 330, 280, 230, 200, 170, 150, 120}};
static const ls_c6sdr_hello_t SIM_C5 = {.chip = 5, .caps = LS_C6SDR_CAP_LOOKS | LS_C6SDR_CAP_MEMORY,
    .max_pairs = 8192, .formats = 3, .max_gain = 79, .image = "sim",
    .band = {{2200000, 2650000, 0, 0, 0}, {5180000, 5800000, 5300000, 40, 0}},
    .rate_khz = {80000, 40000, 20000, 10000, 8000, 4000}, .filter_100khz = {480, 360, 240, 180, 110}};
/* A board that has just started, its C6 with the radio on channel 6. */
static void sim_begin(void)
{
    ls_radio_endpoint_unregister(LS_RADIO_ENDPOINT_COPROCESSOR);
    for (unsigned i = 0; i < S.in_n; i++) free(S.to_c6[i].m);
    for (unsigned i = 0; i < S.out_n; i++) free(S.to_p4[i].m);
    memset(&S, 0, sizeof(S));
    S.now = S.c6 = 5000000;
    S.rnd = 1; S.link_mbs = 8; S.major = LS_C6SDR_MAJOR; S.noise_dbfs = -60; S.listening = true;
    S.drop_piece = S.drop_from = S.drop_to = S.spoil_piece = S.swap_piece = S.dead_at_piece = S.restart_at_piece = -1;
    S.about = SIM_C6;
    ble_make();
    sim_c6_start();
    ls_c6_sdr_init(&BOARD);
}
#endif
