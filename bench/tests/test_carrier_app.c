/* CARRIER LEVEL as the SD app builds it (app-sdk/apps/level): the level
   of the 12.5 kHz channel at the tuning, read every 2 ms from synthetic
   I/Q, the last whole second and the readout. */

#include "ls_test.h"
#include "meter.h"   /* app-sdk/apps/level */

#include <math.h>
#include <string.h>

#define PI 3.14159265358979323846
#define RATE 125000u
static int16_t iq[2 * 2500];

/* n pairs from sample `first`: a tone at f Hz of amplitude amp (of full
   scale), no noise. */
static void tone(uint64_t first, int n, double f, double amp)
{
    for (int k = 0; k < n; k++) {
        const double ph = 2 * PI * f * (double)(first + (uint64_t)k) / RATE;
        iq[2 * k] = (int16_t)lrint(amp * cos(ph) * 32767.0);
        iq[2 * k + 1] = (int16_t)lrint(amp * sin(ph) * 32767.0);
    }
}

LS_CASE(carrier_before_a_run_says_what_it_will_tune)
{
    static char out[8][METER_LINE];
    const int n = meter_lines(NULL, 162025000u, out, 8);
    LS_EQ_INT(n, 6);
    LS_EQ_STR(out[0], "FREQ    162.0250 MHz");
    LS_EQ_STR(out[1], "NOW     no reading yet");
    LS_EQ_STR(out[2], "1 SEC   --");
    LS_EQ_STR(out[4], "-100 [..............................] 0");
    LS_EQ_STR(out[5], "READS   0  gaps 0");
}

LS_CASE(carrier_reads_the_level_and_closes_each_second)
{
    static meter_t m;
    static char out[8][METER_LINE];
    meter_start(&m, 868300000u, RATE);
    /* Half a second at -40 dBFS, half a second at -20 (a steady level at
       0 Hz, which the channel filter passes whole); the second closes on
       the first reading a second after the first. */
    uint64_t first = 0;
    for (; first < RATE / 2; first += 2500) { tone(first, 2500, 0, 0.01); meter_feed(&m, iq, 2500, first, false); }
    int n = meter_lines(&m, 0, out, 8);
    LS_EQ_STR(out[0], "FREQ    868.3000 MHz");
    LS_EQ_STR(out[1], "NOW      -40.0 dBFS");
    LS_EQ_STR(out[2], "1 SEC   --");
    for (; first < RATE + 2500; first += 2500) { tone(first, 2500, 0, 0.1); meter_feed(&m, iq, 2500, first, false); }
    n = meter_lines(&m, 0, out, 8);
    LS_EQ_INT(n, 6);
    LS_EQ_STR(out[1], "NOW      -20.0 dBFS");
    LS_EQ_STR(out[2], "1 SEC   avg  -30.0 min  -40.0 max  -20.0");
    LS_CHECK(strstr(out[3], "START   avg ") == out[3]);
    LS_EQ_STR(out[4], "-100 [########################......] 0");
    LS_EQ_STR(out[5], "READS   510  gaps 0");
    /* A gap is counted. */
    meter_feed(&m, iq, 100, first + 100000, true);
    n = meter_lines(&m, 0, out, 8);
    LS_EQ_STR(out[5], "READS   510  gaps 1");
}

LS_CASE(carrier_channel_is_narrow)
{
    static meter_t m;
    meter_start(&m, 915000000u, RATE);
    /* 25 kHz off the tuning, on the filter's second null: far below. */
    for (uint64_t first = 0; first < 20000; first += 2000) { tone(first, 2000, 25000, 0.1); meter_feed(&m, iq, 2000, first, false); }
    LS_CHECK_MSG(m.now < -50.0f, "%.1f", (double)m.now);
}

static void feed(meter_t *m, uint64_t *first, uint64_t pairs, double amp)
{
    while (pairs) {
        const int n = pairs > 2500 ? 2500 : (int)pairs;
        tone(*first, n, 0, amp);
        meter_feed(m, iq, n, *first, false);
        *first += (uint64_t)n;
        pairs -= (uint64_t)n;
    }
}

