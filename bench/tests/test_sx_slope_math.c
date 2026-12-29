#include <assert.h>
#include "ls_sx_slope_math.h"

int main(void)
{
    assert(SX_SLOPE_RATE * SX_SLOPE_TICK_US == 1000000);

    assert(sx_slope_next_compare(64) == 128);
    assert(sx_slope_next_compare(119) == 128);
    assert(sx_slope_next_compare(120) == 192);
    assert(sx_slope_next_compare(301) == 320);
    assert(sx_slope_next_compare(0xffffffffu) == 0x100000040ull);
    assert(sx_slope_sample_slot(95) == 1 && sx_slope_sample_slot(96) == 2);
    assert(sx_slope_missing_slots(0, 9) == 0 && sx_slope_missing_slots(8, 9) == 0);
    assert(sx_slope_missing_slots(8, 10) == 1 && sx_slope_missing_slots(8, 11) == 2);
    assert(!sx_slope_busy_retry(0, 1, false));
    assert(!sx_slope_busy_retry(7, 8, true));
    assert(sx_slope_busy_retry(7, 8, false));
    assert(!sx_slope_busy_retry(7, 9, false));
    assert(sx_slope_correctable(sx_slope_missing_slots(7, 9), false, 2));
    assert(sx_slope_correctable(1, false, 2));
    assert(!sx_slope_correctable(1, true, 2));
    assert(!sx_slope_correctable(1, false, 1));
    assert(!sx_slope_correctable(2, false, 8));

    assert(sx_slope_collect_early(13 * 360, 360));
    assert(sx_slope_collect_early(31 * 360, 360));
    assert(!sx_slope_collect_early(32 * 360, 360));
    assert(sx_slope_collect_retry(64 * 360, 360, false));
    assert(!sx_slope_collect_retry(64 * 360, 360, true));
    assert(!sx_slope_collect_retry(96 * 360, 360, false));

    assert(sx_slope_tick_usable(100, 0));
    assert(!sx_slope_tick_usable(131, 100));
    assert(sx_slope_tick_usable(132, 100));
    assert(sx_slope_tick_usable(164, 100));

    bool gap = false;
    assert(sx_slope_pace(100, 0, &gap) == 100 && gap);
    gap = false;
    assert(sx_slope_pace(121, 164, &gap) == 164 && !gap);
    assert(sx_slope_pace(195, 164, &gap) == 164 && !gap);
    assert(sx_slope_pace(227, 164, &gap) == 164 && !gap);
    assert(sx_slope_pace(228, 164, &gap) == 228 && gap);
    gap = false;
    assert(sx_slope_pace(2245, 260, &gap) == 2245 && gap);
    gap = false;
    assert(sx_slope_pace(2270, 2309, &gap) == 2309 && !gap);

    sx_slope_math_t fm = {0};
    int16_t sample[2];
    sx_slope_pair(&fm, 160, 7850, false, sample);
    assert(sample[0] == 0 && sample[1] == -800);
    sx_slope_pair(&fm, 157, 7850, false, sample);
    assert(sample[0] == 3147 && sample[1] == -785);
    sx_slope_pair(&fm, 163, 7850, false, sample);
    assert(sample[0] < -3100 && sample[1] == -815);

    sx_slope_pair(&fm, 221, 7850, false, sample);
    assert(sample[0] == 0 && sample[1] == 1105);
    sx_slope_pair(&fm, 214, 7850, false, sample);
    assert(sample[0] == 0 && sample[1] == 1070);
    sx_slope_pair(&fm, 210, 7850, false, sample);
    assert(sample[0] == 0 && sample[1] == -1050);
    sx_slope_pair(&fm, 204, -7850, false, sample);
    assert(sample[0] == -6294 && sample[1] == -1020);

    for (unsigned raw = 0; raw <= UINT8_MAX; raw++) {
        sx_slope_pair(&fm, (uint8_t)raw, SX_SLOPE_P25_OFFSET, true, sample);
        assert(sample[0] == (int)raw * 100);
        assert(sample[1] == -5 * (int)raw - 1 && sample[1] % 5 == -1);
    }
    static sx_slope_slot_t ring[SX_SLOPE_RING_PAIRS];
    const unsigned read = SX_SLOPE_RING_PAIRS - 2;
    const unsigned write = read + 4;
    ring[read].pair[0] = 10;
    ring[read].pair[1] = -800;
    ring[read + 1].pair[0] = 20;
    ring[read + 1].pair[1] = -820 + SX_SLOPE_GAP_TAG;
    ring[0].pair[0] = 30;
    ring[0].pair[1] = 1130;
    ring[1].pair[0] = 40;
    ring[1].pair[1] = -831 + SX_SLOPE_GAP_TAG;
    int16_t drained[8];

    gap = false;
    assert(sx_slope_drain(ring, read, write, drained, 4, &gap) == 4 && gap);
    assert(drained[0] == 10 && drained[1] == -800);
    assert(drained[2] == 20 && drained[3] == -820);
    assert(drained[4] == 30 && drained[5] == 1130);
    assert(drained[6] == 40 && drained[7] == -831);
    gap = false;
    assert(sx_slope_drain(ring, read, write, drained, 1, &gap) == 1 && !gap);
    assert(sx_slope_drain(ring, write, write, drained, 4, &gap) == 0 && !gap);
    return 0;
}
