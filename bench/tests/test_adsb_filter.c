/* LS_TEST_SOURCES: ${APP}/adsb/adsb_state.c ${APP}/adsb/adsb_filter.c */
/* What a filter hides, and what it may never hide. The aircraft are made up. */
#include "ls_test.h"

#include "adsb_filter.h"
#include "adsb_state.h"
#include "esp_timer.h"

enum { AIRLINER, HELI, GLIDER, PARKED, SILENT, N };
static int64_t now;

static void five(void)
{
    ls_shim_time_set(100000000);
    now = esp_timer_get_time();
    adsb_state_init();
    adsb_filter_clear();
    adsb_state_set_here(true, 0, 0);
    static const struct { int tc, ca, alt; float lat; } T[N] = {
        { 4, 3, 35000, 0.6f }, { 4, 7, 900, 0.05f }, { 3, 1, 4200, 0.3f }, { 4, 3, 0, 0.1f }, { 0, 0, 0, 0 } };
    for (int i = 0; i < N; i++) {
        adsb_aircraft_t *a = adsb_state_find_or_create(0xF00001u + (uint32_t)i);
        a->last_seen_us = now;
        a->sources = i == GLIDER ? 2 : 1;
        if (i == SILENT) continue;
        a->emitter_tc = T[i].tc; a->emitter_ca = T[i].ca;
        a->pos_valid = true; a->lat = T[i].lat;
        if (i == PARKED) { a->on_ground = true; a->ground_ts_us = now; }
        else { a->altitude_valid = true; a->altitude = T[i].alt; }
    }
}
static int shown(void)
{
    int bits = 0;
    for (int i = 0; i < ADSB_MAX_TRACKED; i++) if (adsb_filter_shows(i, now)) bits |= 1 << i;
    LS_EQ_INT(adsb_filter_hidden(now), N - __builtin_popcount((unsigned)bits));
    return bits;
}
#define B(x) (1 << (x))

LS_CASE(no_filter_hides_nobody)
{
    five();
    LS_CHECK(!adsb_filter_on());
    LS_EQ_INT(shown(), 31);
}

LS_CASE(heights)
{
    five(); adsb_filter.below_ft = 3000;
    LS_EQ_INT(shown(), B(HELI) | B(PARKED));
    five(); adsb_filter.above_ft = 10000;
    LS_EQ_INT(shown(), B(AIRLINER));
    five(); adsb_filter.airborne = true;
    LS_EQ_INT(shown(), 31 & ~B(PARKED));
}

LS_CASE(distance_needs_a_place_of_ours_and_one_of_theirs)
{
    five(); adsb_filter.within_nm = 20;                 /* 0.3 degrees are 18 nm */
    LS_EQ_INT(shown(), B(HELI) | B(GLIDER) | B(PARKED));
    adsb_state_set_here(false, 0, 0);
    LS_EQ_INT(shown(), 31);
}

LS_CASE(kind_source_and_position)
{
    five(); adsb_filter.kind = ADSB_KIND_ROTOR;    LS_EQ_INT(shown(), B(HELI));
    five(); adsb_filter.kind = ADSB_KIND_LIGHT;    LS_EQ_INT(shown(), B(GLIDER));
    five(); adsb_filter.kind = ADSB_KIND_AIRLINER; LS_EQ_INT(shown(), B(AIRLINER) | B(PARKED));
    five(); adsb_filter.source = 2;                LS_EQ_INT(shown(), B(GLIDER));
    five(); adsb_filter.placed = true;             LS_EQ_INT(shown(), 31 & ~B(SILENT));
}

LS_CASE(an_emergency_and_the_selected_one_always_show)
{
    five();
    adsb_filter.kind = ADSB_KIND_ROTOR;
    adsb_filter.below_ft = 3000;
    adsb_state_set_squawk((adsb_aircraft_t *)adsb_state_get(AIRLINER), 7700);
    adsb_state_set_squawk((adsb_aircraft_t *)adsb_state_get(AIRLINER), 7700);
    LS_EQ_INT(shown(), B(HELI) | B(AIRLINER));
    adsb_select_set_icao(0xF00001u + SILENT);
    LS_EQ_INT(shown(), B(HELI) | B(AIRLINER) | B(SILENT));
    adsb_filter_clear();
    LS_EQ_INT(shown(), 31);
}
