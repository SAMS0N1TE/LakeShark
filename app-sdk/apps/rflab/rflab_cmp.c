#include "rflab_cmp.h"
#include <math.h>
#include <string.h>

static float lin(float db) { return powf(10.0f, db / 10.0f); }
static float dbl(float p) { return 10.0f * log10f(p > 1e-20f ? p : 1e-20f); }

void cmp_levels(const rflab_result_t *r, uint32_t bw, float *snr, float *sig, float *noise)
{
    const float n = lin(r->noise_dbfs_hz) * (float)bw;
    float s = lin(r->chan_dbfs) - n;
    if (s < n * 0.05f) s = n * 0.05f;                   /* 13 dB under the noise in the channel: nothing there */
    *noise = dbl(n); *sig = dbl(s); *snr = *sig - *noise;
}
void cmp_begin(cmp_take_t *t, int seconds)
{
    memset(t, 0, sizeof(*t));
    lap_ab_clear(&t->snr, 1000, seconds);
    lap_ab_clear(&t->sig, 1000, seconds);
    lap_ab_clear(&t->noise, 1000, seconds);
}
void cmp_feed(cmp_take_t *t, const rflab_result_t *r, uint32_t bw, const float *spec, uint32_t now, float forget)
{
    float snr, sig, noise;
    cmp_levels(r, bw, &snr, &sig, &noise);
    lap_ab_add(&t->snr, snr, now); lap_ab_add(&t->sig, sig, now); lap_ab_add(&t->noise, noise, now);
    t->n++;
    const float w = forget > 1.0f / (float)t->n ? forget : 1.0f / (float)t->n;
    for (int i = 0; i < CMP_COLS; i++) t->lin[i] += (lin(spec[i]) - t->lin[i]) * w;
    t->clip += (r->clip_pct - t->clip) * w;
}
void cmp_end(const cmp_take_t *t, cmp_run_t *o)
{
    o->snr = lap_ab_mean(&t->snr); o->snr_err = lap_ab_error(&t->snr);
    o->sig = lap_ab_mean(&t->sig); o->sig_err = lap_ab_error(&t->sig);
    o->noise = lap_ab_mean(&t->noise); o->noise_err = lap_ab_error(&t->noise);
    o->clip = t->clip;
    for (int i = 0; i < CMP_COLS; i++) o->spec[i] = (int16_t)(dbl(t->lin[i]) * 10);
}

const char *cmp_fits(const cmp_how_t *a, const cmp_how_t *b)
{
    if (a->hz != b->hz) return "ANOTHER FREQUENCY";
    if (a->bw != b->bw || a->off != b->off) return "ANOTHER CHANNEL";
    if (a->rate != b->rate || strncmp(a->radio, b->radio, sizeof(a->radio))) return "ANOTHER RADIO";
    return NULL;
}
cmp_two_t cmp_two(const cmp_run_t *a, const cmp_run_t *b)
{
    /* A run that came out differently when it was measured again is not surer than that. */
    const float ea = a->snr_err >= LAP_AB_OPEN ? LAP_AB_OPEN : sqrtf(a->snr_err * a->snr_err + a->drift * a->drift);
    const float eb = b->snr_err >= LAP_AB_OPEN ? LAP_AB_OPEN : sqrtf(b->snr_err * b->snr_err + b->drift * b->drift);
    cmp_two_t c;
    c.levels = a->how.gain != CMP_AUTO && a->how.gain == b->how.gain;
    c.snr = lap_ab_compare(a->snr, ea, b->snr, eb, 0.5f);
    c.sig = lap_ab_compare(a->sig, a->sig_err, b->sig, b->sig_err, 0.5f);
    c.noise = lap_ab_compare(a->noise, a->noise_err, b->noise, b->noise_err, 0.5f);
    return c;
}
const char *cmp_why(const cmp_two_t *c)
{
    if (c->snr.verdict == LAP_AB_UNSURE) return "it scatters more than the difference";
    if (!c->levels) return "";
    const int s = c->sig.verdict == LAP_AB_MORE ? 1 : c->sig.verdict == LAP_AB_LESS ? -1 : 0;
    const int n = c->noise.verdict == LAP_AB_MORE ? 1 : c->noise.verdict == LAP_AB_LESS ? -1 : 0;
    if (c->snr.verdict == LAP_AB_SAME)
        return s > 0 && n > 0 ? "louder only: signal and noise rose together" : s < 0 && n < 0 ? "quieter only: signal and noise fell together" : "";
    if (c->snr.verdict == LAP_AB_MORE)
        return s > 0 ? n > 0 ? "more of both, of the signal most" : n < 0 ? "more signal and less noise" : "more signal, the noise stayed"
             : n < 0 ? s < 0 ? "less of both, of the noise most" : "the same signal, less noise" : "";
    return s < 0 ? n > 0 ? "less signal and more noise" : n < 0 ? "less of both, of the signal most" : "less signal, the noise stayed"
         : n > 0 ? s > 0 ? "more of both, of the noise most" : "the same signal, more noise" : "";
}
