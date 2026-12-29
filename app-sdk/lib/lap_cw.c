/* See lap_cw.h. */
#include "lap_cw.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define NONE (-1e9f)
#define UNIT 8                  /* steps in a dot */
#define DEEP 64                 /* steps a mark or a gap between letters can reach back */
#define NEAR 16                 /* and a gap inside one */
#define NODES 66                /* what the codes below need, and no more: eight stations keep 800 bytes for each */
#define LONG 2048               /* steps kept for looking back, seconds even at 50 words a minute */
#define MS 8192                 /* milliseconds kept of each station */
#define LAG (15 * UNIT)         /* a letter this far back is settled */
#define AROUND 32               /* steps, half of them ahead: the level is taken from the marks close by */
#define WORDS 57                /* from here on a gap costs nothing */
#define SPEEDS 9
#ifndef BEAM2
#define BEAM2 10
#endif
#define LETTER 4.0f             /* one of some fifty: what it costs to say it */
#define START 3.0f              /* and to say it after quiet */
/* Trying the speeds is the dearest thing here, 11 to 16 thousand steps for one station, and voice
   or data ask for it again and again. So there are this many steps a millisecond for it, and what
   is not used is kept for two or three tries at once. */
#ifndef GUESS
#define GUESS 4
#endif
#define GUESS_KEPT 32000

static const struct { const char *code; char c; } CODES[] = {
    {".-",'A'},{"-...",'B'},{"-.-.",'C'},{"-..",'D'},{".",'E'},{"..-.",'F'},{"--.",'G'},{"....",'H'},{"..",'I'},{".---",'J'},
    {"-.-",'K'},{".-..",'L'},{"--",'M'},{"-.",'N'},{"---",'O'},{".--.",'P'},{"--.-",'Q'},{".-.",'R'},{"...",'S'},{"-",'T'},
    {"..-",'U'},{"...-",'V'},{".--",'W'},{"-..-",'X'},{"-.--",'Y'},{"--..",'Z'},{"-----",'0'},{".----",'1'},{"..---",'2'},
    {"...--",'3'},{"....-",'4'},{".....",'5'},{"-....",'6'},{"--...",'7'},{"---..",'8'},{"----.",'9'},{".-.-.-",'.'},
    {"--..--",','},{"..--..",'?'},{"-..-.",'/'},{"-...-",'='},{".-.-.",'+'},{"-....-",'-'},{".--.-.",'@'},{"---...",':'},
    {"-.--.",'('},{"-.--.-",')'},{".----.",'\''},{".-..-.",'"'},{"-.-.--",'!'},{"...-.-",LAP_CW_SK},{".-...",LAP_CW_AS},{"........",LAP_CW_HH},
};
#define NCODES ((int)(sizeof(CODES) / sizeof(CODES[0])))

/* The codes as a tree: every dot or dash leads from one node to the next. */
static struct { uint8_t n, up[NODES], code[NODES], next[NODES][2]; bool dash[NODES], leads[NODES]; } tree;

static const uint8_t DOTS[] = { 5, 6, 7, 8, 9, 10, 12 }, DASHES[] = { 17, 20, 23, 26, 30, 35 }, GAPS[] = { 4, 6, 7, 8, 9, 11, 13 };
/* The best of them for one place: v ends at the newest step. The lengths stand here a second time, as what the compiler can work out beforehand. */
#define BEST_DOT(v, s) more(more(more((v)[-5] + (s)[0], (v)[-6] + (s)[1]), more((v)[-7] + (s)[2], (v)[-8] + (s)[3])), more(more((v)[-9] + (s)[4], (v)[-10] + (s)[5]), (v)[-12] + (s)[6]))
#define BEST_DASH(v, s) more(more(more((v)[-17] + (s)[0], (v)[-20] + (s)[1]), more((v)[-23] + (s)[2], (v)[-26] + (s)[3])), more((v)[-30] + (s)[4], (v)[-35] + (s)[5]))
#define BEST_GAP(v, s) more(more(more((v)[-4] - (s)[0], (v)[-6] - (s)[1]), more((v)[-7] - (s)[2], (v)[-8] - (s)[3])), more(more((v)[-9] - (s)[4], (v)[-11] - (s)[5]), (v)[-13] - (s)[6]))
#define NDOT 7
#define NDASH 6
#define NGAP 7
#define LET0 15
#define LET1 40
static float p_dot[NDOT], p_dash[NDASH], p_gap[NGAP], p_let[LET1 + 1], p_word[WORDS];
/* The same with four steps in a dot. That is enough to say which speed fits best, and a third of the work. */
static const uint8_t DOTS2[] = { 3, 4, 5, 6 }, DASHES2[] = { 9, 11, 12, 14, 17 }, GAPS2[] = { 2, 3, 4, 5, 6 };
#define BEST_DOT2(v, s) more(more((v)[-3] + (s)[0], (v)[-4] + (s)[1]), more((v)[-5] + (s)[2], (v)[-6] + (s)[3]))
#define BEST_DASH2(v, s) more(more(more((v)[-9] + (s)[0], (v)[-11] + (s)[1]), more((v)[-12] + (s)[2], (v)[-14] + (s)[3])), (v)[-17] + (s)[4])
#define BEST_GAP2(v, s) more(more(more((v)[-2] - (s)[0], (v)[-3] - (s)[1]), more((v)[-4] - (s)[2], (v)[-5] - (s)[3])), (v)[-6] - (s)[4])
#define NDOT2 4
#define NDASH2 5
#define NGAP2 5
#define WORDS2 29
static float p_dot2[NDOT2], p_dash2[NDASH2], p_gap2[NGAP2], p_let2[LET1 / 2 + 2], p_word2[WORDS2];

typedef struct { float v; uint16_t from; uint8_t node; } edge_t;
/* Best score with this mark, this gap just ended. Every step is written twice, a whole turn
   apart, so that the last ones always lie in a row. */
typedef struct { float m[2 * NEAR], g[2 * DEEP]; } place_t;
typedef struct {
    place_t at_node[NODES];
    uint16_t ms[NODES][NEAR], gs[NODES][DEEP];  /* the step where that letter began */
    edge_t e[LONG][3];                          /* letters that can end here, best first */
    float ends[2 * DEEP];                       /* the best of the last steps once more, in a row as well */
    float root[LONG];
    uint16_t from[LONG];                        /* where the letter before ended */
    bool space[LONG];
    int32_t at[LONG];
    uint32_t gk[NODES], mk[NODES];              /* the last step at which that place was worth following */
    uint8_t live[NODES], nlive;                 /* the places that still hold something, in no order: a dozen of them mostly */
    bool lives[NODES];
    float top;
    float idle;
    uint16_t idle_from;
    uint32_t idle_k, k;
    float t, clock;                             /* dot in ms, the exact time of step k less at[k] */
    float amp, noise, low;                      /* the usual level, the noise, the least level a fade can leave */
    bool soft;
    float env[AROUND], env_top;                 /* the level around the newest step, and the most of it */
    float kx[LONG], kq[LONG];                   /* what a mark should look like at each step */
} trellis_t;

struct lap_cw_reader {
    uint64_t pos;               /* the next pair to mix */
    float pr, pi, wr, wi, ar, ai;               /* the turn at the start of this millisecond, and from one to the next */
    float *turns;                               /* the turns inside one: cosine, sine */
    uint32_t acc;
    uint32_t cr[MS], ci[MS];    /* running sums, one a millisecond, they may wrap */
    int32_t first, now;         /* milliseconds in the ring */
    float sway;                 /* how much the level moves from letter to letter, 0.1 is a tenth */
    float noise, amp;           /* noise in units^2 ms, amplitude in units */
    float tone, fine_r, fine_i, fr, fi;    /* a slow turn on the millisecond samples */
    trellis_t tr;
    /* finding the speed */
    int step;                   /* 0 waits, 1.. tries a speed */
    int32_t try_ms, from_ms, to_ms;
    float score[SPEEDS + 2], t0;
    int best;
    int tries, checks;          /* speeds looked for without a fit; again while it was not proven */
    /* what was handed out */
    int32_t said_ms;            /* letters before this are settled */
    int32_t over_ms, begin_ms;  /* this over began, 0 when it is checked; the first sample of it */
    float duty;
    float trust;                /* how sure the last letters were */
    float rough;                /* how far the lengths are from 1 and 3, squared, 1 is as far as a poor hand */
    int dots, dashes;           /* of the last letters */
    bool runs, off;             /* the speed is known; it was no Morse */
    uint32_t from_letter, sound;/* up to here the letters held together */
    int certain;
    bool again, not_fast;       /* it has had its second try; which has to be a slower one */
    float low, high;            /* the outermost ones that key together with it */
    int since;                  /* letters since the speed was looked at */
};

typedef struct {
    trellis_t tr;
    float br[LONG], bm[LONG];
    float f[LAP_CW_PARTS + 1][LONG];
    uint16_t b[LAP_CW_PARTS + 1][LONG];
    int owner;
    bool going;                 /* a speed is half tried */
} bench_t;

const char *lap_cw_code(char c)
{
    if (c >= 'a' && c <= 'z') c = (char)(c - 32);
    for (int i = 0; i < NCODES; i++) if (CODES[i].c == c) return CODES[i].code;
    return NULL;
}
const char *lap_cw_name(char c)
{
    static char one[2];
    if (c == LAP_CW_SK) return "SK";
    if (c == LAP_CW_AS) return "AS";
    if (c == LAP_CW_HH) return "HH";
    one[0] = c;
    return one;
}

static float square(float x) { return x * x; }
#ifdef __riscv
/* One instruction each. The library's own look after errno and signs, some forty of them. */
static inline float root(float x) { __asm__("fsqrt.s %0, %0" : "+f"(x)); return x; }
static inline float more(float a, float b) { __asm__("fmax.s %0, %0, %1" : "+f"(a) : "f"(b)); return a; }
#else
static inline float root(float x) { return sqrtf(x); }
static inline float more(float a, float b) { return a > b ? a : b; }
#endif

static void tables(void)
{
    if (tree.n) return;
    int n = 1;
    tree.leads[0] = true;
    for (int i = 0; i < NCODES; i++) {
        int at = 0;
        for (const char *p = CODES[i].code; *p; p++) {
            int to = 0;
            for (int k = 1; k < n && !to; k++) if (tree.up[k] == at && tree.dash[k] == (*p == '-')) to = k;
            if (!to && n < NODES) {
                to = n++;
                tree.up[to] = (uint8_t)at;
                tree.dash[to] = *p == '-';
                tree.next[at][*p == '-'] = (uint8_t)to;
            }
            tree.leads[at] = true;
            at = to;
        }
        tree.code[at] = (uint8_t)(i + 1);
    }
    /* A hand is not a machine: the lengths may be off by a quarter without much loss. */
    for (int i = 0; i < NDOT; i++) p_dot[i] = square((float)DOTS[i] - UNIT) / (2 * square(1.7f));
    for (int i = 0; i < NDASH; i++) p_dash[i] = square((float)DASHES[i] - 3 * UNIT) / (2 * square(4.0f));
    for (int i = 0; i < NGAP; i++) p_gap[i] = square((float)GAPS[i] - UNIT) / (2 * square(2.0f));
    for (int d = LET0; d <= LET1; d++) p_let[d] = square((float)d - 3 * UNIT) / (2 * square(6.0f));
    for (int d = 0; d < WORDS; d++) p_word[d] = square((float)d - 7 * UNIT) / (2 * square(8.0f));
    for (int i = 0; i < NDOT2; i++) p_dot2[i] = square((float)(2 * DOTS2[i]) - UNIT) / (2 * square(1.7f));
    for (int i = 0; i < NDASH2; i++) p_dash2[i] = square((float)(2 * DASHES2[i]) - 3 * UNIT) / (2 * square(4.0f));
    for (int i = 0; i < NGAP2; i++) p_gap2[i] = square((float)(2 * GAPS2[i]) - UNIT) / (2 * square(2.0f));
    for (int d = LET0 / 2; d <= LET1 / 2; d++) p_let2[d] = square((float)(2 * d) - 3 * UNIT) / (2 * square(6.0f));
    for (int d = 0; d < WORDS2; d++) p_word2[d] = square((float)(2 * d) - 7 * UNIT) / (2 * square(8.0f));
    tree.n = (uint8_t)n;
}

