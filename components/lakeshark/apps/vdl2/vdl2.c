#include "vdl2_priv.h"

#include <string.h>

#define PI_F      3.14159265f
#define TWO_PI_F  6.28318531f
#define SYNC_THR  4.0f
#define SYNC_PRE  9.0f
#define PHERR_MAX 1000.0f
#define LPF_HZ    9500.0f
#define AFC_STEP  0.25f
#define AFC_MAX   8000.0f
#define DEC_MIN   126000u
#define GATE      4.0f
#define WARM_N    400
#define STUCK_RUN 2200
#define LOOP_A    0.1f
#define LOOP_B    0.002f

static const float PRE_PHASE[V2_PRE] = {
    0.0f * PI_F / 4, 3.0f * PI_F / 4, -3.0f * PI_F / 4, 1.0f * PI_F / 4,
    1.0f * PI_F / 4, 2.0f * PI_F / 4, 0.0f * PI_F / 4, 4.0f * PI_F / 4,
    -3.0f * PI_F / 4, 4.0f * PI_F / 4, -2.0f * PI_F / 4, 3.0f * PI_F / 4,
    1.0f * PI_F / 4, -2.0f * PI_F / 4, -3.0f * PI_F / 4, 0.0f * PI_F / 4
};

static const uint8_t GRAY[8] = { 0, 1, 3, 2, 6, 7, 5, 4 };

static float fast_atan2(float y, float x)
{
    const float ax = x < 0 ? -x : x;
    const float ay = y < 0 ? -y : y;
    if (ax == 0.0f && ay == 0.0f) return 0.0f;
    const bool swap = ay > ax;
    const float a = swap ? ax / ay : ay / ax;
    const float s = a * a;
    float r = ((-0.0464964749f * s + 0.15931422f) * s - 0.327622764f) * s * a + a;
    if (swap) r = PI_F / 2 - r;
    if (x < 0) r = PI_F - r;
    return y < 0 ? -r : r;
}

static float tan_small(float x)
{
    const float x2 = x * x;
    return x * (1.0f + x2 * (1.0f / 3 + x2 * (2.0f / 15 + x2 * (17.0f / 315 + x2 * (62.0f / 2835)))));
}

size_t vdl2_size(void) { return sizeof(struct vdl2); }

static void nco_set(vdl2_t *v, float hz);

static void design(vdl2_t *v)
{
    static const float Q[2] = { 0.5411961f, 1.3065630f };
    const float k = tan_small(PI_F * LPF_HZ / (float)v->in_rate);
    for (int s = 0; s < 2; s++) {
        const float norm = 1.0f / (1.0f + k / Q[s] + k * k);
        v->bq_b[s][0] = k * k * norm;
        v->bq_b[s][1] = 2.0f * v->bq_b[s][0];
        v->bq_b[s][2] = v->bq_b[s][0];
        v->bq_a[s][0] = 2.0f * (k * k - 1.0f) * norm;
        v->bq_a[s][1] = (1.0f - k / Q[s] + k * k) * norm;
    }
    v->step = (float)v->in_rate / (float)VDL2_RATE;
    v->dc_a = 2.0f * PI_F * 40.0f / (float)v->in_rate;
    nco_set(v, v->nco_hz);
}

static void nco_set(vdl2_t *v, float hz)
{
    if (hz > AFC_MAX) hz = AFC_MAX;
    if (hz < -AFC_MAX) hz = -AFC_MAX;
    v->nco_hz = hz;
    const float w = TWO_PI_F * hz / (float)v->in_rate;
    const float w2 = w * w;
    v->nco_wc = 1.0f - w2 * 0.5f + w2 * w2 * (1.0f / 24.0f);
    v->nco_ws = w * (1.0f - w2 * (1.0f / 6.0f) + w2 * w2 * (1.0f / 120.0f));
}

void v2_afc_update(vdl2_t *v)
{
    if (v->st.frames == v->frames_at_sync) return;
    const float resid = v->cw * (float)VDL2_SYM_RATE / TWO_PI_F;
    nco_set(v, v->nco_hz + AFC_STEP * resid);
}

static void search_reset(vdl2_t *v)
{
    v->state = V2_SEARCH;
    v->dec_state = V2_DEC_HEADER;
    v->sk = 0;
    v->ph_valid = false;
    v->pherr[1] = v->pherr[2] = PHERR_MAX;
    v->nbits = 0;
    v->need_bits = 27;
}

