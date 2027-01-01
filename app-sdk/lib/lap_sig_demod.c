#include "lap_sig_private.h"
#include <stdlib.h>

size_t lap_sig_ws_need(uint32_t pairs)
{
#if SIZE_MAX <= UINT32_MAX
    if (pairs > (SIZE_MAX - LAP_SIG_FIXED - LAP_SIG_JOB - 40u) / 4u) return SIZE_MAX;
#endif
    return (size_t)pairs * 4u + LAP_SIG_FIXED + LAP_SIG_JOB + 40u;
}

uint32_t lap_sig_isqrt(uint32_t x)
{
    /* The float root is at most a step off once x needs more than 24 bits. */
    uint32_t root = (uint32_t)sqrtf((float)x);
    if (root > 65535u) root = 65535u;
    while (root * root > x) --root;
    while (root < 65535u && (root + 1u) * (root + 1u) <= x) ++root;
    return root;
}

/* afp_demod: atan2 of the integer complex product, in Q15 of pi. */
static const int16_t lap_sig_atan[129] = {
    0, 81, 163, 244, 326, 407, 489, 570, 651, 732, 813, 894,
    975, 1056, 1136, 1217, 1297, 1377, 1457, 1537, 1617, 1696, 1775, 1854,
    1933, 2012, 2090, 2168, 2246, 2324, 2401, 2478, 2555, 2632, 2708, 2784,
    2860, 2935, 3010, 3085, 3159, 3233, 3307, 3380, 3453, 3526, 3599, 3670,
    3742, 3813, 3884, 3955, 4025, 4095, 4164, 4233, 4302, 4370, 4438, 4505,
    4572, 4639, 4705, 4771, 4836, 4901, 4966, 5030, 5094, 5157, 5220, 5282,
    5344, 5406, 5467, 5528, 5589, 5649, 5708, 5768, 5826, 5885, 5943, 6000,
    6058, 6114, 6171, 6227, 6282, 6337, 6392, 6446, 6500, 6554, 6607, 6660,
    6712, 6764, 6815, 6867, 6917, 6968, 7018, 7068, 7117, 7166, 7214, 7262,
    7310, 7358, 7405, 7451, 7498, 7544, 7589, 7635, 7679, 7724, 7768, 7812,
    7856, 7899, 7942, 7984, 8026, 8068, 8110, 8151, 8192,
};

int16_t lap_sig_angle(int re, int im)
{
    unsigned x = (unsigned)(re < 0 ? -re : re);
    unsigned y = (unsigned)(im < 0 ? -im : im);
    unsigned hi = x > y ? x : y, lo = x > y ? y : x;
    if (!hi) return 0;
    unsigned ratio = (lo << 14) / hi;
    unsigned index = ratio >> 7, frac = ratio & 127u;
    int angle = lap_sig_atan[index];
    if (frac) angle += ((lap_sig_atan[index + 1] - angle) * (int)frac + 64) / 128;
    if (y > x) angle = 16384 - angle;
    if (re < 0) angle = 32768 - angle;
    if (angle > 32767) angle = 32767;
    return (int16_t)(im < 0 ? -angle : angle);
}

int16_t lap_sig_frequency(const int8_t *iq, uint32_t i)
{
    if (!i) return LAP_SIG_NOISE;
    const int8_t *q = iq + (size_t)i * 2u;
    const int8_t *p = q - 2;
    return lap_sig_angle(p[0] * q[0] + p[1] * q[1], p[0] * q[1] - p[1] * q[0]);
}

/* Circular average of unit phase steps over three blocks. The lag product's
 * magnitude carries the AGC envelope, so normalize before accumulating.
 * Compute one angle per block and reject incoherent noise. */