/* ---- a mark against the noise -------------------------------------------- */

/* The logarithm to a hundredth, in a few steps: it is taken some thousand times a second. */
static inline float quick_log(float x)
{
    union { float f; uint32_t u; } v = { x };
    const float e = (float)((int32_t)(v.u >> 23) - 127);
    v.u = (v.u & 0x7fffffu) | 0x3f800000u;
    return 0.6931472f * e + ((-0.33582878f * v.f + 2.0f) * v.f - 1.65871022f) * 0.6931472f;
}
static inline float log_i0(float x)
{
    if (x < 1.5f) { const float y = x * x; return y * (0.25f - y * (1.0f / 64 - y / 576)); }
    const float part = 1 / x;
    return x - 0.5f * quick_log(6.2831853f * x) + (0.125f + 0.07f * part) * part;
}
/* How much likelier it is that the tone was on from a to b than that it was off. `step` is one in the middle of it. */
static float on(const struct lap_cw_reader *r, const trellis_t *t, uint32_t step, int32_t a, int32_t b)
{
    const float x = (float)(int32_t)(r->cr[b & (MS - 1)] - r->cr[a & (MS - 1)]), y = (float)(int32_t)(r->ci[b & (MS - 1)] - r->ci[a & (MS - 1)]);
    return log_i0(t->kx[step % LONG] * root(x * x + y * y)) - t->kq[step % LONG] * (float)(b - a);
}

/* ---- all rows of letters, one step further -------------------------------- */

static void level(trellis_t *t, float amp, float noise, float sway, bool soft)
{
    /* As far down as this station's level is known to move, a third at most, and only
       while that still stands out of the noise. */
    const float part = 0.9f - 4 * sway < 0.3f ? 0.3f : 0.9f - 4 * sway, seen = root(20 * noise / t->t);
    t->amp = amp; t->noise = noise; t->soft = soft;
    t->low = amp * part > seen ? amp * part : seen < amp ? seen : amp;
}
static float energy(const struct lap_cw_reader *r, int32_t a, int32_t b);
/* The level at step k, from the strongest dot's length of tone close to it. */
static void expect(const struct lap_cw_reader *r, trellis_t *t, uint32_t k)
{
    /* When speeds are compared all must be measured by the same level: a dot that is too
       long would find a lower one and look better for it. */
    float a = t->amp;
    if (t->soft) {
        const int32_t dot = (int32_t)t->t, mid = t->at[k % LONG] + (int32_t)(t->t * AROUND / 2 / UNIT);
        const float e = energy(r, mid - dot / 2, mid + dot / 2) - t->noise / t->t, now = e > 0 ? root(e) : 0, gone = t->env[k % AROUND];
        t->env[k % AROUND] = now;
        if (now >= t->env_top) t->env_top = now;
        else if (gone >= t->env_top) {
            t->env_top = 0;
            for (int i = 0; i < AROUND; i++) if (t->env[i] > t->env_top) t->env_top = t->env[i];
        }
        a = t->env_top;
        a = a < t->low ? t->low : a > 1.5f * t->amp ? 1.5f * t->amp : a;
    }
    a *= 0.9f;
    /* A clean signal is not taken at its word: keying has soft edges and the level
       moves, so there is always some noise assumed. */
    const float least = a * a * (t->soft && t->t / 16 > 3.3f ? t->t / 16 : 3.3f), n = t->noise > least ? t->noise : least;
    t->kx[k % LONG] = 2 * a / n / 64;
    t->kq[k % LONG] = a * a / n;
}
static void begin(trellis_t *t, int32_t at, float dot)
{
    for (int n = 0; n < NODES; n++) {
        for (int i = 0; i < 2 * NEAR; i++) t->at_node[n].m[i] = NONE;
        for (int i = 0; i < 2 * DEEP; i++) t->at_node[n].g[i] = NONE;
    }
    memset(t->ms, 0, sizeof(t->ms));
    memset(t->gs, 0, sizeof(t->gs));
    for (int i = 0; i < 2 * DEEP; i++) t->ends[i] = NONE;
    for (int i = 0; i < LONG; i++) {
        for (int j = 0; j < 3; j++) t->e[i][j] = (edge_t){ NONE, 0, 0 };
        t->root[i] = NONE; t->from[i] = 0; t->space[i] = false; t->at[i] = at;
    }
    for (int i = 0; i < NODES; i++) t->gk[i] = t->mk[i] = 0u - DEEP;
    t->gk[0] = 0;
    memset(t->lives, 0, sizeof(t->lives));
    t->live[0] = 0; t->nlive = 1; t->lives[0] = true;       /* the start is always there */
    t->top = 0;
    t->idle = 0; t->idle_from = 0xffff;
    t->k = t->idle_k = 0;
    for (int i = 0; i < AROUND; i++) t->env[i] = 0;
    t->env_top = 0;
    for (int i = 0; i < LONG; i++) t->kx[i] = t->kq[i] = 0;
    t->t = dot;
    t->clock = 0;
    t->root[0] = -START;
    t->space[0] = true;
    t->from[0] = 0xffff;
    t->at_node[0].g[0] = t->at_node[0].g[DEEP] = -START - LETTER;
}
static inline __attribute__((always_inline)) void go(const struct lap_cw_reader *r, trellis_t *t, const bool half)
{
    const uint8_t *const dots = half ? DOTS2 : DOTS, *const dashes = half ? DASHES2 : DASHES, *const gaps = half ? GAPS2 : GAPS;
    const int ndot = half ? NDOT2 : NDOT, ndash = half ? NDASH2 : NDASH, ngap = half ? NGAP2 : NGAP,
              let0 = half ? LET0 / 2 + 1 : LET0, let1 = half ? LET1 / 2 : LET1, word0 = half ? 18 : 5 * UNIT - 4, words = half ? WORDS2 : WORDS;
    const float *const pdot = half ? p_dot2 : p_dot, *const pdash = half ? p_dash2 : p_dash, *const pgap = half ? p_gap2 : p_gap,
                *const plet = half ? p_let2 : p_let, *const pword = half ? p_word2 : p_word;
    const int before = (int)(t->k % LONG);
    t->k++;
    const uint32_t now = t->k;
    const int k = (int)(now % LONG), kd = (int)(now % DEEP), kn = (int)(now % NEAR);
    t->clock += t->t / (half ? UNIT / 2 : UNIT);
    const int32_t ms = (int32_t)t->clock;
    t->clock -= (float)ms;
    const int32_t end = t->at[before] + ms;
    t->at[k] = end;
    expect(r, t, now);
    float dot[NDOT], dash[NDASH];
    for (int i = 0; i < ndot; i++) dot[i] = now < dots[i] ? NONE : on(r, t, now - dots[i] / 2u, t->at[(now - dots[i]) % LONG], end) - pdot[i];
    for (int i = 0; i < ndash; i++) {
        if (now < dashes[i]) { dash[i] = NONE; continue; }
        /* thirds, so that a tone that is off by some hertz does not turn against itself */
        const int32_t a = t->at[(now - dashes[i]) % LONG], d = end - a, one = a + (d * 21846 >> 16), two = a + (2 * d * 21846 >> 16);
        const uint32_t w = dashes[i] / 6u;
        dash[i] = on(r, t, now - 5 * w, a, one) + on(r, t, now - 3 * w, one, two) + on(r, t, now - w, two, end) - pdash[i];
    }
    edge_t e0 = { NONE, 0, 0 }, e1 = e0, e2 = e0;
    /* What is this far behind the best row never comes back. */
    const float hope = t->top - (half ? BEAM2 : 24);
    float top = t->idle;
    for (int i = 1; i < t->nlive;) {
        const int n = t->live[i];
        place_t *v = &t->at_node[n];
        v->m[kn] = v->m[kn + NEAR] = v->g[kd] = v->g[kd + DEEP] = NONE;
        if (now - t->mk[n] > DEEP + NGAP * 2) { t->lives[n] = false; t->live[i] = t->live[--t->nlive]; }     /* all of it is empty by now */
        else i++;
    }
    for (int i = 0, all = t->nlive; i < all; i++) {
        const int up = t->live[i];
        const uint32_t since = now - t->gk[up];
        if (since > (half ? 17 : 34) || !tree.leads[up]) continue;
        const float *v = t->at_node[up].g + DEEP + kd;
        for (int is_dash = since > (half ? 6 : 12); is_dash < 2; is_dash++) {
            const int n = tree.next[up][is_dash];
            if (!n) continue;
            const float best = half ? is_dash ? BEST_DASH2(v, dash) : BEST_DOT2(v, dot) : is_dash ? BEST_DASH(v, dash) : BEST_DOT(v, dot);
            if (best < hope) continue;
            const float *s = is_dash ? dash : dot;
            const uint8_t *size = is_dash ? dashes : dots;
            for (int i = is_dash ? ndash : ndot; --i && v[-(int)*size] + *s != best; size++) s++;
            float *m = t->at_node[n].m + kn;
            m[0] = m[NEAR] = best;
            const uint16_t from = t->gs[up][(now - *size) % DEEP];
            t->ms[n][kn] = from;
            t->mk[n] = now;
            if (!t->lives[n]) { t->lives[n] = true; t->live[t->nlive++] = (uint8_t)n; }
            if (best > top) top = best;
            if (best > e2.v && tree.code[n]) {
                const edge_t e = { best, from, (uint8_t)n };
                if (best > e0.v) { e2 = e1; e1 = e0; e0 = e; }
                else if (best > e1.v) { e2 = e1; e1 = e; }
                else e2 = e;
            }
        }
    }
    t->e[k][0] = e0; t->e[k][1] = e1; t->e[k][2] = e2;
    float *ends = t->ends + DEEP + kd;
    ends[0] = ends[-DEEP] = e0.v;
    for (int j = 1; j < t->nlive; j++) {
        const int n = t->live[j];
        if (now - t->mk[n] > (half ? 6 : 12) || !tree.leads[n]) continue;
        const float *v = t->at_node[n].m + NEAR + kn, best = half ? BEST_GAP2(v, pgap) : BEST_GAP(v, pgap);
        if (best < hope) continue;
        int i = 0;
        while (i < ngap - 1 && v[-(int)gaps[i]] - pgap[i] != best) i++;
        float *g = t->at_node[n].g + kd;
        g[0] = g[DEEP] = best;
        t->gs[n][kd] = t->ms[n][(now - gaps[i]) % NEAR];
        t->gk[n] = now;
    }
    t->top = top;
    /* a letter can begin here: after a letter, after a word, after quiet */
    float best = NONE, word = NONE;
    uint16_t from = 0;
    bool space = false;
    for (int d = let0; d <= let1; d++) best = more(best, ends[-d] - plet[d]);
    for (int d = word0; d < words; d++) word = more(word, ends[-d] - pword[d]);
    if (word > best) { best = word; space = true; }
    if (best > NONE) {
        int d = space ? word0 : let0;
        const float *p = space ? pword : plet;
        while (d < words - 1 && ends[-d] - p[d] != best) d++;
        from = (uint16_t)((now - (uint32_t)d) % LONG);
    }
    if (now >= (uint32_t)words) {
        const float v0 = ends[-words];
        if (v0 > t->idle) { t->idle = v0; t->idle_from = (uint16_t)((now - (uint32_t)words) % LONG); t->idle_k = now; }
        else if (now - t->idle_k > LONG / 2) t->idle_from = 0xffff;     /* long settled, and its place is needed again */
    }
    if (t->idle - START > best) { best = t->idle - START; from = t->idle_from; space = true; }
    t->root[k] = best;
    t->from[k] = from;
    t->space[k] = space;
    t->at_node[0].g[kd] = t->at_node[0].g[kd + DEEP] = best - LETTER;
    t->gk[0] = now;
    t->gs[0][kd] = (uint16_t)k;
    if (t->idle > 4000) {       /* the scores only matter against each other */
        const float off = t->idle;
        for (int n = 0; n < NODES; n++) {
            for (int i = 0; i < 2 * NEAR; i++) t->at_node[n].m[i] -= off;
            for (int i = 0; i < 2 * DEEP; i++) t->at_node[n].g[i] -= off;
        }
        for (int i = 0; i < LONG; i++) { t->root[i] -= off; for (int j = 0; j < 3; j++) t->e[i][j].v -= off; }
        for (int i = 0; i < 2 * DEEP; i++) t->ends[i] -= off;
        t->idle -= off;
        t->top -= off;
    }
}
static void step(const struct lap_cw_reader *r, trellis_t *t) { go(r, t, false); }
static void half_step(const struct lap_cw_reader *r, trellis_t *t) { go(r, t, true); }
static int32_t reached(const trellis_t *t) { return t->at[t->k % LONG]; }
static int32_t reach(const trellis_t *t) { return (int32_t)(t->t * (AROUND / 2.0f / UNIT + 0.5f + 1.0f / UNIT)) + 2; }     /* the level is looked up that far ahead */
static bool run_to(const struct lap_cw_reader *r, trellis_t *t, int32_t ms, int most)     /* is it there */
{
    const int32_t ahead = reach(t);
    for (; reached(t) + ahead < ms; most--) {
        if (!most) return false;
        step(r, t);
    }
    return true;
}

