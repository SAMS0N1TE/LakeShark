#include "ls_test.h"
#include "same.h"
#include "same_store.h"
#include "fm_state.h"
#include <math.h>
#include <string.h>
#include <stdio.h>
static const char header[] = "ZCZC-WXR-TOR-020901-020902+0030-2801430-KZZZ/NWS-";
static same_alert_t alert;
static int received, ended;
static void receive(const same_alert_t *a, void *user)
{ (void)user; alert = *a; if (a->ended) ++ended; else ++received; }
static void init_counts(void) { received = ended = 0; }
static unsigned noise_state;
static float noise(void)
{
    noise_state = noise_state * 1664525u + 1013904223u;
    return ((noise_state >> 8) / 8388608.0f - 1);
}
static void silence(same_ctx_t *s)
{ static const int16_t zero[257]; for (int i = 0; i < 63; ++i) same_process(s, zero, 257); }
static void transmit(same_ctx_t *s, const char *text, float hiss, int offset)
{
    int16_t pcm[137]; int used = 0, sample = 0;
    double boundary = offset, phase = 0.73;
    for (int i = 0; i < offset; ++i) { int16_t z = 0; same_process(s, &z, 1); }
    sample = offset;
    for (int i = -16; i < (int)strlen(text); ++i) {
        unsigned byte = i < 0 ? 0xab : (unsigned char)text[i];
        for (int b = 0; b < 8; ++b) {
            double freq = (byte >> b) & 1 ? 2083.333333333 : 1562.5;
            boundary += FM_AUDIO_RATE / (3125.0 / 6.0);
            while (sample < boundary) {
                pcm[used++] = (int16_t)(11000 * sin(phase) + hiss * 11000 * noise());
                phase += 6.283185307179586 * freq / FM_AUDIO_RATE; ++sample;
                if (used == 137) { same_process(s, pcm, used); used = 0; }
            }
        }
    }
    if (used) same_process(s, pcm, used);
    silence(s);
}
LS_CASE(same_parse_and_filter)
{
    LS_CHECK(same_parse(header, &alert));
    LS_EQ_INT(2, alert.location_count); LS_EQ_INT(20901, alert.locations[0]);
    LS_EQ_INT(30, alert.valid_minutes); LS_EQ_INT(280, alert.day);
    LS_EQ_INT(14, alert.hour); LS_EQ_INT(30, alert.minute);
    LS_CHECK(!strcmp("WXR", alert.originator)); LS_CHECK(!strcmp("KZZZ/NWS", alert.sender));
    same_options_t o = {.only_mine = true, .fips = {20901}};
    LS_CHECK(same_matches(&alert, &o)); o.fips[0] = 20999; LS_CHECK(!same_matches(&alert, &o));
    alert.locations[0] = 120901; o.fips[0] = 20901; LS_CHECK(same_matches(&alert, &o));
    alert.locations[0] = 20000; LS_CHECK(same_matches(&alert, &o));
    alert.locations[0] = 0; o.fips[0] = 0; LS_CHECK(same_matches(&alert, &o));
    alert.test = true; LS_CHECK(!same_matches(&alert, &o)); o.include_tests = true;
    LS_CHECK(same_matches(&alert, &o));
}
LS_CASE(same_malformed)
{
    const char *bad[] = { "ZCZC-", "NNNN", "ZCZC-XXX-TOR-020901+0030-2801430-KZZZ/NWS-",
        "ZCZC-WXR-TOR-02090X+0030-2801430-KZZZ/NWS-",
        "ZCZC-WXR-TOR-020901+0060-2801430-KZZZ/NWS-",
        "ZCZC-WXR-TOR-020901+0030-0001430-KZZZ/NWS-",
        "ZCZC-WXR-TOR-020901+0030-2802430-KZZZ/NWS-",
        "ZCZC-WXR-TOR-020901+0030-2801460-KZZZ/NWS-",
        "ZCZC-WXR-TOR-020901+0030-2801430-KZZZ/NWS-X" };
    for (unsigned i = 0; i < sizeof(bad)/sizeof(bad[0]); ++i) LS_CHECK(!same_parse(bad[i], &alert));
}
LS_CASE(same_afsk_clean_noise_and_end)
{
    for (int noisy = 0; noisy < 2; ++noisy) {
        init_counts(); noise_state = 7;
        same_ctx_t *s = same_create(receive, NULL); LS_CHECK(s != NULL);
        transmit(s, header, noisy ? 0.5f : 0, 11);
        LS_EQ_INT(0, received);
        transmit(s, "ZCZC-WXR-SVR-020901-020902+0030-2801430-KZZZ/NWS-", noisy ? 0.5f : 0, 3);
        transmit(s, header, noisy ? 0.5f : 0, 23);
        LS_EQ_INT(1, received); LS_CHECK(!strcmp(header, alert.header));
        transmit(s, "NNNN", noisy ? 0.5f : 0, 7);
        LS_EQ_INT(1, ended); LS_CHECK(alert.ended);
        transmit(s, "NNNN", 0, 0); LS_EQ_INT(1, ended);
        same_destroy(s);
    }
}
LS_CASE(same_vote_and_store)
{
    init_counts(); same_ctx_t *s = same_create(receive, NULL);
    char a[SAME_HEADER_MAX], b[SAME_HEADER_MAX], c[SAME_HEADER_MAX];
    strcpy(a, header); strcpy(b, header); strcpy(c, header);
    a[9] ^= 1; b[15] ^= 2; c[18] ^= 4;
    same_burst(s, a); same_burst(s, b); same_burst(s, c);
    LS_EQ_INT(1, received); LS_CHECK(!strcmp(header, alert.header));
    same_options_t o = {.only_mine = true, .fips = {20999}};
    same_options_set(&o); same_store_receive(&alert, NULL);
    LS_EQ_INT(1, same_store_count()); LS_CHECK(!same_store_notice(&alert));
    LS_CHECK(same_parse(header, &alert)); o.fips[0] = 20901; same_options_set(&o);
    same_store_receive(&alert, NULL); LS_CHECK(same_store_notice(&alert));
    LS_CHECK(!same_store_notice(&alert)); alert.ended = true; same_store_receive(&alert, NULL);
    LS_CHECK(same_store_get(0, &alert)); LS_CHECK(alert.ended);
    same_destroy(s);
}
LS_CASE(same_long_header_and_sample_phase)
{
    char h[SAME_HEADER_MAX];
    strcpy(h, "ZCZC-WXR-FFW-");
    for (int i = 0; i < SAME_LOCATIONS; ++i) {
        char f[8]; snprintf(f, sizeof(f), "%s%06d", i ? "-" : "", 20901 + i);
        strcat(h, f);
    }
    strcat(h, "+0130-3662359-KZZZ/NWS-");
    LS_CHECK(same_parse(h, &alert)); LS_EQ_INT(31, alert.location_count);
    for (int offset = 0; offset < 31; ++offset) {
        init_counts(); same_ctx_t *s = same_create(receive, NULL);
        transmit(s, h, 0.3f, offset); transmit(s, h, 0.3f, (offset + 15) % 31);
        LS_EQ_INT(1, received); LS_CHECK(!strcmp(h, alert.header));
        same_destroy(s);
    }
}

