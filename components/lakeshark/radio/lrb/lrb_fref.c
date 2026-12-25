/* The radios' crystals against a transmitter that is on frequency (`lrb fref`).

   Paging networks run simulcast: every site's exciter is locked to GPS so that
   neighbouring sites don't beat, which keeps the carrier within a hertz or so.
   POCSAG is 2-FSK, +-4.5 kHz: the midpoint of the two tones is the carrier.
   Radio A listens 10 kHz under it for a few seconds; only the frames that carry
   the signal count. Two estimates of the tones:
     - peaks of the summed spectrum (8192-point frames at 25 kS/s, 3 Hz bins,
       Gaussian interpolation between bins),
     - the FM discriminator's samples, split into the upper and lower tone and
       averaged round each cluster's median.
   A's error follows (ppm, positive = A's crystal fast). B is not derived from
   A: the old A-B constant (+124 Hz at 915) mixed A's wrong GPS cal, B's
   crystal and B's warm-up. B's own crystal comes from `lrb gps cal` or
   `lrb cell <MHz> cal` (12-04: both read B at -0.048 ppm).
     lrb fref [MHz] [secs N] [dev kHz] */
#include "../../core/ls_mem_plain.h"
#include "lrb.h"
#include "lr_wf_session.h"

#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

bool ls_mesh_radio_hold_bg(bool hold);
size_t lrb_ssb_to_z(const int16_t *iq, size_t pairs, float *z);   /* lrb_ssb.c: -10 kHz, low-pass, /5 */

#define A_RATE  125000
#define OFF_HZ  10000
#define Z_RATE  25000
#define NF      8192

extern float lrb_gps_ppm[2];       /* lrb_gps.c: A, B; 0 = none */
float lrb_fref_ppm_a = 0;          /* last measurement, 0 = none */

typedef struct {
    int16_t *iq;
    unsigned cap;
    atomic_uint n;
    atomic_bool armed;
} fcap_t;

static void fcap_consume(void *ctx, const uint8_t *data, size_t bytes, bool spare)
{
    (void)spare;
    fcap_t *c = ctx;
    if (!data || !atomic_load(&c->armed)) return;
    unsigned n = atomic_load(&c->n);
    size_t pairs = bytes / 4;
    if (pairs > c->cap - n) pairs = c->cap - n;
    memcpy(c->iq + 2 * n, data, pairs * 4);
    atomic_store(&c->n, n + (unsigned)pairs);
}

static void fft(float *re, float *im, int n)
{
    for (int i = 1, j = 0; i < n; i++) {
        int b = n >> 1;
        for (; j & b; b >>= 1) j ^= b;
        j ^= b;
        if (i < j) { float t = re[i]; re[i] = re[j]; re[j] = t; t = im[i]; im[i] = im[j]; im[j] = t; }
    }
    for (int len = 2; len <= n; len <<= 1) {
        const float a = -2 * (float)M_PI / len, wr = cosf(a), wi = sinf(a);
        for (int i = 0; i < n; i += len) {
            float cr = 1, ci = 0;
            for (int k = 0; k < len / 2; k++) {
                const int p = i + k, q = p + len / 2;
                const float tr = re[q] * cr - im[q] * ci, ti = re[q] * ci + im[q] * cr;
                re[q] = re[p] - tr; im[q] = im[p] - ti;
                re[p] += tr; im[p] += ti;
                const float t = cr * wr - ci * wi; ci = cr * wi + ci * wr; cr = t;
            }
        }
    }
}

static int cmp_f(const void *a, const void *b) { const float x = *(const float *)a, y = *(const float *)b; return (x > y) - (x < y); }

/* the peak in [lo, hi) bins of a power spectrum (index 0..NF-1, fftshifted), Hz with sub-bin */
static float peak_hz(const float *P, int lo, int hi, float *pk)
{
    int m = lo;
    for (int i = lo; i < hi; i++) if (P[i] > P[m]) m = i;
    float d = 0;
    if (m > 0 && m < NF - 1 && P[m - 1] > 0 && P[m + 1] > 0) {
        const float a = logf(P[m - 1]), b = logf(P[m]), c = logf(P[m + 1]);
        const float den = a - 2 * b + c;
        if (den < 0) d = 0.5f * (a - c) / den;
    }
    *pk = P[m];
    return ((float)m + d - NF / 2) * Z_RATE / NF;
}

typedef struct { float cd, cs, dev; unsigned frames; } fref_res_t;

