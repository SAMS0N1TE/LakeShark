#include "../core/ls_mem_plain.h"
/* `lora lrcell`: the LR2021's crystal against an LTE tower (towers hold
 * 0.05 ppm, most are GPS locked). Ported from the dual-LR Nano's `lrb cell`
 * (radio/lrb/lrb_cell.c, after lr2021-sdr's cell.c); the method, not its
 * hardware layer.
 *
 *   lora lrcell <MHz> [gN]
 *   lora lrcell <MHz> cal [N] [prior <ppm>|prior lrfcorr] [set] [gN]
 *
 * <MHz> is an LTE downlink carrier (the EARFCN centre). Its PSS (36.211
 * 6.11.1) repeats every 5 ms on the 62 subcarriers around the centre; those
 * inside the filter are used. A capture finds the root (25/29/34) by folding
 * the correlation over the 5 ms period, takes a coarse offset from the two
 * halves of the correlation, then the burst-to-burst phase over 9 bursts:
 * the offset to a few hertz, modulo 200 Hz (the 5 ms repeat). The SSS gives
 * the PCI. cal: N captures (12, 3..40), the circular mean of the 5 ms
 * reading, the multiple of 200 Hz from the prior or, without one, from the
 * halves' mean (sd 300-700 Hz on the Nano: too loose, give a prior). set
 * stores the result as `lora lrfcorr`. gN: 0 the chip's AGC (default), 1..13
 * fixed.
 *
 * Capture: lr20xx_stream, the bounded checked session `lora lrroute s0-576`
 * runs, on LR20XX_IQ_SOURCE0_576: 576 kS/s IQ8 behind the 513 kHz FSK filter
 * (code 0x11, the Nano's code 17), the raw route lr_wf_session's WIDE I/Q
 * streams. lr_wf_start_consumer only hands out 125 kS/s after its
 * down-converter, too narrow for the PSS. 49 ms a capture; ~0.5 MB of
 * buffers in PSRAM, freed at the end. MeshCore is held off the radio
 * (ls_mesh_radio_hold_bg) for the run and gets it back after; each stream
 * ends with the part's reset and LoRa programmed again, as every I/Q
 * session does.
 *
 * Sign: offset = tower minus the LO. The tune goes through SetRfFrequency
 * with lrfcorr applied: the part gets prog = lr20xx_fcorr_hz(hz, lrfcorr),
 * and its LO sits at prog x (1 + p) for a crystal p fast. So
 * p = (hz - offset) / prog - 1, the crystal's own error whatever lrfcorr
 * was, in lrfcorr's convention (+ = runs fast, the part above what it was
 * told). With lrfcorr 0 that is -offset / hz, the Nano's CELL_SIGN -1: a
 * slow crystal (negative ppm) reads a positive offset. */

extern bool ls_mesh_radio_hold_bg(bool on) __attribute__((weak));

#define CELL_FS      576000.0f                 /* LR20XX_IQ_SOURCE0_576 */
#define CELL_SYM     38                        /* one symbol, FS / 15 kHz rounded down */
#define CELL_SYM_X   (CELL_FS / 15000.0f)
#define CELL_CP      (4.6875e-6f * CELL_FS)     /* normal cyclic prefix */
#define CELL_PER     2880u                     /* 5 ms */
#define CELL_SKIP    1728u                     /* 3 ms after SetRx, for the AGC */
#define CELL_N       26496u                    /* 46 ms analysed: 9 PSS bursts */
#define CELL_LIM_HZ  243590.0f                 /* 0.95 x half the 513 kHz filter */
#define CELL_PMR_MIN 8.0f
#define CELL_STREAM_MS 150u                    /* the session's bound; the sink ends it at 49 ms */

typedef struct {
    int nid2, nid1, half, pci, t, bursts;
    float pmr, metric, cfo, sss_ratio, dbfs, dfine;
} cell_hit_t;

