/* Shared with the dual-radio bench. Caller supplies OUT_RATE and DEV_HZ. */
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
    /* symbol and phase of sample k: divided out once, then carried along */
    int64_t q = c->k * SYM_RATE / OUT_RATE;
    int r = (int)(c->k * SYM_RATE % OUT_RATE);
    for (; m < max; r += SYM_RATE) {
        while (r >= OUT_RATE) { r -= OUT_RATE; q++; }
        const int64_t centre = q - (r * 2 < OUT_RATE ? 1 : 0);        /* floor(q + r/rate - 0.5) */
        const float v = (float)(q - centre) + (float)r / OUT_RATE - 0.5f;  /* from centre's peak */
        if (!flush && centre + PULSE_SPAN >= n) break;
        if (flush && centre - PULSE_SPAN > n) break;
        float acc = 0;
#if OUT_RATE == 16000
        /* Ten sample phases in all: their pulse values are looked up once. */
        static float tap[10][2 * PULSE_SPAN + 1];
        static bool tapped;
        if (!tapped) {
            for (int a = 0; a < 10; a++) {
                const float at = (a < 5 ? 1.0f : 0.0f) + (float)(a * 1600) / OUT_RATE - 0.5f;
                for (int d = -PULSE_SPAN; d <= PULSE_SPAN; d++) {
                    const int i = (int)lrintf((at - d) * PULSE_SPS) + PULSE_SPAN * PULSE_SPS;
                    tap[a][d + PULSE_SPAN] = i >= 0 && i < PULSE_LEN ? s_pulse[i] : 0.0f;
                }
            }
            tapped = true;
        }
        if (centre >= PULSE_SPAN && centre + PULSE_SPAN < n) {
            const float *t = tap[r / 1600];
            const unsigned from = (unsigned)(centre - PULSE_SPAN);
            for (int d = 0; d <= 2 * PULSE_SPAN; d++) acc += c->ring[(from + (unsigned)d) % C4FM_RING] * t[d];
        } else
#endif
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

/* One IMBE frame through mbelib's FEC: the 88 bits, and the bits it fixed
   in all, and in the first word alone. */
static int rd_imbe_split(rd_t *r, uint8_t out[IMBE_BYTES], int *first)
{
    char fr[8][23], d88[88];
    for (int j = 0; j < 72; j++) {
        const int d = rd_data(r);
        fr[iW[j]][iX[j]] = (char)(d >> 1 & 1);
        fr[iY[j]][iZ[j]] = (char)(d & 1);
    }
    int fixed = *first = mbe_eccImbe7200x4400C0(fr);
    mbe_demodulateImbe7200x4400Data(fr);
    fixed += mbe_eccImbe7200x4400Data(fr, d88);
    memset(out, 0, IMBE_BYTES);
    for (int b = 0; b < 88; b++) if (d88[b] & 1) out[b >> 3] |= (uint8_t)(0x80 >> (b & 7));
    return fixed;
}

static inline int rd_imbe(rd_t *r, uint8_t out[IMBE_BYTES])
{
    int first;
    return rd_imbe_split(r, out, &first);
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