uint32_t lap_sig_phase_blocks(const int8_t *iq, uint32_t n, int16_t *v)
{
    int re[3] = {0}, im[3] = {0};
    unsigned used[3] = {0};
    uint32_t blocks = n / LAP_SIG_PHASE_BLOCK + (n % LAP_SIG_PHASE_BLOCK != 0);
    for (uint32_t b = 0; b <= blocks; ++b) {
        unsigned slot = b % 3;
        re[slot] = im[slot] = 0;
        used[slot] = 0;
        if (b < blocks) {
            uint32_t start = b * LAP_SIG_PHASE_BLOCK;
            unsigned count = n - start < LAP_SIG_PHASE_BLOCK ? n - start : LAP_SIG_PHASE_BLOCK;
            for (unsigned j = !start; j < count; ++j) {
                const int8_t *q = iq + (size_t)(start + j) * 2u, *p = q - 2;
                int x = p[0] * q[0] + p[1] * q[1], y = p[0] * q[1] - p[1] * q[0];
                int ax = x < 0 ? -x : x, ay = y < 0 ? -y : y;
                int norm = ax > ay ? ax + 3 * ay / 8 : ay + 3 * ax / 8;
                if (!norm) continue;
                int gain = 1048576 / norm;
                re[slot] += x * gain / 4096;
                im[slot] += y * gain / 4096;
                ++used[slot];
            }
        }
        if (!b) continue;
        int x = re[0] + re[1] + re[2], y = im[0] + im[1] + im[2];
        int floor = (int)(used[0] + used[1] + used[2]) * 80;
        v[b - 1] = used[(b - 1) % 3] && x*x + y*y > floor*floor ?
                   lap_sig_angle(x, y) : LAP_SIG_NOISE;
    }
    return blocks;
}

static const int16_t lap_sig_sine[257] = {
    0, 201, 402, 603, 804, 1005, 1206, 1407, 1608, 1809, 2009, 2210,
    2410, 2611, 2811, 3012, 3212, 3412, 3612, 3811, 4011, 4210, 4410, 4609,
    4808, 5007, 5205, 5404, 5602, 5800, 5998, 6195, 6393, 6590, 6786, 6983,
    7179, 7375, 7571, 7767, 7962, 8157, 8351, 8545, 8739, 8933, 9126, 9319,
    9512, 9704, 9896, 10087, 10278, 10469, 10659, 10849, 11039, 11228, 11417, 11605,
    11793, 11980, 12167, 12353, 12539, 12725, 12910, 13094, 13279, 13462, 13645, 13828,
    14010, 14191, 14372, 14553, 14732, 14912, 15090, 15269, 15446, 15623, 15800, 15976,
    16151, 16325, 16499, 16673, 16846, 17018, 17189, 17360, 17530, 17700, 17869, 18037,
    18204, 18371, 18537, 18703, 18868, 19032, 19195, 19357, 19519, 19680, 19841, 20000,
    20159, 20317, 20475, 20631, 20787, 20942, 21096, 21250, 21403, 21554, 21705, 21856,
    22005, 22154, 22301, 22448, 22594, 22739, 22884, 23027, 23170, 23311, 23452, 23592,
    23731, 23870, 24007, 24143, 24279, 24413, 24547, 24680, 24811, 24942, 25072, 25201,
    25329, 25456, 25582, 25708, 25832, 25955, 26077, 26198, 26319, 26438, 26556, 26674,
    26790, 26905, 27019, 27133, 27245, 27356, 27466, 27575, 27683, 27790, 27896, 28001,
    28105, 28208, 28310, 28411, 28510, 28609, 28706, 28803, 28898, 28992, 29085, 29177,
    29268, 29358, 29447, 29534, 29621, 29706, 29791, 29874, 29956, 30037, 30117, 30195,
    30273, 30349, 30424, 30498, 30571, 30643, 30714, 30783, 30852, 30919, 30985, 31050,
    31113, 31176, 31237, 31297, 31356, 31414, 31470, 31526, 31580, 31633, 31685, 31736,
    31785, 31833, 31880, 31926, 31971, 32014, 32057, 32098, 32137, 32176, 32213, 32250,
    32285, 32318, 32351, 32382, 32412, 32441, 32469, 32495, 32521, 32545, 32567, 32589,
    32609, 32628, 32646, 32663, 32678, 32692, 32705, 32717, 32728, 32737, 32745, 32752,
    32757, 32761, 32765, 32766, 32767,
};

int16_t lap_sig_sin_q15(uint32_t phase)
{
    unsigned i = phase >> 22;
    if (i & 256u) i = (i & 512u) + 512u - i;
    int v = lap_sig_sine[i & 511u];
    return (int16_t)((phase >> 31) ? -v : v);
}

static int16_t lap_sig_envelope(uint32_t power)
{
    uint32_t amplitude = (lap_sig_isqrt(power << 16) * 23260u + 16384u) / 32768u;
    return (int16_t)(amplitude > 32767u ? 32767u : amplitude);
}


typedef struct { uint32_t phase; int32_t freq, carrier; } lap_sig_costas_t;