typedef struct { uint16_t from, to; uint8_t node; bool space; } found_t;
/* The likeliest row up to now, newest letter first. The one still being keyed is left out. */
static int row(const trellis_t *t, found_t *out, int max, float *score, int words)
{
    const int k = (int)(t->k % LONG), kd = (int)(t->k % DEEP);
    float best = t->idle;
    int at = -1, open = -1;     /* the row ends in quiet, or in an open letter that began at `open` */
    uint16_t done = t->idle_from;
    for (int n = 1; n < tree.n; n++) {
        if (t->at_node[n].m[kd % NEAR] > best) { best = t->at_node[n].m[kd % NEAR]; open = t->ms[n][kd % NEAR]; at = 0; }
        if (tree.leads[n] && t->at_node[n].g[kd] > best) { best = t->at_node[n].g[kd]; open = t->gs[n][kd]; at = 0; }
    }
    for (int d = 0; d < words && (uint32_t)d < t->k; d++) {
        const int e = (int)((t->k - (uint32_t)d) % LONG);
        if (t->e[e][0].v >= best) { best = t->e[e][0].v; at = -1; done = (uint16_t)e; }
    }
    if (score) *score = best;
    int e = at < 0 ? done : t->from[open], n = 0;
    uint32_t age = 0;
    int last = k;
    while (e != 0xffff && n < max) {
        age += (uint32_t)((last - e + LONG) % LONG);
        const edge_t x = t->e[e][0];
        age += (uint32_t)((e - x.from + LONG) % LONG);
        if (age >= LONG - 2 || age >= t->k + 1 || x.v <= NONE / 2) break;
        out[n++] = (found_t){ x.from, (uint16_t)e, x.node, t->space[x.from] };
        last = x.from;
        e = t->from[x.from];
    }
    return n;
}

/* ---- how sure a letter is ------------------------------------------------- */

static int back(const trellis_t *t, int at) { return ((int)(t->k % LONG) - at + LONG) % LONG; }

/* The best way on from every step to now, as far back as `far` steps. */
static void ahead(const trellis_t *t, bench_t *w, int far)
{
    const int kd = (int)(t->k % DEEP);
    float quiet = 0;            /* best way on after a long gap */
    for (int i = 0; i <= far; i++) w->br[i] = NONE;
    for (int n = 0; n < tree.n; n++) {
        const int a = back(t, t->ms[n][kd % NEAR]), b = back(t, t->gs[n][kd]);
        if (n && a <= far && t->at_node[n].m[kd % NEAR] > NONE / 2 && t->at_node[n].m[kd % NEAR] - t->root[t->ms[n][kd % NEAR]] > w->br[a]) w->br[a] = t->at_node[n].m[kd % NEAR] - t->root[t->ms[n][kd % NEAR]];
        if (n && tree.leads[n] && b <= far && t->at_node[n].g[kd] > NONE / 2 && t->at_node[n].g[kd] - t->root[t->gs[n][kd]] > w->br[b]) w->br[b] = t->at_node[n].g[kd] - t->root[t->gs[n][kd]];
    }
    for (int i = 0; i <= far; i++) {                /* i steps back */
        float v = i < WORDS ? 0 : quiet > 0 ? quiet : 0;
        for (int d = LET0; d < WORDS && d <= i; d++) {
            const float x = w->br[i - d];
            if (x <= v) continue;
            if (d <= LET1 && x - p_let[d] > v) v = x - p_let[d];
            if (x - p_word[d] > v) v = x - p_word[d];
        }
        w->bm[i] = v;
        if (i >= WORDS && w->br[i - WORDS] - START > quiet) { quiet = w->br[i - WORDS] - START; if (quiet > w->bm[i]) w->bm[i] = quiet; }
        const int at = ((int)(t->k % LONG) - i + LONG) % LONG;
        for (int j = 0; j < 3; j++) {
            const edge_t e = t->e[at][j];
            if (e.v <= NONE / 2) continue;
            const int s = back(t, e.from);
            if (s > far || s <= i) continue;
            const float x = e.v - t->root[e.from] + w->bm[i];
            if (x > w->br[s]) w->br[s] = x;
        }
    }
}
/* The share of all ways through the middle of this letter that agree on it. */
static float sure(const trellis_t *t, const bench_t *w, const found_t *f, int far)
{
    const int s = back(t, f->from), e = back(t, f->to), mid = (s + e) / 2;
    float top = NONE;
    const float cool = 0.75f;
    for (int pass = 0; pass < 2; pass++) {
        float same = 0, all = 0;
        for (int i = mid > 200 ? mid - 200 : 0; i <= mid; i++) {
            const int at = ((int)(t->k % LONG) - i + LONG) % LONG;
            for (int j = 0; j < 3; j++) {
                const edge_t x = t->e[at][j];
                if (x.v <= NONE / 2) continue;
                const int from = back(t, x.from);
                if (from < mid || from > far) continue;
                const float v = x.v + w->bm[i];
                if (!pass) { if (v > top) top = v; continue; }
                const float p = expf((v - top) * cool);
                all += p;
                if (x.node == f->node && abs(from - s) <= 7 && abs(i - e) <= 7) same += p;
            }
        }
        for (int i = mid + 1; i < mid + WORDS && i <= far; i++) {       /* or it was a gap */
            const int at = ((int)(t->k % LONG) - i + LONG) % LONG;
            const float v = t->e[at][0].v;
            if (v <= NONE / 2) continue;
            for (int d = i - mid < LET0 ? LET0 : i - mid; d < WORDS && d <= i; d++) {
                if (w->br[i - d] <= NONE / 2) continue;
                const float x = v + w->br[i - d] - (d <= LET1 && p_let[d] < p_word[d] ? p_let[d] : p_word[d]);
                if (!pass) { if (x > top) top = x; continue; }
                all += expf((x - top) * cool);
            }
        }
        const bool quiet = t->idle_from == 0xffff || back(t, t->idle_from) > mid;
        if (!pass) { if (quiet && t->idle > top) top = t->idle; }
        else {
            if (quiet) all += expf((t->idle - top) * cool);
            return all > 0 ? same / all : 0;
        }
    }
    return 0;
}

/* ---- the letter against the samples, for its marks and gaps ----------------- */

static void parts(const struct lap_cw_reader *r, const trellis_t *t, bench_t *w, const found_t *f, lap_cw_letter_t *out)
{
    const char *code = CODES[tree.code[f->node] - 1].code;
    const int n = 2 * (int)strlen(code) - 1, len = ((int)f->to - (int)f->from + LONG) % LONG;
    out->c = CODES[tree.code[f->node] - 1].c;
    out->space = f->space;
    out->parts = (uint8_t)n;
    int32_t edge[LAP_CW_PARTS + 1];
    for (int i = 0; i <= n; i++) for (int j = 0; j <= len; j++) w->f[i][j] = NONE;
    w->f[0][0] = 0;
    for (int i = 0; i < n; i++) {
        const bool mark = !(i & 1), dash = mark && code[i / 2] == '-';
        const int hi = !mark ? NGAP - 1 : dash ? NDASH - 1 : NDOT - 1;
        for (int j = 0; j <= len; j++) {
            if (w->f[i][j] <= NONE / 2) continue;
            const int32_t a = t->at[(f->from + j) % LONG];
            for (int d = 0; d <= hi; d++) {
                const int size = !mark ? GAPS[d] : dash ? DASHES[d] : DOTS[d];
                if (j + size > len) break;
                const int32_t b = t->at[(f->from + j + size) % LONG], third = (b - a) / 3;
                const uint32_t s = (uint32_t)(f->from + j + size / 2);
                const float v = w->f[i][j] + (!mark ? -p_gap[d] : dash ? on(r, t, s, a, a + third) + on(r, t, s, a + third, b - third) + on(r, t, s, b - third, b) - p_dash[d]
                                                                       : on(r, t, s, a, b) - p_dot[d]);
                if (v > w->f[i + 1][j + size]) { w->f[i + 1][j + size] = v; w->b[i + 1][j + size] = (uint16_t)j; }
            }
        }
    }
    int j = len;
    for (int i = n; i > 0; i--) { edge[i] = t->at[(f->from + j) % LONG]; j = w->f[i][j] > NONE / 2 ? w->b[i][j] : 0; }
    edge[0] = t->at[f->from];
    /* The edges to the millisecond: where the tone, turned to its own phase, passes half its level. */
    const int reach = (int)(t->t * 0.3f);
    for (int i = 0; i < n; i += 2) {
        const int32_t a = edge[i], b = edge[i + 1];
        const float x = (float)(int32_t)(r->cr[b & (MS - 1)] - r->cr[a & (MS - 1)]), y = (float)(int32_t)(r->ci[b & (MS - 1)] - r->ci[a & (MS - 1)]), m = root(x * x + y * y);
        if (m <= 0 || b <= a) continue;
        const float half = 0.5f * m / (float)(b - a);
        for (int side = 0; side < 2; side++) {
            const int32_t c = side ? b : a;
            float best = 0, sum = 0;
            int at = 0;
            for (int dir = -1; dir <= 1; dir += 2) {
                sum = 0;
                for (int d = 1; d <= reach; d++) {
                    const int32_t q = c + dir * d, p = dir > 0 ? q : q + 1;
                    if (q < r->first || q > r->now) break;
                    const float u = ((float)(int32_t)(r->cr[p & (MS - 1)] - r->cr[(p - 1) & (MS - 1)]) * x + (float)(int32_t)(r->ci[p & (MS - 1)] - r->ci[(p - 1) & (MS - 1)]) * y) / m - half;
                    /* the end moves out over tone, the beginning too, and in over noise */
                    sum += (side ? dir > 0 : dir < 0) ? u : -u;
                    if (sum > best) { best = sum; at = dir * d; }
                }
            }
            edge[i + side] = c + at;
        }
    }
    for (int i = 1; i <= n; i++) if (edge[i] <= edge[i - 1]) edge[i] = edge[i - 1] + 1;
    out->at_ms = edge[0];
    for (int i = 0; i < n; i++) out->len[i] = (uint16_t)(edge[i + 1] - edge[i]);
}

