/* The ready made rules (rt_examples.c), each through a day that sets it off
   and one that must not, live and again out of the day's log. */
#include "ls_test.h"
#include "rt_day.h"
#include "rt_svc.h"

#include <stdlib.h>

#define DAY0 (20000LL * 86400)

static rt_engine_t E;
static rt_replay_t R;
static rt_now_t T;
static uint8_t listening;
static char did[2000], logbuf[1 << 20];
static size_t logn;
static rt_routine_t rule;

static rt_act_t act(void *ctx, rt_engine_t *e, int slot, const rt_stmt_t *s, char *res, size_t cap)
{
    char c[120];
    (void)ctx; (void)e; (void)slot; (void)res; (void)cap;
    rt_write_clause(s, c, sizeof(c));
    if (strlen(did) + strlen(c) + 2 < sizeof(did)) { strcat(did, c); strcat(did, "\n"); }
    return RT_ACT_OK;
}
static const rt_host_t HOST = { .act = act };

static void begin(const char *file, int minute)
{
    const rt_example_t *x = NULL;
    rt_err_t err;
    for (int i = 0; i < rt_examples_count; i++) if (!strcmp(rt_examples[i].file, file)) x = &rt_examples[i];
    LS_CHECK(x != NULL);
    LS_CHECK(rt_parse(x->text, strlen(x->text), &rule, &err));
    rt_engine_init(&E, &HOST);
    T = (rt_now_t){ 5000, DAY0 + minute * 60 };
    did[0] = 0;
    listening = 0;
    logn = rt_day_clock(T, true, logbuf, sizeof(logbuf));
    rt_engine_add(&E, file, &rule, NULL);
    rt_engine_power(&E, T, true);
}
static void ev(rt_event_t e)
{
    logn += rt_day_format(&e, T.ms, logbuf + logn, sizeof(logbuf) - logn);
    rt_engine_event(&E, T, &e);
}
static void run(int s)
{
    for (; s > 0; s--) {
        T.ms += 1000;
        T.local_s++;
        const rt_event_t l = { .kind = RT_EV_LISTEN, .cats = listening };
        rt_engine_event(&E, T, &l);
        if (T.ms % 60000 == 0) logn += rt_day_format(&l, T.ms, logbuf + logn, sizeof(logbuf) - logn);
        rt_engine_tick(&E, T);
    }
}
static int fired(const rt_engine_t *e)
{
    int n = 0;
    for (int i = 0; i < RT_HISTORY; i++) { const rt_hist_t *h = rt_engine_history(e, i); if (h && h->outcome == RT_O_FIRED) n += h->times; }
    return n;
}
/* What ran, live, and that the day's log says the same. */
static int ran(void)
{
    static rt_engine_t d;
    const int live = fired(&E);
    rt_engine_init(&d, &HOST);
    rt_engine_add(&d, "dry", &rule, NULL);
    rt_replay_begin(&R, &d);
    char keep[sizeof(did)];
    memcpy(keep, did, sizeof(did));
    rt_replay_text(&R, logbuf, logn);
    rt_replay_end(&R);
    memcpy(did, keep, sizeof(did));
    LS_EQ_INT(fired(&d), live);
    LS_EQ_INT(R.bad, 0);
    return live;
}
#define DID(what) LS_CHECK(strstr(did, what) != NULL)

LS_CASE(storm_warning)
{
    begin("storm_warning.lsr", 600);
    ev((rt_event_t){ .kind = RT_EV_ALERT, .text = "Tornado watch" });
    run(10);
    LS_EQ_INT(ran(), 0);
    ev((rt_event_t){ .kind = RT_EV_ALERT, .text = "Severe thunderstorm warning" });
    run(10);
    LS_EQ_INT(ran(), 1);
    DID("alert \"A weather warning came in\" vibrate");
    LS_EQ_STR(rt_engine_history(&E, 0)->why, "Severe thunderstorm warning");
}

static void press(int tenths) { ev((rt_event_t){ .kind = RT_EV_PRESS, .n = tenths, .id = 7, .text = "KX1ABC" }); run(600); }
LS_CASE(pressure_falls)
{
    /* up and down by a millibar, then a steady climb: nothing */
    begin("pressure_falls.lsr", 300);
    for (int i = 0; i < 40; i++) press(10130 + (i % 3) * 5);
    for (int i = 0; i < 20; i++) press(10140 + i * 3);
    LS_EQ_INT(ran(), 0);
    /* half a millibar in ten minutes */
    for (int i = 0; i < 12; i++) press(10197 - i * 5);
    LS_EQ_INT(ran(), 1);
    LS_CHECK(strstr(rt_engine_history(&E, 0)->why, "KX1ABC is down 2.0mb in ") != NULL);
}
LS_CASE(pressure_that_falls_too_slowly_is_no_weather)
{
    begin("pressure_falls.lsr", 300);
    for (int i = 0; i < 80; i++) press(10200 - i);          /* 1.8 mb in 3 h */
    LS_EQ_INT(ran(), 0);
    /* another station, 8 mb lower: a different place, not a storm */
    ev((rt_event_t){ .kind = RT_EV_PRESS, .n = 10040, .id = 9, .text = "W1XYZ" });
    run(600);
    LS_EQ_INT(ran(), 0);
}

