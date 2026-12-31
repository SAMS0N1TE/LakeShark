/* lap_cw on made-up signals. The calls begin with Q, which no real one does. */
#include "lap_cw.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define TAU 6.283185307179586
static unsigned long long rs = 88172645463325252ull;
static double u(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return (double)(rs >> 11) / 9007199254740992.0; }
static double g(void) { return sqrt(-2 * log(u() + 1e-18)) * cos(TAU * u()); }

typedef struct { int n, i; double at[6000]; double hz, amp, level, phase, tone; } key_t_;     /* tone: keyed on an FM carrier */
static key_t_ K[8];
static int failed, pieces;
static void check(int ok, const char *what) { if (!ok) { failed++; printf("  FAILED: "); printf("%s\n", what); } }

static double put(key_t_ *k, double t, const char *text, double wpm, double sloppy)
{
    const double dot = 1.2 / wpm;
    for (; *text; text++) {
        if (*text == ' ') { t += 4 * dot; continue; }
        for (const char *c = lap_cw_code(*text); *c; c++) {
            double d = (*c == '-' ? 3 : 1) * dot * (1 + sloppy * g());
            if (d < 0.4 * dot) d = 0.4 * dot;
            k->at[k->n++] = t; t += d; k->at[k->n++] = t;
            t += (c[1] ? 1 : 3) * dot;
        }
    }
    return t;
}
/* SNR in 500 Hz over a noise of 20 on I and on Q */
static void set(key_t_ *k, double hz, double snr, double rate)
{
    memset(k, 0, sizeof(*k));
    k->hz = hz;
    k->amp = 20 * sqrt(2 * pow(10, snr / 10) * 500 / rate);
}
static lap_cw_t *play(double rate, double secs, int n)
{
    static double re[10000], im[10000];
    static int16_t iq[20000];
    lap_cw_t *c = lap_cw_open((uint32_t)rate);
    c->later = pieces > 0;
    const int block = (int)(rate / 25);
    for (double t = 0; t < secs; t += block / rate) {
        for (int i = 0; i < block; i++) { re[i] = 20 * g(); im[i] = 20 * g(); }
        for (int k = 0; k < n; k++) {
            key_t_ *x = &K[k];
            for (int i = 0; i < block; i++) {
                const double now = t + i / rate;
                while (x->i < x->n && x->at[x->i] <= now) x->i++;
                x->level += ((x->i & 1) - x->level) * (1 - exp(-1 / (rate * 0.0018)));
                x->phase = fmod(x->phase + TAU * x->hz / rate, TAU);
                const double p = x->phase + (x->tone > 0 ? 2 * x->level * sin(TAU * x->tone * now) : 0), a = x->amp * (x->tone > 0 ? 1 : x->level);
                re[i] += a * cos(p); im[i] += a * sin(p);
            }
        }
        for (int i = 0; i < block; i++) { iq[2 * i] = (int16_t)lrint(re[i]); iq[2 * i + 1] = (int16_t)lrint(im[i]); }
        lap_cw_feed(c, iq, block);
        lap_cw_work(c);
        for (int i = 0; i < pieces && lap_cw_guess(c); i++) ;
    }
    return c;
}
static const lap_cw_station_t *near(const lap_cw_t *c, double hz)
{
    for (int i = 0; i < LAP_CW_MAX; i++) if (c->st[i].state == LAP_CW_READS && fabs(c->st[i].hz - hz) < 20) return &c->st[i];
    return NULL;
}
static const char *text(const lap_cw_station_t *s)
{
    static char out[400];
    int n = 0;
    out[0] = 0;
    for (int k = s ? (int)s->letters : 0; k-- > 0;) {
        const lap_cw_letter_t *l = lap_cw_at(s, (uint32_t)k);
        if (!l) continue;
        n += snprintf(out + n, sizeof(out) - (size_t)n, "%s%s", l->space && n ? " " : "", lap_cw_name(l->c));
        if (n > 380) break;
    }
    return out;
}
static int lost(const char *a, const char *b)
{
    static int d[400][400];
    const int n = (int)strlen(a), m = (int)strlen(b);
    for (int i = 0; i <= n; i++) for (int j = 0; j <= m; j++) {
        int v = !i ? j : !j ? i : d[i - 1][j - 1] + (a[i - 1] != b[j - 1]);
        if (i && j) { if (d[i - 1][j] + 1 < v) v = d[i - 1][j] + 1; if (d[i][j - 1] + 1 < v) v = d[i][j - 1] + 1; }
        d[i][j] = v;
    }
    return d[n][m];
}
/* Wrong letters in a hundred, over three stretches of random groups. */
static double wrong(double wpm, double snr, double sloppy)
{
    int bad = 0, all = 0;
    for (int run = 0; run < 3; run++) {
        char said[90] = "";
        int n = 0;
        for (int i = 0; i < 50; i++) {
            if (i && i % 5 == 0) said[n++] = ' ';
            said[n++] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789"[(int)(36 * u())];
        }
        said[n] = 0;
        set(&K[0], 3000 + 4000 * run, snr, 48000);
        const double end = put(&K[0], 1.5, said, wpm, sloppy);
        lap_cw_t *c = play(48000, end + 4, 1);
        bad += lost(said, text(near(c, K[0].hz)));
        all += n;
        lap_cw_close(c);
    }
    const double pc = 100.0 * bad / all;
    printf("  %2.0f wpm, %+3.0f dB, a hand %2.0f %% off: %4.1f %% wrong\n", wpm, snr, 100 * sloppy, pc);
    return pc;
}
static int letters(const lap_cw_t *c) { int n = 0; for (int i = 0; i < LAP_CW_MAX; i++) if (c->st[i].state == LAP_CW_READS) n += (int)c->st[i].letters; return n; }

