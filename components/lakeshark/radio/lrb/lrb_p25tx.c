/* lrb p25: radio B transmits P25 Phase 1 voice, radio A checks every bit.

   Transmit: 8 kHz audio -> IMBE (the OP25 encoder, imbe_shim) -> HDU, LDU1/
   LDU2 pairs and a TDU with the decoder's own FEC encoders, in exactly the
   order p25p1_*.c read them (a port of bench/fixtures/p25_call_gen.c, which
   the host suite already runs through the production receive path) ->
   C4FM: the TIA-102.BAAA frequency pulse (raised cosine, alpha 0.2, times
   the pi f T / sin(pi f T) shaping filter) at 4800 symbols/s, +-600/+-1800 Hz,
   rendered at 25 kHz into lrb_fmtx, which writes it to B's synthesizer.

   Check (`lrb p25 test`): radio A takes the narrow capture 10 kHz under B,
   FM-demodulates it, integrates over a symbol (the receive half of C4FM),
   finds every frame sync, slices, and runs the NID through BCH, the link
   control through Hamming and Reed-Solomon, and each IMBE frame through
   mbelib's Golay/Hamming FEC, then compares all of it with what B sent:
   raw symbol errors, IMBE frames exact, LC/ESS fields. With `wav` the
   frames A recovered are decoded by the production IMBE decoder and dumped
   (B64 lines) so the call can be listened to.

     lrb p25 test [MHz] [secs] [say <text...>] [dbm N] [pa N] [nac X] [tg N] [src N] [wav]
*/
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
#include "freertos/idf_additions.h"
#include "imbe_shim.h"
#include "lrb_p25s.h"
#include "mbelib.h"
#include "../../apps/p25/p25p1_check_hdu.h"
#include "../../apps/p25/p25p1_check_ldu.h"
#include "../../apps/p25/p25p1_check_nid.h"
#include "../../apps/p25/p25p1_const.h"
#include "../../audio/speech.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

int lrb_fmtx_open(uint32_t hz, int dbm, uint32_t dev_hz, uint32_t ctcss_tenths);
size_t lrb_fmtx_write(const int16_t *pcm, size_t n);
unsigned lrb_fmtx_queued(void);
unsigned lrb_fmtx_underruns(void);
unsigned lrb_fmtx_lost_ticks(void);
void lrb_fmtx_close(void);
void lrb_fmtx_set_slices(int slices);
bool lrb_voice_busy(void);
void *lrb_fmdemod_new(int off_hz);
size_t lrb_fmdemod_feed(void *d, const int16_t *iq, size_t pairs, float *hz, float *pwr);
bool ls_mesh_radio_hold_bg(bool hold);

#define SYM_RATE     4800
#define OUT_RATE     25000
#define DEV_HZ       3000u            /* fmtx full scale; +3 is 1800 Hz */
#define FM_RING      16384u
#define OFF_HZ       10000            /* A's LO sits 10 kHz under B */
#define IMBE_BYTES   11
#define STATUS_DIBIT 2                /* the decoder ignores status symbols */

enum { DUID_HDU = 0x0, DUID_TDU = 0x3, DUID_LDU1 = 0x5, DUID_LDU2 = 0xA };

typedef struct {
    uint16_t nac, tg;
    uint32_t src;
} p25id_t;

/* ---- encoder: bench/fixtures/p25_call_gen.c, streaming ------------------- */

typedef struct {
    int8_t *sym;
    int n, max;
    int status_count;      /* the decoder's own counter: status when it hits 35 */
} emit_t;

static void raw(emit_t *e, int dibit)
{
    static const int8_t LEVELS[4] = { 1, 3, -1, -3 };
    if (e->n < e->max) e->sym[e->n] = LEVELS[dibit & 3];
    e->n++;
}

static void data(emit_t *e, int dibit)
{
    if (e->status_count == 35) { raw(e, STATUS_DIBIT); e->status_count = 1; }
    else e->status_count++;
    raw(e, dibit);
}

static void bits(emit_t *e, const char *b, int nbits)
{
    for (int i = 0; i < nbits; i += 2) data(e, (b[i] << 1) | b[i + 1]);
}

static const char SYNC[] = "111113113311333313133333";

static void frame_head(emit_t *e, uint16_t nac, int duid)
{
    for (int i = 0; i < 24; i++) raw(e, SYNC[i] == '1' ? 1 : 3);
    char cw[63];
    p25_nid_encode(nac, duid, cw);
    for (int i = 0; i < 11; i++) raw(e, (cw[i * 2] << 1) | cw[i * 2 + 1]);
    raw(e, STATUS_DIBIT);
    for (int i = 0; i < 20; i++) raw(e, (cw[22 + i * 2] << 1) | cw[23 + i * 2]);
    int par = 0;
    for (int i = 0; i < 63; i++) par ^= cw[i];
    raw(e, (cw[62] << 1) | par);
    e->status_count = 21;
}

static const int GOLAY_GEN[12] = {
    0x63a, 0x31d, 0x7b4, 0x3da, 0x1ed, 0x6cc, 0x366, 0x1b3, 0x6e3, 0x54b, 0x49f, 0x475
};
static const int HAMMING_GEN[4] = { 0x7f08, 0x78e4, 0x66d2, 0x55b1 };

static void golay2312(char w[23])
{
    int ecc = 0;
    for (int i = 0; i < 12; i++) if (w[22 - i]) ecc ^= GOLAY_GEN[i];
    for (int k = 0; k <= 10; k++) w[k] = (char)((ecc >> k) & 1);
}

static int parity15(int v)
{
    int p = 0;
    for (int i = 0; i < 15; i++) p ^= (v >> i) & 1;
    return p;
}

static void hamming1511(char w[15])
{
    for (int p = 0; p < 16; p++) {
        int block = 0;
        for (int k = 0; k < 4; k++) w[k] = (char)((p >> k) & 1);
        for (int i = 14; i >= 0; i--) block = (block << 1) | w[i];
        int ok = 1;
        for (int k = 0; k < 4; k++) if (parity15(block & HAMMING_GEN[k])) ok = 0;
        if (ok) return;
    }
}

/* The inverse of mbe_eccImbe7200x4400C0, mbe_demodulateImbe7200x4400Data and
   mbe_eccImbe7200x4400Data. */
static void imbe_fec(const uint8_t in[IMBE_BYTES], char fr[8][23])
{
    char d[88];
    for (int b = 0; b < 88; b++) d[b] = (char)((in[b >> 3] >> (7 - (b & 7))) & 1);
    memset(fr, 0, 8 * 23);
    int k = 0;
    for (int i = 0; i < 4; i++) {
        for (int j = 22; j > 10; j--) fr[i][j] = d[k++];
        golay2312(fr[i]);
    }
    for (int i = 4; i < 7; i++) {
        for (int j = 14; j >= 4; j--) fr[i][j] = d[k++];
        hamming1511(fr[i]);
    }
    for (int j = 6; j >= 0; j--) fr[7][j] = d[k++];
    unsigned pr[115];
    unsigned seed = 0;
    for (int i = 22; i >= 11; i--) seed = (seed << 1) | (unsigned)fr[0][i];
    pr[0] = 16 * seed;
    for (int i = 1; i < 115; i++) pr[i] = (173 * pr[i - 1] + 13849) % 65536;
    for (int i = 1; i < 115; i++) pr[i] /= 32768;
    int n = 1;
    for (int i = 1; i < 4; i++) for (int j = 22; j >= 0; j--) fr[i][j] ^= (char)pr[n++];
    for (int i = 4; i < 7; i++) for (int j = 14; j >= 0; j--) fr[i][j] ^= (char)pr[n++];
}

static void imbe(emit_t *e, const uint8_t in[IMBE_BYTES])
{
    char fr[8][23];
    imbe_fec(in, fr);
    for (int j = 0; j < 72; j++) data(e, (fr[iW[j]][iX[j]] << 1) | fr[iY[j]][iZ[j]]);
}