LS_CASE(carrier_rolls_close_each_interval_and_mark_gaps)
{
    static meter_t m;
    meter_start(&m, 915000000u, RATE);
    meter_roll_init(&m.log, 100);
    uint64_t first = 0;
    feed(&m, &first, RATE / 2, 0.01);
    meter_ivl_t iv;
    int got = 0;
    while (meter_roll_take(&m.log, &iv)) {
        LS_EQ_INT(iv.idx, got);
        LS_EQ_INT(iv.span.n, 50);
        LS_EQ_INT(iv.gaps, 0);
        LS_NEAR(iv.span.lo, -40.0, 0.05);
        LS_NEAR(iv.span.hi, -40.0, 0.05);
        LS_NEAR(iv.span.sum / iv.span.n, -40.0, 0.05);
        got++;
    }
    LS_EQ_INT(got, 4);
    meter_roll_partial(&m.log, &iv);
    LS_EQ_INT(iv.idx, 4);
    LS_EQ_INT(iv.span.n, 50);
    LS_CHECK(!meter_roll_take(&m.minute, &iv));
    LS_EQ_INT(m.minute.acc.n, 250);
    tone(RATE, 2500, 0, 0.1);
    meter_feed(&m, iq, 2500, RATE, true);
    LS_CHECK(meter_roll_take(&m.log, &iv));
    LS_EQ_INT(iv.idx, 4);
    LS_EQ_INT(iv.span.n, 50);
    LS_EQ_INT(iv.gaps, 1);
    LS_CHECK(!meter_roll_take(&m.log, &iv));
    meter_roll_partial(&m.log, &iv);
    LS_EQ_INT(iv.idx, 10);
    LS_EQ_INT(iv.span.n, 10);
    LS_NEAR(iv.span.lo, -20.0, 0.05);
    LS_EQ_INT(m.gaps, 1);
}

LS_CASE(carrier_roll_keeps_the_newest_when_nobody_takes)
{
    static meter_t m;
    meter_start(&m, 915000000u, RATE);
    meter_roll_init(&m.log, 2);
    uint64_t first = 0;
    feed(&m, &first, RATE / 25, 0.01);
    LS_EQ_INT(m.log.done_n, METER_ROLL_DONE);
    LS_EQ_INT(m.log.lost, 19 - METER_ROLL_DONE);
    meter_ivl_t iv;
    LS_CHECK(meter_roll_take(&m.log, &iv));
    LS_EQ_INT(iv.idx, 19 - METER_ROLL_DONE);
    LS_EQ_INT(iv.span.n, 1);
    int left = 0;
    while (meter_roll_take(&m.log, &iv)) left++;
    LS_EQ_INT(left, METER_ROLL_DONE - 1);
    LS_EQ_INT(iv.idx, 18);
}

LS_CASE(carrier_averaging_smooths_the_level_the_alarm_watches)
{
    static meter_t m;
    meter_start(&m, 915000000u, RATE);
    meter_set_avg(&m, 50);
    meter_alarm_set(&m.alarm, true, true, -25.0f, 5000);
    uint64_t first = 0;
    feed(&m, &first, RATE / 10, 0.01);
    LS_CHECK(m.have_level);
    LS_NEAR(m.level, -40.0, 0.05);
    feed(&m, &first, RATE / 20, 0.1);
    LS_NEAR(m.level, -40.0, 0.05);
    LS_NEAR(m.now, -20.0, 0.05);
    feed(&m, &first, RATE / 20, 0.01);
    LS_NEAR(m.level, -30.0, 0.05);
    LS_EQ_INT(m.alarm.trips, 0);
    meter_set_avg(&m, 1);
    feed(&m, &first, RATE / 50, 0.1);
    LS_EQ_INT(m.alarm.trips, 1);
    LS_EQ_INT(m.alarm.fired, 1);
    LS_EQ_INT(m.alarm.over_reads, 10);
}