/* Everything in one PSRAM block: internal RAM is nearly gone on this board,
   and the console task's stack is 4 KB. */
typedef struct {
    int8_t raw[2u * (CELL_SKIP + CELL_N)];
    size_t raw_bytes;
    bool gap;
    lr20xx_stream_result_t res;
    float xr[CELL_N], xi[CELL_N], win[CELL_N], met[CELL_N];
    float pss_f[62];
    bool use_sc[62];
    float pref_r[3][CELL_SYM], pref_i[3][CELL_SYM], pref_e[3];
    float pd_r[3][62], pd_i[3][62];
    float yr[8][62];
    float pr[62], pi[62], sr[62], si[62], d0[62], d1[62];
    int st[31], ct[31], zt[31];
} cell_ctx_t;

static void cell_tables(cell_ctx_t *c)
{
    static const int roots[3] = {25, 29, 34};
    for (int n = 0; n < 62; n++) {
        c->pss_f[n] = (float)(n < 31 ? n - 31 : n - 30) * 15000.0f;
        c->use_sc[n] = fabsf(c->pss_f[n]) < CELL_LIM_HZ;
    }
    for (int r = 0; r < 3; r++) {
        const int u = roots[r];
        for (int n = 0; n < 62; n++) {
            const double a = n < 31 ? -M_PI * u * n * (n + 1) / 63.0 : -M_PI * u * (n + 1) * (n + 2) / 63.0;
            c->pd_r[r][n] = (float)cos(a); c->pd_i[r][n] = (float)sin(a);
        }
        float e = 0;
        for (int m = 0; m < CELL_SYM; m++) {
            double sr = 0, si = 0;
            for (int n = 0; n < 62; n++) {
                if (!c->use_sc[n]) continue;
                const double ph = 2 * M_PI * c->pss_f[n] * m / CELL_FS, co = cos(ph), s = sin(ph);
                sr += c->pd_r[r][n] * co - c->pd_i[r][n] * s;
                si += c->pd_r[r][n] * s + c->pd_i[r][n] * co;
            }
            c->pref_r[r][m] = (float)sr; c->pref_i[r][m] = (float)si; e += (float)(sr * sr + si * si);
        }
        c->pref_e[r] = e;
    }
    /* The SSS m-sequences s, c and z (36.211 6.11.2.1). */
    int x[31];
    x[0] = x[1] = x[2] = x[3] = 0; x[4] = 1;
    for (int i = 0; i < 26; i++) x[i + 5] = (x[i + 2] + x[i]) & 1;
    for (int i = 0; i < 31; i++) c->st[i] = 1 - 2 * x[i];
    x[0] = x[1] = x[2] = x[3] = 0; x[4] = 1;
    for (int i = 0; i < 26; i++) x[i + 5] = (x[i + 3] + x[i]) & 1;
    for (int i = 0; i < 31; i++) c->ct[i] = 1 - 2 * x[i];
    x[0] = x[1] = x[2] = x[3] = 0; x[4] = 1;
    for (int i = 0; i < 26; i++) x[i + 5] = (x[i + 4] + x[i + 2] + x[i + 1] + x[i]) & 1;
    for (int i = 0; i < 31; i++) c->zt[i] = 1 - 2 * x[i];
}

static void cell_sss_seq(const cell_ctx_t *c, int n1, int n2, int half, float *d)
{
    const int qp = n1 / 30, q = (n1 + qp * (qp + 1) / 2) / 30, mp = n1 + q * (q + 1) / 2;
    const int m0 = mp % 31, m1 = (m0 + mp / 31 + 1) % 31;
    for (int n = 0; n < 31; n++) {
        const int s0 = c->st[(n + m0) % 31], s1 = c->st[(n + m1) % 31];
        const int c0 = c->ct[(n + n2) % 31], c1 = c->ct[(n + n2 + 3) % 31];
        const int z0 = c->zt[(n + (m0 % 8)) % 31], z1 = c->zt[(n + (m1 % 8)) % 31];
        if (!half) { d[2 * n] = (float)(s0 * c0); d[2 * n + 1] = (float)(s1 * c1 * z0); }
        else       { d[2 * n] = (float)(s1 * c0); d[2 * n + 1] = (float)(s0 * c1 * z1); }
    }
}

