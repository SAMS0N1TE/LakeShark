/* Voice to analog FM on radio B (`lrb voice`): a gateway from LakeShark's
   digital voice to any analog radio.

   Sources, 8 kHz mono (16 kHz speech is halved on the way in):
   - speech: everything LakeShark says (mesh messages it reads out, contact
     and position announcements, `lrb voice say <text>`), so mesh traffic is
     heard as voice on any FM radio.
   - p25: the P25 decoder in this box (p25_voice_set_tap), so radio A (or
     any receiver LakeShark runs P25 on) decodes and radio B re-sends the
     call as NFM. A Baofeng, a scanner or a car radio then hears P25.
   - udp PORT: "PV" datagrams (u16 seq, int16 LE samples) as another
     LakeShark sends them with `p25 net <ip> <port>`, or any host. The
     socket binds to this box's Ethernet address only.

   Radio B keys up when audio arrives (120 ms queued), sends it through
   lrb_fmtx (synthesizer-word FM, 25 kHz), and drops the carrier after a
   hang time with no audio, like a repeater's tail. On the way: linear
   interpolation 8 -> 25 kHz, a 3.4 kHz low-pass (two biquads) against the
   interpolation images, the land-mobile 6 dB/octave pre-emphasis (750 us,
   unity at 1 kHz, flattened above 3.4 kHz), a gain and a hard limiter at
   the peak deviation, and an optional CTCSS tone.

   With p25tx the same sources go out as P25 Phase 1 digital voice instead
   (IMBE on an encoder worker, C4FM on B; lrb_p25tx.c), so a P25 scanner or
   radio hears mesh messages, UDP audio or LakeShark speaking. `lrb p25
   listen` is radio A's ear for it.

   Commands:
     lrb voice start <MHz> [p25] [udp PORT] [dbm N] [ctcss Hz] [dev Hz] [hang ms] [gain x]
                     [p25tx [nac X] [tg N] [src N]]
     lrb voice stop
     lrb voice            status
     lrb voice check [Hz] radio A grades what B is sending now (in-box test)
     lrb voice say <text> speak through B (speech source)
     lrb voice rec [s] [text]  A demodulates B: 8 kHz audio as B64 console lines */
#include "lrb.h"
#include "lr_wf_session.h"

#include "esp_attr.h"
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"
#include "../../apps/p25/p25_net_voice.h"
#include "../../audio/speech.h"
#include "lrb_p25s.h"

int lrb_fmtx_open(uint32_t hz, int dbm, uint32_t dev_hz, uint32_t ctcss_tenths);
size_t lrb_fmtx_write(const int16_t *pcm, size_t n);
unsigned lrb_fmtx_queued(void);
unsigned lrb_fmtx_underruns(void);
void lrb_fmtx_close(void);
int lrb_fmtx_a_check(uint32_t hz_b, uint32_t tone);

#define IN_RATE   8000u
#define OUT_RATE  25000u
#define RING8     32768u          /* 4 s at 8 kHz */
#define KEY_AT    960u            /* 120 ms queued keys the carrier */
#define OUT_AHEAD (OUT_RATE / 4)  /* keep 250 ms in B's ring */

typedef struct { float b0, b1, b2, a1, a2, z1, z2; } bq_t;

typedef struct {
    int16_t *ring;
    atomic_uint wr, rd;
    uint32_t hz;
    int dbm;
    uint32_t ctcss, dev;
    unsigned hang_ms;
    float gain;
    bool p25, speech, keyed;
    bool sp_odd;
    int32_t sp_x1, sp_x2;
    uint16_t port;
    int fd;
    volatile bool stop;
    TaskHandle_t task, rx_task;
    /* dsp */
    float t, prev;
    bq_t lp1, lp2;
    float pb0, pb1, pa1, px1, py1;
    /* stats */
    atomic_uint in_p25, in_udp, in_speech, dropped, udp_bad, udp_gaps, keyups, clipped;
    uint16_t last_seq;
    bool have_seq;
    int64_t on_us, keyed_at;
    /* p25tx: B sends P25 Phase 1 voice instead of FM */
    bool p25tx;
    unsigned nac, tg;
    unsigned long src;
    lrb_p25s_t *p25s;
    int16_t p25pcm[1440], p25out[512];   /* off the gate task's 4 KB stack */
    atomic_uint p25_pads;
} voice_t;

static voice_t *s_v;

