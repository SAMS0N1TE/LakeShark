/* ROUTINES as a service, on a board the test plays: real adverts, scans and
   decodes go in at the adapters, files land in a folder, steps are handed to
   the UI and answered, and the day's log is replayed. */
#include "ls_test.h"
#include "ls_notify.h"
#include "ls_sweep_app.h"
#include "rt_port.h"
#include "rt_svc.h"

#include <dirent.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

#define DAY0 (20000LL * 86400)

/* the board */
static rt_now_t T = { 1000, DAY0 + 9 * 3600 };
static bool card = true, p25_there = true, fix_ok = true;
static int p25_says = 1, sweep_cats = -1, rings, vibes, homes, asks;
static char opened[24], banner[200], p25_asked[64];
static ls_notice_t shown;
void     rt_port_lock(void) {}
void     rt_port_unlock(void) {}
rt_now_t rt_port_now(void) { return T; }
bool     rt_port_card(void) { return card; }
void     rt_port_files(bool on_card, void (*fn)(void *), void *ctx) { if (!on_card || card) fn(ctx); }
void     rt_port_start(void) {}
int      rt_port_p25(const char *name, bool ask, char *why, size_t cap)
{
    if (ask) { asks++; snprintf(p25_asked, sizeof(p25_asked), "%s", name); return 0; }
    if (p25_says < 0) snprintf(why, cap, "no profile %.30s on the card", name);
    return p25_says;
}
void     rt_port_sweep(int cats, bool on) { sweep_cats = on ? cats : 0; }
bool     rt_port_app(const char *id) { snprintf(opened, sizeof(opened), "%s", id); return strcmp(id, "p25") || p25_there; }
void     rt_port_home(void) { homes++; }
void     rt_port_sound(bool ring, bool vibe) { rings += ring; vibes += vibe; }
static unsigned deaf_to;
void     rt_port_trouble(unsigned needs, char *out, size_t cap) { snprintf(out, cap, "%s", needs & deaf_to ? "Aircraft rules need ADS-B open" : ""); }
bool     rt_port_fix(double *lat, double *lon) { *lat = 40.5; *lon = -74.25; return fix_ok; }
bool     rt_port_imperial(void) { return true; }
bool     rt_port_h12(void) { return false; }
static char app_asked[80];
bool     rt_port_app_do(const char *app, const char *word) { snprintf(app_asked, sizeof(app_asked), "%s:%s", app, word); return strcmp(app, "gone") != 0; }
static void show(const ls_notice_t *n) { shown = *n; snprintf(banner, sizeof(banner), "%s: %s", n->title, n->body); }
void ls_notify_post(const ls_notice_t *n) { show(n); }
void ls_notify_post_quiet(const ls_notice_t *n) { show(n); }
void ls_notify_post_hold(const ls_notice_t *n, int s) { (void)s; show(n); }