LS_CASE(friend_back)
{
    begin("friend_back.lsr", 500);
    ev((rt_event_t){ .kind = RT_EV_NODE, .n = 900, .text = "Sam" });
    ev((rt_event_t){ .kind = RT_EV_NODE, .n = 9000, .text = "Samantha" });
    run(5);
    LS_EQ_INT(ran(), 0);
    ev((rt_event_t){ .kind = RT_EV_NODE, .n = 7300, .text = "sam" });
    run(5);
    LS_EQ_INT(ran(), 1);
    DID("beep");
    LS_CHECK(strstr(rt_engine_history(&E, 0)->why, "sam heard after 2h") != NULL);
}

static void drive(float kmh, int s)
{
    static double la = 40;
    for (int i = 0; i < s; i += 5) { la += 1e-4; ev((rt_event_t){ .kind = RT_EV_FIX, .lat = la, .lon = -80, .kmh = kmh }); run(5); }
}
static void batt(int p, bool on) { ev((rt_event_t){ .kind = RT_EV_BATT, .n = p, .on = on }); }
LS_CASE(battery_on_drive)
{
    begin("battery_on_drive.lsr", 480);
    batt(80, false); drive(60, 60); drive(0, 60);
    batt(25, true);  drive(60, 60); drive(0, 60);
    batt(25, false); drive(5, 60);
    LS_EQ_INT(ran(), 0);
    drive(60, 60);
    LS_EQ_INT(ran(), 1);
}

static void plane(double lat, int alt, bool high)
{
    for (int i = 0; i < 5; i++) { ev((rt_event_t){ .kind = RT_EV_AIR, .id = 0xA1B2C3, .on = true, .lat = lat, .lon = -80, .high = high, .alt = alt, .text = "N123AB" }); run(2); }
}
LS_CASE(plane_low)
{
    begin("plane_low.lsr", 700);
    listening = 1 << RT_S_AIR;
    ev((rt_event_t){ .kind = RT_EV_FIX, .lat = 40, .lon = -80 });
    plane(40.01, 9000, true);               /* over us, high */
    plane(40.10, 1200, true);               /* low, 7 miles away */
    plane(40.01, 0, false);                 /* close, height not known */
    LS_EQ_INT(ran(), 0);
    plane(40.01, 1200, true);
    LS_EQ_INT(ran(), 1);
    LS_CHECK(strstr(rt_engine_history(&E, 0)->why, "N123AB, ") && strstr(rt_engine_history(&E, 0)->why, "1200ft up"));
}

LS_CASE(talkgroup)
{
    begin("talkgroup.lsr", 700);
    ev((rt_event_t){ .kind = RT_EV_P25, .id = 1202 });
    run(5);
    LS_EQ_INT(ran(), 0);
    for (int i = 0; i < 4; i++) { ev((rt_event_t){ .kind = RT_EV_P25, .id = 1201 }); run(30); }
    LS_EQ_INT(ran(), 1);                    /* one for the burst of calls */
    run(300);
    ev((rt_event_t){ .kind = RT_EV_P25, .id = 1201 });
    run(5);
    LS_EQ_INT(ran(), 2);
}

LS_CASE(card_full)
{
    begin("card_full.lsr", 700);
    ev((rt_event_t){ .kind = RT_EV_CARD, .on = true });
    for (int n = 200; n >= 100; n -= 20) { ev((rt_event_t){ .kind = RT_EV_SPACE, .n = n }); run(300); }
    LS_EQ_INT(ran(), 0);
    /* around the edge it says so once, until there is room again */
    for (int i = 0; i < 6; i++) { ev((rt_event_t){ .kind = RT_EV_SPACE, .n = i & 1 ? 102 : 98 }); run(300); }
    LS_EQ_INT(ran(), 1);
    ev((rt_event_t){ .kind = RT_EV_SPACE, .n = 500 });
    run(300);
    ev((rt_event_t){ .kind = RT_EV_SPACE, .n = 50 });
    run(5);
    LS_EQ_INT(ran(), 2);
    LS_EQ_STR(rt_engine_history(&E, 0)->why, "5.0% of the card is free");
}

LS_CASE(plug_in_tonight)
{
    begin("plug_in_tonight.lsr", 21 * 60 + 55);
    batt(80, false); run(600);              /* 22:05, plenty left */
    LS_EQ_INT(ran(), 0);
    begin("plug_in_tonight.lsr", 21 * 60 + 55);
    batt(40, true); run(600);               /* already on charge */
    LS_EQ_INT(ran(), 0);
    begin("plug_in_tonight.lsr", 21 * 60 + 55);
    batt(40, false); run(240);
    LS_EQ_INT(ran(), 0);
    run(360);
    LS_EQ_INT(ran(), 1);
}

LS_CASE(mesh_help)
{
    begin("mesh_help.lsr", 700);
    ev((rt_event_t){ .kind = RT_EV_MESH, .text = "lunch at noon" });
    run(5);
    LS_EQ_INT(ran(), 0);
    ev((rt_event_t){ .kind = RT_EV_MESH, .text = "flat tire, need help at the ramp" });
    run(5);
    LS_EQ_INT(ran(), 1);
    DID("log mesh");
}

LS_CASE(drone_near)
{
    begin("drone_near.lsr", 700);
    listening = 1 << RT_S_BLE | 1 << RT_S_RID;
    for (int i = 0; i < 10; i++) { ev((rt_event_t){ .kind = RT_EV_BLE, .mac = { 1, 2, 3, 4, 5, 6 }, .rssi = -60, .cats = RT_CAT_TRACKER }); run(3); }
    LS_EQ_INT(ran(), 0);
    for (int i = 0; i < 10; i++) { ev((rt_event_t){ .kind = RT_EV_DRONE, .id = 77, .cats = RT_CAT_DRONE, .text = "1581F000" }); run(3); }
    LS_EQ_INT(ran(), 1);
}