static void lp_init(bq_t *q, float fc, float fs)
{
    const float w = 6.2831853f * fc / fs, al = sinf(w) / (2.0f * 0.7071f), cw = cosf(w), a0 = 1 + al;
    q->b0 = (1 - cw) / 2 / a0; q->b1 = (1 - cw) / a0; q->b2 = q->b0;
    q->a1 = -2 * cw / a0; q->a2 = (1 - al) / a0; q->z1 = q->z2 = 0;
}
static float bq(bq_t *q, float x)
{
    const float y = q->b0 * x + q->z1;
    q->z1 = q->b1 * x - q->a1 * y + q->z2;
    q->z2 = q->b2 * x - q->a2 * y;
    return y;
}

/* (1 + s t1) / (1 + s t2) by the bilinear transform, scaled to 1 at 1 kHz. */
static void pre_init(voice_t *v)
{
    const float K = 2.0f * OUT_RATE, t1 = 750e-6f, t2 = 1.0f / (6.2831853f * 3400.0f);
    v->pb0 = (1 + K * t1) / (1 + K * t2);
    v->pb1 = (1 - K * t1) / (1 + K * t2);
    v->pa1 = (1 - K * t2) / (1 + K * t2);
    const float w = 6.2831853f * 1000.0f / OUT_RATE;
    /* |H(e^jw)| at 1 kHz */
    const float nr = v->pb0 + v->pb1 * cosf(w), ni = -v->pb1 * sinf(w);
    const float dr = 1 + v->pa1 * cosf(w), di = -v->pa1 * sinf(w);
    const float g = sqrtf((nr * nr + ni * ni) / (dr * dr + di * di));
    v->pb0 /= g; v->pb1 /= g;
    v->px1 = v->py1 = 0;
}

static void ring_put(voice_t *v, const int16_t *p, int n, atomic_uint *count)
{
    unsigned w = atomic_load_explicit(&v->wr, memory_order_relaxed);
    const unsigned r = atomic_load_explicit(&v->rd, memory_order_acquire);
    int k = 0;
    for (; k < n && w - r < RING8; k++, w++) v->ring[w % RING8] = p[k];
    atomic_store_explicit(&v->wr, w, memory_order_release);
    atomic_fetch_add(count, (unsigned)k);
    if (k < n) atomic_fetch_add(&v->dropped, (unsigned)(n - k));
}

static void p25_tap(const int16_t *pcm, int n)
{
    voice_t *v = s_v;
    if (v && v->p25 && !v->stop) ring_put(v, pcm, n, &v->in_p25);
}

/* Speech is 16 kHz: [1 2 1]/4 then every second sample. */
static void speech_tap(const int16_t *pcm, int n)
{
    voice_t *v = s_v;
    if (!v || !v->speech || v->stop) return;
    int16_t out[128];
    int k = 0;
    for (int i = 0; i < n; i++) {
        const int32_t x = pcm[i];
        if (v->sp_odd) {
            out[k++] = (int16_t)((v->sp_x2 + 2 * v->sp_x1 + x) / 4);
            if (k == 128) { ring_put(v, out, k, &v->in_speech); k = 0; }
        }
        v->sp_x2 = v->sp_x1; v->sp_x1 = x;
        v->sp_odd = !v->sp_odd;
    }
    if (k) ring_put(v, out, k, &v->in_speech);
}

/* 8 kHz samples -> up to 4 x 25 kHz each, filtered, emphasized, limited. */
static size_t upsample(voice_t *v, const int16_t *in, size_t n, int16_t *out)
{
    size_t m = 0;
    for (size_t i = 0; i < n; i++) {
        const float x = (float)in[i] * v->gain;
        while (v->t < 1.0f) {
            float y = v->prev + (x - v->prev) * v->t;
            y = bq(&v->lp2, bq(&v->lp1, y));
            const float e = v->pb0 * y + v->pb1 * v->px1 - v->pa1 * v->py1;
            v->px1 = y; v->py1 = e;
            float o = e;
            if (o > 32767.0f) { o = 32767.0f; atomic_fetch_add(&v->clipped, 1); }
            if (o < -32767.0f) { o = -32767.0f; atomic_fetch_add(&v->clipped, 1); }
            out[m++] = (int16_t)o;
            v->t += (float)IN_RATE / (float)OUT_RATE;
        }
        v->t -= 1.0f;
        v->prev = x;
    }
    return m;
}

