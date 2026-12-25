/* LS_TEST_SOURCES: lap_heard's records (experiments/exp_heard.c) over the real
   decoders and the coded transmitters of tools/lssim_exp_air.c. What an app is
   told must be what the experiment's own page shows. */
#include "ls_test.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_timer.h"
#include "experiments/exp_heard.h"
#include "experiments/exp_views.h"
#include "experiments/rs41_store.h"
#include "ls_experiments.h"
#include "ls_gps.h"
#include "ls_location.h"

bool settings_get_home(float *lat, float *lon) { (void)lat; (void)lon; return false; }
void ls_gps_get(ls_gps_state_t *out) { memset(out, 0, sizeof(*out)); }
ls_loc_src_t ls_location_here(double *lat, double *lon) { *lat = 28.5435; *lon = -81.3872; return LS_LOC_SRC_LIVE; }

static lap_heard_t H[LAP_HEARD_MAX];

static void set_up(void)
{
    static bool set;
    if (!set) { ls_exp_register_builtin(); putenv("LSSIM_AIR=1"); set = true; }
}
/* Asked for the way an app does it, then heard for so many seconds. */
static int listen(int what, int seconds)
{
    set_up();
    LS_CHECK(exp_heard_api.start(what));
    ls_exp_service();
    const ls_experiment_t *e = ls_exp_running();
    LS_CHECK_MSG(e != NULL, "kind %d does not run", what);
    bool busy = true;
    char said[48];
    LS_EQ_INT(exp_heard_api.state(0, &busy, said, sizeof(said)), what);
    LS_CHECK(!busy && said[0]);
    for (int k = 0; e && k < seconds * 100 && ls_exp_running() == e; k++) { ls_shim_time_advance(10000); e->poll(); }
    const int n = exp_heard_api.list(what, H, LAP_HEARD_MAX, sizeof(H[0]));
    LS_CHECK_MSG(n > 0, "kind %d: %d records", what, n);
    for (int i = 0; i < n; i++) {
        LS_EQ_INT(H[i].what, what);
        LS_CHECK(H[i].id[0] != 0);
        /* A pager channel with a carrier and no pages on it is worth knowing. */
        LS_CHECK_MSG(H[i].count > 0 || what == LAP_HEAR_SIGNALS || (what == LAP_HEAR_PAGERS && !strcmp(H[i].name, "carrier")), "%s %s: no message", H[i].name, H[i].id);
        LS_CHECK_MSG(H[i].age_ms <= (uint32_t)seconds * 1000, "%s is %lu ms old", H[i].id, (unsigned long)H[i].age_ms);
        LS_CHECK(!(H[i].has & LAP_HEARD_LEVEL) || (H[i].level_dbm < 0 && H[i].level_dbm > -150));
        for (int k = 0; k < i; k++) LS_CHECK_MSG(strcmp(H[i].id, H[k].id), "two records are %s", H[i].id);
    }
    return n;
}
static void done(void) { exp_heard_api.stop(); ls_exp_service(); }

LS_CASE(a_collar_s_battery_is_the_share_it_sent)
{
    static const int UP_TO[5] = { 10, 25, 50, 75, 100 }, FROM[5] = { 0, 11, 26, 51, 76 };
    static exp_dog_t d[EXP_DOGS];
    const int n = listen(LAP_HEAR_COLLARS, 120);
    LS_EQ_INT(exp_dogs(d, EXP_DOGS), n);
    for (int i = 0; i < n; i++) {
        LS_CHECK(H[i].has & LAP_HEARD_PLACE);
        LS_CHECK(H[i].lat == d[i].lat && H[i].lon == d[i].lon);
        LS_CHECK(d[i].battery < 5 && H[i].battery >= FROM[d[i].battery] && H[i].battery <= UP_TO[d[i].battery]);
        LS_EQ_UINT(H[i].hz, 169412500u + 12500u * d[i].ch);
    }
    done();
}