/* ---- one station ----------------------------------------------------------- */

const lap_cw_letter_t *lap_cw_at(const lap_cw_station_t *s, uint32_t k)
{
    return k >= s->letters || k >= LAP_CW_KEEP ? NULL : &s->ring[(s->letters - 1 - k) % LAP_CW_KEEP];
}

static void turn(struct lap_cw_reader *r, float hz, float rate, uint32_t per_ms)
{
    const float w = hz / rate;
    r->tone = hz;
    for (uint32_t i = 0; i < per_ms; i++) { r->turns[2 * i] = cosf(-6.2831853f * w * (float)i); r->turns[2 * i + 1] = sinf(-6.2831853f * w * (float)i); }
    float whole = w * (float)per_ms;
    whole -= (float)(int32_t)whole;
    r->wr = cosf(-6.2831853f * whole); r->wi = sinf(-6.2831853f * whole);
    r->pr = 1; r->pi = 0;
}
static void slow(struct lap_cw_reader *r, float hz)
{
    r->fine_r = cosf(-6.2831853e-3f * hz);
    r->fine_i = sinf(-6.2831853e-3f * hz);
}
static void millisecond(struct lap_cw_reader *r, float x, float y)
{
    /* 64 steps a unit, and the sums may wrap: only differences are used */
    const float a = x * r->fr - y * r->fi, b = x * r->fi + y * r->fr, n = r->fr * r->fine_r - r->fi * r->fine_i;
    r->fi = r->fr * r->fine_i + r->fi * r->fine_r;
    r->fr = n;
    const float m = 1.5f - 0.5f * (r->fr * r->fr + r->fi * r->fi);
    r->fr *= m; r->fi *= m;
    const uint32_t cr = r->cr[r->now & (MS - 1)] + (uint32_t)(int32_t)(a * 64), ci = r->ci[r->now & (MS - 1)] + (uint32_t)(int32_t)(b * 64);
    r->now++;
    r->cr[r->now & (MS - 1)] = cr; r->ci[r->now & (MS - 1)] = ci;
    if (r->now - r->first > MS - 8) r->first = r->now - (MS - 8);
}
/* Mixes what is waiting, `most` pairs of it. */
static void mix(lap_cw_t *c, struct lap_cw_reader *r, uint32_t most)
{
    if (c->head - r->pos > c->cap - c->block) {     /* it fell behind: the time goes on, the samples are lost */
        const uint64_t to = c->head - c->cap + 2 * c->block;
        while (r->pos + c->per_ms <= to) { millisecond(r, 0, 0); r->pos += c->per_ms; }
        r->acc = 0; r->ar = r->ai = 0;
    }
    while (most && r->pos < c->head) {
        const uint32_t at = (uint32_t)(r->pos % c->cap), in = at % c->block;
        uint32_t n = c->block - in;
        if (n > c->head - r->pos) n = (uint32_t)(c->head - r->pos);
        if (n > c->per_ms - r->acc) n = c->per_ms - r->acc;
        if (n > most) n = most;
        const int8_t *v = c->past + 2 * at;
        const float *w = r->turns + 2 * r->acc;
        /* four sums, so that none has to wait for the one before it */
        float xr = 0, xi = 0, yr = 0, yi = 0;
        uint32_t i = n >> 1;
        for (; i; i--, v += 4, w += 4) {
            const float x0 = v[0], y0 = v[1], x1 = v[2], y1 = v[3];
            xr += x0 * w[0]; xi += x0 * w[1]; yi += y0 * w[1]; yr += y0 * w[0];
            xr += x1 * w[2]; xi += x1 * w[3]; yi += y1 * w[3]; yr += y1 * w[2];
        }
        if (n & 1) { const float x = v[0], y = v[1]; xr += x * w[0]; xi += x * w[1]; yi += y * w[1]; yr += y * w[0]; }
        const float scale = (float)(1 << c->shift[at / c->block]);
        r->ar += (xr - yi) * scale; r->ai += (xi + yr) * scale;
        r->pos += n; r->acc += n; most -= n;
        if (r->acc < c->per_ms) continue;
        const float k = 1.0f / (float)c->per_ms, x = r->ar * k, y = r->ai * k, pr = r->pr, pi = r->pi, qr = pr * r->wr - pi * r->wi, qi = pr * r->wi + pi * r->wr,
                    m = 1.5f - 0.5f * (qr * qr + qi * qi);
        millisecond(r, x * pr - y * pi, x * pi + y * pr);
        r->pr = qr * m; r->pi = qi * m;
        r->ar = r->ai = 0; r->acc = 0;
    }
}
static float energy(const struct lap_cw_reader *r, int32_t a, int32_t b)       /* mean amplitude squared, units */
{
    const float x = (float)(int32_t)(r->cr[b & (MS - 1)] - r->cr[a & (MS - 1)]), y = (float)(int32_t)(r->ci[b & (MS - 1)] - r->ci[a & (MS - 1)]), n = 64.0f * (float)(b - a);
    return (x * x + y * y) / (n * n);
}
/* The tone to a hertz or so: the turn at which pieces of 40 ms hold the most energy. */
static float centre(const struct lap_cw_reader *r, int32_t from, int32_t to)
{
    float e[17], best = 0;
    int at = 8;
    for (int i = 0; i < 17; i++) {
        const float w = -6.2831853e-3f * 5.0f * (float)(i - 8);
        /* pieces of 5 ms turned against each other are enough */
        float cs[8], sn[8];
        for (int j = 0; j < 8; j++) { cs[j] = cosf(w * 5 * (float)j); sn[j] = sinf(w * 5 * (float)j); }
        e[i] = 0;
        for (int32_t t = from; t + 40 <= to; t += 40) {
            float re = 0, im = 0;
            for (int j = 0; j < 8; j++) {
                const int32_t a = t + 5 * j, b = a + 5;
                const float x = (float)(int32_t)(r->cr[b & (MS - 1)] - r->cr[a & (MS - 1)]), y = (float)(int32_t)(r->ci[b & (MS - 1)] - r->ci[a & (MS - 1)]);
                re += x * cs[j] - y * sn[j];
                im += x * sn[j] + y * cs[j];
            }
            e[i] += re * re + im * im;
        }
        if (e[i] > best) { best = e[i]; at = i; }
    }
    float hz = 5.0f * (float)(at - 8);
    if (at > 0 && at < 16) {
        const float d = e[at - 1] - 2 * e[at] + e[at + 1];
        if (d < 0) hz += 2.5f * (e[at - 1] - e[at + 1]) / d;
    }
    /* Then by the phase from one piece of 20 ms to the next, and to the third: the longer
       way is finer, and long dots need it. */
    for (int lag = 20; lag <= 60; lag += 40) {
        const float cs = cosf(-6.2831853e-3f * hz * (float)lag), sn = sinf(-6.2831853e-3f * hz * (float)lag);
        float re = 0, im = 0;
        for (int32_t a = from; a + lag + 20 <= to; a += 10) {
            const int32_t b = a + lag;
            const float x0 = (float)(int32_t)(r->cr[(a + 20) & (MS - 1)] - r->cr[a & (MS - 1)]), y0 = (float)(int32_t)(r->ci[(a + 20) & (MS - 1)] - r->ci[a & (MS - 1)]);
            const float x1 = (float)(int32_t)(r->cr[(b + 20) & (MS - 1)] - r->cr[b & (MS - 1)]), y1 = (float)(int32_t)(r->ci[(b + 20) & (MS - 1)] - r->ci[b & (MS - 1)]);
            re += x0 * x1 + y0 * y1;
            im += x0 * y1 - y0 * x1;
        }
        const float off = atan2f(re * sn + im * cs, re * cs - im * sn) / (6.2831853e-3f * (float)lag);
        if (off > -8 && off < 8) hz += off;
    }
    return hz;
}
/* Two kinds of 30 ms pieces, with and without the tone: how strong it is, and how much of the time it is there. */
static void strength(struct lap_cw_reader *r, int32_t from, int32_t to)
{
    const float n = r->noise / 30;
    float top = 0;
    for (int32_t t = from; t + 30 <= to; t += 15) { const float e = energy(r, t, t + 30); if (e > top) top = e; }
    float a = top * 0.7f;
    r->duty = 0;
    for (int turn = 0; turn < 5; turn++) {
        float s = 0, w = 0, all = 0;
        const float q = a / n;
        for (int32_t t = from; t + 30 <= to; t += 15) {
            const float e = energy(r, t, t + 30), v = log_i0(2 * root(a * e) / n) - q, p = v > 20 ? 1 : v < -20 ? 0 : 1 / (1 + expf(-v));
            s += p * e; w += p; all++;
        }
        if (w < 1) break;
        a = s / w - n;
        r->duty = w / all;
        if (a < n * 0.05f) a = n * 0.05f;
    }
    r->amp = root(a);
}

static const float WPM[SPEEDS] = { 9, 11.3f, 14, 17.5f, 22, 27.5f, 34, 42, 52 };

