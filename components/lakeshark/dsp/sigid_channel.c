#include "sigid_channel.h"
#include "spectrum.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#define ALLOC(n) heap_caps_malloc((n), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
#else
#define ALLOC(n) malloc(n)
#endif

#define TARGET 125000u
#define TAU 6.2831853071795864769
#define PHASES 16
#define LUT 1024

static void sample(const uint8_t *p, unsigned fmt, float *i, float *q)
{
    if (fmt == LS_TM_FMT_CS16) {
        *i = (int16_t)(p[0] | p[1] << 8);
        *q = (int16_t)(p[2] | p[3] << 8);
    } else {
        int bias = fmt == LS_TM_FMT_CU8 ? 128 : 0;
        *i = (int8_t)(p[0] - bias) * 256;
        *q = (int8_t)(p[1] - bias) * 256;
    }
}

/* Compare channel power so a chirp can beat a narrower carrier.
   Space the FFT frames across the window to include intermittent signals. */
static int strongest(spectrum_t *s, const ls_tm_src_t *src, const uint8_t *p, size_t n)
{
    const int bins = SPEC_FFT_N, stride = ls_tm_pair_bytes(src->fmt);
    memset(s, 0, sizeof(*s));
    spectrum_context_init(s);
    unsigned frames = n / bins;
    if (frames > 512) frames = 512;
    for (unsigned f = 0; f < frames; f++) {
        size_t at = frames > 1 ? (uint64_t)f * (n - bins) / (frames - 1) : 0;
        for (int j = 0; j < bins; j++) {
            float i, q;
            sample(p + (at + j) * stride, src->fmt, &i, &q);
            s->re[j] = i * s->win[j];
            s->im[j] = q * s->win[j];
        }
        spectrum_context_accum(s);
    }
    int width = (uint64_t)TARGET * bins / src->rate_hz;
    if (width > bins / 2) width = bins / 2;
    if (width < 1) width = 1;
    double best = -1, sum = 0;
    int first = 0;
    for (int j = 0; j < bins; j++) {
        sum += s->acc[(j + bins/2) % bins];
        if (j >= width) sum -= s->acc[(j - width + bins/2) % bins];
        if (j >= width-1 && sum > best) { best = sum; first = j-width+1; }
    }
    double moment = 0, power = 0;
    for (int j = first; j < first+width; j++) {
        double v = s->acc[(j + bins/2) % bins];
        moment += (j-bins/2) * v;
        power += v;
    }
    return power ? (int)lround(moment / power * src->rate_hz / bins) : 0;
}

static int16_t quantize(float x)
{
    return x > 32767 ? 32767 : x < -32768 ? -32768 : (int16_t)lrintf(x);
}

/* Mix once per input pair. Fractional-delay FIR rows place the outputs
   on the 125 kHz clock even when the input rate is not a multiple. */
static esp_err_t convert(const ls_tm_src_t *src, const uint8_t *p, size_t n, int offset,
                         unsigned rate, const atomic_bool *cancel, int16_t *out, size_t *written)
{
    unsigned step = ls_tm_pair_bytes(src->fmt);
    if (src->rate_hz == rate && !offset) {
        if (src->fmt == LS_TM_FMT_CS16) memcpy(out, p, n*4);
        else for (size_t k = 0; k < n; k++, p += step) {
            float i, q;
            sample(p, src->fmt, &i, &q);
            out[2*k] = i;
            out[2*k+1] = q;
        }
        *written = n;
        return ESP_OK;
    }
    /* At a span edge, filter only the observed part of the channel. */
    int limit = src->rate_hz/2;
    int lo = offset - (int)(rate/2), hi = offset + (int)(rate/2);
    if (lo < -limit) lo = -limit;
    if (hi > limit) hi = limit;
    int tune = (lo+hi)/2;
    float ratio = (float)(hi-lo) / src->rate_hz;
    unsigned taps = 2*(unsigned)ceilf(8/ratio)+1;
    float *mem = ALLOC((PHASES*taps + 4*taps + LUT)*sizeof(float));
    if (!mem) return ESP_ERR_NO_MEM;
    float *hist = mem + PHASES*taps, *osc = hist + 4*taps;
    memset(hist, 0, 4*taps*sizeof(float));
    for (int k = 0; k < LUT; k++) osc[k] = cosf((float)TAU*k/LUT);
    for (int row = 0; row < PHASES; row++) {
        float sum = 0, *h = mem + row*taps;
        for (unsigned k = 0; k < taps; k++) {
            float t = (float)k - (int)(taps/2) + (float)row/PHASES;
            float a = (float)(TAU*0.46)*ratio*t;
            float win = 0.5f + 0.5f*cosf((float)TAU*t/taps);
            h[k] = win * (a == 0 ? 1 : sinf(a)/a);
            sum += h[k];
        }
        for (unsigned k = 0; k < taps; k++) h[k] /= sum;
    }
    uint32_t phase = 0, inc = (uint32_t)llround(-4294967296.0*tune/src->rate_hz);
    uint32_t out_phase = 0, out_inc = (uint32_t)llround(4294967296.0*(tune-offset)/rate);
    unsigned pos = 0, clock = 0;
    size_t count = 0;
    for (size_t k = 0; k < n; k++, p += step, phase += inc) {
        float i, q;
        sample(p, src->fmt, &i, &q);
        if ((k & 65535) == 0) {
            if (cancel && atomic_load(cancel)) { free(mem); return ESP_ERR_INVALID_STATE; }
#ifdef ESP_PLATFORM
            if (k) vTaskDelay(1);
#endif
        }
        unsigned bin = phase >> 22;
        float c = osc[bin], s = osc[(bin + 3*LUT/4) % LUT];
        hist[2*pos] = hist[2*(pos+taps)] = i*c - q*s;
        hist[2*pos+1] = hist[2*(pos+taps)+1] = i*s + q*c;
        if (++pos == taps) pos = 0;
        clock += rate;
        if (clock < src->rate_hz) continue;
        clock -= src->rate_hz;
        const float *h = mem + (clock*PHASES/rate)*taps, *x = hist+2*pos;
        i = q = 0;
        for (unsigned j = 0; j < taps; j++) {
            i += h[j]*x[2*j];
            q += h[j]*x[2*j+1];
        }
        if (out_inc) {
            unsigned b = out_phase >> 22;
            float re = osc[b], im = osc[(b+3*LUT/4) % LUT];
            float x_i = i;
            i = x_i*re - q*im;
            q = x_i*im + q*re;
            out_phase += out_inc;
        }
        out[2*count] = quantize(i);
        out[2*count+1] = quantize(q);
        count++;
    }
    free(mem);
    *written = count;
    return ESP_OK;
}