static void put_bits(char (*words)[6], int first_word, int bit, uint32_t v, int n)
{
    for (int i = 0; i < n; i++, bit++) words[first_word - bit / 6][bit % 6] = (char)((v >> (n - 1 - i)) & 1);
}

static void hamming_word(emit_t *e, const char w[6])
{
    char p[4];
    encode_hamming_10_6_3((char *)w, p);
    bits(e, w, 6);
    bits(e, p, 4);
}

static void golay_word(emit_t *e, const char w[6])
{
    char p[12];
    encode_golay_24_6((char *)w, p);
    bits(e, w, 6);
    bits(e, p, 12);
}

static void lsd(emit_t *e)
{
    for (int i = 0; i < 16; i++) data(e, 0);
}

static void hdu(emit_t *e, const p25id_t *c)
{
    char d[20][6], p[16][6];
    memset(d, 0, sizeof d);
    /* MI 72 (zero), MFID 8, ALGID 0x80 (clear), KID 16, TGID 16 */
    put_bits(d, 19, 80, 0x80, 8);
    put_bits(d, 19, 104, c->tg, 16);
    encode_reedsolomon_36_20_17((char *)d, (char *)p);
    frame_head(e, c->nac, DUID_HDU);
    for (int i = 19; i >= 0; i--) golay_word(e, d[i]);
    for (int i = 15; i >= 0; i--) golay_word(e, p[i]);
    for (int i = 0; i < 5; i++) raw(e, 0);
    raw(e, STATUS_DIBIT);
}

static void ldu1(emit_t *e, const p25id_t *c, const uint8_t (*v)[IMBE_BYTES])
{
    char d[12][6], p[12][6];
    memset(d, 0, sizeof d);
    /* LCF 0 group voice, MFID 0, options 0, reserved 0, TGID, source */
    put_bits(d, 11, 32, c->tg, 16);
    put_bits(d, 11, 48, c->src, 24);
    encode_reedsolomon_24_12_13((char *)d, (char *)p);
    frame_head(e, c->nac, DUID_LDU1);
    imbe(e, v[0]); imbe(e, v[1]);
    for (int i = 11; i >= 8; i--) hamming_word(e, d[i]);
    imbe(e, v[2]);
    for (int i = 7; i >= 4; i--) hamming_word(e, d[i]);
    imbe(e, v[3]);
    for (int i = 3; i >= 0; i--) hamming_word(e, d[i]);
    imbe(e, v[4]);
    for (int i = 11; i >= 8; i--) hamming_word(e, p[i]);
    imbe(e, v[5]);
    for (int i = 7; i >= 4; i--) hamming_word(e, p[i]);
    imbe(e, v[6]);
    for (int i = 3; i >= 0; i--) hamming_word(e, p[i]);
    imbe(e, v[7]);
    lsd(e);
    imbe(e, v[8]);
    raw(e, STATUS_DIBIT);
}

static void ldu2(emit_t *e, const p25id_t *c, const uint8_t (*v)[IMBE_BYTES])
{
    char d[16][6], p[8][6];
    memset(d, 0, sizeof d);
    /* MI 72 (zero), ALGID 0x80, KID 0 */
    put_bits(d, 15, 72, 0x80, 8);
    encode_reedsolomon_24_16_9((char *)d, (char *)p);
    frame_head(e, c->nac, DUID_LDU2);
    imbe(e, v[0]); imbe(e, v[1]);
    for (int i = 15; i >= 12; i--) hamming_word(e, d[i]);
    imbe(e, v[2]);
    for (int i = 11; i >= 8; i--) hamming_word(e, d[i]);
    imbe(e, v[3]);
    for (int i = 7; i >= 4; i--) hamming_word(e, d[i]);
    imbe(e, v[4]);
    for (int i = 3; i >= 0; i--) hamming_word(e, d[i]);
    imbe(e, v[5]);
    for (int i = 7; i >= 4; i--) hamming_word(e, p[i]);
    imbe(e, v[6]);
    for (int i = 3; i >= 0; i--) hamming_word(e, p[i]);
    imbe(e, v[7]);
    lsd(e);
    imbe(e, v[8]);
    raw(e, STATUS_DIBIT);
}

static void tdu(emit_t *e, const p25id_t *c)
{
    frame_head(e, c->nac, DUID_TDU);
    for (int i = 0; i < 14; i++) data(e, 0);
    raw(e, STATUS_DIBIT);
}

/* ---- C4FM ---------------------------------------------------------------- */

#define PULSE_SPS  50
#define PULSE_SPAN 8
#define PULSE_LEN  (2 * PULSE_SPAN * PULSE_SPS + 1)
static float *s_pulse;

/* The frequency pulse by direct integration over its band (0..2880 Hz),
   scaled so a symbol's own pulse peaks at 1. */
