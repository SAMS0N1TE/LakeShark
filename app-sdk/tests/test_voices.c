/* lap_voices against a mixer that holds 2048 samples, and lap_wave on tones. */
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lap_voices.h"
#include "lap_wave.h"

static int16_t queue[LAP_VOICES_QUEUE], heard_[400000];
static int waiting, nheard;
static int busy;                        /* so many calls answer LAP_IO_EBUSY */
static bool taken(void) { return busy > 0 && busy--; }
int lap_mixer_config(int c, int v, int d) { (void)v; (void)d; return taken() ? LAP_IO_EBUSY : c < 0 ? -1 : 0; }
int lap_mixer_write(int c, const int16_t *p, int n)
{
    (void)c;
    if (taken()) return LAP_IO_EBUSY;
    if (n > LAP_VOICES_QUEUE - waiting) n = LAP_VOICES_QUEUE - waiting;
    memcpy(queue + waiting, p, (size_t)n * 2);
    waiting += n;
    return n;
}
void lap_mixer_clear(int c) { (void)c; if (!taken()) waiting = 0; }
int lap_mixer_status(int c, lap_operation_t *o)
{
    (void)c; memset(o, 0, sizeof(*o));
    if (taken()) return LAP_IO_EBUSY;
    o->transferred = (uint32_t)nheard; o->state = waiting ? LAP_OPERATION_READY : LAP_OPERATION_DONE;
    return 0;
}
static void speaker(int n)
{
    if (n > waiting) n = waiting;
    memcpy(heard_ + nheard, queue, (size_t)n * 2);
    nheard += n; waiting -= n;
    memmove(queue, queue + n, (size_t)waiting * 2);
}

static lap_voices_t v;
static int16_t ramp[8000], hum[8000];
static void frame(void) { lap_voices_step(&v); speaker(640); }