static void run(int s)
{
    for (; s > 0; s--) {
        for (int k = 0; k < 4; k++) { rt_svc_ui(); rt_svc_tick(); T.ms += 250; }
        if (T.local_s) T.local_s++;
    }
}
static int keep(const char *text)
{
    static rt_routine_t r;
    rt_err_t err;
    char why[128] = "";
    if (!rt_parse(text, strlen(text), &r, &err)) { ls_fail(__FILE__, __LINE__, "line %d: %s", err.line, err.msg); return -1; }
    const int at = rt_svc_keep(-1, &r, why, sizeof(why));
    if (at < 0) ls_fail(__FILE__, __LINE__, "%s", why);
    return at;
}
static void empty(const char *dir)
{
    char path[400];
    DIR *d = opendir(dir);
    struct dirent *en;
    if (!d) { ls_test_mkdir(dir); return; }
    while ((en = readdir(d)) != NULL) { snprintf(path, sizeof(path), "%s/%s", dir, en->d_name); unlink(path); }
    closedir(d);
}
/* Cases run in any order: each starts from an empty, running service. */
static void clear(void)
{
    static bool begun;
    if (!begun) {
        begun = true;
        const char *const dirs[] = { "rt_tmp", "rt_tmp/card", "rt_tmp/card/routines", "rt_tmp/card/routines/day", "rt_tmp/card/routines/logs",
                                     "rt_tmp/board", "rt_tmp/board/rt", "rt_tmp/board/apps" };
        for (size_t i = 0; i < sizeof(dirs) / sizeof(dirs[0]); i++) empty(dirs[i]);
        LS_CHECK(rt_svc_start());
        run(1);
        LS_CHECK(rt_svc_ready() && !rt_svc_on() && rt_svc_card());
    }
    rt_svc_power(true);
    for (int i = 0; i < RT_ROUTINES; i++) { rt_svc_delete(i); if (i % 4 == 3) run(1); }
    banner[0] = opened[0] = 0;
    rings = vibes = homes = asks = 0;
    sweep_cats = -1; p25_says = 1;
    run(3);
}
static const rt_slot_t *slot(int i) { rt_engine_t *e = rt_svc_lock(NULL); rt_svc_unlock(); return &e->slot[i]; }
static const rt_hist_t *last(void) { rt_engine_t *e = rt_svc_lock(NULL); rt_svc_unlock(); return rt_engine_history(e, 0); }
static void file(const char *path, const char *text)
{
    FILE *f = fopen(path, "wb");
    if (f) { fwrite(text, 1, strlen(text), f); fclose(f); }
    else ls_fail(__FILE__, __LINE__, "cannot write %s", path);
}
static bool has(const char *path, const char *text)
{
    static char b[1 << 20];
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    b[fread(b, 1, sizeof(b) - 1, f)] = 0;
    fclose(f);
    return strstr(b, text) != NULL;
}

/* an AirTag away from its owner, an Axon body camera, a phone with a name */
static const uint8_t TAG[31] = { 30, 0xff, 0x4c, 0, 0x12, 0x19 }, TAG_AT[6] = { 9, 8, 7, 6, 5, 0xC4 };
static const uint8_t AXON[] = { 2, 1, 6 }, AXON_AT[6] = { 3, 2, 1, 0xDF, 0x25, 0x00 };
static const uint8_t KEYS[] = { 2, 1, 6, 8, 9, 'M', 'y', ' ', 'K', 'e', 'y', 's' }, KEYS_AT[6] = { 1, 1, 1, 1, 1, 0xC1 };
static void hear(const uint8_t *at, uint8_t type, const uint8_t *ad, size_t n) { rt_svc_advert(at, type, -60, ad, n, T.ms); }
static void listen(int s, uint8_t mask, const uint8_t *at, uint8_t type, const uint8_t *ad, size_t n)
{
    for (; s > 0; s--) {
        const rt_event_t ev = { .kind = RT_EV_LISTEN, .cats = mask };
        rt_svc_event(&ev);
        if (at) hear(at, type, ad, n);
        run(1);
    }
}
#define BLE (1 << RT_S_BLE)
#define WIFI (1 << RT_S_WIFI)

LS_CASE(files_come_in_and_a_bad_one_says_why)
{
    clear();
    rt_svc_power(false);
    card = false; run(2);
    LS_CHECK(!has("rt_tmp/board/apps/routines.on", "on"));
    file("rt_tmp/card/routines/b.lsr", "ROUTINE Second\nWHEN charging\nDO beep\n");
    file("rt_tmp/card/routines/a.lsr", "ROUTINE First\nWHEN card in\nDO notify \"hello\"\n");
    file("rt_tmp/card/routines/c.lsr", "ROUTINE Third\nWHEN moon full\nDO beep\n");
    file("rt_tmp/card/routines/places.txt", "home 40.5 -74.25 800m\n");
    card = true; run(1);
    LS_EQ_STR(slot(0)->r.name, "First");
    LS_EQ_STR(slot(1)->r.name, "Second");
    LS_CHECK(slot(2)->bad && slot(2)->err.line == 2);
    rt_engine_t *e = rt_svc_lock(NULL);
    LS_CHECK(e->places == 1 && !strcmp(e->place[0].name, "home"));
    rt_svc_unlock();
    const rt_event_t in = { .kind = RT_EV_CARD, .on = true }; rt_svc_event(&in);
    run(5);
    LS_CHECK(!banner[0]);                               /* off: nothing runs */
    rt_svc_power(true);
    run(2);
    LS_CHECK(has("rt_tmp/board/apps/routines.on", "on"));
    LS_CHECK(rt_svc_enable(1, false) && !rt_svc_enable(2, false));
    run(1);
    LS_CHECK(has("rt_tmp/card/routines/b.lsr", "ENABLED no"));
}