void vdl2_reset(vdl2_t *v)
{
    memset(v->z, 0, sizeof(v->z));
    v->nco_cr = 1.0f;
    v->nco_ci = 0.0f;
    v->dcx = v->dcy = 0.0f;
    v->px = v->py = 0.0f;
    v->nxt = 0.0f;
    v->primed = false;
    v->dc_hold = false;
    v->phi_idx = 0;
    v->dec_n = 0;
    v->dec_re = v->dec_im = 0.0f;
    memset(v->ph, 0, sizeof(v->ph));
    memset(v->rr, 0, sizeof(v->rr));
    memset(v->rg, 0, sizeof(v->rg));
    v->pwr_lp = 0.0f;
    v->pwr_nf = 0.0f;
    v->open_run = 0;
    v->warm = 0;
    search_reset(v);
}

bool vdl2_set_rate(vdl2_t *v, uint32_t in_rate_hz)
{
    if (in_rate_hz < VDL2_MIN_IN || in_rate_hz > 4000000u) return false;
    v->dec = in_rate_hz >= 2u * DEC_MIN ? (int)(in_rate_hz / DEC_MIN) : 1;
    v->dec_k = 1.0f / (float)v->dec;
    v->in_rate = in_rate_hz / (uint32_t)v->dec;
    design(v);
    vdl2_reset(v);
    return true;
}

vdl2_t *vdl2_init(void *mem, const vdl2_sink_t *sink)
{
    vdl2_t *v = mem;
    if (!v) return NULL;
    memset(v, 0, sizeof(*v));
    if (sink) v->sink = *sink;
    v->dec = 1;
    v->dec_k = 1.0f;
    v->in_rate = 125000;
    design(v);
    vdl2_reset(v);
    return v;
}

void vdl2_set_sink(vdl2_t *v, const vdl2_sink_t *sink)
{
    if (sink) v->sink = *sink;
}

const vdl2_stats_t *vdl2_stats(const vdl2_t *v) { return &v->st; }

bool vdl2_in_burst(const vdl2_t *v) { return v->state == V2_SYMBOLS; }

static float wrap_pi(float d)
{
    while (d > PI_F) d -= TWO_PI_F;
    while (d < -PI_F) d += TWO_PI_F;
    return d;
}

static float ph_at(const vdl2_t *v, float off)
{
    if (off >= 0.0f) return v->ph[v->phi_idx];
    int i = (int)off;
    if ((float)i > off) i--;
    const float fr = off - (float)i;
    int i0 = v->phi_idx + i;
    while (i0 < 0) i0 += V2_SYNC_BUF;
    if (fr == 0.0f) return v->ph[i0];
    int i1 = i0 + 1;
    if (i1 >= V2_SYNC_BUF) i1 = 0;
    const float a = v->ph[i0];
    return a + fr * wrap_pi(v->ph[i1] - a);
}

static float sync_metric(const vdl2_t *v, float d, float *slope)
{
    float err[V2_PRE];
    float prev = 0, unwrap = 0, mean = 0;
    for (int i = 0; i < V2_PRE; i++) {
        const float e = ph_at(v, d - (float)((V2_PRE - 1 - i) * VDL2_SPS)) - PRE_PHASE[i];
        if (i > 0) {
            const float dd = e - prev;
            if (dd > PI_F) unwrap -= TWO_PI_F;
            else if (dd < -PI_F) unwrap += TWO_PI_F;
        }
        prev = e;
        err[i] = e + unwrap;
        mean += err[i];
    }
    mean /= V2_PRE;
    float num = 0;
    for (int i = 0; i < V2_PRE; i++) {
        err[i] -= mean;
        num += ((float)i - 7.5f) * err[i];
    }
    const float sl = num / 340.0f;
    float sum = 0;
    for (int i = 0; i < V2_PRE; i++) {
        const float r = err[i] - sl * ((float)i - 7.5f);
        sum += r * r;
    }
    *slope = sl;
    return sum;
}

