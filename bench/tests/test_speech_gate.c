/* Who speaks, who waits, who is not heard. */
#include "ls_test.h"
#include "speech_gate.h"

static speech_gate_t G;
static speak_item_t  I;
static speech_gate_do_t H;
static const speech_gate_now_t IDLE = { .speaking = -1 };
static const speech_gate_now_t LIVE = { .live = true, .speaking = -1 };

static void fresh(void) { speech_gate_init(&G, (1u << SPEAK_KIND_COUNT) - 1); }
#define OFFER(k, r, t, ms) speech_gate_offer(&G, k, r, t, ms, false)

LS_CASE(urgent_goes_first_then_oldest)
{
    fresh();
    LS_EQ_INT(OFFER(SPEAK_AIRCRAFT, SPEAK_LOW, "one", 0), SPEAK_WAITS);
    LS_EQ_INT(OFFER(SPEAK_MESH, SPEAK_NORMAL, "two", 1), SPEAK_WAITS);
    LS_EQ_INT(OFFER(SPEAK_MESH, SPEAK_NORMAL, "three", 2), SPEAK_WAITS);
    LS_EQ_INT(OFFER(SPEAK_WEATHER, SPEAK_URGENT, "four", 3), SPEAK_WAITS);
    static const char *const want[] = { "four", "two", "three", "one" };
    for (int i = 0; i < 4; i++) {
        LS_CHECK(speech_gate_take(&G, &IDLE, 10, &I, &H));
        LS_EQ_STR(I.text, want[i]);
        LS_CHECK(!H.cut && !H.lower);
    }
    LS_CHECK(!speech_gate_take(&G, &IDLE, 10, &I, &H));
}

LS_CASE(live_radio_is_only_lowered_for_the_urgent)
{
    fresh();
    OFFER(SPEAK_MESH, SPEAK_NORMAL, "mesh", 0);
    LS_CHECK(!speech_gate_take(&G, &LIVE, 1, &I, &H));
    OFFER(SPEAK_WEATHER, SPEAK_URGENT, "tornado", 2);
    LS_CHECK(speech_gate_take(&G, &LIVE, 3, &I, &H));
    LS_EQ_STR(I.text, "tornado");
    LS_CHECK(H.lower);
    LS_CHECK(!speech_gate_take(&G, &LIVE, 4, &I, &H));
    LS_CHECK(speech_gate_take(&G, &IDLE, 5, &I, &H));
    LS_EQ_STR(I.text, "mesh");
}

LS_CASE(urgent_cuts_in_but_not_on_the_urgent)
{
    fresh();
    OFFER(SPEAK_MESH, SPEAK_NORMAL, "mesh", 0);
    LS_CHECK(!speech_gate_take(&G, &(speech_gate_now_t){ .speaking = SPEAK_LOW }, 1, &I, &H));
    OFFER(SPEAK_WEATHER, SPEAK_URGENT, "tornado", 2);
    LS_CHECK(!speech_gate_take(&G, &(speech_gate_now_t){ .speaking = SPEAK_URGENT }, 3, &I, &H));
    LS_CHECK(speech_gate_take(&G, &(speech_gate_now_t){ .speaking = SPEAK_NORMAL }, 4, &I, &H));
    LS_CHECK(H.cut);
}

LS_CASE(the_same_words_are_not_said_again_at_once)
{
    fresh();
    OFFER(SPEAK_DRONE, SPEAK_NORMAL, "Drone nearby", 1000);
    LS_EQ_INT(OFFER(SPEAK_DRONE, SPEAK_NORMAL, "drone nearby", 1001), SPEAK_REPEAT);
    LS_EQ_INT(speech_gate_waiting(&G), 1);
    LS_CHECK(speech_gate_take(&G, &IDLE, 2000, &I, &H));
    LS_EQ_INT(OFFER(SPEAK_DRONE, SPEAK_NORMAL, "Drone nearby", 60000), SPEAK_REPEAT);
    LS_EQ_INT(OFFER(SPEAK_DRONE, SPEAK_NORMAL, "Drone nearby", 62001), SPEAK_WAITS);
}

LS_CASE(a_waiting_line_can_become_urgent)
{
    fresh();
    OFFER(SPEAK_BATTERY, SPEAK_NORMAL, "Battery", 0);
    LS_EQ_INT(OFFER(SPEAK_BATTERY, SPEAK_URGENT, "Battery", 1), SPEAK_REPEAT);
    LS_CHECK(speech_gate_take(&G, &LIVE, 2, &I, &H));
    LS_EQ_INT(I.rank, SPEAK_URGENT);
}

LS_CASE(old_news_is_dropped)
{
    fresh();
    OFFER(SPEAK_AIRCRAFT, SPEAK_LOW, "plane", 0xFFFFFF00u);       /* the clock wraps on the way */
    OFFER(SPEAK_WEATHER, SPEAK_URGENT, "tornado", 0xFFFFFF00u);
    LS_CHECK(speech_gate_take(&G, &IDLE, 20000, &I, &H));
    LS_EQ_STR(I.text, "tornado");
    LS_CHECK(!speech_gate_take(&G, &IDLE, 20000, &I, &H));
}

