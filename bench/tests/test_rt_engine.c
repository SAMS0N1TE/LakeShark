/* The rule engine on a clock the test holds: edges, debounce, cooldown,
   conditions, ON EXIT, ELSE, RADIO, limits, and the dry run from a day's log
   giving the same firings as the live run it was logged from. */
#include "ls_test.h"
#include "rt_day.h"

#include <stdlib.h>

#define DAY0 (20000LL * 86400)              /* a Thursday */

static rt_engine_t E;
static rt_now_t T;
static uint8_t listening;
static char did[4000], asked[200];
static char logbuf[8 << 20];
static size_t logn;
static bool logging, refuse, late;

static rt_act_t act(void *ctx, rt_engine_t *e, int slot, const rt_stmt_t *s, char *res, size_t cap)
{
    char c[120];
    (void)ctx;
    rt_write_clause(s, c, sizeof(c));
    if (strlen(did) + strlen(c) + 40 < sizeof(did)) { strcat(did, e->slot[slot].r.name); strcat(did, ":"); strcat(did, c); strcat(did, "\n"); }
    if (refuse) snprintf(res, cap, "no card");
    return refuse ? RT_ACT_FAILED : late ? RT_ACT_LATER : RT_ACT_OK;
}
static void ask(void *ctx, rt_engine_t *e, int slot) { (void)ctx; strcat(asked, e->slot[slot].r.name); strcat(asked, ";"); }
static const rt_host_t HOST = { .act = act, .ask = ask };

static void begin(int minute)
{
    rt_engine_init(&E, &HOST);
    T = (rt_now_t){ 5000, minute < 0 ? 0 : DAY0 + minute * 60 };
    did[0] = asked[0] = 0;
    listening = 0;
    logn = 0;
    logging = refuse = late = false;
}
static int add(const char *text)
{
    static rt_routine_t r;
    rt_err_t err;
    const bool ok = rt_parse(text, strlen(text), &r, &err);
    if (!ok) ls_fail(__FILE__, __LINE__, "line %d: %s", err.line, err.msg);
    return rt_engine_add(&E, "x.lsr", &r, &err);
}
static void on(void)
{
    rt_engine_power(&E, T, true);
    if (logging) logn += rt_day_clock(T, true, logbuf + logn, sizeof(logbuf) - logn);
}
static void ev(rt_event_t e)
{
    if (logging) logn += rt_day_format(&e, T.ms, logbuf + logn, sizeof(logbuf) - logn);
    rt_engine_event(&E, T, &e);
}
static void run(int s)
{
    for (; s > 0; s--) {
        T.ms += 1000;
        if (T.local_s) T.local_s++;
        const rt_event_t l = { .kind = RT_EV_LISTEN, .cats = listening };
        rt_engine_event(&E, T, &l);
        if (logging && T.ms % 60000 == 0) logn += rt_day_format(&l, T.ms, logbuf + logn, sizeof(logbuf) - logn);
        rt_engine_tick(&E, T);
    }
}
static void ble(int id, const char *name, int rssi, int cats)
{
    rt_event_t e = { .kind = RT_EV_BLE, .mac = { 1, 2, 3, 4, 5, (uint8_t)id }, .rssi = (int8_t)rssi, .cats = (uint8_t)cats };
    snprintf(e.text, sizeof(e.text), "%s", name);
    ev(e);
}
static void near_for(int id, const char *name, int cats, int s) { for (int i = 0; i < s; i += 5) { ble(id, name, -60, cats); run(5); } }
static void wifi(const char *ssid) { rt_event_t e = { .kind = RT_EV_WIFI, .mac = { 9, 9, 9, 9, 9, 9 }, .rssi = -50 }; snprintf(e.text, sizeof(e.text), "%s", ssid); ev(e); }
static void fix(double lat, double lon, float kmh) { ev((rt_event_t){ .kind = RT_EV_FIX, .lat = lat, .lon = lon, .kmh = kmh }); }
static void app(const char *id) { rt_event_t e = { .kind = RT_EV_APP }; snprintf(e.text, sizeof(e.text), "%s", id); ev(e); }
static void batt(int pct, bool charging) { ev((rt_event_t){ .kind = RT_EV_BATT, .n = pct, .on = charging }); }
static int count(const char *part) { int n = 0; for (const char *p = did; (p = strstr(p, part)); p++) n++; return n; }
static int outcomes(int o) { int n = 0; const rt_hist_t *h; for (int i = 0; (h = rt_engine_history(&E, i)); i++) n += h->outcome == o ? h->times : 0; return n; }
static const rt_hist_t *last(void) { return rt_engine_history(&E, 0); }

