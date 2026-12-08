#include "ls_lap_burst_synth.h"
#include "ls_lap_sx_ook.h"

#include <stdio.h>
#include <stdlib.h>

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "line %d: %s\n", __LINE__, #expr); exit(1); \
} } while (0)

static void ook(void)
{
    const int32_t runs[] = {500, -500, 500, -500};
    int8_t iq[420];
    ls_burst_synth_result_t r = ls_burst_synth(runs, 4, false, 0, 10, 3, iq, 210);
    CHECK(!r.truncated && r.pairs == 210 && r.trigger_pair == 10);
    for (size_t i = 0; i < r.pairs; ++i) {
        int power = iq[2*i] * iq[2*i] + iq[2*i+1] * iq[2*i+1];
        bool mark = i >= 10 && (i - 10) / 50 % 2 == 0;
        CHECK(power == (mark ? 10000 : 2));
    }
}

static void fsk(uint32_t dev)
{
    const int32_t runs[] = {500, -500, 500};
    int8_t iq[300];
    ls_burst_synth_result_t r = ls_burst_synth(runs, 3, true, dev, 0, 2, iq, 150);
    CHECK(!r.truncated && r.pairs == 150);
    double hz = dev ? dev : 25000;
    for (size_t i = 1; i < r.pairs; ++i) {
        int a = iq[2*i-2], b = iq[2*i-1], c = iq[2*i], d = iq[2*i+1];
        double measured = atan2(a*d - b*c, a*c + b*d) * LS_BURST_SYNTH_RATE_HZ / 6.28318530718;
        CHECK(fabs(measured - (i / 50 == 1 ? -hz : hz)) < hz * 0.05);
    }
}

static void limits(void)
{
    const int32_t runs[] = {501, -499};
    int8_t iq[224];
    iq[200] = iq[220] = 42;
    ls_burst_synth_result_t r = ls_burst_synth(runs, 2, false, 0, 10, 1, iq, 112);
    CHECK(r.truncated && r.pairs == 100 && r.trigger_pair == 10 && iq[200] == 42);
    r = ls_burst_synth(runs, 2, false, 0, 10, 2, iq, 110);
    CHECK(!r.truncated && r.pairs == 110 && iq[220] == 42);
    r = ls_burst_synth(runs, 2, false, 0, 100, 1, iq, 80);
    CHECK(r.truncated && r.pairs == 80 && r.trigger_pair == 79);
    for (size_t count = 0; count <= 1; ++count)
        CHECK(ls_burst_synth(runs, count, false, 0, 0, 1, iq, 100).pairs == 0);
}

static void rssi_level(ls_sx_ook_t *s, uint64_t start, float dbm)
{
    for (unsigned offset = 0; offset <= 120; offset += 40)
        CHECK(!ls_sx_ook_sample(s, start + offset, dbm));
}

static void rssi_edges(void)
{
    int32_t runs[3];
    ls_sx_ook_t s = {.runs = runs, .capacity = 3, .gap_us = 2000, .max_us = 5000,
                     .threshold_db = 6};
    CHECK(!ls_sx_ook_sample(&s, 0, -100));
    rssi_level(&s, 100, -75);
    rssi_level(&s, 600, -100);
    rssi_level(&s, 1100, -75);
    rssi_level(&s, 1600, -100);
    CHECK(ls_sx_ook_sample(&s, 3600, -100));
    CHECK(s.first_us == 100 && !s.clipped && s.count == 3);
    CHECK(runs[0] == 500 && runs[1] == -500 && runs[2] == 500);
    CHECK(!ls_sx_ook_sample(&s, 3700, -100));
    s.capacity = 2;
    rssi_level(&s, 4000, -75);
    rssi_level(&s, 4500, -100);
    rssi_level(&s, 5000, -75);
    rssi_level(&s, 5500, -100);
    CHECK(ls_sx_ook_sample(&s, 7500, -100));
    CHECK(s.count == 2 && s.clipped && s.first_us == 4000);
    s.capacity = 3;
    s.max_us = 1300;
    rssi_level(&s, 8000, -75);
    rssi_level(&s, 8500, -100);
    rssi_level(&s, 9000, -75);
    rssi_level(&s, 9500, -100);
    CHECK(ls_sx_ook_sample(&s, 11500, -100));
    CHECK(s.count == 3 && s.clipped && runs[2] == 300);
}

int main(void)
{
    ook();
    fsk(0);
    fsk(13700);
    limits();
    rssi_edges();
    puts("burst_synth: PASS (2 kBd OOK, continuous +/-FSK, truncation, short captures, RSSI edges)");
    return 0;
}