/* The 62 subcarriers of the symbol at sample s, frac samples late. */
static void cell_dft62(cell_ctx_t *c, int s, float frac, float *outr, float *outi)
{
    for (int n = 0; n < 62; n++) {
        if (!c->use_sc[n]) { outr[n] = outi[n] = 0; continue; }
        const float w = -2.0f * (float)M_PI * c->pss_f[n] / CELL_FS;
        float ar = 0, ai = 0;
        for (int m = 0; m < CELL_SYM; m++) {
            const float co = cosf(w * m), si = sinf(w * m);
            ar += c->xr[s + m] * co - c->xi[s + m] * si;
            ai += c->xr[s + m] * si + c->xi[s + m] * co;
        }
        const float p = 2.0f * (float)M_PI * c->pss_f[n] * (-frac) / CELL_FS, co = cosf(p), si = sinf(p);
        outr[n] = ar * co - ai * si; outi[n] = ar * si + ai * co;
    }
}

static inline void cell_corr_iq(const cell_ctx_t *c, int r, int t, float *cr, float *ci)
{
    float a = 0, b = 0;
    for (int m = 0; m < CELL_SYM; m++) {
        a += c->xr[t + m] * c->pref_r[r][m] + c->xi[t + m] * c->pref_i[r][m];
        b += c->xi[t + m] * c->pref_r[r][m] - c->xr[t + m] * c->pref_i[r][m];
    }
    *cr = a; *ci = b;
}