LS_CASE(nothing_runs_until_it_is_switched_on)
{
    begin(600);
    add("ROUTINE A\nWHEN ble seen \"Car\"\nDO beep\n");
    listening = 1;
    near_for(1, "Car", 0, 60);
    LS_CHECK(!did[0] && rt_engine_needs(&E) == 0);
    on();
    LS_CHECK(rt_engine_needs(&E) == RT_N_BLE);
    near_for(1, "Car", 0, 10);
    LS_CHECK(count("A:beep") == 1);
    LS_CHECK(last() && last()->outcome == RT_O_FIRED && strstr(last()->why, "Car on Bluetooth, -60 dBm"));
}

LS_CASE(seen_needs_two_and_fires_once_per_visit)
{
    begin(600);
    add("ROUTINE A\nWHEN ble seen \"Car\"\nDO beep\nON EXIT\nDO notify \"gone\"\n");
    on(); listening = 1; run(5);
    ble(1, "Car", -60, 0); run(200);
    LS_CHECK(!did[0]);                              /* one stray packet */
    near_for(1, "Car", 0, 600);
    LS_CHECK(count("beep") == 1 && !count("gone"));
    run(30); LS_CHECK(!count("gone"));              /* a short silence is not gone */
    near_for(1, "Car", 0, 20); run(70);
    LS_CHECK(count("gone") == 1);
    near_for(1, "Car", 0, 20); LS_CHECK(count("beep") == 2);
}

LS_CASE(a_deaf_radio_does_not_mean_gone)
{
    begin(600);
    add("ROUTINE A\nWHEN ble gone \"Car\" for 2m\nDO beep\n");
    on(); listening = 1; run(5);
    run(600); LS_CHECK(!did[0]);                    /* never here, so never left */
    near_for(1, "Car", 0, 30);
    listening = 0; run(3600); LS_CHECK(!did[0]);    /* Bluetooth was busy elsewhere */
    listening = 1; run(100); LS_CHECK(!did[0]);
    run(60); LS_CHECK(count("beep") == 1);
}

LS_CASE(signal_length_and_kind_are_asked_for)
{
    begin(600);
    add("ROUTINE Strong\nWHEN ble seen \"Car\" rssi > -50\nDO beep\n");
    add("ROUTINE Long\nWHEN ble seen 01:02:03:04:05:01 for 30s\nDO beep\n");
    add("ROUTINE Kind\nWHEN ble seen bodycam\nDO beep\n");
    on(); listening = 1; run(5);
    near_for(1, "Car", 0, 25);
    LS_CHECK(!did[0]);
    near_for(1, "Car", 0, 15);
    LS_CHECK(!count("Strong") && count("Long:beep") == 1 && !count("Kind"));
    near_for(2, "", RT_CAT_BODYCAM, 15); run(5);
    LS_CHECK(count("Kind:beep") == 1);
}

LS_CASE(a_tracker_that_travels_with_you)
{
    begin(600);
    add("ROUTINE T\nWHEN detect tracker for 10m moving\nDO alert \"with you\" vibrate\n");
    on(); listening = 1;
    LS_CHECK(rt_engine_needs(&E) == (RT_N_BLE | RT_N_GPS));
    /* Many trackers passed, each for a minute, on a long walk: none of them. */
    for (int k = 0; k < 40; k++) { fix(26.6 + k * 0.001, -81.8, 5); near_for(100 + k, "", RT_CAT_TRACKER, 60); }
    LS_CHECK(!did[0]);
    /* The same one, but sitting still at home. */
    for (int k = 0; k < 20; k++) { fix(26.64, -81.8, 0); near_for(7, "", RT_CAT_TRACKER, 60); }
    LS_CHECK(!did[0]);
    for (int k = 0; k < 8; k++) { fix(26.64 + k * 0.001, -81.8, 30); near_for(7, "", RT_CAT_TRACKER, 60); }
    LS_CHECK(count("T:alert") == 1);
}

LS_CASE(places_have_an_inside_and_an_edge)
{
    rt_place_t p;
    const char *pt = "downtown 26.6406 -81.8723 800m\n";
    begin(600);
    LS_CHECK(rt_places_parse(pt, strlen(pt), &p, 1, NULL) == 1);
    rt_engine_places(&E, &p, 1);
    add("ROUTINE In\nWHEN gps enter downtown\nDO sweep start camera\nON EXIT\nDO sweep stop\n");
    add("ROUTINE Out\nWHEN gps exit downtown\nDO beep\n");
    on();
    for (int i = 0; i < 10; i++) { fix(26.70, -81.87, 40); run(1); }
    LS_CHECK(!did[0]);
    fix(26.6406, -81.8723, 40); run(1); fix(26.70, -81.87, 40); run(1);     /* one wild fix */
    LS_CHECK(!did[0]);
    for (int i = 0; i < 5; i++) { fix(26.6406, -81.8723, 10); run(1); }
    LS_CHECK(count("In:sweep start camera") == 1 && count("Out") == 0);
    for (int i = 0; i < 60; i++) { fix(26.6406 + (i & 1 ? 0.0070 : 0.0074), -81.8723, 10); run(1); }   /* walking the line, 778 to 823 m */
    LS_CHECK(count("In:") == 1);
    for (int i = 0; i < 5; i++) { fix(26.66, -81.8723, 10); run(1); }
    run(3);
    LS_CHECK(count("In:sweep stop") == 1 && count("Out:beep") == 1);
}

