#include "ls_bearing.h"
#include "ls_df_fit.h"

#include <math.h>
#include <string.h>

static float clamp01(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }
static float wrap360(float a) { return fmodf(fmodf(a, 360.0f) + 360.0f, 360.0f); }
static float wrap180(float a) { return wrap360(a + 180.0f) - 180.0f; }

/* ------------------------------------------------------------ heading -- */

void ls_brg_head_judge(const ls_brg_head_in_t *in, ls_brg_head_t *out)
{
    if (!out) return;
    out->state = LS_BRG_HEAD_NONE;
    out->deg = out->sigma = NAN;
    out->why = "NO COMPASS";
    if (!in || !in->imu) return;
    out->why = "NO HEADING";
    if (!in->valid || !isfinite(in->deg)) return;
    out->deg = wrap360(in->deg);
    const float sg = in->sigma;
    out->sigma = 90.0f;
    /* Held edge-on: neither the top nor the back points anywhere. */
    if (in->low_confidence) { out->why = "TILTED"; return; }
    if (!in->calibrated) { out->state = LS_BRG_HEAD_NOCAL; out->why = "CALIBRATE"; return; }
    if (in->interference) {
        out->state = LS_BRG_HEAD_BENT; out->why = "MAG BENT";
        out->sigma = isfinite(sg) && sg > 45 ? sg : 45;
        return;
    }
    /* USB charge current bends the field 10-25 uT, as much as the horizontal
       field itself; the learner takes its share off once it has seen turns. */
    if (in->usb && !in->learnt) {
        out->state = LS_BRG_HEAD_ROUGH; out->why = "ON USB";
        out->sigma = isfinite(sg) && sg > 20 ? sg : 20;
        return;
    }
    if (isfinite(sg) && sg > 20) { out->state = LS_BRG_HEAD_ROUGH; out->why = "ROUGH"; out->sigma = sg; return; }
    out->state = LS_BRG_HEAD_OK; out->why = "";
    out->sigma = isfinite(sg) ? sg : 8.0f;
}

/* ------------------------------------------------------------- motion -- */

#define WALK_SD   0.07f    /* g: a hand-held board bobs this much with each step */
#define CALM_SD   0.045f
#define WALK_S    1.0f
#define TURN_DPS  12.0f
#define SHAKE_LOW 1.35f    /* g: back under this ends a peak */

void ls_brg_motion_reset(ls_brg_motion_t *m) { if (m) memset(m, 0, sizeof(*m)); }

