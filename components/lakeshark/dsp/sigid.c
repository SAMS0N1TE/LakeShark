#include "sigid.h"
#include "spectrum.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define N SPEC_FFT_N
#define BINS 1024
#define GROUP 4
#define TAU 6.28318530718f

typedef struct {
    spectrum_t fft;
    unsigned freq[BINS], amps[128], runs[256];
    float slopes[511];
} workspace_t;

size_t sigid_workspace_bytes(void) { return sizeof(workspace_t); }

void sigid_rank(sigid_result_t *out, unsigned evidence, const char *pack, size_t bytes);

static float power(const int16_t *p)
{
    float i = p[0], q = p[1];
    return i*i + q*q;
}

/* Phase in turns. The odd polynomial is evaluated only on [0,1]. */
static float angle(float x, float y)
{
    float ax = fabsf(x), ay = fabsf(y);
    float high = fmaxf(ax, ay);
    if (!high) return 0;
    float z = fminf(ax, ay) / high;
    float a = z * (0.97239411f - 0.19194795f*z*z) / TAU;
    if (ay > ax) a = 0.25f - a;
    if (x < 0) a = 0.5f - a;
    return y < 0 ? -a : a;
}

static float phase_delta(const int16_t *prev, const int16_t *p)
{
    return angle((float)prev[0]*p[0] + (float)prev[1]*p[1],
                 (float)prev[0]*p[1] - (float)prev[1]*p[0]);
}

static float discriminator(const int16_t *p) { return phase_delta(p-2, p); }

static float wrap(float turns)
{
    return turns - floorf(turns + 0.5f);
}

static unsigned quantile(const unsigned *hist, unsigned bins, unsigned target)
{
    for (unsigned i = 0; i + 1 < bins; i++) {
        if (hist[i] > target) return i;
        target -= hist[i];
    }
    return bins - 1;
}

/* Frequency wraps at Nyquist. Drop two percent of the histogram's tails
   before measuring the shortest arc containing the signal. */
static float frequency_span(const unsigned *hist, unsigned total)
{
    if (!total) return 0;
    unsigned end = 0, sum = 0, best = BINS, keep = total-total/50;
    for (unsigned start = 0; start < BINS; start++) {
        while (sum < keep) sum += hist[end++ % BINS];
        if (end-start < best) best = end-start;
        sum -= hist[start];
    }
    return (float)(best-1)/BINS;
}

static float width(const float *bins, float cut, float step)
{
    unsigned longest = 0, gap = 0;
    for (unsigned k = 0; k < 2*N; k++) {
        gap = bins[k % N] < cut ? gap + 1 : 0;
        if (gap > longest) longest = gap;
    }
    return longest >= N ? 0 : (N - longest)*step;
}

/* Cover the capture in at most 48 windows and include its strongest sample. */
static void bandwidth(spectrum_t *s, const int16_t *iq, size_t n, unsigned rate,
                      size_t strongest, sigid_features_t *f)
{
    unsigned peak_bin = 0;
    for (unsigned stride = 1; stride <= 8; stride *= 8) {
        size_t span = N*stride;
        if (span > n) break;
        unsigned windows = n/span < 48 ? (unsigned)(n/span) : 48;
        spectrum_context_reset(s);
        for (unsigned j = 0; j <= windows; j++) {
            size_t offset = j == windows ? (strongest > span/2 ? strongest-span/2 : 0) :
                            (size_t)((uint64_t)j*(n-span)/(windows > 1 ? windows-1 : 1));
            if (offset > n-span) offset = n-span;
            for (unsigned k = 0; k < N; k++) {
                const int16_t *p = iq + 2*(offset + k*stride);
                float re = p[0], im = p[1];
                if (stride > 1) {
                    re = im = 0;
                    for (unsigned m = 0; m < stride; m++) {
                        unsigned t = ((k*stride+m)*peak_bin) % N;
                        float c = s->tw_re[t % (N/2)], d = s->tw_im[t % (N/2)];
                        if (t >= N/2) { c = -c; d = -d; }
                        re += p[2*m]*c - p[2*m+1]*d;
                        im += p[2*m]*d + p[2*m+1]*c;
                    }
                }
                s->re[k] = re*s->win[k];
                s->im[k] = im*s->win[k];
            }
            spectrum_context_accum(s);
        }
        peak_bin = 0;
        for (unsigned k = 1; k < N; k++)
            if (s->acc[k] > s->acc[peak_bin]) peak_bin = k;
        float peak = s->acc[peak_bin];
        if (!peak) return;
        f->resolution_hz = (float)rate/span;
        f->bw10_hz = width(s->acc, peak*0.1f, f->resolution_hz);
        f->bw20_hz = width(s->acc, peak*0.01f, f->resolution_hz);
        if (f->bw20_hz > rate*0.025f) break;
    }
    f->band_limited = f->bw10_hz >= rate*0.90f;
}

