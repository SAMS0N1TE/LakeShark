/* LS_TEST_SOURCES: every built-in experiment, its decoder and the views its
   page reads, over tools/lssim_exp_air.c: transmitters coded the way the real
   ones are, heard for minutes of radio time. What a page would show must be
   what was sent. */
#include "ls_test.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_timer.h"
#include "experiments/exp_views.h"
#include "ls_experiments.h"
#include "ls_geo.h"
#include "ls_location.h"
#include "ls_gps.h"

bool settings_get_home(float *lat, float *lon) { (void)lat; (void)lon; return false; }
void ls_gps_get(ls_gps_state_t *out) { memset(out, 0, sizeof(*out)); }

#define HERE_LAT 40.9084
#define HERE_LON -73.7654
ls_loc_src_t ls_location_here(double *lat, double *lon) { *lat = HERE_LAT; *lon = HERE_LON; return LS_LOC_SRC_LIVE; }

static const ls_experiment_t *listen(const char *id, int seconds)
{
    static bool set;
    if (!set) { ls_exp_register_builtin(); putenv("LSSIM_AIR=1"); set = true; }
    const ls_experiment_t *e = ls_exp_find(id);
    LS_CHECK_MSG(e != NULL, "no %s", id);
    if (!e) return NULL;
    ls_exp_start(e);
    ls_exp_service();
    LS_CHECK_MSG(ls_exp_running() == e, "%s does not run", id);
    for (int k = 0; k < seconds * 100 && ls_exp_running() == e; k++) { ls_shim_time_advance(10000); e->poll(); }
    return e;
}
static void done(void) { ls_exp_stop(); ls_exp_service(); }
static double away(double lat, double lon) { double b, m; ls_geo_bearing_range(HERE_LAT, HERE_LON, lat, lon, &b, &m); return m; }

LS_CASE(three_collars_are_placed_in_the_field_they_are_in)
{
    static exp_dog_t d[EXP_DOGS];
    static exp_dogs_view_t v;
    if (!listen("atemos", 300)) return;
    const int n = exp_dogs(d, EXP_DOGS);
    exp_dogs_view(&v);
    LS_EQ_INT(n, 3);
    for (int i = 0; i < n; i++) {
        LS_CHECK(d[i].placed && d[i].n > 0);
        LS_CHECK_MSG(away(d[i].lat, d[i].lon) < 2500, "collar %02X is %.0f m off", d[i].addr, away(d[i].lat, d[i].lon));
        for (int k = 0; k < d[i].n; k++) LS_CHECK(away(d[i].track[k].lat, d[i].track[k].lon) < 2500);
    }
    LS_EQ_UINT(v.rate.total, d[0].count + d[1].count + d[2].count);
    done();
}

LS_CASE(uat_aircraft_get_a_row_and_a_track_each)
{
    static exp_uat_plane_t p[EXP_UAT_MAX];
    static exp_uat_view_t v;
    if (!listen("uat", 120)) return;
    exp_uat_view(&v);
    const int n = exp_uat_planes(p, EXP_UAT_MAX);
    LS_EQ_INT(n, 4); LS_EQ_UINT(v.met, 4);
    LS_CHECK_MSG(v.valid[1] > 100 && v.bad > 0 && v.corrected > 0, "%lu good, %lu bad, %lu mended", (unsigned long)v.valid[1], (unsigned long)v.bad, (unsigned long)v.corrected);
    unsigned named = 0, frames = 0;
    for (int i = 0; i < n; i++) {
        frames += p[i].count;
        LS_CHECK(p[i].placed && p[i].has_alt && p[i].has_speed && p[i].n > 5);
        LS_CHECK(away(p[i].lat, p[i].lon) < 120000);
        if (p[i].call[0]) named++;
        if (!strcmp(p[i].call, "N345KT")) { LS_CHECK(p[i].address == 0xA3F102 && p[i].alt_ft == 3500 && fabsf(p[i].mph - 118) < 4); }
        if (!strcmp(p[i].call, "N142LS")) LS_CHECK_MSG(p[i].has_climb && abs(p[i].fpm + 450) < 70, "climbs %d", p[i].fpm);
        /* The course is where the track goes. */
        double b, m;
        const int a = p[i].n - 2, z = p[i].n - 1;
        ls_geo_bearing_range(p[i].track[a].lat, p[i].track[a].lon, p[i].track[z].lat, p[i].track[z].lon, &b, &m);
        LS_CHECK_MSG(fabs(remainder(b - p[i].course, 360)) < 25, "%s flies %.0f, says %.0f", p[i].call, b, (double)p[i].course);
    }
    LS_EQ_UINT(named, 3); LS_EQ_UINT(frames, v.valid[0] + v.valid[1]);
    done();
}

LS_CASE(mode_s_answers_name_the_aircraft_and_the_rest_do_not)
{
    static exp_av_view_t v;
    exp_av_band(1090);
    if (!listen("aviation", 120)) return;
    exp_av_view(&v);
    LS_EQ_INT(v.band, 1090);
    LS_CHECK_MSG(v.n >= 4 && v.n <= 7, "%d aircraft", v.n);
    for (int i = 0; i < v.n; i++) LS_CHECK(v.plane[i].icao >= 0x40621D && v.plane[i].icao <= 0xC07AE1 && v.plane[i].count);
    LS_CHECK(v.minute[8 + 17] && v.minute[8 + 11]);
    float seconds = 0, sum = 0;
    for (int i = 0; i < 60; i++) seconds += v.second[i];
    for (int i = 0; i < EXP_AV_CLASSES; i++) sum += (float)v.minute[i];
    LS_CHECK_MSG(fabsf(seconds - sum) < 1, "%.0f against %.0f", (double)seconds, (double)sum);
    exp_av_band(1030);
    ls_exp_service();
    listen("aviation", 60);
    exp_av_view(&v);
    LS_CHECK(v.band == 1030 && v.minute[1] + v.minute[2] + v.minute[3] > 20 && !v.minute[8 + 17]);
    done();
}

