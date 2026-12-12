#include "ls_test.h"
#include "sentry_log.h"

#include <stdint.h>
#include <string.h>

typedef struct {
    int n[5];
    uint32_t at[5];
} seen_t;

enum { B_START, B_UP, B_COUNTED, B_DOWN, B_BLIP };

static void feed(sentry_det_t *d, seen_t *s, uint32_t t0, uint32_t t1, float level)
{
    for (uint32_t t = t0; t <= t1; t += 200) {
        const int f = sentry_det_feed(d, t, level);
        for (int b = 0; b < 5; b++)
            if (f & (1 << b)) {
                s->n[b]++;
                s->at[b] = t;
            }
    }
}

LS_CASE(a_carrier_is_found_counted_timed_and_its_peak_named)
{
    sentry_det_t d;
    seen_t s;
    memset(&s, 0, sizeof(s));
    sentry_det_init(&d, 15.0f, 1500, 0);
    feed(&d, &s, 0, 800, 2.0f);
    feed(&d, &s, 1000, 1800, 25.0f);
    feed(&d, &s, 2000, 2000, 30.0f);
    feed(&d, &s, 2200, 3800, 25.0f);
    feed(&d, &s, 4000, 6000, 1.0f);
    LS_EQ_INT(s.n[B_START], 1);
    LS_EQ_UINT(s.at[B_START], 1000);
    LS_EQ_INT(s.n[B_UP], 1);
    LS_EQ_UINT(s.at[B_UP], 1200);
    LS_EQ_INT(s.n[B_COUNTED], 1);
    LS_EQ_UINT(s.at[B_COUNTED], 1200);
    LS_EQ_INT(s.n[B_DOWN], 1);
    LS_EQ_UINT(s.at[B_DOWN], 5400);
    LS_EQ_INT(s.n[B_BLIP], 0);
    LS_EQ_UINT(d.ev.len_ms, 2800);
    LS_NEAR(d.ev.peak_db, 30.0, 0.001);
    LS_EQ_INT(d.ev.env_n, 15);
    LS_EQ_UINT(d.ev.env_step, 1);
    LS_EQ_INT(d.ev.env[0], 25);
    LS_EQ_INT(d.ev.env[5], 30);
    LS_EQ_INT(d.ev.env[14], 25);
    LS_CHECK(!d.up && !d.counted);
    LS_EQ_UINT(sentry_det_len(&d), 0);
}

LS_CASE(spikes_are_not_carriers_and_short_ones_are_blips)
{
    sentry_det_t d;
    seen_t s;
    memset(&s, 0, sizeof(s));
    sentry_det_init(&d, 15.0f, 1000, 1000);
    feed(&d, &s, 0, 0, 20.0f);
    feed(&d, &s, 200, 800, 2.0f);
    LS_EQ_INT(s.n[B_UP], 0);
    feed(&d, &s, 1000, 1200, 20.0f);
    feed(&d, &s, 1400, 2800, 2.0f);
    LS_EQ_INT(s.n[B_BLIP], 1);
    LS_EQ_UINT(s.at[B_BLIP], 2400);
    LS_EQ_INT(s.n[B_COUNTED], 0);
    feed(&d, &s, 3000, 4400, 20.0f);
    LS_EQ_INT(s.n[B_COUNTED], 1);
    LS_EQ_UINT(s.at[B_COUNTED], 4000);
    LS_EQ_UINT(sentry_det_len(&d), 1400);
    feed(&d, &s, 4600, 6000, 2.0f);
    LS_EQ_INT(s.n[B_START], 3);
    LS_EQ_INT(s.n[B_UP], 2);
    LS_EQ_INT(s.n[B_DOWN], 1);
    LS_EQ_UINT(s.at[B_DOWN], 5600);
    LS_EQ_UINT(d.blips, 1);
    LS_EQ_UINT(d.ev.len_ms, 1400);
}

