/* SPDX-License-Identifier: GPL-3.0-or-later */
/* lap_echo against a tower made here: sync signal, reference tones of two antennas, traffic on every
 * other tone, noise, a frequency error, and movers added as weak shifted copies. SIMULATED throughout. */
#include "lap_echo.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FS 1920000
#define PI2 6.283185307179586
static int bad;
#define CHECK(x, ...) do { if (!(x)) { bad++; printf("FAILED %s:%d %s  ", __FILE__, __LINE__, #x); printf(__VA_ARGS__); puts(""); } } while (0)

static uint32_t seed = 1;
static double uni(void) { seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; return seed / 4294967296.0; }
static double gauss(void) { return sqrt(-2 * log(uni() + 1e-12)) * cos(PI2 * uni()); }

static double co[128], si[128];
static int made_for = -1;           /* >= 0: the tower on the air, whatever cell is asked for */
/* One slot of the cell's signal, from its tones. */
static void slot(int pci, int s, double (*out)[2])
{
    static const int LEN[7] = { 138, 137, 137, 137, 137, 137, 137 };
    static const int ROOT[3] = { 25, 29, 34 };
    for (int l = 0; l < 7; l++) {
        double re[128] = { 0 }, im[128] = { 0 };
        for (int k = -48; k <= 48; k++) if (k) { re[k & 127] = uni() < .5 ? -.7 : .7; im[k & 127] = uni() < .5 ? -.7 : .7; }
        if (l == 0 || l == 4) {
            const uint32_t init = 1024u * (uint32_t)(7 * (s + 1) + l + 1) * (uint32_t)(2 * pci + 1) + 2u * (uint32_t)pci + 1u;
            uint32_t a = 1, b = init;
            int8_t c[440];
            for (int n = 0; n < 2040; n++) {
                if (n >= 1600) c[n - 1600] = (a ^ b) & 1 ? -1 : 1;
                a = a >> 1 | ((a >> 3 ^ a) & 1) << 30; b = b >> 1 | ((b >> 3 ^ b >> 2 ^ b >> 1 ^ b) & 1) << 30;
            }
            for (int p = 0; p < 2; p++) for (int t = 0; t < 16; t++) {
                const int q = 6 * t + (((p != 0) != (l != 0) ? 3 : 0) + pci % 6) % 6 - 48, k = q >= 0 ? q + 1 : q, m = 102 + t;
                const double g = p ? 0.8 : 1.1, ph = p ? 1.9 : 0.4;
                const double x = c[2 * m] * .7071, y = c[2 * m + 1] * .7071;
                re[k & 127] = g * (x * cos(ph) - y * sin(ph)); im[k & 127] = g * (x * sin(ph) + y * cos(ph));
            }
        }
        if (l == 6 && s % 10 == 0) {
            for (int k = -36; k <= 36; k++) re[k & 127] = im[k & 127] = 0;
            for (int n = 0; n < 62; n++) {
                const int m = n < 31 ? n : n + 1, k = n < 31 ? n - 31 : n - 30;
                const double w = -PI2 / 2 * ROOT[pci % 3] * m * (m + 1) / 63.0;
                re[k & 127] = cos(w); im[k & 127] = sin(w);
            }
        }
        const int cp = LEN[l] - 128;
        for (int i = 0; i < LEN[l]; i++) {
            double x = 0, y = 0;
            for (int k = -48; k <= 48; k++) {
                const int at = (k * (i - cp)) & 127;
                x += re[k & 127] * co[at] - im[k & 127] * si[at]; y += re[k & 127] * si[at] + im[k & 127] * co[at];
            }
            out[i][0] = x; out[i][1] = y;
        }
        out += LEN[l];
    }
}
typedef struct { double mph, t, d, db, c; double hz; } mover_t;
typedef struct { int pci; double hz, sec, cfo, noise; mover_t m[2]; int movers; int lose; double ppm; } scene_t;     /* ppm: how fast the crystal runs; both mixer and converter hang on it */