static lap_sig_costas_t lap_sig_costas_init(const lap_sig_params_t *p, float rate)
{
    int32_t carrier = 0;
    if (p && p->mod == LAP_SIG_PSK && rate > 0.0f && isfinite(rate) &&
        fabsf(p->offset_hz) <= rate * 0.5f)
        carrier = (int32_t)roundf(p->offset_hz / rate * 65536.0f);
    return (lap_sig_costas_t){UINT32_C(1025347913), 0, carrier};
}

/* costa_demod: phase in turns, Q15 loop error and gains. */
static int16_t lap_sig_costas(const int8_t *x, unsigned bps, lap_sig_costas_t *loop)
{
    int co = lap_sig_sin_q15(loop->phase + UINT32_C(0x40000000));
    int si = lap_sig_sin_q15(loop->phase);
    int a = ((2 * x[0] + 1) * co + (2 * x[1] + 1) * si) / 255;
    int b = ((2 * x[1] + 1) * co - (2 * x[0] + 1) * si) / 255;
    int err = a * b / 32768;
    if (bps == 2) err = (a >= 0 ? b : -b) - (b >= 0 ? a : -a);
    if (err > 32767) err = 32767;
    if (err < -32767) err = -32767;
    loop->freq += err * 45 / 4096;
    if (loop->freq > 10430) loop->freq = 10430;
    if (loop->freq < -10430) loop->freq = -10430;
    loop->phase += (uint32_t)(loop->carrier + loop->freq + err * 320 / 4096) * LAP_SIG_TICK;
    int value = bps == 2 ? (2 * a + b) / 3 : a;
    if (value > 32767) value = 32767;
    if (value < -32767) value = -32767;
    return (int16_t)value;
}

static int16_t lap_sig_demod_one(const int8_t *iq, uint32_t i, const lap_sig_params_t *p,
                                  lap_sig_costas_t *loop)
{
    uint32_t power = lap_sig_power(iq, i);
    if (power <= p->noise_sq) return LAP_SIG_NOISE;
    if (p->mod == LAP_SIG_FSK) return lap_sig_frequency(iq, i);
    if (p->mod == LAP_SIG_PSK) return lap_sig_costas(iq + 2u * (size_t)i, p->bits_per_symbol, loop);
    if (lap_sig_amplitude(p->mod)) return lap_sig_envelope(power);
    return LAP_SIG_NOISE;
}

/* afp_demod: one discriminator value per I/Q pair. */
void lap_sig_demod_values_at_rate(const int8_t *iq, uint32_t pairs, const lap_sig_params_t *p,
                                  float rate, int16_t *out)
{
    if (!iq || !p || !out) return;
    lap_sig_costas_t loop = lap_sig_costas_init(p, rate);
    for (uint32_t i = 0; i < pairs; ++i) out[i] = lap_sig_demod_one(iq, i, p, &loop);
}

void lap_sig_demod_values(const int8_t *iq, uint32_t pairs, const lap_sig_params_t *p, int16_t *out)
{
    lap_sig_demod_values_at_rate(iq, pairs, p, p ? p->sps * p->baud : 0.0f, out);
}

/* A one-bit receiver swings between two strengths inside a pulse near its
   tuned frequency: average the strength before slicing it. */
unsigned lap_sig_ask_radius(const lap_sig_params_t *p)
{
    unsigned radius = p->tolerance / 2u;
    return p->tolerance < 4 ? 0 : radius > 8 ? 8 : radius;
}

void lap_sig_smooth_ask(const int8_t *iq, uint32_t n, uint32_t noise_sq, unsigned radius, int16_t *v)
{
    int16_t ring[17] = {0};
    if (radius > 8) radius = 8;
    const unsigned width = 2u * radius + 1u;
    const int gate = noise_sq ? lap_sig_envelope(noise_sq) : -1;
    int32_t sum = 0;
    unsigned slot = 0;
    for (uint64_t j = 0; j < (uint64_t)n + radius; ++j) {
        int16_t x = j < n ? lap_sig_envelope(lap_sig_power(iq, (uint32_t)j)) : 0;
        sum += x - ring[slot];
        ring[slot] = x;
        if (++slot == width) slot = 0;
        if (j < radius) continue;
        const int32_t mean = sum / (int32_t)width;
        v[j - radius] = mean <= gate ? LAP_SIG_NOISE : (int16_t)mean;
    }
}

