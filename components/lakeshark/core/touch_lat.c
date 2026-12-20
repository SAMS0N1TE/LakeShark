#include "touch_lat.h"

#include <stdio.h>
#include <string.h>

void touch_lat_reset(touch_lat_t *t)
{
    memset(t, 0, sizeof(*t));
}

void touch_lat_gap(touch_lat_t *t, uint32_t us)
{
    t->reads++;
    t->gap_sum_us += us;
    if (us > t->gap_max_us) t->gap_max_us = us;
    if (us >= TOUCH_LAT_LATE_US) t->gap_late++;
}

void touch_lat_probe(touch_lat_t *t, uint32_t us)
{
    t->probe_us[t->probes % TOUCH_LAT_PROBES] = us;
    t->probes++;
}

void touch_lat_probe_lost(touch_lat_t *t)
{
    t->probe_lost++;
}

uint32_t touch_lat_probe_pct(const touch_lat_t *t, int pct)
{
    const uint32_t n = t->probes < TOUCH_LAT_PROBES ? t->probes : TOUCH_LAT_PROBES;
    if (!n) return 0;
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    uint32_t v[TOUCH_LAT_PROBES];
    memcpy(v, t->probe_us, n * sizeof(v[0]));
    for (uint32_t i = 1; i < n; i++) {          /* at most 64: insertion sort */
        const uint32_t x = v[i];
        uint32_t j = i;
        for (; j && v[j - 1] > x; j--) v[j] = v[j - 1];
        v[j] = x;
    }
    /* nearest rank: the smallest value with at least pct percent at or under it */
    uint32_t rank = (uint32_t)((pct * n + 99) / 100);
    if (rank < 1) rank = 1;
    return v[rank - 1];
}

static unsigned ms(uint32_t us) { return (unsigned)((us + 500u) / 1000u); }

int touch_lat_format(const touch_lat_t *t, char *buf, size_t n)
{
    const unsigned avg = t->reads ? (unsigned)((t->gap_sum_us / t->reads + 500u) / 1000u) : 0u;
    const uint32_t kept = t->probes < TOUCH_LAT_PROBES ? t->probes : TOUCH_LAT_PROBES;
    uint32_t max = 0;
    for (uint32_t i = 0; i < kept; i++)
        if (t->probe_us[i] > max) max = t->probe_us[i];
    return snprintf(buf, n,
                    "touch: reads=%lu gap_avg_ms=%u gap_max_ms=%u late=%lu"
                    " probes=%lu lost=%lu probe_p50_ms=%u probe_p95_ms=%u probe_max_ms=%u",
                    (unsigned long)t->reads, avg, ms(t->gap_max_us), (unsigned long)t->gap_late,
                    (unsigned long)t->probes, (unsigned long)t->probe_lost,
                    ms(touch_lat_probe_pct(t, 50)), ms(touch_lat_probe_pct(t, 95)), ms(max));
}