/* The frame is made once (its traffic repeats, which the engine takes for still: noise is the only floor). */
static FILE *also;                  /* the signal goes here too: a tape for the simulator test */
static lap_echo_air_t heard;
static lap_echo_t *play(const scene_t *c, lap_echo_status_t *st)
{
    static double frame[19200][2];
    static int made = -1;
    const int air = made_for >= 0 ? made_for : c->pci;
    if (made != air) { for (int s = 0; s < 20; s++) slot(air, s, frame + 960 * s); made = air; }
    lap_echo_t *e = malloc(lap_echo_bytes());
    CHECK(lap_echo_start(e, c->pci, c->hz) == 0, "start");
    static int16_t iq[4096];
    const double lam = 299792458.0 / c->hz;
    const int64_t n = (int64_t)(c->sec * FS);
    uint32_t block = 0;
    for (int64_t at = 0; at + 2048 <= n; at += 2048, block++) {
        double mr[2] = { 0, 0 }, mi[2] = { 0, 0 };
        for (int i = 0; i < 2048; i++) {
            const double at_ = (double)(at + i) / (1 + c->ppm * 1e-6), t = at_ / FS;
            const int64_t whole = (int64_t)at_;
            const double *x = frame[(whole + 4321) % 19200], f = at_ - (double)whole;
            double between[2];
            if (c->ppm != 0) {
                const double *a = frame[(whole + 4320) % 19200], *d = frame[(whole + 4322) % 19200], *g = frame[(whole + 4323) % 19200];
                for (int q = 0; q < 2; q++) between[q] = x[q] + .5 * f * (d[q] - a[q] + f * (2 * a[q] - 5 * x[q] + 4 * d[q] - g[q] + f * (3 * (x[q] - d[q]) + g[q] - a[q])));
                x = between;
            }
            if (i % 64 == 0) for (int k = 0; k < c->movers; k++) {
                const mover_t *m = &c->m[k];
                double a, ph;
                if (m->mph != 0) { const double v = m->mph * .44704, s = v * (t - m->t), r = sqrt(s * s + m->d * m->d); a = pow(10, m->db / 20) * m->d / r; ph = (r - m->c * s) / lam; }
                else { a = t < m->t ? 0 : pow(10, m->db / 20); ph = -m->hz * t; }
                ph -= floor(ph);
                mr[k] = a * cos(-PI2 * ph); mi[k] = a * sin(-PI2 * ph);
            }
            double re = x[0], im = x[1];
            for (int k = 0; k < c->movers; k++) { re += x[0] * mr[k] - x[1] * mi[k]; im += x[0] * mi[k] + x[1] * mr[k]; }
            double w = (c->cfo - c->hz * c->ppm * 1e-6) * t; w -= floor(w); w *= PI2;
            const double cr = cos(w), ci = sin(w);
            iq[2 * i] = (int16_t)lrint(400 * (re * cr - im * ci) + c->noise * gauss()); iq[2 * i + 1] = (int16_t)lrint(400 * (re * ci + im * cr) + c->noise * gauss());
        }
        if (also) fwrite(iq, sizeof(iq), 1, also);
        if (!c->lose || block % (uint32_t)c->lose != 1) lap_echo_feed(e, iq, 2048, 1000 + (uint64_t)at);
        lap_echo_air(&heard, iq, 2048, 1000 + (uint64_t)at);
        if (block % 38 == 0) lap_echo_work(e, 3000);
    }
    for (int i = 0; i < 1000; i++) { lap_echo_work(e, 3000); lap_echo_status(e, st); if (st->fitting < 0) break; }
    return e;
}
int main(int argc, char **argv)
{
    for (int i = 0; i < 128; i++) { co[i] = cos(PI2 * i / 128); si[i] = sin(PI2 * i / 128); }
    lap_echo_status_t st;
    if (argc > 1) {                     /* test_echo FILE: 9 s with one car of 32 mph, int16 pairs */
        const scene_t c = { .pci = 140, .hz = 751e6, .sec = 9, .cfo = 400, .noise = 900, .movers = 1, .m = { { .mph = 32, .t = 4.8, .d = 15, .db = -26, .c = -.7 } } };
        if (!(also = fopen(argv[1], "wb"))) return 1;
        free(play(&c, &st)); fclose(also);
        return st.passes != 1;
    }
    CHECK(lap_echo_start(NULL, 1, 740e6) == -1, "null");
    {   /* A steady echo of -36 dB, 41 Hz up: read at that level, on that side; the offset and the lock. */
        const scene_t c = { .pci = 95, .hz = 740e6, .sec = 6, .cfo = 1234, .noise = 900, .movers = 1, .m = { { .hz = 41, .t = 4.5, .db = -36 } } };
        lap_echo_t *e = play(&c, &st);
        CHECK(st.state == LAP_ECHO_WATCHING, "state %d", st.state);
        CHECK(fabsf(st.offset_hz - 1234) < 1, "offset %.2f", st.offset_hz);
        CHECK(st.lines > 85 && st.lines < 105, "lines %u", st.lines);
        CHECK(heard.readings > 15 && heard.copy > 0.8f, "clean channel %.2f, %u readings", heard.copy, heard.readings);
        CHECK(fabsf(st.moving_hz - 41) < 2.5f, "hz %.1f", st.moving_hz);
        CHECK(fabsf(st.floor_db + st.moving_db + 36) < 1.5f, "level %.1f", st.floor_db + st.moving_db);
        lap_echo_line_t l;
        CHECK(lap_echo_line(e, st.lines - 1, &l) == 1 && l.heard == 100, "line");
        const int up = l.db4[LAP_ECHO_STILL + 21], down = l.db4[LAP_ECHO_STILL - 21];
        CHECK(up > 40 && down < up - 32, "one side only: %d %d", up, down);
        CHECK(lap_echo_line(e, st.lines, &l) == 0, "a line that is not there");
        printf("steady echo -36 dB: read %.1f dB at %+.1f Hz, floor %.1f, tones %.1f dB\n", st.floor_db + st.moving_db, st.moving_hz, st.floor_db, st.quality_db);
        free(e);
    }
    {   /* How clean a channel is: noise with a strong steady tone and a level offset reads as nothing. */
        static int16_t n[4096];
        memset(&heard, 0, sizeof(heard));
        uint32_t k = 0;
        float most = 0;
        for (; k < 3000; k++) {
            for (int i = 0; i < 2048; i++) {
                const double a = 0.21 * (double)(k * 2048 + (uint32_t)i);
                n[2 * i] = (int16_t)(700 * gauss() + 900 * cos(a) + 300); n[2 * i + 1] = (int16_t)(700 * gauss() + 900 * sin(a) - 200);
            }
            if (lap_echo_air(&heard, n, 2048, (uint64_t)k * 2048) && heard.copy > most) most = heard.copy;
        }
        CHECK(heard.readings > 10 && most < 0.07f, "nothing there reads %.3f", most);
        CHECK(lap_echo_air(&heard, n, 1000, 0) == 0, "too short a block");
        printf("channel without a tower: %.3f at most\n", most);
    }
    {   /* Somebody walks: -42 dB, 6 Hz down. The slow lines have it, on that side, at that shift. */
        const scene_t c = { .pci = 95, .hz = 740e6, .sec = 7, .cfo = 300, .noise = 900, .movers = 1, .m = { { .hz = -6, .t = 5, .db = -42 } } };
        lap_echo_t *e = play(&c, &st);
        CHECK(st.slow_lines > 40 && st.slow_lines < 60, "slow lines %u", st.slow_lines);
        CHECK(st.slow_db > 0 && fabsf(st.slow_hz + 6) < 0.6f, "slow %.1f dB at %.2f Hz", st.slow_db, st.slow_hz);
        CHECK(fabsf(st.slow_floor_db + st.slow_db + 42) < 2, "level %.1f", st.slow_floor_db + st.slow_db);
        CHECK(st.passes == 0, "no car");
        lap_echo_line_t l;
        CHECK(lap_echo_slow(e, st.slow_lines - 1, &l) == 1 && lap_echo_slow(e, st.slow_lines, &l) == 0, "slow line");
        printf("walker -42 dB: read %.1f dB at %+.2f Hz, floor %.1f\n", st.slow_floor_db + st.slow_db, st.slow_hz, st.slow_floor_db);
        free(e);
    }
    {   /* Nothing moves: nothing is said. */
        const scene_t c = { .pci = 140, .hz = 751e6, .sec = 9, .cfo = -800, .noise = 1200 };
        lap_echo_t *e = play(&c, &st);
        CHECK(st.state == LAP_ECHO_WATCHING && st.passes == 0 && st.moving_db == 0 && st.slow_db == 0, "state %d passes %u moving %.1f", st.state, st.passes, st.moving_db);
        free(e);
    }
    static const struct { double mph, d, c, hz; int pci, lose; double ppm; } CARS[] = {
        { 25, 9, 0.3, 740e6, 95, 0, 0 }, { 32, 15, -0.7, 751e6, 140, 0, 0 }, { 41, 12, 0.95, 763e6, 415, 0, 0 }, { 55, 20, -0.2, 632e6, 101, 0, 0 }, { 32, 15, -0.7, 751e6, 140, 7, 0 },
        { 32, 15, -0.7, 751e6, 140, 0, 27 }, { 41, 12, 0.95, 740e6, 95, 0, -44 } };     /* cheap crystals */
    for (unsigned i = 0; i < sizeof(CARS) / sizeof(CARS[0]); i++) {
        const scene_t c = { .pci = CARS[i].pci, .hz = CARS[i].hz, .sec = 9, .cfo = 400, .noise = 900, .movers = 1, .lose = CARS[i].lose, .ppm = CARS[i].ppm, .m = { { .mph = CARS[i].mph, .t = 4.8, .d = CARS[i].d, .db = -26, .c = CARS[i].c } } };
        lap_echo_t *e = play(&c, &st);
        lap_echo_pass_t p = { 0 };
        CHECK(st.passes == 1 && lap_echo_pass(e, 0, &p) == 1, "passes %u", st.passes);
        CHECK(fabsf(p.mph - (float)CARS[i].mph) < 4 && !p.several, "%.0f mph read %.1f several %d", CARS[i].mph, p.mph, p.several);
        CHECK(fabs(p.t - 4.8) < 0.4, "at %.2f", p.t);
        if (CARS[i].ppm != 0) {
            const double off = 400 - CARS[i].hz * CARS[i].ppm * 1e-6;
            CHECK(fabs(st.offset_hz - off) < 2 && fabs(st.drift_ppm - CARS[i].ppm) < 0.6, "offset %.1f for %.1f, clock %.2f ppm", st.offset_hz, off, st.drift_ppm);
            printf("crystal %+.0f ppm: offset %.0f Hz, clock %+.2f ppm; ", CARS[i].ppm, st.offset_hz, st.drift_ppm);
        }
        printf("car %.0f mph%s: read %.1f, %+.2f s, score %.2f, echo %.1f dB, %.0f%% on the curve, %.0f%% of the samples lost\n", CARS[i].mph, CARS[i].lose ? " with holes" : "", p.mph, p.t - 4.8, p.score, p.peak_db, p.explained * 100, st.lost * 100);
        free(e);
    }
    {   /* Two cars that meet: a pass, but no speed to show. */
        const scene_t c = { .pci = 95, .hz = 740e6, .sec = 9, .cfo = 400, .noise = 900, .movers = 2, .m = { { .mph = 41, .t = 4.2, .d = 14, .db = -26, .c = 0.9 }, { .mph = 33, .t = 5.4, .d = 18, .db = -27, .c = -0.9 } } };
        lap_echo_t *e = play(&c, &st);
        lap_echo_pass_t p = { 0 };
        CHECK(st.passes >= 1 && lap_echo_pass(e, 0, &p) == 1 && p.several, "passes %u several %d", st.passes, p.several);
        free(e);
    }
    {   /* A neighbour's number: the same sync signal, other reference tones. Never a lock, never a line. */
        made_for = 95;
        const scene_t c = { .pci = 47, .hz = 740e6, .sec = 3, .noise = 400 };
        lap_echo_t *e = play(&c, &st);
        CHECK(st.state < LAP_ECHO_SETTLING && st.lines == 0 && st.tries > 0, "state %d tries %d", st.state, st.tries);
        free(e);
    }
    printf(bad ? "%d FAILED\n" : "lap_echo: all passed\n", bad);
    return bad != 0;
}