static __attribute__((noinline)) bool cell_analyze(cell_ctx_t *c, cell_hit_t *h)
{
    float *xr = c->xr, *xi = c->xi;
    const int8_t *raw = c->raw + 2u * CELL_SKIP;
    /* The LO's leakage sits at 0 Hz, where LTE leaves its centre empty. */
    float mr = 0, mi = 0, pw = 0;
    for (unsigned k = 0; k < CELL_N; k++) { mr += raw[2 * k]; mi += raw[2 * k + 1]; }
    mr /= (float)CELL_N; mi /= (float)CELL_N;
    for (unsigned k = 0; k < CELL_N; k++) {
        xr[k] = (float)raw[2 * k] - mr; xi[k] = (float)raw[2 * k + 1] - mi;
        pw += xr[k] * xr[k] + xi[k] * xi[k];
    }
    h->dbfs = 10.0f * log10f(pw / CELL_N / (127.0f * 127.0f) + 1e-12f);
    float e = 0;
    for (int m = 0; m < CELL_SYM; m++) e += xr[m] * xr[m] + xi[m] * xi[m];
    for (unsigned t = 0; t + CELL_SYM < CELL_N; t++) {
        c->win[t] = e;
        e += xr[t + CELL_SYM] * xr[t + CELL_SYM] + xi[t + CELL_SYM] * xi[t + CELL_SYM] - xr[t] * xr[t] - xi[t] * xi[t];
    }
    const int K = (int)((CELL_N - CELL_SYM - 1) / CELL_PER);
    h->bursts = K;
    float bestpmr = 0, bestavg = 0;
    int bt = -1, br = -1;
    for (int r = 0; r < 3; r++) {
        for (unsigned t = 0; t + CELL_SYM < CELL_N; t++) {
            float cr, ci;
            cell_corr_iq(c, r, (int)t, &cr, &ci);
            c->met[t] = (cr * cr + ci * ci) / (c->win[t] * c->pref_e[r] + 1e-9f);
        }
        float sum = 0, best = 0;
        int tb = -1;
        for (unsigned t = 0; t < CELL_PER; t++) {
            float s = 0;
            for (int k = 0; k < K; k++) s += c->met[t + (unsigned)k * CELL_PER];
            sum += s;
            if (s > best) { best = s; tb = (int)t; }
        }
        const float pmr = best / (sum / CELL_PER + 1e-12f);
        if (pmr > bestpmr) { bestpmr = pmr; bt = tb; br = r; bestavg = best / K; }
        vTaskDelay(1);   /* a root is ~0.1 s of arithmetic: let the idle task in */
    }
    h->pmr = bestpmr; h->metric = bestavg; h->nid2 = br; h->t = bt; h->nid1 = -1; h->pci = -1;
    if (bt < 0) return false;
    /* Coarse offset: the two halves of each burst's correlation. */
    float pr_ = 0, pi_ = 0;
    for (int k = 0; k < K; k++) {
        const int t = bt + k * (int)CELL_PER;
        float ar = 0, ai = 0, b_r = 0, bi = 0;
        for (int m = 0; m < CELL_SYM; m++) {
            const float cr = xr[t + m] * c->pref_r[br][m] + xi[t + m] * c->pref_i[br][m];
            const float ci = xi[t + m] * c->pref_r[br][m] - xr[t + m] * c->pref_i[br][m];
            if (m < CELL_SYM / 2) { ar += cr; ai += ci; } else { b_r += cr; bi += ci; }
        }
        pr_ += b_r * ar + bi * ai; pi_ += bi * ar - b_r * ai;
    }
    h->cfo = atan2f(pi_, pr_) / (2.0f * (float)M_PI * (CELL_SYM / 2) / CELL_FS);
    for (unsigned k = 0; k < CELL_N; k++) {
        const float p = -2.0f * (float)M_PI * h->cfo * (float)k / CELL_FS, co = cosf(p), s = sinf(p);
        const float r = xr[k] * co - xi[k] * s;
        xi[k] = xr[k] * s + xi[k] * co; xr[k] = r;
    }
    /* What the halves left: the PSS repeats every 5 ms on the tower's clock,
       so burst-to-burst phase gives the rest to a few Hz, modulo 200 Hz. */
    h->dfine = 0.0f;
    if (K >= 2) {
        float qr = 0, qi = 0, lr_ = 0, li = 0;
        for (int k = 0; k < K; k++) {
            float cr, ci;
            cell_corr_iq(c, br, bt + k * (int)CELL_PER, &cr, &ci);
            if (k) { qr += cr * lr_ + ci * li; qi += ci * lr_ - cr * li; }
            lr_ = cr; li = ci;
        }
        h->dfine = atan2f(qi, qr) / (2.0f * (float)M_PI * (float)CELL_PER / CELL_FS);
    }
    /* SSS: the symbol before each PSS (FDD, normal CP), equalized with that
       burst's PSS, against 168 N_ID1 x 2 half-frame hypotheses. */
    int used = 0;
    for (int k = 0; k < K && used < 8; k++) {
        const int tp = bt + k * (int)CELL_PER;
        const float ts = (float)tp - (CELL_SYM_X + CELL_CP);
        if (ts < 1) continue;
        const int sidx = (int)floorf(ts + 0.5f);
        cell_dft62(c, tp, 0.0f, c->pr, c->pi);
        cell_dft62(c, sidx, (float)sidx - ts, c->sr, c->si);
        for (int n = 0; n < 62; n++) {
            const float hr = c->pr[n] * c->pd_r[br][n] + c->pi[n] * c->pd_i[br][n];
            const float hi = c->pi[n] * c->pd_r[br][n] - c->pr[n] * c->pd_i[br][n];
            c->yr[used][n] = c->sr[n] * hr + c->si[n] * hi;
        }
        used++;
    }
    if (!used) return true;
    float b1 = 0, b2 = 0;
    int bn = -1, bh = 0;
    for (int n1 = 0; n1 < 168; n1++) {
        cell_sss_seq(c, n1, br, 0, c->d0); cell_sss_seq(c, n1, br, 1, c->d1);
        for (int h0 = 0; h0 < 2; h0++) {
            float tot = 0;
            for (int k = 0; k < used; k++) {
                const float *d = ((h0 + k) & 1) ? c->d1 : c->d0;
                float acc = 0;
                for (int n = 0; n < 62; n++) acc += c->yr[k][n] * d[n];
                tot += fabsf(acc);
            }
            if (tot > b1) { b2 = b1; b1 = tot; bn = n1; bh = h0; } else if (tot > b2) b2 = tot;
        }
    }
    h->nid1 = bn; h->half = bh; h->sss_ratio = b2 > 0 ? b1 / b2 : 0; h->pci = bn >= 0 ? 3 * bn + br : -1;
    return true;
}

