/* Which app has a radio, and switching that app off. In the firmware, because
   every screen that waits on a radio asks, and RADIOS' own screen is a module
   (ls_mod.h) that may not be loaded yet. */
#include "ls_radios_stop.h"

#include <stdio.h>
#include <string.h>
#include "esp_attr.h"
#include "ls_app.h"
#include "ls_lap_radio.h"
#include "ls_lap_service.h"
#include "ls_radio_select.h"
#include "ls_tui_screen.h"
#include "ls_radios.h"
#include "radio_endpoint.h"

/* STOP turns off the app using the radio. It used to pause the receiver
   (SDR) or block the chip (LoRa) under an app that kept wanting it, so the
   app took it straight back at ALLOW: STOP never released anything. Now the
   app itself is switched off - its mode parked, its watch ended - and the
   radio is free with nothing to allow. An owner not listed here still gets
   the old block. Weak, so a build without one of these apps still links. */
static ls_lap_service_info_t s_svc;
/* "lap" is every app's word for itself: the lease says which one it is. With
   TIMER and SENTRY both running, the first service was TIMER, and STOP ended
   that one. */
static bool svc_get(void)
{
    return ls_lap_app_in(ls_lap_sdr_slot(), &s_svc) && s_svc.running;
}
bool rec_watch_enable(bool on) __attribute__((weak));
bool rec_watch_enabled(void) __attribute__((weak));
void rec_disarm(void) __attribute__((weak));
void rec_catch_stop(void) __attribute__((weak));
bool ls_drone_watch_enable(bool on) __attribute__((weak));
void cell_monitor_stop(void) __attribute__((weak));
void cell_iq_stop(void) __attribute__((weak));
void ls_dfs_stop_slot(int slot) __attribute__((weak));
void ls_rfs_stop(void) __attribute__((weak));
void rtltcp_stop(void) __attribute__((weak));

typedef enum { ST_NONE, ST_MODE, ST_WATCH, ST_REC, ST_CATCH, ST_DRONES, ST_CELL, ST_CELL_IQ, ST_SERVICE, ST_FIND, ST_SURVEY, ST_TCP } stop_kind_t;
static stop_kind_t stop_kind(const char *owner, const char **app)
{
    static const struct { const char *prefix, *app; stop_kind_t kind; } OWNERS[] = {
        { "subghz", "SUB-GHZ", ST_WATCH }, { "wf_", "SUB-GHZ", ST_WATCH },
        { "tui_rec", "REC", ST_REC }, { "rec", "REC", ST_REC },
        { "adsb", "ADS-B", ST_MODE }, { "p25", "P25", ST_MODE }, { "pager", "P25", ST_MODE },
        { "fm", "FM", ST_MODE }, { "CATCH", "CATCH", ST_CATCH }, { "catch", "CATCH", ST_CATCH },
        /* CELL WATCH's I/Q capture is its own loop that retakes the radio;
           stopping the monitor leaves it running. Before "cell". */
        { "drone", "DRONES", ST_DRONES }, { "cell-iq", "CELL", ST_CELL_IQ }, { "cell", "CELL", ST_CELL }, { "lap", "APP", ST_SERVICE },
        /* The direction-finding receivers: an RTL-SDR left with one blocked
           every radio app (owner report 11-28), and STOP only paused it, so
           it was taken straight back. "compass-df" is the old shared name. */
        { "compass", "COMPASS FIND", ST_FIND }, { "fox-hunt", "FOX HUNT", ST_FIND }, { "rfsurvey", "RF SURVEY", ST_SURVEY },
        { "rtltcp", "RTL_TCP", ST_TCP },
    };
    if (!owner || !owner[0]) return ST_NONE;
    for (size_t i = 0; i < sizeof(OWNERS) / sizeof(OWNERS[0]); i++) {
        if (strncmp(owner, OWNERS[i].prefix, strlen(OWNERS[i].prefix))) continue;
        stop_kind_t k = OWNERS[i].kind;
        /* The LR2021's I/Q session is WATCH's only while WATCH is on. */
        if (k == ST_WATCH && !(rec_watch_enabled && rec_watch_enabled())) return ST_NONE;
        if (k == ST_SERVICE && !svc_get()) return ST_NONE;
        if (app) *app = k == ST_SERVICE ? s_svc.name : OWNERS[i].app;
        return k;
    }
    return ST_NONE;
}
bool ls_radios_who(const char *owner, const char **app) { return stop_kind(owner, app) != ST_NONE; }
bool ls_radios_stop(const char *owner, const char **app)
{
    switch (stop_kind(owner, app)) {
    case ST_WATCH:
    case ST_REC:
        if (rec_watch_enabled && rec_watch_enabled() && rec_watch_enable) (void)rec_watch_enable(false);
        if (rec_disarm) rec_disarm();
        ls_tui_radio_want(NULL);
        return true;
    case ST_MODE:    ls_tui_radio_want(NULL); return true;
    case ST_CATCH:   if (!rec_catch_stop) return false; rec_catch_stop(); return true;
    case ST_DRONES:  return ls_drone_watch_enable && ls_drone_watch_enable(false);
    case ST_CELL:    if (!cell_monitor_stop) return false; cell_monitor_stop(); return true;
    case ST_CELL_IQ: if (!cell_iq_stop) return false; cell_iq_stop(); return true;
    case ST_SERVICE: return ls_lap_service_request_stop(s_svc.id);
    case ST_FIND:    if (!ls_dfs_stop_slot) return false; ls_dfs_stop_slot(0); ls_dfs_stop_slot(1); return true;
    case ST_SURVEY:  if (!ls_rfs_stop) return false; ls_rfs_stop(); return true;
    case ST_TCP:     if (!rtltcp_stop) return false; rtltcp_stop(); return true;
    default:         return false;
    }
}
/* For any screen that waits on an SDR: which app holds it, in RADIOS'
   words, and a way here, where its STOP is. A "busy" line that named
   nobody and offered nothing read as a dead receiver (report, 3.2.1). */
bool ls_radios_holder(const char *endpoint_id, char *app, size_t n)
{
    EXT_RAM_BSS_ATTR static ls_radio_endpoint_info_t info;
    const char *a = NULL;
    if (ls_radio_endpoint_get(endpoint_id, &info) != LS_RADIO_OK || !info.leased || !info.owner[0] ||
        stop_kind(info.owner, &a) == ST_NONE || !a) return false;
    snprintf(app, n, "%s", a);
    return true;
}
void ls_radios_open(void)
{
    for (int i = 0; ls_app_at(i); i++)
        if (ls_app_at(i)->id && !strcmp(ls_app_at(i)->id, "radios")) { ls_app_open(i); return; }
}

/* For the radio pickers: the app that brings in a radio on another board. */
static EXT_RAM_BSS_ATTR ls_lap_service_info_t s_node_svcs[LS_LAP_CONTEXTS];
bool ls_radio_remote_up(int n, char *name, size_t len)
{
    const int k = n == 0 ? ls_lap_services(s_node_svcs, LS_LAP_CONTEXTS) : 0;
    for (int i = 0; i < k; i++)
        if (s_node_svcs[i].running && !strcmp(s_node_svcs[i].id, LS_RADIO_REMOTE_NODE_ID)) {
            if (name && len) snprintf(name, len, "%s", s_node_svcs[i].name);
            return true;
        }
    if (name && len) name[0] = '\0';
    return false;
}