LS_CASE(cooldown_hours_if_and_else)
{
    begin(600);
    add("ROUTINE C\nWHEN page contains \"fire\"\nDO beep\nCOOLDOWN 30m\n");
    add("ROUTINE H\nWHEN page contains \"FIRE\"\nDO beep\nHOURS 22:00..06:00\n");
    add("ROUTINE I\nWHEN page contains \"fire\"\nIF battery above 30%\nDO beep\nELSE\nDO notify \"low\"\nCOOLDOWN 1m\n");
    on();
    const rt_event_t pg = { .kind = RT_EV_PAGE, .text = "Structure FIRE at 12 Main" };
    ev(pg); run(5);
    LS_CHECK(count("C:beep") == 1 && !count("H:") && count("I:notify \"low\"") == 1);   /* no reading: not above 30 */
    batt(80, false); run(60);
    ev(pg); run(5);
    LS_CHECK(count("C:beep") == 1 && count("I:beep") == 1);
    LS_CHECK(outcomes(RT_O_COOLDOWN) == 1 && outcomes(RT_O_HOURS) == 2);
    run(1800); ev(pg); run(5);
    LS_CHECK(count("C:beep") == 2);
    T.local_s = DAY0 + 23 * 3600; run(1); ev(pg); run(5);
    LS_CHECK(count("H:beep") == 1);
    ev((rt_event_t){ .kind = RT_EV_PAGE, .text = "nothing here" }); run(2);
    LS_CHECK(count("H:beep") == 1);
}

LS_CASE(the_why_is_kept_for_what_did_not_run)
{
    begin(600);
    const int i = add("ROUTINE N\nWHEN time every 1m\nIF not charging\nIF battery above 50%\nDO beep\n");
    on(); batt(20, false);
    run(601);
    LS_CHECK(!did[0] && last()->outcome == RT_O_IF && last()->times == 10 && last()->stmt == 2);
    LS_CHECK(!strcmp(last()->note, "IF battery above 50%: battery is 20%") && !strcmp(last()->why, "every 60s"));
    LS_CHECK(E.slot[i].mark[0] == RT_M_YES && E.slot[i].mark[1] == RT_M_YES && E.slot[i].mark[2] == RT_M_NO && E.slot[i].mark[3] == RT_M_NONE);
    char f[64];
    LS_CHECK(rt_engine_truth(&E, i, 1, f, sizeof(f)) == RT_TRUE && rt_engine_truth(&E, i, 2, f, sizeof(f)) == RT_FALSE);
}

LS_CASE(clock_triggers_over_days)
{
    begin(0);
    add("ROUTINE Morning\nWHEN time at 07:30\nIF day mon tue wed thu fri\nDO beep\n");
    add("ROUTINE Night\nWHEN time between 22:00..06:00\nDO var night on\nDO notify \"night\"\nON EXIT\nDO var night off\nDO notify \"day\"\n");
    on();
    run(14 * 86400);
    LS_CHECK(count("Morning:beep") == 10);
    LS_CHECK(count("\"night\"") == 15 && count("\"day\"") == 14);
    LS_CHECK(rt_engine_var(&E, "night"));
    /* An hour goes forward over 07:30, and later back over it: once each day. */
    begin(7 * 60 + 20);
    add("ROUTINE M\nWHEN time at 07:30\nDO beep\n");
    on(); run(60);
    T.local_s += 3600; run(60); LS_CHECK(count("beep") == 1);
    T.local_s -= 3600; run(3600); LS_CHECK(count("beep") == 1);
    /* The clock being set for the first time is not the clock passing. */
    begin(-1);
    add("ROUTINE M\nWHEN time at 07:30\nDO beep\n");
    on(); run(60); T.local_s = DAY0 + 12 * 3600; run(60);
    LS_CHECK(!did[0]);
}