LS_CASE(a_body_camera_heard_by_bluetooth)
{
    clear();
    keep("ROUTINE Cam\nWHEN detect bodycam\nDO alert \"Bodycam\" vibrate\nDO log bodycams\n");
    listen(5, BLE, AXON_AT, 0, AXON, sizeof(AXON));
    LS_EQ_STR(banner, "Cam: Bodycam");
    LS_CHECK(rings == 1 && vibes == 1 && last()->outcome == RT_O_FIRED && last()->ok == 2);
    LS_CHECK(has("rt_tmp/card/routines/logs/bodycams.txt", ", Cam, "));
    listen(30, BLE, AXON_AT, 0, AXON, sizeof(AXON));
    LS_CHECK(rings == 1);                               /* still there: once */
}

LS_CASE(adverts_keep_the_name_and_pass_every_two_seconds)
{
    static rt_feed_t f;
    rt_event_t ev;
    memset(&f, 0, sizeof(f));
    LS_CHECK(rt_feed_advert(&f, 1000, KEYS_AT, 1, -50, TAG, 3, &ev) && !ev.text[0]);
    LS_CHECK(ev.mac[0] == 0xC1 && ev.mac[5] == 1 && ev.kind == RT_EV_BLE && ev.rssi == -50);
    LS_CHECK(!rt_feed_advert(&f, 1100, KEYS_AT, 1, -50, AXON, 3, &ev));
    LS_CHECK(rt_feed_advert(&f, 1200, KEYS_AT, 1, -50, KEYS, sizeof(KEYS), &ev) && !strcmp(ev.text, "My Keys"));
    LS_CHECK(!rt_feed_advert(&f, 1300, KEYS_AT, 1, -50, KEYS, sizeof(KEYS), &ev));
    LS_CHECK(rt_feed_advert(&f, 3300, KEYS_AT, 1, -50, AXON, 3, &ev) && !strcmp(ev.text, "My Keys"));
    LS_CHECK(rt_feed_advert(&f, 3300, TAG_AT, 1, -70, TAG, 31, &ev) && ev.cats == RT_CAT_TRACKER);
    const rt_dev_t *near[4];
    LS_CHECK(rt_feed_near(&f, 4000, RT_EV_BLE, near, 4) == 2 && near[0]->rssi == -50);
    /* The log keeps two, then one in 20 s. */
    int kept = 0;
    for (int s = 0; s < 60; s += 2) kept += rt_feed_advert(&f, 10000 + s * 1000, TAG_AT, 1, -70, TAG, 31, &ev) && rt_feed_log(&f, &ev, 10000 + s * 1000);
    LS_CHECK(kept >= 4 && kept <= 5);
    /* More devices than the table holds: the oldest goes, nothing breaks. */
    for (int i = 0; i < 500; i++) { uint8_t a[6] = { (uint8_t)i, (uint8_t)(i >> 8), 1, 2, 3, 4 }; rt_feed_advert(&f, 80000 + i, a, 0, -90, AXON, 3, &ev); }
    LS_CHECK(rt_feed_advert(&f, 90000, KEYS_AT, 1, -50, AXON, 3, &ev) && !ev.text[0]);
}