/* This is something else: its place is left alone for a minute. */
static void tell_off(lap_cw_t *c, struct lap_cw_reader *r, lap_cw_station_t *s)
{
    s->state = LAP_CW_OTHER;
    r->off = true;
    c->refused += c->refused < 12;
    const int b = (int)(s->hz / c->bin_hz + (float)c->nfft / 2 + 0.5f);
    for (int k = b - 4; k <= b + 4; k++) if (k >= 0 && k < c->nfft) c->ban[k] = 240;
}
/* It came on and stayed on: a carrier. */
static bool stays(struct lap_cw_reader *r, lap_cw_station_t *s)
{
    const float amp = r->amp;
    if (r->now - r->first < 3000) return false;
    strength(r, r->now - 3000, r->now);
    if (r->duty <= 0.97f || r->amp * r->amp * 60 < 6 * r->noise) { r->amp = amp; return false; }
    s->state = LAP_CW_CARRIER;
    s->letters = 0;
    s->nnext = 0;
    r->runs = false;
    r->try_ms = r->now + 4000;
    return true;
}
static void settle(lap_cw_t *c, struct lap_cw_reader *r, lap_cw_station_t *s, bool all)
{
    bench_t *w = c->bench;
    trellis_t *t = &r->tr;
    static found_t f[80];
    float best;
    const int n = row(t, f, 80, &best, WORDS);
    int far = 0;
    if (n) far = back(t, f[n - 1].from) + 8;
    if (far > LONG - 70) far = LONG - 70;
    ahead(t, w, far);
    s->nnext = 0;
    for (int i = n - 1; i >= 0; i--) {
        const int age = back(t, f[i].to);
        if (t->at[f[i].from] < r->said_ms || back(t, f[i].from) > far) continue;
        lap_cw_letter_t x;
        memset(&x, 0, sizeof(x));
        parts(r, t, w, &f[i], &x);
        float p = sure(t, w, &f[i], far);
        /* the samples begin so shortly before it that some of it may be missing */
        if (!s->letters && p > 0.5f && (float)(x.at_ms - r->begin_ms) < 2.2f * t->t) p = 0.5f;
        x.sure = (uint8_t)(p * 100 + 0.5f);
        if ((age < LAG && !all) || (r->over_ms && !all)) {
            if (s->nnext < LAP_CW_NEXT) s->next[s->nnext++] = x;
            continue;
        }
        const int32_t end = t->at[f[i].to];
        r->said_ms = end;
        if (p < 0.2f) continue;
        /* one that is doubtful and stands alone after a pause is the noise between two overs */
        if (p < 0.5f && s->letters && (float)(x.at_ms - s->last_ms) > 14 * t->t) continue;
        s->ring[s->letters++ % LAP_CW_KEEP] = x;
        s->last_ms = end;
        r->trust += 0.12f * (p - r->trust);
        r->since++;
        {
            const char *code = CODES[tree.code[f[i].node] - 1].code;
            float z = 0;
            for (int k = 0; k < x.parts; k++) {
                const float u = (float)x.len[k] * UNIT / t->t;
                z += k & 1 ? square((u - UNIT) / 2.0f) : code[k / 2] == '.' ? square((u - UNIT) / 1.7f) : square((u - 3 * UNIT) / 4.0f);
                if (!(k & 1)) *(code[k / 2] == '.' ? &r->dots : &r->dashes) += 1;
            }
            r->rough += 0.05f * (z / (float)x.parts - r->rough);
        }
        if (!(s->letters % 24)) { r->dots /= 2; r->dashes /= 2; }
        if (p < 0.8f) continue;
        r->certain++;
        if (r->trust > 0.6f) r->sound = s->letters;
        /* It is known well enough to learn from: speed, level and tone. */
        const char *code = CODES[tree.code[f[i].node] - 1].code;
        int units = 0, ms = 0;
        float e = 0, turned = 0;
        int32_t at = x.at_ms;
        for (int k = 0; k < x.parts; k++) {
            const int u = k & 1 || code[k / 2] == '.' ? 1 : 3, b = at + x.len[k];
            units += u; ms += x.len[k];
            if (!(k & 1)) {
                e += energy(r, at, b) * (float)x.len[k];
                if (u == 3) {
                    const int32_t h = x.len[k] / 2;
                    const float x0 = (float)(int32_t)(r->cr[(at + h) & (MS - 1)] - r->cr[at & (MS - 1)]), y0 = (float)(int32_t)(r->ci[(at + h) & (MS - 1)] - r->ci[at & (MS - 1)]);
                    const float x1 = (float)(int32_t)(r->cr[b & (MS - 1)] - r->cr[(at + h) & (MS - 1)]), y1 = (float)(int32_t)(r->ci[b & (MS - 1)] - r->ci[(at + h) & (MS - 1)]);
                    turned = atan2f(x0 * y1 - y0 * x1, x0 * x1 + y0 * y1) / 6.2831853e-3f / (float)h;
                }
            }
            at = b;
        }
        int on_ms = 0;
        for (int k = 0; k < x.parts; k += 2) on_ms += x.len[k];
        e = e / (float)on_ms - r->noise / t->t;
        if (e > 0) {
            const float off = (root(e) - r->amp) / r->amp;
            r->sway += 0.12f * ((off < 0 ? -off : off > 1 ? 1 : off) - r->sway);
            r->amp += 0.2f * off * r->amp;
        }
        const float dot = (float)ms / (float)units, part = units > 6 ? 0.2f : 0.03f * (float)units;
        if (dot > 0.7f * t->t && dot < 1.4f * t->t) t->t += part * (dot - t->t);
        if (t->t < 20) t->t = 20;
        if (t->t > 170) t->t = 170;
        if (s->letters == 6) { r->t0 += s->drift_hz; s->drift_hz = 0; }     /* that was the first guess, no drift */
        if (turned > -12 && turned < 12 && turned != 0) { s->drift_hz += 0.15f * turned; slow(r, r->t0 + s->drift_hz); }
    }
    level(t, r->amp, r->noise, r->sway, true);
    s->wpm = 1200.0f / t->t;
    /* Is this Morse at all? A signal this strong would be read with certainty, a hand
       keeps its lengths to a degree, and a text has dots and dashes. Until that is
       shown the letters are kept but the station is not said to be read. */
    const float clear = r->amp * r->amp * t->t / r->noise, fades = r->sway > 0.15f ? 0.5f * (r->sway - 0.15f) : 0,
                need = (clear < 8 ? 0.45f : clear > 25 ? 0.62f : 0.45f + (clear - 8) * 0.01f) - (fades < 0.12f ? fades : 0.12f);
    const bool may = r->trust > need && r->rough < 1.05f && t->t > 22.5f && (t->t > 30 || s->snr_db > 6), fits = may && r->dots && r->dashes && r->certain >= 3;
    const uint32_t some = s->letters - r->from_letter;
    if (s->state != LAP_CW_READS && some >= 3 && some < 5 && fits && r->now - s->last_ms > 2500 && r->trust > 0.85f) s->state = LAP_CW_READS;
    const bool lame = (r->dots > 24 && !r->dashes) || (r->dashes > 12 && !r->dots);     /* that is a wrong speed */
    if (some < 5 && !lame) return;
    if (fits) { s->state = LAP_CW_READS; return; }
    if (may && !lame && some < 12 && s->state != LAP_CW_READS) return;       /* too early to say */
    s->nnext = 0;
    if (s->state == LAP_CW_READS && r->sound >= 5) {
        /* It was Morse and something else came after it: what was read stays, the rest is taken back. */
        s->letters = r->sound;
        r->runs = false;
        r->try_ms = r->now + 4000;
        return;
    }
    s->letters = 0;
    if (stays(r, s)) return;
    if (!r->again && s->snr_db > 0 && !c->refused) {   /* the speed may have been a wrong guess: once more before it is told off */
        r->again = true;
        r->not_fast = t->t < 33;
        r->runs = false;
        r->said_ms = r->first;
        r->try_ms = r->now;
        return;
    }
    tell_off(c, r, s);
}

static void figures(const lap_cw_t *c, const struct lap_cw_reader *r, lap_cw_station_t *s)
{
    (void)c;
    const float a = r->amp * r->amp;
    s->level_db = 4.3429448f * logf(a / (32768.0f * 32768.0f) + 1e-20f);
    s->snr_db = 4.3429448f * logf(a / (r->noise * 0.5f) + 1e-20f);      /* noise is a hertz times 1000 */
    s->hz = r->tone + r->t0 + s->drift_hz;
}

