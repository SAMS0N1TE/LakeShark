#include "speech_guess.h"

#include "../nvoice/nv_math.h"
#include <string.h>

/* The file: "LSGS", version, bytes, signs; 128 bytes: the net's letter for each
   ASCII code; 64 bytes: our sign for each of its signs; then the matrices, each
   int8 rows with a float scale and a float bias per row. */
#define HEAD 16
#define D SG_D
typedef struct { const int8_t *w; const float *scale, *bias; int out, in; } mat_t;
typedef struct { mat_t q, k, v, o; const float *ln_w, *ln_b; } att_t;
typedef struct { att_t self, cross; mat_t f1, f2; const float *ln_w, *ln_b; } layer_t;
typedef struct { mat_t emb, epos, dpos; const float *eln_w, *eln_b, *dln_w, *dln_b; layer_t enc, dec; } net_t;

typedef struct { const uint8_t *p, *end; bool bad; } rd_t;
static const void *take(rd_t *r, size_t n)
{
    const uint8_t *p = r->p;
    n = (n + 3) & ~(size_t)3;
    if (r->bad || (size_t)(r->end - p) < n) { r->bad = true; return NULL; }
    r->p += n;
    return p;
}
static mat_t mat(rd_t *r, int out, int in)
{
    mat_t m = { .out = out, .in = in };
    m.w = take(r, (size_t)out * (size_t)in);
    m.scale = take(r, (size_t)out * 4);
    m.bias = take(r, (size_t)out * 4);
    return m;
}
static att_t att(rd_t *r)
{
    att_t a = { .q = mat(r, D, D) };
    a.k = mat(r, D, D); a.v = mat(r, D, D); a.o = mat(r, D, D);
    a.ln_w = take(r, D * 4); a.ln_b = take(r, D * 4);
    return a;
}
static layer_t layer(rd_t *r, bool cross)
{
    layer_t l = { .self = att(r) };
    if (cross) l.cross = att(r);
    l.f1 = mat(r, 2 * D, D); l.f2 = mat(r, D, 2 * D);
    l.ln_w = take(r, D * 4); l.ln_b = take(r, D * 4);
    return l;
}

static void mul(const mat_t *m, const float *x, float *y)
{
    for (int r = 0; r < m->out; r++) {
        const int8_t *w = m->w + r * m->in;
        float a = 0;
        for (int i = 0; i < m->in; i += 4) a += x[i] * w[i] + x[i + 1] * w[i + 1] + x[i + 2] * w[i + 2] + x[i + 3] * w[i + 3];
        y[r] = a * m->scale[r] + m->bias[r];
    }
}
static void norm(float *x, const float *w, const float *b)
{
    float mu = 0, var = 0;
    for (int i = 0; i < D; i++) mu += x[i];
    mu /= D;
    for (int i = 0; i < D; i++) var += (x[i] - mu) * (x[i] - mu);
    const float k = 1.0f / sqrtf(var / D + 1e-5f);
    for (int i = 0; i < D; i++) x[i] = (x[i] - mu) * k * w[i] + b[i];
}
/* x += what it attends to among n keys, then the norm */
static void attend(sg_t *g, const att_t *a, float *x, float k[][D], float v[][D], int n)
{
    float top = -1e30f, sum = 0;
    mul(&a->q, x, g->a);
    for (int j = 0; j < n; j++) {
        float s = 0;
        for (int i = 0; i < D; i++) s += g->a[i] * k[j][i];
        g->score[j] = s * 0.125f;               /* 1 / sqrt(64) */
        if (g->score[j] > top) top = g->score[j];
    }
    memset(g->a, 0, D * 4);
    for (int j = 0; j < n; j++) {
        const float s = expf(g->score[j] - top);
        sum += s;
        for (int i = 0; i < D; i++) g->a[i] += s * v[j][i];
    }
    for (int i = 0; i < D; i++) g->a[i] /= sum;
    mul(&a->o, g->a, g->b);
    for (int i = 0; i < D; i++) x[i] += g->b[i];
    norm(x, a->ln_w, a->ln_b);
}
static void feed(sg_t *g, const layer_t *l, float *x)
{
    mul(&l->f1, x, g->a);
    for (int i = 0; i < 2 * D; i++) g->a[i] = nv_gelu(g->a[i]);
    mul(&l->f2, g->a, g->b);
    for (int i = 0; i < D; i++) x[i] += g->b[i];
    norm(x, l->ln_w, l->ln_b);
}
static void embed(const net_t *t, const mat_t *pos, int id, int at, const float *w, const float *b, float *x)
{
    const int8_t *e = t->emb.w + id * D, *p = pos->w + at * D;
    for (int i = 0; i < D; i++) x[i] = e[i] * t->emb.scale[id] + p[i] * pos->scale[at];
    norm(x, w, b);
}