LS_CASE(a_scan_gives_networks_and_cameras)
{
    static rt_feed_t f;
    rt_event_t ev;
    const uint8_t ap[6] = { 2, 0, 0, 0xA, 0xB, 0xC };
    memset(&f, 0, sizeof(f));
    LS_CHECK(rt_feed_ap(&f, 1000, ap, "HomeNet", -60, &ev) && ev.kind == RT_EV_WIFI && !ev.cats && !strcmp(ev.text, "HomeNet"));
    LS_CHECK(rt_feed_ap(&f, 2000, ap, "Flock-0A1B2C", -60, &ev) && (ev.cats & RT_CAT_FLOCK) && (ev.cats & RT_CAT_CAMERA));
    clear();
    keep("ROUTINE Home\nWHEN wifi seen \"HOMENET\"\nDO notify \"in range\"\n");
    keep("ROUTINE Out\nWHEN wifi gone \"HOMENET\" for 2m\nDO notify \"out of range\"\n");
    for (int i = 0; i < 6; i++) { rt_svc_ap(ap, "HomeNet", -60); listen(10, WIFI, NULL, 0, NULL, 0); }
    LS_EQ_STR(banner, "Home: in range");
    listen(100, 0, NULL, 0, NULL, 0); run(200);
    LS_EQ_STR(banner, "Home: in range");          /* not listening is not gone */
    listen(150, WIFI, NULL, 0, NULL, 0);
    LS_EQ_STR(banner, "Out: out of range");
}

LS_CASE(decodes_from_the_shared_timeline)
{
    rt_event_t ev;
    ls_decoded_t d = { .kind = LS_DECODED_P25, .address = 4711 };
    LS_CHECK(rt_feed_decoded(&d, &ev) && ev.kind == RT_EV_P25 && ev.id == 4711);
    d = (ls_decoded_t){ .kind = LS_DECODED_PAGE }; snprintf(d.text, sizeof(d.text), "STRUCTURE FIRE\n12 \"MAIN\"");
    LS_CHECK(rt_feed_decoded(&d, &ev) && ev.kind == RT_EV_PAGE && !strcmp(ev.text, "STRUCTURE FIRE 12 MAIN"));
    snprintf(d.from, sizeof(d.from), "replay");
    LS_CHECK(!rt_feed_decoded(&d, &ev));
    clear();
    keep("ROUTINE Pg\nWHEN page contains \"fire\"\nDO notify \"page\"\n");
    keep("ROUTINE Tg\nWHEN p25 talkgroup 4711\nDO open spectrum\n");
    keep("ROUTINE Ms\nWHEN mesh message contains \"help\"\nDO home\n");
    d = (ls_decoded_t){ .kind = LS_DECODED_PAGE }; snprintf(d.text, sizeof(d.text), "Fire alarm");
    if (rt_feed_decoded(&d, &ev)) rt_svc_event(&ev);
    run(2);
    LS_EQ_STR(banner, "Pg: page");
    d = (ls_decoded_t){ .kind = LS_DECODED_P25, .address = 4711 };
    if (rt_feed_decoded(&d, &ev)) rt_svc_event(&ev);
    run(2);
    LS_EQ_STR(opened, "spectrum");
    d = (ls_decoded_t){ .kind = LS_DECODED_MESH }; snprintf(d.text, sizeof(d.text), "need HELP here");
    if (rt_feed_decoded(&d, &ev)) rt_svc_event(&ev);
    run(2);
    LS_CHECK(homes == 1);
}

LS_CASE(p25_profile_waits_and_can_fail)
{
    clear();
    const int at = keep("ROUTINE P\nWHEN time every 30m\nDO p25 profile p25_profile_x.txt\nDO notify \"in\"\n");
    p25_says = 0;
    LS_CHECK(rt_svc_fire(at));
    run(5);
    LS_CHECK(!strcmp(opened, "p25") && asks == 1 && !banner[0] && !strcmp(p25_asked, "p25_profile_x.txt"));
    p25_says = 1; run(2);
    LS_EQ_STR(banner, "P: in");
    p25_says = -1; run(10); LS_CHECK(rt_svc_fire(at)); run(3);
    LS_CHECK(last()->outcome == RT_O_FAILED && strstr(last()->note, "no profile"));
    p25_there = false; run(10); LS_CHECK(rt_svc_fire(at)); run(3); p25_there = true;
    LS_CHECK(last()->outcome == RT_O_FAILED && strstr(last()->note, "not on this board"));
}