static void udp_task(void *arg)
{
    voice_t *v = arg;
    static EXT_RAM_BSS_ATTR uint8_t pkt[4 + 1280];
    while (!v->stop) {
        const int n = recv(v->fd, pkt, sizeof pkt, 0);
        if (n <= 0) continue;                              /* timeout: look at stop */
        if (n < 6 || pkt[0] != 'P' || pkt[1] != 'V' || (n - 4) % 2) { atomic_fetch_add(&v->udp_bad, 1); continue; }
        const uint16_t seq = (uint16_t)(pkt[2] | pkt[3] << 8);
        if (v->have_seq && seq != (uint16_t)(v->last_seq + 1)) atomic_fetch_add(&v->udp_gaps, 1);
        v->last_seq = seq; v->have_seq = true;
        ring_put(v, (const int16_t *)(pkt + 4), (n - 4) / 2, &v->in_udp);
    }
    close(v->fd);
    v->fd = -1;
    v->rx_task = NULL;
    vTaskDelete(NULL);
}

/* ---- p25tx: the same sources, out as P25 Phase 1 voice ----------------------
   Every 180 ms of audio becomes an LDU (nine IMBE frames) on the encoder
   worker; the call opens with an HDU and closes with a TDU after the hang
   time. The symbols already queued (modulator ring plus B's sample ring)
   are the jitter buffer: a new LDU goes in when they drop under 310 ms and
   180 ms of audio is waiting, and if they drop under 145 ms (the encoder's
   worst case plus margin) whatever audio there is goes in, padded with
   silence, so B never runs dry mid-call. */
#define P25_LDU_PCM  1440u            /* 180 ms at 8 kHz */
#define P25_START    2400u            /* 300 ms queued keys up */
#define P25_FM_AHEAD 5000u            /* 200 ms in B's ring */
#define P25_WANT     1500u            /* symbols ahead: time for the next LDU */
#define P25_LOW      700u             /* symbols ahead: pad, don't wait */

static unsigned ring_take(voice_t *v, int16_t *dst, unsigned n)
{
    const unsigned r = atomic_load_explicit(&v->rd, memory_order_relaxed);
    const unsigned w = atomic_load_explicit(&v->wr, memory_order_acquire);
    if (n > w - r) n = w - r;
    for (unsigned i = 0; i < n; i++) dst[i] = v->ring[(r + i) % RING8];
    atomic_store_explicit(&v->rd, r + n, memory_order_release);
    return n;
}

static void p25_submit(voice_t *v, unsigned n)
{
    n = ring_take(v, v->p25pcm, n);
    if (v->gain != 1.0f)
        for (unsigned i = 0; i < n; i++) {
            float x = v->p25pcm[i] * v->gain;
            if (x > 32767.0f) { x = 32767.0f; atomic_fetch_add(&v->clipped, 1); }
            if (x < -32767.0f) { x = -32767.0f; atomic_fetch_add(&v->clipped, 1); }
            v->p25pcm[i] = (int16_t)x;
        }
    (void)lrb_p25s_ldu(v->p25s, v->p25pcm, n);
}

static void gate_p25(voice_t *v)
{
    lrb_p25s_t *s = v->p25s;
    int16_t *out = v->p25out;
    enum { IDLE, FIRST, ON, ENDING } st = IDLE;
    int64_t last_audio = 0;
    while (!v->stop) {
        const int64_t now = esp_timer_get_time();
        const unsigned avail = atomic_load(&v->wr) - atomic_load(&v->rd);
        if (st == IDLE && avail >= P25_START) {
            lrb_p25s_hdu(s);
            p25_submit(v, P25_LDU_PCM);
            last_audio = now;
            st = FIRST;
        } else if (st == FIRST && !lrb_p25s_busy(s)) {
            /* key only once the first LDU is ready behind the header */
            if (lrb_fmtx_open(v->hz, v->dbm, 3000, 0) != 0) { st = IDLE; vTaskDelay(pdMS_TO_TICKS(500)); continue; }
            v->keyed = true; v->keyed_at = esp_timer_get_time();
            atomic_fetch_add(&v->keyups, 1);
            st = ON;
        }
        if (st == ON || st == ENDING) {
            size_t w = 1;
            while (lrb_fmtx_queued() < P25_FM_AHEAD && (w = lrb_p25s_render(s, out, 512, st == ENDING)) > 0)
                (void)lrb_fmtx_write(out, w);
            if (st == ON && !lrb_p25s_busy(s)) {
                const unsigned ahead = lrb_p25s_backlog(s) + lrb_fmtx_queued() * 4800u / OUT_RATE;
                const unsigned a = atomic_load(&v->wr) - atomic_load(&v->rd);
                if (ahead < P25_WANT && a >= P25_LDU_PCM) { p25_submit(v, P25_LDU_PCM); last_audio = now; }
                else if (ahead < P25_LOW) {
                    if (!a && now - last_audio > (int64_t)v->hang_ms * 1000) { lrb_p25s_tdu(s); st = ENDING; }
                    else {
                        if (a) last_audio = now;
                        atomic_fetch_add(&v->p25_pads, 1);
                        p25_submit(v, a);
                    }
                }
            }
            if (st == ENDING && !w && !lrb_fmtx_queued()) {
                vTaskDelay(pdMS_TO_TICKS(20));
                lrb_fmtx_close();
                v->keyed = false;
                v->on_us += esp_timer_get_time() - v->keyed_at;
                st = IDLE;
            }
        }
        vTaskDelay(pdMS_TO_TICKS(5));
    }
    for (int i = 0; i < 100 && lrb_p25s_busy(s); i++) vTaskDelay(pdMS_TO_TICKS(5));
}

