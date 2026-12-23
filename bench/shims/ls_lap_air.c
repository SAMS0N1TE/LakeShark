/* A recording on the air: what the simulator's receiver (ls_lap_radio_sim.c)
 * hears instead of its own carrier. The recording stays at the frequency it was
 * made on, so an app hears what a board would have heard there: tuned beside a
 * signal it is beside it, tuned away it is gone, and a lower rate hears a
 * narrower piece, filtered. Read from the file as it goes and played over and
 * over, 40 ms a frame, so a test plays the same every time.
 *
 * LAPSIM_AIR, or the step air=: FORMAT,RATE,CENTER,OFFSET,PAIRS,PATH
 *   FORMAT u8 s8 s16 f32 (I then Q); RATE in Hz; CENTER in Hz, 0: wherever the
 *   app listens; OFFSET bytes before the first sample; PAIRS 0: to the end.
 * air= with nothing after it takes it off. airat=SECONDS goes to a place in it.
 *
 * lssim --feed says where it is four times a second: "air: SECONDS CENTER RATE",
 * the app's centre and rate, 0 0 while nothing listens. */
#include "ls_lap_air.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PHASES 256
#define WINGS 10                              /* zero crossings of the filter on each side */
static struct {
    FILE *f;
    int fmt, size;                            /* 0 u8, 1 s8, 2 s16, 3 f32; bytes in a pair */
    double rate;
    uint64_t center, start, pairs;
    double at;                                /* the next output sample, in the recording's, counted on through every round */
    float *taps, *in;
    uint8_t *raw;
    size_t in_cap;
    int half;
    double step;                              /* what taps was made for */
    uint64_t heard_center;
    uint32_t heard_rate, dither;
    int idle;
    bool due;                                 /* a frame has gone by: its 40 ms may be heard */
} air;

static int64_t tell_end(FILE *f)
{
#ifdef _WIN32
    _fseeki64(f, 0, SEEK_END);
    return _ftelli64(f);
#else
    fseeko(f, 0, SEEK_END);
    return ftello(f);
#endif
}
static void go(uint64_t at)
{
#ifdef _WIN32
    _fseeki64(air.f, (int64_t)at, SEEK_SET);
#else
    fseeko(air.f, (off_t)at, SEEK_SET);
#endif
}

static void taps_for(double step)
{
    if (air.taps && step == air.step) return;
    const double band = step > 1 ? 1 / step : 1;            /* of the recording's own */
    air.step = step;
    air.half = (int)ceil(WINGS / band);
    free(air.taps);
    const int n = 2 * air.half;
    air.taps = malloc(sizeof(float) * (size_t)n * PHASES);
    if (!air.taps) { air.half = 0; return; }
    for (int p = 0; p < PHASES; p++) {
        double sum = 0;
        float *t = air.taps + (size_t)p * n;
        for (int k = 0; k < n; k++) {
            const double x = k - air.half + 1 - (double)p / PHASES;     /* from the wanted instant */
            const double a = M_PI * x * band * 0.94, w = x / air.half;
            const double v = (fabs(a) < 1e-9 ? 1 : sin(a) / a) * (fabs(w) < 1 ? 0.42 + 0.5 * cos(M_PI * w) + 0.08 * cos(2 * M_PI * w) : 0);
            t[k] = (float)v;
            sum += v;
        }
        for (int k = 0; k < n; k++) t[k] = (float)(t[k] / sum);
    }
}

/* n pairs of the recording from pair `from` on, its end joined to its start. */
static void take(uint64_t from, size_t n, float *out)
{
    while (n) {
        const uint64_t at = from % air.pairs;
        const size_t k = n < air.pairs - at ? n : (size_t)(air.pairs - at);
        go(air.start + at * (uint64_t)air.size);
        const size_t got = fread(air.raw, (size_t)air.size, k, air.f);
        memset(air.raw + got * (size_t)air.size, air.fmt ? 0 : 128, (k - got) * (size_t)air.size);
        for (size_t i = 0; i < 2 * k; i++) {
            float v;
            if (air.fmt == 0) v = ((float)air.raw[i] - 127.5f) * 128;
            else if (air.fmt == 1) v = (float)(int8_t)air.raw[i] * 128;
            else if (air.fmt == 2) { int16_t s; memcpy(&s, air.raw + 2 * i, 2); v = s; }
            else { memcpy(&v, air.raw + 4 * i, 4); v = isfinite(v) ? v * 32767 : 0; }
            *out++ = v;
        }
        from += k;
        n -= k;
    }
}