int main(void)
{
    for (int i = 0; i < 8000; i++) { ramp[i] = (int16_t)(i + 1000); hum[i] = 3000; }
    assert(lap_voices_open(&v, 1, 100));
    frame(); assert(!nheard);                           /* nothing to play, nothing written */

    /* A sound put on top of another is heard in the next frame, not behind the queue. */
    const int a = lap_voices_play(&v, &(lap_sound_t){ .pcm = hum, .n = 8000, .speed = 1, .loud = 1 });
    for (int i = 0; i < 4; i++) frame();
    const int before = nheard;
    assert(waiting > 1000);
    const int b = lap_voices_play(&v, &(lap_sound_t){ .pcm = ramp, .n = 2000, .speed = 1, .loud = 1 });
    assert(a > 0 && b > a);
    frame();
    assert(abs(heard_[before - 1] - 3000) < 3);         /* no gap and no repeat where the queue was taken back */
    for (int i = 100; i < 600; i++) assert(abs(heard_[before + i] - (3000 + ramp[i])) < 40);
    for (int i = 0; i < 30; i++) frame();
    assert(lap_voices_at(&v, a) < 0 && lap_voices_at(&v, b) < 0);
    assert(nheard >= 8000 && nheard < 8000 + LAP_VOICES_QUEUE);
    puts("PASS a sound starts in the frame it is asked for, over what already plays");

    /* The mixer is busy while the app opens, and now and then after: every sound is heard, none twice. */
    static int16_t count[6000];
    for (int i = 0; i < 6000; i++) count[i] = (int16_t)(i + 1);
    for (int late = 1; late < 9; late++) {
        lap_voices_close(&v); nheard = waiting = 0; busy = late;
        lap_voices_open(&v, 1, 100);
        assert(lap_voices_play(&v, &(lap_sound_t){ .pcm = count, .n = 6000, .speed = 1, .loud = 1 }) > 0);
        for (int i = 0; i < 40; i++) {
            if (i == 6) { busy = late; assert(lap_voices_play(&v, &(lap_sound_t){ .pcm = hum, .n = 10, .speed = 1, .loud = 0 }) > 0); }
            frame();
        }
        assert(nheard >= 6000 && !busy);
        for (int i = 40; i < 5960; i++) assert(abs(heard_[i] - (i + 1)) < 3);
    }
    puts("PASS a mixer that is busy at the start or later loses no sound and doubles none");

    /* Speed, backwards, later, round and round: straight off the mix. */
    static int16_t out[9000];
    memset(&v, 0, sizeof(v)); nheard = waiting = 0;
    lap_voices_open(&v, 1, 100);
    lap_voices_play(&v, &(lap_sound_t){ .pcm = ramp, .n = 8000, .speed = 2, .loud = 1, .in = 500 });
    lap_voices_mix(&v, 0, out, 5000);
    assert(!out[499] && abs(out[500 + 1000] - ramp[2000]) < 4 && !out[4600]);
    lap_voices_stop(&v, 0);
    lap_voices_play(&v, &(lap_sound_t){ .pcm = ramp, .n = 8000, .speed = -1, .loud = 1 });
    lap_voices_mix(&v, 0, out, 5000);
    assert(abs(out[1000] - ramp[6999]) < 4);
    lap_voices_stop(&v, 0);
    const int r = lap_voices_play(&v, &(lap_sound_t){ .pcm = ramp, .n = 1000, .speed = 1, .loud = 1, .loop = true });
    lap_voices_mix(&v, 0, out, 5000);
    assert(abs(out[4500] - ramp[500]) < 4);
    for (int i = 0; i < 20; i++) frame();
    assert(lap_voices_at(&v, r) >= 0);
    puts("PASS speed, backwards, a later start and a loop");

    /* Eight loud ones stay inside full scale, and the ninth takes the oldest's place. */
    lap_voices_stop(&v, 0);
    static int16_t loud[4000];
    for (int i = 0; i < 4000; i++) loud[i] = i & 32 ? 32000 : -32000;
    int first = 0;
    for (int i = 0; i < 9; i++) { const int id = lap_voices_play(&v, &(lap_sound_t){ .pcm = loud, .n = 4000, .speed = 1, .loud = 4 }); if (!i) first = id; assert(id > 0); }
    assert(lap_voices_at(&v, first) < 0);
    lap_voices_mix(&v, v.played, out, 3000);
    for (int i = 40; i < 3000; i++) assert(abs(out[i]) > 25000 && (out[i] > 0) == (loud[i] > 0));
    lap_voices_close(&v);
    puts("PASS too much at once is bent, not wrapped");

    /* The colour goes up with the pitch, silence has none, the last sound is found. */
    static lap_mark_t mark[1000];
    static int16_t pcm[16000];
    lap_wave_t w;
    static const int HZ[8] = { 100, 300, 600, 1000, 1500, 2400, 3500, 6000 };
    for (int k = 0; k < 8; k++) {
        lap_wave_init(&w, mark, 1000, 16000);
        for (int i = 0; i < 16000; i++) pcm[i] = (int16_t)(8000 * sinf(6.2831853f * (float)HZ[k] * (float)i / 16000));
        lap_wave_put(&w, pcm, 16000);
        int right = 0;
        for (int i = 0; i < w.n; i++) right += mark[i].pitch == k;
        assert(w.n == 62 && right > 50 && abs(mark[30].peak - 62) < 4);
    }
    memset(pcm, 0, sizeof(pcm));
    lap_wave_init(&w, mark, 200, 16000);
    w.ring = true;
    for (int s = 0; s < 9; s++) {                       /* half a second of sound in every one, longer than the ring */
        for (int i = 0; i < 16000; i++) pcm[i] = (int16_t)(i < 8000 ? 6000 * sinf((float)i * .3f) : i % 7);
        lap_wave_put(&w, pcm, 16000);
    }
    uint32_t from, to;
    assert(w.n == 200 && w.total == 562 && lap_wave_at(&w, 0, 1, 0, 100).pitch == LAP_WAVE_STILL);
    assert(lap_wave_last(&w, 10, &from, &to) && from >= 498 && from <= 501 && to - from >= 31 && to - from <= 34);
    assert(lap_wave_around(&w, 452, 10, &from, &to) && from >= 436 && to <= 471);
    puts("PASS pitch to colour, and the last sound found on a tape that goes round");
    return 0;
}