static char *read_pack(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    char *data = NULL;
    long n = fseek(f, 0, SEEK_END) ? -1 : ftell(f);
    if (n > 0 && n <= SIGID_PACK_MAX && !fseek(f, 0, SEEK_SET)) {
        data = ALLOC(n);
        if (data && fread(data, 1, n, f) == (size_t)n && fgetc(f) == EOF && !ferror(f)) *len = n;
        else { free(data); data = NULL; }
    }
    fclose(f);
    return data;
}

esp_err_t sigid_classify_buffer(const int16_t *iq, size_t pairs, unsigned rate,
                                uint64_t hz, sigid_result_t *out)
{
    void *scratch = ALLOC(sigid_workspace_bytes());
    if (!scratch) return ESP_ERR_NO_MEM;
    size_t bytes = 0;
    char *pack = read_pack("/sdcard/sigid/sigs.txt", &bytes);
    if (!pack) pack = read_pack("/sdcard/lakeshark/packs/sigid.bin", &bytes);
    sigid_context_t ctx = {.frequency_hz = hz, .unix_time = time(NULL)};
    sigid_site_t *sites = sigid_board_context ? ALLOC(SIGID_SITES_MAX*sizeof(*sites)) : NULL;
    if (sites) {
        memset(sites, 0, SIGID_SITES_MAX*sizeof(*sites));
        ctx.nsites = sigid_board_context(&ctx, sites, SIGID_SITES_MAX);
        ctx.sites = ctx.nsites ? sites : NULL;
    }
    bool ok = sigid_classify(iq, pairs, rate, hz, &ctx, pack, bytes, scratch, out);
    out->context.sites = NULL;
    out->context.nsites = 0;
    free(sites);
    free(pack);
    free(scratch);
    return ok ? ESP_OK : ESP_ERR_INVALID_RESPONSE;
}

esp_err_t sigid_channel(const ls_tm_src_t *src, const void *raw, size_t pairs,
                        uint64_t hz, const atomic_bool *cancel, sigid_result_t *out)
{
    if (!src || !raw || !out || pairs < SPEC_FFT_N) return ESP_ERR_INVALID_SIZE;
    if (src->fmt < LS_TM_FMT_CU8 || src->fmt > LS_TM_FMT_CS16 ||
        src->rate_hz < 8000 || src->rate_hz > 20000000) return ESP_ERR_NOT_SUPPORTED;
    uint64_t delta = hz > src->center_hz ? hz-src->center_hz : src->center_hz-hz;
    if (hz && delta > src->rate_hz/2) return ESP_ERR_INVALID_ARG;
    int offset = hz >= src->center_hz ? (int)delta : -(int)(hz ? delta : 0);
    if (!hz) {
        spectrum_t *fft = ALLOC(sizeof(*fft));
        if (!fft) return ESP_ERR_NO_MEM;
        offset = strongest(fft, src, raw, pairs);
        free(fft);
        if (offset < 0 && (unsigned)-offset > src->center_hz) offset = -(int)src->center_hz;
        hz = src->center_hz + offset;
    }
    if (cancel && atomic_load(cancel)) return ESP_ERR_INVALID_STATE;
    unsigned rate = src->rate_hz < TARGET ? src->rate_hz : TARGET;
    size_t n = (uint64_t)pairs * rate / src->rate_hz;
    if (n < SPEC_FFT_N || n > 1048576) return ESP_ERR_INVALID_SIZE;
    if (!offset && rate == src->rate_hz && src->fmt == LS_TM_FMT_CS16)
        return sigid_classify_buffer(raw, pairs, rate, hz, out);
    int16_t *iq = ALLOC(n*4);
    if (!iq) return ESP_ERR_NO_MEM;
    esp_err_t err = convert(src, raw, pairs, offset, rate, cancel, iq, &n);
    if (!err && cancel && atomic_load(cancel)) err = ESP_ERR_INVALID_STATE;
    if (!err) err = sigid_classify_buffer(iq, n, rate, hz, out);
    free(iq);
    return err;
}
