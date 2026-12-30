/* LS_TEST_SOURCES: ${APP}/adsb/mode-s.c ${APP}/adsb/adsb_decode.c ${APP}/adsb/adsb_state.c */
/* Which positions are believed: made-up flights near 0 N 0 E, with wrong
   positions put in. None may show, and no true one may be lost. */
#include "ls_test.h"

#include <math.h>
#include <string.h>

#include "adsb_decode.h"
#include "adsb_state.h"
#include "audio_events.h"
#include "esp_timer.h"
#include "event_bus.h"
#include "mode-s.h"
#include "perf.h"
#include "plane_audio.h"

uint32_t mode_s_checksum(unsigned char *msg, int bits);
void event_bus_publish_contact(evt_kind_t kind, const char *app, const evt_contact_t *c) { (void)kind; (void)app; (void)c; }
void audio_events_publish(audio_evt_kind_t kind, uint32_t icao, const char *callsign, bool shaky) { (void)kind; (void)icao; (void)callsign; (void)shaky; }
plane_category_t plane_classify(uint32_t icao, const char *callsign) { (void)icao; (void)callsign; return PLANE_UNKNOWN; }
void perf_count_msg_good(void) { }
void perf_count_msg_bad(void) { }
void perf_count_burst(void) { }
void perf_mark_good_msg(int64_t now_us) { (void)now_us; }
void perf_mark_position(int64_t now_us) { (void)now_us; }
void perf_set_mag(int avg, int peak) { (void)avg; (void)peak; }
void perf_set_active_count(int n) { (void)n; }
int  perf_get_crc_good(void) { return 0; }
int  perf_get_crc_err(void) { return 0; }

#define ID 0xF0F0F0
static int64_t s_t;
static void to(int64_t us) { s_t = us; ls_shim_time_set(us); }
static void fresh(void) { to(1000000); adsb_state_init(); adsb_decode_init(); adsb_state_set_here(false, 0, 0); }

static int send(uint8_t *m)
{
    m[0] = 0x8D; m[1] = ID >> 16; m[2] = (ID >> 8) & 255; m[3] = ID & 255;
    const uint32_t c = mode_s_checksum(m, 112);
    m[11] = c >> 16; m[12] = (c >> 8) & 255; m[13] = c & 255;
    return adsb_on_bytes(m, 14, 0, 0);
}
static double wrap(double a, double b) { const double r = fmod(a, b); return r < 0 ? r + b : r; }
static int nl(double lat) { return (int)floor(2 * M_PI / acos(1 - (1 - cos(M_PI / 30)) / pow(cos(lat * M_PI / 180), 2))); }

/* turn 360 in the air, 90 on the ground */
static void put_place(uint8_t *m, double turn, double lat, double lon, int odd)
{
    const double dlat = turn / (60 - odd), n = 131072;
    const int y = (int)floor(n * wrap(lat, dlat) / dlat + .5);
    const double seen = dlat * (y / n + floor(lat / dlat));
    int zones = nl(seen) - odd;
    const double dlon = turn / (zones < 1 ? 1 : zones);
    const int x = (int)floor(n * wrap(lon, dlon) / dlon + .5), yy = y & 131071, xx = x & 131071;
    m[6] = (uint8_t)((m[6] & 0xF8) | odd << 2 | yy >> 15);
    m[7] = (uint8_t)(yy >> 7);
    m[8] = (uint8_t)(yy << 1 | xx >> 16);
    m[9] = (uint8_t)(xx >> 8);
    m[10] = (uint8_t)xx;
}
static int air(int tc, double lat, double lon, int odd)
{
    uint8_t m[14] = { [4] = (uint8_t)(tc << 3) };
    const int a = (12000 + 1000) / 25, f = (a & 0x7F0) << 1 | 0x10 | (a & 15);
    m[5] = (uint8_t)(f >> 4); m[6] = (uint8_t)(f << 4);
    put_place(m, 360, lat, lon, odd);
    return send(m);
}
static int ground(int move, int trk, double lat, double lon, int odd)
{
    uint8_t m[14] = { [4] = (uint8_t)(6 << 3 | move >> 4), [5] = (uint8_t)(move << 4 | 8 | trk >> 4), [6] = (uint8_t)(trk << 4) };
    put_place(m, 90, lat, lon, odd);
    return send(m);
}
static int speed(int kt_north)
{
    uint8_t m[14] = { [4] = 19 << 3 | 1 };
    m[6] = 1;
    m[7] = (uint8_t)((kt_north + 1) >> 3); m[8] = (uint8_t)((kt_north + 1) << 5);
    return send(m);
}
static const adsb_aircraft_t *it(void) { return adsb_state_get(0); }
static double off(double lat, double lon) { return it()->pos_valid ? adsb_state_nm(it()->lat, it()->lon, lat, lon) : 9999; }

/* 480 kt north, a report every half second. */
#define NORTH(i) (0.2 + (i) * 480.0 / 7200 / 60)