LS_CASE(hold_bridges_a_fade_the_dip_is_traced_the_tail_is_not)
{
    sentry_det_t d;
    seen_t s;
    memset(&s, 0, sizeof(s));
    sentry_det_init(&d, 10.0f, 1000, 0);
    feed(&d, &s, 0, 400, 20.0f);
    feed(&d, &s, 600, 800, 3.0f);
    feed(&d, &s, 1000, 1400, 20.0f);
    feed(&d, &s, 1600, 3000, 0.0f);
    LS_EQ_INT(s.n[B_START], 1);
    LS_EQ_INT(s.n[B_DOWN], 1);
    LS_EQ_UINT(s.at[B_DOWN], 2600);
    LS_EQ_UINT(d.ev.len_ms, 1400);
    static const uint8_t want[8] = { 20, 20, 20, 3, 3, 20, 20, 20 };
    LS_EQ_INT(d.ev.env_n, 8);
    for (int i = 0; i < 8; i++) LS_EQ_INT(d.ev.env[i], want[i]);
}

LS_CASE(a_long_carrier_folds_its_trace_into_sixteen_points)
{
    sentry_det_t d;
    sentry_det_init(&d, 10.0f, 500, 0);
    for (int i = 0; i < 1000; i++) sentry_det_feed(&d, (uint32_t)i * 100u, 10.0f + (float)i * 0.05f);
    LS_CHECK(d.up && d.counted);
    LS_EQ_INT(sentry_det_stop(&d), SENTRY_DOWN);
    LS_EQ_UINT(d.ev.len_ms, 99900);
    LS_EQ_INT(d.ev.env_n, 8);
    LS_EQ_UINT(d.ev.env_step, 128);
    for (int i = 1; i < d.ev.env_n; i++) LS_CHECK(d.ev.env[i] >= d.ev.env[i - 1]);
    LS_EQ_INT(d.ev.env[0], 16);
    LS_EQ_INT(d.ev.env[7], SENTRY_TOP_DB);
    float pts[4];
    LS_EQ_INT(sentry_env_points(&d.ev, pts, 4), 4);
    for (int i = 1; i < 4; i++) LS_CHECK(pts[i] >= pts[i - 1]);
    LS_NEAR(pts[3], 60.0, 0.001);
}

LS_CASE(trace_points_stretch_a_short_carrier_and_show_the_live_part)
{
    sentry_ev_t e;
    memset(&e, 0, sizeof(e));
    e.env_step = 1;
    sentry_env_add(&e, 10.0f);
    sentry_env_add(&e, 40.0f);
    float pts[4];
    LS_EQ_INT(sentry_env_points(&e, pts, 4), 4);
    LS_NEAR(pts[0], 10.0, 0.001);
    LS_NEAR(pts[1], 10.0, 0.001);
    LS_NEAR(pts[2], 40.0, 0.001);
    LS_NEAR(pts[3], 40.0, 0.001);
    memset(&e, 0, sizeof(e));
    e.env_n = 1;
    e.env[0] = 5;
    e.env_step = 4;
    e.acc = 30;
    e.acc_n = 3;
    LS_EQ_INT(sentry_env_points(&e, pts, 2), 2);
    LS_NEAR(pts[0], 5.0, 0.001);
    LS_NEAR(pts[1], 30.0, 0.001);
    memset(&e, 0, sizeof(e));
    LS_EQ_INT(sentry_env_points(&e, pts, 4), 0);
}

LS_CASE(the_ring_keeps_the_last_sixty_four_newest_first)
{
    static sentry_ring_t r;
    sentry_ring_clear(&r);
    LS_CHECK(sentry_ring_at(&r, 0) == NULL);
    sentry_ev_t e;
    memset(&e, 0, sizeof(e));
    for (int i = 0; i < 100; i++) {
        e.len_ms = (uint32_t)i;
        sentry_ring_push(&r, &e);
    }
    LS_EQ_INT(r.n, SENTRY_RING);
    LS_EQ_UINT(r.total, 100);
    LS_EQ_UINT(sentry_ring_at(&r, 0)->len_ms, 99);
    LS_EQ_UINT(sentry_ring_at(&r, 0)->seq, 100);
    LS_EQ_UINT(sentry_ring_at(&r, 63)->len_ms, 36);
    LS_EQ_UINT(sentry_ring_at(&r, 63)->seq, 37);
    LS_CHECK(sentry_ring_at(&r, 64) == NULL);
    LS_CHECK(sentry_ring_at(&r, -1) == NULL);
    sentry_ring_clear(&r);
    LS_EQ_INT(r.n, 0);
    LS_EQ_UINT(r.total, 0);
}