LS_CASE(asks_before_taking_your_screen)
{
    clear();
    rt_event_t app = { .kind = RT_EV_APP };
    snprintf(app.text, sizeof(app.text), "music");
    rt_svc_event(&app);
    keep("ROUTINE Go\nWHEN page contains \"x\"\nDO open spectrum\n");
    rt_event_t pg = { .kind = RT_EV_PAGE, .text = "x" };
    rt_svc_event(&pg); run(1);
    LS_CHECK(!strcmp(shown.actions[0], "TAKE") && shown.activate && !opened[0]);
    if (shown.activate) shown.activate(shown.item, 0);
    run(2);
    LS_EQ_STR(opened, "spectrum");
    app.text[0] = 0; rt_svc_event(&app);
}

LS_CASE(sweep_and_places)
{
    clear();
    keep("ROUTINE S\nWHEN gps enter work\nDO sweep start camera flock\nON EXIT\nDO sweep stop\n");
    rt_place_t p = { .name = "work", .lat = 41, .lon = -74, .r = { 5000, RT_U_M } };
    char why[64];
    LS_CHECK(rt_svc_place(&p, why, sizeof(why)));
    rt_event_t fx = { .kind = RT_EV_FIX, .lat = 40.5, .lon = -74 };
    for (int i = 0; i < 5; i++) { rt_svc_event(&fx); run(1); }
    LS_CHECK(sweep_cats == -1);
    fx.lat = 41;
    for (int i = 0; i < 5; i++) { rt_svc_event(&fx); run(1); }
    LS_CHECK(sweep_cats == (RT_CAT_CAMERA | RT_CAT_FLOCK));
    LS_CHECK(has("rt_tmp/card/routines/places.txt", "work 41"));
    rt_svc_power(false);
    LS_CHECK(sweep_cats == 0);                          /* off puts it back */
    rt_svc_power(true);
}

LS_CASE(the_board_keeps_rules_without_a_card)
{
    clear();
    card = false; run(2);
    LS_CHECK(!rt_svc_card());
    const int at = keep("ROUTINE Board only\nWHEN page contains \"q\"\nDO log x\n");
    run(2);
    LS_CHECK(has("rt_tmp/board/rt/board_only.lsr", "ROUTINE Board only"));
    LS_CHECK(rt_svc_fire(at)); run(2);
    LS_CHECK(last()->outcome == RT_O_FAILED && strstr(last()->note, "no memory card"));
    card = true; run(2);
    LS_CHECK(rt_svc_card());
    bool seen = false;
    for (int i = 0; i < RT_ROUTINES; i++) seen |= slot(i)->used && !strcmp(slot(i)->r.name, "Board only");
    LS_CHECK(seen);
}

LS_CASE(dry_run_tells_the_same_day)
{
    static rt_dry_t d;
    static rt_routine_t r;
    rt_err_t err;
    clear();
    T.local_s = DAY0 + 86400 + 8 * 3600; T.ms += 60000; run(70);     /* a fresh day */
    const int at = keep("ROUTINE T\nWHEN detect tracker for 1m\nDO alert \"tag\"\nCOOLDOWN 5m\n");
    for (int k = 0; k < 3; k++) { listen(100, BLE, TAG_AT, 1, TAG, 31); listen(400, BLE, NULL, 0, NULL, 0); }
    const int real = (int)slot(at)->fired;
    LS_CHECK(real == 3);
    r = slot(at)->r;
    LS_CHECK(rt_svc_dry(&r));
    for (int i = 0; i < 400 && (rt_svc_dry_get(&d), d.running); i++) run(1);
    LS_CHECK(d.done && !d.empty && d.count[RT_O_FIRED] == real);
    LS_CHECK(d.heard_s[RT_S_BLE] > 1300 && d.total_s >= d.heard_s[RT_S_BLE]);
    /* A rule nobody has yet, against the same day. */
    const char *t = "ROUTINE New\nWHEN wifi seen \"x\"\nDO beep\n";
    LS_CHECK(rt_parse(t, strlen(t), &r, &err) && rt_svc_dry(&r));
    for (int i = 0; i < 400 && (rt_svc_dry_get(&d), d.running); i++) run(1);
    LS_CHECK(d.done && !d.count[RT_O_FIRED] && !d.heard_s[RT_S_WIFI] && d.needs == RT_N_WIFI);
}