lap_sig_leak_t lap_sig_leak_init(const lap_sig_params_t *p, float rate)
{
    lap_sig_leak_t l = {0};
    l.radius = (unsigned)fminf(8.0f, fmaxf(1.0f, p->sps / 6.0f));
    l.pause = (unsigned)fminf(65535.0f, 1.5f * p->sps);
    l.gate = (int)lap_sig_isqrt(p->noise_sq);
    if (rate > 0.0f && fabsf(p->offset_hz) < 0.5f * rate)
        l.turn = (uint32_t)(int32_t)(p->offset_hz / rate * 65536.0f * 32768.0f) * 2u;
    return l;
}

/* The value at pair l->next, over the slicing center in a mark and under it in
   a space. A stretch is taken to open with a mark. If its first step turns the
   wrong way it opened with a space: *swapped says to turn over what went before. */
int16_t lap_sig_leak_next(const int8_t *iq, uint32_t n, const lap_sig_params_t *p, lap_sig_leak_t *l,
                          bool *swapped, int *error)
{
    const unsigned r = l->radius, width = 2u * r + 1u;
    *swapped = false;
    *error = 0;
    for (uint32_t j = l->next ? l->next + r : 0; j <= l->next + r; ++j) {
        const unsigned slot = j % width;
        int16_t re = 0, im = 0;
        uint16_t size = 0;
        if (j < n) {
            const int8_t *q = iq + 2u * (size_t)j;
            const uint32_t at = p->leak_times * ((uint32_t)lap_sig_angle(q[0], q[1]) * 65536u - j * l->turn);
            const int ax = abs(q[0]), ay = abs(q[1]);
            size = (uint16_t)(ax > ay ? ax + 3 * ay / 8 : ay + 3 * ax / 8);
            if (size) {
                re = lap_sig_sin_q15(at + 0x40000000u);
                im = lap_sig_sin_q15(at);
            }
        }
        l->sum_re += re - l->re[slot];
        l->sum_im += im - l->im[slot];
        l->sum_size += size - l->size[slot];
        l->re[slot] = re;
        l->im[slot] = im;
        l->size[slot] = size;
    }
    ++l->next;
    const int a = l->sum_re / 16, b = l->sum_im / 16, least = (int)width * 1126;    /* 0.55 of all in step */
    if (l->sum_size <= l->gate * (int)width || a * a + b * b < least * least) {
        /* A receiver that levels is deaf for a moment after a mark: that is space. */
        if (l->active && ++l->dip <= l->pause) {
            l->mark += l->drift;
            l->space += l->drift;
            return (int16_t)(p->center - abs(p->leak) / 16);
        }
        l->active = false;
        return LAP_SIG_NOISE;
    }
    l->dip = 0;
    const uint32_t at = (uint32_t)lap_sig_angle(a, b) * 65536u;
    if (!l->active) {
        l->active = true;
        l->jumped = false;
        l->mark = at;
        l->space = at + (uint32_t)p->leak * 65536u;
        l->drift = l->lost = 0;
    }
    l->mark += l->drift;
    l->space += l->drift;
    const int whole = abs(p->leak), bound = whole < 10400 ? whole * 7 / 10 : 7280;
    int on = (int16_t)((at - l->mark) >> 16), off = (int16_t)((at - l->space) >> 16);
    /* The leak runs on through the marks and is always where it was. A mark can
       come up some way off the others, so halfway is a mark still. */
    int near = 2 * abs(on) <= 3 * abs(off) ? on : off;
    if (abs(near) > bound) {
        if (!l->jumped && ++l->lost > width) {
            /* Neither a mark nor a space from here: the mark is this one. */
            l->mark = at;
            l->space = at + (uint32_t)p->leak * 65536u;
            l->jumped = *swapped = true;
            on = near = 0;
            off = -p->leak;
        }
    } else {
        l->lost = 0;
        l->jumped |= near == off && whole < 26400;
        if (near == on) l->mark += (uint32_t)(near * 2048);
        else if (4 * abs(near) < whole) l->space += (uint32_t)(near * 2048);
        l->drift += (uint32_t)near;
    }
    *error = near;
    const int value = p->center + (3 * abs(off) - 2 * abs(on)) / 16;
    return (int16_t)(value > 32767 ? 32767 : value < -32767 ? -32767 : value);
}

static void lap_sig_turn_over(int16_t *v, uint32_t from, uint32_t to, int center)
{
    for (uint32_t i = from; i < to; ++i) {
        int value = 2 * center - v[i];
        v[i] = (int16_t)(value > 32767 ? 32767 : value < -32767 ? -32767 : value);
    }
}