static sentry_ev_t at_hour(int day, int hour, int minute, uint32_t len_ms, float peak)
{
    sentry_ev_t e;
    memset(&e, 0, sizeof(e));
    e.year = 2026;
    e.month = 12;
    e.day = (uint8_t)day;
    e.hour = (uint8_t)hour;
    e.minute = (uint8_t)minute;
    e.len_ms = len_ms;
    e.peak_db = peak;
    return e;
}

LS_CASE(today_counts_by_hour_and_rolls_at_midnight)
{
    sentry_day_t d;
    sentry_day_clear(&d);
    int most = -1;
    LS_EQ_INT(sentry_day_busiest(&d, &most), -1);
    LS_EQ_INT(most, 0);
    sentry_ev_t e;
    e = at_hour(11, 9, 15, 2000, 20.0f);
    LS_CHECK(sentry_day_add(&d, &e));
    e = at_hour(11, 14, 3, 5000, 35.0f);
    LS_CHECK(sentry_day_add(&d, &e));
    e = at_hour(11, 14, 20, 1000, 18.0f);
    LS_CHECK(sentry_day_add(&d, &e));
    e = at_hour(11, 14, 41, 400, 22.0f);
    LS_CHECK(sentry_day_add(&d, &e));
    e = at_hour(11, 23, 59, 100, 16.0f);
    LS_CHECK(sentry_day_add(&d, &e));
    LS_EQ_UINT(d.count, 5);
    LS_EQ_UINT(d.on_ms, 8500);
    LS_EQ_UINT(d.longest_ms, 5000);
    LS_EQ_INT(d.longest_hour, 14);
    LS_EQ_INT(d.longest_minute, 3);
    LS_NEAR(d.strongest_db, 35.0, 0.001);
    LS_EQ_INT(d.per_hour[9], 1);
    LS_EQ_INT(d.per_hour[14], 3);
    LS_EQ_INT(d.per_hour[23], 1);
    LS_EQ_INT(sentry_day_busiest(&d, &most), 14);
    LS_EQ_INT(most, 3);

    e = at_hour(10, 22, 0, 9000, 50.0f);
    LS_CHECK(!sentry_day_add(&d, &e));
    LS_EQ_UINT(d.count, 5);

    sentry_day_roll(&d, 2026, 12, 11);
    LS_EQ_UINT(d.count, 5);
    sentry_day_roll(&d, 2026, 12, 12);
    LS_EQ_UINT(d.count, 0);
    LS_EQ_UINT(d.on_ms, 0);
    LS_EQ_INT(d.per_hour[14], 0);
    LS_EQ_INT(sentry_day_busiest(&d, NULL), -1);

    e = at_hour(13, 0, 5, 700, 12.0f);
    LS_CHECK(sentry_day_add(&d, &e));
    LS_EQ_INT(d.day, 13);
    LS_EQ_UINT(d.count, 1);
    LS_EQ_INT(d.per_hour[0], 1);
}

LS_CASE(quiet_hours_wrap_past_midnight)
{
    LS_CHECK(!sentry_quiet_hour(3, 7, 7));
    LS_CHECK(sentry_quiet_hour(9, 9, 17));
    LS_CHECK(sentry_quiet_hour(16, 9, 17));
    LS_CHECK(!sentry_quiet_hour(17, 9, 17));
    LS_CHECK(!sentry_quiet_hour(8, 9, 17));
    LS_CHECK(sentry_quiet_hour(22, 22, 7));
    LS_CHECK(sentry_quiet_hour(23, 22, 7));
    LS_CHECK(sentry_quiet_hour(0, 22, 7));
    LS_CHECK(sentry_quiet_hour(6, 22, 7));
    LS_CHECK(!sentry_quiet_hour(7, 22, 7));
    LS_CHECK(!sentry_quiet_hour(12, 22, 7));
    LS_CHECK(!sentry_quiet_hour(21, 22, 7));
}

