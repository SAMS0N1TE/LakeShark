/* SSB voice gateway on the dual LR2021 (`lrb gw`).

   A receives narrow FM (a repeater output, NOAA weather, a handheld) and B
   sends the audio live as single sideband through the I/Q stream of
   lrb_ssb.c (seam fade, crystal drift correction), by default on the 33 cm
   SSB calling frequency. A's squelch keys B: off air while the input is
   quiet (no idle carrier), up a quarter second after it opens, down 1.5 s
   after it shuts. A CW identification rides over the audio (ducked 10 dB
   under it): the call at 20 wpm as the tail of every transmission, every
   10 minutes while up, and at a key-up 10 minutes after the last (97.119).
   NOAA weather may be relayed on the amateur bands (97.113).

     lrb gw call <CALL>      the call sent as the ID (RAM only; none: no ID)
     lrb gw scan             A's power on the seven NOAA weather channels
     lrb gw [in MHz] [out MHz] [secs N] [dbm N] [lsb] [sq dB] [cont|dry]
         cont: B up the whole session; dry: the keying runs, B stays off
     lrb gw test [in MHz] [out MHz] [secs N] [dbm N] [lsb]
         A records N s of the input; B sends the ID and that audio; A
         demodulates B's SSB back: the ID decoded, the audio compared.
   Defaults: in 162.550, out 903.100 USB, 0 dBm, 30 s (test: 5 s). */
#include "../../core/ls_mem_plain.h"
#include "lrb.h"
#include "lr_wf_session.h"

#include <ctype.h>
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"

bool ls_mesh_radio_hold_bg(bool hold);
void *lrb_fmdemod_new(int off_hz);
size_t lrb_fmdemod_feed(void *d, const int16_t *iq, size_t pairs, float *hz, float *pwr);
void *lrb_ssbmod_new(bool usb);
uint32_t lrb_ssb_rate(void);
size_t lrb_ssbmod_run(void *m, const int16_t *pcm, size_t n, float *scratch, int8_t *out);
int lrb_iqs_open(uint32_t hz, uint32_t rate, int dbm);
size_t lrb_iqs_push(const int8_t *p, size_t pairs);
bool lrb_iqs_done(void);
int lrb_iqs_close(void);
size_t lrb_ssb_to_z(const int16_t *iq, size_t pairs, float *z);
int lr20xx_iq_gain_mode_swap(int mode);
void lrb_b64_line(unsigned idx, const uint8_t *p, size_t n);

static bool s_dump;

/* int16 audio as B64 console lines between "<tag> begin <n> <rate>" and "<tag> end" */
static void dump_audio(const char *tag, const int16_t *a, size_t n, unsigned rate)
{
    printf("%s begin %u %u\n", tag, (unsigned)n, rate);
    for (size_t k = 0, idx = 0; k < n; k += 28, idx++) lrb_b64_line((unsigned)idx, (const uint8_t *)(a + k), (n - k < 28 ? n - k : 28) * 2);
    printf("%s end\n", tag);
}

#define A_RATE    125000
#define OFF_HZ    10000            /* A's LO under the channel */
#define FM_RATE   25000            /* A's FM discriminator output */
#define AU        16000            /* audio into the SSB modulator */
#define DEV_HZ    5000.0f          /* full-scale deviation */
#define LP_N      41               /* 3.4 kHz low-pass at 25k before the 25k -> 16k step */
#define BLK       320              /* 20 ms of audio a modulator pass */
#define WPM       20
#define DIT       (AU * 12 / (10 * WPM))   /* 960 samples, 60 ms */
#define CW_HZ     700.0f
#define CW_RAMP   80               /* 5 ms raised-cosine edges */
#define ID_EVERY  (600LL * 1000000)

static char s_call[16];

/* ---- A: FM in, 16 kHz audio out ---------------------------------------------- */

typedef struct {
    void *dm;
    float fr[64], pw[64];
    float noise, sq_ratio;
    int hold;
    bool open;
    float hp_x1, hp_y1, de_y;
    float lph[LP_N], lpx[2 * LP_N];
    int lpk;
    float rs_t, rs_prev;
    int16_t *ring;
    unsigned cap;
    atomic_uint wr, rd, drops, blocks, resets, opened;
    double pwr_sum;
    unsigned pwr_n;
} gw_in_t;

static void au_push(gw_in_t *g, float s)
{
    const unsigned w = atomic_load_explicit(&g->wr, memory_order_relaxed), r = atomic_load_explicit(&g->rd, memory_order_acquire);
    if (w - r >= g->cap) { atomic_fetch_add(&g->drops, 1); return; }
    float v = s * 32767.0f;
    if (v > 32767.0f) v = 32767.0f;
    if (v < -32767.0f) v = -32767.0f;
    g->ring[w % g->cap] = (int16_t)lrintf(v);
    atomic_store_explicit(&g->wr, w + 1, memory_order_release);
}

/* one discriminator sample (Hz, 0 when the squelch is shut): 250 Hz high-pass
   (CTCSS, DC), 750 us de-emphasis, 3.4 kHz low-pass, linear step to 16 kHz */