LS_CASE(a_z_wave_node_is_on_the_channel_it_was_heard_on)
{
    static exp_net_t v;
    const int n = listen(LAP_HEAR_ZWAVE, 120);
    exp_zwave_net(&v);
    LS_EQ_INT(v.n, n);
    for (int i = 0; i < n; i++) {
        const uint32_t hz = (uint32_t)lround(atof(v.slot[v.node[i].slot]) * 1e6);
        LS_CHECK_MSG(H[i].hz == hz, "%s: %lu, heard on %lu", H[i].id, (unsigned long)H[i].hz, (unsigned long)hz);
    }
    done();
}

LS_CASE(a_lora_sender_has_the_name_and_number_its_page_shows)
{
    static exp_net_t v;
    const int n = listen(LAP_HEAR_LORA, 120);
    exp_loramon_net(&v);
    for (int i = 0; i < n; i++) {
        char id[12];
        snprintf(id, sizeof(id), v.node[i].kind == 2 ? "%02lX" : "%08lX", (unsigned long)v.node[i].id);
        LS_CHECK_MSG(!strcmp(H[i].id, id), "%s, the page says %s", H[i].id, id);
        LS_CHECK(!strcmp(H[i].name, v.node[i].name));
    }
    done();
}

LS_CASE(an_aircraft_s_figures_come_in_metric)
{
    static exp_uat_plane_t p[EXP_UAT_MAX];
    const int n = listen(LAP_HEAR_UAT, 30);
    LS_EQ_INT(exp_uat_planes(p, EXP_UAT_MAX), n);
    for (int i = 0; i < n; i++) {
        LS_CHECK((H[i].has & LAP_HEARD_ALT) && fabsf(H[i].alt_m / 0.3048f - (float)p[i].alt_ft) < 1);
        if (H[i].has & LAP_HEARD_SPEED) LS_CHECK(fabsf(H[i].speed_mps * 2.23694f - p[i].mph) < 0.1f);
    }
    done();
}

LS_CASE(a_tyre_nobody_marked_and_what_a_page_said_stay_on_the_board)
{
    static exp_lr_dev_t d[EXP_LR_DEVS];
    int n = listen(LAP_HEAR_SENSORS, 60);
    const int all = exp_lr_devs(d, EXP_LR_DEVS);
    int tyres = 0;
    for (int i = 0; i < all; i++) {
        if (d[i].cls != EXP_LR_TYRE || d[i].owned) continue;
        tyres++;
        for (int k = 0; k < n; k++) LS_CHECK_MSG(strcmp(H[k].id, d[i].id), "tyre %s is handed out", d[i].id);
    }
    LS_CHECK(tyres > 0 && n == all - tyres);
    done();

    static exp_pgr_view_t v;
    n = listen(LAP_HEAR_PAGERS, 240);
    exp_pgr_view(&v);
    for (int i = 0; i < n; i++) for (int k = 0; k < v.n_pages; k++)
        if (v.page[k].text[0]) LS_CHECK(!strstr(H[i].text, v.page[k].text));
    done();
}