static int cmd_fref(uint32_t hz, float secs, float dev, fref_res_t *res)
{
    fcap_t *c = heap_caps_calloc(1, sizeof(*c), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    float *z = NULL, *P = NULL, *re = NULL, *im = NULL, *fp = NULL, *fi = NULL;
    int rc = 1;
    if (!c) return 1;
    c->cap = (unsigned)(secs * A_RATE);
    c->iq = heap_caps_malloc((size_t)c->cap * 4, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!c->iq) { printf("lrb fref: no room for %.1f s\n", (double)secs); goto done; }
    bool held = ls_mesh_radio_hold_bg(true);
    for (int i = 0; i < 100 && !held; i++) { vTaskDelay(pdMS_TO_TICKS(10)); held = ls_mesh_radio_hold_bg(true); }
    if (!held) { ls_mesh_radio_hold_bg(false); printf("lrb fref: mesh holds radio A\n"); goto done; }
    const bool chip_was = lr_wf_wide_chip_on();
    lr_wf_set_wide_chip(false);
    const esp_err_t se = lr_wf_start_consumer(hz - OFF_HZ, fcap_consume, c);
    if (se != ESP_OK) {
        printf("lrb fref: radio A capture did not start (%s)\n", esp_err_to_name(se));
        lr_wf_set_wide_chip(chip_was);
        ls_mesh_radio_hold_bg(false);
        goto done;
    }
    vTaskDelay(pdMS_TO_TICKS(300));
    atomic_store(&c->armed, true);
    const int64_t t0 = esp_timer_get_time();
    while (atomic_load(&c->n) < c->cap && esp_timer_get_time() - t0 < (int64_t)(secs * 1.5e6)) vTaskDelay(pdMS_TO_TICKS(50));
    atomic_store(&c->armed, false);
    lr_wf_stats st;
    lr_wf_stop_if_stats(fcap_consume, c, &st);
    lr_wf_set_wide_chip(chip_was);
    ls_mesh_radio_hold_bg(false);

    const unsigned na = atomic_load(&c->n);
    z = ls_mem_plain(heap_caps_malloc((size_t)(na / 5 + 1) * 2 * sizeof(float), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    P = ls_mem_plain(heap_caps_calloc(NF, sizeof(float), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    re = ls_mem_plain(heap_caps_malloc(NF * sizeof(float), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    im = ls_mem_plain(heap_caps_malloc(NF * sizeof(float), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!z || !P || !re || !im) { printf("lrb fref: out of memory\n"); goto done; }
    const size_t nz = lrb_ssb_to_z(c->iq, na, z);
    free(c->iq); c->iq = NULL;
    /* frame powers: the quiet fifth is the floor; a frame with the signal is 9 dB over it */
    const unsigned nfr = nz >= NF ? (unsigned)((nz - NF) / (NF / 2) + 1) : 0;
    if (nfr < 2) { printf("lrb fref: too short\n"); goto done; }
    fp = ls_mem_plain(heap_caps_malloc(nfr * sizeof(float) * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!fp) goto done;
    for (unsigned f = 0; f < nfr; f++) {
        double e = 0;
        const float *s = z + 2 * (size_t)f * (NF / 2);
        for (int i = 0; i < NF; i++) e += s[2 * i] * s[2 * i] + s[2 * i + 1] * s[2 * i + 1];
        fp[f] = (float)(e / NF); fp[nfr + f] = fp[f];
    }
    qsort(fp + nfr, nfr, sizeof(float), cmp_f);
    const float floor_p = fp[nfr + nfr / 5], gate = 8 * floor_p;
    unsigned used = 0;
    for (unsigned f = 0; f < nfr; f++) {
        if (fp[f] < gate) continue;
        const float *s = z + 2 * (size_t)f * (NF / 2);
        for (int i = 0; i < NF; i++) {
            const float w = 0.5f - 0.5f * cosf(2 * (float)M_PI * i / (NF - 1));
            re[i] = s[2 * i] * w; im[i] = s[2 * i + 1] * w;
        }
        fft(re, im, NF);
        for (int i = 0; i < NF; i++) { const int k = (i + NF / 2) % NF; P[k] += re[i] * re[i] + im[i] * im[i]; }
        used++;
    }
    printf("lrb fref: %.4f MHz, %.1f s, %u of %u frames carry the signal (floor %.0f, top %.0f)\n", hz / 1e6,
           na / (double)A_RATE, used, nfr, (double)floor_p, (double)fp[nfr + nfr - 1]);
    if (!used) { printf("lrb fref: nothing on the air in that time\n"); rc = 2; goto done; }
    const int b0 = NF / 2, bd = (int)(dev * NF / Z_RATE), bw = (int)(1500.0f * NF / Z_RATE);
    float pl, ph;
    const float fl = peak_hz(P, b0 - bd - bw, b0 - bd + bw, &pl), fh = peak_hz(P, b0 + bd - bw, b0 + bd + bw, &ph);
    const float cs = (fl + fh) / 2;
    res->cs = cs; res->frames = used;
    printf("lrb fref: spectrum: tones %+.1f / %+.1f Hz (deviation %.1f, %.1f dB apart), centre %+.2f Hz\n", (double)fl,
           (double)fh, (double)(fh - fl) / 2, 10 * log10((double)ph / pl), (double)cs);
    /* the discriminator over the frames that carry the signal */
    size_t nl = 0, nh = 0;
    fi = ls_mem_plain(heap_caps_malloc((size_t)used * (NF / 2 + 1) * sizeof(float) * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (fi) {
        float *lo = fi, *hi = fi + (size_t)used * (NF / 2 + 1);
        for (unsigned f = 0; f < nfr; f++) {
            if (fp[f] < gate) continue;
            const float *s = z + 2 * (size_t)f * (NF / 2);
            for (int i = 1; i <= NF / 2; i++) {
                const float a = s[2 * i] * s[2 * i - 2] + s[2 * i + 1] * s[2 * i - 1];
                const float b = s[2 * i + 1] * s[2 * i - 2] - s[2 * i] * s[2 * i - 1];
                const float v = atan2f(b, a) * Z_RATE / (2 * (float)M_PI);
                if (v > 0.5f * dev && v < 1.6f * dev) hi[nh++] = v;
                else if (v < -0.5f * dev && v > -1.6f * dev) lo[nl++] = v;
            }
        }
        if (nl > 100 && nh > 100) {
            qsort(lo, nl, sizeof(float), cmp_f); qsort(hi, nh, sizeof(float), cmp_f);
            const float ml = lo[nl / 2], mh = hi[nh / 2];
            double sl = 0, sh = 0; size_t kl = 0, kh = 0;
            for (size_t i = 0; i < nl; i++) if (fabsf(lo[i] - ml) < 600) { sl += lo[i]; kl++; }
            for (size_t i = 0; i < nh; i++) if (fabsf(hi[i] - mh) < 600) { sh += hi[i]; kh++; }
            const float al = (float)(sl / kl), ah = (float)(sh / kh), cd = (al + ah) / 2;
            printf("lrb fref: discriminator: tones %+.1f / %+.1f Hz over %u / %u samples, centre %+.2f Hz\n", (double)al,
                   (double)ah, (unsigned)kl, (unsigned)kh, (double)cd);
            res->cd = cd; res->dev = (ah - al) / 2;
        } else printf("lrb fref: discriminator: too few samples on the tones (%u / %u)\n", (unsigned)nl, (unsigned)nh);
    }
    rc = 0;
done:
    if (c) free(c->iq);
    free(c); free(z); free(P); free(re); free(im); free(fp); free(fi);
    return rc;
}

int lrb_fref_command(int argc, char **argv)
{
    uint32_t hz = 152600000u;
    float secs = 6, dev = 4500;
    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "secs") && i + 1 < argc) secs = strtof(argv[++i], NULL);
        else if (!strcmp(argv[i], "dev") && i + 1 < argc) dev = strtof(argv[++i], NULL) * 1000;
        else if (argv[i][0] >= '0' && argv[i][0] <= '9') hz = (uint32_t)lround(strtod(argv[i], NULL) * 1e6);
    }
    if (secs < 1 || secs > 8) secs = 6;
    if (dev < 1000 || dev > 9000) dev = 4500;
    int tries = 1, bursts = 1;
    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "tries") && i + 1 < argc) tries = atoi(argv[++i]);
        else if (!strcmp(argv[i], "bursts") && i + 1 < argc) bursts = atoi(argv[++i]);
    }
    if (tries < 1 || tries > 200) tries = 1;
    /* keep listening until enough bursts: each is a separate estimate, their spread is the error */
    float cds[64];
    int got = 0;
    for (int k = 0; k < tries && got < bursts && got < 64; k++) {
        fref_res_t r = { 0 };
        if (cmd_fref(hz, secs, dev, &r) == 0 && r.frames >= 4 && r.dev > 0) cds[got++] = r.cd;
    }
    if (!got) { printf("lrb fref: no burst in %d tries\n", tries); return 2; }
    double m = 0, v = 0;
    for (int i = 0; i < got; i++) m += cds[i];
    m /= got;
    for (int i = 0; i < got; i++) v += (cds[i] - m) * (cds[i] - m);
    const double sd = got > 1 ? sqrt(v / (got - 1)) : 0;
    const float ppm = (float)(-m / (hz / 1e6));
    lrb_fref_ppm_a = ppm;
    printf("lrb fref: %d bursts: centre %+.2f Hz, spread %.2f Hz (%.3f ppm), so the mean is good to +-%.2f Hz\n", got, m, sd,
           sd / (hz / 1e6), got > 1 ? sd / sqrt(got) : 0.0);
    printf("lrb fref: radio A's crystal %+.3f ppm (%+.0f Hz at 915 MHz)\n", (double)ppm, (double)(ppm * 915));
    if (lrb_gps_ppm[1] != 0.0f)
        printf("lrb fref: radio B's crystal %+.3f ppm (last gps or cell cal)\n", (double)lrb_gps_ppm[1]);
    else
        printf("lrb fref: radio B: measure it with `lrb gps cal` or `lrb cell <MHz> cal`\n");
    return 0;
}