LS_CASE(lengths_read_in_tenths_minutes_and_hours)
{
    char t[16];
    sentry_fmt_len(t, sizeof(t), 0);
    LS_EQ_STR(t, "0.0 s");
    sentry_fmt_len(t, sizeof(t), 420);
    LS_EQ_STR(t, "0.4 s");
    sentry_fmt_len(t, sizeof(t), 4249);
    LS_EQ_STR(t, "4.2 s");
    sentry_fmt_len(t, sizeof(t), 42300);
    LS_EQ_STR(t, "42.3 s");
    sentry_fmt_len(t, sizeof(t), 59949);
    LS_EQ_STR(t, "59.9 s");
    sentry_fmt_len(t, sizeof(t), 59950);
    LS_EQ_STR(t, "1m00s");
    sentry_fmt_len(t, sizeof(t), 725000);
    LS_EQ_STR(t, "12m05s");
    sentry_fmt_len(t, sizeof(t), 3599499);
    LS_EQ_STR(t, "59m59s");
    sentry_fmt_len(t, sizeof(t), 3600000);
    LS_EQ_STR(t, "1h00m");
    sentry_fmt_len(t, sizeof(t), 10920000);
    LS_EQ_STR(t, "3h02m");
}

static sentry_ev_t csv_event(void)
{
    sentry_ev_t e;
    memset(&e, 0, sizeof(e));
    e.year = 2026;
    e.month = 12;
    e.day = 11;
    e.hour = 14;
    e.minute = 3;
    e.second = 22;
    e.clock_set = 1;
    e.len_ms = 4249;
    e.freq_hz = 433920000u;
    e.width_hz = 12500;
    e.peak_db = 23.44f;
    e.floor_db = -84.36f;
    snprintf(e.radio, sizeof(e.radio), "RTL-SDR");
    return e;
}

LS_CASE(a_csv_line_holds_the_whole_record)
{
    sentry_ev_t e = csv_event();
    char line[SENTRY_CSV_LINE];
    const int n = sentry_csv_line(&e, line, sizeof(line));
    LS_EQ_STR(line, "2026-12-11,14:03:22,4.2,23.4,-84.4,433.920000,12.5,RTL-SDR,1\n");
    LS_EQ_INT(n, (int)strlen(line));
    e.clock_set = 0;
    e.freq_hz = 2400000000ull;
    e.width_hz = 100000;
    e.floor_db = -0.04f;
    snprintf(e.radio, sizeof(e.radio), "SIM,\"2\"");
    sentry_csv_line(&e, line, sizeof(line));
    LS_EQ_STR(line, "2026-12-11,14:03:22,4.2,23.4,0.0,2400.000000,100.0,SIM  2 ,0\n");
    char small[16];
    LS_EQ_INT(sentry_csv_line(&e, small, sizeof(small)), 0);
    LS_EQ_STR(small, "");
    LS_EQ_STR(SENTRY_CSV_HEADER, "date,time,length_s,peak_db,floor_dbfs,freq_mhz,width_khz,radio,clock_set\n");
}

LS_CASE(an_export_is_the_header_then_oldest_to_newest)
{
    static sentry_ring_t r;
    sentry_ring_clear(&r);
    sentry_ev_t e = csv_event();
    e.len_ms = 1000;
    sentry_ring_push(&r, &e);
    e.len_ms = 2000;
    sentry_ring_push(&r, &e);
    static char out[sizeof(SENTRY_CSV_HEADER) + 2 * SENTRY_CSV_LINE];
    const int n = sentry_csv_ring(&r, out, sizeof(out));
    LS_EQ_INT(n, (int)strlen(out));
    LS_CHECK(!strncmp(out, SENTRY_CSV_HEADER, strlen(SENTRY_CSV_HEADER)));
    const char *first = strstr(out, ",1.0,"), *second = strstr(out, ",2.0,");
    LS_CHECK(first && second && first < second);
    LS_EQ_INT(sentry_csv_ring(&r, out, sizeof(SENTRY_CSV_HEADER) + 10), -1);
    LS_EQ_INT(sentry_csv_ring(&r, out, 8), -1);
}

LS_CASE(files_are_named_by_the_minute_or_the_second)
{
    char p[80];
    sentry_csv_name(p, sizeof(p), "/sdcard/lakeshark/sentry", "sentry", 2026, 12, 11, 14, 3, -1);
    LS_EQ_STR(p, "/sdcard/lakeshark/sentry/sentry-20261211-1403.csv");
    sentry_csv_name(p, sizeof(p), "/sdcard/lakeshark/sentry", "sentry-export", 2026, 12, 11, 14, 3, 22);
    LS_EQ_STR(p, "/sdcard/lakeshark/sentry/sentry-export-20261211-140322.csv");
}