/* How long an alert runs. Every time below is UTC, as the header is. */
static int64_t utc(int y, int day, int h, int m)
{
    int64_t d = day - 1;
    for (int k = 1970; k < y; k++) d += k % 4 ? 365 : 366;
    return d * 86400 + h * 3600 + m * 60;
}
static same_alert_t heard_at(const char *header, int64_t up_s)
{
    same_alert_t a;
    LS_CHECK(same_parse(header, &a));
    a.heard_us = up_s * 1000000;
    return a;
}
#define LEFT(a, now, up_s) ((int)same_seconds_left(&(a), (now), (int64_t)(up_s) * 1000000))
LS_CASE(an_alert_runs_until_its_header_says_so)
{
    const same_alert_t a = heard_at("ZCZC-WXR-TOR-020901+0030-1511905-TEST/NWS-", 1000);
    const int64_t at = utc(2026, 151, 19, 5);
    LS_EQ_INT(30 * 60, LEFT(a, at, 1000));
    LS_EQ_INT(29 * 60, LEFT(a, at + 60, 1060));
    LS_EQ_INT(1, LEFT(a, at + 1799, 2799));
    LS_EQ_INT(0, LEFT(a, at + 1800, 2800));
    LS_CHECK(LEFT(a, at + 90000, 91000) < 0);
    /* It took four minutes to reach us: they come off its time. */
    LS_EQ_INT(26 * 60, LEFT(a, at + 240, 1000));
}
LS_CASE(an_alert_without_a_clock_runs_from_when_it_was_heard)
{
    const same_alert_t a = heard_at("ZCZC-WXR-TOR-020901+0030-1511905-TEST/NWS-", 1000);
    LS_EQ_INT(30 * 60, LEFT(a, 1000, 1000));
    LS_EQ_INT(20 * 60, LEFT(a, 1600, 1600));
    LS_EQ_INT(0, LEFT(a, 2800, 2800));
    /* The clock is set ten minutes in: no jump, but for what the way took. */
    LS_EQ_INT(20 * 60, LEFT(a, utc(2026, 151, 19, 15), 1600));
    LS_EQ_INT(18 * 60, LEFT(a, utc(2026, 151, 19, 17), 1600));
    /* A clock that is hours or days off does not end it early. */
    LS_EQ_INT(20 * 60, LEFT(a, utc(2026, 151, 23, 15), 1600));
    LS_EQ_INT(20 * 60, LEFT(a, utc(2026, 151, 15, 15), 1600));
    LS_EQ_INT(20 * 60, LEFT(a, utc(2024, 12, 3, 0), 1600));
}
LS_CASE(an_alert_over_midnight_and_the_end_of_the_year)
{
    same_alert_t a = heard_at("ZCZC-WXR-TOR-020901+0045-1512340-TEST/NWS-", 50);
    LS_EQ_INT(15 * 60, LEFT(a, utc(2026, 152, 0, 10), 50 + 1800));
    a = heard_at("ZCZC-WXR-SVR-020901+0100-3652350-TEST/NWS-", 50);
    LS_EQ_INT(40 * 60, LEFT(a, utc(2027, 1, 0, 10), 50 + 1200));
    LS_CHECK(same_issued(&a, utc(2027, 1, 0, 10), 1250 * 1000000LL) == utc(2026, 365, 23, 50));
    a = heard_at("ZCZC-WXR-SVR-020901+0100-3662350-TEST/NWS-", 50);        /* a leap year */
    LS_EQ_INT(40 * 60, LEFT(a, utc(2029, 1, 0, 10), 50 + 1200));
    /* Our clock is a minute behind across the new year. */
    a = heard_at("ZCZC-WXR-SVR-020901+0100-0010000-TEST/NWS-", 50);
    LS_EQ_INT(61 * 60, LEFT(a, utc(2026, 365, 23, 59), 50));
    LS_CHECK(same_issued(&a, utc(2026, 365, 23, 59), 50000000) == utc(2027, 1, 0, 0));
}