/* Under the radio lock on the console task: copy and return. */
static bool cell_sink(void *ctx, const uint8_t *iq, size_t bytes, uint64_t first_pair,
                      uint32_t rate, lr20xx_iq_format_t format)
{
    cell_ctx_t *c = ctx;
    if (format != LR20XX_IQ8 || rate != (uint32_t)CELL_FS || first_pair != c->raw_bytes / 2) {
        c->gap = true;
        return false;
    }
    size_t n = sizeof(c->raw) - c->raw_bytes;
    if (n > bytes) n = bytes;
    memcpy((uint8_t *)c->raw + c->raw_bytes, iq, n);
    c->raw_bytes += n;
    return c->raw_bytes < sizeof(c->raw);
}

/* One checked capture of 49 ms; three tries (a FIFO overrun, the lock busy).
   A radio that did not come back (recovery error) ends the run. */
static __attribute__((noinline)) esp_err_t cell_capture(cell_ctx_t *c, uint32_t hz, uint8_t gain)
{
    const lr20xx_iq_config_t cfg = {.route = LR20XX_IQ_SOURCE0_576, .frequency_hz = hz, .gain = gain,
                                    .path = lr20xx_path_for_hz(hz)};
    esp_err_t err = ESP_FAIL;
    for (int tries = 0; tries < 3; tries++) {
        c->raw_bytes = 0; c->gap = false;
        const UBaseType_t prio = uxTaskPriorityGet(NULL);
        vTaskDelay(1);
        vTaskPrioritySet(NULL, configMAX_PRIORITIES - 2);   /* as `lora lrroute`: 1.15 MB/s to drain */
        err = lr20xx_stream(&cfg, CELL_STREAM_MS, cell_sink, c, &c->res);
        vTaskPrioritySet(NULL, prio);
        if (c->res.recovery_error != ESP_OK) return c->res.recovery_error;
        if (c->raw_bytes == sizeof(c->raw) && !c->gap) return ESP_OK;
        if (err == ESP_OK) err = ESP_ERR_INVALID_SIZE;
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    return err;
}

static double cell_wrap200(double f) { f = fmod(f + 100.0, 200.0); if (f < 0) f += 200.0; return f - 100.0; }
/* The crystal (ppm, + = fast) that puts the tower offset Hz above the LO. */
static double cell_ppm(uint32_t hz, double prog, double offset) { return (((double)hz - offset) / prog - 1.0) * 1e6; }

static __attribute__((noinline)) int cell_once(cell_ctx_t *c, uint32_t hz, uint8_t gain)
{
    const int64_t t0 = esp_timer_get_time();
    const esp_err_t e = cell_capture(c, hz, gain);
    if (e != ESP_OK) { printf("lrcell: capture failed: %s\n", esp_err_to_name(e)); return 1; }
    const int64_t t1 = esp_timer_get_time();
    cell_hit_t h = {0};
    cell_analyze(c, &h);
    const int64_t t2 = esp_timer_get_time();
    printf("lrcell %.3f MHz: %.1f dBFS, N_ID2 %d PMR %.1f metric %.3f, %d bursts: halves %+.0f Hz, 5 ms phase %+.1f Hz mod 200",
           hz / 1e6, (double)h.dbfs, h.nid2, (double)h.pmr, (double)h.metric, h.bursts, (double)h.cfo,
           cell_wrap200((double)h.cfo + (double)h.dfine));
    if (h.nid1 >= 0) printf(" | SSS N_ID1 %d half %d ratio %.2f -> PCI %d", h.nid1, h.half, (double)h.sss_ratio, h.pci);
    printf(" (capture %u ms, analyse %u ms)\n", (unsigned)((t1 - t0) / 1000), (unsigned)((t2 - t1) / 1000));
    if (h.pmr < CELL_PMR_MIN) puts("lrcell: PMR under 8: no LTE PSS found here");
    return 0;
}

static __attribute__((noinline)) int cell_cal(cell_ctx_t *c, uint32_t hz, uint8_t gain, int n, double prior,
                                              const char *prior_src, bool set, bool held)
{
    const int32_t ppb0 = settings_get_lr_fcorr_ppb();
    const double prog = (double)lr20xx_fcorr_hz(hz, ppb0);
    double sc = 0, ss = 0, cs = 0, cs2 = 0;
    int got = 0, pci = -1, tries = 0;
    bool pci_mixed = false;
    for (int i = 0; i < n; i++) {
        if (held && ls_mesh_radio_wanted && ls_mesh_radio_wanted()) {   /* also keeps the lease */
            printf("lrcell: MeshCore wants the radio: stopping after %d captures\n", i);
            break;
        }
        tries++;
        const esp_err_t e = cell_capture(c, hz, gain);
        if (e != ESP_OK) {
            printf("  %2d: capture failed: %s\n", i, esp_err_to_name(e));
            if (c->res.recovery_error != ESP_OK) break;
            continue;
        }
        cell_hit_t h = {0};
        if (!cell_analyze(c, &h) || h.pmr < CELL_PMR_MIN || h.bursts < 2) {
            printf("  %2d: no PSS (PMR %.1f, %.1f dBFS)\n", i, (double)h.pmr, (double)h.dbfs);
            continue;
        }
        const double m = cell_wrap200((double)h.cfo + (double)h.dfine);
        sc += cos(2.0 * M_PI * m / 200.0); ss += sin(2.0 * M_PI * m / 200.0);
        cs += h.cfo; cs2 += (double)h.cfo * h.cfo; got++;
        if (pci >= 0 && h.pci != pci) pci_mixed = true;
        pci = h.pci;
        printf("  %2d: halves %+5.0f Hz, 5 ms phase %+7.2f Hz mod 200, PMR %.1f, %.1f dBFS, PCI %d\n",
               i, (double)h.cfo, m, (double)h.pmr, (double)h.dbfs, h.pci);
    }
    if (got < 3) {
        printf("lrcell cal: %d good captures of %d: no usable LTE carrier at %.3f MHz?\n", got, tries, hz / 1e6);
        return 1;
    }
    const double M = atan2(ss, sc) * 200.0 / (2.0 * M_PI);
    double R = sqrt(sc * sc + ss * ss) / got;
    if (R < 1e-9) R = 1e-9;
    if (R > 1) R = 1;
    const double sd = 200.0 / (2.0 * M_PI) * sqrt(-2.0 * log(R));
    const double C = cs / got, Csd = sqrt(fmax(cs2 / got - C * C, 0.0)), Cse = Csd / sqrt((double)got);
    const bool have_prior = !isnan(prior);
    const double ref = have_prior ? (double)hz - prog * (1.0 + prior * 1e-6) : C;
    const double f = M + 200.0 * round((ref - M) / 200.0);
    const double ppm = cell_ppm(hz, prog, f);
    printf("lrcell cal %.3f MHz, PCI %d%s, %d of %d captures: 5 ms phase %+.2f Hz (sd %.2f) mod 200; halves %+.0f Hz (sd %.0f, mean +-%.0f)\n",
           hz / 1e6, pci, pci_mixed ? " (changed between captures)" : "", got, tries, M, sd, C, Csd, Cse);
    printf("  offset %+.2f Hz (tower minus LO) -> LR2021 crystal %+.4f ppm (+ = runs fast, lrfcorr's sign; %+.1f Hz at %.3f MHz)\n",
           f, ppm, ppm * hz * 1e-6, hz / 1e6);
    if (have_prior)
        printf("  200 Hz step from the prior (%s %+.3f ppm), %.0f Hz away; halves' mean %+.0f Hz from it\n",
               prior_src, prior, fabs(f - ref), C - f);
    else printf("  200 Hz step from the halves' mean, %.0f Hz away\n", fabs(f - ref));
    printf("  one step either side: %+.4f / %+.4f ppm\n", cell_ppm(hz, prog, f + 200.0), cell_ppm(hz, prog, f - 200.0));
    printf("  against lrfcorr %+.3f ppm now: %+.4f ppm (%+.1f Hz)\n", ppb0 / 1000.0, ppm - ppb0 / 1000.0,
           (ppm - ppb0 / 1000.0) * hz * 1e-6);
    const bool loose = have_prior ? fabs(f - ref) > 70.0 : Cse > 35.0, shaky = sd > 15.0;
    if (loose && have_prior) puts("  the prior sits near halfway between two steps: give a prior closer to the crystal");
    else if (loose) puts("  the halves are too loose to pick the 200 Hz step safely: add 'prior lrfcorr' or 'prior <ppm>'");
    if (shaky) puts("  the 5 ms phase disagrees between captures: weak or moving signal, treat as unreliable");
    /* This T-Display's crystal read -0.29 ppm 1-2 min after a boot and
       settled at -0.25 within ~5 min as the board warmed. */
    const int64_t up_s = esp_timer_get_time() / 1000000;
    if (up_s < 300)
        printf("  up %lld s: the board is still warming (its crystal moved ~0.045 ppm in the first 5 min here); "
               "run it again after 5 min for a value to keep\n", (long long)up_s);
    if (!set) return 0;
    if (loose || shaky) { puts("  not set: result not reliable"); return 1; }
    const double want = round(ppm * 1000.0);
    if (want > LS_LR_FCORR_MAX_PPB || want < -LS_LR_FCORR_MAX_PPB) { puts("  not set: outside what lrfcorr takes"); return 1; }
    if (!ls_lora_hw_lock_wait()) return lr_busy();
    esp_err_t err = ESP_OK;
    if (lr.tx_busy) err = ESP_ERR_INVALID_STATE;
    else if ((int32_t)want != settings_get_lr_fcorr_ppb()) {
        if (!settings_set_lr_fcorr_ppb((int32_t)want)) err = ESP_ERR_INVALID_STATE;
        else if (s_bound) err = reprogram_locked("frequency correction change");
    }
    ls_lora_hw_unlock();
    printf("  set: lrfcorr %+.3f ppm (was %+.3f)%s\n", settings_get_lr_fcorr_ppb() / 1000.0, ppb0 / 1000.0,
           err == ESP_OK ? ", saved" : "");
    print_fcorr(settings_get_lr_fcorr_ppb());
    if (err != ESP_OK) printf("lrcell: lrfcorr: %s\n", esp_err_to_name(err));
    return err == ESP_OK ? 0 : 1;
}

static void cell_usage(void)
{
    puts("usage: lora lrcell <MHz> [gN]\n"
         "       lora lrcell <MHz> cal [N 3..40, 12] [prior <ppm>|prior lrfcorr] [set] [gN]\n"
         "  MHz: an LTE downlink carrier. cal: the LR2021 crystal from the PSS 5 ms repeat; set stores it\n"
         "  as lora lrfcorr. gN: 0 = the chip's AGC (default), 1..13 fixed.");
}

LR_CMD lrcell_command(int argc, char **argv)
{
    char *end = NULL;
    const double mhz = argc > 2 ? strtod(argv[2], &end) : 0;
    bool bad = argc < 3 || end == argv[2] || *end || !(mhz * 1e6 >= LR20XX_FREQ_MIN_HZ && mhz * 1e6 <= LR20XX_FREQ_MAX_HZ);
    bool cal = false, set = false, held = false;
    int n = 12, gain = 0, rc = 1;
    double prior = NAN;
    const char *prior_src = NULL;
    for (int i = 3; i < argc && !bad; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "cal")) cal = true;
        else if (!strcmp(a, "set")) set = true;
        else if (!strcmp(a, "prior") && i + 1 < argc) {
            const char *v = argv[++i];
            int32_t ppb = 0;
            if (!strcmp(v, "lrfcorr")) { prior = settings_get_lr_fcorr_ppb() / 1000.0; prior_src = "lrfcorr"; }
            else if (parse_ppm(v, &ppb)) { prior = ppb / 1000.0; prior_src = "typed"; }
            else bad = true;
        } else if (a[0] == 'g' && a[1] >= '0' && a[1] <= '9') {
            gain = atoi(a + 1);
            if (gain > 13) bad = true;
        } else if (cal && a[0] >= '0' && a[0] <= '9') n = atoi(a);
        else bad = true;
    }
    if (!cal && (set || prior_src)) bad = true;
    if (bad) { cell_usage(); return 1; }
    if (n < 3) n = 3;
    if (n > 40) n = 40;
    const uint32_t hz = (uint32_t)llround(mhz * 1e6);
    if (!s_bound || !s_info.lr2021 || !lr.cfg_valid) { puts("lrcell: LR2021 not bound or LoRa not configured"); return 1; }
    if (lr20xx_stream_source2_active()) { puts("lrcell: another I/Q stream has the radio (FM, waterfall, P25...): stop it first"); return 1; }
    cell_ctx_t *c = ls_mem_plain(heap_caps_calloc(1, sizeof(*c), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!c) { puts("lrcell: no PSRAM for the buffers"); return 1; }
    cell_tables(c);
    const int32_t ppb = settings_get_lr_fcorr_ppb();
    const uint32_t prog = lr20xx_fcorr_hz(hz, ppb);
    printf("lrcell: tune %.6f MHz, the part programmed at %.6f MHz (lrfcorr %+.3f ppm applied); 576 kS/s IQ8, %s; "
           "offsets are tower minus LO%s\n", hz / 1e6, prog / 1e6, ppb / 1000.0,
           gain ? "fixed gain" : "chip AGC", cal ? ", the crystal figure takes lrfcorr back out (the crystal's own error)" : "");
    if (cal && prior_src && !strcmp(prior_src, "lrfcorr") && !ppb)
        puts("lrcell: lrfcorr is 0, so the prior is 0 ppm: fine only if the crystal is within ~0.1 ppm");
    /* MeshCore off the radio for the run, as `lora lrft8` takes it. */
    if (ls_mesh_radio_hold_bg) {
        for (int k = 0; k < 150 && !(held = ls_mesh_radio_hold_bg(true)); k++) vTaskDelay(pdMS_TO_TICKS(10));
        if (!held) { ls_mesh_radio_hold_bg(false); puts("lrcell: refused: MeshCore did not let go of the radio"); goto out; }
    }
    rc = cal ? cell_cal(c, hz, (uint8_t)gain, n, prior, prior_src, set, held) : cell_once(c, hz, (uint8_t)gain);
    if (held) ls_mesh_radio_hold_bg(false);
out:
    heap_caps_free(c);
    return rc;
}