LS_CASE(every_true_position_is_taken)
{
    fresh();
    int shown = 0;
    for (int i = 0; i < 400; i++) {
        to(1000000 + i * 500000LL);
        if (i == 6) speed(480);
        air(11, NORTH(i), 0.3, i & 1);
        if (i) { LS_CHECK(off(NORTH(i), 0.3) < 0.02); shown++; }
    }
    LS_EQ_INT(shown, 399);
    LS_EQ_INT(it()->pos_refused, 0);
    LS_CHECK(it()->pos_agreed);
    LS_EQ_INT(it()->pos_radius_m, 185);
}

LS_CASE(true_positions_far_apart_in_time_are_taken_too)
{
    fresh();
    /* Weak: a pair now and then one report in 55 s, no speed ever heard. */
    air(11, 0.2, 0.3, 0); to(1600000); air(11, 0.2011, 0.3, 1);
    for (int i = 1; i < 12; i++) {
        to(1000000 + i * 55000000LL);
        const double lat = 0.2 + i * 55 * 480.0 / 3600 / 60;
        air(11, lat, 0.3, i & 1);
        LS_CHECK(off(lat, 0.3) < 0.02);
    }
    LS_EQ_INT(it()->pos_refused, 0);
}

LS_CASE(a_wrong_position_never_shows)
{
    fresh();
    double worst = 0;
    int bad = 0;
    for (int i = 0; i < 600; i++) {
        to(1000000 + i * 500000LL);
        if (i == 6) speed(480);
        if (i > 4 && i % 7 == 0) {
            /* 5 to 45 miles off, on every side, twice in a row now and then */
            const double b = i * 0.7, d = (5 + i % 41) / 60.0;
            air(11, NORTH(i) + d * cos(b), 0.3 + d * sin(b), i & 1);
            if (i % 14 == 0) { to(s_t + 100000); air(11, NORTH(i) + d * cos(b + 2), 0.3 + d * sin(b + 2), !(i & 1)); bad++; }
            bad++;
        } else air(11, NORTH(i), 0.3, i & 1);
        if (i > 1) { const double e = off(NORTH(i), 0.3); if (e > worst) worst = e; }
    }
    LS_CHECK(bad > 100);
    LS_CHECK_MSG(worst <= 0.5, "shown %.2f miles from the aircraft", worst);
    LS_CHECK(it()->pos_refused >= bad / 2);
}

LS_CASE(a_wrong_first_position_is_left_again)
{
    fresh();
    air(11, 0.9, 0.9, 0); to(1100000); air(11, 0.9, 0.9, 1);
    LS_CHECK(off(0.9, 0.9) < 0.02);
    int64_t t = 1200000;
    int i = 0;
    for (; i < 40 && off(NORTH(i), 0.3) > 0.1; i++) { to(t + i * 500000LL); air(11, NORTH(i), 0.3, i & 1); }
    LS_CHECK(i < 14);
    adsb_trail_pt_t p[4];
    LS_EQ_INT(adsb_state_trail(0, p, 4), 1);       /* no line from there to here */
}

LS_CASE(beyond_the_reach_a_second_must_agree)
{
    fresh();
    adsb_state_set_here(true, 0.2, 0.3);
    air(11, 20, 30, 0); to(1500000); air(11, 20, 30, 1);
    LS_CHECK(!it()->pos_valid);
    to(2000000); air(11, 20, 30, 0); to(2500000); air(11, 20, 30, 1);
    LS_CHECK(off(20, 30) < 0.02);
}

LS_CASE(on_the_ground_it_starts_from_the_receiver_or_its_own_place)
{
    fresh();
    ground(1, 0, 0.21, 0.31, 0);
    LS_CHECK(it()->on_ground && !it()->pos_valid);
    adsb_state_set_here(true, 0.2, 0.3);
    to(2000000); ground(24, 32, 0.21, 0.31, 1);
    LS_CHECK(!it()->pos_valid);
    to(3000000); ground(24, 32, 0.21, 0.31, 0);
    LS_CHECK(off(0.21, 0.31) < 0.005);
    LS_EQ_INT(it()->velocity, 8);                  /* step 24: 7.5 kt */
    LS_EQ_INT(it()->heading, 90);
    adsb_state_set_here(false, 0, 0);
    to(4000000); ground(24, 32, 0.21, 0.3101, 1);
    LS_CHECK(off(0.21, 0.3101) < 0.005);
    /* and up again: the same address, the coarser code */
    to(9000000); air(11, 0.215, 0.32, 0);
    LS_CHECK(!it()->on_ground);
    LS_CHECK(off(0.215, 0.32) < 0.02);
}

LS_CASE(satellite_height_does_not_replace_the_pressure_altitude)
{
    fresh();
    air(20, 0.2, 0.3, 0);
    LS_CHECK(it()->altitude_valid);
    LS_EQ_INT(it()->altitude, 12000);
    LS_EQ_INT(it()->mt_df17_pos, 1);
    LS_EQ_INT(it()->mt_df17_vel, 0);
    to(1500000); air(20, 0.2, 0.3, 1);
    LS_CHECK(off(0.2, 0.3) < 0.02);
    LS_EQ_INT(it()->pos_radius_m, 8);
}