/* The dot between the three speeds that fit best. */
static float speed(const struct lap_cw_reader *r)
{
    const float a = r->score[SPEEDS], b = r->score[r->best], d = r->score[SPEEDS + 1], k = a - 2 * b + d, dot = 1200.0f / WPM[r->best];
    if (a > b && a >= d) return dot * 0.9f;
    if (d > b) return dot * 1.11f;
    return k < 0 ? dot * (1 + 0.105f * 0.5f * (a - d) / k) : dot;
}
/* Tries one speed, or as many steps of it as may be. */
static void try_speed(lap_cw_t *c, int i, int most)
{
    struct lap_cw_reader *r = &c->r[i];
    lap_cw_station_t *s = &c->st[i];
    bench_t *w = c->bench;
    /* the nine, then one on each side of the best */
    const float dot = r->step <= SPEEDS ? 1200.0f / WPM[r->step - 1] : 1200.0f / WPM[r->best] * (r->step == SPEEDS + 1 ? 0.9f : 1.11f);
    if (!w->going) {
        begin(&w->tr, r->from_ms, dot);
        level(&w->tr, r->amp, r->noise, 0, false);
        w->going = true;
    }
    const int32_t ahead = reach(&w->tr);
    for (; reached(&w->tr) + ahead < r->to_ms; most--) {
        if (!most) return;
        half_step(r, &w->tr);
    }
    w->going = false;
    if (c->owed) c->owed--;
    c->guess -= (int32_t)w->tr.k;
    static found_t f[80];
    const int n = row(&w->tr, f, 80, &r->score[r->step - 1], WORDS2);
    /* Three times too fast the dots turn into T, M and O. That fits nearly as well,
       and nobody sends a text of hardly anything but E, T, I and M. */
    int plain = 0;
    for (int k = 0; k < n; k++) { const char *code = CODES[tree.code[f[k].node] - 1].code; plain += !code[1] || (code[1] == code[0] && !code[2]); }
    if (n >= 4 && plain * 2 > n) r->score[r->step - 1] -= 2.0f * (float)(2 * plain - n);
    if (r->step == SPEEDS) {
        r->best = 0;
        /* A rough hand fits badly at its own speed and somewhat better at twice that, where the marks
           can be cut to pieces: a faster one has to be better by more than a little. */
        for (int k = 1; k < SPEEDS; k++) {
            if (r->not_fast && WPM[k] > 27) break;
            if (r->score[k] * (1 - 0.007f * (float)k) > r->score[r->best] * (1 - 0.007f * (float)r->best)) r->best = k;
        }
    }
    if (r->step++ < SPEEDS + 2) return;
    r->step = 0;
    w->owner = -1;
    const int best = r->best;
    const bool good = r->score[best] > 14;
    if (!r->runs) {
        r->tries++;
        if (!good || r->duty > 0.97f) {
            const float q = r->amp * r->amp * 100 / r->noise;       /* 100 ms of it against the noise */
            if (r->again && !s->letters && r->duty <= 0.97f) { tell_off(c, r, s); return; }
            if (s->letters) ;
            else if (r->duty > 0.97f && q > 8) s->state = LAP_CW_CARRIER;
            else if (r->tries >= 3 && q > 12 && r->duty > 0.03f) s->state = LAP_CW_OTHER;
            r->try_ms = r->now + (r->tries < 3 ? 1500 : 4000);
            return;
        }
        r->runs = true;
        if (!s->letters) s->state = LAP_CW_NEW;
        r->certain = 0;
        if (r->said_ms < r->from_ms) r->said_ms = r->from_ms;
        r->begin_ms = r->from_ms;
        r->over_ms = r->now;    /* a second look when there is more of it */
        r->trust = 0.85f;
        r->sway = 0.12f;
        r->rough = 0.5f;
        r->dots = r->dashes = 0;
        r->from_letter = s->letters;
    } else {
        r->over_ms = 0;
        r->since = 0;
        r->trust = 0.85f;
        const float ratio = speed(r) / r->tr.t;
        /* the speed it has still fits: go on with it */
        if (!good || (ratio > 0.9f && ratio < 1.1f)) return;
        if (r->said_ms < r->from_ms) r->said_ms = r->from_ms;
    }
    const float dot_ms = speed(r);
    begin(&r->tr, r->from_ms, dot_ms);
    level(&r->tr, r->amp, r->noise, r->sway, true);
}
static void look(lap_cw_t *c, int i)
{
    struct lap_cw_reader *r = &c->r[i];
    lap_cw_station_t *s = &c->st[i];
    bench_t *w = c->bench;
    if (r->step) {                                  /* one speed at a time, and where nothing was Morse not in every call */
        if (c->later) { c->owed += c->owed < 24; return; }
        if (c->refused >= 2 && c->turn % 3) return;
        try_speed(c, i, 1 << 30);
        return;
    }
    if (!r->runs) {
        /* one that was no use before waits until there is plenty */
        if (r->now < r->try_ms || w->owner >= 0 || c->guess <= (r->tries ? GUESS_KEPT / 4 : 0)) return;
        /* Voice and data give a peak after the other: only so many are tried at once. */
        int unsure = 0;
        for (int k = 0; k < LAP_CW_MAX; k++) unsure += c->r[k].runs && c->st[k].state == LAP_CW_NEW;
        if (unsure >= (c->refused >= 2 ? 2 : 6)) return;
        r->to_ms = r->now;
        r->from_ms = r->now - 7000 > r->first ? r->now - 7000 : r->first;
        if (s->state == LAP_CW_NEW && !r->tries) {
            const float hz = centre(r, r->from_ms, r->now);
            if (hz > -30 && hz < 30) {                  /* what is there already is turned as well */
                r->t0 += hz;
                slow(r, r->t0);
                const float cs = cosf(-6.2831853e-3f * hz), sn = sinf(-6.2831853e-3f * hz);
                float pr = 1, pi = 0;
                uint32_t cr = r->cr[r->first & (MS - 1)], ci = r->ci[r->first & (MS - 1)], or = cr, oi = ci;
                for (int32_t t = r->first + 1; t <= r->now; t++) {
                    const float x = (float)(int32_t)(r->cr[t & (MS - 1)] - or), y = (float)(int32_t)(r->ci[t & (MS - 1)] - oi), q = pr * cs - pi * sn;
                    or = r->cr[t & (MS - 1)]; oi = r->ci[t & (MS - 1)];
                    cr += (uint32_t)(int32_t)(x * pr - y * pi); ci += (uint32_t)(int32_t)(x * pi + y * pr);
                    r->cr[t & (MS - 1)] = cr; r->ci[t & (MS - 1)] = ci;
                    pi = pr * sn + pi * cs; pr = q;
                    if (!(t & 63)) { const float m = 1.5f - 0.5f * (pr * pr + pi * pi); pr *= m; pi *= m; }
                }
                const float x = r->fr;
                r->fr = x * pr - r->fi * pi; r->fi = x * pi + r->fi * pr;
            }
        }
        strength(r, r->from_ms, r->now);
        figures(c, r, s);
        if (r->amp * r->amp * 60 < 6 * r->noise || r->duty < 0.02f) {   /* nothing that could be read */
            r->tries++;
            r->try_ms = r->now + 700;
            return;
        }
        w->owner = i;
        c->owed = 0;
        r->step = 1;
        return;
    }
    /* After a new speed it starts seconds back: not all of that in one call, or the samples wait. */
    if (!run_to(r, &r->tr, r->now, c->later ? 160 : 1 << 30)) return;
    if ((c->turn + i) & 7) return;      /* three times a second is enough for the eye */
    if (s->state == LAP_CW_NEW && !((c->turn + i) & 31) && stays(r, s)) return;
    settle(c, r, s, false);
    figures(c, r, s);
    /* A new over, or letters that fit badly: is it still the same speed? Until that is known they can change. */
    const float dot = r->tr.t;
    if (!s->nnext && r->now - s->last_ms > 1200 + (int32_t)(25 * dot)) {
        r->over_ms = r->now;            /* a letter may be on its way, so not from now but from a while ago */
        r->begin_ms = r->now - (int32_t)(25 * dot);
    }
    if (((r->over_ms && r->now - r->over_ms > 2500) || (r->trust < 0.65f && r->since > 6)) && w->owner < 0 && c->guess > (s->state == LAP_CW_READS ? -GUESS_KEPT : r->checks ? GUESS_KEPT / 4 : 0)) {
        r->to_ms = r->now;
        r->from_ms = r->over_ms ? r->begin_ms : r->now - 5000;
        /* a new over from its first mark on: what is cut off here is read as another letter */
        const int32_t most = c->refused >= 2 ? 6500 : 7200;
        if (r->from_ms < r->now - most) r->from_ms = r->now - most;
        if (r->from_ms < r->first) r->from_ms = r->first;
        const float was = r->amp;
        strength(r, r->from_ms, r->now);
        /* in silence that finds the noise */
        if (r->duty < 0.05f) r->amp = was;
        r->checks += s->state != LAP_CW_READS;
        if (r->amp < 0.4f * was) r->amp = 0.4f * was;
        w->owner = i;
        c->owed = 0;
        r->step = 1;
    }
}

/* ---- the band ---------------------------------------------------------------- */

static void spectrum(lap_cw_t *c)
{
    const int n = c->nfft, parts_n = n / 1024;
    uint32_t at = (uint32_t)(c->looked % c->cap);
    const float *window = c->window;
    for (int i = 0, p = 0, q = 0; i < n;) {         /* a block at a time, each has its own scale */
        const float k = (float)(1 << c->shift[at / c->block]);
        int m = (int)(c->block - at % c->block);
        if (m > n - i) m = n - i;
        const int8_t *v = c->past + 2 * at;
        i += m; at += (uint32_t)m;
        if (at == c->cap) at = 0;
        for (; m; m--, v += 2) {
            const float w = *window++ * k;
            c->re[p + q] = (float)v[0] * w;
            c->im[p + q] = (float)v[1] * w;
            if ((p += 1024) == n) { p = 0; q++; }
        }
    }
    for (int p = 0; p < parts_n; p++) lap_fft_run(c->fft, c->re + p * 1024, c->im + p * 1024);
    const float keep = c->frames < 32 ? 1.0f / (float)(c->frames + 1) : 1.0f / 32;
    c->frames++;
    for (int k = 0; k < 1024; k++) {
        float xr[4], xi[4], a[4], b[4];
        xr[0] = c->re[k]; xi[0] = c->im[k];
        for (int p = 1; p < parts_n; p++) {
            const float u = c->re[p * 1024 + k], v = c->im[p * 1024 + k], cs = c->tc[p * k], sn = c->ts[p * k];
            xr[p] = u * cs - v * sn;
            xi[p] = u * sn + v * cs;
        }
        if (parts_n == 4) {
            const float pr = xr[0] + xr[2], pi = xi[0] + xi[2], qr = xr[1] + xr[3], qi = xi[1] + xi[3], mr = xr[0] - xr[2], mi = xi[0] - xi[2], nr = xr[1] - xr[3], ni = xi[1] - xi[3];
            a[0] = pr + qr; b[0] = pi + qi;
            a[1] = mr + ni; b[1] = mi - nr;
            a[2] = pr - qr; b[2] = pi - qi;
            a[3] = mr - ni; b[3] = mi + nr;
        } else if (parts_n == 2) { a[0] = xr[0] + xr[1]; b[0] = xi[0] + xi[1]; a[1] = xr[0] - xr[1]; b[1] = xi[0] - xi[1]; }
        else { a[0] = xr[0]; b[0] = xi[0]; }
        for (int m = 0; m < parts_n; m++) {
            float *to = &c->avg[(k + 1024 * m + n / 2) & (n - 1)];
            *to += keep * (a[m] * a[m] + b[m] * b[m] - *to);
        }
    }
}
/* The one that would stand at place k if they were sorted. They lose their order. */
static float in_order(float *v, int n, int k)
{
    int lo = 0, hi = n - 1;
    while (lo < hi) {
        const float x = v[k];
        int i = lo, j = hi;
        while (i <= j) {
            while (v[i] < x) i++;
            while (v[j] > x) j--;
            if (i <= j) { const float y = v[i]; v[i++] = v[j]; v[j--] = y; }
        }
        if (j < k) lo = i;
        if (k < i) hi = j;
    }
    return v[k];
}
static void ground(lap_cw_t *c)
{
    float v[65];
    for (int i = 0; i < c->nfft / 32; i++) {
        int n = 0;
        for (int k = i * 32 - 16; k <= i * 32 + 48; k++) if (k >= 0 && k < c->nfft) v[n++] = c->avg[k];
        c->floor[i] = in_order(v, n, n * 2 / 5) + 1e-20f;
    }
}
static void drop(lap_cw_t *c, int i, int32_t ms)
{
    if (ms) {
        int old = 0;
        for (int k = 1; k < 8; k++) if (c->not_now[k].until_ms < c->not_now[old].until_ms) old = k;
        c->not_now[old].hz = c->st[i].hz;
        c->not_now[old].until_ms = c->now_ms + ms;
    }
    bench_t *w = c->bench;
    if (w->owner == i) { w->owner = -1; w->going = false; }
    c->st[i].state = LAP_CW_FREE;
}
/* The last letters of both are the same ones at the same moments. */
static bool same_keying(const lap_cw_station_t *a, const lap_cw_station_t *b)
{
    int hits = 0;
    for (uint32_t i = 0; i < 6; i++) {
        const lap_cw_letter_t *x = lap_cw_at(a, i);
        for (uint32_t k = 0; x && k < 9; k++) {
            const lap_cw_letter_t *y = lap_cw_at(b, k);
            if (y && y->c == x->c && y->at_ms - x->at_ms < 40 && x->at_ms - y->at_ms < 40) { hits++; break; }
        }
    }
    return hits >= 4;
}
/* Compare the carrier and its sidebands against the local noise. The
   strongest bin may lie just across a bin boundary. */
static float peak_over_noise(const lap_cw_t *c, float hz)
{
    const int m = (int)(hz / c->bin_hz + (float)c->nfft / 2 + 0.5f);
    if (m < 1 || m >= c->nfft - 1) return 0;
    float v = c->avg[m];
    if (c->avg[m - 1] > v) v = c->avg[m - 1];
    if (c->avg[m + 1] > v) v = c->avg[m + 1];
    return v / c->floor[m / 32];
}
/* A keyed tone on a carrier, as a repeater or a beacon sends its call, stands to both
   sides of the carrier, with FM several times. All of them key as one: the strongest
   stays, and it knows the carrier it belongs to. */
