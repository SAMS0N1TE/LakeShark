/* LS_TEST_SOURCES: ${APP}/adsb/adsb_state.c ${APP}/adsb/ls_air_id.c */
/* One aircraft, one row, whatever it is heard by. The aircraft are made up. */
#include "ls_test.h"

#include <string.h>

#include "adsb_state.h"
#include "esp_timer.h"
#include "ls_air_id.h"

static void at(int64_t s) { ls_shim_time_set(s * 1000000); }
static adsb_aircraft_t *seen(uint32_t icao, int n)
{
    adsb_aircraft_t *a = adsb_state_find_or_create(icao);
    if (!a) return NULL;
    a->last_seen_us = a->source_seen_us[ADSB_BY_1090] = esp_timer_get_time();
    a->sources |= 1;
    a->good_msg_count += n;
    return a;
}
static void fresh(void) { at(1); adsb_state_init(); }

LS_CASE(four_receivers_make_one_row)
{
    fresh();
    const uint32_t icao = ls_air_icao_of("N12345");
    LS_CHECK(icao);
    adsb_aircraft_t *a = seen(icao, 5);
    uat_fix_t f = { .address = icao };
    at(2); LS_CHECK(adsb_state_update_uat(&f, esp_timer_get_time()) == a);
    at(3); LS_CHECK(adsb_state_heard_text(ls_air_icao_of("N12345"), "N12345", "TT12", ADSB_BY_ACARS, 3000000) == a);
    at(4); LS_CHECK(adsb_state_heard_text(icao, "N12345", "", ADSB_BY_VDL2, 4000000) == a);
    LS_EQ_INT(adsb_state_active_count(), 1);
    LS_EQ_INT(a->sources, 15);
    LS_EQ_STR(a->reg, "N12345");
    LS_EQ_STR(a->flight, "TT12");
    LS_EQ_STR(adsb_state_source_label(a, 4000000), "BOTH");
    LS_EQ_STR(adsb_state_source_label(a, 60000000), "VDL2");
}

LS_CASE(a_flight_number_joins_nobody)
{
    fresh();
    adsb_state_heard_text(0xF00001, "", "TT12", ADSB_BY_ACARS, 1);
    adsb_state_heard_text(0xF00002, "", "TT12", ADSB_BY_ACARS, 2);
    LS_EQ_INT(adsb_state_active_count(), 2);
    LS_CHECK(!adsb_state_heard_text(0, "", "TT12", ADSB_BY_ACARS, 3));
    LS_CHECK(!adsb_state_heard_text(0, "X-TEST", "TT12", ADSB_BY_ACARS, 3));
    LS_EQ_INT(adsb_state_active_count(), 2);
}

LS_CASE(a_foreign_tail_is_found_once_its_address_was_heard_with_it)
{
    fresh();
    adsb_aircraft_t *a = adsb_state_heard_text(0xF00001, "X-TEST", "", ADSB_BY_VDL2, 1000000);
    LS_CHECK(adsb_state_heard_text(0, "X-TEST", "TT9", ADSB_BY_ACARS, 2000000) == a);
    LS_EQ_INT(a->text_msgs, 2);
    adsb_state_heard_text(0, "X-TEST", "TT9", ADSB_BY_ACARS, 2000000);   /* the same message again */
    LS_EQ_INT(a->text_msgs, 2);
}

LS_CASE(the_silent_one_makes_room_and_the_selected_one_never)
{
    fresh();
    for (int i = 0; i < ADSB_MAX_TRACKED; i++) { at(1 + i / 8); LS_CHECK(seen(0xF00100 + i, 9)); }
    at(12);
    LS_CHECK(!adsb_state_find_or_create(0xF0FFFF));          /* nobody silent long enough */
    LS_CHECK(!adsb_state_find_or_create(0xF0FFFF));          /* the same one again is still one */
    LS_CHECK(!adsb_state_find_or_create(0xF0FFFE));
    LS_EQ_INT(adsb_state_turned_away(), 2);
    adsb_select_set_icao(0xF00100);
    at(17);
    LS_CHECK(seen(0xF0FFFF, 9));
    LS_EQ_INT(adsb_state_active_count(), ADSB_MAX_TRACKED);
    LS_EQ_INT(adsb_state_get(0)->icao, 0xF00100);
    LS_EQ_INT(adsb_state_get(1)->icao, 0xF0FFFF);
    LS_EQ_INT(adsb_state_turned_away(), 1);                  /* it has a row now */
    at(80);
    LS_EQ_INT(adsb_state_turned_away(), 0);
}

LS_CASE(one_heard_once_goes_before_one_heard_often)
{
    fresh();
    for (int i = 0; i < ADSB_MAX_TRACKED; i++) seen(0xF00100 + i, i == 40 ? 1 : 9);
    at(8);
    LS_CHECK(seen(0xF0FFFF, 1));
    LS_EQ_INT(adsb_state_get(40)->icao, 0xF0FFFF);
}

LS_CASE(a_coarse_position_gives_way_to_a_good_one)
{
    fresh();
    adsb_aircraft_t *a = adsb_state_heard_text(0xF00001, "", "", ADSB_BY_VDL2, 1000000);
    a->pos_valid = true; a->lat = 1.1f; a->lon = 2.0f; a->pos_ts_us = 1000000; a->pos_from = ADSB_BY_VDL2;
    adsb_state_push_position(a);
    at(2);
    LS_CHECK(adsb_state_offer_position(a, 1.16, 2.0, 2000000, 1900000, false));
    LS_EQ_INT(a->pos_from, ADSB_BY_1090);
    adsb_trail_pt_t t[4];
    LS_EQ_INT(adsb_state_trail(0, t, 4), 0);
}

LS_CASE(nothing_joins_a_log_that_plays)
{
    fresh();
    adsb_state_set_replay(true);
    LS_CHECK(!adsb_state_heard_text(0xF00001, "", "", ADSB_BY_ACARS, 1000000));
    adsb_state_set_replay(false);
    LS_EQ_INT(adsb_state_active_count(), 0);
}

LS_CASE(one_that_only_sends_texts_stays_longer)
{
    fresh();
    adsb_state_heard_text(0xF00001, "", "", ADSB_BY_ACARS, 1000000);
    seen(0xF00002, 9);
    adsb_state_age_out(200000000, 120000000, NULL, NULL);
    LS_EQ_INT(adsb_state_active_count(), 1);
    LS_EQ_INT(adsb_state_get(0)->icao, 0xF00001);
    adsb_state_age_out(1300000000LL, 120000000, NULL, NULL);
    LS_EQ_INT(adsb_state_active_count(), 0);
}