LS_CASE(midnight_starts_a_new_file)
{
    clear();
    T.local_s = DAY0 + 3 * 86400 - 30; T.ms += 1000;
    run(120);
    rt_event_t b = { .kind = RT_EV_PAGE, .text = "after midnight" };
    rt_svc_event(&b);
    run(120);
    LS_CHECK(has("rt_tmp/card/routines/day/20241007.txt", "after midnight"));
    LS_CHECK(!has("rt_tmp/card/routines/day/20241006.txt", "after midnight"));
}

LS_CASE(console_makes_a_rule)
{
    clear();
    char *v[] = { "routine", "new", "ROUTINE Con | WHEN page contains 'zz' | DO notify 'yes'" };
    LS_CHECK(routine_console_command(3, v) == 0);
    rt_event_t b = { .kind = RT_EV_PAGE, .text = "a zz b" };
    rt_svc_event(&b); run(2);
    LS_EQ_STR(banner, "Con: yes");
    char *bad[] = { "routine", "new", "ROUTINE Con2 | WHEN page contains zz" };
    LS_CHECK(routine_console_command(3, bad) == 1);
    char *l[] = { "routine", "list" }, *g[] = { "routine", "log" }, *s[] = { "routine", "show", "Con" }, *p[] = { "routine", "place", "here2", "here", "500ft" };
    LS_CHECK(!routine_console_command(2, l) && !routine_console_command(2, g) && !routine_console_command(3, s) && !routine_console_command(5, p));
    char *dl[] = { "routine", "delete", "Con" };
    LS_CHECK(!routine_console_command(3, dl) && routine_console_command(3, dl));
}

LS_CASE(examples_read_back_and_match_their_files)
{
    static rt_routine_t r;
    static char out[RT_FILE_MAX], b[RT_FILE_MAX];
    rt_err_t err;
    for (int i = 0; i < rt_examples_count; i++) {
        const rt_example_t *x = &rt_examples[i];
        LS_CHECK(strlen(x->what) <= 31);        /* a picker row */
        char path[300];
        if (!rt_parse(x->text, strlen(x->text), &r, &err)) ls_fail(__FILE__, __LINE__, "%s line %d: %s", x->file, err.line, err.msg);
        out[rt_write(&r, out, sizeof(out))] = 0;
        LS_EQ_STR(out, x->text);
        snprintf(path, sizeof(path), RT_EXAMPLES_DIR "/%s", x->file);
        FILE *f = fopen(path, "rb");
        LS_CHECK(f != NULL);
        if (!f) continue;
        b[fread(b, 1, sizeof(b) - 1, f)] = 0;
        fclose(f);
        char *w = b;                            /* a Windows checkout may have CRLF */
        for (const char *c = b; *c; c++) if (*c != '\r') *w++ = *c;
        *w = 0;
        LS_EQ_STR(b, x->text);
    }
    LS_CHECK(rt_examples_count >= 8);
}


LS_CASE(mesh_nodes_come_back)
{
    static rt_feed_t f;
    rt_event_t ev;
    memset(&f, 0, sizeof(f));
    /* The first look: one heard an hour ago by the mesh's clock, one out of
       its file with no time. Old news, both. */
    LS_CHECK(!rt_feed_node(&f, 10000, 1, "Sam", 5000, &ev));
    LS_CHECK(!rt_feed_node(&f, 10000, 3, "Ann", 0, &ev));
    LS_CHECK(!rt_feed_node(&f, 15000, 1, "Sam", 5000, &ev));
    LS_CHECK(rt_feed_node(&f, 3610000, 3, "Ann", 9000, &ev) && ev.n == 3600 && !strcmp(ev.text, "Ann"));
    LS_CHECK(rt_feed_node(&f, 3615000, 3, "Ann", 9005, &ev) && ev.n == 5);
    /* The clock was set, so the mesh's time jumped: still just heard. */
    LS_CHECK(rt_feed_node(&f, 7215000, 1, "Sam", 1766000000, &ev) && ev.n == 7205);
    /* Somebody new, and more nodes than there is room for. */
    LS_CHECK(rt_feed_node(&f, 7220000, 5, "Bo", 1766000005, &ev) && ev.n == 7210);
    for (uint32_t i = 100; i < 200; i++) LS_CHECK(rt_feed_node(&f, 7230000 + i, i, "N", i, &ev));
}

