/* See lap_rate.h. */
#include "lap_rate.h"
#include <string.h>

uint32_t lap_rate_in(const lap_radio_range_t *r, int n, uint32_t least, uint32_t step)
{
    uint64_t slowest = 0, fastest = 0;
    for (int i = 0; i < n; i++) {
        if (!r[i].max_hz || r[i].max_hz < r[i].min_hz) continue;
        if (r[i].max_hz > fastest) fastest = r[i].max_hz;
        if (r[i].max_hz < least) continue;
        const uint64_t from = r[i].min_hz > least ? r[i].min_hz : least;
        if (!slowest || from < slowest) slowest = from;
    }
    uint64_t whole = 0;
    for (int i = 0; step && i < n; i++) {
        const uint64_t from = r[i].min_hz > least ? r[i].min_hz : least, at = (from + step - 1) / step * step;
        if (at && at <= r[i].max_hz && (!whole || at < whole)) whole = at;
    }
    return (uint32_t)(whole ? whole : slowest ? slowest : fastest);
}

uint32_t lap_rate(int radio, uint32_t least, uint32_t step)
{
    static lap_radio_info2_t in;        /* half a kilobyte: not on the stack */
    memset(&in, 0, sizeof(in));
    if (!lap_radio_info2(radio, &in, sizeof(in)) && in.rate_count && in.rate_count <= LAP_RADIO_RANGES_MAX) return lap_rate_in(in.rates, in.rate_count, least, step);
    lap_radio_info_t list[LAP_RADIOS_MAX];
    const int n = lap_radio_list(list, LAP_RADIOS_MAX);
    if (radio < 0 || radio >= n || !list[radio].max_rate) return 0;
    const lap_radio_range_t one = { list[radio].min_rate, list[radio].max_rate };
    return lap_rate_in(&one, 1, least, step);
}
