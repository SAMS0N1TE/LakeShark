/* ROUTINES in the simulator: the real service, on a day played into it here.
   LSSIM_ROUTINES=empty shows a board nobody has set up, =new one that has
   rules and has never been switched on. */
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#ifdef _WIN32
#include <direct.h>
#define mkdir(p, m) _mkdir(p)
#endif

#include "ls_notify.h"
#include "rt_port.h"
#include "rt_svc.h"

#define DAY0 (20445LL * 86400)
static rt_now_t T = { 1000, DAY0 + 6 * 3600 };
static bool in_tick;
static double here_lat = 40.7128, here_lon = -74.0060;

static void tick(void);
void rt_port_lock(void) { tick(); }
void rt_port_unlock(void) {}
/* The service's own task, run from whoever asks the time. */
static void tick(void)
{
    if (!in_tick) { in_tick = true; for (int i = 0; i < 4; i++) rt_svc_tick(); in_tick = false; }
}
rt_now_t rt_port_now(void) { tick(); return T; }
bool rt_port_card(void) { return true; }
void rt_port_files(bool card, void (*fn)(void *), void *ctx) { (void)card; fn(ctx); }
void rt_port_start(void) {}
int  rt_port_p25(const char *name, bool ask, char *why, size_t cap) { (void)name; (void)ask; (void)why; (void)cap; return 1; }
void rt_port_sweep(int cats, bool on) { (void)cats; (void)on; }
bool rt_port_app(const char *id) { (void)id; return true; }
void rt_port_home(void) {}
void rt_port_sound(bool r, bool v) { (void)r; (void)v; }
void rt_port_trouble(unsigned needs, char *out, size_t cap) { snprintf(out, cap, "%s", needs & RT_N_AIR ? "Aircraft rules need ADS-B open" : ""); }
bool rt_port_fix(double *lat, double *lon) { *lat = here_lat; *lon = here_lon; return true; }
bool rt_port_imperial(void) { return true; }
bool rt_port_h12(void) { return !getenv("LSSIM_24H"); }
bool rt_port_app_do(const char *app, const char *word) { (void)word; return !strcmp(app, "timer"); }

int p25_program_card_profile(int i, char *name, size_t nc, char *sys, size_t sc)
{
    static const char *const P[3][2] = { { "p25_profile.txt", "" }, { "p25_profile_county.txt", "County" }, { "p25_profile_home.txt", "Home" } };
    if (i >= 0 && i < 3) { snprintf(name, nc, "%s", P[i][0]); snprintf(sys, sc, "%s", P[i][1]); }
    return 3;
}

static uint8_t s_listen;                    /* what is on, told once a second as on the board */
static void step(int s)
{
    for (; s > 0; s--) { in_tick = true; if (s_listen) rt_svc_event(&(rt_event_t){ .kind = RT_EV_LISTEN, .cats = s_listen }); rt_svc_ui(); rt_svc_tick(); in_tick = false; T.ms += 1000; T.local_s++; }
}
static void empty(const char *dir)
{
    char p[300];
    DIR *d = opendir(dir);
    struct dirent *en;
    if (!d) { mkdir(dir, 0777); return; }
    while ((en = readdir(d)) != NULL) { snprintf(p, sizeof(p), "%s/%.200s", dir, en->d_name); unlink(p); }
    closedir(d);
}
static void put(const char *name, const char *text)
{
    char p[100];
    snprintf(p, sizeof(p), "rt_sim/routines/%s", name);
    FILE *f = fopen(p, "wb");
    if (f) { fputs(text, f); fclose(f); }
}
static void ev(rt_event_t e) { rt_svc_event(&e); }