static void gate_fm(voice_t *v)
{
    int16_t in[160], out[160 * 4];
    int64_t last_audio = 0;
    while (!v->stop) {
        const unsigned avail = atomic_load(&v->wr) - atomic_load(&v->rd);
        const int64_t now = esp_timer_get_time();
        if (!v->keyed && avail >= KEY_AT) {
            if (lrb_fmtx_open(v->hz, v->dbm, v->dev, v->ctcss) == 0) {
                v->keyed = true; v->keyed_at = now; last_audio = now;
                atomic_fetch_add(&v->keyups, 1);
                v->t = 0; v->prev = 0;
                lp_init(&v->lp1, 3400, OUT_RATE); lp_init(&v->lp2, 3400, OUT_RATE);
                pre_init(v);
            } else { vTaskDelay(pdMS_TO_TICKS(500)); continue; }
        }
        if (v->keyed) {
            unsigned a = atomic_load(&v->wr) - atomic_load(&v->rd);
            while (a && lrb_fmtx_queued() < OUT_AHEAD) {
                const unsigned take = a > 160 ? 160 : a;
                unsigned r = atomic_load_explicit(&v->rd, memory_order_relaxed);
                for (unsigned i = 0; i < take; i++) in[i] = v->ring[(r + i) % RING8];
                atomic_store_explicit(&v->rd, r + take, memory_order_release);
                const size_t m = upsample(v, in, take, out);
                (void)lrb_fmtx_write(out, m);
                a -= take;
                last_audio = esp_timer_get_time();
            }
            const bool hang_over = esp_timer_get_time() - last_audio > (int64_t)v->hang_ms * 1000;
            /* The tail is silence fed through the chain, so the underrun count
               only counts real starvation while talking. */
            if (!a && !hang_over && lrb_fmtx_queued() < 2500) {
                memset(in, 0, sizeof in);
                (void)lrb_fmtx_write(out, upsample(v, in, 160, out));
            }
            if (!a && hang_over && !lrb_fmtx_queued()) {
                lrb_fmtx_close();
                v->keyed = false;
                v->on_us += esp_timer_get_time() - v->keyed_at;
            }
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

static void gate_task(void *arg)
{
    voice_t *v = arg;
    if (v->p25tx) gate_p25(v);
    else gate_fm(v);
    if (v->keyed) {
        lrb_fmtx_close();
        v->keyed = false;
        v->on_us += esp_timer_get_time() - v->keyed_at;
    }
    v->task = NULL;
    vTaskDelete(NULL);
}

static int udp_open(voice_t *v)
{
    esp_netif_t *eth = esp_netif_get_handle_from_ifkey("ETH_DEF");
    esp_netif_ip_info_t ip = { 0 };
    if (!eth || esp_netif_get_ip_info(eth, &ip) != ESP_OK || !ip.ip.addr) {
        printf("lrb voice: no Ethernet address to listen on\n");
        return -1;
    }
    const int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (fd < 0) return -1;
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(v->port) };
    a.sin_addr.s_addr = ip.ip.addr;
    struct timeval tv = { .tv_sec = 0, .tv_usec = 200000 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    if (bind(fd, (struct sockaddr *)&a, sizeof a) < 0) { close(fd); printf("lrb voice: bind failed\n"); return -1; }
    v->fd = fd;
    char s[16];
    inet_ntop(AF_INET, &a.sin_addr, s, sizeof s);
    printf("lrb voice: listening on %s:%u (UDP \"PV\" voice)\n", s, (unsigned)v->port);
    return 0;
}

static void status(void)
{
    voice_t *v = s_v;
    if (!v) { printf("lrb voice: off\n"); return; }
    const int64_t on = v->on_us + (v->keyed ? esp_timer_get_time() - v->keyed_at : 0);
    printf("lrb voice: %.4f MHz %d dBm dev %lu Hz%s, sources%s%s%s; keyed %s, key-ups %u, on air %.1f s; "
           "in p25 %u udp %u speech %u samples, dropped %u, clipped %u, udp bad %u gaps %u, B underruns %u\n",
           v->hz / 1e6, v->dbm, (unsigned long)v->dev, v->ctcss ? " +CTCSS" : "", v->p25 ? " p25" : "",
           v->port ? " udp" : "", v->speech ? " speech" : "", v->keyed ? "yes" : "no", atomic_load(&v->keyups),
           on / 1e6, atomic_load(&v->in_p25), atomic_load(&v->in_udp), atomic_load(&v->in_speech),
           atomic_load(&v->dropped), atomic_load(&v->clipped), atomic_load(&v->udp_bad), atomic_load(&v->udp_gaps),
           lrb_fmtx_underruns());
    if (v->task) printf("lrb voice: gate task stack %u B free\n", (unsigned)uxTaskGetStackHighWaterMark(v->task));
    if (v->p25s) {
        lrb_p25s_stats_t ps;
        lrb_p25s_stats(v->p25s, &ps);
        printf("lrb voice: P25 out NAC %03X TG %u SRC %lu: %u LDUs, encode %.1f ms last %.1f worst (of 180), %u late, "
               "%u padded, worker stack %u B free\n", v->nac, v->tg, v->src, ps.ldus, (double)ps.enc_ms,
               (double)ps.enc_max, ps.late, atomic_load(&v->p25_pads), ps.stack_free);
    }
}

/* B is sending (or about to): audio queued or the carrier up. */
bool lrb_voice_busy(void)
{
    voice_t *v = s_v;
    return v && (v->keyed || atomic_load(&v->wr) != atomic_load(&v->rd));
}

static void stop(void)
{
    voice_t *v = s_v;
    if (!v) return;
    p25_voice_set_tap(NULL);
    speech_set_tap(NULL);
    v->stop = true;
    for (int i = 0; i < 200 && (v->task || v->rx_task); i++) vTaskDelay(pdMS_TO_TICKS(10));
    status();
    s_v = NULL;
    vTaskDelay(pdMS_TO_TICKS(20));
    if (!v->task) lrb_p25s_close(v->p25s);
    heap_caps_free(v->ring);
    heap_caps_free(v);
}

/* ---- rec: radio A demodulates what B sends, 8 kHz audio out the console ---
   The in-box ear: what a handheld on the channel would hear, as a file. */

void *lrb_fmdemod_new(int off_hz);
size_t lrb_fmdemod_feed(void *d, const int16_t *iq, size_t pairs, float *hz, float *pwr);
bool ls_mesh_radio_hold_bg(bool hold);

#define REC_OFF_HZ 10000           /* A's LO sits 10 kHz under B */
#define DM_RATE    25000.0f

typedef struct {
    void *dm;
    float fr[80];
    float de, de_a;                /* 750 us de-emphasis */
    bq_t lp1, lp2;                 /* 3.4 kHz before going to 8 kHz */
    float t, prev;
    float dc_x, dc_y;              /* DC blocker: the carrier offset is a DC term */
    int16_t *pcm;
    unsigned cap;
    atomic_uint n, resets;
    atomic_bool armed;
} rec_t;

static void rec_consume(void *ctx, const uint8_t *data, size_t bytes, bool spare)
{
    (void)spare;
    rec_t *r = ctx;
    if (!data) { atomic_fetch_add(&r->resets, 1); return; }
    const int16_t *iq = (const int16_t *)data;
    size_t pairs = bytes / 4;
    while (pairs) {
        const size_t take = pairs > 375 ? 375 : pairs;
        const size_t m = lrb_fmdemod_feed(r->dm, iq, take, r->fr, NULL);
        iq += 2 * take; pairs -= take;
        if (!atomic_load(&r->armed)) continue;
        unsigned n = atomic_load(&r->n);
        for (size_t i = 0; i < m && n < r->cap; i++) {
            r->de += r->de_a * (r->fr[i] - r->de);
            /* x5 puts 1 kHz back at unity; 8 counts per Hz: 3 kHz dev ~ -2.7 dBFS */
            const float x = bq(&r->lp2, bq(&r->lp1, r->de * 40.0f));
            while (r->t <= 1.0f && n < r->cap) {
                const float y = r->prev + (x - r->prev) * r->t;
                const float o = y - r->dc_x + 0.995f * r->dc_y;
                r->dc_x = y; r->dc_y = o;
                r->pcm[n++] = (int16_t)(o > 32767.0f ? 32767.0f : o < -32767.0f ? -32767.0f : o);
                r->t += DM_RATE / (float)IN_RATE;
            }
            r->t -= 1.0f;
            r->prev = x;
        }
        atomic_store(&r->n, n);
    }
}

static void b64_line(unsigned idx, const uint8_t *p, size_t n)
{
    static const char t[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    char out[84];
    size_t k = 0;
    for (size_t i = 0; i < n; i += 3) {
        const uint32_t v = (uint32_t)p[i] << 16 | (i + 1 < n ? (uint32_t)p[i + 1] << 8 : 0) | (i + 2 < n ? p[i + 2] : 0);
        out[k++] = t[v >> 18 & 63];
        out[k++] = t[v >> 12 & 63];
        out[k++] = i + 1 < n ? t[v >> 6 & 63] : '=';
        out[k++] = i + 2 < n ? t[v & 63] : '=';
    }
    out[k] = 0;
    printf("B64 %u %s\n", idx, out);
}

static int cmd_rec(unsigned secs, const char *say)
{
    if (!s_v) { printf("lrb voice rec: start the gateway first (lrb voice start <MHz> ...)\n"); return 1; }
    if (s_v->p25) { printf("lrb voice rec: the P25 source needs radio A; rec cannot share it\n"); return 1; }
    if (secs < 1) secs = 1;
    if (secs > 20) secs = 20;
    rec_t *r = heap_caps_calloc(1, sizeof(*r), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    int rc = 1;
    if (!r) return 1;
    r->cap = secs * IN_RATE;
    r->pcm = heap_caps_malloc(r->cap * sizeof(int16_t), MALLOC_CAP_SPIRAM);
    r->dm = lrb_fmdemod_new(REC_OFF_HZ);
    if (!r->pcm || !r->dm) goto done;
    r->de_a = 1.0f - expf(-1.0f / (DM_RATE * 750e-6f));
    lp_init(&r->lp1, 3400, DM_RATE); lp_init(&r->lp2, 3400, DM_RATE);
    bool held = ls_mesh_radio_hold_bg(true);
    for (int i = 0; i < 100 && !held; i++) { vTaskDelay(pdMS_TO_TICKS(10)); held = ls_mesh_radio_hold_bg(true); }
    if (!held) { ls_mesh_radio_hold_bg(false); printf("lrb voice rec: mesh holds radio A\n"); goto done; }
    const bool chip_was = lr_wf_wide_chip_on();
    lr_wf_set_wide_chip(false);
    if (lr_wf_start_consumer(s_v->hz - REC_OFF_HZ, rec_consume, r) != ESP_OK) printf("lrb voice rec: radio A capture did not start\n");
    else {
        vTaskDelay(pdMS_TO_TICKS(300));
        const unsigned r0 = atomic_load(&r->resets);
        const unsigned keyups0 = atomic_load(&s_v->keyups);
        atomic_store(&r->armed, true);
        if (say && *say && s_v->speech) (void)speech_say_async(say);
        const int64_t end = esp_timer_get_time() + (int64_t)(secs + 3) * 1000000;
        while (atomic_load(&r->n) < r->cap && esp_timer_get_time() < end) vTaskDelay(pdMS_TO_TICKS(20));
        atomic_store(&r->armed, false);
        lr_wf_stats st;
        lr_wf_stop_if_stats(rec_consume, r, &st);
        const unsigned n = atomic_load(&r->n);
        double sq = 0;
        int peak = 0;
        for (unsigned i = 0; i < n; i++) { const int a = abs(r->pcm[i]); if (a > peak) peak = a; sq += (double)r->pcm[i] * r->pcm[i]; }
        printf("lrb voice rec: %.2f s of what A heard from B at %.4f MHz, peak %.1f dBFS, rms %.1f dBFS, "
               "stream restarts %u, B key-ups %u\n", n / (double)IN_RATE, s_v->hz / 1e6,
               20 * log10((peak + 1) / 32768.0), 10 * log10(sq / (n ? n : 1) / (32768.0 * 32768.0) + 1e-12),
               atomic_load(&r->resets) - r0, atomic_load(&s_v->keyups) - keyups0);
        printf("REC8K begin %u\n", n);
        const uint8_t *b = (const uint8_t *)r->pcm;
        for (unsigned off = 0, idx = 0; off < n * 2; off += 57, idx++) b64_line(idx, b + off, n * 2 - off < 57 ? n * 2 - off : 57);
        printf("REC8K end\n");
        rc = 0;
    }
    lr_wf_set_wide_chip(chip_was);
    ls_mesh_radio_hold_bg(false);
done:
    heap_caps_free(r->dm);
    heap_caps_free(r->pcm);
    heap_caps_free(r);
    return rc;
}

int lrb_voice_command(int argc, char **argv)
{
    const char *sub = argc > 2 ? argv[2] : "";
    if (!*sub) { status(); return 0; }
    if (!strcmp(sub, "stop")) { if (!s_v) printf("lrb voice: off\n"); stop(); return 0; }
    if (!strcmp(sub, "check")) {
        if (!s_v) { printf("lrb voice: not running\n"); return 1; }
        if (s_v->p25tx) { printf("lrb voice: B sends P25; check it with lrb p25 listen [MHz] [secs] [wav]\n"); return 1; }
        /* Grade a transmission, not the gap before one: wait up to 10 s for B to key. */
        for (int i = 0; i < 1000 && !s_v->keyed; i++) vTaskDelay(pdMS_TO_TICKS(10));
        if (!s_v->keyed) { printf("lrb voice check: B did not key within 10 s, nothing to grade\n"); return 1; }
        return lrb_fmtx_a_check(s_v->hz, argc > 3 ? (uint32_t)atoi(argv[3]) : 0);
    }
    if (!strcmp(sub, "rec")) {
        char text[160] = "";
        for (int i = 4; i < argc; i++) {
            if (i > 4) strlcat(text, " ", sizeof text);
            strlcat(text, argv[i], sizeof text);
        }
        return cmd_rec(argc > 3 ? (unsigned)atoi(argv[3]) : 8, text);
    }
    if (!strcmp(sub, "say")) {
        if (!s_v || !s_v->speech) { printf("lrb voice: start it with the speech source first\n"); return 1; }
        if (!speech_available()) { printf("lrb voice: speech is not available on this build\n"); return 1; }
        char text[160] = "";
        for (int i = 3; i < argc; i++) {
            if (i > 3) strlcat(text, " ", sizeof text);
            strlcat(text, argv[i], sizeof text);
        }
        const speech_result_t r = speech_say_async(text);
        printf("lrb voice say: %s\n", r == SPEECH_SPOKEN ? "queued" : "refused");
        return r == SPEECH_SPOKEN ? 0 : 1;
    }
    if (strcmp(sub, "start") || argc < 4) {
        printf("usage: lrb voice start <MHz> [p25] [speech] [udp PORT] [dbm N] [ctcss Hz] [dev Hz] [hang ms] [gain x]\n"
               "                        [p25tx [nac X] [tg N] [src N]]   (B sends P25 Phase 1 instead of FM)\n"
               "       lrb voice stop | lrb voice | lrb voice check [tone Hz] | lrb voice say <text>\n"
               "       lrb voice rec [secs] [text to say]   (A demodulates B; 8 kHz audio as B64 lines)\n");
        return 1;
    }
    if (s_v) { printf("lrb voice: already running (lrb voice stop)\n"); return 1; }
    voice_t *v = heap_caps_calloc(1, sizeof(*v), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!v) return 1;
    v->ring = heap_caps_malloc(RING8 * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!v->ring) { heap_caps_free(v); return 1; }
    v->hz = (uint32_t)lrint(atof(argv[3]) * 1e6);
    v->dbm = -9; v->dev = 3000; v->hang_ms = 800; v->gain = 1.0f; v->fd = -1;
    v->nac = 0x293; v->tg = 1; v->src = 1;
    bool hang_set = false;
    for (int i = 4; i < argc; i++) {
        if (!strcmp(argv[i], "p25")) { v->p25 = true; continue; }
        if (!strcmp(argv[i], "p25tx")) { v->p25tx = true; continue; }
        if (!strcmp(argv[i], "nac") && i + 1 < argc) { v->nac = (unsigned)strtoul(argv[++i], NULL, 16) & 0xFFF; continue; }
        if (!strcmp(argv[i], "tg") && i + 1 < argc) { v->tg = (unsigned)atoi(argv[++i]) & 0xFFFF; continue; }
        if (!strcmp(argv[i], "src") && i + 1 < argc) { v->src = (unsigned long)atol(argv[++i]) & 0xFFFFFF; continue; }
        if (!strcmp(argv[i], "speech")) { v->speech = true; continue; }
        if (!strcmp(argv[i], "udp") && i + 1 < argc) { v->port = (uint16_t)atoi(argv[++i]); continue; }
        if (!strcmp(argv[i], "dbm") && i + 1 < argc) { v->dbm = atoi(argv[++i]); continue; }
        if (!strcmp(argv[i], "ctcss") && i + 1 < argc) { v->ctcss = (uint32_t)lrint(atof(argv[++i]) * 10); continue; }
        if (!strcmp(argv[i], "dev") && i + 1 < argc) { v->dev = (uint32_t)atoi(argv[++i]); continue; }
        if (!strcmp(argv[i], "hang") && i + 1 < argc) { v->hang_ms = (unsigned)atoi(argv[++i]); hang_set = true; continue; }
        if (!strcmp(argv[i], "gain") && i + 1 < argc) { v->gain = (float)atof(argv[++i]); continue; }
        printf("lrb voice: what is '%s'?\n", argv[i]);
        heap_caps_free(v->ring); heap_caps_free(v);
        return 1;
    }
    if (!v->p25 && !v->port && !v->speech) v->p25 = true;
    if (v->dbm < -9 || v->dbm > 22 || v->dev < 500 || v->dev > 6000 || v->hz < 150000000u) {
        printf("lrb voice: dbm -9..22, dev 500..6000, MHz >= 150\n");
        heap_caps_free(v->ring); heap_caps_free(v);
        return 1;
    }
    if (v->p25tx) {
        if (!hang_set) v->hang_ms = 300;          /* a P25 radio ends the call when the talking does */
        v->p25s = lrb_p25s_open(v->nac, v->tg, v->src);
        if (!v->p25s) { printf("lrb voice: no memory for the P25 encoder\n"); heap_caps_free(v->ring); heap_caps_free(v); return 1; }
    }
    if (v->port && udp_open(v)) { lrb_p25s_close(v->p25s); heap_caps_free(v->ring); heap_caps_free(v); return 1; }
    s_v = v;
    if (xTaskCreatePinnedToCore(gate_task, "lrb_voice", 4096, v, 6, &v->task, 1) != pdPASS) {
        printf("lrb voice: no task\n");
        if (v->fd >= 0) close(v->fd);
        s_v = NULL; lrb_p25s_close(v->p25s); heap_caps_free(v->ring); heap_caps_free(v);
        return 1;
    }
    if (v->port && xTaskCreatePinnedToCore(udp_task, "lrb_voice_rx", 3072, v, 5, &v->rx_task, 1) != pdPASS) {
        printf("lrb voice: no UDP task\n");
        stop();
        return 1;
    }
    if (v->p25) p25_voice_set_tap(p25_tap);
    if (v->speech) speech_set_tap(speech_tap);
    printf("lrb voice: B keys %.4f MHz on audio from%s%s%s, %d dBm, dev %lu Hz, CTCSS %.1f, hang %u ms\n", v->hz / 1e6,
           v->p25 ? " P25 decoder" : "", v->port ? " UDP" : "", v->speech ? " speech (mesh messages, announcements, say)" : "",
           v->dbm, (unsigned long)v->dev, v->ctcss / 10.0, v->hang_ms);
    if (v->p25tx) printf("lrb voice: out as P25 Phase 1 voice, NAC %03X TG %u SRC %lu, clear\n", v->nac, v->tg, v->src);
    if (v->speech && !speech_available()) printf("lrb voice: note: speech is not available on this build\n");
    return 0;
}