void lap_sig_leak_values(const int8_t *iq, uint32_t n, const lap_sig_params_t *p, float rate, int16_t *v)
{
    lap_sig_leak_t l = lap_sig_leak_init(p, rate);
    uint32_t start = 0, error[2] = {0}, count[2] = {0};
    for (uint32_t i = 0; i <= n; ++i) {
        bool swapped = false;
        int e = 0;
        v[i < n ? i : n - 1] = i < n ? lap_sig_leak_next(iq, n, p, &l, &swapped, &e) : v[n - 1];
        if (i < n && v[i] != LAP_SIG_NOISE) {
            if (swapped) lap_sig_turn_over(v, start, i - l.lost + 1, p->center);
            const unsigned k = v[i] > p->center;
            if (abs(e) < 7280) { error[k] += (uint32_t)abs(e); ++count[k]; }
            continue;
        }
        /* The pause began where it went quiet. */
        const uint32_t dip = i < n && l.dip ? l.dip - 1 : l.dip;
        for (uint32_t k = i; k > start && i - k < dip; --k) v[k - 1] = LAP_SIG_NOISE;
        /* Nearly opposite phases do not say which is which: the mark is the steadier. */
        if (abs(p->leak) >= 26400 && count[0] >= 32 && count[1] >= 32 &&
            error[1] / count[1] * 4u > error[0] / count[0] * 5u)
            lap_sig_turn_over(v, start, i, p->center);
        start = i + 1;
        error[0] = error[1] = count[0] = count[1] = 0;
    }
    /* The carrier left at either end of a stretch, or through a long pause, is no
       bit. Nor is the noise it dies away into, which can look like a short mark. */
    const float pause = p->pause_symbols ? (float)p->pause_symbols * p->sps : 0.0f;
    lap_sig_runs_t runs = {0, 0, 0, -1, -1};
    uint32_t from = 0, space = 0, end;
    int state, before = -1;
    while (lap_sig_run_next(&runs, v, n, p, &state, &end)) {
        const bool last = runs.state < 0 || end == n;
        if (state == 1 && (before < 0 || last) && (float)(end - from) < 0.4f * p->sps) {
            for (uint32_t i = before == 0 ? space : from; i < end; ++i) v[i] = LAP_SIG_NOISE;
            state = -1;
        } else if (state == 0 && (before < 0 || last || (pause > 0.0f && (float)(end - from) > pause))) {
            for (uint32_t i = from; i < end; ++i) v[i] = LAP_SIG_NOISE;
            state = -1;
        }
        before = state;
        space = from;
        from = end;
    }
}

/* At the first active pair, use the phase step inside the burst. */
void lap_sig_prime_fsk(const int8_t *iq, uint32_t n, const lap_sig_params_t *p, int16_t *v)
{
    lap_sig_demod_values(iq, n, p, v);
    bool previous = false;
    for (uint32_t i = 0; i + 1 < n; ++i) {
        bool active = lap_sig_power(iq, i) > p->noise_sq;
        if (active && !previous && v[i + 1] != LAP_SIG_NOISE) v[i] = v[i + 1];
        previous = active;
    }
}

static bool lap_sig_near_tone(int16_t value, int16_t center, int dev)
{
    int d = value - center;
    if (d < 0) d = -d;
    if (d > 32768) d = 65536 - d;
    return value != LAP_SIG_NOISE && d >= dev / 2 && d <= dev + dev / 2;
}

/* An unmodulated carrier can cross the slicer center repeatedly. Keep the
 * span between the first and last four-sample observations of either tone. */
static void lap_sig_trim_fsk(int16_t *v, uint32_t n, int16_t center, int deviation)
{
    uint32_t edge[2];
    for (unsigned side = 0; side < 2; ++side) {
        unsigned streak = 0;
        uint32_t j = 0;
        for (; j < n; ++j) {
            int16_t value = v[side ? n - 1 - j : j];
            if (!lap_sig_near_tone(value, center, deviation)) streak = 0;
            else if (++streak == 4) break;
        }
        if (j == n) return;
        edge[side] = j - 3;
    }
    for (uint32_t j = 0; j < edge[0]; ++j) v[j] = LAP_SIG_NOISE;
    for (uint32_t j = n - edge[1]; j < n; ++j) v[j] = LAP_SIG_NOISE;
}