static void au_in(gw_in_t *g, float hz)
{
    const float x = hz / DEV_HZ;
    g->hp_y1 = 0.9409f * (g->hp_y1 + x - g->hp_x1);
    g->hp_x1 = x;
    g->de_y += 0.05193f * (g->hp_y1 - g->de_y);
    g->lpx[g->lpk] = g->lpx[g->lpk + LP_N] = 4.0f * g->de_y;   /* x4 brings back the de-emphasis loss at ~1 kHz */
    g->lpk = (g->lpk + 1) % LP_N;
    const float *xv = g->lpx + g->lpk;
    float y = 0;
    for (int i = 0; i < LP_N; i++) y += g->lph[i] * xv[i];
    while (g->rs_t < 1.0f) { au_push(g, g->rs_prev + g->rs_t * (y - g->rs_prev)); g->rs_t += (float)FM_RATE / AU; }
    g->rs_t -= 1.0f;
    g->rs_prev = y;
}

static void gw_consume(void *ctx, const uint8_t *data, size_t bytes, bool spare)
{
    (void)spare;
    gw_in_t *g = ctx;
    if (!data) { atomic_fetch_add(&g->resets, 1); return; }
    atomic_fetch_add(&g->blocks, 1);
    const int16_t *iq = (const int16_t *)data;
    size_t pairs = bytes / 4;
    while (pairs) {
        const size_t take = pairs > 300 ? 300 : pairs;
        const size_t m = lrb_fmdemod_feed(g->dm, iq, take, g->fr, g->pw);
        iq += 2 * take; pairs -= take;
        for (size_t i = 0; i < m; i++) {
            const float p = g->pw[i] + 1.0f;
            g->pwr_sum += p; g->pwr_n++;
            g->noise = p < g->noise ? g->noise * 0.99f + p * 0.01f : g->noise * 0.99999f + p * 0.00001f;
            if (p > g->noise * g->sq_ratio) {
                if (!g->open) { g->open = true; atomic_fetch_add(&g->opened, 1); }
                g->hold = FM_RATE / 4;
            } else if (g->hold > 0 && --g->hold == 0) g->open = false;
            au_in(g, g->open ? g->fr[i] : 0.0f);
        }
    }
}

static unsigned au_level(gw_in_t *g) { return atomic_load(&g->wr) - atomic_load(&g->rd); }
static size_t au_pull(gw_in_t *g, int16_t *out, size_t n)
{
    unsigned r = atomic_load_explicit(&g->rd, memory_order_relaxed);
    const unsigned w = atomic_load_explicit(&g->wr, memory_order_acquire);
    size_t k = 0;
    for (; k < n && r != w; k++, r++) out[k] = g->ring[r % g->cap];
    atomic_store_explicit(&g->rd, r, memory_order_release);
    return k;
}