LS_CASE(weather_radio_alerts)
{
    static rt_feed_t f;
    static same_alert_t a, b;
    rt_event_t ev;
    same_options_t o = { 0 };
    memset(&f, 0, sizeof(f));
    LS_CHECK(same_parse("ZCZC-WXR-TOR-012071+0030-0011200-KTBW/NWS-", &a));
    LS_CHECK(same_parse("ZCZC-WXR-SVR-012071+0030-0011230-KTBW/NWS-", &b));
    LS_CHECK(!rt_feed_alert(&f, &a, &o, &ev));          /* there before we looked */
    LS_CHECK(rt_feed_alert(&f, &b, &o, &ev) && ev.kind == RT_EV_ALERT && !strcmp(ev.text, "Severe thunderstorm warning"));
    b.ended = true;
    LS_CHECK(!rt_feed_alert(&f, &b, &o, &ev));          /* once */
    o.only_mine = true; o.fips[0] = 12021;
    LS_CHECK(!rt_feed_alert(&f, &a, &o, &ev));          /* another county */
    a.test = true; o.only_mine = false;
    snprintf(a.header, sizeof(a.header), "test");
    LS_CHECK(!rt_feed_alert(&f, &a, &o, &ev));
    /* An empty list first: the first alert ever is news. */
    memset(&f, 0, sizeof(f));
    LS_CHECK(!rt_feed_alert(&f, NULL, &o, &ev));
    LS_CHECK(rt_feed_alert(&f, &b, &o, &ev));
}

LS_CASE(one_weather_station_is_followed)
{
    static rt_feed_t f;
    static aprs_packet_t p[3];
    rt_event_t ev;
    int64_t t = 10000000000LL;
    memset(&f, 0, sizeof(f));
    memset(p, 0, sizeof(p));
    snprintf(p[0].call, sizeof(p[0].call), "FAR1"); p[0].position = true; p[0].lat = 41; p[0].lon = -80; p[0].pressure_valid = true; p[0].pressure_tenths_hpa = 10100; p[0].heard_us = t;
    snprintf(p[1].call, sizeof(p[1].call), "NEAR1"); p[1].position = true; p[1].lat = 40.01; p[1].lon = -80; p[1].pressure_valid = true; p[1].pressure_tenths_hpa = 10150; p[1].heard_us = t;
    snprintf(p[2].call, sizeof(p[2].call), "NONE"); p[2].position = true; p[2].lat = 40; p[2].lon = -80; p[2].heard_us = t;
    LS_CHECK(rt_feed_press(&f, p, 3, true, 40, -80, t, &ev) && ev.n == 10150 && !strcmp(ev.text, "NEAR1"));
    const uint32_t id = ev.id;
    LS_CHECK(!rt_feed_press(&f, p, 3, true, 40, -80, t, &ev));                  /* nothing new */
    p[0].lat = 40; p[0].heard_us = p[1].heard_us = t += 600000000; p[1].pressure_tenths_hpa = 10140;
    LS_CHECK(rt_feed_press(&f, p, 3, true, 40, -80, t, &ev) && ev.n == 10140 && ev.id == id);       /* stays with its station */
    t += 5500000000LL; p[0].heard_us = t;
    LS_CHECK(rt_feed_press(&f, p, 3, true, 40, -80, t, &ev) && ev.id != id && !strcmp(ev.text, "FAR1"));
    LS_CHECK(!rt_feed_press(&f, p, 0, false, 0, 0, t, &ev));
}