LS_CASE(the_two_kinds_of_balloon_are_kept_apart)
{
    rs41_store_clear();
    ls_shim_time_advance(1000000);
    const int64_t now = esp_timer_get_time();
    rs41_report_t r = { .status = true, .position = true, .serial = "V2140877", .frame = 10, .sats = 11, .climb = 5,
                        .lat = 28.6955, .lon = -81.2583, .alt = 4100, .kind = RS41_KIND_RS41, .hz = 404200000u };
    rs41_store_put(&r, now);
    r.kind = RS41_KIND_DFM; r.hz = 402870000u; r.climb = NAN; r.have_temp = true; r.temp_c = -31;
    snprintf(r.serial, sizeof(r.serial), "%s", "19043121");
    rs41_store_put(&r, now);
    LS_EQ_INT(exp_heard_api.list(LAP_HEAR_SONDES, H, 8, sizeof(H[0])), 1);
    LS_CHECK(!strcmp(H[0].id, "V2140877") && !strcmp(H[0].name, "RS41") && H[0].hz == 404200000u && H[0].count == 1);
    LS_CHECK((H[0].has & (LAP_HEARD_PLACE | LAP_HEARD_ALT | LAP_HEARD_CLIMB)) == (LAP_HEARD_PLACE | LAP_HEARD_ALT | LAP_HEARD_CLIMB));
    LS_CHECK(!(H[0].has & LAP_HEARD_TEMP) && H[0].temp_c == 0);
    LS_EQ_INT(exp_heard_api.list(LAP_HEAR_SONDES_DFM, H, 8, sizeof(H[0])), 1);
    LS_CHECK(!strcmp(H[0].id, "19043121") && (H[0].has & LAP_HEARD_TEMP) && H[0].temp_c == -31);
    LS_CHECK(!(H[0].has & LAP_HEARD_CLIMB) && H[0].climb_mps == 0);        /* not sent: never a NAN */
    rs41_store_clear();
}

LS_CASE(answers_on_1090_and_a_sweep_are_kinds_too)
{
    static exp_av_view_t a;
    int n = listen(LAP_HEAR_MODES, 60);
    exp_av_view(&a);
    LS_EQ_INT(a.n, n);
    for (int i = 0; i < n; i++) {
        char id[8];
        snprintf(id, sizeof(id), "%06lX", (unsigned long)a.plane[i].icao);
        LS_CHECK(!strcmp(H[i].id, id) && !(H[i].has & LAP_HEARD_PLACE) && H[i].count == a.plane[i].count);
    }
    done();

    static exp_sv_view_t s;
    n = listen(LAP_HEAR_SIGNALS, 60);
    exp_sv_view(&s);
    LS_EQ_INT(s.n_top, n);
    for (int i = 0; i < n; i++) LS_CHECK(H[i].hz == s.top[i].hz && H[i].level_dbm == s.top[i].dbm);
    done();
}

LS_CASE(a_p25_channel_comes_with_its_nac_and_a_quiet_one_not_at_all)
{
    static exp_p25_ch_t c[EXP_P25_MAX];
    FILE *f = fopen(PROFILE_PATH, "wb");
    LS_CHECK(f != NULL);
    if (!f) return;
    fputs("name=Test\ncontrol=851012500\ncontrol=852687500\ncontrol=853937500\n", f);
    fclose(f);
    const int n = listen(LAP_HEAR_P25, 120), all = exp_p25_channels(c, EXP_P25_MAX);
    int heard = 0;
    for (int i = 0; i < all; i++) {
        if (!c[i].frames) continue;
        char nac[16];
        snprintf(nac, sizeof(nac), "NAC %03X,", c[i].nac[0]);
        LS_CHECK(heard < n);
        LS_CHECK_MSG(H[heard].hz == c[i].hz && H[heard].count == c[i].frames && !strncmp(H[heard].text, nac, strlen(nac)),
                     "%lu: %s, the page says %s", (unsigned long)H[heard].hz, H[heard].text, nac);
        heard++;
    }
    LS_CHECK(heard == n && all > n);
    done();
    remove(PROFILE_PATH);
}

LS_CASE(an_experiment_apps_do_not_have_is_the_owner_s)
{
    bool busy;
    set_up();
    ls_exp_start(ls_exp_find("radar"));
    ls_exp_service();
    LS_EQ_INT(exp_heard_api.state(0, &busy, NULL, 0), -1);
    LS_CHECK(!exp_heard_api.start(0) && !exp_heard_api.start(LAP_HEAR_KINDS));
    LS_CHECK(ls_exp_running() != NULL);
    done();
    LS_EQ_INT(exp_heard_api.state(0, &busy, NULL, 0), 0);
}