/* Centered phase-step average for low-deviation FSK. */
void lap_sig_filter_fsk(int16_t *v, uint32_t n, int16_t center, unsigned radius, int32_t *ring)
{
    if (!radius || !n) return;
    if (radius > 31) radius = 31;
    const unsigned width = 2u * radius + 1u;
    const int32_t missing = INT32_MIN;
    int32_t sum = 0;
    unsigned count = 0;
    unsigned slot = 0;
    for (uint64_t j = 0; j < (uint64_t)n + radius; ++j) {
        if (j >= width && ring[slot] != missing) {
            sum -= ring[slot];
            --count;
        }
        int32_t d = missing;
        if (j < n && v[j] != LAP_SIG_NOISE) {
            d = v[j] - center;
            if (d > 32767) d -= 65536;
            if (d < -32768) d += 65536;
            sum += d;
            ++count;
        }
        ring[slot] = d;
        if (j >= radius && v[j - radius] != LAP_SIG_NOISE && count) {
            int32_t a = center + sum / (int)count;
            if (a < -32767) a = -32767;
            if (a > 32767) a = 32767;
            v[j - radius] = (int16_t)a;
        }
        if (++slot == width) slot = 0;
    }
}

void lap_sig_prepare_fsk(const int8_t *iq, uint32_t n, uint32_t rate, const lap_sig_params_t *p,
                         int16_t *v, unsigned radius, int32_t *ring)
{
    lap_sig_prime_fsk(iq, n, p, v);
    lap_sig_shape_fsk(v, n, rate, p, radius, ring);
}

/* The part of it that depends on the radius, on values already primed. */
void lap_sig_shape_fsk(int16_t *v, uint32_t n, uint32_t rate, const lap_sig_params_t *p,
                       unsigned radius, int32_t *ring)
{
    lap_sig_filter_fsk(v, n, p->center, radius, ring);
    if (p->bits_per_symbol == 1 && p->deviation_hz > 0.0f && p->deviation_hz <= 0.5f * (float)rate)
        lap_sig_trim_fsk(v, n, p->center, (int)(p->deviation_hz / (float)rate * 65536.0f));
}

static int lap_sig_slice(int16_t value, const lap_sig_params_t *p)
{
    if (value == LAP_SIG_NOISE) return -1;
    int levels = 1 << p->bits_per_symbol;
    int threshold = p->center - (levels / 2 - 1) * p->center_spacing;
    for (int state = 0; state < levels - 1; ++state, threshold += p->center_spacing)
        if (value <= threshold) return state;
    return levels - 1;
}

/* grab_pulse_lens: backdate a transition to the first confirming sample. */
bool lap_sig_run_next(lap_sig_runs_t *r, const int16_t *v, uint32_t n,
                      const lap_sig_params_t *p, int *state, uint32_t *end)
{
    if (r->start == n) return false;
    if (!r->pos) r->state = lap_sig_slice(0, p);
    while (r->pos < n) {
        int level = lap_sig_slice(v[r->pos++], p);
        if (level == r->state) {
            r->streak = 0;
            continue;
        }
        if (!r->streak || level != r->candidate) {
            r->candidate = level;
            r->streak = 0;
        }
        if (++r->streak > p->tolerance) {
            *state = r->state;
            *end = r->pos - r->streak;
            r->state = level;
            r->streak = 0;
            if (*end == r->start) continue;
            r->start = *end;
            return true;
        }
    }
    *state = r->state;
    *end = r->start = n;
    return true;
}

/* ProtocolAnalyzer._ppseq_to_bits: exact half rounds down. */
uint32_t lap_sig_symbols(uint32_t length, uint64_t ticks)
{
    uint64_t duration = (uint64_t)length * LAP_SIG_TICK;
    return (uint32_t)(duration / ticks + (2u * (duration % ticks) > ticks));
}

static void lap_sig_close_msg(lap_sig_msgs_t *out, const int8_t *iq,
                               uint32_t first, uint32_t start, uint32_t end, uint32_t pause)
{
    uint64_t power = 0;
    for (uint32_t i = start; i < end; ++i) power += lap_sig_power(iq, i);
    float db = power ? 43.42944819f * logf(lap_sig_u64_to_float(power) / ((float)(end - start) * 32768.0f)) : -960.0f;
    out->msg[out->nmsg++] = (lap_sig_msg_t){first, out->nbit - first, start, end, pause, (int16_t)db, 0};
}

unsigned lap_sig_fsk_radius(float sps, float deviation, uint32_t rate)
{
    if (deviation <= 0.0f || deviation >= (float)rate / 50.0f * 3.0f) return 0;
    float radius = sps * (deviation < (float)rate / 30.0f ? 0.28f : 0.09f);
    return radius >= 31.0f ? 31u : (unsigned)radius;
}