LS_CASE(switches_and_mute_are_silent)
{
    fresh();
    OFFER(SPEAK_MESH, SPEAK_NORMAL, "mesh", 0);
    speech_gate_set(&G, SPEAK_MESH, false);
    LS_EQ_INT(speech_gate_waiting(&G), 0);
    LS_EQ_INT(OFFER(SPEAK_MESH, SPEAK_URGENT, "mesh", 0), SPEAK_OFF);
    LS_EQ_INT(speech_gate_offer(&G, SPEAK_WEATHER, SPEAK_URGENT, "tornado", 0, true), SPEAK_MUTED);
    OFFER(SPEAK_WEATHER, SPEAK_URGENT, "tornado", 0);
    LS_CHECK(!speech_gate_take(&G, &(speech_gate_now_t){ .muted = true, .speaking = -1 }, 1, &I, &H));
    LS_CHECK(!speech_gate_take(&G, &IDLE, 2, &I, &H));            /* not kept for later */
}

LS_CASE(a_full_queue_keeps_the_important)
{
    fresh();
    char t[8];
    for (int i = 0; i < SPEECH_GATE_WAIT; i++) {
        snprintf(t, sizeof(t), "n%d", i);
        LS_EQ_INT(OFFER(SPEAK_MESH, SPEAK_NORMAL, t, (uint32_t)i), SPEAK_WAITS);
    }
    LS_EQ_INT(OFFER(SPEAK_AIRCRAFT, SPEAK_LOW, "low", 10), SPEAK_FULL);
    LS_EQ_INT(OFFER(SPEAK_WEATHER, SPEAK_URGENT, "tornado", 11), SPEAK_WAITS);
    LS_EQ_INT(speech_gate_waiting(&G), SPEECH_GATE_WAIT);
    LS_CHECK(speech_gate_take(&G, &IDLE, 12, &I, &H));
    LS_EQ_STR(I.text, "tornado");
    LS_CHECK(speech_gate_take(&G, &IDLE, 12, &I, &H));
    LS_EQ_STR(I.text, "n1");                                      /* n0 made room */
}

LS_CASE(bad_calls_do_nothing)
{
    fresh();
    LS_EQ_INT(OFFER(SPEAK_MESH, SPEAK_NORMAL, "", 0), SPEAK_NOTHING);
    LS_EQ_INT(OFFER(SPEAK_MESH, SPEAK_NORMAL, NULL, 0), SPEAK_NOTHING);
    LS_EQ_INT(OFFER((speak_kind_t)99, SPEAK_NORMAL, "x", 0), SPEAK_NOTHING);
    char big[400];
    memset(big, 'a', sizeof(big)); big[sizeof(big) - 1] = 0;
    LS_EQ_INT(OFFER(SPEAK_MESH, SPEAK_NORMAL, big, 0), SPEAK_NOTHING);
    big[100] = ' ';
    LS_EQ_INT(OFFER(SPEAK_MESH, SPEAK_NORMAL, big, 0), SPEAK_WAITS);
    LS_CHECK(speech_gate_take(&G, &IDLE, 0, &I, &H));
    LS_EQ_INT(strlen(I.text), 100);
}
LS_CASE(new_alerts_are_opt_in_and_status_supersedes_old_news)
{
    speech_gate_init(&G, speech_gate_defaults());
    LS_EQ_INT(G.on, 0);
    LS_EQ_INT(OFFER(SPEAK_GPS, SPEAK_NORMAL, "Fix", 0), SPEAK_OFF);
    speech_gate_set(&G, SPEAK_GPS, true);
    OFFER(SPEAK_GPS, SPEAK_NORMAL, "Lost", 0);
    OFFER(SPEAK_GPS, SPEAK_NORMAL, "Fix", 1);
    LS_EQ_INT(speech_gate_waiting(&G), 1);
    LS_CHECK(speech_gate_take(&G, &IDLE, 2, &I, &H));
    LS_EQ_STR(I.text, "Fix");
    OFFER(SPEAK_GPS, SPEAK_NORMAL, "Lost", 3);
    LS_EQ_INT(OFFER(SPEAK_GPS, SPEAK_NORMAL, "Fix", 4), SPEAK_REPEAT);
    LS_EQ_INT(speech_gate_waiting(&G), 0);
}

LS_CASE(fix_needs_three_samples_and_battery_rearms_after_charging)
{
    speech_field_t s = {0};
    for (int i = 0; i < 3; i++) LS_EQ_INT(speech_fix_change(&s, true, true), i == 2);
    LS_EQ_INT(speech_fix_change(&s, true, false), 0);
    LS_EQ_INT(speech_fix_change(&s, true, true), 0);
    for (int i = 0; i < 3; i++) LS_EQ_INT(speech_fix_change(&s, true, false), i == 2 ? -1 : 0);
    LS_EQ_INT(speech_fix_change(&s, false, false), 0);
    LS_EQ_INT(speech_battery_change(&s, false, 15), 1);
    LS_EQ_INT(speech_battery_change(&s, false, 12), 0);
    LS_EQ_INT(speech_battery_change(&s, false, 5), 2);
    LS_EQ_INT(speech_battery_change(&s, false, 6), 0);
    LS_EQ_INT(speech_battery_change(&s, true, 6), 0);
    LS_EQ_INT(speech_battery_change(&s, false, 10), 1);
}