void lssim_routines_seed(const char *mode)
{
    const char *const dirs[] = { "rt_sim", "rt_sim/routines", "rt_sim/routines/day", "rt_sim/routines/logs", "rt_sim/board" };
    for (int i = 0; i < 5; i++) empty(dirs[i]);
    if (!mode) mode = "";
    if (strcmp(mode, "empty")) {
        for (int i = 0; i < rt_examples_count; i++) if (i < 6 || i == 8 || i == 9 || i == 11 || i == 12) put(rt_examples[i].file, rt_examples[i].text);
        put("office.lsr", "ROUTINE At the office\nWHEN gps enter office\nIF not wifi joined \"HOMENET\"\nIF battery above 30%\nDO p25 profile p25_profile_county.txt\n"
                          "DO notify \"County profile is on\"\nELSE\nDO beep\nON EXIT\nDO home\nCOOLDOWN 1h\nRADIO ask\n");
        put("scan.lsr", "ROUTINE Night scan\nWHEN time at 25:00\nDO beep\n");
        put("places.txt", "home 40.6782 -73.9442 0.5mi\noffice 40.7128 -74.0060 800ft\ndowntown 40.7580 -73.9855 1mi\n");
    }
    rt_svc_start();
    step(2);
    if (*mode) return;
    rt_svc_power(true);
    static const uint8_t TAG[31] = { 30, 0xff, 0x4c, 0, 0x12, 0x19 }, TAG_AT[6] = { 9, 8, 7, 6, 5, 0xC4 };
    static const uint8_t KEYS[] = { 2, 1, 6, 8, 9, 'M', 'y', ' ', 'K', 'e', 'y', 's' }, KEYS_AT[6] = { 1, 1, 1, 1, 1, 0xC1 };
    static const uint8_t AXON[] = { 2, 1, 6 }, AXON_AT[6] = { 3, 2, 1, 0xDF, 0x25, 0x00 };
    static const uint8_t AP[6] = { 0x10, 0x20, 0x30, 1, 2, 3 }, AP2[6] = { 0x10, 0x20, 0x31, 1, 2, 9 };
    ev((rt_event_t){ .kind = RT_EV_BOOT });
    ev((rt_event_t){ .kind = RT_EV_LINK, .on = true, .text = "HomeNet" });
    ev((rt_event_t){ .kind = RT_EV_CARD, .on = true });
    rt_svc_said("timer", 2, "done The timer is up", 20);
    rt_svc_said("timer", 2, "started The timer was started", 29);
    rt_svc_said("timer", 3, "start Start the timer", 21);
    rt_svc_said("timer", 3, "stop Stop the timer", 19);
    /* 6:00 at home, 8:30 on the road, 9:00 in the office. */
    for (int m = 0; m < 7 * 60 + 12; m++) {
        const bool home = m < 150, road = m >= 150 && m < 180, office = m >= 180;
        s_listen = (uint8_t)(1 << RT_S_BLE | 1 << RT_S_RID | (m < 300 ? 1 << RT_S_WIFI : 0));
        for (int k = 0; k < 2; k++) {
            if ((home && (m < 60 || m > 66)) || m > 400) rt_svc_advert(KEYS_AT, 1, -58, KEYS, sizeof(KEYS), T.ms);
            if (home) { rt_svc_ap(AP, "HomeNet", -52); rt_svc_ap(AP2, "Neighbour 5G", -77); }
            if (road || (office && m < 200)) rt_svc_advert(TAG_AT, 1, -64, TAG, 31, T.ms);
            if ((m > 215 && m < 219) || (m > 221 && m < 224) || (m > 300 && m < 303) || m > 429) rt_svc_advert(AXON_AT, 0, -71, AXON, sizeof(AXON), T.ms);
            step(3);
        }
        /* A weather station on APRS each 10 min: steady, then falling from 11:00.
           Sam's node is heard in the morning and again at 11:20. */
        if (m % 10 == 0) ev((rt_event_t){ .kind = RT_EV_PRESS, .id = 5, .n = 10162 - (m > 300 ? (m - 300) / 4 : 0), .text = "KX1ABC" });
        if (m % 5 == 0) {
            rt_svc_node(11, "Ridge repeater", 100000u + (uint32_t)m);
            rt_svc_node(13, "Sam", 100000u + (uint32_t)(m < 40 || m >= 320 ? m : 40));
            rt_svc_node(15, "Base camp", 100000u + (uint32_t)(m / 60 * 60));
        }
        if (m == 150) ev((rt_event_t){ .kind = RT_EV_LINK });
        const double f = home ? 0 : road ? (m - 150) / 30.0 : 1;
        here_lat = 40.6782 + (40.7128 - 40.6782) * f; here_lon = -73.9442 + (-74.0060 + 73.9442) * f;
        for (int k = 0; k < 3; k++) { ev((rt_event_t){ .kind = RT_EV_FIX, .lat = here_lat, .lon = here_lon, .kmh = road ? 38 : 0 }); step(2); }
        ev((rt_event_t){ .kind = RT_EV_BATT, .n = home ? 80 + m / 10 : 95 - (m - 150) / 4, .on = home });
        step(48);
    }
    ls_notify_clear();          /* the pages are the subject, not the last banner */
}
