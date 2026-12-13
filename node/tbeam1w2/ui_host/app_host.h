/* The SD app host render (app_render.py): an app's sources, the node's own
 * drawing code and stand-ins for the rest of the SDK, run on the PC. A scene
 * (scenes/<app>.c) drives the app with keys, time and GPS, and saves frames. */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "napp_core.h"

const napp_t *host_app(void);
void host_set_ms(uint32_t ms);               /* napp_ms() from now on */
uint32_t host_ms(void);
void host_key(int key);                      /* to the app, as the node gives it */
void host_shot(const char *name);            /* one frame -> NAME.fb */
/* frames every step_ms (or as soon as the app asks, if sooner) -> NAME_000.fb...; time moves on */
void host_run(const char *name, unsigned ms, unsigned step_ms);
void host_utc(int y, int mo, int d, int h, int mi, int s, int ms, bool pps);   /* GPS time at host_ms() now */
void host_no_utc(void);
void host_gps(bool fix, int sats, int view, double lat, double lon);
void host_radio(bool on);                    /* what napp_radio_running() answers */
void host_cmd(const char *line);             /* the app's cmd, as `app do LINE` */
void host_nmea(const char *body);            /* "GPGSV,..." without $ and checksum: to the app's napp_nmea hook */
void host_line(const char *line);            /* a node line ("WF ...", "MS T ...") to the app's napp_lines hook */
void host_job(int job);                      /* what napp_job() answers */
void host_pins(const char *role, int gpio);   /* the pin map: role -> GPIO (-1 off) */
void host_level_set(int gpio, int level);    /* what a GPIO reads */
void host_i2c_add(int addr);                 /* a device that answers a probe */
