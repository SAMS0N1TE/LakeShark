/* lap_due on made-up senders. */
#include "lap_due.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
static unsigned rs = 7;
static double u(void) { rs = rs * 1103515245u + 12345u; return (rs >> 8 & 0xFFFFFF) / 16777216.0; }
typedef struct { double at, period, wander, miss; lap_due_event_t e; int from; } src_t;
static lap_due_t d;
/* plays senders in the order of time; right[k]: how many of k's times went to the place most of them went to */
static int play(src_t *v, int n, double secs, double *right, int *place)
{
    int got[8][LAP_DUE_SENDERS] = {{0}}, all[8] = {0}, events = 0;
    for (;;) {
        int k = 0;
        for (int i = 1; i < n; i++) if (v[i].at < v[k].at) k = i;
        if (v[k].at > secs) break;
        if (u() >= v[k].miss) {
            lap_due_event_t e = v[k].e;
            e.t_us = (int64_t)(1e6 * (v[k].at + v[k].wander * (2*u() - 1)) + 5e6);
            e.len_us = (uint32_t)(e.len_us * (1 + 0.02 * u()));
            e.db += (float)(2*u() - 1);
            e.hz += (float)(800 * (2*u() - 1));
            const int i = lap_due_add(&d, &e);
            if (v[k].at > secs / 2) { got[k][i]++; all[k]++; }
            events++;
        }
        v[k].at += v[k].period > 0 ? v[k].period : -v[k].period * 2 * u();     /* below 0: at random */
    }
    for (int k = 0; k < n; k++) {
        int m = 0;
        for (int i = 1; i < LAP_DUE_SENDERS; i++) if (got[k][i] > got[k][m]) m = i;
        right[k] = all[k] ? (double)got[k][m] / all[k] : 0;
        place[k] = m;
    }
    return events;
}
#define EV(l, p, level, off) { .len_us = l, .pulses = p, .db = level, .hz = off }
int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    double r[8]; int p[8], missed;
    /* two sensors of the same make, frequency and level, a third elsewhere, and a random key */
    lap_due_init(&d, 6000);
    src_t a[] = { {3, 31.0, .004, .1, EV(80000,60,-40,2000), 0}, {9, 43.7, .004, .1, EV(80000,60,-41,2300), 0},
                  {5, 16.0, .002, 0, EV(150000,120,-30,-20000), 0}, {20, -45, 0, 0, EV(400000,300,-20,9000), 0} };
    play(a, 4, 1800, r, p);
    for (int k = 0; k < 4; k++) printf("  sender %d: %.0f %% in one place, every %.3f s, %u heard, %u missed, wander %u us, chance %.4f\n", k, 100*r[k],
        d.s[p[k]].period_us / 1e6, d.s[p[k]].count, d.s[p[k]].missed, d.s[p[k]].wander_us, d.s[p[k]].chance);
    assert(p[0] != p[1] && r[0] > .9 && r[1] > .9 && r[2] > .99);
    assert(fabs(d.s[p[0]].period_us - 31e6) < 20000 && fabs(d.s[p[1]].period_us - 43.7e6) < 20000 && fabs(d.s[p[2]].period_us - 16e6) < 5000);
    assert(!d.s[p[3]].period_us);
    const int64_t next = lap_due_next(&d.s[p[2]], 1805 * 1000000LL, &missed);
    assert(!missed && fabs((double)next - (5 + 5 + 16.0 * 113) * 1e6) < 30000);
    assert(lap_due_next(&d.s[p[2]], d.s[p[2]].last_us + 40 * 1000000LL, &missed) > d.s[p[2]].last_us + 40 * 1000000LL && missed == 2);
    /* a pulse train of milliseconds beside another */
    lap_due_init(&d, 6000);
    src_t b[] = { {0, .0200, .00002, .02, EV(1000,1,-40,0), 0}, {.004, .0333, .00002, .02, EV(1000,1,-40,0), 0} };
    play(b, 2, 8, r, p);
    printf("  pulses: %.0f and %.0f %%, every %u and %u us\n", 100*r[0], 100*r[1], d.s[p[0]].period_us, d.s[p[1]].period_us);
    assert(p[0] != p[1] && r[0] > .9 && r[1] > .9);
    assert(abs((int)d.s[p[0]].period_us - 20000) < 60 && abs((int)d.s[p[1]].period_us - 33300) < 100);
    /* wanders by a tenth: a range, no period */
    lap_due_init(&d, 6000);
    lap_due_event_t e = EV(80000,60,-40,0);
    double t = 0;
    for (int i = 0; i < 40; i++) { t += 60 + 12*u() - 6; e.t_us = (int64_t)(t*1e6); lap_due_add(&d, &e); }
    int with = 0, ranged = 0;
    for (int i = 0; i < LAP_DUE_SENDERS; i++) { with += d.s[i].id && d.s[i].period_us; if (d.s[i].lo_us) ranged = i + 1; }
    printf("  wanderer: %d periods, %.1f to %.1f s\n", with, ranged ? d.s[ranged-1].lo_us/1e6 : 0, ranged ? d.s[ranged-1].hi_us/1e6 : 0);
    assert(!with && ranged && d.s[ranged-1].lo_us > 53e6 && d.s[ranged-1].hi_us < 67e6);
    /* A clock that warms up: 60 s that become 60.3 s over two hours. It stays one sender. */
    lap_due_init(&d, 6000);
    e.len_us = 80000;
    t = 0;
    int per = 0;
    for (int i = 0; i < 120; i++) { e.t_us = (int64_t)((t + .002*u())*1e6); lap_due_add(&d, &e); t += 60 + .3 * i / 120; }
    for (int i = 0; i < LAP_DUE_SENDERS; i++) if (d.s[i].id) { per++; printf("  drifting: %u of 120 in one place, now every %.3f s, %u missed\n", (unsigned)d.s[i].count, d.s[i].period_us*1e-6, (unsigned)d.s[i].missed); }
    assert(per == 1 && d.s[0].count == 120 && !d.s[0].missed && fabs(d.s[0].period_us*1e-6 - 60.3) < .02);

    /* Two of the same make, 31.000 and 31.010 s: they pass each other now and then. */
    lap_due_init(&d, 6000);
    double ta = 1, tb = 0;
    int in[2][LAP_DUE_SENDERS] = {{0}};
    for (int i = 0; i < 400; i++) {
        const bool a = ta < tb;
        e.t_us = (int64_t)(((a ? ta : tb) + .001*u())*1e6);
        const int at = lap_due_add(&d, &e);
        if (i > 20) in[a][at]++;
        if (a) ta += 31.000; else tb += 31.010;
    }
    per = 0;
    for (int i = 0; i < LAP_DUE_SENDERS; i++) if (d.s[i].id && d.s[i].period_us) { per++; printf("  near twins: every %.4f s, %u heard, %u missed, %d and %d of each\n", d.s[i].period_us*1e-6, (unsigned)d.s[i].count, (unsigned)d.s[i].missed, in[1][i], in[0][i]); }
    assert(per == 2);
    /* where they are a millisecond apart nothing can tell them apart, a time or two may go to the other */
    for (int i = 0; i < LAP_DUE_SENDERS; i++) assert(in[0][i] <= 2 || in[1][i] <= 2);

    /* Heard now and then only: 3 missed, one heard, 2 missed, one heard, 5 missed. */
    lap_due_init(&d, 6000);
    static const char HEARD[] = "111111000100100000111011";
    int heard = 0, not = 0;
    for (int i = 0; HEARD[i]; i++) { if (HEARD[i] == '0') { not++; continue; } heard++; e.t_us = (int64_t)((20.0*i + .003*u())*1e6); lap_due_add(&d, &e); }
    printf("  among misses: %u heard of %d, %u missed of %d, every %.3f s\n", (unsigned)d.s[0].count, heard, (unsigned)d.s[0].missed, not, d.s[0].period_us*1e-6);
    assert((int)d.s[0].count == heard && (int)d.s[0].missed == not && !d.s[1].id);
    int away;
    const int64_t due = lap_due_next(&d.s[0], d.s[0].last_us + 70000000, &away);
    assert(away == 3 && llabs(due - d.s[0].last_us - 80000000) < 20000);

    /* Nothing regular on the air: no period, whether times come once in five minutes or
       a hundred times a second. 100 sittings of 200 times each. */
    static const double MEAN[] = { 300, 30, 3, .1, .01 };
    for (int m = 0; m < 5; m++) {
        int wrong = 0;
        for (int run = 0; run < 100; run++) {
            lap_due_init(&d, 6000);
            e.len_us = MEAN[m] < 1 ? 1000 : 80000;
            t = 0;
            for (int i = 0; i < 200; i++) { t += e.len_us * 1e-6 - MEAN[m] * log(1 - u() * .9999); e.t_us = (int64_t)(t*1e6); lap_due_add(&d, &e); }
            bool any = false;
            for (int i = 0; i < LAP_DUE_SENDERS; i++) any |= d.s[i].id && d.s[i].period_us;
            wrong += any;
        }
        printf("  at random, %g s apart: %d of 100 sittings gave a period\n", MEAN[m], wrong);
        assert(wrong <= 3);
    }
    /* how many times one sender alone needs */
    lap_due_init(&d, 6000);
    int need = 0;
    for (e.len_us = 80000, t = 0; need < 20; ) { need++; e.t_us = (int64_t)((t + .004*u())*1e6); t += 31; if (d.s[lap_due_add(&d, &e)].period_us) break; }
    printf("  alone, 4 ms of wander: known after %d times\n", need);
    assert(need <= 5);
    puts("PASS due");
    return 0;
}