static bool build_pulse(void)
{
    if (s_pulse) return true;
    float *p = ls_mem_plain(heap_caps_malloc(PULSE_LEN * sizeof(float), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!p) return false;
    const float T = 1.0f / SYM_RATE, a = 0.2f, f1 = (1 - a) / (2 * T), f2 = (1 + a) / (2 * T), df = 4.0f;
    const int nf = (int)(f2 / df);
    for (int i = PULSE_SPAN * PULSE_SPS; i < PULSE_LEN; i++) {
        const float t = (float)(i - PULSE_SPAN * PULSE_SPS) / (PULSE_SPS * SYM_RATE);
        float acc = 0;
        for (int m = 0; m <= nf; m++) {
            const float f = m * df;
            float h = f <= f1 ? 1.0f : 0.5f * (1 + cosf((float)M_PI * T / a * (f - f1)));
            const float x = (float)M_PI * f * T;
            if (x > 1e-6f) h *= x / sinf(x);
            acc += (m ? 1.0f : 0.5f) * h * cosf(2.0f * (float)M_PI * f * t);
        }
        p[i] = acc;
        p[2 * PULSE_SPAN * PULSE_SPS - i] = acc;
    }
    /* Scale so a receiver's integrate-and-dump over the symbol reads 1: the
       x/sin(x) shaping exists to undo exactly that filter, so the symbol
       centres land on +-600/+-1800 Hz as TIA-102.BAAA specifies. (Scaling
       to the pulse's own peak left them about 16% low.) */
    float avg = 0;
    for (int i = -PULSE_SPS / 2; i <= PULSE_SPS / 2; i++)
        avg += p[PULSE_SPAN * PULSE_SPS + i] * ((i == -PULSE_SPS / 2 || i == PULSE_SPS / 2) ? 0.5f : 1.0f);
    avg /= PULSE_SPS;
    for (int i = 0; i < PULSE_LEN; i++) p[i] /= avg;
    s_pulse = p;
    return true;
}

/* Symbols go into a ring (one writer), samples come out (one reader). */
#define C4FM_RING 8192u

typedef struct {
    int8_t *ring;
    atomic_uint n;          /* symbols pushed */
    int64_t k;              /* next 25 kHz sample */
} c4fm_t;

static void c4fm_push(c4fm_t *c, const int8_t *s, int m)
{
    const unsigned n = atomic_load(&c->n);
    for (int i = 0; i < m; i++) c->ring[(n + (unsigned)i) % C4FM_RING] = s[i];
    atomic_store(&c->n, n + (unsigned)m);
}

/* Symbols pushed and not yet on the air. */
static unsigned c4fm_backlog(const c4fm_t *c)
{
    const int64_t b = (int64_t)atomic_load(&c->n) - c->k * SYM_RATE / OUT_RATE;
    return b > 0 ? (unsigned)b : 0;
}

/* Up to max samples of what has been pushed. Without flush it stops
   PULSE_SPAN symbols short of the newest (their pulses need what follows);
   with flush it plays everything out, tails included, then returns 0. */
static size_t c4fm_render(c4fm_t *c, int16_t *out, size_t max, bool flush)
{
    const float scale = 600.0f / DEV_HZ * 32767.0f;
    const int64_t n = atomic_load(&c->n);
    size_t m = 0;
    while (m < max) {
        const int64_t q = c->k * SYM_RATE / OUT_RATE, r = c->k * SYM_RATE % OUT_RATE;
        const int64_t centre = q - (r * 2 < OUT_RATE ? 1 : 0);        /* floor(q + r/rate - 0.5) */
        const float v = (float)(q - centre) + (float)r / OUT_RATE - 0.5f;  /* from centre's peak */
        if (!flush && centre + PULSE_SPAN >= n) break;
        if (flush && centre - PULSE_SPAN > n) break;
        float acc = 0;
        for (int d = -PULSE_SPAN; d <= PULSE_SPAN; d++) {
            const int64_t s = centre + d;
            if (s < 0 || s >= n) continue;
            const int i = (int)lrintf((v - d) * PULSE_SPS) + PULSE_SPAN * PULSE_SPS;
            if (i >= 0 && i < PULSE_LEN) acc += c->ring[(unsigned)s % C4FM_RING] * s_pulse[i];
        }
        float o = acc * scale;
        if (o > 32767.0f) o = 32767.0f;
        if (o < -32767.0f) o = -32767.0f;
        out[m++] = (int16_t)o;
        c->k++;
    }
    return m;
}

/* ---- radio A: FM capture at 25 kHz --------------------------------------- */

typedef struct {
    void *dm;
    float *hz;
    unsigned cap;
    atomic_uint n, resets;
    atomic_bool armed;
    float fr[80];
} cap_t;

static void cap_consume(void *ctx, const uint8_t *data, size_t bytes, bool spare)
{
    (void)spare;
    cap_t *c = ctx;
    if (!data) { atomic_fetch_add(&c->resets, 1); return; }
    const int16_t *iq = (const int16_t *)data;
    size_t pairs = bytes / 4;
    while (pairs) {
        const size_t take = pairs > 375 ? 375 : pairs;
        const size_t m = lrb_fmdemod_feed(c->dm, iq, take, c->fr, NULL);
        iq += 2 * take; pairs -= take;
        if (!atomic_load(&c->armed)) continue;
        unsigned n = atomic_load(&c->n);
        for (size_t i = 0; i < m && n < c->cap; i++) c->hz[n++] = c->fr[i];
        atomic_store(&c->n, n);
    }
}

/* ---- radio A: the receive half of C4FM, and the check -------------------- */

/* Integrate-and-dump over one symbol around sample time t (cumulative sum C). */
static float ind(const float *C, unsigned n, double t)
{
    const float h = (float)OUT_RATE / SYM_RATE / 2;     /* float: the P4 has no double FPU */
    const float a = (float)t - h, b = (float)t + h;
    if (a < 0 || b >= (float)(n - 1)) return 0;
    const unsigned ia = (unsigned)a, ib = (unsigned)b;
    const float ca = C[ia] + (C[ia + 1] - C[ia]) * (a - (float)ia);
    const float cb = C[ib] + (C[ib + 1] - C[ib]) * (b - (float)ib);
    return (cb - ca) / (2 * h);
}

typedef struct {
    const int8_t *d;     /* received dibits of one frame, from its sync */
    int pos, status_count;
} rd_t;

static int rd_data(rd_t *r)
{
    if (r->status_count == 35) { r->pos++; r->status_count = 1; }
    else r->status_count++;
    return r->d[r->pos++];
}

static void rd_bits(rd_t *r, char *b, int nbits)
{
    for (int i = 0; i < nbits; i += 2) { const int d = rd_data(r); b[i] = (char)(d >> 1 & 1); b[i + 1] = (char)(d & 1); }
}

/* One IMBE frame through mbelib's FEC: the 88 bits, and the bits it fixed. */
static int rd_imbe(rd_t *r, uint8_t out[IMBE_BYTES])
{
    char fr[8][23], d88[88];
    for (int j = 0; j < 72; j++) {
        const int d = rd_data(r);
        fr[iW[j]][iX[j]] = (char)(d >> 1 & 1);
        fr[iY[j]][iZ[j]] = (char)(d & 1);
    }
    int fixed = mbe_eccImbe7200x4400C0(fr);
    mbe_demodulateImbe7200x4400Data(fr);
    fixed += mbe_eccImbe7200x4400Data(fr, d88);
    memset(out, 0, IMBE_BYTES);
    for (int b = 0; b < 88; b++) if (d88[b] & 1) out[b >> 3] |= (uint8_t)(0x80 >> (b & 7));
    return fixed;
}

static void rd_hamm(rd_t *r, char w[6], int *bad)
{
    char p[4];
    rd_bits(r, w, 6);
    rd_bits(r, p, 4);
    if (check_and_fix_hamming_10_6_3(w, p) == 2) (*bad)++;
}

static uint32_t get_bits(char (*words)[6], int first_word, int bit, int n)
{
    uint32_t v = 0;
    for (int i = 0; i < n; i++, bit++) v = v << 1 | (uint32_t)words[first_word - bit / 6][bit % 6];
    return v;
}

typedef struct {
    int frames, nid_ok, hdu, ldu1, ldu2, tdu;
    unsigned sym_total, sym_err;
    int imbe_got, imbe_exact, imbe_fixed_bits;
    int lc_ok, lc_match, ess_ok, ess_clear;
    float dev3, dc_hz, ppm;
    int nac, tg;              /* listen: what the call carried */
    unsigned long src;
    int false_syncs, lc_other;
} result_t;

static int slice(float x)
{
    /* level in symbol units -> dibit: +3 1, +1 0, -1 2, -3 3 */
    if (x >= 2) return 1;
    if (x >= 0) return 0;
    if (x >= -2) return 2;
    return 3;
}

/* sent: the call's symbols and IMBE frames; got: frames A recovered, by
   index into sent's frame list (order of the call), for the WAV.
   With sent NULL (listen) nothing is known in advance: frames go into got in
   the order heard, and each LDU whose NID and LC/ESS decode is re-encoded
   from what was decoded and compared with what was received, which counts
   the raw symbol errors of any transmitter built like B. */
#define MAX_SYNCS 128
static void check(const float *hz, unsigned n, const int8_t *sent, int n_sent, const int *frame_at, int n_frames,
                  const uint8_t (*imbe_sent)[IMBE_BYTES], const p25id_t *id, uint8_t (*imbe_got)[IMBE_BYTES],
                  bool *got_ok, int got_cap, result_t *res)
{
    memset(res, 0, sizeof *res);
    res->nac = res->tg = -1;
    float *C = ls_mem_plain(heap_caps_malloc((n + 1) * sizeof(float), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    int8_t *dib = heap_caps_malloc(900, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    int8_t *ref = heap_caps_malloc(900, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    double *st = ls_mem_plain(heap_caps_malloc(MAX_SYNCS * sizeof(double), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!C || !dib || !ref || !st) { heap_caps_free(C); heap_caps_free(dib); heap_caps_free(ref); heap_caps_free(st); return; }
    C[0] = 0;
    for (unsigned i = 0; i < n; i++) C[i + 1] = C[i] + hz[i];
    const double sps = (double)OUT_RATE / SYM_RATE;
    int8_t sync[24];
    for (int i = 0; i < 24; i++) sync[i] = SYNC[i] == '1' ? 3 : -3;
    /* pass 1: every frame sync, hunted a sample at a time, then refined to a
       quarter sample */
    int ns = 0;
    for (double t = sps; t + 80 * sps < n && ns < MAX_SYNCS; t += 1.0) {
        float acc = 0, e = 0;
        for (int i = 0; i < 24; i++) { const float z = ind(C, n, t + i * sps); acc += sync[i] * z; e += z * z; }
        if (acc < 0.7f * 3.0f * sqrtf(24.0f * e) || acc < 24 * 3 * 300.0f) continue;
        double bt = t;          /* the local best within a symbol */
        float best = acc;
        for (double u = t - 1.0; u < t + sps; u += 0.25) {
            float a2 = 0;
            for (int i = 0; i < 24; i++) a2 += sync[i] * ind(C, n, u + i * sps);
            if (a2 > best) { best = a2; bt = u; }
        }
        st[ns++] = bt;
        t = bt + 60 * sps;      /* a TDU, the shortest frame, is 72 symbols */
    }
    /* pass 2: each frame, with its symbol spacing taken from the next sync:
       the clock recovery a receiver does, so a transmitter's clock error
       shows up as ppm instead of as symbol errors at the end of a frame */
    float dev_sum = 0, ppm_sum = 0;
    int dev_n = 0, ppm_n = 0;
    double sp = sps;
    for (int si = 0; si < ns; si++) {
        const double bt = st[si];
        if (si + 1 < ns) {
            const double nsym = round((st[si + 1] - bt) / sps);
            if (nsym >= 70) { sp = (st[si + 1] - bt) / nsym; ppm_sum += (float)((sp / sps - 1) * 1e6); ppm_n++; }
        }
        /* levels from the sync: z = g * 600 * s + dc */
        float sz = 0, ss = 0, szs = 0;
        for (int i = 0; i < 24; i++) { const float z = ind(C, n, bt + i * sp); sz += z; ss += sync[i]; szs += z * sync[i]; }
        const float g600 = (szs - sz * ss / 24) / (24 * 9 - ss * ss / 24);   /* Hz per symbol unit */
        const float dc = (sz - g600 * ss) / 24;
        dev_sum += 3 * g600; dev_n++;
        res->dc_hz = dc;
        memset(dib, 0, 900);
        for (int i = 0; i < 864 && bt + i * sp < n - sps; i++) dib[i] = (int8_t)slice((ind(C, n, bt + i * sp) - dc) / g600);
        res->frames++;
        /* NID as dsd_frame.c gathers it */
        char bch[63];
        int k = 0;
        for (int i = 24; i < 35; i++) { bch[k++] = dib[i] >> 1 & 1; bch[k++] = dib[i] & 1; }
        for (int i = 36; i < 56; i++) { bch[k++] = dib[i] >> 1 & 1; bch[k++] = dib[i] & 1; }
        bch[k] = dib[56] >> 1 & 1;
        int nac = 0, fixed = 0;
        char duid[3] = { 0 };
        const int ok = check_NID_ec(bch, &nac, duid, (unsigned char)(dib[56] & 1), &fixed);
        if (ok) { res->nid_ok++; res->nac = nac; }
        static const int8_t LV[4] = { 1, 3, -1, -3 };
        int best_f = -1;
        if (sent) {
            /* which sent frame: the start whose symbols match best */
            unsigned best_err = ~0u;
            float best_rate = 2;
            for (int f = 0; f < n_frames; f++) {
                const int len = (f + 1 < n_frames ? frame_at[f + 1] : n_sent) - frame_at[f];
                unsigned err = 0;
                int cmp = 0;
                for (int i = 0; i < len && i < 864; i++, cmp++) err += LV[dib[i]] != sent[frame_at[f] + i];
                const float rate = cmp ? (float)err / cmp : 2;
                if (rate < best_rate) { best_rate = rate; best_err = err; best_f = f; }
            }
            if (best_f < 0) continue;
            /* a sync-shaped stretch that is no frame (B unkeying, noise): a
               receiver drops it on the NID, so does the count */
            if (!ok && best_rate > 0.2f) { res->frames--; res->false_syncs++; continue; }
            const int len = (best_f + 1 < n_frames ? frame_at[best_f + 1] : n_sent) - frame_at[best_f];
            res->sym_total += (unsigned)(len < 864 ? len : 864);
            res->sym_err += best_err;
        } else if (!ok) { res->frames--; res->false_syncs++; continue; }
        const int du = (duid[0] - '0') << 2 | (duid[1] - '0');
        rd_t r = { dib, 57, 21 };
        if (du == DUID_HDU) res->hdu++;
        else if (du == DUID_TDU) res->tdu++;
        else if (du == DUID_LDU1 || du == DUID_LDU2) {
            const bool one = du == DUID_LDU1;
            if (one) res->ldu1++; else res->ldu2++;
            /* the frame's IMBE frames are sent[(ldu index) * 9 ..] */
            int ldu_idx = 0;
            for (int f = 0; f < best_f; f++) ldu_idx += frame_at[f + 1] - frame_at[f] == 864;
            char d[16][6], p[12][6];
            int hbad = 0;
            uint8_t fr9[9][IMBE_BYTES];
            for (int v = 0; v < 9; v++) {
                uint8_t *fr88 = fr9[v];
                res->imbe_fixed_bits += rd_imbe(&r, fr88);
                const int gi = sent ? ldu_idx * 9 + v : res->imbe_got;
                res->imbe_got++;
                if (sent && !memcmp(fr88, imbe_sent[gi], IMBE_BYTES)) res->imbe_exact++;
                if (imbe_got && gi < got_cap) { memcpy(imbe_got[gi], fr88, IMBE_BYTES); got_ok[gi] = true; }
                if (v == 1) for (int i = one ? 11 : 15; i >= (one ? 8 : 12); i--) rd_hamm(&r, d[i], &hbad);
                if (v == 2) for (int i = one ? 7 : 11; i >= (one ? 4 : 8); i--) rd_hamm(&r, d[i], &hbad);
                if (v == 3) for (int i = one ? 3 : 7; i >= (one ? 0 : 4); i--) rd_hamm(&r, d[i], &hbad);
                if (v == 4) for (int i = one ? 11 : 3; i >= (one ? 8 : 0); i--) rd_hamm(&r, one ? p[i] : d[i], &hbad);
                if (v == 5) for (int i = 7; i >= 4; i--) rd_hamm(&r, p[i], &hbad);
                if (v == 6) for (int i = 3; i >= 0; i--) rd_hamm(&r, p[i], &hbad);
                if (v == 7) for (int i = 0; i < 16; i++) (void)rd_data(&r);    /* LSD */
            }
            bool fields_ok = false;
            uint32_t ftg = 0, fsrc = 0;
            if (one) {
                if (!check_and_fix_reedsolomon_24_12_13((char *)d, (char *)p)) {
                    res->lc_ok++;
                    /* LCF 0 group voice, MFID 0, no options: the LC B sends */
                    fields_ok = get_bits(d, 11, 0, 16) == 0 && get_bits(d, 11, 16, 16) == 0;
                    ftg = get_bits(d, 11, 32, 16);
                    fsrc = get_bits(d, 11, 48, 24);
                    /* the call's talkgroup and source: the first LC heard (a
                       stretch of dead carrier decodes as a valid all-zero LC) */
                    if (res->tg < 0) { res->tg = (int)ftg; res->src = fsrc; }
                    else if (ftg != (uint32_t)res->tg || fsrc != res->src) res->lc_other++;
                    if (id && ftg == id->tg && fsrc == id->src) res->lc_match++;
                }
            } else if (!check_and_fix_reedsolomon_24_16_9((char *)d, (char *)p)) {
                res->ess_ok++;
                if (get_bits(d, 15, 72, 8) == 0x80) res->ess_clear++;
                fields_ok = get_bits(d, 15, 72, 8) == 0x80 && !get_bits(d, 15, 80, 16);
                for (int b = 0; b < 72 && fields_ok; b++) fields_ok = !get_bits(d, 15, b, 1);
            }
            if (!sent && fields_ok) {
                /* re-encode what was decoded, compare with what was received */
                const p25id_t rid = { (uint16_t)nac, (uint16_t)ftg, fsrc };
                emit_t e2 = { ref, 0, 900, 21 };
                if (one) ldu1(&e2, &rid, (const uint8_t (*)[IMBE_BYTES])fr9);
                else ldu2(&e2, &rid, (const uint8_t (*)[IMBE_BYTES])fr9);
                unsigned err = 0;
                for (int i = 0; i < 864; i++) err += LV[dib[i]] != ref[i];
                res->sym_total += 864;
                res->sym_err += err;
            }
        }
    }
    if (dev_n) res->dev3 = dev_sum / dev_n;
    if (ppm_n) res->ppm = ppm_sum / ppm_n;
    heap_caps_free(C);
    heap_caps_free(dib);
    heap_caps_free(ref);
    heap_caps_free(st);
}

/* ---- vocoder work on a big stack ---------------------------------------- */

/* OP25's pitch estimator alone overflows the console task's stack. The
   vocoder runs in a short task with a 32 KB stack in PSRAM (it touches no
   flash, so a PSRAM stack is safe). */
typedef struct {
    void *enc;
    int16_t *pcm;
    uint8_t (*imbe)[IMBE_BYTES];
    const bool *have;          /* decode: which frames to decode; NULL: encode */
    int n;
    double ms;
    TaskHandle_t waiter;
} voc_job_t;

static void voc_task(void *arg)
{
    voc_job_t *j = arg;
    const int64_t t0 = esp_timer_get_time();
    for (int f = 0; f < j->n; f++) {
        if (!j->have) imbe_shim_encode_88(j->enc, j->pcm + f * 160, j->imbe[f]);
        else if (j->have[f]) imbe_shim_decode_88_with(j->enc, j->imbe[f], j->pcm + f * 160);
        else memset(j->pcm + f * 160, 0, 160 * sizeof(int16_t));
    }
    j->ms = (esp_timer_get_time() - t0) / 1000.0;
    xTaskNotifyGive(j->waiter);
    vTaskSuspend(NULL);
}

static bool voc_run(voc_job_t *j)
{
    TaskHandle_t h = NULL;
    j->waiter = xTaskGetCurrentTaskHandle();
    if (xTaskCreatePinnedToCoreWithCaps(voc_task, "p25voc", 32768, j, 5, &h, 1,
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) return false;
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    vTaskDeleteWithCaps(h);
    return true;
}

/* ---- the test ------------------------------------------------------------ */

static int16_t *s_sp;              /* speech capture for the call, 8 kHz */
static atomic_uint s_sp_n;
static unsigned s_sp_cap;
static int32_t s_sp_x1, s_sp_x2;
static bool s_sp_odd;

static void sp_tap(const int16_t *pcm, int n)
{
    unsigned k = atomic_load(&s_sp_n);
    for (int i = 0; i < n && k < s_sp_cap; i++) {
        const int32_t x = pcm[i];
        if (s_sp_odd) s_sp[k++] = (int16_t)((s_sp_x2 + 2 * s_sp_x1 + x) / 4);
        s_sp_x2 = s_sp_x1; s_sp_x1 = x;
        s_sp_odd = !s_sp_odd;
    }
    atomic_store(&s_sp_n, k);
}

static void b64_line(unsigned idx, const uint8_t *p, size_t n)
{
    static const char t[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    char out[84];
    size_t k = 0;
    for (size_t i = 0; i < n; i += 3) {
        const uint32_t v = (uint32_t)p[i] << 16 | (i + 1 < n ? (uint32_t)p[i + 1] << 8 : 0) | (i + 2 < n ? p[i + 2] : 0);
        out[k++] = t[v >> 18 & 63];
        out[k++] = t[v >> 12 & 63];
        out[k++] = i + 1 < n ? t[v >> 6 & 63] : '=';
        out[k++] = i + 2 < n ? t[v & 63] : '=';
    }
    out[k] = 0;
    printf("B64 %u %s\n", idx, out);
}

static int cmd_test(uint32_t hz, float secs, const char *say, int dbm, const p25id_t *id, bool wav)
{
    if (secs < 0.5f) secs = 0.5f;
    if (secs > 12) secs = 12;
    int pairs = (int)ceilf(secs / 0.36f);
    const int n_imbe = pairs * 18;
    const unsigned n_pcm = (unsigned)n_imbe * 160;
    int rc = 1;
    int16_t *pcm = ls_mem_plain(heap_caps_calloc(n_pcm, sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    uint8_t (*imbe_s)[IMBE_BYTES] = heap_caps_calloc((size_t)n_imbe, IMBE_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    uint8_t (*imbe_r)[IMBE_BYTES] = heap_caps_calloc((size_t)n_imbe, IMBE_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    bool *got = heap_caps_calloc((size_t)n_imbe, 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    const int max_sym = 396 + pairs * 2 * 864 + 72;
    int8_t *sym = heap_caps_malloc((size_t)max_sym, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    int *frame_at = ls_mem_plain(heap_caps_malloc(sizeof(int) * (size_t)(pairs * 2 + 2), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    cap_t *c = heap_caps_calloc(1, sizeof(*c), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    int8_t *ring = heap_caps_malloc(C4FM_RING, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    void *enc = imbe_shim_encoder_new();
    if (!pcm || !imbe_s || !imbe_r || !got || !sym || !frame_at || !c || !ring || !enc || !build_pulse()) {
        printf("lrb p25 test: out of memory\n");
        goto done;
    }
    /* the audio: what the speech engine says, or a 300 Hz -> 2.4 kHz glide */
    if (say && *say && speech_available()) {
        s_sp = pcm; s_sp_cap = n_pcm; atomic_store(&s_sp_n, 0); s_sp_odd = false; s_sp_x1 = s_sp_x2 = 0;
        speech_set_tap(sp_tap);
        (void)speech_say(say);
        unsigned last = 0;
        int64_t still = esp_timer_get_time();
        while (esp_timer_get_time() - still < 600000 && atomic_load(&s_sp_n) < n_pcm) {
            vTaskDelay(pdMS_TO_TICKS(50));
            const unsigned now = atomic_load(&s_sp_n);
            if (now != last) { last = now; still = esp_timer_get_time(); }
        }
        speech_set_tap(NULL);
        speech_cancel();
        printf("lrb p25 test: speech %.2f s of the %.2f s call\n", atomic_load(&s_sp_n) / 8000.0, n_pcm / 8000.0);
    } else {
        double ph = 0;
        for (unsigned i = 0; i < n_pcm; i++) {
            const double f = 300.0 + 2100.0 * i / n_pcm;
            ph += 2 * M_PI * f / 8000.0;
            pcm[i] = (int16_t)(9000 * sin(ph));
        }
    }
    voc_job_t job = { enc, pcm, imbe_s, NULL, n_imbe, 0, NULL };
    if (!voc_run(&job)) { printf("lrb p25 test: no memory for the vocoder task\n"); goto done; }
    const double enc_ms = job.ms / n_imbe;
    emit_t e = { sym, 0, max_sym, 21 };
    int nf = 0;
    frame_at[nf++] = e.n; hdu(&e, id);
    for (int pr = 0; pr < pairs; pr++) {
        frame_at[nf++] = e.n; ldu1(&e, id, imbe_s + pr * 18);
        frame_at[nf++] = e.n; ldu2(&e, id, imbe_s + pr * 18 + 9);
    }
    frame_at[nf++] = e.n; tdu(&e, id);
    printf("lrb p25 test: %d IMBE frames (encoder %.2f ms a frame), %d frames, %d symbols, %.2f s on air, "
           "NAC %03X TG %u SRC %lu, %.4f MHz %d dBm\n",
           n_imbe, enc_ms, nf, e.n, e.n / (double)SYM_RATE, id->nac, id->tg, (unsigned long)id->src, hz / 1e6, dbm);

    /* A listens 10 kHz under B on the narrow route */
    c->cap = (unsigned)((e.n / (double)SYM_RATE + 1.0) * OUT_RATE);
    c->hz = heap_caps_malloc(c->cap * sizeof(float), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    c->dm = lrb_fmdemod_new(OFF_HZ);
    if (!c->hz || !c->dm) { printf("lrb p25 test: out of memory\n"); goto done; }
    bool held = ls_mesh_radio_hold_bg(true);
    for (int i = 0; i < 100 && !held; i++) { vTaskDelay(pdMS_TO_TICKS(10)); held = ls_mesh_radio_hold_bg(true); }
    if (!held) { ls_mesh_radio_hold_bg(false); printf("lrb p25 test: mesh holds radio A\n"); goto done; }
    const bool chip_was = lr_wf_wide_chip_on();
    lr_wf_set_wide_chip(false);
    if (lr_wf_start_consumer(hz - OFF_HZ, cap_consume, c) != ESP_OK) printf("lrb p25 test: radio A capture did not start\n");
    else {
        vTaskDelay(pdMS_TO_TICKS(300));
        const unsigned r0 = atomic_load(&c->resets);
        atomic_store(&c->armed, true);
        vTaskDelay(pdMS_TO_TICKS(100));
        if (lrb_fmtx_open(hz, dbm, DEV_HZ, 0) != 0) printf("lrb p25 test: B did not key\n");
        else {
            c4fm_t m = { ring, 0, 0 };
            int16_t out[512];
            int pushed = 0;
            bool more = true;
            while (more) {
                while (pushed < e.n && c4fm_backlog(&m) < 4000) {
                    const int k = e.n - pushed < 512 ? e.n - pushed : 512;
                    c4fm_push(&m, sym + pushed, k);
                    pushed += k;
                }
                const bool flush = pushed == e.n;
                while (lrb_fmtx_queued() + 512 < FM_RING) {
                    const size_t w = c4fm_render(&m, out, 512, flush);
                    if (!w) { more = !flush; break; }
                    (void)lrb_fmtx_write(out, w);
                }
                vTaskDelay(pdMS_TO_TICKS(5));
            }
            while (lrb_fmtx_queued()) vTaskDelay(pdMS_TO_TICKS(5));
            vTaskDelay(pdMS_TO_TICKS(20));
            lrb_fmtx_close();
        }
        const unsigned under = lrb_fmtx_underruns(), lost = lrb_fmtx_lost_ticks();   /* since B keyed */
        const int64_t end = esp_timer_get_time() + 300000;
        while (esp_timer_get_time() < end && atomic_load(&c->n) < c->cap) vTaskDelay(pdMS_TO_TICKS(10));
        atomic_store(&c->armed, false);
        lr_wf_stats st;
        lr_wf_stop_if_stats(cap_consume, c, &st);
        printf("lrb p25 test: A captured %.2f s, stream restarts %u, B underruns %u, B lost ticks %u (caught up)\n",
               atomic_load(&c->n) / (double)OUT_RATE, atomic_load(&c->resets) - r0, under, lost);
        if (atomic_load(&c->n) < c->cap * 9 / 10) {
            /* A short capture: why A's stream ended */
            lr_wf_wide_status w;
            lr_wf_wide_get(&w);
            printf("lrb p25 test: A's stream: %s, gaps %lu, lost pairs %lu; %u FIFO full, %u overflows; worst at %u us: "
                   "drain gap %u, wake late %u, drain %u, peak FIFO %u, read %u, busy %u us\n",
                   esp_err_to_name(st.error), (unsigned long)st.gaps, (unsigned long)st.lost_pairs,
                   (unsigned)w.fifo_full, (unsigned)w.fifo_overflows, (unsigned)w.bad_at_us, (unsigned)w.bad_drain_gap_us,
                   (unsigned)w.bad_wake_late_us, (unsigned)w.bad_drain_us, (unsigned)w.bad_peak_fifo,
                   (unsigned)w.bad_read_us, (unsigned)w.bad_busy_us);
        }
        result_t res;
        check(c->hz, atomic_load(&c->n), sym, e.n, frame_at, nf, (const uint8_t (*)[IMBE_BYTES])imbe_s, id,
              imbe_r, got, n_imbe, &res);
        printf("lrb p25 test: A found %d of %d frames (HDU %d LDU1 %d LDU2 %d TDU %d), NID ok %d, %d false syncs dropped on the NID\n", res.frames, nf,
               res.hdu, res.ldu1, res.ldu2, res.tdu, res.nid_ok, res.false_syncs);
        printf("lrb p25 test: raw symbol errors %u of %u (%.2e), IMBE %d of %d exact after FEC (%d bits fixed), "
               "LC ok %d (TG/SRC match %d), ESS ok %d (clear %d)\n",
               res.sym_err, res.sym_total, res.sym_total ? (double)res.sym_err / res.sym_total : 1.0,
               res.imbe_exact, n_imbe, res.imbe_fixed_bits, res.lc_ok, res.lc_match, res.ess_ok, res.ess_clear);
        printf("lrb p25 test: +3 deviation %.0f Hz (nominal 1800), carrier %+.0f Hz, B symbol clock %+.1f ppm vs A\n",
               (double)res.dev3, (double)res.dc_hz, (double)res.ppm);
        if (wav) {
            /* what a receiver would play: the production IMBE decoder on A's frames */
            int16_t *pcm_r = pcm;   /* reuse */
            void *dec = imbe_shim_encoder_new();
            voc_job_t dj = { dec, pcm_r, imbe_r, got, n_imbe, 0, NULL };
            if (!dec || !voc_run(&dj)) memset(pcm_r, 0, n_pcm * sizeof(int16_t));
            imbe_shim_encoder_free(dec);
            printf("REC8K begin %u\n", n_pcm);
            const uint8_t *b = (const uint8_t *)pcm_r;
            for (unsigned off = 0, idx = 0; off < n_pcm * 2; off += 57, idx++)
                b64_line(idx, b + off, n_pcm * 2 - off < 57 ? n_pcm * 2 - off : 57);
            printf("REC8K end\n");
        }
        rc = 0;
    }
    lr_wf_set_wide_chip(chip_was);
    ls_mesh_radio_hold_bg(false);
done:
    if (c) { heap_caps_free(c->dm); heap_caps_free(c->hz); }
    heap_caps_free(c);
    imbe_shim_encoder_free(enc);
    heap_caps_free(pcm);
    heap_caps_free(imbe_s);
    heap_caps_free(imbe_r);
    heap_caps_free(got);
    heap_caps_free(sym);
    heap_caps_free(ring);
    heap_caps_free(frame_at);
    return rc;
}

/* ---- top: who had the CPU over a window (FreeRTOS run-time stats) -------- */

/* Named tasks only, by handle and vTaskGetInfo without the stack scan:
   uxTaskGetSystemState scans every stack with the scheduler locked, which
   stalled radio A's stream task until its capture gave up. */
static const char *const TOP_NAMES[] = { "IDLE0", "IDLE1", "wf_iq_rx", "wf_iq", "p25s", "lrb_voice", "speech",
                                         "console_repl", "meshcore", "ls_mesh", "ble_link", "tiT", "settings" };
#define TOP_N (sizeof TOP_NAMES / sizeof TOP_NAMES[0])
typedef struct { TaskHandle_t h[TOP_N]; uint32_t run[TOP_N]; int core[TOP_N]; unsigned prio[TOP_N]; int64_t us; } snap_t;

static void top_snap(snap_t *s)
{
    s->us = esp_timer_get_time();
    for (unsigned i = 0; i < TOP_N; i++) {
        TaskHandle_t h = i < 2 ? xTaskGetIdleTaskHandleForCore((BaseType_t)i) : xTaskGetHandle(TOP_NAMES[i]);
        s->h[i] = h;
        if (!h) continue;
        TaskStatus_t info;
        vTaskGetInfo(h, &info, pdFALSE, eInvalid);
        s->run[i] = info.ulRunTimeCounter;
        s->core[i] = (int)info.xCoreID;
        s->prio[i] = (unsigned)info.uxCurrentPriority;
    }
}

/* Each task's share of one core between the snapshots (interrupt time is
   charged to whatever task it interrupted). */
static void top_print(const snap_t *a, const snap_t *b)
{
    const int64_t span = b->us - a->us;
    if (span <= 0) return;
    printf("lrb top: %.2f s, share of one core:\n", span / 1e6);
    for (unsigned i = 0; i < TOP_N; i++) {
        if (!b->h[i] || a->h[i] != b->h[i]) continue;
        const float pct = (float)(b->run[i] - a->run[i]) * 100.0f / (float)span;
        if (pct < 1.0f) continue;
        const int core = b->core[i];
        printf("  %-13s core %-3s prio %2u  %5.1f%%\n", TOP_NAMES[i], core > 1 ? "any" : core ? "1" : "0", b->prio[i],
               (double)pct);
    }
}

/* ---- listen: radio A as a P25 receiver ------------------------------------
   Captures on the narrow route, then decodes what it heard with the same
   receive half as the test, knowing nothing in advance: NAC, talkgroup,
   source, every IMBE frame through FEC, raw symbol errors by re-encoding,
   and with `wav` the call as a receiver would play it. Made for the live
   gateway (`lrb voice start <MHz> speech p25tx`), with `say` to start one. */
static int cmd_listen(uint32_t hz, float secs, bool wav, bool top, const char *say)
{
    static snap_t t0, t1;          /* off the console stack */
    if (secs < 1) secs = 1;
    if (secs > 12) secs = 12;
    const int cap_imbe = (int)(secs / 0.02f) + 18;
    int rc = 1;
    int16_t *pcm = NULL;
    cap_t *c = heap_caps_calloc(1, sizeof(*c), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    uint8_t (*imbe_r)[IMBE_BYTES] = heap_caps_calloc((size_t)cap_imbe, IMBE_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    bool *got = heap_caps_calloc((size_t)cap_imbe, 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!c || !imbe_r || !got) { printf("lrb p25 listen: out of memory\n"); goto done; }
    c->cap = (unsigned)(secs * OUT_RATE);
    c->hz = heap_caps_malloc(c->cap * sizeof(float), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    c->dm = lrb_fmdemod_new(OFF_HZ);
    if (!c->hz || !c->dm) { printf("lrb p25 listen: out of memory\n"); goto done; }
    bool held = ls_mesh_radio_hold_bg(true);
    for (int i = 0; i < 100 && !held; i++) { vTaskDelay(pdMS_TO_TICKS(10)); held = ls_mesh_radio_hold_bg(true); }
    if (!held) { ls_mesh_radio_hold_bg(false); printf("lrb p25 listen: mesh holds radio A\n"); goto done; }
    const bool chip_was = lr_wf_wide_chip_on();
    lr_wf_set_wide_chip(false);
    if (lr_wf_start_consumer(hz - OFF_HZ, cap_consume, c) != ESP_OK) printf("lrb p25 listen: radio A capture did not start\n");
    else {
        vTaskDelay(pdMS_TO_TICKS(300));
        const unsigned r0 = atomic_load(&c->resets);
        atomic_store(&c->armed, true);
        if (say && *say) printf("lrb p25 listen: say -> %s\n", speech_say_async(say) == SPEECH_SPOKEN ? "queued" : "refused");
        if (top) { vTaskDelay(pdMS_TO_TICKS(1500)); top_snap(&t0); }     /* once B is talking */
        const int64_t end = esp_timer_get_time() + (int64_t)(secs * 1e6f) + 1000000;
        while (esp_timer_get_time() < end && atomic_load(&c->n) < c->cap) vTaskDelay(pdMS_TO_TICKS(20));
        if (top) top_snap(&t1);
        atomic_store(&c->armed, false);
        lr_wf_stats st;
        lr_wf_stop_if_stats(cap_consume, c, &st);
        if (top) top_print(&t0, &t1);
        const unsigned n = atomic_load(&c->n);
        /* decode once the gateway's call is over: the analysis and the
           encoder would share the CPU */
        for (int i = 0; i < 300 && lrb_voice_busy(); i++) vTaskDelay(pdMS_TO_TICKS(100));
        result_t res;
        check(c->hz, n, NULL, 0, NULL, 0, NULL, NULL, imbe_r, got, cap_imbe, &res);
        printf("lrb p25 listen: %.4f MHz, A captured %.2f s (stream restarts %u): %d frames (HDU %d LDU1 %d LDU2 %d "
               "TDU %d), NID ok %d, %d dropped on the NID\n", hz / 1e6, n / (double)OUT_RATE, atomic_load(&c->resets) - r0, res.frames,
               res.hdu, res.ldu1, res.ldu2, res.tdu, res.nid_ok, res.false_syncs);
        if (res.frames) {
            printf("lrb p25 listen: NAC %03X TG %d SRC %lu, IMBE %d frames (%d bits fixed by FEC), LC ok %d (%d other TG/SRC), ESS ok %d "
                   "(clear %d)\n", res.nac < 0 ? 0 : res.nac, res.tg, res.src, res.imbe_got, res.imbe_fixed_bits,
                   res.lc_ok, res.lc_other, res.ess_ok, res.ess_clear);
            printf("lrb p25 listen: raw symbol errors by re-encoding %u of %u (%.2e), +3 deviation %.0f Hz, carrier "
                   "%+.0f Hz, symbol clock %+.1f ppm vs A\n", res.sym_err, res.sym_total,
                   res.sym_total ? (double)res.sym_err / res.sym_total : 0.0, (double)res.dev3, (double)res.dc_hz,
                   (double)res.ppm);
        }
        const int nf = res.imbe_got < cap_imbe ? res.imbe_got : cap_imbe;
        if (wav && nf) {
            const unsigned n_pcm = (unsigned)nf * 160;
            pcm = ls_mem_plain(heap_caps_malloc(n_pcm * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
            void *dec = imbe_shim_encoder_new();
            voc_job_t dj = { dec, pcm, imbe_r, got, nf, 0, NULL };
            if (pcm && dec && voc_run(&dj)) {
                printf("REC8K begin %u\n", n_pcm);
                const uint8_t *b = (const uint8_t *)pcm;
                for (unsigned off = 0, idx = 0; off < n_pcm * 2; off += 57, idx++)
                    b64_line(idx, b + off, n_pcm * 2 - off < 57 ? n_pcm * 2 - off : 57);
                printf("REC8K end\n");
            }
            imbe_shim_encoder_free(dec);
        }
        rc = res.frames ? 0 : 1;
    }
    lr_wf_set_wide_chip(chip_was);
    ls_mesh_radio_hold_bg(false);
done:
    if (c) { heap_caps_free(c->dm); heap_caps_free(c->hz); }
    heap_caps_free(c);
    heap_caps_free(imbe_r);
    heap_caps_free(got);
    heap_caps_free(pcm);
    return rc;
}

/* ---- streaming: the voice gateway's P25 transmitter ----------------------
   lrb_voice hands in up to 180 ms of 8 kHz audio at a time; a worker with
   the vocoder's stack encodes it into an LDU1 or LDU2 and pushes the
   symbols into the modulator ring, which the gateway renders into
   lrb_fmtx. One gateway at a time; HDU, TDU and render come from the
   gateway task, and HDU/TDU only while the worker is idle. */
struct lrb_p25s {
    p25id_t id;
    void *enc;
    c4fm_t mod;
    int8_t *frame;
    int16_t pcm[1440];
    uint8_t imbe[9][IMBE_BYTES];
    bool second;                 /* LDU2 next */
    atomic_bool busy, quit, parked;
    TaskHandle_t worker;
    unsigned ldus, late, stack_free;
    uint32_t enc_us, enc_max_us;  /* integers: one float op in a task pins it to its core (IDF FPU rule) */
};

static void p25s_task(void *arg)
{
    lrb_p25s_t *s = arg;
    s->stack_free = ~0u;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        if (atomic_load(&s->quit)) break;
        const int64_t t0 = esp_timer_get_time();
        for (int f = 0; f < 9; f++) imbe_shim_encode_88(s->enc, s->pcm + f * 160, s->imbe[f]);
        emit_t e = { s->frame, 0, 900, 21 };
        if (s->second) ldu2(&e, &s->id, (const uint8_t (*)[IMBE_BYTES])s->imbe);
        else ldu1(&e, &s->id, (const uint8_t (*)[IMBE_BYTES])s->imbe);
        s->second = !s->second;
        if (s->ldus && c4fm_backlog(&s->mod) <= PULSE_SPAN + 1 && !lrb_fmtx_queued()) s->late++;   /* B ran dry */
        c4fm_push(&s->mod, s->frame, e.n);
        s->ldus++;
        s->enc_us = (uint32_t)(esp_timer_get_time() - t0);
        if (s->enc_us > s->enc_max_us) s->enc_max_us = s->enc_us;
        const unsigned fr = (unsigned)uxTaskGetStackHighWaterMark(NULL);
        if (fr < s->stack_free) s->stack_free = fr;
        atomic_store(&s->busy, false);
    }
    atomic_store(&s->parked, true);
    vTaskSuspend(NULL);
}

lrb_p25s_t *lrb_p25s_open(unsigned nac, unsigned tg, unsigned long src)
{
    if (!build_pulse()) return NULL;
    lrb_p25s_t *s = heap_caps_calloc(1, sizeof(*s), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s) return NULL;
    s->id.nac = (uint16_t)(nac & 0xFFF);
    s->id.tg = (uint16_t)tg;
    s->id.src = (uint32_t)(src & 0xFFFFFF);
    /* All in PSRAM: an 8 KB internal stack starved the SPI driver's DMA
       buffers and encoded no faster. The worker uses under 5 KB of stack.
       Either core: core 1 has B's 25 kHz interrupt, and while radio A
       captures, its stream task polls core 0 at top priority. */
    s->enc = imbe_shim_encoder_new();
    s->mod.ring = heap_caps_malloc(C4FM_RING, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s->frame = heap_caps_malloc(900, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (s->enc && s->mod.ring && s->frame &&
        xTaskCreatePinnedToCoreWithCaps(p25s_task, "p25s", 16384, s, 5, &s->worker, tskNO_AFFINITY,
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS)
        return s;
    imbe_shim_encoder_free(s->enc);
    heap_caps_free(s->mod.ring);
    heap_caps_free(s->frame);
    heap_caps_free(s);
    return NULL;
}

void lrb_p25s_close(lrb_p25s_t *s)
{
    if (!s) return;
    for (int i = 0; i < 100 && atomic_load(&s->busy); i++) vTaskDelay(pdMS_TO_TICKS(5));
    atomic_store(&s->quit, true);
    xTaskNotifyGive(s->worker);
    for (int i = 0; i < 100 && !atomic_load(&s->parked); i++) vTaskDelay(pdMS_TO_TICKS(5));
    if (!atomic_load(&s->parked)) { printf("lrb p25: encoder worker did not stop, leaking it\n"); return; }
    vTaskDeleteWithCaps(s->worker);
    imbe_shim_encoder_free(s->enc);
    heap_caps_free(s->mod.ring);
    heap_caps_free(s->frame);
    heap_caps_free(s);
}

bool lrb_p25s_busy(lrb_p25s_t *s) { return atomic_load(&s->busy); }

/* A new call: the modulator starts over with a header. */
void lrb_p25s_hdu(lrb_p25s_t *s)
{
    atomic_store(&s->mod.n, 0);
    s->mod.k = 0;
    s->second = false;
    emit_t e = { s->frame, 0, 900, 21 };
    hdu(&e, &s->id);
    c4fm_push(&s->mod, s->frame, e.n);
}

void lrb_p25s_tdu(lrb_p25s_t *s)
{
    emit_t e = { s->frame, 0, 900, 21 };
    tdu(&e, &s->id);
    c4fm_push(&s->mod, s->frame, e.n);
}

/* n samples (zero-padded to 180 ms) for the next LDU; false while busy. */
bool lrb_p25s_ldu(lrb_p25s_t *s, const int16_t *pcm, unsigned n)
{
    if (atomic_load(&s->busy)) return false;
    if (n > 1440) n = 1440;
    if (n) memcpy(s->pcm, pcm, n * sizeof(int16_t));
    memset(s->pcm + n, 0, (1440 - n) * sizeof(int16_t));
    atomic_store(&s->busy, true);
    xTaskNotifyGive(s->worker);
    return true;
}

unsigned lrb_p25s_backlog(lrb_p25s_t *s) { return c4fm_backlog(&s->mod); }

size_t lrb_p25s_render(lrb_p25s_t *s, int16_t *out, size_t max, bool flush)
{
    return c4fm_render(&s->mod, out, max, flush);
}

void lrb_p25s_stats(lrb_p25s_t *s, lrb_p25s_stats_t *o)
{
    o->ldus = s->ldus;
    o->late = s->late;
    o->stack_free = s->stack_free;
    o->enc_ms = s->enc_us / 1000.0f;
    o->enc_max = s->enc_max_us / 1000.0f;
}

int lrb_p25_command(int argc, char **argv)
{
    const char *sub = argc > 2 ? argv[2] : "";
    if (!strcmp(sub, "listen")) {
        uint32_t hz = 915010000u;
        float secs = 6.0f;
        bool wav = false, top = false;
        int np = 0;
        char say[160] = "";
        for (int i = 3; i < argc; i++) {
            if (!strcmp(argv[i], "say")) {
                for (int j = i + 1; j < argc; j++) { if (j > i + 1) strlcat(say, " ", sizeof say); strlcat(say, argv[j], sizeof say); }
                break;
            }
            if (!strcmp(argv[i], "wav")) { wav = true; continue; }
            if (!strcmp(argv[i], "top")) { top = true; continue; }
            if (np == 0) hz = (uint32_t)lrint(atof(argv[i]) * 1e6);
            else if (np == 1) secs = (float)atof(argv[i]);
            np++;
        }
        return cmd_listen(hz, secs, wav, top, say);
    }
    if (strcmp(sub, "test")) {
        printf("usage: lrb p25 test [MHz] [secs] [dbm N] [pa N] [nac X] [tg N] [src N] [wav] [say <text...>]\n"
               "       lrb p25 listen [MHz] [secs] [wav] [say <text...>]   (A decodes P25, e.g. lrb voice ... p25tx)\n");
        return 1;
    }
    uint32_t hz = 915010000u;
    float secs = 2.0f;
    int dbm = -9, slices = 0, np = 0;
    bool wav = false;
    p25id_t id = { 0x293, 4321, 1234567 };
    char say[160] = "";
    for (int i = 3; i < argc; i++) {
        if (!strcmp(argv[i], "say")) {
            for (int j = i + 1; j < argc; j++) { if (j > i + 1) strlcat(say, " ", sizeof say); strlcat(say, argv[j], sizeof say); }
            break;
        }
        if (!strcmp(argv[i], "dbm") && i + 1 < argc) { dbm = atoi(argv[++i]); continue; }
        if (!strcmp(argv[i], "pa") && i + 1 < argc) { slices = atoi(argv[++i]) & 7; continue; }
        if (!strcmp(argv[i], "nac") && i + 1 < argc) { id.nac = (uint16_t)(strtoul(argv[++i], NULL, 16) & 0xFFF); continue; }
        if (!strcmp(argv[i], "tg") && i + 1 < argc) { id.tg = (uint16_t)atoi(argv[++i]); continue; }
        if (!strcmp(argv[i], "src") && i + 1 < argc) { id.src = (uint32_t)atol(argv[++i]) & 0xFFFFFF; continue; }
        if (!strcmp(argv[i], "wav")) { wav = true; continue; }
        if (np == 0) hz = (uint32_t)lrint(atof(argv[i]) * 1e6);
        else if (np == 1) secs = (float)atof(argv[i]);
        np++;
    }
    if (dbm < -9 || dbm > 22) { printf("lrb p25: dbm -9..22\n"); return 1; }
    lrb_fmtx_set_slices(slices);
    const int rc = cmd_test(hz, secs, say, dbm, &id, wav);
    lrb_fmtx_set_slices(0);
    return rc;
}
