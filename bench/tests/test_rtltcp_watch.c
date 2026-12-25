/* What the RTL_TCP screen is told: the log, the rates, the visits, and the
   spectrum of a block of samples. */
#include "ls_test.h"
#include "rtltcp_watch.h"

#include <math.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

static rtltcp_watch_t w;
static rtltcp_seen_t seen;
static void fresh(void) { memset(&w, 0, sizeof(w)); }

LS_CASE(a_dragged_dial_is_one_line)
{
    fresh();
    for (uint32_t i = 0; i < 40; i++) rtltcp_watch_log(&w, 100 + i / 20, RTLTCP_SET_FREQUENCY, RTLTCP_ACT_TUNE, 100000000u + i);
    rtltcp_watch_log(&w, 101, RTLTCP_SET_GAIN, RTLTCP_ACT_GAIN, 296);
    rtltcp_watch_log(&w, 140, RTLTCP_SET_FREQUENCY, RTLTCP_ACT_TUNE, 98500000u);
    rtltcp_watch_log(&w, 141, RTLTCP_SET_FREQUENCY, RTLTCP_ACT_REFUSED, 9000u);
    LS_CHECK(rtltcp_watch_read(&w, &seen));
    LS_EQ_INT(seen.logs, 4);
    LS_EQ_INT(seen.log[3].times, 40);
    LS_CHECK(seen.log[3].value == 100000039u);
    char t[48];
    LS_CHECK(!rtltcp_log_text(&seen.log[0], t, sizeof(t)));
    LS_CHECK(rtltcp_log_text(&seen.log[1], t, sizeof(t)));
    LS_EQ_STR(t, "TUNE 98.5000 MHz");
    LS_CHECK(rtltcp_log_text(&seen.log[2], t, sizeof(t)));
    LS_EQ_STR(t, "GAIN 29.6 dB");
}

LS_CASE(the_rings_keep_the_newest)
{
    fresh();
    for (uint32_t i = 0; i < 300; i++) rtltcp_watch_rate(&w, i);
    for (uint32_t i = 0; i < 60; i++) rtltcp_watch_log(&w, i * 10, RTLTCP_SET_GAIN, RTLTCP_ACT_GAIN, i);
    LS_CHECK(rtltcp_watch_read(&w, &seen));
    LS_EQ_INT(seen.rates, RTLTCP_RATE_N);
    LS_CHECK(seen.rate[0] == 300 - RTLTCP_RATE_N && seen.rate[RTLTCP_RATE_N - 1] == 299);
    LS_EQ_INT(seen.logs, RTLTCP_LOG_N);
    LS_CHECK(seen.log[0].value == 59 && seen.log[RTLTCP_LOG_N - 1].value == 60 - RTLTCP_LOG_N);
}

LS_CASE(a_computer_that_comes_back_is_one_line)
{
    fresh();
    rtltcp_watch_visit(&w, 10, 1, 5, 100);
    rtltcp_watch_visit(&w, 20, 2, 6, 200);
    rtltcp_watch_visit(&w, 30, 1, 7, 300);
    LS_CHECK(rtltcp_watch_read(&w, &seen));
    LS_EQ_INT(seen.visits, 2);
    LS_CHECK(seen.visit[0].ip == 1 && seen.visit[0].secs == 12 && seen.visit[0].bytes == 400 && seen.visit[0].at_s == 30);
    LS_CHECK(seen.visit[1].ip == 2);
    for (uint32_t i = 0; i < 20; i++) rtltcp_watch_visit(&w, 40 + i, 100 + i, 1, 1);
    LS_CHECK(rtltcp_watch_read(&w, &seen));
    LS_EQ_INT(seen.visits, RTLTCP_VISIT_N);
    LS_CHECK(seen.visit[0].ip == 119 && seen.visit[RTLTCP_VISIT_N - 1].ip == 120 - RTLTCP_VISIT_N);
}

LS_CASE(samples_come_only_when_asked_for)
{
    fresh();
    static uint8_t iq[RTLTCP_FFT_N * 2], got[RTLTCP_FFT_N * 2];
    uint32_t seq = 0;
    memset(iq, 7, sizeof(iq));
    rtltcp_watch_iq(&w, iq, sizeof(iq));
    LS_CHECK(!rtltcp_watch_take(&w, got, &seq));
    rtltcp_watch_want(&w);
    rtltcp_watch_iq(&w, iq, sizeof(iq) - 2);
    LS_CHECK(!rtltcp_watch_take(&w, got, &seq));
    rtltcp_watch_iq(&w, iq, sizeof(iq));
    LS_CHECK(rtltcp_watch_take(&w, got, &seq));
    LS_CHECK(!memcmp(iq, got, sizeof(iq)));
    LS_CHECK(!rtltcp_watch_take(&w, got, &seq));
}

LS_CASE(a_carrier_lands_where_it_is)
{
    static const double AT[] = { -0.4, -0.1, 0.0, 0.05, 0.31 };
    uint8_t iq[RTLTCP_FFT_N * 2];
    float db[RTLTCP_FFT_N], work[RTLTCP_FFT_N * 2];
    for (unsigned k = 0; k < sizeof(AT) / sizeof(AT[0]); k++) {
        for (int i = 0; i < RTLTCP_FFT_N; i++) {
            iq[2 * i] = (uint8_t)lround(127.5 + 100 * cos(6.283185307 * AT[k] * i));
            iq[2 * i + 1] = (uint8_t)lround(127.5 + 100 * sin(6.283185307 * AT[k] * i));
        }
        rtltcp_spectrum(iq, db, work);
        int best = 0;
        for (int i = 0; i < RTLTCP_FFT_N; i++) if (db[i] > db[best]) best = i;
        LS_CHECK(abs(best - (int)lround((AT[k] + 0.5) * RTLTCP_FFT_N)) <= 1);
        /* 100 of 127.5 is 2.1 dB down, and a bin between two loses 1.4 more. */
        LS_CHECK(db[best] < -1.9f && db[best] > -3.8f);
        for (int i = 0; i < RTLTCP_FFT_N; i++) if (abs(i - best) > 12) LS_CHECK(db[i] < db[best] - 40);
    }
}
