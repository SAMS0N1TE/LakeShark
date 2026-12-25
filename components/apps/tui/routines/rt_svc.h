/* ROUTINES as the board runs it: the files, the engine behind one lock, the
   steps handed to the tasks that may do them, the day's log and the dry run.
   Off until the user switches it on; a flag file remembers that. */
#ifndef RT_SVC_H
#define RT_SVC_H

#include "rt_day.h"
#include "rt_feed.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Loads the files and starts the task. Safe to call again. False: no memory. */
bool rt_svc_start(void);
/* The engine and the devices heard, for the screen: hold it for a frame at
   most. NULL before rt_svc_start. */
rt_engine_t *rt_svc_lock(const rt_feed_t **feed);
void rt_svc_unlock(void);

bool rt_svc_on(void);
void rt_svc_power(bool on);
/* The files are read once shortly after the start. */
bool rt_svc_ready(void);

/* From the board's adapters. */
void rt_svc_event(const rt_event_t *ev);
void rt_svc_advert(const uint8_t addr[6], uint8_t type, int rssi, const uint8_t *data, size_t len, int64_t ms);
void rt_svc_ap(const uint8_t bssid[6], const char *ssid, int rssi);
/* The mesh list, the weather radio, the weather stations: called when a rule
   needs them. The UI task: a user app's message to the rules. */
void rt_svc_node(uint32_t id, const char *name, uint32_t heard);
void rt_svc_alert(const same_alert_t *a, const same_options_t *o);
void rt_svc_press(const aprs_packet_t *p, int n, bool fix, double lat, double lon, int64_t now_us);
void rt_svc_said(const char *app, uint32_t type, const void *data, size_t len);
unsigned rt_svc_needs(void);
/* The service task, a few times a second; the UI task, every frame. */
void rt_svc_tick(void);
void rt_svc_ui(void);

/* Keeps a routine: slot -1 makes a new file. Returns the slot, or -1 with why. */
int  rt_svc_keep(int slot, const rt_routine_t *r, char *why, size_t cap);
void rt_svc_delete(int slot);
bool rt_svc_enable(int slot, bool on);
bool rt_svc_fire(int slot);
bool rt_svc_place(const rt_place_t *p, char *why, size_t cap);     /* adds or replaces by name */
void rt_svc_place_drop(const char *name);
/* Why rule `slot` isn't running, or did not the last time: "ADS-B isn't open",
   "IF not inside home: home is 0 ft away". Empty when there is nothing to
   explain. True when it can't hear what it waits for. Call it inside
   rt_svc_lock. */
bool rt_svc_why(const rt_engine_t *e, int slot, char *out, size_t cap);
/* What a rule has to hear, for one that is not running yet: "Needs GPS and
   ADS-B open". Empty for a rule that needs none of it. */
void rt_needs_text(const rt_routine_t *r, char *out, size_t cap);
/* "" or why the last file could not be written; whether files are on the card. */
const char *rt_svc_note(void);
bool rt_svc_card(void);

/* The dry run: `r` against what the log holds of today. */
typedef struct {
    bool     running, done, empty;      /* empty: nothing logged today */
    uint8_t  percent;
    char     name[RT_NAME_CAP];
    unsigned needs;
    uint16_t count[RT_OUTCOMES];
    int      rows;                      /* newest last, up to RT_HISTORY */
    rt_hist_t row[RT_HISTORY];
    int32_t  heard_s[RT_SOURCES], gps_s, total_s;
    int64_t  first_s, last_s;
} rt_dry_t;
bool rt_svc_dry(const rt_routine_t *r);
void rt_svc_dry_get(rt_dry_t *out);

/* Ready made rules to start from. */
typedef struct { const char *file, *what, *text; } rt_example_t;
extern const rt_example_t rt_examples[];
extern const int rt_examples_count;

/* "7m ago", "14:05", "Mon 14:05": for a time on the engine's clock. */
void rt_ago(char *out, size_t cap, rt_now_t now, int64_t ms, int64_t local_s);

/* What the firmware calls by name (ls_mod_stubs.c). */
int  routine_console_command(int argc, char **argv);
void routine_console_register(void);
bool ls_routines_running(void);
void rt_svc_boot(void);                  /* the module's init */

#ifdef __cplusplus
}
#endif
#endif