static void audio_bands(spectrum_t *s, const int16_t *iq, size_t n, unsigned rate,
                        size_t strongest, sigid_features_t *f)
{
    unsigned dec = rate/16000;
    if (!dec) dec = 1;
    size_t span = N*dec;
    if (n <= span) return;
    int windows = (n-1)/span > 12 ? 12 : (int)((n-1)/span);
    spectrum_context_reset(s);
    for (int j = 0; j <= windows; j++) {
        size_t start = j == windows ? (strongest > span/2 ? strongest-span/2 : 0) :
                       (size_t)((uint64_t)j*(n-span-1)/(windows > 1 ? windows-1 : 1));
        if (start >= n-span) start = n-span-1;
        float sum = 0;
        for (int k = 0; k < N; k++) {
            float v = 0;
            for (unsigned m = 0; m < dec; m++) v += discriminator(iq+2*(++start));
            sum += v;
            s->re[k] = v;
        }
        for (int k = 0; k < N; k++) {
            s->re[k] = (s->re[k]-sum/N)*s->win[k];
            s->im[k] = 0;
        }
        spectrum_context_accum(s);
    }
    float total = 0, audio = 0, mark = 0, space = 0;
    for (int k = 1; k < N/2; k++) {
        float hz = (float)k*rate/(dec*N), energy = s->acc[k];
        total += energy;
        if (hz >= 300 && hz <= 3400) audio += energy;
        if (fabsf(hz-1200) < 220) mark += energy;
        if (fabsf(hz-2200) < 220) space += energy;
    }
    if (total > 0) {
        f->audio_fraction = audio/total;
        if (fminf(mark, space) > total*0.12f) f->bell_fraction = (mark+space)/total;
    }
}

static int compare_float(const void *a, const void *b)
{
    float x = *(const float *)a, y = *(const float *)b;
    return (x > y) - (x < y);
}

static float group_freq(const int16_t *p)
{
    float first = discriminator(p), delta = 0;
    for (int i = 1; i < GROUP; i++) delta += wrap(discriminator(p+2*i) - first);
    return wrap(first + delta/GROUP);
}

/* Longer lags resolve close tones. The short estimate unwraps the phase
   when the carrier sits far from the capture centre. */
static float tone_freq(const int16_t *p, unsigned lag, float coarse)
{
    float dot = 0, cross = 0;
    for (unsigned j = 0; j < GROUP; j++, p += 2) {
        const int16_t *q = p+2*lag;
        dot += (float)p[0]*q[0] + (float)p[1]*q[1];
        cross += (float)p[0]*q[1] - (float)p[1]*q[0];
    }
    return wrap(coarse + wrap(angle(dot,cross)-lag*coarse)/lag);
}

static void find_tones(workspace_t *w, unsigned total, unsigned rate, sigid_features_t *f)
{
    /* Tones need enough samples over the gate to be tones: two or three
       12-sample spikes are 9 groups, and they read as 4FSK at a 0.7 share.
       32 groups is 128 samples, 1 ms at 125 kHz; a 2.4 ms burst is 75. */
    if (total < 32) return;
    unsigned used = 0;
    for (unsigned t = 0; t < 4; t++) {
        unsigned best = 0, at = 0;
        for (unsigned k = 1; k+1 < BINS; k++) {
            unsigned mass = w->freq[k-1]+w->freq[k]+w->freq[k+1];
            if (mass > best) { best = mass; at = k; }
        }
        if (!best || best < total*0.075f) break;
        float shift = ((float)w->freq[at+1] - w->freq[at-1])/best;
        f->tone_hz[f->tones++] = ((at+0.5f+shift)/BINS-0.5f)*rate;
        used += best;
        for (int d = -2; d <= 2; d++) {
            int k = (int)at+d;
            if (k >= 0 && k < BINS) w->freq[k] = 0;
        }
    }
    f->tone_share = total ? (float)used/total : 0;
    qsort(f->tone_hz, f->tones, sizeof(float), compare_float);
    if (f->tones >= 2) {
        float gap = rate-f->tone_hz[f->tones-1]+f->tone_hz[0];
        for (unsigned j = 1; j < f->tones; j++)
            gap = fmaxf(gap, f->tone_hz[j]-f->tone_hz[j-1]);
        f->spacing_hz = (rate-gap)/(f->tones-1);
    }
}