/* Six at once. */
static void six(void)
{
    static const struct { double hz, snr, wpm; const char *said; } SIX[] = {
        { -90000, 6, 20, "WEAK ONE BUT STILL HERE" }, { -60000, 12, 18, "CQ CQ DE Q1ABC Q1ABC PSE K" }, { -59400, 30, 25, "Q2XYZ DE Q3QRP GM UR 599 599" },
        { 12000, 8, 13, "VVV DE TEST TEST QTH" }, { 12700, 20, 30, "QRL? QRL? DE Q1CDE" }, { 80000, 45, 35, "DE BIG GUN CQ TEST CQ TEST" } };
    for (int k = 0; k < 6; k++) { set(&K[k], SIX[k].hz, SIX[k].snr, 250000); put(&K[k], 1 + 0.4 * k, SIX[k].said, SIX[k].wpm, 0); }
    lap_cw_t *c = play(250000, 24, 6);
    for (int k = 0; k < 6; k++) {
        const char *t = text(near(c, SIX[k].hz));
        printf("  %+6.0f Hz %+3.0f dB %2.0f wpm: %s\n", SIX[k].hz, SIX[k].snr, SIX[k].wpm, t);
        check(lost(SIX[k].said, t) <= (k == 0 ? 3 : 1), SIX[k].said);
    }
    lap_cw_close(c);
}

