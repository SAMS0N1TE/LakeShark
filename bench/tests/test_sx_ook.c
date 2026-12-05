#include "ls_lap_sx_ook.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "line %d: %s\n", __LINE__, #expr); exit(1); \
} } while (0)

/* GetRssiInst clocks 3 bytes at 2 MHz (12 us), plus BUSY, locks and SPI driver. */
enum { POLL_US = 40, CHIP_US = 350, GAP_US = 8000 };
typedef struct {
    ls_sx_ook_t slicer;
    int32_t runs[64];
    uint32_t rng;
    unsigned poll, bursts;
} fixture_t;

static double uniform(fixture_t *f)
{
    uint32_t x = f->rng;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    f->rng = x;
    return (x + 0.5) / 4294967296.0;
}

/* Complex Gaussian noise with mean power -105 dBm (Rayleigh envelope).
   Add the carrier in voltage before the SX's half-dB RSSI quantization. */
static float rssi(fixture_t *f, double carrier)
{
    double power = -log(uniform(f));
    double phase = 6.283185307179586 * uniform(f);
    power += carrier * carrier + 2 * carrier * sqrt(power) * cos(phase);
    if (f->poll % 7919 == 355) return -84.0f;
    return (float)(0.5 * round(2 * (-105 + 10 * log10(power))));
}

static void start(fixture_t *f)
{
    f->rng = 0x73bf92d1u;
    f->slicer = (ls_sx_ook_t){ .runs = f->runs, .capacity = 64, .gap_us = GAP_US,
                               .max_us = 1000000, .threshold_db = 8 };
    for (; f->poll * POLL_US < 4000; ++f->poll)
        ls_sx_ook_track_idle(&f->slicer, rssi(f, 0), 0.5f);
}

static void sample(fixture_t *f, float dbm)
{
    if (ls_sx_ook_sample(&f->slicer, (uint64_t)f->poll * POLL_US, dbm))
        ++f->bursts;
    ++f->poll;
}

static void noise(void)
{
    fixture_t f = {0};
    start(&f);
    for (unsigned i = 0; i < 30000000 / POLL_US; ++i) {
        sample(&f, rssi(&f, 0));
        if (f.slicer.active) fprintf(stderr, "idle trigger at %llu us: floor %.2f, upper %.2f\n",
                (unsigned long long)f.slicer.first_us, f.slicer.floor, f.slicer.upper);
        CHECK(!f.slicer.active && f.bursts == 0);
    }
}

static void frame_spaces(int db, int space_db);
static void frame(int db) { frame_spaces(db, -1000); }

/* space_db: carrier left in the spaces (a close transmitter's leak); -1000 for none. */
static void frame_spaces(int db, int space_db)
{
    /* PT2262 short/long marks and spaces, ending with the sync mark. */
    static const int chips[] = {1,-3,1,-3,3,-1,3,-1,1,-3,3,-1,1,-3,1,-3,
                                3,-1,1,-3,3,-1,3,-1,1};
    fixture_t f = {0};
    start(&f);
    unsigned start_us = f.poll * POLL_US, end = start_us;
    double carrier = pow(10, db / 20.0), leak = space_db > -1000 ? pow(10, space_db / 20.0) : 0;
    unsigned n = sizeof(chips) / sizeof(chips[0]);
    for (unsigned i = 0; i < n; ++i) {
        end += abs(chips[i]) * CHIP_US;
        while (f.poll * POLL_US < end)
            sample(&f, rssi(&f, chips[i] > 0 ? carrier : leak));
    }
    while (f.poll * POLL_US < end + 2 * GAP_US)
        sample(&f, rssi(&f, 0));
    CHECK(f.bursts == 1 && !f.slicer.active && !f.slicer.clipped);
    printf("%d dB (spaces %d): %u signed runs\n", db, space_db, f.slicer.count);
    CHECK(f.slicer.count >= 3);
    if (db == 15 || space_db > -1000) {
        CHECK(f.slicer.count == n);
        CHECK(f.slicer.first_us == start_us);
        for (unsigned i = 0; i < n; ++i)
            CHECK(lround((double)f.runs[i] / CHIP_US) == chips[i]);
    }
}

/* Faster polls cannot shorten the persistence time. A scheduling gap
   between two high readings cannot establish continuity either. */
static void persistence(void)
{
    ls_sx_ook_t s = { .threshold_db = 8 };
    ls_sx_ook_track_idle(&s, -105, 0.5f);
    for (unsigned t = 0; t <= 80; t += 20) {
        CHECK(!ls_sx_ook_sample(&s, t, -90));
        CHECK(!s.active);
    }
    CHECK(!ls_sx_ook_sample(&s, 400, -90) && !s.active);
    CHECK(!ls_sx_ook_sample(&s, 450, -90) && !s.active);
    CHECK(!ls_sx_ook_sample(&s, 500, -90) && s.active);
    CHECK(s.first_us == 400);
}

static void constant_carrier(void)
{
    fixture_t f = {0};
    start(&f);
    f.slicer.max_us = 200000;
    for (unsigned i = 0; i < 600000 / POLL_US; ++i)
        sample(&f, rssi(&f, 10.0));
    CHECK(f.bursts == 0 && f.slicer.active);
    /* One noisy poll near the deadline must not restart the quiet gap. */
    for (unsigned t = 0; t <= GAP_US + POLL_US; t += POLL_US)
        sample(&f, t == GAP_US - POLL_US ? -84.0f : -105.0f);
    CHECK(f.bursts == 1 && !f.slicer.active && f.slicer.clipped);
    CHECK(f.slicer.count == 1 && f.runs[0] == (int32_t)f.slicer.max_us);
}

int main(void)
{
    persistence();
    noise();
    frame(15);
    frame(8);
    frame_spaces(60, 30);
    frame_spaces(45, 25);
    constant_carrier();
    puts("sx_ook: PASS (30 s idle, 15/8 dB frames, leaky spaces, bounded 600 ms carrier)");
    return 0;
}