LS_CASE(what_was_already_there_when_switched_on)
{
    begin(600);
    add("ROUTINE Card\nWHEN card in\nDO beep\n");
    add("ROUTINE Cable\nWHEN charging\nDO beep\n");
    add("ROUTINE Low\nWHEN battery below 20%\nDO beep\n");
    on();
    ev((rt_event_t){ .kind = RT_EV_CARD, .on = true }); batt(10, true); run(5);
    LS_CHECK(!count("Card") && !count("Cable") && count("Low:beep") == 1);
    ev((rt_event_t){ .kind = RT_EV_CARD }); batt(21, false); run(5); batt(19, false); run(10);
    LS_CHECK(count("Low:beep") == 1);               /* wavering at the line */
    ev((rt_event_t){ .kind = RT_EV_CARD, .on = true }); batt(30, true); run(5);
    LS_CHECK(count("Card:beep") == 1 && count("Cable:beep") == 1);
}

LS_CASE(the_app_you_have_open_is_yours)
{
    static const char *const RULE[4] = { "", "RADIO take\n", "RADIO wait\n", "RADIO skip\n" };
    char t[160];
    for (int m = 0; m < 4; m++) {
        begin(600);
        snprintf(t, sizeof(t), "ROUTINE P\nWHEN wifi seen \"HOME\"\nDO p25 profile lee.txt\n%s", RULE[m]);
        const int i = add(t);
        on(); app("fm"); listening = 2;
        for (int k = 0; k < 3; k++) { wifi("home"); run(m == 0 && k == 1 ? 2 : 30); if (m == 0 && k == 1) break; }
        if (m == 0) {
            LS_CHECK(!did[0] && !strcmp(asked, "P;") && E.slot[i].pend == RT_P_ASK);
            rt_engine_answer(&E, T, i, true);
            LS_CHECK(count("p25 profile lee.txt") == 1);
        }
        if (m == 1) LS_CHECK(count("p25 profile") == 1);
        if (m == 2) { LS_CHECK(!did[0]); app(""); run(2); LS_CHECK(count("p25 profile") == 1); }
        if (m == 3) { LS_CHECK(!did[0] && last()->outcome == RT_O_SKIPPED && strstr(last()->note, "fm was open")); app(""); run(5); LS_CHECK(!did[0]); }
    }
    /* No answer: nothing happens. The app it wants being open already is no quarrel. */
    begin(600);
    add("ROUTINE P\nWHEN boot\nDO open fm\nDO wait 5s\nDO home\n");
    on(); app("notes"); ev((rt_event_t){ .kind = RT_EV_BOOT }); run(40);
    LS_CHECK(!did[0] && outcomes(RT_O_SKIPPED) == 1);
    app("fm"); did[0] = 0; asked[0] = 0;
    begin(600);
    add("ROUTINE P\nWHEN boot\nDO open fm\nDO beep\n");
    on(); app("fm"); ev((rt_event_t){ .kind = RT_EV_BOOT }); run(2);
    LS_CHECK(count("beep") == 1 && !asked[0]);
    /* It may close what it opened, not what you opened after. */
    begin(600);
    add("ROUTINE P\nWHEN charging\nDO open fm\nON EXIT\nDO home\n");
    on(); batt(50, false); run(2); batt(50, true); run(2); app("fm"); run(2); batt(50, false); run(2);
    LS_CHECK(count("P:home") == 1 && !asked[0]);
    batt(50, true); app(""); run(10); app("fm"); run(2); app("notes"); batt(50, false); run(3);
    LS_CHECK(count("P:home") == 1 && !strcmp(asked, "P;"));
}

LS_CASE(waiting_cancelled_when_it_is_over)
{
    begin(600);
    add("ROUTINE P\nWHEN battery below 20%\nDO open fm\nRADIO wait\nON EXIT\nDO beep\n");
    on(); batt(50, false); app("notes"); run(2); batt(10, false); run(2); batt(60, true); run(2);
    app(""); run(5);
    LS_CHECK(!did[0] && last()->outcome == RT_O_ENDED);
}

LS_CASE(one_a_second_and_chains_of_one)
{
    char t[120];
    begin(600);
    for (int i = 0; i < 32; i++) { snprintf(t, sizeof(t), "ROUTINE R%d\nWHEN boot\nDO beep\n", i); LS_CHECK(add(t) == i); }
    static rt_routine_t x;
    LS_CHECK(rt_engine_add(&E, "y", &x, NULL) == -1);
    on(); ev((rt_event_t){ .kind = RT_EV_BOOT });
    LS_CHECK(count("beep") == 1);
    run(10); LS_CHECK(count("beep") == 11);
    run(30); LS_CHECK(count("beep") == 32);

    begin(600);
    add("ROUTINE A\nWHEN boot\nDO beep\nDO run \"B\"\n");
    add("ROUTINE B\nWHEN routine \"C\" fired\nDO beep\nDO run \"A\"\n");
    add("ROUTINE C\nWHEN routine \"A\" fired\nDO beep\n");
    on(); ev((rt_event_t){ .kind = RT_EV_BOOT }); run(60);
    LS_CHECK(count("A:beep") == 1 && count("B:beep") == 1 && count("C:beep") == 1);
    LS_CHECK(outcomes(RT_O_FAILED) == 1);           /* B may not run A again */
}