LS_CASE(type_31_says_how_good_it_is)
{
    fresh();
    uint8_t m[14] = { [4] = 31 << 3, [9] = 2 << 5 | 10 };
    LS_EQ_INT(send(m), ADSB_FRAME_OK);
    LS_EQ_INT(it()->version, 2);
    LS_EQ_INT(it()->nacp, 10);
}

LS_CASE(the_level_and_the_rate_are_the_aircrafts_own)
{
    fresh();
    for (int i = 0; i < 40; i++) {
        to(1000000 + i * 250000LL);
        uint8_t m[14] = { 0x8D, 0xF0, 0xF0, 0xF0, 19 << 3 | 1, 0, 1, 1, 0x20 };
        const uint32_t c = mode_s_checksum(m, 112);
        m[11] = c >> 16; m[12] = (c >> 8) & 255; m[13] = c & 255;
        adsb_on_bytes(m, 14, -700 + (i & 1 ? 20 : -20), 1);
    }
    LS_EQ_INT(it()->level_kind[0], 1);
    LS_CHECK(it()->level10[0] > -730 && it()->level10[0] < -670);
    const int r = adsb_state_rate10(it(), s_t);
    LS_CHECK(r >= 38 && r <= 46);
    LS_EQ_INT(adsb_state_rate10(it(), s_t + 11000000), 0);
}

LS_CASE(a_good_fix_breaks_a_run_of_contradictions)
{
    fresh();
    uat_fix_t f = { .address = ID, .position = true, .lat = 0.2, .lon = 0.3 };
    adsb_state_update_uat(&f, 1000000);
    f.lat = 0.7; adsb_state_update_uat(&f, 2000000);
    f.lat = 0.201; adsb_state_update_uat(&f, 3000000);
    f.lat = 0.7; adsb_state_update_uat(&f, 4000000);
    LS_CHECK(off(0.201, 0.3) < 0.01);
    LS_EQ_INT(it()->pos_refused, 2);
}

LS_CASE(replay_has_no_reference_at_the_viewers_home)
{
    fresh();
    adsb_state_set_here(true, 0.2, 0.3);
    adsb_state_set_replay(true);
    ground(1, 0, 0.21, 0.31, 0);
    to(2000000); ground(1, 0, 0.21, 0.31, 1);
    LS_CHECK(!it()->pos_valid);
    double lat, lon;
    LS_CHECK(!adsb_state_here(&lat, &lon));
    adsb_state_set_replay(false);
    LS_CHECK(adsb_state_here(&lat, &lon));
}

LS_CASE(uat_positions_are_checked_the_same_way)
{
    fresh();
    uat_fix_t f = { .address = ID, .position = true, .lat = 0.2, .lon = 0.3, .nic = 9 };
    adsb_state_update_uat(&f, 1000000);
    LS_CHECK(off(0.2, 0.3) < 0.01);
    LS_EQ_INT(it()->pos_radius_m, 75);
    LS_EQ_STR(adsb_position_source(it()), "978");
    LS_CHECK(adsb_state_offer_position(adsb_state_find_or_create(ID),0.2,0.3,1100000,1100000,false));
    LS_EQ_STR(adsb_position_source(it()), "1090");
    f.lat = 0.7; adsb_state_update_uat(&f, 2000000);
    LS_CHECK(off(0.2, 0.3) < 0.01);
    f.lat = 0.201; adsb_state_update_uat(&f, 3000000);
    LS_CHECK(off(0.201, 0.3) < 0.01);
    f.lat = 0.7; adsb_state_update_uat(&f, 4000000);
    f.lat = 0.7002; adsb_state_update_uat(&f, 5000000);
    LS_CHECK(off(0.7002, 0.3) < 0.01);
}
#include "air_pram.h"
#include "air_session.h"
#include "../../app-sdk/lib/lap_air_window.h"

LS_CASE(air_window_counts_each_address_once)
{
    lap_air_window_t w;
    lap_air_window_start(&w, 100, 60000000);
    lap_air_window_add(&w, 99, 3);
    lap_air_window_add(&w, 100, 1);
    lap_air_window_add(&w, 101, 1);
    lap_air_window_add(&w, 102, 0);
    lap_air_window_add(&w, 60000099, 2);
    lap_air_window_add(&w, 60000100, 3);
    LS_EQ_INT(w.good, 4);
    LS_EQ_INT(w.distinct, 2);
    lap_air_window_start(&w, 0, 1000);
    for (unsigned i = 1; i <= 128; ++i) lap_air_window_add(&w, i, i);
    lap_air_window_add(&w, 200, 128);
    LS_CHECK(!w.overflow);
    lap_air_window_add(&w, 201, 129);
    LS_CHECK(w.overflow);
    LS_EQ_INT(w.distinct, 128);
    LS_EQ_INT(w.good, 130);
}

