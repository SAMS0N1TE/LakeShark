#include "ls_test.h"
#include "sp_core.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#define N 1024
#define CENTER 433920000u
#define SPAN 1024000u

static float line[N];
static sp_track_t trk;

static void noise(float *db, int n, float floor_db, uint32_t seed)
{
    for (int i = 0; i < n; i++) {
        seed = seed * 1664525u + 1013904223u;
        db[i] = floor_db + (float)((seed >> 16) % 200u) / 100.0f - 1.0f;
    }
}

static void carrier(float *db, int n, int bin, float level)
{
    static const float SHAPE[3] = { 0.0f, -6.0f, -15.0f };
    for (int d = -2; d <= 2; d++) {
        const int k = bin + d;
        const float v = level + SHAPE[d < 0 ? -d : d];
        if (k >= 0 && k < n && v > db[k]) db[k] = v;
    }
}

static int find_hz(const sp_track_t *t, uint64_t hz)
{
    for (int i = 0; i < t->n; i++)
        if (t->p[i].hz == hz) return i;
    return -1;
}

LS_CASE(bins_and_frequencies_map_both_ways)
{
    LS_EQ_UINT(sp_bin_hz(CENTER, SPAN, N, 512), 433920500u);
    LS_EQ_UINT(sp_bin_hz(CENTER, SPAN, N, 0), 433408500u);
    LS_EQ_INT(sp_hz_bin(CENTER, SPAN, N, 433920000u), 512);
    LS_EQ_INT(sp_hz_bin(CENTER, SPAN, N, 433408999u), 0);
    LS_EQ_INT(sp_hz_bin(CENTER, SPAN, N, 433409000u), 1);
    LS_EQ_INT(sp_hz_bin(CENTER, SPAN, N, 400000000u), 0);
    LS_EQ_INT(sp_hz_bin(CENTER, SPAN, N, 500000000u), N - 1);
    for (int b = 0; b < N; b += 37) LS_EQ_INT(sp_hz_bin(CENTER, SPAN, N, sp_bin_hz(CENTER, SPAN, N, b)), b);
    LS_CHECK(sp_in_span(CENTER, SPAN, 433408000u));
    LS_CHECK(!sp_in_span(CENTER, SPAN, 433407999u));
    LS_CHECK(sp_in_span(CENTER, SPAN, 434431999u));
    LS_CHECK(!sp_in_span(CENTER, SPAN, 434432000u));
    LS_EQ_INT(sp_merge_bins(SPAN, N, 25000u), 25);
    LS_EQ_INT(sp_merge_bins(SPAN, N, 100u), 1);
    LS_EQ_INT(sp_step_bins(SPAN, N, -12500), 13);
    LS_EQ_INT(sp_step_bins(SPAN, N, 1), 1);
    LS_EQ_INT(sp_step_bins(SPAN, N, 100000), 100);
}

LS_CASE(the_floor_is_the_median_of_the_noise)
{
    noise(line, N, -100.0f, 1u);
    carrier(line, N, 100, -40.0f);
    carrier(line, N, 300, -60.0f);
    LS_NEAR(sp_floor(line, N), -100.0, 1.0);
    LS_NEAR(sp_floor(line, 0), SP_NO_DB, 0.001);
}

LS_CASE(peaks_come_strongest_first_and_close_ones_merge)
{
    noise(line, N, -100.0f, 2u);
    carrier(line, N, 100, -40.0f);
    carrier(line, N, 103, -45.0f);
    carrier(line, N, 300, -60.0f);
    carrier(line, N, 700, -85.0f);
    carrier(line, N, 900, -95.0f);
    int pk[SP_FIND_MAX];
    int np = sp_find_peaks(line, N, -90.0f, 5, pk, SP_FIND_MAX);
    LS_EQ_INT(np, 3);
    LS_EQ_INT(pk[0], 100);
    LS_EQ_INT(pk[1], 300);
    LS_EQ_INT(pk[2], 700);
    np = sp_find_peaks(line, N, -90.0f, 1, pk, SP_FIND_MAX);
    LS_EQ_INT(np, 4);
    LS_EQ_INT(pk[0], 100);
    LS_EQ_INT(pk[1], 103);
    LS_EQ_INT(sp_find_peaks(line, N, -90.0f, 5, pk, 2), 2);
    LS_EQ_INT(pk[1], 300);
    LS_EQ_INT(sp_find_peaks(line, N, -30.0f, 5, pk, SP_FIND_MAX), 0);
    LS_EQ_INT(sp_max_bin(line, N), 100);
}