LS_CASE(steps_wait_and_failures_are_told)
{
    begin(600);
    add("ROUTINE S\nWHEN boot\nDO beep\nDO wait 10s\nDO notify \"later\"\n");
    on(); ev((rt_event_t){ .kind = RT_EV_BOOT }); run(9);
    LS_CHECK(!count("later") && E.slot[0].running);
    run(1); LS_CHECK(count("later") == 1 && last()->ok == 3);
    refuse = true;
    LS_CHECK(rt_engine_fire(&E, T, 0, "by hand")); run(12);
    LS_CHECK(last()->outcome == RT_O_FAILED && last()->failed == 2 && !strcmp(last()->note, "no card") && last()->stmt == 1);
}

LS_CASE(a_step_that_answers_later)
{
    begin(600);
    add("ROUTINE L\nWHEN boot\nDO p25 profile a.txt\nDO notify \"loaded\"\n");
    on(); late = true;
    ev((rt_event_t){ .kind = RT_EV_BOOT }); run(5);
    LS_CHECK(!count("loaded") && E.slot[0].running);        /* in order: not before the profile is in */
    late = false;
    rt_engine_done(&E, T, 0, true, "");
    LS_CHECK(count("loaded") == 1 && last()->outcome == RT_O_FIRED && last()->ok == 2);
    late = true; rt_engine_fire(&E, T, 0, "x"); run(35); late = false;
    rt_engine_done(&E, T, 0, true, ""); run(40);
    LS_CHECK(last()->outcome == RT_O_FAILED && strstr(last()->note, "too long"));
    rt_engine_done(&E, T, 0, true, "");                     /* an answer nobody waits for */
    LS_CHECK(!E.slot[0].running);
}

LS_CASE(aircraft_and_p25)
{
    begin(600);
    add("ROUTINE Near\nWHEN aircraft within 3mi\nDO beep\nCOOLDOWN 5m\n");
    add("ROUTINE Sq\nWHEN aircraft squawk 7700\nDO alert \"emergency\"\n");
    add("ROUTINE Tg\nWHEN p25 talkgroup 1234\nDO beep\n");
    add("ROUTINE Em\nWHEN p25 emergency\nDO beep\n");
    on(); listening = 1 << RT_S_AIR;
    rt_event_t a = { .kind = RT_EV_AIR, .id = 0xA1B2C3, .on = true, .lat = 26.70, .lon = -81.8, .text = "N123AB" };
    for (int i = 0; i < 5; i++) { ev(a); run(2); }
    LS_CHECK(!did[0]);                              /* nobody knows where we are */
    fix(26.64, -81.8, 0);
    for (int i = 0; i < 5; i++) { ev(a); run(2); }
    LS_CHECK(!did[0]);                              /* 4 miles */
    a.lat = 26.66; for (int i = 0; i < 5; i++) { ev(a); run(2); }
    LS_CHECK(count("Near:beep") == 1 && strstr(last()->why, "N123AB, 1.3 mi"));
    a.n = 7700; for (int i = 0; i < 3; i++) { ev(a); run(2); }
    LS_CHECK(count("Sq:alert") == 1);
    ev((rt_event_t){ .kind = RT_EV_P25, .id = 99 }); run(2); LS_CHECK(!count("Tg"));
    ev((rt_event_t){ .kind = RT_EV_P25, .id = 1234 }); run(6); LS_CHECK(count("Tg:beep") == 1 && !count("Em"));
    ev((rt_event_t){ .kind = RT_EV_P25, .id = 1234, .on = true }); run(6); LS_CHECK(count("Tg:beep") == 2 && count("Em:beep") == 1);
}

LS_CASE(aircraft_round_a_saved_place_need_no_fix)
{
    begin(600);
    const rt_place_t p = { .name = "field", .lat = 1.0, .lon = 2.0, .r = { 200, RT_U_M } };
    rt_engine_places(&E, &p, 1);
    add("ROUTINE Field\nWHEN aircraft within 3mi below 3000ft of field\nDO beep\nCOOLDOWN 5m\n");
    add("ROUTINE Lost\nWHEN aircraft within 3mi of nowhere\nDO beep\nCOOLDOWN 5m\n");
    on(); listening = 1 << RT_S_AIR;
    rt_event_t a = { .kind = RT_EV_AIR, .id = 0xF00001, .on = true, .lat = 1.02, .lon = 2.0, .high = true, .alt = 9000, .text = "TEST1" };
    for (int i = 0; i < 5; i++) { ev(a); run(2); }
    LS_CHECK(!did[0]);                              /* over the field, but high */
    a.alt = 1200; a.lat = 1.2; for (int i = 0; i < 5; i++) { ev(a); run(2); }
    LS_CHECK(!did[0]);                              /* low, 14 miles off */
    a.lat = 1.02; for (int i = 0; i < 5; i++) { ev(a); run(2); }
    LS_CHECK(count("Field:beep") == 1 && strstr(last()->why, "1200ft up from field"));
    LS_CHECK(!count("Lost"));
}