int ls_lap_air_fill(int16_t *out, uint64_t center, uint32_t rate, uint32_t n)
{
    if (!air.f || !rate) return -1;
    if (!n) {                                     /* the receiver is asked several times a frame, a recording runs by the clock */
        const bool due = air.due;
        air.due = false;
        return due ? 0 : -2;
    }
    air.heard_center = center;
    air.heard_rate = rate;
    air.idle = 0;
    const double step = air.rate / rate, off = air.center ? (double)(int64_t)(center - air.center) : 0;
    const uint64_t round = (uint64_t)air.at / air.pairs;
    const bool there = fabs(off) < (air.rate + rate) / 2;
    if (there) {
        taps_for(step);
        const uint64_t first = (uint64_t)air.at + (uint64_t)(4 * air.pairs * (1 + (uint64_t)air.half / air.pairs));   /* never before the start */
        const uint64_t from = first - (uint64_t)air.half + 1;
        const size_t need = (size_t)ceil(n * step) + 2 * (size_t)air.half + 2;
        if (need > air.in_cap) {
            free(air.in); free(air.raw);
            air.in = malloc(need * 2 * sizeof(float));
            air.raw = malloc(need * (size_t)air.size);
            air.in_cap = air.in && air.raw ? need : 0;
            if (!air.in_cap) return -1;
        }
        take(from, need, air.in);
        if (off) {                                /* what stands at the app's centre goes to zero */
            /* The phase is counted from the recording's first sample, so a frame joins the one before it. */
            const double turn = -off / air.rate, first_turn = fmod(turn * (double)((uint64_t)air.at), 1) - turn * (air.half - 1);
            double c = cos(2 * M_PI * first_turn), s = sin(2 * M_PI * first_turn);
            const double dc = cos(2 * M_PI * turn), ds = sin(2 * M_PI * turn);
            for (size_t i = 0; i < need; i++) {
                const float a = air.in[2 * i], b = air.in[2 * i + 1];
                air.in[2 * i] = (float)(a * c - b * s);
                air.in[2 * i + 1] = (float)(a * s + b * c);
                const double nc = c * dc - s * ds;
                s = c * ds + s * dc;
                c = nc;
            }
        }
    }
    const double base = floor(air.at);
    for (uint32_t i = 0; i < n; i++) {
        float a = 0, b = 0;
        if (there && air.taps) {
            const double at = air.at - base + i * step;
            size_t k = (size_t)at;
            int p = (int)((at - (double)k) * PHASES + 0.5);
            if (p == PHASES) { p = 0; k++; }
            const float *t = air.taps + (size_t)p * 2 * (size_t)air.half, *x = air.in + 2 * k;
            for (int j = 0; j < 2 * air.half; j++) { a += t[j] * x[2 * j]; b += t[j] * x[2 * j + 1]; }
        }
        /* The receiver's own last bit, so an empty band is quiet and not a wall of zeros. */
        air.dither = air.dither * 1103515245u + 12345u;
        a += (float)(int)(air.dither >> 16 & 15) - 7.5f;
        b += (float)(int)(air.dither >> 20 & 15) - 7.5f;
        out[2 * i] = (int16_t)(a > 32767 ? 32767 : a < -32767 ? -32767 : a);
        out[2 * i + 1] = (int16_t)(b > 32767 ? 32767 : b < -32767 ? -32767 : b);
    }
    air.at += n * step;
    return (uint64_t)air.at / air.pairs != round;
}

void ls_lap_air_frame(void) { air.due = true; }

bool ls_lap_air_open(const char *spec)
{
    if (air.f) fclose(air.f);
    free(air.taps); free(air.in); free(air.raw);
    memset(&air, 0, sizeof(air));
    if (!spec || !*spec) return true;
    char fmt[8] = "";
    double rate = 0;
    unsigned long long center = 0, start = 0, pairs = 0;
    int used = 0;
    static const char *const FORMATS[] = { "u8", "s8", "s16", "f32" };
    static const int SIZES[] = { 2, 2, 4, 8 };
    if (sscanf(spec, "%7[a-z0-9],%lf,%llu,%llu,%llu,%n", fmt, &rate, &center, &start, &pairs, &used) != 5 || !used) return false;
    int k = 0;
    while (k < 4 && strcmp(fmt, FORMATS[k])) k++;
    if (k == 4 || !(rate >= 1000 && rate <= 1e8)) return false;
#ifdef _WIN32
    extern FILE *ls_lap_air_wide(const char *utf8);
    air.f = ls_lap_air_wide(spec + used);
#else
    air.f = fopen(spec + used, "rb");
#endif
    if (!air.f) return false;
    const int64_t len = tell_end(air.f);
    const uint64_t have = len > (int64_t)start ? ((uint64_t)len - start) / (uint64_t)SIZES[k] : 0;
    air.fmt = k; air.size = SIZES[k]; air.rate = rate; air.center = center; air.start = start;
    air.pairs = pairs && pairs < have ? pairs : have;
    air.dither = 1;
    if (air.pairs < 64) { fclose(air.f); air.f = NULL; return false; }
    return true;
}

void ls_lap_air_seek(double seconds)
{
    if (air.f && seconds >= 0) air.at = fmod(seconds * air.rate, (double)air.pairs);
}

void ls_lap_air_say(void)
{
    static int frames;
    if (!air.f || ++frames % 6) return;
    if (++air.idle > 2) air.heard_rate = 0;       /* nobody has asked for samples since */
    printf("\nair: %.3f %llu %u\n", fmod(air.at, (double)air.pairs) / air.rate, air.heard_rate ? (unsigned long long)air.heard_center : 0ull, (unsigned)air.heard_rate);
}

#ifdef _WIN32
#include <windows.h>
FILE *ls_lap_air_wide(const char *utf8)
{
    wchar_t w[1024];
    return MultiByteToWideChar(CP_UTF8, 0, utf8, -1, w, 1024) ? _wfopen(w, L"rb") : NULL;
}
#endif
