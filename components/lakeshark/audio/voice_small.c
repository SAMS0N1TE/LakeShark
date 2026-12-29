#include "voice_small.h"
#include "voice_said.h"
#include "nvoice/nvoice.h"
#include "speech_text.h"
#include "words/word_reader.h"

#include "esp_heap_caps.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define IDS  208                        /* what the voices were trained on, and a word more */
#define TAPS 72                         /* at 48 kHz; every second one meets a sample */
#define HIST (TAPS / 2)
#define ENGINE 1                        /* one more whenever the same signs sound different */
#define GAIN 1.9f                       /* brings them to the level of the formant voices, rms */
#define KNEE 0.70f

typedef struct {
    void *file, *mem;
    size_t len, mem_len;
    nv_t *nv;
    float fir[TAPS];
    /* one sentence: 24 kHz in, 16 kHz out */
    float in[HIST + NV_HOP + HIST];
    int have, base;                     /* samples in in[], and which one in[0] is */
    int next;                           /* the next output sample */
    voice_sink_fn sink;
    void *ctx;
    uint32_t made;
    uint64_t name;                      /* of the voice, for voice_said.h */
    voice_style_t style;
    voice_fx_state_t *fx;
} small_t;
static small_t *s;

static uint64_t mix(uint64_t h, const void *p, size_t n)       /* FNV-1a, 64 bits */
{
    for (const uint8_t *b = p; n--; b++) h = (h ^ *b) * 0x100000001B3ull;
    return h;
}
static void *psram(size_t n) { return heap_caps_aligned_alloc(16, n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); }

bool voice_small_is_open(void) { return s != NULL; }
void voice_small_close(void)
{
    if (!s) return;
    heap_caps_free(s->file);
    heap_caps_free(s->mem);
    heap_caps_free(s->fx);
    heap_caps_free(s);
    s = NULL;
}
bool voice_small_open(void *file, size_t len, void *allocation)
{
    voice_small_close();
    small_t *n = psram(sizeof(*n));
    if (n) memset(n, 0, sizeof(*n));
    if (n && (n->mem_len = nv_mem(file, len)) && (n->mem = psram(n->mem_len)) && (n->nv = nv_init(file, len, n->mem, n->mem_len, NULL, 0))) {
        n->file = allocation;
        n->len = len;
        float sum = 0;
        for (int i = 0; i < TAPS; i++) {        /* passes to 7.4 kHz */
            const float x = (float)i - (TAPS - 1) / 2.0f, w = 0.5f - 0.5f * cosf(6.2831853f * ((float)i + 0.5f) / TAPS);
            n->fir[i] = sinf(3.14159265f * 2 * 7400 / 48000 * x) / x * w;
            sum += n->fir[i];
        }
        for (int i = 0; i < TAPS; i++) n->fir[i] *= 2 / sum * GAIN;
        const uint32_t engine = ENGINE;
        n->name = mix(mix(0xCBF29CE484222325ull, &engine, 4), file, len);
        s = n;
        voice_small_style(NULL);
        return true;
    }
    if (n) heap_caps_free(n->mem);
    heap_caps_free(n);
    heap_caps_free(allocation);
    return false;
}

static const voice_style_t PLAIN = { .how = { 1, 1, 1, 0 }, .slower = 1 };
void voice_small_style(const voice_style_t *style)
{
    if (!s) return;
    s->style = style ? *style : PLAIN;
    if (s->style.fx && !s->fx && !(s->fx = psram(voice_fx_bytes()))) s->style.fx = VOICE_FX_NONE;
    nv_style(s->nv, &s->style.how);
}

/* name=number, names of voice_style_t; false for anything else. */
bool voice_style_read(const char *p, voice_style_t *out)
{
    static const struct { const char *name; float low, high; } PART[] = {
        { "pitch", 0.4f, 1.6f }, { "melody", 0, 2 }, { "size", 0.8f, 1.3f }, { "even", 0, 1 },
        { "slower", 0.6f, 1.6f }, { "pause", 0, 1500 }, { "effect", 0, VOICE_FX_COUNT - 1 },
    };
    float v[7] = { 1, 1, 1, 0, 1, 0, 0 };
    *out = PLAIN;
    for (;;) {
        p += strspn(p, " \r\n\t");
        if (!*p) break;
        const size_t name = strcspn(p, "= \r\n\t"), all = strcspn(p, " \r\n\t");
        if (p[name] != '=') return false;
        const char *val = p + name + 1;
        const size_t len = all - name - 1;
        if (name == 5 && !memcmp(p, "voice", 5)) {
            if (!len || len >= sizeof(out->voice)) return false;
            memcpy(out->voice, val, len);
            out->voice[len] = 0;
        } else {
            unsigned k = 0;
            while (k < 7 && !(strlen(PART[k].name) == name && !memcmp(p, PART[k].name, name))) k++;
            if (k == 7) return false;
            char *end;
            v[k] = strtof(val, &end);
            if (!len || end != val + len || !(v[k] >= PART[k].low && v[k] <= PART[k].high)) return false;
        }
        p += all;
    }
    out->how = (nv_style_t){ v[0], v[1], v[2], v[3] };
    out->slower = v[4];
    out->pause = (int)v[5];
    out->fx = (voice_fx_t)v[6];
    return voice_id_ok(out->voice);
}