static unsigned chirp_width(float spread, unsigned rate, const sigid_features_t *f)
{
    if (spread < 0.05f) return 0;
    static const uint32_t widths[] = {7812,10417,15625,20833,31250,41667,62500,125000,250000,500000,812500};
    float observed = fmaxf(spread*rate, f->bw10_hz);
    uint32_t bw = widths[0];
    for (unsigned k = 1; k < sizeof(widths)/sizeof(*widths); k++)
        if (fabsf(widths[k]-observed) < fabsf(bw-observed)) bw = widths[k];
    if (fabsf(bw-observed) <= bw*0.18f) return bw;
    /* A receiver filter narrower than the capture trims the ends of a chirp
       and never widens one: the LR2021's narrow route is 7 dB down at 35 kHz,
       and a 125 kHz LoRa packet through it reads 75 to 100 kHz wide. Between
       two widths, the wider; chirp() still has to find a whole SF in the
       slope. */
    for (unsigned k = 0; k < sizeof(widths)/sizeof(*widths); k++)
        if (widths[k] > observed)
            return widths[k] <= rate && observed >= widths[k]*0.55f ? widths[k] : 0;
    return 0;
}

static void chirp(workspace_t *w, unsigned count, unsigned bw, unsigned rate,
                  sigid_features_t *f)
{
    if (!bw || count < 12) return;
    qsort(w->slopes, count, sizeof(float), compare_float);
    float median = w->slopes[count/2], slope = fabsf(median);
    if (slope < 1e-7f || w->slopes[count*3/4]-w->slopes[count/4] > slope*0.55f) return;
    float hz_s = slope*rate*rate;
    float sf = log2f((float)bw*bw/hz_s);
    int rounded = (int)roundf(sf);
    if (rounded < 5 || rounded > 12 || fabsf(sf-rounded) > 0.22f) return;
    f->sweep_hz_s = copysignf(hz_s, median);
    f->sf = rounded;
    f->lora_bw_hz = bw;
    f->symbol_hz = (float)bw/(1u << rounded);
}

/* For a linear sweep, x[n+lag] conj(x[n]) is a tone. Comparing it at
   two times cancels carrier offset and leaves slope * lag * delay turns.
   One chip of lag also makes a full bandwidth wrap about one turn.
   Average over 16 chips, short enough to fit inside an SF5 symbol. */
static void burst_chirp(workspace_t *w, const int16_t *iq, unsigned n,
                        unsigned bw, unsigned rate, sigid_features_t *f)
{
    unsigned lag = (rate+bw/2)/bw;
    unsigned delay = 8*rate/bw, window = 16*rate/bw;
    unsigned count = n/(lag+delay+window);
    if (count < 12) return;
    if (count > 511) count = 511;
    for (unsigned j = 0; j < count; j++) {
        const int16_t *p = iq + 2*((uint64_t)j*n/count);
        float dot = 0, cross = 0;
        for (unsigned i = 0; i < window; i++, p += 2) {
            const int16_t *q = p+2*delay;
            float ar = (float)p[0]*p[2*lag] + (float)p[1]*p[2*lag+1];
            float ai = (float)p[0]*p[2*lag+1] - (float)p[1]*p[2*lag];
            float br = (float)q[0]*q[2*lag] + (float)q[1]*q[2*lag+1];
            float bi = (float)q[0]*q[2*lag+1] - (float)q[1]*q[2*lag];
            dot += ar*br + ai*bi;
            cross += ar*bi - ai*br;
        }
        w->slopes[j] = angle(dot,cross)/(lag*delay);
    }
    chirp(w, count, bw, rate, f);
}