LS_CASE(carrier_alarm_tells_once_a_crossing_with_hold_off)
{
    static meter_alarm_t a;
    memset(&a, 0, sizeof(a));
    meter_alarm_set(&a, true, true, -60.0f, 30000);
    int64_t t = 0;
    LS_CHECK(!meter_alarm_step(&a, -70.0f, t, 1));
    LS_CHECK(meter_alarm_step(&a, -55.0f, t += 2000, 1));
    LS_EQ_INT(a.trips, 1);
    LS_CHECK(a.in);
    LS_CHECK(!meter_alarm_step(&a, -50.0f, t += 2000, 1));
    LS_CHECK(!meter_alarm_step(&a, -61.0f, t += 2000, 1));
    LS_CHECK(a.in);
    LS_CHECK(!meter_alarm_step(&a, -63.0f, t += 2000, 1));
    LS_CHECK(!a.in);
    LS_CHECK(!meter_alarm_step(&a, -59.0f, t += 2000, 1));
    LS_EQ_INT(a.trips, 2);
    LS_EQ_INT(a.fired, 1);
    meter_alarm_step(&a, -70.0f, t += 2000, 1);
    t += 30000000;
    LS_CHECK(meter_alarm_step(&a, -40.0f, t, 1));
    LS_EQ_INT(a.trips, 3);
    LS_EQ_INT(a.fired, 2);
    LS_EQ_INT(a.over_reads, 4);
    meter_alarm_set(&a, true, false, -80.0f, 5000);
    LS_EQ_INT(a.trips, 0);
    LS_EQ_INT(a.over_reads, 0);
    LS_CHECK(meter_alarm_step(&a, -85.0f, t += 2000, 500));
    LS_EQ_INT(meter_alarm_secs(&a), 1);
    meter_alarm_set(&a, false, false, -80.0f, 5000);
    LS_CHECK(!meter_alarm_step(&a, -70.0f, t += 2000, 1));
    LS_CHECK(!a.in);
    LS_CHECK(!meter_alarm_step(&a, -90.0f, t += 2000, 1));
    LS_EQ_INT(a.trips, 2);
}

LS_CASE(carrier_minutes_keep_the_last_hour_and_mark_holes)
{
    static meter_minutes_t mm;
    char t[12];
    meter_minutes_clear(&mm);
    meter_ivl_t iv = { { -60.0f, -40.0f, -50.0 * 30000, 30000 }, 0, 0 };
    meter_minutes_push(&mm, &iv, 14 * 3600 + 21 * 60 + 5);
    iv.idx = 3;
    meter_minutes_push(&mm, &iv, 14 * 3600 + 24 * 60 + 5);
    LS_EQ_INT(mm.n, 4);
    const meter_minute_t *v = meter_minutes_ago(&mm, 0);
    LS_EQ_INT(v->n, 30000);
    LS_NEAR(v->avg, -50.0, 1e-3);
    LS_NEAR(v->lo, -60.0, 1e-3);
    LS_NEAR(v->hi, -40.0, 1e-3);
    meter_tod_text(v->tod, t, sizeof(t));
    LS_EQ_STR(t, "14:24:05");
    v = meter_minutes_ago(&mm, 1);
    LS_EQ_INT(v->n, 0);
    meter_tod_text(v->tod, t, sizeof(t));
    LS_EQ_STR(t, "14:23:05");
    meter_tod_text(meter_minutes_ago(&mm, 2)->tod, t, sizeof(t));
    LS_EQ_STR(t, "14:22:05");
    meter_tod_text(meter_minutes_ago(&mm, 3)->tod, t, sizeof(t));
    LS_EQ_STR(t, "14:21:05");
    LS_CHECK(meter_minutes_ago(&mm, 4) == NULL);
    for (uint32_t i = 4; i < 4 + METER_MINUTES; i++) {
        iv.idx = i;
        meter_minutes_push(&mm, &iv, 0);
    }
    LS_EQ_INT(mm.n, METER_MINUTES);
    LS_EQ_INT(meter_minutes_ago(&mm, METER_MINUTES - 1)->n, 30000);
    meter_minutes_clear(&mm);
    iv.idx = 0;
    meter_minutes_push(&mm, &iv, 23 * 3600 + 58 * 60 + 30);
    iv.idx = 2;
    meter_minutes_push(&mm, &iv, 30);
    meter_tod_text(meter_minutes_ago(&mm, 1)->tod, t, sizeof(t));
    LS_EQ_STR(t, "23:59:30");
    meter_tod_text(-1, t, sizeof(t));
    LS_EQ_STR(t, "--:--:--");
}

