/* LS_TEST_SOURCES: components/lakeshark/core/touch_lat.c */

#include "ls_test.h"
#include "touch_lat.h"

#include <string.h>

LS_CASE(a_fresh_record_reads_zero_everywhere)
{
    touch_lat_t t;
    touch_lat_reset(&t);
    char line[200];
    touch_lat_format(&t, line, sizeof(line));
    LS_CHECK(strstr(line, "reads=0 ") != NULL);
    LS_CHECK(strstr(line, "probe_p95_ms=0 ") != NULL);
    LS_CHECK(touch_lat_probe_pct(&t, 95) == 0);
}

LS_CASE(a_sampler_held_off_shows_as_late_gaps)
{
    touch_lat_t t;
    touch_lat_reset(&t);
    for (int i = 0; i < 100; i++) touch_lat_gap(&t, 10200);   /* every 10 ms, as it should */
    LS_CHECK(t.gap_late == 0);
    touch_lat_gap(&t, 29999);                                 /* just under late */
    LS_CHECK(t.gap_late == 0);
    touch_lat_gap(&t, 30000);
    touch_lat_gap(&t, 180000);                                /* held off by a decoder */
    LS_CHECK(t.gap_late == 2);
    LS_CHECK(t.gap_max_us == 180000);
    char line[200];
    touch_lat_format(&t, line, sizeof(line));
    LS_CHECK(strstr(line, "gap_max_ms=180 ") != NULL);
    LS_CHECK(strstr(line, "late=2 ") != NULL);
}

LS_CASE(probe_percentiles_are_nearest_rank)
{
    touch_lat_t t;
    touch_lat_reset(&t);
    for (uint32_t i = 1; i <= 20; i++) touch_lat_probe(&t, i * 1000);   /* 1..20 ms */
    LS_CHECK(touch_lat_probe_pct(&t, 50) == 10000);
    LS_CHECK(touch_lat_probe_pct(&t, 95) == 19000);
    LS_CHECK(touch_lat_probe_pct(&t, 100) == 20000);
    LS_CHECK(touch_lat_probe_pct(&t, 0) == 1000);
}

LS_CASE(one_slow_probe_out_of_ten_reaches_p95)
{
    touch_lat_t t;
    touch_lat_reset(&t);
    for (int i = 0; i < 9; i++) touch_lat_probe(&t, 30000);
    touch_lat_probe(&t, 400000);
    LS_CHECK(touch_lat_probe_pct(&t, 95) == 400000);
    LS_CHECK(touch_lat_probe_pct(&t, 50) == 30000);
}

LS_CASE(only_the_newest_probes_are_kept)
{
    touch_lat_t t;
    touch_lat_reset(&t);
    for (int i = 0; i < TOUCH_LAT_PROBES; i++) touch_lat_probe(&t, 500000);
    for (int i = 0; i < TOUCH_LAT_PROBES; i++) touch_lat_probe(&t, 20000);
    LS_CHECK(t.probes == 2 * TOUCH_LAT_PROBES);
    LS_CHECK(touch_lat_probe_pct(&t, 100) == 20000);
}

LS_CASE(lost_probes_are_counted_and_printed)
{
    touch_lat_t t;
    touch_lat_reset(&t);
    touch_lat_probe_lost(&t);
    touch_lat_probe_lost(&t);
    char line[200];
    touch_lat_format(&t, line, sizeof(line));
    LS_CHECK(strstr(line, "lost=2 ") != NULL);
}

LS_CASE(the_line_has_no_decimal_point)
{
    /* The console task prints it: integers only. */
    touch_lat_t t;
    touch_lat_reset(&t);
    touch_lat_gap(&t, 10499);
    touch_lat_probe(&t, 33333);
    char line[200];
    touch_lat_format(&t, line, sizeof(line));
    LS_CHECK(strchr(line, '.') == NULL);
    LS_CHECK(strstr(line, "gap_avg_ms=10 ") != NULL);
    LS_CHECK(strstr(line, "probe_max_ms=33") != NULL);
}

LS_CASE(one_failed_read_is_not_a_lift)
{
    LS_CHECK(touch_hold(true, 1, 10000));
    LS_CHECK(touch_hold(true, 1, 900000));          /* held off by a storage write, first read fails */
    LS_CHECK(touch_hold(true, 20, 200000));         /* many, but all within the hold */
    LS_CHECK(!touch_hold(true, TOUCH_HOLD_FAILS, TOUCH_HOLD_US + 1));   /* the chip is gone */
    LS_CHECK(!touch_hold(false, 1, 0));             /* and it never makes a touch */
}