LS_CASE(lora_senders_are_told_apart_and_their_air_is_added_up)
{
    static exp_net_t v;
    if (!listen("loramon", 900)) return;
    exp_loramon_net(&v);
    LS_CHECK_MSG(v.frames > 60, "%lu heard", (unsigned long)v.frames);
    LS_CHECK(v.n >= 4 && v.n_log == EXP_NET_LOG);
    unsigned named = 0;
    uint32_t air = 0, sum = 0;
    for (int i = 0; i < v.n; i++) { named += v.node[i].name[0] != 0; air += v.node[i].air_ms; if (!strcmp(v.node[i].name, "Truck 7")) LS_EQ_UINT(v.node[i].id, 0x3C40FF12); }
    for (int i = 0; i < 4; i++) sum += v.slot_ms[i];
    LS_EQ_UINT(named, 4); LS_CHECK(air > 0 && air <= sum);
    for (int i = 1; i < v.n_log; i++) LS_CHECK(v.log[i].us <= v.log[i - 1].us);
    LS_EQ_UINT(v.rate.total, v.frames);
    done();
}

LS_CASE(z_wave_homes_keep_their_nodes_and_spoilt_frames_name_nobody)
{
    static exp_net_t v;
    if (!listen("zwave", 600)) return;
    exp_zwave_net(&v);
    LS_EQ_INT(v.n, 6); LS_CHECK(v.bad > 0);
    uint32_t of_nodes = 0;
    for (int i = 0; i < v.n; i++) { LS_CHECK(v.node[i].network == 0xD6A1504F || v.node[i].network == 0xC10B33E8); of_nodes += v.node[i].count; }
    LS_EQ_UINT(of_nodes + v.bad, v.frames);
    done();
}

LS_CASE(wisun_counts_kinds_of_frame)
{
    static exp_net_t v;
    if (!listen("wisun", 300)) return;
    exp_wisun_net(&v);
    LS_CHECK(v.frames > 20 && v.types[1] > v.types[2] && v.types[0]);
    done();
}

LS_CASE(the_radar_follows_what_walks_and_the_offset_reads_the_clock)
{
    static exp_rad_view_t v;
    if (!listen("radar", 40)) return;
    exp_rad_view(&v, false);
    LS_CHECK(v.running && v.locked && v.role == 2 && v.n_wf == EXP_RAD_ROWS && v.n_hist > 100);
    int in = 0, out = 0, top = 0;
    for (int i = 0; i < v.n_hist; i++) { in += v.speed[i] > 40; out += v.speed[i] < -40; if (abs(v.speed[i]) > top) top = abs(v.speed[i]); }
    /* A walk of 1.4 m/s, and an arm whose 2.6 smears as it turns about. */
    LS_CHECK_MSG(in > 15 && out > 15 && top > 100 && top < 400, "%d in, %d out, top %d cm/s", in, out, top);
    done();
    if (!listen("offset", 30)) return;
    exp_rad_view(&v, true);
    LS_CHECK(v.mean_ready && v.n_ppm > 60);
    LS_CHECK_MSG(fabsf(v.mean + 2.6f) < 0.03f, "mean %.3f ppm", (double)v.mean);
    exp_rad_view(&v, false);
    LS_CHECK(!v.started);              /* the other page does not show this one's */
    done();
}

/* The one page that writes to a file somebody made by hand. */
static void put_file(const char *text) { FILE *f = fopen(PROFILE_PATH, "wb"); LS_CHECK(f != NULL); if (f) { fputs(text, f); fclose(f); } }
static const char *file_now(void)
{
    static char t[4096];
    FILE *f = fopen(PROFILE_PATH, "rb");
    size_t n = f ? fread(t, 1, sizeof(t) - 1, f) : 0;
    if (f) fclose(f);
    t[n] = 0;
    return t;
}
LS_CASE(a_found_site_is_added_to_the_p25_profile_and_nothing_else_in_it_changes)
{
    char said[80];
    remove(PROFILE_PATH);
    LS_CHECK(!exp_p25_add(851012500u, 0x293, said, sizeof(said)));
    LS_CHECK(strstr(said, "No P25 profile") != NULL);
    LS_CHECK(!file_now()[0]);                       /* and none is made up */

    put_file("name=County\ncontrol=851012500\n# mine\ntalkgroup=1,Fire");
    LS_CHECK(!exp_p25_add(851012500u, 0x293, said, sizeof(said)));
    LS_CHECK(strstr(said, "already") != NULL);
    LS_CHECK(!strcmp(file_now(), "name=County\ncontrol=851012500\n# mine\ntalkgroup=1,Fire"));

    LS_CHECK(exp_p25_add(852687500u, 0x29A, said, sizeof(said)));
    LS_CHECK_MSG(!strcmp(file_now(), "name=County\ncontrol=851012500\n# mine\ntalkgroup=1,Fire\n# NAC 29A, heard by P25 SITE FINDER\ncontrol=852687500\n"),
                 "%s", file_now());

    /* The P25 app reads sixteen. */
    char text[600] = "";
    for (int i = 0; i < 16; i++) snprintf(text + strlen(text), sizeof(text) - strlen(text), "control=%lu\n", 860000000ul + 12500ul * (unsigned)i);
    put_file(text);
    LS_CHECK(!exp_p25_add(852687500u, 0x29A, said, sizeof(said)));
    LS_CHECK(strstr(said, "full") != NULL);
    LS_CHECK(!strcmp(file_now(), text));
    remove(PROFILE_PATH);
}