void ls_brg_motion_step(ls_brg_motion_t *m, const float a[3], float yaw_dps, float dt)
{
    if (!m || !a) return;
    const float n = sqrtf(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
    if (!isfinite(n)) return;
    if (!(dt > 0)) dt = 0.05f;
    if (dt > 0.5f) dt = 0.5f;
    const float d = n - 1.0f, k = fminf(1.0f, dt / 0.6f);
    if (!m->started) {
        m->started = true;
        m->var = d * d;
        m->yaw = isfinite(yaw_dps) ? fabsf(yaw_dps) : 0;
        m->down_armed = a[2] > -0.5f;
    } else {
        m->var += (d * d - m->var) * k;
        if (isfinite(yaw_dps)) m->yaw += (fabsf(yaw_dps) - m->yaw) * k;
    }
    m->clock += dt;

    const float sd = sqrtf(m->var);
    if (sd > WALK_SD) { m->walk_s += dt; m->calm_s = 0; }
    else if (sd < CALM_SD) { m->calm_s += dt; m->walk_s = 0; }
    if (m->state == LS_BRG_WALKING) {
        if (m->calm_s >= WALK_S) m->state = m->yaw > TURN_DPS ? LS_BRG_TURNING : LS_BRG_STILL;
    } else if (m->walk_s >= WALK_S) {
        m->state = LS_BRG_WALKING;
    } else {
        m->state = m->yaw > TURN_DPS ? LS_BRG_TURNING : LS_BRG_STILL;
    }

    /* Face down for most of a second: one flip, then not again until the
       glass has come back up. */
    if (a[2] < -0.8f) {
        m->down_s += dt;
        if (m->down_armed && m->down_s >= LS_BRG_FLIP_S) { m->flips++; m->down_armed = false; }
    } else {
        m->down_s = 0;
        if (a[2] > -0.3f) m->down_armed = true;
    }

    /* A firm shake: three peaks over LS_BRG_SHAKE_G inside LS_BRG_SHAKE_S.
       Walking reaches about 1.4 g at a heel strike and never three times in
       a second. A quiet spell after each shake so one is never counted twice. */
    if (m->shake_quiet > 0) m->shake_quiet -= dt;
    const bool was = m->over;
    if (n > LS_BRG_SHAKE_G) m->over = true;
    else if (n < SHAKE_LOW) m->over = false;
    if (m->over && !was && m->shake_quiet <= 0) {
        if (!m->peaks || m->clock - m->first_peak > LS_BRG_SHAKE_S) { m->peaks = 0; m->first_peak = m->clock; }
        if (++m->peaks >= LS_BRG_SHAKE_PEAKS) { m->shakes++; m->peaks = 0; m->shake_quiet = 1.5f; }
    }
}

const char *ls_brg_motion_name(int state)
{
    return state == LS_BRG_WALKING ? "WALKING" : state == LS_BRG_TURNING ? "TURNING" : "STILL";
}

/* ---------------------------------------------------------------- map -- */

void ls_brg_clear(ls_brg_map_t *m)
{
    if (!m) return;
    const bool frozen = m->frozen;
    memset(m, 0, sizeof(*m));
    m->level = NAN;
    m->frozen = frozen;
}

void ls_brg_hold(ls_brg_map_t *m, bool frozen) { if (m) m->frozen = frozen; }

bool ls_brg_add(ls_brg_map_t *m, const ls_brg_head_t *head, int motion, bool weigh,
                float level, int64_t now_us)
{
    if (!m || !isfinite(level)) return false;
    if (m->frozen) { m->why_out = 3; return false; }
    /* HOTTER / COLDER from every level, walking or not: that is what it is for. */
    if (!isfinite(m->level) || !isfinite(m->fast)) {
        m->fast = m->slow = level;
    } else {
        const float dt = now_us > m->level_us ? (float)(now_us - m->level_us) / 1e6f : 0.0f;
        m->fast += (level - m->fast) * fminf(1.0f, dt / 1.5f);
        m->slow += (level - m->slow) * fminf(1.0f, dt / 8.0f);
    }
    m->level = level;
    m->level_us = now_us;
    m->last_head = head ? head->state : LS_BRG_HEAD_NONE;
    if (!head || !LS_BRG_HEAD_USABLE(head->state) || !isfinite(head->deg)) {
        m->kept_out++; m->why_out = 1;
        return false;
    }
    if (weigh && motion == LS_BRG_WALKING) { m->kept_out++; m->why_out = 2; return false; }
    ls_df_add(&m->sw, head->deg, level, now_us);
    if (isfinite(head->sigma)) m->head_off += (head->sigma - m->head_off) / (m->filed < 50 ? m->filed + 1 : 50);
    m->filed++;
    m->filed_us = now_us;
    m->why_out = 0;
    return true;
}

int ls_brg_trend(const ls_brg_map_t *m, int64_t now_us, float *heat)
{
    if (heat) *heat = 0;
    if (!m || !isfinite(m->level) || (!m->frozen && now_us - m->level_us >= 5000000)) return 0;
    const float d = m->fast - m->slow;
    if (heat) *heat = d;
    return d >= 2.0f ? 1 : d <= -2.0f ? -1 : 0;
}

void ls_brg_fix(ls_brg_map_t *m, int method, int64_t now_us, int64_t max_age_us, ls_brg_fix_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    out->bearing = out->spread = out->alt = out->level = out->floor = out->top = NAN;
    if (!m) return;
    if (max_age_us <= 0) max_age_us = LS_BRG_AGE_US;
    if (!m->frozen) {
        /* A held peak lets go after 4 s at 1.5 dB/s, down to what that
           direction last heard; a direction unheard for max_age is gone. */
        static const ls_df_decay_t D = { 4.0f, 1.5f };
        ls_df_age(&m->sw, now_us, max_age_us);
        ls_df_decay(&m->sw, now_us, &D);
    }
    out->level = m->level;
    out->samples = m->filed;
    out->trend = ls_brg_trend(m, now_us, &out->heat);
    bool any = false;
    for (int i = 0; i < LS_DF_BINS && !any; i++) any = m->sw.count[i] > 0;
    if (any) { out->floor = m->sw.floor; out->top = m->sw.top; }
    if (m->filed_us && any)
        out->fresh = m->frozen ? 1.0f : clamp01(1.0f - (float)(now_us - m->filed_us) / (float)max_age_us);
    const bool null = method == LS_BRG_NULL;
    ls_df_estimate_t e;
    const bool held = ls_df_estimate(&m->sw, null ? LS_DF_NULL : LS_DF_PEAK, &e);
    out->coverage = e.coverage;
    out->contrast = e.contrast;
    /* FIND's fit aims by the whole turn and says how well it knows
       (ls_df_fit.h); the held peak, which one lucky read in a fade can win,
       is only the fallback for a turn too gappy to fit, and never sure. */
    ls_df_fit_t fit;
    const bool fitted = ls_df_fit(&m->sw, null ? LS_DF_NULL : LS_DF_FIT, NULL, &fit);
    if (!held && !fitted) return;
    out->valid = true;
    float sigma = 45.0f;
    if (fitted) {
        out->bearing = fit.bearing;
        sigma = hypotf(fit.sigma, m->head_off);
        out->spread = fminf(90.0f, fmaxf(5.0f, 2.0f * sigma));
        out->ambiguous = fit.ambiguous;
        out->alt = fit.alt;
    } else {
        out->bearing = e.bearing;
        out->spread = e.spread;
    }
    /* A second lobe nearly as tall, well away from the first: a reflection
       or the back of a flat-held whip. Either could be the answer. */
    if (!null && !out->ambiguous) {
        ls_df_peak_t pk[3];
        const int n = ls_df_peaks(&m->sw, 3.0f, pk, 3);
        float main_prom = 0;
        for (int i = 0; i < n; i++)
            if (fabsf(wrap180(pk[i].bearing - out->bearing)) <= 30.0f && pk[i].prominence > main_prom) main_prom = pk[i].prominence;
        for (int i = 0; i < n && main_prom > 0; i++)
            if (fabsf(wrap180(pk[i].bearing - out->bearing)) > 60.0f && pk[i].prominence >= 0.6f * main_prom) {
                out->ambiguous = true; out->alt = pk[i].bearing; break;
            }
    }
    const float sure = clamp01(1.0f - (sigma - 4.0f) / 26.0f);       /* 4 degrees sure, 30 not at all */
    const float cov = clamp01((out->coverage - 150.0f) / 180.0f);
    const float smp = clamp01(m->filed / 30.0f);
    float c = 100.0f * sure * (0.35f + 0.65f * cov) * (0.5f + 0.5f * smp);
    if (fitted) {
        c *= 0.4f + 0.6f * clamp01(fit.r2 / 0.6f);
        /* How far one direction's level jumps from its neighbours', against
           the lobe's depth: the fit's sigma takes the reads as independent,
           and with a read or two a bin in heavy fading they are not. */
        float r2 = 0;
        int rn = 0;
        float a = ls_df_typical(&m->sw, LS_DF_BINS - 2), b = ls_df_typical(&m->sw, LS_DF_BINS - 1);
        for (int i = 0; i < LS_DF_BINS; i++) {
            const float d = ls_df_typical(&m->sw, i), r = b - 0.5f * (a + d);
            if (isfinite(r)) { r2 += r * r; rn++; }
            a = b; b = d;
        }
        const float rough = rn ? sqrtf(r2 / rn) / 1.22f : 0.0f;
        c *= clamp01(1.0f - (rough / fmaxf(fit.depth, 1.0f) - 0.08f) / 0.25f);
    }
    if (out->ambiguous) c *= 0.6f;
    if (m->last_head == LS_BRG_HEAD_ROUGH) c *= 0.6f;
    if (out->fresh < 0.25f) c *= 0.7f;
    out->confidence = (int)lroundf(c < 0 ? 0 : c > 100 ? 100 : c);
}

void ls_brg_bins(const ls_brg_map_t *m, float out[LS_DF_BINS])
{
    if (!out) return;
    for (int i = 0; i < LS_DF_BINS; i++) out[i] = m ? ls_df_typical(&m->sw, i) : NAN;
}

const char *ls_brg_point(float deg)
{
    static const char *const P[16] = { "N", "NNE", "NE", "ENE", "E", "ESE", "SE", "SSE",
                                       "S", "SSW", "SW", "WSW", "W", "WNW", "NW", "NNW" };
    if (!isfinite(deg)) return "--";
    const float h = wrap360(deg);
    return P[(int)(h / 22.5f + 0.5f) % 16];
}

bool ls_brg_gesture(const ls_brg_live_t *l, uint16_t seen[2], bool flip, bool shake)
{
    if (!l || !seen) return false;
    const bool hit = (flip && l->flips != seen[0]) || (shake && l->shakes != seen[1]);
    seen[0] = l->flips;
    seen[1] = l->shakes;
    return hit;
}