/* grab_pulse_lens: merge short interior ASK pauses with neighboring zeros. */
static void lap_sig_short_ask_gaps(int16_t *v, uint32_t n, const lap_sig_params_t *p, uint64_t ticks)
{
    lap_sig_runs_t runs = {0, 0, 0, -1, -1};
    uint32_t start = 0, end;
    int state;
    int zero = p->center - ((1 << (p->bits_per_symbol - 1)) - 1) * p->center_spacing;
    if (zero <= LAP_SIG_NOISE) return;
    while (lap_sig_run_next(&runs, v, n, p, &state, &end)) {
        if (state < 0 && start && end < n && (uint64_t)(end - start) * LAP_SIG_TICK < ticks)
            for (uint32_t i = start; i < end; ++i) v[i] = (int16_t)zero;
        start = end;
    }
}

/* Backdate a confirmed edge to the first block near or away from the tones. */
void lap_sig_gate_tones(int16_t *v, uint32_t n, int16_t center, int dev, uint32_t confirm)
{
    uint32_t edge = 0, streak = 0;
    bool active = false;
    for (uint32_t i = 0; i < n; ++i) {
        bool near = lap_sig_near_tone(v[i], center, dev);
        if (near == active) { streak = 0; continue; }
        if (++streak < confirm) continue;
        uint32_t start = i + 1 - streak;
        if (near) {
            while (edge < start) v[edge++] = LAP_SIG_NOISE;
        } else edge = start;
        active = near;
        streak = 0;
    }
    if (!active)
        while (edge < n) v[edge++] = LAP_SIG_NOISE;
}

static void lap_sig_slice_phase_blocks(const int8_t *iq, uint32_t n, const lap_sig_params_t *p,
                                       uint32_t rate, int16_t *v)
{
    uint32_t blocks = lap_sig_phase_blocks(iq, n, v);
    int dev = (int)(p->deviation_hz / (float)rate * 65536.0f);
    uint32_t confirm = (uint32_t)(p->sps / (4 * LAP_SIG_PHASE_BLOCK));
    lap_sig_gate_tones(v, blocks, p->center, dev, confirm);
    for (uint32_t i = n; i; --i) v[i - 1] = v[(i - 1) / LAP_SIG_PHASE_BLOCK];
}

int lap_sig_demod(const int8_t *iq, uint32_t pairs, uint32_t rate_hz, const lap_sig_params_t *p,
                  lap_sig_ws_t *ws, lap_sig_msgs_t *out)
{
    if (!iq || !rate_hz || !p || !out || (!out->msg && out->max_msg) || (!out->bit && out->max_bit) ||
        p->mod < LAP_SIG_OOK || p->mod > LAP_SIG_PSK ||
        p->bits_per_symbol < 1 || p->bits_per_symbol > 2 ||
        (p->bits_per_symbol == 2 && p->center_spacing <= 0) ||
        !(p->sps >= 1.0f && p->sps < 4294967296.0f) ||
        out->nmsg > out->max_msg || out->nbit > out->max_bit) return LAP_SIG_EINVAL;
    if (!lap_sig_workspace(ws, lap_sig_ws_need(pairs))) return LAP_SIG_ESPACE;
    if (!pairs) return 0;
    uint32_t original = out->nmsg, first = out->nbit, start = 0, pos = 0, end;
    uint64_t ticks = lap_sig_float_to_u64(p->sps * (float)LAP_SIG_TICK + 0.5f);
    int16_t *v = (int16_t *)((uint8_t *)ws->buf + LAP_SIG_FIXED);
    if (p->mod == LAP_SIG_FSK && (p->have & LAP_SIG_HAVE_FSK)) {
        if (lap_sig_use_phase_blocks(p->sps, p->deviation_hz, rate_hz)) {
            lap_sig_slice_phase_blocks(iq, pairs, p, rate_hz, v);
        } else {
            unsigned radius = lap_sig_fsk_radius(p->sps, p->deviation_hz, rate_hz);
            lap_sig_prepare_fsk(iq, pairs, rate_hz, p, v, radius, ws->buf);
        }
    } else if (lap_sig_amplitude(p->mod) && p->leak) {
        lap_sig_leak_values(iq, pairs, p, (float)rate_hz, v);
    } else if (lap_sig_amplitude(p->mod) && lap_sig_ask_radius(p)) {
        lap_sig_smooth_ask(iq, pairs, p->noise_sq, lap_sig_ask_radius(p), v);
    } else lap_sig_demod_values_at_rate(iq, pairs, p, (float)rate_hz, v);
    if (lap_sig_amplitude(p->mod)) lap_sig_short_ask_gaps(v, pairs, p, ticks);
    lap_sig_runs_t r = {0, 0, 0, -1, -1};
    int state;
    while (lap_sig_run_next(&r, v, pairs, p, &state, &end)) {
        uint32_t length = end - pos;
        uint32_t symbols = lap_sig_symbols(length, ticks);
        if (state < 0) {
            if (out->nbit == first) {
                pos = end;
                continue;
            }
            if (end == pairs || (p->pause_symbols && symbols > p->pause_symbols)) {
                lap_sig_close_msg(out, iq, first, start, pos, length);
                first = out->nbit;
                pos = end;
                continue;
            }
            state = 0;
        }
        if (symbols && out->nbit == first) {
            if (out->nmsg == out->max_msg) return LAP_SIG_ESPACE;
            start = pos;
        }
        if (symbols > (out->max_bit - out->nbit) / p->bits_per_symbol) {
            out->nbit = first;
            return LAP_SIG_ESPACE;
        }
        for (uint32_t j = 0; j < symbols; ++j) {
            for (unsigned k = 0; k < p->bits_per_symbol; ++k) {
                if (out->bit_pair) {
                    uint64_t offset = ((uint64_t)j * ticks + k * (ticks / p->bits_per_symbol)) / LAP_SIG_TICK;
                    out->bit_pair[out->nbit] = pos + (uint32_t)(offset < length ? offset : length - 1u);
                }
                out->bit[out->nbit++] = (uint8_t)((state >> (p->bits_per_symbol - 1u - k)) & 1);
            }
        }
        pos = end;
    }
    if (out->nbit > first) lap_sig_close_msg(out, iq, first, start, pairs, 0);
    return (int)(out->nmsg - original);
}

