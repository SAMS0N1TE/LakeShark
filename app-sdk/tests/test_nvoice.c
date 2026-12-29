/* nvoice.c on a voice made of random numbers (test_nvoice.py), host. */
#include "nvoice.h"
#include "nv_dot.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int bad;
#define CHECK(x) do { if (!(x)) { bad++; printf("line %d: %s\n", __LINE__, #x); } } while (0)
typedef struct { uint32_t sum; long n; int stop; float top; } got_t;
static bool pcm(const float *x, int n, void *ctx)
{
    got_t *g = ctx;
    for (int i = 0; i < n; i++) {
        uint32_t b; memcpy(&b, x + i, 4);
        g->sum = (g->sum ^ b) * 16777619u;
        CHECK(isfinite(x[i]));
        if (fabsf(x[i]) > g->top) g->top = fabsf(x[i]);
    }
    g->n += n;
    return !g->stop || --g->stop;
}
static void *on16(size_t n, void **raw) { *raw = malloc(n + 15); return (void *)(((uintptr_t)*raw + 15) & ~(uintptr_t)15); }

static got_t say(nv_t *v, const uint8_t *ids, int n, float slower, int stop)
{
    got_t g = { .sum = 1, .stop = stop };
    int r = nv_begin(v, ids, n, slower, pcm, &g);
    while (r == NV_MORE) r = nv_step(v);
    nv_stats_t st; nv_stats(v, &st);
    CHECK(r == (stop ? NV_E_STOPPED : NV_DONE));
    if (!stop) {
        long all = 0; for (int i = 0; i < n; i++) all += nv_durations(v)[i];
        CHECK(all == st.frames && g.n == (st.frames - 1) * (long)NV_HOP);
    }
    return g;
}

int main(int c, char **a)
{
    (void)c;
    FILE *f = fopen(a[1], "rb"); fseek(f, 0, SEEK_END); const size_t len = (size_t)ftell(f); rewind(f);
    void *r0, *r1, *r2;
    uint8_t *voice = on16(len, &r0); CHECK(fread(voice, 1, len, f) == len); fclose(f);
    const size_t need = nv_mem(voice, len);
    CHECK(need > 0);
    void *mem = on16(need, &r1), *hot = on16(4096, &r2);
    CHECK(!nv_init(voice, len, mem, need - 1, NULL, 0));
    nv_t *v = nv_init(voice, len, mem, need, NULL, 0);
    if (!v) { puts("no voice"); return 1; }
    uint8_t ids[NV_IDS_MAX]; uint32_t x = 5;
    for (int i = 0; i < NV_IDS_MAX; i++) { x = x * 1664525u + 1013904223u; ids[i] = (uint8_t)((x >> 16) % 20); }
    static const int LEN[] = { 1, 2, 7, 8, 9, 40, 200 };
    for (unsigned k = 0; k < sizeof(LEN) / sizeof(*LEN); k++) {
        const got_t g = say(v, ids, LEN[k], 1, 0), again = say(v, ids, LEN[k], 1, 0);
        CHECK(g.sum == again.sum && g.n == again.n);        /* the same text sounds the same */
        nv_hot(v, hot, 4096); const got_t h = say(v, ids, LEN[k], 1, 0);
        nv_hot(v, NULL, 1000); const got_t t = say(v, ids, LEN[k], 1, 0);
        nv_hot(v, NULL, 0);
        CHECK(g.sum == h.sum && g.sum == t.sum);            /* however the weights are read */
        CHECK(g.top < 100);
        if (g.n > 3 * NV_HOP) { say(v, ids, LEN[k], 1, 2); CHECK(say(v, ids, LEN[k], 1, 0).sum == g.sum); }
        CHECK(say(v, ids, LEN[k], 2, 0).n >= g.n);
    }
    got_t g = { 0 };
    CHECK(nv_begin(v, ids, 0, 1, pcm, &g) == NV_E_IDS && nv_begin(v, ids, NV_IDS_MAX + 1, 1, pcm, &g) == NV_E_IDS && nv_begin(v, (const uint8_t[1]){ 255 }, 1, 1, pcm, &g) == NV_E_IDS);
    /* Damaged files: refused, or at least no access outside of the file. */
    int refused = 0;
    for (int k = 0; k < 20 * 24; k++) {
        const int at = k % 20 * 4; uint32_t was, now;
        memcpy(&was, voice + at, 4); x = x * 1664525u + 1013904223u;
        now = k < 60 ? was + (uint32_t)(k / 20) - 1 : x >> (x & 31); if (now == was) continue;
        memcpy(voice + at, &now, 4);
        const size_t m = nv_mem(voice, len);
        if (m && m < 64u << 20) { void *raw, *p = on16(m, &raw); nv_t *w = nv_init(voice, len, p, m, NULL, 0); refused += !w; if (w) { got_t q = { .stop = 40 }; int r = nv_begin(w, ids, 9, 1, pcm, &q); for (int s = 0; r == NV_MORE && s < 3000; s++) r = nv_step(w); } free(raw); } else refused++;
        memcpy(voice + at, &was, 4);
    }
    for (size_t cut = 0; cut < len; cut += 997) CHECK(!nv_mem(voice, cut) || !nv_init(voice, cut, mem, need, NULL, 0));
    CHECK(nv_unit_test(nv_unit_of_chip(), 400, mem, 0) == -1);  /* no vector unit here: says so instead of "0 wrong" */
    printf("%s, %d damaged heads refused\n", bad ? "FAILED" : "ok", refused);
    free(r0); free(r1); free(r2);
    return bad != 0;
}