/* A made-up fortnight of comings and goings, for the two cases below. */
static uint32_t seed = 7;
static uint32_t rnd(void) { seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; return seed; }
static void busy_day(int minutes)
{
    rt_place_t p = { .name = "home", .lat = 26.64, .lon = -81.87, .r = { 5000, RT_U_M } };
    rt_engine_places(&E, &p, 1);
    add("ROUTINE Car\nWHEN ble seen \"Car*\"\nIF battery above 25%\nDO beep\nCOOLDOWN 20m\n");
    add("ROUTINE Home\nWHEN gps enter home\nDO notify \"hi\"\nON EXIT\nDO notify \"bye\"\n");
    add("ROUTINE Net\nWHEN wifi gone \"OFFICE\"\nDO beep\n");
    add("ROUTINE Trk\nWHEN detect tracker for 5m\nDO alert \"t\"\nCOOLDOWN 1h\n");
    add("ROUTINE Nine\nWHEN time at 09:00\nDO beep\n");
    listening = 3;
    on();
    batt(90, false);
    double lat = 26.70;
    bool car = false, office = false, trk = false;
    for (int m = 0; m < minutes; m++) {
        if (rnd() % 30 == 0) car = !car;
        if (rnd() % 60 == 0) office = !office;
        if (rnd() % 40 == 0) trk = !trk;
        if (rnd() % 45 == 0) lat = rnd() % 2 ? 26.64 : 26.70;
        if (m % 10 == 0) batt((int)(rnd() % 60 + 10), false);
        fix(lat, -81.87, 0);
        for (int k = 0; k < 12; k++) {
            if (car && k % 4 == 0) ble(1, "Car 7", -70, 0);
            if (trk && k % 4 == 1) ble(2, "", -80, RT_CAT_TRACKER);
            if (office && k % 6 == 0) wifi("OFFICE");
            run(5);
        }
    }
    run(120);
}

static rt_engine_t D;
static int got[RT_OUTCOMES], want[RT_OUTCOMES];
static void tally(void *ctx, rt_engine_t *e, const rt_hist_t *h) { (void)e; ((int *)ctx)[h->outcome]++; }

LS_CASE(the_dry_run_agrees_with_the_day)
{
    begin(8 * 60);
    memset(want, 0, sizeof(want)); memset(got, 0, sizeof(got));
    E.host.note = tally; E.host.ctx = want;
    logging = true;
    busy_day(24 * 60);
    logging = false;
    ls_note("%u KB of log, %d runs, %d ends, %d held by IF, %d resting", (unsigned)(logn >> 10), want[RT_O_FIRED], want[RT_O_EXIT], want[RT_O_IF], want[RT_O_COOLDOWN]);
    LS_CHECK(want[RT_O_FIRED] > 15 && want[RT_O_IF] > 0 && want[RT_O_COOLDOWN] > 0 && want[RT_O_EXIT] > 3);

    rt_host_t h = { .ctx = got, .note = tally };
    rt_engine_init(&D, &h);
    for (int i = 0; i < E.count; i++) rt_engine_add(&D, "x", &E.slot[i].r, NULL);
    rt_engine_places(&D, E.place, E.places);
    static rt_replay_t R;
    rt_replay_begin(&R, &D);
    rt_replay_text(&R, logbuf, logn);
    rt_replay_end(&R);
    LS_CHECK(!R.bad && R.lines > 1000);
    LS_CHECK(R.heard_s[RT_S_BLE] > 23 * 3600 && R.gps_s > 23 * 3600);
    for (int o = 0; o < RT_OUTCOMES; o++)
        if (abs(got[o] - want[o]) > (o == RT_O_FIRED || o == RT_O_COOLDOWN ? 1 : 0)) ls_fail(__FILE__, __LINE__, "%s: day %d, dry run %d", rt_outcome_word(o), want[o], got[o]);
}

LS_CASE(the_same_day_twice_is_the_same)
{
    static rt_hist_t a[RT_HISTORY];
    for (int k = 0; k < 2; k++) {
        begin(8 * 60);
        seed = 99;
        busy_day(10 * 60);
        if (!k) memcpy(a, E.hist, sizeof(a));
        else LS_CHECK(!memcmp(a, E.hist, sizeof(a)));
    }
}