LS_CASE(next_peak_walks_down_the_levels_and_wraps)
{
    noise(line, N, -100.0f, 3u);
    carrier(line, N, 100, -40.0f);
    carrier(line, N, 300, -60.0f);
    carrier(line, N, 700, -85.0f);
    int pk[SP_FIND_MAX];
    const int np = sp_find_peaks(line, N, -90.0f, 5, pk, SP_FIND_MAX);
    LS_EQ_INT(np, 3);
    LS_EQ_INT(sp_next_peak(pk, np, line, N, 100, 5), 300);
    LS_EQ_INT(sp_next_peak(pk, np, line, N, 101, 5), 300);
    LS_EQ_INT(sp_next_peak(pk, np, line, N, 300, 5), 700);
    LS_EQ_INT(sp_next_peak(pk, np, line, N, 700, 5), 100);
    LS_EQ_INT(sp_next_peak(pk, np, line, N, 500, 5), 100);
    line[650] = -70.0f;
    LS_EQ_INT(sp_next_peak(pk, np, line, N, 650, 5), 700);
    LS_EQ_INT(sp_next_peak(pk, np, line, N, -1, 5), 100);
    LS_EQ_INT(sp_next_peak(pk, 0, line, N, 5, 5), -1);
}

LS_CASE(the_tracker_follows_a_drifting_carrier_and_counts_its_sweeps)
{
    sp_track_reset(&trk);
    const sp_track_cfg_t cfg = { 10.0f, 5000u };
    for (int k = 0; k < 20; k++) {
        noise(line, N, -100.0f, 100u + (uint32_t)k);
        carrier(line, N, 200 + (k & 1) * 2, k == 7 ? -45.0f : -50.0f);
        if (k >= 5 && k < 10) carrier(line, N, 600, -70.0f);
        sp_track_feed(&trk, line, N, CENTER, SPAN, &cfg, 10000u + 500u * (uint32_t)k);
    }
    LS_EQ_INT(trk.n, 2);
    LS_EQ_UINT(trk.sweeps, 20);
    LS_NEAR(trk.floor_db, -100.0, 1.0);
    int order[SP_TRACK_MAX];
    LS_EQ_INT(sp_track_rank(&trk, SP_SORT_HOLD, true, order, SP_TRACK_MAX), 2);
    const sp_peak_t *a = &trk.p[order[0]], *b = &trk.p[order[1]];
    LS_EQ_UINT(a->hz, sp_bin_hz(CENTER, SPAN, N, 202));
    LS_EQ_UINT(a->sweeps_up, 20);
    LS_CHECK(a->up && a->in_span);
    LS_NEAR(a->hold_db, -45.0, 0.01);
    LS_NEAR(a->now_db, -50.0, 0.01);
    LS_NEAR(a->over_db, 50.0, 1.5);
    LS_EQ_UINT(a->first_ms, 10000u);
    LS_EQ_UINT(a->last_ms, 19500u);
    LS_EQ_INT(sp_track_up_pct(&trk, a), 100);
    LS_EQ_UINT(b->hz, sp_bin_hz(CENTER, SPAN, N, 600));
    LS_EQ_UINT(b->sweeps_up, 5);
    LS_CHECK(!b->up && b->in_span);
    LS_NEAR(b->hold_db, -70.0, 0.01);
    LS_NEAR(b->now_db, -100.0, 1.5);
    LS_EQ_UINT(b->first_ms, 12500u);
    LS_EQ_UINT(b->last_ms, 14500u);
    LS_EQ_INT(sp_track_up_pct(&trk, b), 33);
    LS_EQ_INT(sp_track_find(&trk, a->id), order[0]);
    LS_EQ_INT(sp_track_find(&trk, 999u), -1);
    float h[SP_HIST];
    LS_EQ_INT(a->hist_n, 9);
    LS_EQ_INT(sp_track_history(a, h, SP_HIST), 9);
    LS_NEAR(h[0], -50.0, 0.01);
    LS_NEAR(h[3], -45.0, 0.01);
    LS_NEAR(h[8], -50.0, 0.01);
    LS_EQ_INT(sp_track_history(a, h, 6), 6);
    LS_NEAR(h[0], -45.0, 0.01);
    sp_track_reset(&trk);
    LS_EQ_INT(trk.n, 0);
    LS_EQ_UINT(trk.sweeps, 0);
}