static bool sync_eval(vdl2_t *v)
{
    float slope;
    const float sum = sync_metric(v, 0.0f, &slope);
    bool hit = false;
    if (v->pherr[1] < SYNC_PRE && sum > v->pherr[1] && v->pherr[2] >= v->pherr[1]) {
        float best = 1e30f, bd = -3.0f, bs = 0.0f;
        for (float d = -2.5f; d <= 0.5f; d += 0.25f) {
            float sl;
            const float m = sync_metric(v, d, &sl);
            if (m < best) {
                best = m;
                bd = d;
                bs = sl;
            }
        }
        if (best < SYNC_THR) {
            v->prev_phi = ph_at(v, bd);
            v->dphi = bs;
            v->theta = v->prev_phi;
            v->cw = bs;
            v->kprev = 0;
            v->tn = bd + 12.0f;
            hit = true;
        }
    }
    v->pherr[2] = v->pherr[1];
    v->pherr[1] = sum;
    return hit;
}

static void burst_begin(vdl2_t *v)
{
    v->state = V2_SYMBOLS;
    v->dc_hold = true;
    v->dec_state = V2_DEC_HEADER;
    v->lfsr = 0x6959u;
    v->nbits = 0;
    v->need_bits = 27;
    v->sym_pwr = 0.0f;
    v->sym_n = 0;
    v->pherr[1] = v->pherr[2] = PHERR_MAX;
    v->st.syncs++;
    v->frames_at_sync = v->st.frames;
    v->st.last_offset_hz = (int32_t)(v->dphi * (float)VDL2_SYM_RATE / TWO_PI_F);
}

static void symbol(vdl2_t *v, float re, float im, float phi)
{
    const float pred = v->theta + v->cw;
    float zp = phi - pred;
    while (zp < -PI_F) zp += TWO_PI_F;
    while (zp >= PI_F) zp -= TWO_PI_F;
    const float q = zp * (4.0f / PI_F);
    const int ka = (int)(q < 0.0f ? q - 0.5f : q + 0.5f);
    const float err = (q - (float)ka) * (PI_F / 4);
    v->theta = pred + LOOP_A * err;
    v->cw += LOOP_B * err;
    const int kk = (ka - v->kprev) & 7;
    v->kprev = ka;
    v->prev_phi = phi;
    v->sym_pwr += re * re + im * im;
    v->sym_n++;
    const uint8_t g = GRAY[kk & 7];
    if (v->nbits + 3 > V2_BITS_CAP) {
        search_reset(v);
        return;
    }
    for (int b = 2; b >= 0; b--) {
        const uint32_t l = v->lfsr;
        const uint32_t sc = ((l >> 0) ^ (l >> 14)) & 1u;
        v->lfsr = (l >> 1) | (sc << 14);
        v->bits[v->nbits++] = (uint8_t)(((g >> b) & 1u) ^ sc);
    }
    if (v->nbits >= v->need_bits) v2_burst_decode(v);
}

static void dec_sample(vdl2_t *v, float re, float im)
{
    v->rg[0][0] = v->rg[1][0];
    v->rg[0][1] = v->rg[1][1];
    v->rg[1][0] = v->rg[2][0];
    v->rg[1][1] = v->rg[2][1];
    v->rg[2][0] = v->rg[3][0];
    v->rg[2][1] = v->rg[3][1];
    v->rg[3][0] = re;
    v->rg[3][1] = im;
    if (v->state == V2_SEARCH) {
        if (++v->phi_idx >= V2_SYNC_BUF) v->phi_idx = 0;
        v->rr[v->phi_idx][0] = re;
        v->rr[v->phi_idx][1] = im;
        if (++v->sk < V2_SYNC_SKIP) return;
        v->sk = 0;
        const float p = re * re + im * im;
        v->pwr_lp += (p - v->pwr_lp) * 0.1f;
        if (v->warm < WARM_N) {
            v->warm++;
            v->pwr_nf = v->pwr_lp;
            return;
        }
        const bool open = v->pwr_lp > GATE * v->pwr_nf;
        if (open) {
            if (v->open_run < STUCK_RUN + 1) v->open_run++;
        } else {
            v->open_run = 0;
        }
        v->dc_hold = open && v->open_run <= STUCK_RUN;
        if (v->dc_hold) {
            if (v->ph_valid) {
                v->ph[v->phi_idx] = fast_atan2(im, re);
            } else {
                for (int i = 0; i < V2_SYNC_BUF; i++) v->ph[i] = fast_atan2(v->rr[i][1], v->rr[i][0]);
                v->ph_valid = true;
            }
            if (sync_eval(v)) burst_begin(v);
        } else {
            v->ph_valid = false;
            v->pwr_nf += (v->pwr_lp - v->pwr_nf) * 0.001f;
            v->pherr[1] = v->pherr[2] = PHERR_MAX;
        }
        return;
    }
    v->tn -= 1.0f;
    if (v->tn >= 1.0f) return;
    float mu = v->tn;
    if (mu < 0.0f) mu = 0.0f;
    const float c0 = -mu * (mu - 1.0f) * (mu - 2.0f) * (1.0f / 6.0f);
    const float c1 = (mu + 1.0f) * (mu - 1.0f) * (mu - 2.0f) * 0.5f;
    const float c2 = -(mu + 1.0f) * mu * (mu - 2.0f) * 0.5f;
    const float c3 = (mu + 1.0f) * mu * (mu - 1.0f) * (1.0f / 6.0f);
    const float yr = c0 * v->rg[0][0] + c1 * v->rg[1][0] + c2 * v->rg[2][0] + c3 * v->rg[3][0];
    const float yi = c0 * v->rg[0][1] + c1 * v->rg[1][1] + c2 * v->rg[2][1] + c3 * v->rg[3][1];
    v->tn += (float)VDL2_SPS;
    symbol(v, yr, yi, fast_atan2(yi, yr));
}