static void twins(lap_cw_t *c)
{
    for (int i = 0; i < LAP_CW_MAX; i++) for (int k = 0; k < LAP_CW_MAX; k++) {
        lap_cw_station_t *a = &c->st[i], *b = &c->st[k];
        if (i == k || a->state != LAP_CW_READS || b->state != LAP_CW_READS || a->snr_db < b->snr_db) continue;
        const float d = fabsf(a->hz - b->hz);
        if (d > 8000 || !same_keying(a, b)) continue;
        struct lap_cw_reader *r = &c->r[i];
        if (a->tone_hz <= 0) { r->low = r->high = a->hz; a->tone_hz = d; }
        if (b->hz < r->low) r->low = b->hz;
        if (b->hz > r->high) r->high = b->hz;
        a->carrier_hz = (r->low + r->high) / 2;
        if (d < a->tone_hz) a->tone_hz = d;
        /* Readers finish in different orders. A first and an opposite
           second harmonic are three tones apart. Check the intervening
           carrier and both first sidebands before dropping other readers. */
        const float width = r->high - r->low;
        float best = 4;
        for (int steps = 2; steps <= 4; steps++) {
            const float tone = width / steps;
            if (tone < 3 * c->bin_hz) break;
            for (int j = 1; j < steps; j++) {
                const float center = r->low + j * tone;
                const float power = peak_over_noise(c, center);
                if (power > best && peak_over_noise(c, center - tone) > 4 && peak_over_noise(c, center + tone) > 4) {
                    a->carrier_hz = center;
                    a->tone_hz = tone;
                    best = power;
                }
            }
        }
        if (a->tone_hz <= 0) continue;
        /* the carrier is a whole number of tones away from each of them, and never one of them */
        const float x = (a->carrier_hz - a->hz) / a->tone_hz, y = fabsf(x);
        int whole = (int)(y + 0.49f);
        if (whole < 1) whole = 1;
        a->carrier_hz = a->hz + (x < 0 ? -(float)whole : (float)whole) * a->tone_hz;
        drop(c, k, 0);
        for (int q = 0; q < LAP_CW_MAX; q++) {
            if (q == i || c->st[q].state == LAP_CW_FREE) continue;
            /* FM carrier power falls as the sidebands appear. That inverse
               keying can already have produced bogus letters at the center. */
            const float offset = fabsf(c->st[q].hz - a->carrier_hz);
            if ((best > 4 && offset < c->bin_hz) ||
                ((c->st[q].state == LAP_CW_NEW || c->st[q].state == LAP_CW_OTHER) && offset < 5 * a->tone_hz))
                drop(c, q, 0);
        }
    }
}
static void search(lap_cw_t *c)
{
    const int n = c->nfft, edge = n / 50;
    /* the readers first: what is under them, and whether there is still something */
    for (int i = 0; i < LAP_CW_MAX; i++) {
        lap_cw_station_t *s = &c->st[i];
        if (s->state == LAP_CW_FREE) continue;
        const int b = (int)(s->hz / c->bin_hz + (float)n / 2 + 0.5f);
        const float f = c->floor[(b < 0 ? 0 : b >= n ? n - 1 : b) / 32] * 32768.0f * 32768.0f / (1.5f * c->bin_hz) * 1000.0f;
        struct lap_cw_reader *r = &c->r[i];
        r->noise = r->noise > 0 ? r->noise + 0.2f * (f - r->noise) : f;
        if (r->noise < 0.02f) r->noise = 0.02f;                         /* what rounding leaves */
        if ((s->state == LAP_CW_NEW || s->state == LAP_CW_OTHER) && !s->letters && !s->tone_hz && b >= 4 && b < n - 4) {
            /* found by the clicks of a strong one that had just begun: its tone is a bin or more
               beside this place, and as long as this one stands here it is not looked for */
            int top = b;
            for (int k = b - 3; k <= b + 3; k++) if (c->avg[k] > c->avg[top]) top = k;
            if (fabsf((float)(top - n / 2) * c->bin_hz - s->hz) > 1.4f * c->bin_hz && c->avg[top] > 4 * c->avg[b]) {
                for (int k = b - 4; k <= b + 4; k++) c->ban[k] = 0;
                drop(c, i, 0);
                continue;
            }
        }
        const int32_t quiet = c->now_ms - s->last_ms;
        if (r->off) {
            if (quiet > 15000) drop(c, i, 0);
        } else if (!r->runs && s->state != LAP_CW_READS) {
            float top = 0;
            for (int k = b - 2; k <= b + 2; k++) if (k >= 0 && k < n && c->avg[k] > top) top = c->avg[k];
            if (top > 1.8f * c->floor[b / 32]) s->last_ms = c->now_ms;
            else if (quiet > 6000 && r->tries >= 2) drop(c, i, 2000);
        } else if (quiet > (s->state != LAP_CW_READS ? 12000 : s->letters < 5 ? 40000 : 300000)) drop(c, i, 0);
    }
    twins(c);
    for (int k = 0; k < n; k++) if (c->ban[k]) c->ban[k]--;
    /* After a row of refusals this band is no place for Morse, or not all of it: go on
       with less, so that voice and data do not eat the time of the app. */
    if (c->now_ms - c->calmer_ms > 8000) { c->calmer_ms = c->now_ms; if (c->refused) c->refused--; }
    int unsure = 0, held = 0;
    for (int i = 0; i < LAP_CW_MAX; i++) {
        unsure += c->st[i].state == LAP_CW_NEW || c->st[i].state == LAP_CW_OTHER;
        held += c->st[i].state != LAP_CW_FREE;
    }
    if ((c->refused >= 2 && unsure >= 2) || (c->most > 0 && held >= c->most)) return;
    /* the strongest peak that has no reader */
    const float need = 1.0f + 4.7f / root((float)(c->frames < 32 ? c->frames : 32));
    /* A tone stands alone. Voice and data are a hill that lifts the floor itself and has
       small peaks all over: on a hill only what stands out by far is worth a try. */
    float calm = 0;
    for (int i = 0, m = n / 32; i < m; i++) {
        int below = 0;
        for (int j = 0; j < m; j++) below += c->floor[j] < c->floor[i] || (c->floor[j] == c->floor[i] && j < i);
        if (below == m * 3 / 10) calm = c->floor[i];
    }
    int best = -1;
    float top = 0;
    for (int k = edge; k < n - edge; k++) {
        const float f = c->floor[k / 32], v = c->avg[k];
        if (v < (f > 5 * calm ? 10.0f : need) * f || v <= top * f || c->ban[k]) continue;
        if (v < c->avg[k - 1] || v < c->avg[k + 1] || v < c->avg[k - 2] || v < c->avg[k + 2]) continue;
        const float hz = ((float)(k - n / 2)) * c->bin_hz;
        bool taken = false;
        for (int i = 0; i < LAP_CW_MAX && !taken; i++) {
            if (c->st[i].state == LAP_CW_FREE) continue;
            const float d = fabsf(c->st[i].hz - hz);
            if (c->st[i].tone_hz > 0 && fabsf(c->st[i].carrier_hz - hz) < 6.5f * c->st[i].tone_hz) { taken = true; break; }
            const int b = (int)(c->st[i].hz / c->bin_hz + (float)n / 2 + 0.5f);
            /* next to a strong one its clicks and the skirt of the window stand out too */
            taken = d < 2.6f * c->bin_hz || (b >= 0 && b < n && d < 5000 && v < c->avg[b] * (d < 300 ? 0.02f : d < 800 ? 0.004f : 0.00025f));
        }
        for (int i = 0; i < 8 && !taken; i++) taken = c->not_now[i].until_ms > c->now_ms && fabsf(c->not_now[i].hz - hz) < 2 * c->bin_hz;
        if (taken) continue;
        best = k;
        top = v / f;
    }
    if (best < 0) return;
    int at = -1;
    for (int i = 0; i < LAP_CW_MAX && at < 0; i++) if (c->st[i].state == LAP_CW_FREE) at = i;
    if (at < 0) {               /* all are busy: one that says nothing makes room */
        int32_t old = 30000;
        for (int i = 0; i < LAP_CW_MAX; i++) {
            const lap_cw_station_t *s = &c->st[i];
            int b = (int)(s->hz / c->bin_hz + (float)n / 2 + 0.5f);
            if (b < 1) b = 1;
            if (b > n - 2) b = n - 2;
            const float level = c->avg[b] > c->avg[b - 1] ? c->avg[b] > c->avg[b + 1] ? c->avg[b] : c->avg[b + 1] : c->avg[b - 1] > c->avg[b + 1] ? c->avg[b - 1] : c->avg[b + 1];
            int32_t q = (s->state == LAP_CW_OTHER ? 500000 : 31000) + c->now_ms - s->found_ms;
            if (s->state == LAP_CW_READS) q = c->now_ms - s->last_ms;
            else if (s->state == LAP_CW_CARRIER) q = 30001 + (c->now_ms - s->found_ms) / 1024;
            else if (s->state == LAP_CW_NEW) q = c->r[i].runs || level * 3 > c->avg[best] ? 0 : 31000 + c->now_ms - s->found_ms;    /* a weak whistle */
            if (q > old) { old = q; at = i; }
        }
        if (at < 0) return;
        drop(c, at, c->st[at].state == LAP_CW_READS ? 0 : 60000);
    }
    struct lap_cw_reader *r = &c->r[at];
    lap_cw_station_t *s = &c->st[at];
    memset(r, 0, sizeof(*r));
    r->turns = c->turns + (size_t)at * 2 * c->per_ms;
    memset(s, 0, sizeof(*s));
    s->id = ++c->ids;
    s->state = LAP_CW_NEW;
    s->hz = (lap_fft_top(c->avg, n, best) - (float)(n / 2)) * c->bin_hz;
    r->noise = c->floor[best / 32] * 32768.0f * 32768.0f / (1.5f * c->bin_hz) * 1000.0f;
    turn(r, s->hz, (float)c->rate, c->per_ms);
    slow(r, 0);
    r->fr = 1;
    /* back to the oldest samples there are, 4 seconds at most */
    const uint64_t most = (uint64_t)c->rate * 3, kept = c->head < c->cap - 4 * c->block ? c->head : c->cap - 4 * c->block;
    r->pos = c->head - (kept < most ? kept : most);
    r->pos -= r->pos % c->per_ms;
    r->first = r->now = (int32_t)(r->pos / c->per_ms);
    s->found_ms = s->last_ms = c->now_ms;
    r->try_ms = c->now_ms;
    r->said_ms = r->first;
}