LS_CASE(a_restart_in_the_log_is_time_passed)
{
    static rt_replay_t R;
    const char *t = "S 100 1728028800\nL 100 1\nB 110 01:02:03:04:05:06 -60 0 Car\nB 150 01:02:03:04:05:06 -60 0 Car\n"
                    "S 80 1728036000\nL 90 1\nB 100 01:02:03:04:05:06 -60 0 Car\nB 140 01:02:03:04:05:06 -60 0 Car\nrubbish\nB 1\nB 5 zz -1 0 x\n";
    memset(got, 0, sizeof(got));
    rt_host_t h = { .ctx = got, .note = tally };
    begin(0);
    add("ROUTINE A\nWHEN ble seen \"car\"\nDO beep\n");
    rt_engine_init(&D, &h);
    rt_engine_add(&D, "x", &E.slot[0].r, NULL);
    rt_replay_begin(&R, &D);
    rt_replay_text(&R, t, strlen(t));
    rt_replay_end(&R);
    LS_CHECK(got[RT_O_FIRED] == 2 && R.bad == 3);
    LS_CHECK(R.last_s - R.first_s > 7200 && R.heard_s[RT_S_BLE] < 200);
}

LS_CASE(every_event_logs_and_reads_back)
{
    for (int k = 0; k < RT_EVENTS; k++) {
        rt_event_t e = { .kind = (uint8_t)k, .cats = 5, .on = true, .rssi = -77, .mac = { 1, 0xAB, 3, 4, 5, 6 }, .id = 0xA1B2C3, .n = 42,
                         .lat = 26.6406, .lon = -81.8723, .kmh = 12, .text = "Some name 5G",
                         .high = k & 1, .alt = 1200 }, b;
        if (k == RT_EV_PRESS) e.n = 10132;
        char l[RT_DAY_LINE], l2[RT_DAY_LINE];
        int64_t ms;
        LS_CHECK(rt_day_format(&e, 123400, l, sizeof(l)));
        LS_CHECK(rt_day_parse(l, strlen(l), &ms, &b) && ms == 123400 && b.kind == k);
        LS_CHECK(rt_day_format(&b, ms, l2, sizeof(l2)) && !strcmp(l, l2));
    }
}

LS_CASE(noise_never_breaks_the_replay)
{
    static rt_replay_t R;
    char l[80];
    rt_engine_init(&D, NULL);
    begin(0);
    add("ROUTINE A\nWHEN detect tracker for 1m\nDO beep\n");
    rt_engine_add(&D, "x", &E.slot[0].r, NULL);
    rt_replay_begin(&R, &D);
    for (int i = 0; i < 20000; i++) {
        size_t n;
        if (i % 3) n = (size_t)snprintf(l, sizeof(l), "%c %d %d %d x", "LBWDNFPCAOQGXMST"[rnd() % 16], i, (int)(rnd() % 400) - 100, (int)rnd());
        else { n = rnd() % 60; for (size_t k = 0; k < n; k++) l[k] = (char)rnd(); }
        rt_replay_line(&R, l, n);
        if (R.now.ms > 20 * 86400000LL) break;
    }
    LS_CHECK(R.lines + R.bad > 100);
}

LS_CASE(an_app_reports_and_is_asked)
{
    begin(600);
    add("ROUTINE T\nWHEN app says timer/done\nDO app do lamp/off\n");
    on();
    ev((rt_event_t){ .kind = RT_EV_SAYS, .text = "timer/donex hello" });
    ev((rt_event_t){ .kind = RT_EV_SAYS, .text = "timerx/done" });
    run(3);
    LS_EQ_STR(did, "");
    ev((rt_event_t){ .kind = RT_EV_SAYS, .text = "timer/done Tea is ready" });
    run(3);
    LS_EQ_STR(did, "T:app do lamp/off\n");
    LS_EQ_STR(rt_engine_history(&E, 0)->why, "Tea is ready");
}

LS_CASE(any_weather_alert_and_an_unknown_pressure)
{
    begin(600);
    add("ROUTINE W\nWHEN weather alert\nIF pressure falls 1mb in 1h\nDO beep\nELSE\nDO notify \"calm\"\n");
    on();
    ev((rt_event_t){ .kind = RT_EV_ALERT, .text = "Flood watch" });
    run(3);
    LS_EQ_STR(did, "W:notify \"calm\"\n");       /* nobody measures: that is no reason to beep */
    LS_EQ_STR(rt_engine_history(&E, 0)->why, "Flood watch, but no pressure reading");
    did[0] = 0;
    ev((rt_event_t){ .kind = RT_EV_PRESS, .n = 10130, .id = 1, .text = "KX1ABC" });
    run(700);
    ev((rt_event_t){ .kind = RT_EV_ALERT, .text = "Flood watch" });
    run(3);
    LS_EQ_STR(did, "W:notify \"calm\"\n");
    ev((rt_event_t){ .kind = RT_EV_PRESS, .n = 10110, .id = 1, .text = "KX1ABC" });
    run(60);
    ev((rt_event_t){ .kind = RT_EV_ALERT, .text = "Flood warning" });
    run(3);
    LS_EQ_STR(did, "W:notify \"calm\"\nW:beep\n");
}

