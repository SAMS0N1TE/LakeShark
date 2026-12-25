/* See lap_voices.h. A voice is a function of the stream's position and nothing
   else, so any stretch can be mixed again and comes out the same. */
#include "lap_voices.h"
#include <math.h>
#include <string.h>

static int length(const lap_sound_t *s)         /* in stream samples */
{
    const float a = fabsf(s->speed);
    return a > .01f ? (int)((float)s->n / a) : 0;
}
void lap_voices_mix(const lap_voices_t *v, uint32_t at, int16_t *out, int n)
{
    static float sum[LAP_VOICES_QUEUE];
    while (n > 0) {
        const int k = n < LAP_VOICES_QUEUE ? n : LAP_VOICES_QUEUE;
        memset(sum, 0, (size_t)k * sizeof(sum[0]));
        for (int i = 0; i < LAP_VOICES; i++) {
            const lap_sound_t *s = &v->s[i];
            const int len = v->id[i] ? length(s) : 0;
            if (len < 1) continue;
            const float a = fabsf(s->speed);
            int t = (int)(at - v->from[i]);             /* below 0: not yet */
            int j = 0;
            if (t < 0) { j = -t; t = 0; }
            if (s->loop) t %= len;
            for (; j < k; j++, t++) {
                if (t >= len) { if (!s->loop) break; t = 0; }
                float p = (float)t * a;
                if (s->speed < 0) p = (float)(s->n - 1) - p;
                int q = (int)p;
                if (q < 0) q = 0;
                if (q >= s->n) q = s->n - 1;
                const float f = p - (float)q;
                const float one = s->pcm[q], two = s->pcm[q + 1 < s->n ? q + 1 : q];
                /* Two milliseconds up and down at the ends: no click. */
                const int edge = t < len - t ? t : len - t;
                sum[j] += (one + (two - one) * f) * s->loud * (edge < 32 ? (float)edge / 32 : 1);
            }
        }
        for (int j = 0; j < k; j++) {
            /* Straight up to two thirds, bent above that, never past full scale. */
            float x = sum[j] / 32768.0f;
            const float m = fabsf(x);
            if (m > .66f) { const float y = .66f + .33f * (1 - 1 / (1 + (m - .66f) * 3)); x = x < 0 ? -y : y; }
            out[j] = (int16_t)(x * 32767);
        }
        out += k; at += (uint32_t)k; n -= k;
    }
}
static bool ready(lap_voices_t *v);
bool lap_voices_open(lap_voices_t *v, int channel, int volume)
{
    memset(v, 0, sizeof(*v));
    v->channel = channel; v->volume = volume;
    v->next = 1;
    return ready(v);
}
/* The board's mixer says LAP_IO_EAGAIN until it has seen that the app was opened, and
   LAP_IO_EBUSY while it works: both pass, so it is asked again every frame. */
static bool ready(lap_voices_t *v)
{
    lap_operation_t st;
    if (v->on) return true;
    if (!v->next || lap_mixer_config(v->channel, v->volume, 100) || lap_mixer_status(v->channel, &st)) return false;
    lap_mixer_clear(v->channel);
    v->base = st.transferred; v->lost0 = st.dropped;
    return v->on = true;
}
static bool heard(lap_voices_t *v)
{
    lap_operation_t st;
    if (!v->on || lap_mixer_status(v->channel, &st)) return false;
    v->empty = st.state == LAP_OPERATION_DONE;
    const uint32_t p = st.transferred - v->base;
    v->played = (int32_t)(p - v->out) > 0 ? v->out : p;
    v->lost = st.dropped - v->lost0;
    for (int i = 0; i < LAP_VOICES; i++)
        if (v->id[i] && !v->s[i].loop && (int32_t)(v->played - v->from[i]) >= length(&v->s[i])) v->id[i] = 0;
    return true;
}
int lap_voices_play(lap_voices_t *v, const lap_sound_t *s)
{
    if (!v->next || !s->pcm || length(s) < 1) return 0;
    heard(v);
    int at = 0;
    for (int i = 0; i < LAP_VOICES; i++) {
        if (!v->id[i]) { at = i; break; }
        if (v->id[i] < v->id[at]) at = i;
    }
    v->s[at] = *s;
    v->from[at] = v->played + s->in;
    if ((int32_t)(v->from[at] - v->out) < 0) v->again = true;
    return v->id[at] = v->next++;
}
void lap_voices_stop(lap_voices_t *v, int id)
{
    for (int i = 0; i < LAP_VOICES; i++) if (v->id[i] && (!id || v->id[i] == id)) { v->id[i] = 0; v->again = true; }
}
float lap_voices_at(const lap_voices_t *v, int id)
{
    for (int i = 0; id && i < LAP_VOICES; i++) {
        if (v->id[i] != id) continue;
        const int len = length(&v->s[i]);
        int t = (int)(v->played - v->from[i]);
        if (t < 0) return 0;
        if (v->s[i].loop) t %= len;
        return (float)t / (float)len;
    }
    return -1;
}
void lap_voices_step(lap_voices_t *v)
{
    static int16_t pcm[LAP_VOICES_QUEUE];
    if (!ready(v) || !heard(v)) return;
    if (v->again) {                                     /* take back what nobody has heard yet */
        lap_mixer_clear(v->channel);
        if (!heard(v) || !v->empty) return;             /* it was busy: still there, the next frame asks again */
        /* what left the queue meanwhile is gone: go on from what was heard */
        v->out = v->played;
        v->again = false;
    }
    bool any = v->keep;
    for (int i = 0; i < LAP_VOICES; i++) any |= v->id[i] != 0;
    if (!any) return;
    const int room = LAP_VOICES_QUEUE - (int)(v->out - v->played);
    if (room < 1) return;
    lap_voices_mix(v, v->out, pcm, room);
    const int n = lap_mixer_write(v->channel, pcm, room);
    if (n > 0) v->out += (uint32_t)n;
}
void lap_voices_close(lap_voices_t *v)
{
    if (v->on) lap_mixer_clear(v->channel);
    memset(v, 0, sizeof(*v));
}