LS_CASE(carrier_log_line_matches_its_header)
{
    char line[160];
    const meter_clock_t c = { 2026, 12, 11, 14, 21, 5 };
    const meter_ivl_t iv = { { -62.3f, -41.2f, -55.0 * 5000, 5000 }, 1, 7 };
    static meter_alarm_t a;
    memset(&a, 0, sizeof(a));
    int n = meter_csv_line(line, sizeof(line), &c, 915000000u, 10000, &iv, METER_GAIN_AUTO, &a);
    LS_EQ_STR(line, "2026-12-11 14:21:05,915.0000,10,-55.0,-62.3,-41.2,5000,1,auto,off\n");
    LS_EQ_INT(n, (int)strlen(line));
    int commas = 0, head = 0;
    for (const char *p = line; *p; p++) commas += *p == ',';
    for (const char *p = METER_CSV_HEADER; *p; p++) head += *p == ',';
    LS_EQ_INT(commas, head);
    a.on = true;
    a.in = true;
    n = meter_csv_line(line, sizeof(line), &c, 162025000u, 60000, &iv, 325, &a);
    LS_EQ_STR(line, "2026-12-11 14:21:05,162.0250,60,-55.0,-62.3,-41.2,5000,1,32.5,past\n");
    a.in = false;
    meter_csv_line(line, sizeof(line), &c, 162025000u, 60000, &iv, 325, &a);
    LS_CHECK(strstr(line, ",clear\n") != NULL);
    n = meter_csv_line(line, 20, &c, 915000000u, 10000, &iv, METER_GAIN_AUTO, &a);
    LS_EQ_INT(n, 19);
    LS_EQ_INT((int)strlen(line), 19);
}

LS_CASE(carrier_stats_export_holds_the_session_and_each_minute)
{
    static char out[4096];
    static meter_minutes_t mm;
    static meter_alarm_t a;
    meter_minutes_clear(&mm);
    memset(&a, 0, sizeof(a));
    meter_alarm_set(&a, true, true, -60.0f, 30000);
    a.trips = 3;
    a.over_reads = 500 * 42;
    meter_ivl_t iv = { { -60.0f, -40.0f, -50.0 * 30000, 30000 }, 0, 0 };
    meter_minutes_push(&mm, &iv, 14 * 3600 + 21 * 60 + 5);
    iv.idx = 2;
    meter_minutes_push(&mm, &iv, 14 * 3600 + 23 * 60 + 5);
    const meter_span_t session = { -63.1f, -40.8f, -55.2 * 60000, 60000 };
    const meter_ivl_t part = { { -58.0f, -44.0f, -51.0 * 1000, 1000 }, 0, 3 };
    const meter_clock_t c = { 2026, 12, 11, 14, 30, 12 };
    int n = meter_stats_csv(out, sizeof(out), &c, 915000000u, &session, &a, &mm, &part, 14 * 3600 + 24 * 60 + 5);
    LS_EQ_INT(n, (int)strlen(out));
    LS_EQ_STR(out,
              "freq_mhz,915.0000\n"
              "exported,2026-12-11 14:30:12\n"
              "session_min_dbfs,-63.1\n"
              "session_avg_dbfs,-55.2\n"
              "session_max_dbfs,-40.8\n"
              "session_reads,60000\n"
              "level_dbfs,-60.0\n"
              "level_side,above\n"
              "alarm,on\n"
              "time_past_level_s,42\n"
              "crossings,3\n"
              "\n"
              "minute_start,min_dbfs,avg_dbfs,max_dbfs,reads\n"
              "14:21:05,-60.0,-50.0,-40.0,30000\n"
              "14:22:05,,,,0\n"
              "14:23:05,-60.0,-50.0,-40.0,30000\n"
              "14:24:05,-58.0,-51.0,-44.0,1000\n");
    n = meter_stats_csv(out, 64, &c, 915000000u, &session, &a, &mm, &part, 0);
    LS_EQ_INT(n, 63);
    LS_EQ_INT((int)strlen(out), 63);
}