static inline float biquad(const vdl2_t *v, int ch, int s, float x, float (*z)[2])
{
    (void)ch;
    const float y = v->bq_b[s][0] * x + z[s][0];
    z[s][0] = v->bq_b[s][1] * x - v->bq_a[s][0] * y + z[s][1];
    z[s][1] = v->bq_b[s][2] * x - v->bq_a[s][1] * y;
    return y;
}

static inline void in_sample(vdl2_t *v, float re, float im)
{
    if (!v->dc_hold) {
        v->dcx += (re - v->dcx) * v->dc_a;
        v->dcy += (im - v->dcy) * v->dc_a;
    }
    re -= v->dcx;
    im -= v->dcy;
    if (v->nco_ws != 0.0f) {
        const float nr = v->nco_cr * v->nco_wc - v->nco_ci * v->nco_ws;
        const float ni = v->nco_cr * v->nco_ws + v->nco_ci * v->nco_wc;
        const float g = 1.5f - 0.5f * (nr * nr + ni * ni);
        v->nco_cr = nr * g;
        v->nco_ci = ni * g;
        const float xr = re * v->nco_cr + im * v->nco_ci;
        im = im * v->nco_cr - re * v->nco_ci;
        re = xr;
    }
    re = biquad(v, 0, 0, re, v->z[0]);
    re = biquad(v, 0, 1, re, v->z[0]);
    im = biquad(v, 1, 0, im, v->z[1]);
    im = biquad(v, 1, 1, im, v->z[1]);
    if (!v->primed) {
        v->px = re;
        v->py = im;
        v->primed = true;
        v->nxt = 1.0f;
        return;
    }
    while (v->nxt < 1.0f) {
        const float f = v->nxt;
        dec_sample(v, v->px + (re - v->px) * f, v->py + (im - v->py) * f);
        v->nxt += v->step;
    }
    v->nxt -= 1.0f;
    v->px = re;
    v->py = im;
}

static inline void raw_sample(vdl2_t *v, float re, float im)
{
    if (v->dec == 1) {
        in_sample(v, re, im);
        return;
    }
    v->dec_re += re;
    v->dec_im += im;
    if (++v->dec_n < v->dec) return;
    in_sample(v, v->dec_re * v->dec_k, v->dec_im * v->dec_k);
    v->dec_n = 0;
    v->dec_re = v->dec_im = 0.0f;
}

void vdl2_feed_u8(vdl2_t *v, const uint8_t *iq, size_t pairs)
{
    const float k = 1.0f / 127.5f;
    for (size_t i = 0; i < pairs; i++)
        raw_sample(v, ((float)iq[2 * i] - 127.5f) * k, ((float)iq[2 * i + 1] - 127.5f) * k);
}

void vdl2_feed_s16(vdl2_t *v, const int16_t *iq, size_t pairs)
{
    const float k = 1.0f / 32768.0f;
    for (size_t i = 0; i < pairs; i++) raw_sample(v, (float)iq[2 * i] * k, (float)iq[2 * i + 1] * k);
}

void vdl2_feed_f32(vdl2_t *v, const float *iq, size_t pairs)
{
    for (size_t i = 0; i < pairs; i++) raw_sample(v, iq[2 * i], iq[2 * i + 1]);
}