lap_cw_t *lap_cw_open(uint32_t rate)
{
    tables();
    if (rate < 32000 || rate > 400000) return NULL;
    lap_cw_t *c = calloc(1, sizeof(*c));
    if (!c) return NULL;
    c->rate = rate;
    c->per_ms = (rate + 500) / 1000;
    c->nfft = rate < 80000 ? 1024 : rate < 160000 ? 2048 : 4096;
    c->bin_hz = (float)rate / (float)c->nfft;
    c->block = 512;
    c->cap = (rate * 3 / c->block + 8) * c->block;
    c->hop = rate / 25;
    c->guess = GUESS_KEPT;
    c->past = malloc((size_t)c->cap * 2);
    c->shift = calloc(c->cap / c->block, 1);
    c->fill = malloc(c->block * 4);
    c->avg = calloc((size_t)c->nfft, 4);
    c->floor = calloc((size_t)c->nfft / 32, 4);
    c->ban = calloc((size_t)c->nfft, 1);
    c->re = malloc((size_t)c->nfft * 4);
    c->im = malloc((size_t)c->nfft * 4);
    c->window = malloc((size_t)c->nfft * 4);
    c->tc = malloc(3073 * 4);
    c->ts = malloc(3073 * 4);
    c->fft = malloc(sizeof(lap_fft_t));
    c->r = calloc(LAP_CW_MAX, sizeof(*c->r));
    c->turns = malloc((size_t)c->per_ms * LAP_CW_MAX * 8);
    c->bench = calloc(1, sizeof(bench_t));
    if (!c->past || !c->shift || !c->fill || !c->avg || !c->floor || !c->ban || !c->re || !c->im || !c->window || !c->tc || !c->ts || !c->fft || !c->r || !c->turns || !c->bench) {
        lap_cw_close(c);
        return NULL;
    }
    lap_fft_init(c->fft, 1024);
    for (int i = 0; i < c->nfft; i++) c->window[i] = (1.0f - cosf(6.2831853f * (float)i / (float)c->nfft)) / (float)c->nfft / 32768.0f;
    for (int i = 0; i < 3073; i++) { c->tc[i] = cosf(6.2831853f * (float)i / (float)c->nfft); c->ts[i] = -sinf(6.2831853f * (float)i / (float)c->nfft); }
    ((bench_t *)c->bench)->owner = -1;
    return c;
}
void lap_cw_close(lap_cw_t *c)
{
    if (!c) return;
    free(c->past); free(c->shift); free(c->fill); free(c->avg); free(c->floor); free(c->ban); free(c->re); free(c->im);
    free(c->window); free(c->tc); free(c->ts); free(c->fft); free(c->r); free(c->turns); free(c->bench);
    free(c);
}
void lap_cw_forget(lap_cw_t *c)
{
    for (int i = 0; i < LAP_CW_MAX; i++) c->st[i].state = LAP_CW_FREE;
    for (int i = 0; i < 8; i++) c->not_now[i].until_ms = 0;
    ((bench_t *)c->bench)->owner = -1;
    ((bench_t *)c->bench)->going = false;
    memset(c->ban, 0, (size_t)c->nfft);
    c->frames = c->refused = 0;
    c->looked = c->head;
    memset(c->past, 0, (size_t)c->cap * 2);         /* the old samples belong to another place */
}
/* A block to 8 bits a value, with one scale for all of it. */
static void put(lap_cw_t *c, const int16_t *v)
{
    const int m = 2 * (int)c->block;            /* a multiple of four */
    int top = 0;
    for (const int16_t *p = v; p < v + m; p += 4) {
        const int a = p[0], b = p[1], d = p[2], e = p[3];
        top |= (a ^ (a >> 31)) | (b ^ (b >> 31)) | (d ^ (d >> 31)) | (e ^ (e >> 31));
    }
    int sh = 0;
    while (top >> sh > 126) sh++;
    const uint32_t at = (uint32_t)(c->head % c->cap);
    int8_t *to = c->past + 2 * at, *const end = to + m;
    if (!sh) for (; to < end; to += 4, v += 4) { to[0] = (int8_t)v[0]; to[1] = (int8_t)v[1]; to[2] = (int8_t)v[2]; to[3] = (int8_t)v[3]; }
    else {
        /* halves away from zero on both sides, or the rounding would add a tone at 0 Hz */
        const int half = 1 << (sh - 1);
        for (; to < end; to += 4, v += 4) {
            const int a = v[0], b = v[1], d = v[2], e = v[3];
            to[0] = (int8_t)((a + half + (a >> 31)) >> sh); to[1] = (int8_t)((b + half + (b >> 31)) >> sh);
            to[2] = (int8_t)((d + half + (d >> 31)) >> sh); to[3] = (int8_t)((e + half + (e >> 31)) >> sh);
        }
    }
    c->shift[at / c->block] = (uint8_t)sh;
    c->head += c->block;
}
void lap_cw_feed(lap_cw_t *c, const int16_t *iq, int n)
{
    const int block = (int)c->block;
    while (n > 0) {
        if (!c->nfill && n >= block) { put(c, iq); iq += 2 * block; n -= block; continue; }
        int m = block - c->nfill;
        if (m > n) m = n;
        memcpy(c->fill + 2 * c->nfill, iq, (size_t)m * 4);
        c->nfill += m; iq += 2 * m; n -= m;
        if (c->nfill < block) return;
        put(c, c->fill);
        c->nfill = 0;
    }
}
void lap_cw_work(lap_cw_t *c)
{
    const int32_t was = c->now_ms;
    c->now_ms = (int32_t)(c->head / c->per_ms);
    c->guess += (c->now_ms - was) * (c->later ? GUESS / 2 : GUESS);
    if (c->guess > GUESS_KEPT) c->guess = GUESS_KEPT;
    if (c->head - c->looked > c->cap / 2) c->looked = c->head - c->rate / 4;
    while (c->looked + (uint32_t)c->nfft <= c->head) { spectrum(c); c->looked += c->hop; }
    if (c->frames >= 12 && c->now_ms - c->ruled_ms >= 250) { c->ruled_ms = c->now_ms; ground(c); search(c); }
    /* A new station has seconds to catch up with: a share of it a call, one after the other. */
    uint32_t spare = c->rate * 3 / 4;
    c->turn = (c->turn + 1) % LAP_CW_MAX;
    for (int k = 0; k < LAP_CW_MAX; k++) {
        const int i = (c->turn + k) % LAP_CW_MAX;
        if (c->st[i].state == LAP_CW_FREE || c->r[i].off) continue;
        struct lap_cw_reader *r = &c->r[i];
        const uint32_t wait = (uint32_t)(c->head - r->pos), live = c->rate / 5;
        const uint32_t extra = wait > live ? (wait - live < spare ? wait - live : spare) : 0;
        spare -= extra;
        mix(c, r, live + extra);
        if (c->head - r->pos < c->per_ms * 2) look(c, i);
    }
}
bool lap_cw_guess(lap_cw_t *c)
{
    bench_t *w = c->bench;
    if (w->owner < 0 || !c->owed) return false;
    struct lap_cw_reader *r = &c->r[w->owner];
    if (!r->step) return false;
    /* It took so long that the beginning is about to leave the ring. One that is read keeps the
       speed it has, a new one starts again with less. */
    if (r->now - r->from_ms > MS - 200) {
        w->going = false;
        if (r->runs) { r->step = 0; w->owner = -1; r->over_ms = 0; r->since = 0; return true; }
        r->from_ms = r->now - 5000; r->to_ms = r->now; r->step = 1;
    }
    try_speed(c, w->owner, 128);
    return true;
}
int lap_cw_unread(const lap_cw_t *c, lap_cw_place_t *out, int max)
{
    const int n = c->nfft, edge = n / 50;
    int have = 0;
    if (c->frames < 12) return 0;
    for (int k = 2; k < n - 2; k++) {
        const float v = c->avg[k];
        if (v < 10 * c->floor[k / 32] || v < c->avg[k - 1] || v < c->avg[k + 1] || v < c->avg[k - 2] || v < c->avg[k + 2]) continue;
        const float hz = (float)(k - n / 2) * c->bin_hz;
        bool known = fabsf(hz) < 2 * c->bin_hz;     /* the receiver's own */
        for (int i = 0; i < LAP_CW_MAX && !known; i++) {
            const lap_cw_station_t *s = &c->st[i];
            if (s->state == LAP_CW_FREE || s->state == LAP_CW_NEW) continue;
            const int b = (int)(s->hz / c->bin_hz + (float)n / 2 + 0.5f);
            const float d = fabsf(s->hz - hz);
            known = d < 4 * c->bin_hz || (s->tone_hz > 0 && fabsf(s->carrier_hz - hz) < 6.5f * s->tone_hz) || (b >= 0 && b < n && d < 5000 && v < c->avg[b] * 0.1f);
        }
        if (known) continue;
        lap_cw_place_t p = { hz, v, k < edge || k >= n - edge ? LAP_CW_EDGE : c->ban[k] ? LAP_CW_REFUSED : LAP_CW_WAITS };
        /* half a minute and three looks, and still nothing fits: that is an answer too, though it is looked at again */
        for (int i = 0; i < LAP_CW_MAX; i++)
            if (c->st[i].state == LAP_CW_NEW && fabsf(c->st[i].hz - hz) < 4 * c->bin_hz && c->now_ms - c->st[i].found_ms > 30000 && c->r[i].tries + c->r[i].checks >= 3) p.why = LAP_CW_REFUSED;
        /* the strongest of a hill stands for it */
        int at = 0;
        while (at < have && fabsf(out[at].hz - hz) >= 5000) at++;
        if (at < have) { if (out[at].level >= v) continue; }
        else if (have < max) have++;
        else {
            at = 0;
            for (int q = 1; q < have; q++) if (out[q].level < out[at].level) at = q;
            if (!max || out[at].level >= v) continue;
        }
        out[at] = p;
    }
    return have;
}
float lap_cw_level(const lap_cw_t *c, int i, int32_t at_ms, int ms)
{
    if (i < 0 || i >= LAP_CW_MAX || c->st[i].state == LAP_CW_FREE || ms < 1) return -1;
    const struct lap_cw_reader *r = &c->r[i];
    if (at_ms <= r->first || at_ms <= r->now - MS + 1 || at_ms + ms - 1 > r->now || r->amp <= 0) return -1;
    const uint32_t a = (uint32_t)(at_ms - 1) & (MS - 1), b = (uint32_t)(at_ms + ms - 1) & (MS - 1);
    const float x = (float)(int32_t)(r->cr[b] - r->cr[a]), y = (float)(int32_t)(r->ci[b] - r->ci[a]);
    return root(x * x + y * y) / (64.0f * (float)ms * r->amp);
}
void lap_cw_fist(const lap_cw_station_t *s, lap_cw_fist_t *o)
{
    memset(o, 0, sizeof(*o));
    float sum[5] = { 0 }, sq[2] = { 0 };
    int n[5] = { 0 };
    for (int pass = 0; pass < 2; pass++)
        for (uint32_t k = 0; k < LAP_CW_KEEP - 1; k++) {
            const lap_cw_letter_t *l = lap_cw_at(s, k), *before = lap_cw_at(s, k + 1);
            if (!l) break;
            if (l->sure < 80) continue;
            const char *code = lap_cw_code(l->c);
            for (int i = 0; code && i < l->parts; i++) {
                const int kind = i & 1 ? 2 : code[i / 2] == '-';
                if (!pass) { sum[kind] += l->len[i]; n[kind]++; }
                else if (kind < 2) sq[kind] += square((float)l->len[i] - sum[kind] / (float)n[kind]);
            }
            if (pass || !before || before->sure < 80) continue;
            int32_t end = before->at_ms;
            for (int i = 0; i < before->parts; i++) end += before->len[i];
            const float gap = (float)(l->at_ms - end);
            if (gap < 0 || (l->space && gap > 900)) continue;
            sum[l->space ? 4 : 3] += gap; n[l->space ? 4 : 3]++;
        }
    if (!n[0] && !n[1]) return;
    o->marks = n[0] + n[1];
    o->dot_ms = n[0] ? sum[0] / (float)n[0] : sum[1] / (float)n[1] / 3;
    if (n[1]) o->dash = sum[1] / (float)n[1] / o->dot_ms;
    if (n[2]) o->gap = sum[2] / (float)n[2] / o->dot_ms;
    if (n[3]) o->between = sum[3] / (float)n[3] / o->dot_ms;
    if (n[4]) o->word = sum[4] / (float)n[4] / o->dot_ms;
    float v = 0;
    if (n[0] > 1) v += (float)n[0] * root(sq[0] / (float)n[0]) / o->dot_ms;
    if (n[1] > 1) v += (float)n[1] * root(sq[1] / (float)n[1]) / (o->dash * o->dot_ms);
    o->swing = 100 * v / (float)(n[0] + n[1]);
}
