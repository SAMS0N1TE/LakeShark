/* The voice log: which transmissions are one call, and which are not. */
#include "ls_test.h"
#include "esp_timer.h"
#include "ls_talk.h"
#include <string.h>

static ls_talk_t say(uint32_t from, uint32_t to, uint32_t tg, uint32_t unit)
{
    return (ls_talk_t){.start_ms = from, .last_ms = to, .tg = tg, .unit = unit, .hz = 462550000u,
                       .sys = LS_TALK_DMR, .slot = 1, .quality = LS_TALK_NO_QUALITY};
}
static void note(ls_talk_t t, uint32_t gap) { ls_talk_note(&t, gap); }

LS_CASE(a_call_polled_again_grows_and_stays_one)
{
    ls_talk_clear();
    note(say(1000, 1000, 2051, 0), 0);
    note(say(1000, 2500, 2051, 77), 0);          /* its radio is named later */
    note(say(1000, 4000, 2051, 77), 0);
    LS_EQ_INT(ls_talk_count(), 1);
    LS_EQ_UINT(ls_talk_at(0)->last_ms - ls_talk_at(0)->start_ms, 3000);
    LS_EQ_UINT(ls_talk_at(0)->unit, 77);
}
LS_CASE(an_answer_a_pause_a_slot_or_a_channel_is_another_call)
{
    ls_talk_clear();
    note(say(1000, 2000, 2051, 77), 0);
    note(say(2000, 3000, 2051, 78), 0);
    note(say(5000, 6000, 2051, 78), 600);
    ls_talk_t t = say(5000, 6000, 2051, 78);
    t.slot = 2; note(t, 600);
    t.hz += 12500; note(t, 600);
    LS_EQ_INT(ls_talk_count(), 5);
}
LS_CASE(a_p25_talkgroup_is_on_one_channel_at_a_time)
{
    ls_talk_clear();
    ls_talk_t a = say(1000, 3000, 1041, 220158), b = say(3500, 3500, 1041, 220158);
    a.sys = b.sys = LS_TALK_P25; a.slot = b.slot = 0;
    b.hz = a.hz + 250000u;
    note(a, LS_TALK_P25_GAP_MS);
    LS_CHECK(ls_talk_live(ls_talk_at(0), 3500));
    note(b, LS_TALK_P25_GAP_MS);
    LS_EQ_INT(ls_talk_count(), 2);
    LS_CHECK(ls_talk_live(ls_talk_at(0), 3600) && !ls_talk_live(ls_talk_at(1), 3600));
    LS_EQ_UINT(ls_talk_at(1)->last_ms, 3000);
    /* Another talkgroup on a third channel leaves it alone; back on the first is a new call. */
    ls_talk_t c = b; c.tg = 2104; c.hz += 250000u; note(c, LS_TALK_P25_GAP_MS);
    LS_CHECK(ls_talk_live(ls_talk_at(1), 3600));
    a.start_ms = a.last_ms = 5000; note(a, LS_TALK_P25_GAP_MS);
    LS_EQ_INT(ls_talk_count(), 4);
    LS_CHECK(ls_talk_live(ls_talk_at(0), 5100) && !ls_talk_live(ls_talk_at(2), 5100));
}
LS_CASE(a_known_quality_and_a_flag_are_not_lost)
{
    ls_talk_clear();
    ls_talk_t t = say(1000, 2000, 9, 1);
    t.quality = 88; t.flags = LS_TALK_ENC; note(t, 0);
    note(say(1000, 2500, 9, 1), 0);
    LS_EQ_INT(ls_talk_at(0)->quality, 88);
    LS_CHECK(ls_talk_at(0)->flags & LS_TALK_ENC);
}
LS_CASE(the_log_is_full_and_the_clock_wraps)
{
    ls_talk_clear();
    for (uint32_t i = 0; i < LS_TALK_MAX + 10u; i++) note(say(i * 10000, i * 10000 + 500, 100 + i, 1), 0);
    LS_EQ_INT(ls_talk_count(), LS_TALK_MAX);
    LS_EQ_UINT(ls_talk_at(0)->tg, 100 + LS_TALK_MAX + 9);
    LS_EQ_UINT(ls_talk_at(LS_TALK_MAX - 1)->tg, 110);
    LS_CHECK(!ls_talk_at(LS_TALK_MAX));
    ls_talk_clear();
    note(say(0xfffffc00u, 0xffffff00u, 5, 1), 0);
    note(say(0xfffffc00u, 400u, 5, 1), 0);
    LS_EQ_INT(ls_talk_count(), 1);
    LS_CHECK(ls_talk_live(ls_talk_at(0), 1000u));
    LS_CHECK(!ls_talk_live(ls_talk_at(0), 9000u));
}
LS_CASE(the_last_minute_keeps_each_slots_speech_and_starts_over_after_a_pause)
{
    const uint8_t one[2] = {4, 0}, two[2] = {2, 4};
    ls_shim_time_set(5000000);
    ls_talk_air_note(LS_TALK_DMR, 851012500u, 0.5f, 10, one);
    ls_shim_time_advance(250000);
    ls_talk_air_note(LS_TALK_DMR, 851012500u, 0.5f, 14, two);
    LS_EQ_INT(ls_talk_air_at(LS_TALK_DMR, 0, NULL)->voice[0], 2);
    LS_EQ_INT(ls_talk_air_at(LS_TALK_DMR, 0, NULL)->voice[1], 4);
    LS_EQ_INT(ls_talk_air_at(LS_TALK_DMR, 1, NULL)->voice[0], 4);
    /* The page was away: what lies before the pause is no longer a quarter of
       a second back, and must not be drawn as if it were. */
    ls_shim_time_advance(3000000);
    ls_talk_air_note(LS_TALK_DMR, 851012500u, 0.5f, 90, one);
    LS_CHECK(!ls_talk_air_at(LS_TALK_DMR, 1, NULL));
    LS_EQ_INT(ls_talk_air_at(LS_TALK_DMR, 0, NULL)->syncs, 0);
}
LS_CASE(control_messages_are_kept_by_kind_in_five_second_bins)
{
    uint32_t t[LS_TALK_KINDS] = {10, 0, 500, 0, 0, 90};
    ls_shim_time_set(1000000000);
    ls_talk_kinds_note(LS_TALK_P25, t);
    /* What came before the page opened is in the count, not in the trace. */
    LS_EQ_UINT(ls_talk_kind_total(LS_TALK_P25, LS_TALK_K_SITE), 500);
    LS_EQ_INT(ls_talk_kinds_at(LS_TALK_P25, 0)[LS_TALK_K_SITE], 0);
    LS_CHECK(!ls_talk_kinds_at(LS_TALK_P25, 1) && !ls_talk_kinds_at(LS_TALK_DMR, 0));
    ls_shim_time_advance(1000000); t[LS_TALK_K_SITE] += 7; ls_talk_kinds_note(LS_TALK_P25, t);
    ls_shim_time_advance(5000000); t[LS_TALK_K_SITE] += 2; ls_talk_kinds_note(LS_TALK_P25, t);
    LS_EQ_INT(ls_talk_kinds_at(LS_TALK_P25, 0)[LS_TALK_K_SITE], 2);
    LS_EQ_INT(ls_talk_kinds_at(LS_TALK_P25, 1)[LS_TALK_K_SITE], 7);
    /* A receiver that started its counts over adds what it has since. */
    ls_shim_time_advance(1000000); t[LS_TALK_K_SITE] = 3; ls_talk_kinds_note(LS_TALK_P25, t);
    LS_EQ_INT(ls_talk_kinds_at(LS_TALK_P25, 0)[LS_TALK_K_SITE], 5);
    for (int i = 0; i < 400; i++) { ls_shim_time_advance(1000000); ls_talk_kinds_note(LS_TALK_P25, t); }
    LS_CHECK(ls_talk_kinds_at(LS_TALK_P25, LS_TALK_KIND_BINS - 1) && !ls_talk_kinds_at(LS_TALK_P25, LS_TALK_KIND_BINS));
    ls_shim_time_advance(30000000); ls_talk_kinds_note(LS_TALK_P25, t);
    LS_CHECK(!ls_talk_kinds_at(LS_TALK_P25, 1));
}