static unsigned envelope(const int16_t *iq, size_t n, float *maximum, size_t *strongest,
                         workspace_t *w, sigid_features_t *f, float *gate, float *ask_gate,
                         float *kurtosis)
{
    double sum = 0, square = 0;
    for (size_t k = 0; k < n; k++) {
        float p = power(iq+2*k);
        sum += p;
        square += (double)p*p;
        if (p > *maximum) { *maximum = p; *strongest = k; }
    }
    if (!*maximum) return 0;
    /* E[p^2]/E[p]^2: 2 for Gaussian noise (the LR2021's, with its impulses,
       reads 2.8 to 3.2), near 1 for a constant envelope above the noise. */
    *kurtosis = (float)(square*n/(sum*sum));
    /* Eight-pair integration keeps receiver noise from looking like keying. */
    unsigned blocks = n/8;
    float scale = 127/(*maximum*8);
    for (unsigned k = 0; k < blocks; k++) {
        float sum = 0;
        for (unsigned j = 0; j < 8; j++) sum += power(iq+2*(k*8+j));
        unsigned bin = (unsigned)(sum*scale);
        w->amps[bin < 128 ? bin : 127]++;
    }
    float low = quantile(w->amps, 128, blocks/20);
    float high = quantile(w->amps, 128, blocks-blocks/100-1);
    /* A single packet can occupy less than one percent of the capture.
       Require several high blocks so one impulse cannot set the gate. */
    unsigned tail = 2+blocks/4096;
    high = fmaxf(high, 0.75f*quantile(w->amps, 128, blocks-tail));
    if (high < 1) high = 1;
    /* Keying depth includes idle time on either side of a packet. */
    f->am_depth = 1 - sqrtf(fminf(low/high, 1));
    *gate = *maximum * high/127 * 0.14f;
    low = quantile(w->amps, 128, blocks/5);
    high = quantile(w->amps, 128, blocks*4/5);
    if (low > high*0.055f && low < high*0.60f) {
        unsigned near_low = 0, near_high = 0;
        float tolerance = 1+(high-low)*0.12f;
        for (int k = 0; k < 128; k++) {
            if (fabsf(k-low) < tolerance) near_low += w->amps[k];
            if (fabsf(k-high) < tolerance) near_high += w->amps[k];
        }
        if (near_low+near_high > blocks*0.78f && near_low > blocks*0.08f && near_high > blocks*0.08f)
            *ask_gate = *maximum*(high+low)/254;
    }
    return blocks;
}

static float clock_rate(unsigned *runs, unsigned group, unsigned rate)
{
    unsigned mode = 1;
    for (unsigned i = 1; i < 254; i++) {
        if (runs[i]+runs[i+1] > runs[mode]+runs[mode+1]) mode = i;
    }
    unsigned hits = runs[mode]+runs[mode+1];
    if (hits < 4) return 0;
    return rate/(group*(mode + (float)runs[mode+1]/hits));
}

static float transition_rate(const int16_t *iq, size_t n, unsigned rate, float gate,
                             workspace_t *w, sigid_class_t type, const sigid_features_t *f)
{
    unsigned run = 0;
    int prior = -1;
    memset(w->runs, 0, sizeof(w->runs));
    for (size_t k = 1; k+GROUP <= n; k += GROUP) {
        bool on = power(iq+2*k) > gate;
        int state = on;
        if (type != SIGID_OOK && type != SIGID_ASK) {
            if (!on) { prior = -1; run = 0; continue; }
            float hz = group_freq(iq+2*k)*rate;
            state = 0;
            for (unsigned j = 1; j < f->tones; j++)
                if (fabsf(hz-f->tone_hz[j]) < fabsf(hz-f->tone_hz[state])) state = j;
        }
        if (state != prior) {
            if (prior >= 0 && run < 255) w->runs[run]++;
            run = 0;
        }
        prior = state;
        run++;
    }
    return clock_rate(w->runs, GROUP, rate);
}

/* Each Bell tone follows y[n]+y[n-2] = 2 cos(w) y[n-1]. Count the
   intervals between changes of the better-fitting audio tone. */
static float bell_clock(const int16_t *iq, size_t n, unsigned rate, float center,
                        float gate, workspace_t *w)
{
    unsigned step = rate/12000;
    if (!step) step = 1;
    float mark = 2*cosf(TAU*1200*step/rate), space = 2*cosf(TAU*2200*step/rate);
    float older = 0, prev = 0, balance = 0;
    unsigned warm = 0, run = 0;
    int tone = -1;
    memset(w->runs, 0, sizeof(w->runs));
    for (size_t k = 1; k+step <= n; k += step) {
        if (power(iq+2*k) < gate) { warm = run = 0; balance = 0; tone = -1; continue; }
        float value = 0;
        for (unsigned i = 0; i < step; i++) value += discriminator(iq+2*(k+i));
        value = value/step-center;
        if (++warm > 2) {
            float a = value+older-mark*prev, b = value+older-space*prev;
            balance = 0.5f*balance + a*a-b*b;
            int next = balance > 0;
            if (next != tone) {
                if (tone >= 0 && run < 255) w->runs[run]++;
                run = 0;
            }
            tone = next;
            run++;
        }
        older = prev;
        prev = value;
    }
    return clock_rate(w->runs, step, rate);
}