LS_CASE(a_full_tracker_gives_the_weakest_quiet_slot_to_a_new_signal)
{
    sp_track_reset(&trk);
    const sp_track_cfg_t cfg = { 10.0f, 5000u };
    noise(line, N, -100.0f, 7u);
    for (int i = 0; i < SP_TRACK_MAX; i++) carrier(line, N, 20 + 30 * i, -60.0f - 0.5f * (float)i);
    sp_track_feed(&trk, line, N, CENTER, SPAN, &cfg, 1000u);
    LS_EQ_INT(trk.n, SP_TRACK_MAX);
    noise(line, N, -100.0f, 8u);
    carrier(line, N, 5, -50.0f);
    sp_track_feed(&trk, line, N, CENTER, SPAN, &cfg, 2000u);
    LS_EQ_INT(trk.n, SP_TRACK_MAX);
    LS_CHECK(find_hz(&trk, sp_bin_hz(CENTER, SPAN, N, 5)) >= 0);
    LS_EQ_INT(find_hz(&trk, sp_bin_hz(CENTER, SPAN, N, 20 + 30 * (SP_TRACK_MAX - 1))), -1);
    LS_CHECK(find_hz(&trk, sp_bin_hz(CENTER, SPAN, N, 20)) >= 0);
}

LS_CASE(the_table_sorts_four_ways_and_keeps_to_the_span)
{
    sp_track_reset(&trk);
    trk.n = 3;
    trk.p[0] = (sp_peak_t){ .hz = 433500000u, .hold_db = -60.0f, .now_db = -70.0f, .sweeps_up = 5, .id = 1, .in_span = true };
    trk.p[1] = (sp_peak_t){ .hz = 433900000u, .hold_db = -40.0f, .now_db = -80.0f, .sweeps_up = 2, .id = 2, .in_span = true };
    trk.p[2] = (sp_peak_t){ .hz = 433100000u, .hold_db = -30.0f, .now_db = -20.0f, .sweeps_up = 9, .id = 3 };
    int o[SP_TRACK_MAX];
    LS_EQ_INT(sp_track_rank(&trk, SP_SORT_HOLD, true, o, SP_TRACK_MAX), 2);
    LS_EQ_INT(o[0], 1);
    LS_EQ_INT(o[1], 0);
    LS_EQ_INT(sp_track_rank(&trk, SP_SORT_HOLD, false, o, SP_TRACK_MAX), 3);
    LS_EQ_INT(o[0], 2);
    LS_EQ_INT(sp_track_rank(&trk, SP_SORT_NOW, true, o, SP_TRACK_MAX), 2);
    LS_EQ_INT(o[0], 0);
    LS_EQ_INT(sp_track_rank(&trk, SP_SORT_FREQ, false, o, SP_TRACK_MAX), 3);
    LS_EQ_INT(o[0], 2);
    LS_EQ_INT(o[1], 0);
    LS_EQ_INT(o[2], 1);
    LS_EQ_INT(sp_track_rank(&trk, SP_SORT_UP, true, o, SP_TRACK_MAX), 2);
    LS_EQ_INT(o[0], 0);
    LS_EQ_INT(sp_track_rank(&trk, SP_SORT_HOLD, true, o, 1), 1);
    LS_EQ_INT(o[0], 1);
    LS_EQ_INT(sp_track_find(&trk, 3u), 2);
    LS_EQ_INT(sp_track_find(&trk, 0u), -1);
}