LS_CASE(the_day_and_the_last_run_of_a_rule)
{
    rt_bin_t day[RT_BINS];
    begin(600);
    const int a = add("ROUTINE A\nWHEN app says t/go\nIF battery above 50%\nDO beep\nDO wait 5s\nDO notify \"hi\"\nCOOLDOWN 10s\n");
    on();
    batt(80, false);
    run(60);
    ev((rt_event_t){ .kind = RT_EV_SAYS, .text = "t/go one" });
    run(20);
    rt_slot_day(&E.slot[a], E.now.ms, day);
    LS_CHECK(day[RT_BINS - 1].ran == 1 && !day[RT_BINS - 1].held && day[RT_BINS - 1].on && !day[RT_BINS - 2].on);
    const rt_ran_t first = E.slot[a].ran;
    LS_CHECK(first.ms && first.section == 0 && first.how[2] == RT_M_YES && first.how[3] == RT_M_YES && first.how[4] == RT_M_YES);
    LS_CHECK(first.after[2] == 0 && first.after[4] >= 5000 && first.after[4] < 7000);
    LS_EQ_STR(first.why, "one");
    /* Held back twice an hour later: the day counts them, the last run stays what it was. */
    run(3600);
    batt(20, false);
    for (int i = 0; i < 2; i++) { ev((rt_event_t){ .kind = RT_EV_SAYS, .text = "t/go two" }); run(20); }
    rt_slot_day(&E.slot[a], E.now.ms, day);
    LS_CHECK(day[RT_BINS - 1].held + day[RT_BINS - 2].held == 2 && day[RT_BINS - 3].ran == 1 && day[RT_BINS - 2].on);
    LS_CHECK(!memcmp(&first, &E.slot[a].ran, sizeof(first)));
    /* Switched off, the day goes on and says that nobody was waiting. */
    rt_engine_power(&E, E.now, false);
    run(3 * 3600);
    rt_slot_day(&E.slot[a], E.now.ms, day);
    LS_CHECK(!day[RT_BINS - 1].on && !day[RT_BINS - 3].on && day[RT_BINS - 9].ran == 1);
    /* Another word in a condition keeps the last run's steps, another step does not. */
    rt_routine_t r = E.slot[a].r;
    r.st[1].n[0].v = 100;
    rt_engine_set(&E, a, &r);
    LS_CHECK(E.slot[a].ran.ms == first.ms);
    snprintf(r.st[4].text, sizeof(r.st[4].text), "ho");
    rt_engine_set(&E, a, &r);
    LS_CHECK(!E.slot[a].ran.ms);
    rt_slot_day(&E.slot[a], E.now.ms, day);
    LS_CHECK(day[RT_BINS - 9].ran == 1);
    /* A day later none of it is left. */
    run(24 * 3600);
    rt_slot_day(&E.slot[a], E.now.ms, day);
    for (int i = 0; i < RT_BINS; i++) LS_CHECK(!day[i].ran && !day[i].held);
}

LS_CASE(a_failed_step_is_named_in_the_last_run)
{
    begin(600);
    const int a = add("ROUTINE A\nWHEN app says t/go\nDO beep\nDO home\nDO beep\n");
    on();
    refuse = true;
    ev((rt_event_t){ .kind = RT_EV_SAYS, .text = "t/go" });
    run(5);
    const rt_ran_t *q = &E.slot[a].ran;
    LS_CHECK(E.slot[a].outcome == RT_O_FAILED && q->how[1] == RT_M_NO && q->how[3] == RT_M_NO && q->fail_at == 1);
    LS_EQ_STR(q->note, "no card");
}

LS_CASE(clock_times_are_read_as_the_setting_has_them)
{
    char c[16];
    begin(600);
    add("ROUTINE A\nWHEN time at 13:05\nHOURS 08:00..20:00\nDO beep\n");
    on();
    rt_h12 = true;
    rt_clock(c, sizeof(c), 0);       LS_EQ_STR(c, "12:00a");
    rt_clock(c, sizeof(c), 12 * 60); LS_EQ_STR(c, "12:00p");
    run(4 * 3600);
    LS_EQ_STR(rt_engine_history(&E, 0)->why, "it is 1:05p");
    char f[512];
    rt_write(&E.slot[0].r, f, sizeof(f));
    LS_CHECK(strstr(f, "13:05") != NULL);       /* a card reads the same on every board */
    rt_h12 = false;
    rt_clock(c, sizeof(c), 485);     LS_EQ_STR(c, "08:05");
}