int main(void)
{
    printf("letters in noise, SNR in 500 Hz\n");
    check(wrong(12, 0, 0) < 4, "12 wpm at 0 dB");
    check(wrong(20, 6, 0) < 1, "20 wpm at +6 dB");
    check(wrong(20, 3, 0) < 3, "20 wpm at +3 dB");
    check(wrong(35, 6, 0) < 4, "35 wpm at +6 dB");
    check(wrong(20, 6, 0.15) < 8, "a rough hand at +6 dB");
    check(wrong(20, 30, 0) < 1, "20 wpm, strong");

    printf("the hand\n");
    for (int k = 0; k < 2; k++) {
        const double off = k ? 0.12 : 0;
        set(&K[0], 5000, 20, 48000);
        const double end = put(&K[0], 1, "CQ CQ DE Q1ABC Q1ABC NAME IS ANN 599 QTH LAKE CQ DE Q1ABC", 20, off);
        lap_cw_t *c = play(48000, end + 4, 1);
        const lap_cw_station_t *s = near(c, 5000);
        lap_cw_fist_t f = { 0 };
        if (s) lap_cw_fist(s, &f);
        printf("  made with %.0f %%: swing %.1f %%, dash %.2f, gaps %.2f %.2f %.2f, %.1f wpm\n", 100 * off, (double)f.swing, (double)f.dash, (double)f.gap, (double)f.between, (double)f.word, s ? (double)s->wpm : 0);
        check(s && fabs(f.swing - 100 * off) < 4 && fabsf(f.dash - 3) < 0.2f && fabsf(f.gap - 1) < 0.1f && fabsf(f.between - 3) < 0.2f && fabsf(f.word - 7) < 0.4f, "the lengths come back");
        check(s && lap_cw_level(c, (int)(s - c->st), c->now_ms - 500, 100) < 0.3f, "after the end there is nothing on the tone");
        lap_cw_close(c);
    }

    printf("six at once, 250 kHz\n");
    six();
    lap_cw_t *c;

    printf("a repeater: 1000 Hz keyed on an FM carrier\n");
    set(&K[0], 15000, 24, 250000);
    K[0].tone = 1000;
    for (int k = 0; k < 2; k++) put(&K[0], 2 + 16 * k, "DE Q7RPT/R", 16, 0);
    c = play(250000, 32, 1);
    int n = 0;
    const lap_cw_station_t *s = NULL;
    for (int i = 0; i < LAP_CW_MAX; i++) if (c->st[i].state == LAP_CW_READS) { n++; s = &c->st[i]; }
    printf("  %d station, a tone of %.0f Hz on a carrier at %+.0f Hz: %s\n", n, s ? (double)s->tone_hz : 0, s ? (double)s->carrier_hz : 0, text(s));
    check(n == 1 && s && fabsf(s->tone_hz - 1000) < 5 && fabsf(s->carrier_hz - 15000) < 10 && strstr(text(s), "Q7RPT/R"), "one sender with its call");
    lap_cw_close(c);

    printf("one station among six that send data\n");
    set(&K[0], 20000, 12, 250000);
    put(&K[0], 4, "CQ CQ DE Q1ABC Q1ABC NAME IS ANN 599 QTH LAKE", 20, 0);
    for (int k = 1; k < 7; k++) {
        set(&K[k], -105000 + 30000 * k + (k > 3 ? 12000 : 0), 12 + 3 * k, 250000);
        for (double t = 0.2 * k; t < 38;) { K[k].at[K[k].n++] = t; t += 0.02 + 0.3 * u(); K[k].at[K[k].n++] = t; t += 0.02 + 0.4 * u(); }
    }
    c = play(250000, 40, 7);
    printf("  %s\n", text(near(c, 20000)));
    check(lost("CQ CQ DE Q1ABC Q1ABC NAME IS ANN 599 QTH LAKE", text(near(c, 20000))) <= 1, "it is read all the same");
    lap_cw_close(c);

    printf("no Morse\n");
    c = play(48000, 40, 0);
    check(!letters(c), "noise gives no letter");
    lap_cw_close(c);
    set(&K[0], 7000, 40, 48000);
    K[0].at[0] = 0.5; K[0].n = 1;
    c = play(48000, 30, 1);
    n = 0;
    for (int i = 0; i < LAP_CW_MAX; i++) n += c->st[i].state == LAP_CW_CARRIER && fabsf(c->st[i].hz - 7000) < 20;
    check(!letters(c) && n == 1, "a carrier is a carrier");
    lap_cw_close(c);
    set(&K[0], 7000, 30, 48000);
    for (double t = 1; t < 38; t += 1.7) { K[0].at[K[0].n++] = t; K[0].at[K[0].n++] = t + 0.2; }
    c = play(48000, 40, 1);
    check(!letters(c), "beeps give no letter");
    lap_cw_close(c);
    printf("six at once, speeds tried when there is time\n");
    pieces = 12;
    six();
    pieces = 0;
    printf("what has no station\n");
    for (int secs = 20; secs <= 60; secs += 20) {
        set(&K[0], 60000, 30, 250000); set(&K[1], -123000, 30, 250000);
        for (double t = 1; t < 70; t += 1.1) for (int k = 0; k < 2; k++) { K[k].at[K[k].n++] = t; K[k].at[K[k].n++] = t + 0.9 * u() + 0.1; }
        c = play(250000, secs, 2);
        lap_cw_place_t p[4];
        const int m = lap_cw_unread(c, p, 4);
        int inside = 0, end = 0;
        for (int i = 0; i < LAP_CW_MAX; i++) inside += (c->st[i].state == LAP_CW_OTHER || c->st[i].state == LAP_CW_CARRIER) && fabsf(c->st[i].hz - 60000) < 200;
        for (int i = 0; i < m; i++) { inside += fabsf(p[i].hz - 60000) < 200; end += fabsf(p[i].hz + 123000) < 200 && p[i].why == LAP_CW_EDGE; }
        printf("  after %d s: %d places without one\n", secs, m);
        check(inside == 1 && end == 1 && m <= 2, "each is named once");
        lap_cw_close(c);
    }
    /* The old envelope reader's call, slow keying and weak signal cases
       now go through the same IQ path as MORSE. */
    static const struct { int wpm; const char *msg; } calls[] = {
        {20, "CQ CQ DE Q1AW"}, {8, "TEST TEST"}, {12, "PARIS PARIS PARIS"}, {20, "SOS SOS SOS"}
    };
    rs = 88172645463325252ull;
    for (int i = 0; i < 4; i++) {
        const int snr = i == 3 ? 4 : 24;
        set(&K[0], 7000, snr, 48000);
        const double end = put(&K[0], 1.5, calls[i].msg, calls[i].wpm, 0);
        c = play(48000, end + 4, 1);
        const lap_cw_station_t *station = near(c, 7000);
        check(!strcmp(text(station), calls[i].msg), calls[i].msg);
        check(station && lround(station->wpm) == calls[i].wpm, "keying speed");
        check(station && fabs(station->snr_db - snr) < 1, "SNR in 500 Hz");
        lap_cw_close(c);
    }
    printf(failed ? "%d FAILED\n" : "all good\n", failed);
    return failed != 0;
}