static bool s_chip_was;
static gw_in_t *gw_in_start(uint32_t hz, unsigned cap, float sq_db)
{
    gw_in_t *g = heap_caps_calloc(1, sizeof(*g), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!g) return NULL;
    g->ring = heap_caps_malloc((size_t)cap * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    g->dm = lrb_fmdemod_new(OFF_HZ);
    if (!g->ring || !g->dm) { free(g->ring); free(g->dm); free(g); return NULL; }
    g->cap = cap;
    g->noise = 1e12f;
    g->sq_ratio = powf(10.0f, sq_db / 10.0f);
    float sum = 0;
    const int M = (LP_N - 1) / 2;
    for (int n = 0; n < LP_N; n++) {
        const float t = (float)(n - M), fc = 3400.0f / FM_RATE;
        const float w = 0.54f - 0.46f * cosf(2 * (float)M_PI * n / (LP_N - 1));
        g->lph[n] = w * (t == 0 ? 2 * fc : sinf(2 * (float)M_PI * fc * t) / ((float)M_PI * t));
        sum += g->lph[n];
    }
    for (int n = 0; n < LP_N; n++) g->lph[n] /= sum;
    bool held = ls_mesh_radio_hold_bg(true);
    for (int i = 0; i < 100 && !held; i++) { vTaskDelay(pdMS_TO_TICKS(10)); held = ls_mesh_radio_hold_bg(true); }
    if (!held) { ls_mesh_radio_hold_bg(false); printf("lrb gw: mesh holds radio A\n"); free(g->ring); free(g->dm); free(g); return NULL; }
    s_chip_was = lr_wf_wide_chip_on();
    lr_wf_set_wide_chip(false);
    const esp_err_t e = lr_wf_start_consumer(hz - OFF_HZ, gw_consume, g);
    if (e != ESP_OK) {
        printf("lrb gw: radio A did not start (%s)\n", esp_err_to_name(e));
        lr_wf_set_wide_chip(s_chip_was);
        ls_mesh_radio_hold_bg(false);
        free(g->ring); free(g->dm); free(g);
        return NULL;
    }
    return g;
}

static void gw_in_stop(gw_in_t *g, lr_wf_stats *st)
{
    lr_wf_stats s;
    lr_wf_stop_if_stats(gw_consume, g, st ? st : &s);
    lr_wf_set_wide_chip(s_chip_was);
    ls_mesh_radio_hold_bg(false);
}

static void gw_in_free(gw_in_t *g)
{
    if (!g) return;
    free(g->ring); free(g->dm); free(g);
}

/* ---- the CW identification ---------------------------------------------------- */

static const char *const MORSE_AZ[26] = {
    ".-", "-...", "-.-.", "-..", ".", "..-.", "--.", "....", "..", ".---", "-.-", ".-..", "--",
    "-.", "---", ".--.", "--.-", ".-.", "...", "-", "..-", "...-", ".--", "-..-", "-.--", "--..",
};
static const char *const MORSE_09[10] = { "-----", ".----", "..---", "...--", "....-", ".....", "-....", "--...", "---..", "----." };

static const char *morse_of(char c)
{
    c = (char)toupper((unsigned char)c);
    if (c >= 'A' && c <= 'Z') return MORSE_AZ[c - 'A'];
    if (c >= '0' && c <= '9') return MORSE_09[c - '0'];
    if (c == '/') return "-..-.";
    return NULL;
}

typedef struct {
    int8_t seg[256];         /* dits: > 0 key down, < 0 key up */
    unsigned n, i, left;
    int ramp;
    float ph;
    bool active;
} cw_t;

static void cw_start(cw_t *c, const char *text)
{
    memset(c, 0, sizeof(*c));
    for (const char *p = text; *p && c->n < sizeof(c->seg) - 12; p++) {
        if (*p == ' ') { if (c->n) c->seg[c->n - 1] = -7; continue; }
        const char *m = morse_of(*p);
        if (!m) continue;
        for (; *m; m++) { c->seg[c->n++] = *m == '.' ? 1 : 3; c->seg[c->n++] = -1; }
        c->seg[c->n - 1] = -3;
    }
    if (c->n) c->seg[c->n - 1] = -7;   /* a word space before the audio comes back */
    c->active = c->n > 0;
    c->left = c->active ? (unsigned)abs(c->seg[0]) * DIT : 0;
}

/* the tone's next sample, 0..1 of full scale; false once the ID is over */
static bool cw_next(cw_t *c, float *out)
{
    if (!c->active) { *out = 0; return false; }
    const bool down = c->seg[c->i] > 0;
    if (down && c->ramp < CW_RAMP) c->ramp++;
    else if (!down && c->ramp > 0) c->ramp--;
    const float a = 0.5f - 0.5f * cosf((float)M_PI * c->ramp / CW_RAMP);
    *out = a * sinf(c->ph);
    c->ph += 2 * (float)M_PI * CW_HZ / AU;
    if (c->ph > 2 * (float)M_PI) c->ph -= 2 * (float)M_PI;
    if (--c->left == 0) {
        if (++c->i == c->n) { c->active = false; return true; }
        c->left = (unsigned)abs(c->seg[c->i]) * DIT;
    }
    return true;
}

static size_t cw_render(const char *text, int16_t *out, size_t max)
{
    cw_t c;
    cw_start(&c, text);
    size_t n = 0;
    float v;
    while (n < max && cw_next(&c, &v)) out[n++] = (int16_t)lrintf(v * 0.6f * 32767.0f);
    return n;
}

/* ---- the live gateway ----------------------------------------------------------- */

#define KEY_HANG  (1500LL * 1000)  /* B stays up 1.5 s after A's squelch shuts */
#define PRE       (AU / 10)        /* audio kept while B is down: 100 ms before the squelch opened */

typedef struct {
    gw_in_t *in;
    uint32_t hz;
    int dbm;
    bool usb, cont, dry;
    float secs;
    atomic_bool quit, done;
    atomic_bool up;
    int err;
    unsigned ids, under, keyups;
    float id_s, air_s;
} gw_out_t;

static TaskHandle_t s_gw_task;

static bool sq_open(gw_in_t *g) { return *(volatile bool *)&g->open; }

/* While B is down the input keeps running: keep only the newest PRE samples. */
static void au_trim(gw_in_t *g, unsigned keep)
{
    const unsigned w = atomic_load_explicit(&g->wr, memory_order_acquire), r = atomic_load_explicit(&g->rd, memory_order_relaxed);
    if (w - r > keep) atomic_store_explicit(&g->rd, w - keep, memory_order_release);
}

/* Squelch keying: B keys up when A's squelch opens (a quarter second of
   audio queued first, so A's block timing never runs B dry), stays up
   KEY_HANG after it shuts, sends the ID as a tail and lets go. Off air
   there is nothing on the output frequency, not even the I/Q stream's
   bottom-level carrier. IDs: at a key-up when the last one is 10 minutes
   old, every 10 minutes while up, and as the tail of every transmission.
   `cont` keeps B up the whole session; `dry` runs the keying without B. */
static void gw_task(void *arg)
{
    gw_out_t *o = arg;
    const uint32_t rate = lrb_ssb_rate();
    const size_t L = rate / AU;
    void *mod = lrb_ssbmod_new(o->usb);
    float *scratch = ls_mem_plain(heap_caps_malloc(2 * BLK * L * sizeof(float), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    int8_t *iq = heap_caps_malloc(2 * BLK * L, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    cw_t *cw = heap_caps_calloc(1, sizeof(cw_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    int16_t pcm[BLK];
    o->err = (!mod || !scratch || !iq || !cw) ? -4 : 0;
    const int64_t t0 = esp_timer_get_time();
    int64_t last_id = t0 - ID_EVERY, last_open = t0, up_t = 0, id_t0 = 0;
    bool up = false, closing = false, ending = false;
    TickType_t wake = xTaskGetTickCount();
    while (!o->err) {
        int64_t now = esp_timer_get_time();
        if (!ending && (atomic_load(&o->quit) || now - t0 >= (int64_t)(o->secs * 1e6f))) ending = true;
        const bool open = o->cont || sq_open(o->in);
        if (open) last_open = now;
        if (!up) {
            if (ending) break;
            if (!open) { au_trim(o->in, PRE); vTaskDelay(pdMS_TO_TICKS(10)); continue; }
            for (int i = 0; i < 100 && au_level(o->in) < AU / 4; i++) vTaskDelay(pdMS_TO_TICKS(5));
            now = esp_timer_get_time();
            if (*s_call && now - last_id >= ID_EVERY) { cw_start(cw, s_call); o->ids++; last_id = id_t0 = now; }
            o->err = o->dry ? 0 : lrb_iqs_open(o->hz, rate, o->dbm);
            if (o->err) break;
            up = true; closing = false; o->keyups++; up_t = now;
            atomic_store(&o->up, true);
            printf("  %.1f s: B up%s\n", (now - t0) / 1e6, cw->active ? " (ID)" : "");
            wake = xTaskGetTickCount();
        }
        if (!closing && (ending || now - last_open >= KEY_HANG)) {
            closing = true;
            if (*s_call && !cw->active) { cw_start(cw, s_call); o->ids++; last_id = id_t0 = now; }
        } else if (closing && open && !ending) closing = false;   /* the squelch came back: stay up */
        if (closing && !cw->active) {
            const int e = o->dry ? 0 : lrb_iqs_close();
            if (!o->err) o->err = e;
            up = false;
            atomic_store(&o->up, false);
            o->air_s += (now - up_t) / 1e6f;
            printf("  %.1f s: B down after %.1f s\n", (now - t0) / 1e6, (now - up_t) / 1e6);
            continue;
        }
        if (*s_call && !cw->active && now - last_id >= ID_EVERY) { cw_start(cw, s_call); o->ids++; last_id = id_t0 = now; }
        size_t k = au_pull(o->in, pcm, BLK);
        if (k < BLK) {
            if (au_level(o->in) == 0 && k == 0) { vTaskDelay(pdMS_TO_TICKS(5)); if (au_level(o->in) == 0) o->under++; }
            for (; k < BLK; k++) pcm[k] = 0;
        }
        for (size_t i = 0; i < BLK; i++) {
            float t;
            if (cw->active && cw_next(cw, &t)) {
                pcm[i] = (int16_t)lrintf(0.3f * pcm[i] + t * 0.6f * 32767.0f);
                if (!cw->active) o->id_s = (esp_timer_get_time() - id_t0) / 1e6f;
            }
        }
        if (o->dry) { vTaskDelayUntil(&wake, pdMS_TO_TICKS(BLK * 1000 / AU)); continue; }
        const size_t n = lrb_ssbmod_run(mod, pcm, BLK, scratch, iq);
        size_t sent = 0;
        while (sent < n && !lrb_iqs_done()) {
            sent += lrb_iqs_push(iq + 2 * sent, n - sent);
            if (sent < n) vTaskDelay(pdMS_TO_TICKS(5));
        }
        if (lrb_iqs_done()) { const int e = lrb_iqs_close(); o->err = e ? e : -5; up = false; break; }
    }
    if (up) {
        const int e = o->dry ? 0 : lrb_iqs_close();
        if (!o->err) o->err = e;
        o->air_s += (esp_timer_get_time() - up_t) / 1e6f;
    }
    atomic_store(&o->up, false);
    free(mod); free(scratch); free(iq); free(cw);
    atomic_store(&o->done, true);
    vTaskSuspend(NULL);
}

static void reap(TaskHandle_t *h)
{
    if (!*h) return;
    for (int i = 0; i < 400 && eTaskGetState(*h) != eSuspended; i++) vTaskDelay(pdMS_TO_TICKS(5));
    if (eTaskGetState(*h) == eSuspended) { vTaskDeleteWithCaps(*h); *h = NULL; }
}

static int gw_run(uint32_t in_hz, uint32_t out_hz, float secs, int dbm, bool usb, float sq_db, bool cont, bool dry)
{
    if (!*s_call) printf("lrb gw: no call set (lrb gw call <CALL>): no ID will be sent\n");
    gw_in_t *g = gw_in_start(in_hz, 2 * AU, sq_db);
    if (!g) return 1;
    gw_out_t *o = heap_caps_calloc(1, sizeof(*o), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!o) { gw_in_stop(g, NULL); gw_in_free(g); return 1; }
    o->in = g; o->hz = out_hz; o->dbm = dbm; o->usb = usb; o->secs = secs; o->cont = cont; o->dry = dry;
    reap(&s_gw_task);
    if (xTaskCreatePinnedToCoreWithCaps(gw_task, "gw", 6144, o, 8, &s_gw_task, 0, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        gw_in_stop(g, NULL); gw_in_free(g); free(o); return 1;
    }
    printf("lrb gw: A hears FM %.4f MHz -> B sends %s %.4f MHz, %d dBm, squelch %.0f dB, %s, ID %s, %.0f s\n", in_hz / 1e6,
           usb ? "USB" : "LSB", out_hz / 1e6, dbm, (double)sq_db,
           dry ? "dry (B stays off)" : cont ? "B up the whole time" : "B keyed by the squelch",
           *s_call ? s_call : "(none)", (double)secs);
    const int64_t t0 = esp_timer_get_time();
    int64_t next = t0 + 5000000;
    while (!atomic_load(&o->done)) {
        vTaskDelay(pdMS_TO_TICKS(50));
        if (esp_timer_get_time() >= next) {
            next += 5000000;
            printf("  t=%llds open=%d opened %u floor %.1f dB B %s, audio queued %u ms, %u dropped, %u dry\n",
                   (long long)((esp_timer_get_time() - t0) / 1000000), g->open, atomic_load(&g->opened),
                   (double)(10.0f * log10f(g->noise)), atomic_load(&o->up) ? "up" : "down", au_level(g) * 1000 / AU,
                   atomic_load(&g->drops), o->under);
        }
    }
    lr_wf_stats st;
    gw_in_stop(g, &st);
    printf("lrb gw: B %s (%d), %u key-ups, %.1f s on air, %u IDs (the last %.1f s), A blocks %u restarts %u lost pairs %lu, "
           "squelch opened %u, audio %u dropped, %u dry\n", o->err ? "error" : "done", o->err, o->keyups, (double)o->air_s,
           o->ids, (double)o->id_s, atomic_load(&g->blocks), atomic_load(&g->resets), (unsigned long)st.lost_pairs,
           atomic_load(&g->opened), atomic_load(&g->drops), o->under);
    gw_in_free(g);
    free(o);
    return 0;
}

/* ---- scan: the NOAA weather channels --------------------------------------------- */

static int gw_scan(void)
{
    static const uint32_t ch[7] = { 162400000, 162425000, 162450000, 162475000, 162500000, 162525000, 162550000 };
    float db[7];
    int best = -1;
    for (int i = 0; i < 7; i++) {
        gw_in_t *g = gw_in_start(ch[i], AU, 8.0f);
        if (!g) return 1;
        vTaskDelay(pdMS_TO_TICKS(150));
        g->pwr_sum = 0; g->pwr_n = 0;
        vTaskDelay(pdMS_TO_TICKS(500));
        db[i] = g->pwr_n ? 10 * log10f((float)(g->pwr_sum / g->pwr_n)) : -99;
        gw_in_stop(g, NULL);
        gw_in_free(g);
        if (best < 0 || db[i] > db[best]) best = i;
    }
    float floor_db = db[0];
    for (int i = 1; i < 7; i++) if (db[i] < floor_db) floor_db = db[i];
    for (int i = 0; i < 7; i++)
        printf("lrb gw scan: %.3f MHz %+5.1f dB over the quietest%s\n", ch[i] / 1e6, (double)(db[i] - floor_db), i == best ? "  <-" : "");
    return 0;
}

/* ---- test: the chain end to end, A checking B -------------------------------------- */

typedef struct { int16_t *iq; unsigned cap; atomic_uint n; atomic_bool armed; } tcap_t;

static void tcap_consume(void *ctx, const uint8_t *data, size_t bytes, bool spare)
{
    (void)spare;
    tcap_t *c = ctx;
    if (!data || !atomic_load(&c->armed)) return;
    const unsigned n = atomic_load(&c->n);
    size_t pairs = bytes / 4;
    if (pairs > c->cap - n) pairs = c->cap - n;
    memcpy(c->iq + 2 * n, data, pairs * 4);
    atomic_store(&c->n, n + (unsigned)pairs);
}

/* morse from an on/off key at 5 ms frames */
static void cw_decode(const uint8_t *on, size_t n, char *out, size_t max)
{
    size_t k = 0, o = 0;
    unsigned *runs = malloc(512 * sizeof(unsigned));
    bool *runon = malloc(512);
    unsigned nr = 0;
    out[0] = 0;
    if (!runs || !runon) { free(runs); free(runon); return; }
    while (k < n && !on[k]) k++;
    while (k < n && nr < 512) {
        const bool v = on[k];
        unsigned len = 0;
        while (k < n && on[k] == v) { len++; k++; }
        runs[nr] = len; runon[nr++] = v;
    }
    unsigned dit = 1000;
    for (unsigned i = 0; i < nr; i++) if (runon[i] && runs[i] >= 3 && runs[i] < dit) dit = runs[i];
    char sym[12];
    unsigned ns = 0;
    for (unsigned i = 0; i <= nr && o < max - 2; i++) {
        const bool flush = i == nr || (!runon[i] && runs[i] >= 2 * dit);
        if (i < nr && runon[i]) { if (ns < sizeof(sym) - 1) sym[ns++] = runs[i] >= 2 * dit ? '-' : '.'; }
        if (flush && ns) {
            sym[ns] = 0;
            char c = '?';
            for (int j = 0; j < 26; j++) if (!strcmp(MORSE_AZ[j], sym)) c = (char)('A' + j);
            for (int j = 0; j < 10; j++) if (!strcmp(MORSE_09[j], sym)) c = (char)('0' + j);
            if (!strcmp(sym, "-..-.")) c = '/';
            out[o++] = c;
            ns = 0;
            if (i < nr && runs[i] >= 5 * dit && o < max - 2) out[o++] = ' ';
        }
    }
    while (o && out[o - 1] == ' ') o--;
    out[o] = 0;
    free(runs); free(runon);
}

static int gw_test(uint32_t in_hz, uint32_t out_hz, float secs, int dbm, bool usb)
{
    const char *id = *s_call ? s_call : "TEST";
    const size_t n_in = (size_t)(secs * AU);
    int rc = 1;
    int16_t *au = NULL;
    tcap_t *c = NULL;
    int8_t *iq = NULL;
    float *z = NULL, *d = NULL, *scratch = NULL;
    /* 1: A records the input */
    gw_in_t *g = gw_in_start(in_hz, (unsigned)n_in + AU, 8.0f);
    if (!g) return 1;
    const int64_t t_in = esp_timer_get_time();
    while (au_level(g) < n_in && esp_timer_get_time() - t_in < (int64_t)(secs * 1e6f) + 3000000) vTaskDelay(pdMS_TO_TICKS(20));
    lr_wf_stats st;
    gw_in_stop(g, &st);
    const float in_db = g->pwr_n ? 10 * log10f((float)(g->pwr_sum / g->pwr_n)) : -99;
    const size_t id_max = 12 * AU;
    au = ls_mem_plain(heap_caps_malloc((id_max + AU / 2 + n_in) * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!au) { printf("lrb gw test: out of memory\n"); goto out; }
    const size_t n_id = cw_render(id, au, id_max), n_gap = AU * 3 / 10;
    memset(au + n_id, 0, n_gap * 2);
    const size_t got = au_pull(g, au + n_id + n_gap, n_in);
    printf("lrb gw test: A recorded %.2f s of FM at %.4f MHz (power %.1f dB, squelch opened %u, lost %lu); ID \"%s\" %.2f s\n",
           got / (double)AU, in_hz / 1e6, (double)in_db, atomic_load(&g->opened), (unsigned long)st.lost_pairs, id,
           n_id / (double)AU);
    gw_in_free(g); g = NULL;
    if (got < (size_t)AU) { printf("lrb gw test: no input to send\n"); goto out; }
    const size_t n_au = n_id + n_gap + got;
    /* 2: B sends it as SSB, A records B */
    const uint32_t rate = lrb_ssb_rate();
    const size_t L = rate / AU, n_pairs = n_au * L;
    void *mod = lrb_ssbmod_new(usb);
    iq = heap_caps_malloc(n_pairs * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    scratch = ls_mem_plain(heap_caps_malloc(2 * BLK * L * sizeof(float), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    c = heap_caps_calloc(1, sizeof(*c), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (c) {
        c->cap = (unsigned)((n_au / (double)AU + 1.0) * A_RATE);
        c->iq = heap_caps_malloc((size_t)c->cap * 4, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    if (!mod || !iq || !scratch || !c || !c->iq) { free(mod); printf("lrb gw test: out of memory\n"); goto out; }
    for (size_t k = 0; k + BLK <= n_au; k += BLK) lrb_ssbmod_run(mod, au + k, BLK, scratch, iq + 2 * k * L);
    free(mod);
    bool held = ls_mesh_radio_hold_bg(true);
    for (int i = 0; i < 100 && !held; i++) { vTaskDelay(pdMS_TO_TICKS(10)); held = ls_mesh_radio_hold_bg(true); }
    if (!held) { ls_mesh_radio_hold_bg(false); printf("lrb gw test: mesh holds radio A\n"); goto out; }
    const bool chip_was = lr_wf_wide_chip_on();
    lr_wf_set_wide_chip(false);
    const int gain_was = lr20xx_iq_gain_mode_swap(2);   /* A's gain held: the ID is read by level */
    int berr = 0;
    if (lr_wf_start_consumer(out_hz - OFF_HZ, tcap_consume, c) != ESP_OK) { printf("lrb gw test: radio A capture did not start\n"); berr = -9; }
    else {
        vTaskDelay(pdMS_TO_TICKS(300));
        atomic_store(&c->armed, true);
        vTaskDelay(pdMS_TO_TICKS(150));
        const size_t n_send = n_au / BLK * BLK * L;
        berr = lrb_iqs_open(out_hz, rate, dbm);
        if (!berr) {
            size_t sent = 0;
            while (sent < n_send && !lrb_iqs_done()) {
                sent += lrb_iqs_push(iq + 2 * sent, n_send - sent);
                if (sent < n_send) vTaskDelay(pdMS_TO_TICKS(10));
            }
            berr = lrb_iqs_close();
        }
        vTaskDelay(pdMS_TO_TICKS(200));
        atomic_store(&c->armed, false);
        lr_wf_stop_if_stats(tcap_consume, c, &st);
    }
    lr20xx_iq_gain_mode_swap(gain_was);
    lr_wf_set_wide_chip(chip_was);
    ls_mesh_radio_hold_bg(false);
    const unsigned na = atomic_load(&c->n);
    printf("lrb gw test: B sent %.2f s of %s at %.4f MHz %d dBm (B %d); A captured %u pairs\n", n_au / (double)AU,
           usb ? "USB" : "LSB", out_hz / 1e6, dbm, berr, na);
    if (berr || na < A_RATE) goto out;
    /* 3: A demodulates B's SSB */
    z = ls_mem_plain(heap_caps_malloc((size_t)(na / 5 + 1) * 2 * sizeof(float), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!z) { printf("lrb gw test: out of memory\n"); goto out; }
    const size_t nz = lrb_ssb_to_z(c->iq, na, z);
    free(c->iq); c->iq = NULL;
    d = ls_mem_plain(heap_caps_malloc(nz * sizeof(float), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!d) { printf("lrb gw test: out of memory\n"); goto out; }
    /* the voice band on the sent side only: complex band-pass 100..3500 Hz */
    enum { BN = 127 };
    float *hr = malloc(2 * BN * sizeof(float)), *hi = hr ? hr + BN : NULL;
    if (!hr) { printf("lrb gw test: out of memory\n"); goto out; }
    {
        const float f0 = usb ? 1800.0f : -1800.0f, half = 1700.0f;
        for (int n = 0; n < BN; n++) {
            const float t = (float)(n - BN / 2);
            const float w = 0.42f - 0.5f * cosf(2 * (float)M_PI * n / (BN - 1)) + 0.08f * cosf(4 * (float)M_PI * n / (BN - 1));
            const float lp = t == 0 ? 2 * half / 25000.0f : sinf(2 * (float)M_PI * half / 25000.0f * t) / ((float)M_PI * t);
            hr[n] = w * lp * cosf(2 * (float)M_PI * f0 / 25000.0f * t);
            hi[n] = w * lp * sinf(2 * (float)M_PI * f0 / 25000.0f * t);
        }
    }
    float pmax = 0;
    for (size_t n = 0; n < nz; n++) {
        float re = 0;
        if (n >= BN) for (int k = 0; k < BN; k++) re += hr[k] * z[2 * (n - k)] - hi[k] * z[2 * (n - k) + 1];
        d[n] = re;
        if (re * re > pmax) pmax = re * re;
    }
    free(hr);
    size_t on = BN;
    while (on < nz && d[on] * d[on] < 0.05f * pmax) on++;
    /* the ID: its tone (700 Hz plus B's offset), then the key at 5 ms frames */
    const size_t id_z = n_id * 25000 / AU, seg = id_z < 25000 ? id_z : 25000;
    float fbest = 0, best = 0;
    for (float f = 400; f <= 1400 && on + seg < nz; f += 2.5f) {
        const float w = 2 * (float)M_PI * f / 25000.0f, dc = cosf(w), ds = sinf(w);
        float sr = 0, si = 0, cr = 1, ci = 0;
        for (size_t n = 0; n < seg; n++) {
            sr += d[on + n] * cr; si -= d[on + n] * ci;
            const float t = cr * dc - ci * ds; ci = cr * ds + ci * dc; cr = t;
            if ((n & 1023) == 1023) { const float k = 1.0f / sqrtf(cr * cr + ci * ci); cr *= k; ci *= k; }
        }
        const float p = sr * sr + si * si;
        if (p > best) { best = p; fbest = f; }
    }
    const size_t nfr = (id_z + 25000 / 4) / 125;
    float *amp = malloc(nfr * sizeof(float));
    uint8_t *key = malloc(nfr);
    char dec[64] = "";
    if (amp && key) {
        float amax = 0;
        const float w = 2 * (float)M_PI * fbest / 25000.0f;
        for (size_t f = 0; f < nfr; f++) {
            float sr = 0, si = 0;
            for (size_t n = 0; n < 125 && on + f * 125 + n < nz; n++) {
                const size_t m = f * 125 + n;
                sr += d[on + m] * cosf(w * m); si -= d[on + m] * sinf(w * m);
            }
            amp[f] = sqrtf(sr * sr + si * si);
            if (amp[f] > amax) amax = amp[f];
        }
        for (size_t f = 0; f < nfr; f++) key[f] = amp[f] > 0.4f * amax;
        cw_decode(key, nfr, dec, sizeof(dec));
        printf("lrb gw test: B on at %.3f s; tone amplitude max %.3g; key runs (5 ms):", on / 25000.0, (double)amax);
        for (size_t f = 0, nrun = 0; f < nfr && nrun < 48; nrun++) {
            const uint8_t v = key[f];
            size_t len = 0;
            while (f < nfr && key[f] == v) { len++; f++; }
            printf(" %c%u", v ? '+' : '-', (unsigned)len);
        }
        printf("\n");
    }
    free(amp); free(key);
    /* the voice: 10 ms log energies, sent against heard, best lag within +-300 ms */
    const size_t v0 = on + (n_id + n_gap) * 25000 / AU;
    const size_t nfi = got / 160;
    float r_best = -2;
    int lag_best = 0;
    float *ei = malloc(nfi * sizeof(float)), *eo = malloc((nfi + 64) * sizeof(float));
    if (ei && eo && v0 > 30 * 250) {
        for (size_t f = 0; f < nfi; f++) {
            double e = 0;
            for (int n = 0; n < 160; n++) { const float x = au[n_id + n_gap + f * 160 + n]; e += x * x; }
            ei[f] = log10f((float)(e / 160) + 1.0f);
        }
        for (size_t f = 0; f < nfi + 60; f++) {
            double e = 0;
            const size_t b = v0 - 30 * 250 + f * 250;
            for (int n = 0; n < 250 && b + n < nz; n++) e += d[b + n] * d[b + n];
            eo[f] = log10f((float)(e / 250) + 1e-6f);
        }
        for (int lag = 0; lag <= 60; lag++) {
            double sx = 0, sy = 0, sxx = 0, syy = 0, sxy = 0;
            for (size_t f = 0; f < nfi; f++) {
                const double x = ei[f], y = eo[f + lag];
                sx += x; sy += y; sxx += x * x; syy += y * y; sxy += x * y;
            }
            const double nn = (double)nfi, cv = sxy - sx * sy / nn, vx = sxx - sx * sx / nn, vy = syy - sy * sy / nn;
            const float r = (vx > 0 && vy > 0) ? (float)(cv / sqrt(vx * vy)) : 0;
            if (r > r_best) { r_best = r; lag_best = lag - 30; }
        }
    }
    free(ei); free(eo);
    printf("lrb gw test: ID tone at %.1f Hz (sent 700): A read \"%s\" (sent \"%s\")%s\n", (double)fbest, dec, id,
           strcmp(dec, id) ? "" : " - match");
    printf("lrb gw test: voice envelope, sent against heard: r = %.2f at %+d ms\n", (double)r_best, lag_best * 10);
    if (s_dump) {   /* what B was given (16 kHz) and what A heard (25 kHz), for the host */
        dump_audio("AUSENT", au, n_au, AU);
        size_t nh = (size_t)(n_au * 25000.0 / AU) + 25000 / 4;
        if (on + nh > nz) nh = nz - on;
        float m = 1e-6f;
        for (size_t k = 0; k < nh; k++) if (fabsf(d[on + k]) > m) m = fabsf(d[on + k]);
        int16_t *h = malloc(nh * 2);
        if (h) {
            for (size_t k = 0; k < nh; k++) h[k] = (int16_t)lrintf(d[on + k] * 30000.0f / m);
            dump_audio("AUHEARD", h, nh, 25000);
            free(h);
        }
    }
    rc = 0;
out:
    if (g) gw_in_free(g);
    free(au); free(iq); free(scratch); free(z); free(d);
    if (c) { free(c->iq); free(c); }
    return rc;
}

int lrb_gw_command(int argc, char **argv)
{
    const char *op = argc >= 3 ? argv[2] : "";
    if (!strcmp(op, "call")) {
        if (argc >= 4) {
            size_t n = 0;
            for (const char *p = argv[3]; *p && n < sizeof(s_call) - 1; p++)
                if (morse_of(*p)) s_call[n++] = (char)toupper((unsigned char)*p);
            s_call[n] = 0;
        }
        printf("lrb gw: ID %s\n", *s_call ? s_call : "(none)");
        return 0;
    }
    if (!strcmp(op, "scan")) return gw_scan();
    const bool test = !strcmp(op, "test");
    uint32_t in_hz = 162550000u, out_hz = 903100000u;
    float secs = test ? 5 : 30, sq = 8;
    int dbm = 0, nf = 0;
    bool usb = true, cont = false, dry = false;
    for (int i = test ? 3 : 2; i < argc; i++) {
        if (!strcmp(argv[i], "secs") && i + 1 < argc) secs = strtof(argv[++i], NULL);
        else if (!strcmp(argv[i], "cont")) cont = true;
        else if (!strcmp(argv[i], "dry")) dry = true;
        else if (!strcmp(argv[i], "dbm") && i + 1 < argc) dbm = atoi(argv[++i]);
        else if (!strcmp(argv[i], "sq") && i + 1 < argc) sq = strtof(argv[++i], NULL);
        else if (!strcmp(argv[i], "lsb")) usb = false;
        else if (!strcmp(argv[i], "usb")) usb = true;
        else if (!strcmp(argv[i], "dump")) s_dump = true;
        else if (!strcmp(argv[i], "nodump")) s_dump = false;
        else if (argv[i][0] >= '0' && argv[i][0] <= '9' && strchr(argv[i], '.')) {
            const uint32_t hz = (uint32_t)lround(strtod(argv[i], NULL) * 1e6);
            if (nf++ == 0) in_hz = hz; else out_hz = hz;
        } else {
            printf("lrb gw call <CALL> | scan | [in MHz] [out MHz] [secs N] [dbm N] [lsb] [sq dB] [cont|dry] | test [in MHz] [out MHz] [secs N] [dbm N] [lsb]\n");
            return 1;
        }
    }
    if (secs < 1) secs = 1;
    if (test && secs > 8) secs = 8;
    if (dbm > 0) dbm = 0;   /* bench rule: 0 dBm at most */
    return test ? gw_test(in_hz, out_hz, secs, dbm, usb) : gw_run(in_hz, out_hz, secs, dbm, usb, sq, cont, dry);
}

/* for lrb_xp.c */
const char *lrb_gw_call(void) { return s_call; }
const char *lrb_morse(char c) { return morse_of(c); }
void lrb_cw_decode(const uint8_t *on, size_t n, char *out, size_t max) { cw_decode(on, n, out, max); }