LS_CASE(readouts_format_hertz_offsets_levels_and_ages)
{
    char b[64];
    sp_fmt_hz(b, sizeof(b), 433920000u);
    LS_EQ_STR(b, "433.920.000");
    sp_fmt_hz(b, sizeof(b), 5960000123ull);
    LS_EQ_STR(b, "5960.000.123");
    sp_fmt_mhz3(b, sizeof(b), 433920499u);
    LS_EQ_STR(b, "433.920");
    sp_fmt_mhz3(b, sizeof(b), 433920500u);
    LS_EQ_STR(b, "433.921");
    sp_fmt_dhz(b, sizeof(b), 125000);
    LS_EQ_STR(b, "+125.000 kHz");
    sp_fmt_dhz(b, sizeof(b), -1250000);
    LS_EQ_STR(b, "-1.250000 MHz");
    sp_fmt_dhz(b, sizeof(b), 500);
    LS_EQ_STR(b, "+500 Hz");
    sp_fmt_dhz(b, sizeof(b), -12);
    LS_EQ_STR(b, "-12 Hz");
    sp_fmt_dhz(b, sizeof(b), 0);
    LS_EQ_STR(b, "0 Hz");
    sp_fmt_db1(b, sizeof(b), -45.26f);
    LS_EQ_STR(b, "-45.3");
    sp_fmt_db1(b, sizeof(b), -0.06f);
    LS_EQ_STR(b, "-0.1");
    sp_fmt_db1(b, sizeof(b), -0.04f);
    LS_EQ_STR(b, "0.0");
    sp_fmt_db1(b, sizeof(b), 38.14f);
    LS_EQ_STR(b, "38.1");
    sp_fmt_age(b, sizeof(b), 59999u);
    LS_EQ_STR(b, "59s");
    sp_fmt_age(b, sizeof(b), 60000u);
    LS_EQ_STR(b, "1m");
    sp_fmt_age(b, sizeof(b), 3600000u);
    LS_EQ_STR(b, "1h");
    sp_fmt_age(b, sizeof(b), 90000000u);
    LS_EQ_STR(b, "1d");
}

LS_CASE(clock_stamps_and_file_names_come_from_the_civil_date)
{
    char b[80];
    LS_CHECK(sp_days_from_civil(1970, 1, 1) == 0);
    LS_CHECK(sp_days_from_civil(2026, 12, 11) == 20798);
    LS_CHECK(sp_days_from_civil(2000, 2, 29) == 11016);
    LS_CHECK(sp_days_from_civil(1969, 12, 31) == -1);
    const int64_t t = sp_local_secs(2026, 12, 11, 10, 22, 33);
    LS_CHECK(t == 1796984553LL);
    sp_fmt_stamp(b, sizeof(b), t);
    LS_EQ_STR(b, "2026-12-11 10:22:33");
    sp_fmt_stamp(b, sizeof(b), t - 65);
    LS_EQ_STR(b, "2026-12-11 10:21:28");
    sp_fmt_stamp(b, sizeof(b), sp_local_secs(2024, 2, 29, 23, 59, 59) + 1);
    LS_EQ_STR(b, "2024-03-01 00:00:00");
    sp_fmt_stamp(b, sizeof(b), -1);
    LS_EQ_STR(b, "1969-12-31 23:59:59");
    sp_file_name(b, sizeof(b), "trace", t);
    LS_EQ_STR(b, "/sdcard/lakeshark/spectre/trace-20261211-102233.csv");
    sp_file_name(b, sizeof(b), "peaks", t);
    LS_EQ_STR(b, "/sdcard/lakeshark/spectre/peaks-20261211-102233.csv");
}