int sg_word(sg_t *g, const void *file, size_t len, const char *word, uint8_t *said, int cap)
{
    const uint8_t *f = file;
    uint32_t h[4];
    if (!g || !f || ((uintptr_t)f & 3) || len < HEAD + 192) return 0;
    memcpy(h, f, sizeof(h));
    if (h[0] != 0x5347534Cu || h[1] != 1 || h[2] != len || h[3] < 4 || h[3] > SG_SOUNDS + 1) return 0;
    const uint8_t *letter = f + HEAD, *sign = letter + 128;
    const int kinds = (int)h[3];
    rd_t r = { f + HEAD + 192, f + len, false };
    net_t t;
    t.emb = mat(&r, kinds, D);
    t.epos = mat(&r, 64, D);
    t.dpos = mat(&r, 64, D);
    t.eln_w = take(&r, D * 4); t.eln_b = take(&r, D * 4); t.dln_w = take(&r, D * 4); t.dln_b = take(&r, D * 4);
    t.enc = layer(&r, false);
    t.dec = layer(&r, true);
    if (r.bad || r.p != r.end) return 0;

    int n = 0;
    embed(&t, &t.epos, 1, n++, t.eln_w, t.eln_b, g->mem[0]);
    for (const char *p = word; *p; p++) {
        const uint8_t c = (uint8_t)*p;
        if (c >= 128 || !letter[c]) continue;
        if (n > SG_LETTERS) return 0;
        if (letter[c] >= kinds) return 0;
        embed(&t, &t.epos, letter[c], n, t.eln_w, t.eln_b, g->mem[n]);
        n++;
    }
    if (n < 2) return 0;
    embed(&t, &t.epos, 2, n, t.eln_w, t.eln_b, g->mem[n]);
    n++;
    for (int i = 0; i < n; i++) { mul(&t.enc.self.k, g->mem[i], g->mk[i]); mul(&t.enc.self.v, g->mem[i], g->mv[i]); }
    for (int i = 0; i < n; i++) { attend(g, &t.enc.self, g->mem[i], g->mk, g->mv, n); feed(g, &t.enc, g->mem[i]); }
    for (int i = 0; i < n; i++) { mul(&t.dec.cross.k, g->mem[i], g->mk[i]); mul(&t.dec.cross.v, g->mem[i], g->mv[i]); }

    int id = 1, m = 0;
    for (int step = 0; step < SG_SOUNDS; step++) {
        float *x = g->tmp[0];
        embed(&t, &t.dpos, id, step, t.dln_w, t.dln_b, x);
        mul(&t.dec.self.k, x, g->k[step]);
        mul(&t.dec.self.v, x, g->v[step]);
        attend(g, &t.dec.self, x, g->k, g->v, step + 1);
        attend(g, &t.dec.cross, x, g->mk, g->mv, n);
        feed(g, &t.dec, x);
        float top = -1e30f;
        mul(&t.emb, x, g->tmp[1]);
        id = 2;
        for (int i = 0; i < kinds; i++) if (g->tmp[1][i] > top) { top = g->tmp[1][i]; id = i; }
        if (id == 2) break;
        if (sign[id] && m < cap) said[m++] = sign[id];
    }
    return m;
}