/* Peaks above the knee bend instead of being cut. */
static int16_t loud(float a)
{
    const float m = fabsf(a);
    if (m > KNEE) {
        const float over = (m - KNEE) / (1.0f - KNEE), b = KNEE + (0.95f - KNEE) * over / (1.0f + over);
        a = a < 0 ? -b : b;
    }
    return (int16_t)(a * 32767.0f);
}

static bool pcm(const float *x, int n, void *ctx)
{
    (void)ctx;
    int16_t out[NV_HOP * 2 / 3 + 2];
    int k = 0;
    if (x) memcpy(s->in + s->have, x, (size_t)n * sizeof(float));
    else memset(s->in + s->have, 0, (size_t)n * sizeof(float));
    s->have += n;
    for (;; s->next++) {
        const int c = s->next * 3, odd = c & 1;         /* place at 48 kHz */
        const int first = (c + odd - TAPS / 2) / 2 - s->base;
        if (first + TAPS / 2 > s->have) break;
        float a = 0;
        const float *f = s->fir + odd, *p = s->in + first;
        for (int i = 0; i < TAPS / 2; i++) a += f[2 * i] * p[i];
        out[k++] = loud(a);
    }
    const int c = s->next * 3, keep = (c + (c & 1) - TAPS / 2) / 2 - s->base;
    if (keep > 0) {
        memmove(s->in, s->in + keep, (size_t)(s->have - keep) * sizeof(float));
        s->have -= keep;
        s->base += keep;
    }
    if (s->style.fx) voice_fx_run(s->fx, out, k);
    s->made += (uint32_t)k;
    voice_said_add(out, k);
    return !k || s->sink(out, k, s->ctx);
}

/* Stage the complete cached sentence before emitting it. If the card goes
   away halfway through a read, synthesize just this sentence from PSRAM. */
static bool again(int all, voice_say_t *r)
{
    int16_t *part = psram((size_t)all * sizeof(*part));
    if (!part) return false;
    const bool ready = voice_said_read(0, part, all);
    if (ready) {
        *r = VOICE_SAY_DONE;
        for (int at = 0; at < all; at += 320) {
            const int n = all - at < 320 ? all - at : 320;
            if (!s->sink(part + at, n, s->ctx)) { *r = VOICE_SAY_STOPPED; break; }
            s->made += (uint32_t)n;
        }
    }
    heap_caps_free(part);
    return ready;
}

static voice_say_t make(const uint8_t *ids, int n)
{
    memset(s->in, 0, HIST * sizeof(float));
    s->have = HIST;
    s->base = -HIST;
    s->next = 0;
    if (s->style.fx) voice_fx_begin(s->fx, s->style.fx);
    if (nv_begin(s->nv, ids, n, s->style.slower, pcm, NULL) != NV_MORE) return VOICE_SAY_NO;
    int r;
    while ((r = nv_step(s->nv)) == NV_MORE)
        if (!s->sink(NULL, 0, s->ctx)) return VOICE_SAY_STOPPED;
    if (r == NV_E_STOPPED) return VOICE_SAY_STOPPED;
    if (r != NV_DONE) return VOICE_SAY_NO;
    if (!pcm(NULL, HIST, NULL)) return VOICE_SAY_STOPPED;
    for (int left = voice_fx_tail(s->style.fx); left > 0; left -= NV_HOP)       /* an effect rings out */
        if (!pcm(NULL, NV_HOP, NULL)) return VOICE_SAY_STOPPED;
    return VOICE_SAY_DONE;
}

voice_say_t voice_small_say(const char *text, voice_sink_fn sink, void *ctx, uint32_t *samples)
{
    char words[240];
    uint8_t ids[IDS];
    int n;
    bool any = false, pause = false;
    if (!s) return VOICE_SAY_NO;
    s->sink = sink;
    s->ctx = ctx;
    s->made = 0;
    while (speech_text_next(&text, words, sizeof(words))) {
        const char *p = words;
        while (word_reader_ids(&p, ids, IDS, &n)) {
            for (int left = pause ? s->style.pause * 16 : 0; left > 0; left -= 160) {
                static const int16_t quiet[160];
                s->made += 160;
                if (!s->sink(quiet, 160, s->ctx)) return VOICE_SAY_STOPPED;
            }
            const uint64_t key = mix(mix(mix(s->name, &s->style.how, sizeof(s->style.how)), (const float[2]){ s->style.slower, (float)s->style.fx }, 8), ids, (size_t)n);
            const int kept = voice_said_find(key);
            voice_say_t r;
            if (!kept || !again(kept, &r)) {
                (void)voice_said_begin(key);
                r = make(ids, n);
                voice_said_end(r == VOICE_SAY_DONE);
            }
            *samples = s->made;
            if (r == VOICE_SAY_NO) return VOICE_SAY_NO;
            if (r != VOICE_SAY_DONE) return r;
            pause = p > words && strchr(".!?", p[-1]) != NULL;
            any = true;
        }
    }
    return any ? VOICE_SAY_DONE : VOICE_SAY_NO;
}