bool sigid_classify(const int16_t *iq, size_t n, uint32_t rate, uint64_t center,
                    const sigid_context_t *ctx, const char *pack, size_t bytes,
                    void *scratch, sigid_result_t *out)
{
    if (!out || !scratch || !iq || n < N || n > 1048576 || rate < 8000 || rate > 4000000) return false;
    workspace_t *w = scratch;
    memset(w, 0, sizeof(*w));
    *out = (sigid_result_t){.sample_hz = rate, .center_hz = center};
    if (ctx) out->context = *ctx;
    if (!out->context.frequency_hz) out->context.frequency_hz = center;
    sigid_features_t *f = &out->features;
    float peak = 0, gate = 0, ask_gate = 0, kurtosis = 0;
    size_t strongest = 0;
    unsigned blocks = envelope(iq, n, &peak, &strongest, w, f, &gate, &ask_gate, &kurtosis);
    if (!blocks) {
        out->modulation = SIGID_NOISE;
        sigid_rank(out, SIGID_ENERGY, pack, bytes);
        return true;
    }
    spectrum_context_init(&w->fft);
    bandwidth(&w->fft, iq, n, rate, strongest, f);

    unsigned active = 0, run = 0, longest = 0, longest_end = 0, max_gap = 0, gap = 0;
    double on_power = 0, off_power = 0;
    for (unsigned k = 0; k < blocks; k++) {
        float sum = 0;
        for (int j = 0; j < 8; j++) sum += power(iq+2*(8*k+j));
        if (sum > gate*8) {
            if (!run) { f->bursts++; if (active && gap > max_gap) max_gap = gap; }
            gap = 0;
            active++;
            on_power += sum;
            if (++run > longest) { longest = run; longest_end = k+1; }
        } else { run = 0; gap++; off_power += sum; }
    }
    f->burst_ms = longest*8000.0f/rate;
    f->gap_ms = max_gap*8000.0f/rate;
    f->duty = (float)active/blocks;
    f->continuous = f->duty > 0.985f;
    /* A silent floor (a synthetic capture, a squelched source) is all contrast. */
    if (active && active < blocks)
        f->contrast_db = off_power > 0 ? 10*log10f((float)(on_power/active / (off_power/(blocks-active)))) : 99;

    unsigned total = 0, slopes = 0, group = 0, prev_end = 0;
    unsigned every = 1 + (unsigned)n/(16*500);
    unsigned lag = (unsigned)fminf(12, rate/(2*fmaxf(1,f->bw10_hz)));
    float last_freq = 0, avg = 0;
    for (unsigned k = 1; k+GROUP <= n; k += GROUP) {
        if (power(iq+2*k) < gate) { group = 0; continue; }
        float turns = group_freq(iq+2*k);
        float hz_turns = lag >= 3 && k+GROUP+lag <= n ? tone_freq(iq+2*k,lag,turns) : turns;
        unsigned bin = (unsigned)((hz_turns+0.5f)*BINS);
        w->freq[bin < BINS ? bin : BINS-1]++;
        total++;
        avg = group ? avg + wrap(turns-avg)/(group+1) : turns;
        if (++group == 4) {
            if (prev_end && k-prev_end == 16 && (k/16)%every == 0 && slopes < 511)
                w->slopes[slopes++] = wrap(avg-last_freq)/16;
            last_freq = avg;
            prev_end = k;
            group = 0;
        }
    }
    unsigned lo = quantile(w->freq, BINS, total/100), hi = quantile(w->freq, BINS, total-total/100-(total != 0));
    float spread = frequency_span(w->freq, total);
    f->deviation_hz = spread*rate*0.5f;
    unsigned bw = chirp_width(spread, rate, f);
    chirp(w, slopes, bw, rate, f);
    if (bw && !f->sf)
        burst_chirp(w, iq+2*8*(longest_end-longest), longest*8, bw, rate, f);
    find_tones(w, total, rate, f);
    audio_bands(&w->fft, iq, n, rate, strongest, f);

    /* A differential phase reversal is an isolated half-turn about the carrier. */
    bool narrow = f->bw20_hz > 0 && f->bw20_hz < rate*0.032f;
    bool carrier_line = narrow && f->bw20_hz <= 5*f->resolution_hz;
    if (narrow || (f->tones == 1 && f->tone_share > 0.75f)) {
        /* Bridge a shaped bit's amplitude null using the carrier rotation
           over the same interval. Long fades cannot supply a phase reference. */
        float dot = 0, cross = 0;
        for (size_t k = 1; k < n; k++) {
            const int16_t *p = iq+2*k;
            dot += (float)p[-2]*p[0] + (float)p[-1]*p[1];
            cross += (float)p[-2]*p[1] - (float)p[-1]*p[0];
        }
        float carrier = atan2f(cross, dot)/TAU;
        size_t last = 0, shortest = n, prev = n;
        float phase_gate = peak*0.36f;
        for (size_t k = 1; k < n; k++) {
            if (power(iq+2*k) < phase_gate) continue;
            if (prev < k && k-prev <= rate/100 &&
                fabsf(wrap(phase_delta(iq+2*prev, iq+2*k) - carrier*(k-prev))) > 0.40f) {
                if (last && k-last < shortest) shortest = k-last;
                last = k;
                f->phase_flips++;
            }
            prev = k;
        }
        if (f->phase_flips >= 3 && shortest > 8) f->symbol_hz = rate/(float)shortest;
    }
    sigid_class_t type = SIGID_UNKNOWN;
    unsigned why = SIGID_ENERGY;
    /* Keyed: deep, not always on, and the on blocks stand well clear of the
       off ones. Receiver noise crossing its own gate measured 4.7 to 5.8 dB of
       contrast on the LR2021; OOK at 10 dB SNR reads 10.4. */
    bool keyed = f->am_depth > 0.63f && f->duty < 0.97f && f->contrast_db >= 7.8f;
    if (f->sf) { type = SIGID_LORA; why = SIGID_SWEEP; }
    else if (f->band_limited && f->tone_share < 0.45f) {
        type = keyed && f->burst_ms > 0.2f ? SIGID_WIDE : SIGID_NOISE;
    } else if (carrier_line || (narrow && f->phase_flips >= 3 && f->symbol_hz) ||
               (f->tones == 1 && f->tone_share > 0.70f)) {
        if (f->phase_flips >= 3 && f->symbol_hz) { type = SIGID_DBPSK; why = SIGID_PHASE; }
        else if (ask_gate) { type = SIGID_ASK; why = SIGID_ENVELOPE; }
        else if (keyed && f->bursts > 2) { type = SIGID_OOK; why = SIGID_ENVELOPE; }
        else { type = SIGID_CW; why = SIGID_TONES; }
    } else if ((f->tones == 2 || f->tones == 4) && f->tone_share > 0.57f) {
        type = f->tones == 2 ? SIGID_FSK2 : SIGID_FSK4;
        why = SIGID_TONES;
    } else if (f->audio_fraction > 0.58f) {
        type = f->bell_fraction > 0.47f ? SIGID_AFSK : SIGID_FM;
        why = SIGID_AUDIO;
    } else if (keyed && f->bursts > 2 && !f->band_limited && f->bw20_hz < rate*0.5f) {
        /* A keyed carrier is narrow: 1 kBd OOK is 3 kHz wide at -20 dB. Short
           broadband pulses that fill the capture (the T-Display-P4's own, about
           one a millisecond across 902-928 MHz on the LR2021) are not OOK. */
        type = SIGID_OOK;
        why = SIGID_ENVELOPE;
    } else if (!keyed && kurtosis >= 1.85f) {
        /* No keying, no sweep, tones or audio, and an envelope that fluctuates
           like noise: nothing here rose above the receiver's own floor. A
           filtered receiver's noise never fills the capture, so band_limited
           alone does not catch it. */
        type = SIGID_NOISE;
    }
    if (type == SIGID_FSK2 || type == SIGID_FSK4 || type == SIGID_OOK)
        f->symbol_hz = transition_rate(iq, n, rate, gate, w, type, f);
    if (type == SIGID_ASK) f->symbol_hz = transition_rate(iq, n, rate, ask_gate, w, type, f);
    if (type == SIGID_AFSK)
        f->symbol_hz = bell_clock(iq, n, rate, (lo+hi+1)/(2.0f*BINS)-0.5f, gate, w);
    out->modulation = type;
    sigid_rank(out, why, pack, bytes);
    return true;
}