LS_CASE(csv_lines_for_the_trace_and_the_peak_table)
{
    char b[SP_CSV_ROW];
    LS_EQ_INT(sp_csv_trace_row(b, sizeof(b), 433920500u, -71.26f, -65.0f, -80.0f, 0.0312f), 33);
    LS_EQ_STR(b, "433920500,-71.3,-65.0,-80.0,3.12\n");
    sp_csv_trace_row(b, sizeof(b), 5960000123ull, -5.0f, 3.04f, NAN, -1.0f);
    LS_EQ_STR(b, "5960000123,-5.0,3.0,,\n");
    LS_EQ_INT(sp_csv_trace_row(b, 8, 433920500u, -71.26f, -65.0f, -80.0f, 0.5f), 7);
    LS_EQ_STR(b, "4339205");

    const int64_t t = sp_local_secs(2026, 12, 11, 10, 22, 33);
    const sp_trace_info_t info = { "SIM", "HANN", "AGC", CENTER, SPAN, N, 3, -97.34f, t };
    static char head[512];
    const int n = sp_csv_trace_head(head, sizeof(head), &info);
    LS_EQ_INT(n, (int)strlen(head));
    LS_CHECK(strstr(head, "# SPECTRE trace\n") == head);
    LS_CHECK(strstr(head, "# time,2026-12-11 10:22:33\n") != NULL);
    LS_CHECK(strstr(head, "# radio,SIM\n") != NULL);
    LS_CHECK(strstr(head, "# center_hz,433920000\n") != NULL);
    LS_CHECK(strstr(head, "# span_hz,1024000\n") != NULL);
    LS_CHECK(strstr(head, "# bins,1024\n") != NULL);
    LS_CHECK(strstr(head, "# floor_db,-97.3\n") != NULL);
    const char *cols = "freq_hz,db,hold_db,usual_db,there_pct\n";
    LS_CHECK(n >= (int)strlen(cols) && !strcmp(head + n - (int)strlen(cols), cols));

    sp_csv_peaks_head(b, sizeof(b));
    LS_EQ_STR(b, "time,rank,freq_hz,now_db,hold_db,over_floor_db,floor_db,first_seen,last_seen,sweeps_up,up_now,times,on_ms,listened_ms,width_hz\n");
    sp_peak_t p;
    memset(&p, 0, sizeof(p));
    p.hz = 433920500u;
    p.now_db = -45.2f;
    p.hold_db = -41.0f;
    p.over_db = 52.1f;
    p.first_ms = 1000u;
    p.last_ms = 66000u;
    p.sweeps_up = 123u;
    p.up = p.in_span = true;
    p.times = 4u;
    p.on_ms = 2500u;
    p.span_ms = 64000u;
    p.width_hz = 12000u;
    sp_csv_peak_row(b, sizeof(b), t, 66000u, 1, &p, -97.3f);
    LS_EQ_STR(b, "2026-12-11 10:22:33,1,433920500,-45.2,-41.0,52.1,-97.3,2026-12-11 10:21:28,2026-12-11 10:22:33,123,1,4,2500,64000,12000\n");
    p.up = p.in_span = false;
    p.last_ms = 6000u;
    sp_csv_peak_row(b, sizeof(b), t, 66000u, 2, &p, -97.3f);
    LS_EQ_STR(b, "2026-12-11 10:22:33,2,433920500,,-41.0,,-97.3,2026-12-11 10:21:28,2026-12-11 10:21:33,123,0,4,2500,64000,12000\n");
}
