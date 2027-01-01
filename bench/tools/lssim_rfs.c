/* LSSIM_RFS=1: an RF SURVEY walked through the real runtime before the
   first frame, on the SIM source along the simulated lawnmower walk, so
   RF SURVEY and MAP have heat to draw; and three FOX HUNT bearings taken
   along that walk toward the pretend fox, so FOX HUNT and MAP have a fix.
   LSSIM_RFS=live leaves the survey running for the screen's own frames;
   LSSIM_RFS=two walks an earlier, shorter one first from another start, so
   there are two on the card to compare. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_timer.h"
#include "ls_bearing.h"
#include "ls_fox_run.h"
#include "ls_rfs_run.h"
#include "ls_rfsim.h"

/* Where the pretend walks begin: LSSIM_GPS_AT, else on the MAP fixture. */
static void start_at(double *lat, double *lon)
{
    const char *at = getenv("LSSIM_GPS_AT");
    if (at && sscanf(at, "%lf,%lf", lat, lon) == 2) return;
    *lat = 40.9021; *lon = -73.7614;
}

/* LSSIM_FOX=<degrees a second>: the board turns on the spot (the compass
   feed ls_bearing_live has for this), beside the pretend fox's walk. With
   -A 80 -f 250 the screen files one real circle of levels, frame by frame. */
static void fox_turn(void)
{
    const char *t = getenv("LSSIM_FOX");
    if (!t) return;
    char *a[] = { "brg", "turn", (char *)t, "600", getenv("LSSIM_FOX_FROM") ? getenv("LSSIM_FOX_FROM") : "0" };
    ls_brg_command(5, a);
    double la, lo;
    start_at(&la, &lo);
    if (ls_rfsim_mode() == LS_RFSIM_OFF) ls_rfsim_here(la, lo);
}

/* The survey's worker, which on the board is the field I/O task. */
void lssim_rfs_tick(void) { if (ls_rfs_running() || ls_rfs_busy()) ls_rfs_step(); }

void lssim_rfs_seed(void)
{
    const char *e = getenv("LSSIM_RFS");
    if (!e) { fox_turn(); return; }
    if (!strcmp(e, "files")) { ls_rfs_files_refresh(); ls_rfs_step(); return; }     /* only the saved walks */
    if (!strcmp(e, "rtl")) {
        ls_rfs_settings_t settings;
        ls_rfs_settings_default(&settings);
        settings.src = LS_RFS_SRC_RTL;
        if (ls_rfs_start(&settings)) ls_rfs_step();
        return;
    }
    double lat0, lon0;
    start_at(&lat0, &lon0);
    ls_rfsim_walk(lat0, lon0, 90, 1.6f);
    ls_rfs_settings_t s;
    ls_rfs_settings_default(&s);
    s.src = LS_RFS_SRC_SIM;
    s.step_m = 8; s.cell_m = 25;
    ls_rfs_preset(0, &s.plan);
    if (!strcmp(e, "two")) {
        ls_rfsim_walk(lat0 + 0.0007, lon0 + 0.0006, 90, 1.6f);
        if (ls_rfs_start(&s)) { for (int i = 0; i < 1700; i++) { ls_rfs_step(); ls_shim_time_advance(500000); } ls_rfs_stop(); ls_rfs_step(); }
        remove(LS_RFS_DIR "/rfs_earlier.lsrf");
        rename(LS_RFS_DIR "/rfs_up-0s.lsrf", LS_RFS_DIR "/rfs_earlier.lsrf");
        ls_rfsim_walk(lat0, lon0, 90, 1.6f);
    }
    if (!ls_rfs_start(&s)) { printf("lssim: rfsurvey would not start\n"); return; }
    const int steps = atoi(e) > 10 ? atoi(e) : 2600;
    for (int i = 0; i < steps; i++) { ls_rfs_step(); ls_shim_time_advance(500000); }
    if (strcmp(e, "live")) { ls_rfs_stop(); ls_rfs_step(); }
    ls_rfs_show(0, LS_RFS_MAX);
    if (!strcmp(e, "cleared")) { ls_rfs_clear(); ls_rfs_step(); }     /* the levels without the heat */

    /* Three bearings toward the fox, a few degrees out, from along the walk. */
    double flat, flon;
    ls_rfsim_fox_at(&flat, &flon);
    static const double FROM[3][2] = { { 0, -60 }, { 260, -40 }, { 80, 330 } };   /* metres east, north */
    static const float ERR[3] = { 2.5f, -3.0f, 1.5f };
    ls_fox_new();
    for (int i = 0; i < 3; i++) {
        ls_df_bearing_t b = { .spread = 9 + 2 * i, .level = -80 + 3 * i };
        b.lat = lat0 + FROM[i][1] / 111132.0;
        b.lon = lon0 + FROM[i][0] / (111132.0 * cos(lat0 * M_PI / 180));
        const double dx = (flon - b.lon) * 111132.0 * cos(lat0 * M_PI / 180), dy = (flat - b.lat) * 111132.0;
        b.bearing = (float)fmod(atan2(dx, dy) * 180 / M_PI + 360 + ERR[i], 360);
        snprintf(b.source, sizeof(b.source), "SIM 146.565");
        ls_fox_keep(&b);
    }
    ls_rfs_step();                         /* the fox log's card write */
    fox_turn();
}