LS_CASE(user_apps_offer_report_and_are_asked)
{
    clear();
    keep("ROUTINE Tea\nWHEN app says timer/done\nDO app do lamp/off\nDO app do gone/x\n");
    rt_svc_said("timer", 2, "done The time is up", 19);
    rt_svc_said("timer", 3, "start Start it", 14);
    rt_svc_said("timer", 3, "start Start the countdown", 25);
    rt_svc_said("timer", 2, "../x bad", 8);
    rt_svc_said("timer", 9, "y z", 3);
    const rt_feed_t *f;
    rt_svc_lock(&f);
    LS_CHECK(f->offers == 2 && !strcmp(f->offer[0].word, "timer/done") && !f->offer[0].act);
    LS_CHECK(f->offer[1].act && !strcmp(f->offer[1].label, "Start the countdown"));
    rt_svc_unlock();
    app_asked[0] = 0;
    rt_svc_said("timer", 1, "done Tea is ready", 17);
    run(3);
    LS_EQ_STR(app_asked, "gone:x");
    LS_EQ_STR(last()->why, "Tea is ready");
    LS_CHECK(last()->outcome == RT_O_FAILED && strstr(last()->note, "gone is not running") != NULL);
}

static bool why_not(int slot, const char *want)
{
    static const rt_feed_t *f;
    char w[128];
    rt_engine_t *e = rt_svc_lock(&f);
    const bool deaf = rt_svc_why(e, slot, w, sizeof(w));
    rt_svc_unlock();
    LS_EQ_STR(w, want);
    return deaf;
}
static void needs(const char *text, const char *want)
{
    static rt_routine_t r;
    rt_err_t err;
    char w[128];
    LS_CHECK(rt_parse(text, strlen(text), &r, &err));
    rt_needs_text(&r, w, sizeof(w));
    LS_EQ_STR(w, want);
}
LS_CASE(a_ready_rule_says_what_it_has_to_hear)
{
    needs("ROUTINE A\nWHEN time at 22:00\nDO beep\n", "");
    needs("ROUTINE A\nWHEN page contains \"FIRE\"\nDO beep\n", "Needs FM on a pager channel");
    needs("ROUTINE A\nWHEN aircraft within 3mi\nDO beep\n", "Needs GPS and ADS-B open");
    needs("ROUTINE A\nWHEN aircraft within 3mi of lake\nDO beep\n", "Needs ADS-B open");
    needs("ROUTINE A\nWHEN gps exit home\nIF not ble near \"Keys\"\nDO beep\n", "Needs Bluetooth and GPS");
    needs("ROUTINE A\nWHEN detect tracker drone for 10m moving\nDO beep\n", "Needs Bluetooth, Wi-Fi and GPS");
}
LS_CASE(a_quiet_rule_says_why)
{
    clear();
    const int air = keep("ROUTINE Plane\nWHEN aircraft within 3mi\nDO beep\n");
    const int page = keep("ROUTINE Page\nWHEN page contains \"zz\"\nIF battery above 50%\nDO beep\nCOOLDOWN 5m\n");
    const int off = keep("ROUTINE Off\nWHEN boot\nDO beep\nENABLED no\n");
    deaf_to = RT_N_AIR;
    LS_CHECK(why_not(air, "Aircraft rules need ADS-B open"));
    deaf_to = 0;
    LS_CHECK(!why_not(air, "now: ADS-B isn't running") && !why_not(page, "") && !why_not(off, "it is switched off"));
    rt_svc_event(&(rt_event_t){ .kind = RT_EV_BATT, .n = 20 });
    rt_svc_event(&(rt_event_t){ .kind = RT_EV_PAGE, .text = "zz one" });
    run(3);
    why_not(page, "IF battery above 50%: battery is 20%");
    rt_svc_event(&(rt_event_t){ .kind = RT_EV_BATT, .n = 80 });
    rt_svc_event(&(rt_event_t){ .kind = RT_EV_PAGE, .text = "zz two" });
    run(3);
    why_not(page, "");                      /* it ran */
    rt_svc_event(&(rt_event_t){ .kind = RT_EV_PAGE, .text = "zz three" });
    run(3);
    const rt_feed_t *f;
    rt_engine_t *e = rt_svc_lock(&f);
    char w[128];
    rt_svc_why(e, page, w, sizeof(w));
    rt_svc_unlock();
    LS_CHECK(!strncmp(w, "rests 4:5", 9));
    char *argv[] = { "routine", "log" }, *list[] = { "routine", "list" };
    LS_CHECK(!routine_console_command(2, argv) && !routine_console_command(2, list));
    rt_svc_power(false);
    why_not(page, "routines are off");
    rt_svc_power(true);
}