int lap_sig_trace(const int8_t *iq, uint32_t first, uint32_t last, int kind, const lap_sig_params_t *p,
                  int cols, int16_t *lo, int16_t *hi)
{
    if (!iq || !lo || !hi || cols < 1 || first >= last || kind < LAP_SIG_TRACE_ENV ||
        kind > LAP_SIG_TRACE_DEMOD || (kind == LAP_SIG_TRACE_DEMOD && !p)) return LAP_SIG_EINVAL;
    if (kind == LAP_SIG_TRACE_DEMOD && (p->mod < LAP_SIG_OOK || p->mod > LAP_SIG_PSK)) return LAP_SIG_EINVAL;
    uint32_t len = last - first, cursor = 0;
    int16_t psk = LAP_SIG_NOISE;
    lap_sig_costas_t loop = lap_sig_costas_init(p, p ? p->sps * p->baud : 0.0f);
    const bool leaky = p && kind == LAP_SIG_TRACE_DEMOD && lap_sig_amplitude(p->mod) && p->leak;
    lap_sig_leak_t leak = {0};
    if (leaky) leak = lap_sig_leak_init(p, p->sps * p->baud);
    for (int col = 0; col < cols; ++col) {
        uint32_t a = first + (uint32_t)((uint64_t)len * (unsigned)col / (unsigned)cols);
        uint32_t b = first + (uint32_t)((uint64_t)len * (unsigned)(col + 1) / (unsigned)cols);
        if (a == b) ++b;
        int16_t min = INT16_MAX, max = INT16_MIN;
        for (uint32_t i = a; i < b; ++i) {
            uint32_t power = lap_sig_power(iq, i);
            int16_t val;
            if (kind == LAP_SIG_TRACE_ENV) val = lap_sig_envelope(power);
            else if (kind == LAP_SIG_TRACE_FREQ)
                val = power <= (p ? p->noise_sq : 0) ? LAP_SIG_NOISE : lap_sig_frequency(iq, i);
            else if (leaky) {
                bool swapped;
                int error;
                while (cursor <= i) { psk = lap_sig_leak_next(iq, last, p, &leak, &swapped, &error); ++cursor; }
                val = psk;
            }
            else if (p->mod == LAP_SIG_PSK) {
                while (cursor <= i) psk = lap_sig_demod_one(iq, cursor++, p, &loop);
                val = psk;
            } else val = lap_sig_demod_one(iq, i, p, &loop);
            if (val < min) min = val;
            if (val > max) max = val;
        }
        lo[col] = min;
        hi[col] = max;
    }
    return cols;
}
