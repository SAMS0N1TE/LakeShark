/* NET DIAG: what the tab files share. Every name the other files see starts
   with nd_ (lssim links every app into one program). */
#ifndef ND_H
#define ND_H
#define LAP_TARGET_API_28   /* API 2.8: ping, DNS, ARP, net info; UDP, HTTP and mDNS are 2.4 */
#include <lakeshark_app.h>
#include "lakeshark_ui.h"
#include <math.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Content sits inside the tab's bezel: two columns in from each side. */
#define X0 2

/* the frame, set by draw() in main.c */
extern int nd_W, nd_H, nd_clip0, nd_clip1;
extern bool nd_desk, nd_clipping;
extern uint32_t nd_now;                 /* lap_millis() for this frame */
extern lap_net_info_t nd_net;           /* the active interface, refreshed every frame */
extern lap_wifi_status_t nd_ws;         /* the last good Wi-Fi status */
extern lap_caps_t nd_caps;

/* drawing: everything clips to the tab's area while nd_clipping */
void nd_put(int x, int y, int w, uint8_t attr, const char *fmt, ...);
void nd_cell(int x, int y, int16_t ch, uint8_t attr);
bool nd_vis(int y);
void nd_centre(int a, int b, int y, uint8_t attr, const char *t);
int nd_along(int a, int b, int t, int span);
static inline uint8_t nd_hue(uint8_t h) { return LAP_ATTR(h, LAP_BLACK); }
/* a target line: name, then the value in brackets on black; tap it to type */
void nd_field(int y, const char *name, const char *value, uint8_t hue);
/* a rule across the area with a title on it: --- TITLE ------ */
void nd_rule(int y, const char *title, uint8_t hue);

/* a braille line, two values a cell, newest at the right; a NAN value is a
   gap (a timeout). Up to 128 x 16 cells. */
void nd_plot(int x, int y, int w, int h, const float *v, int n, float lo, float hi, uint8_t attr);

void nd_say(const char *fmt, ...);
const char *nd_err(int e);
bool nd_has_cable(void);                /* a wired port answers lap_net_info (not on Wi-Fi-only firmware) */
void nd_ms_text(char *out, size_t cap, int32_t us);
bool nd_parse_ip(const char *s, uint32_t *out);
void nd_ask(int what);                  /* a text dialog for one of the ND_ASK_* targets */
enum { ND_ASK_PING, ND_ASK_TRACE, ND_ASK_DNS, ND_ASK_MAC, ND_ASK_TO, ND_ASK_PULSE };

/* health of a link, for its colour and texture */
enum { ND_UNKNOWN, ND_GOOD, ND_FAIR, ND_BAD, ND_DEAD };
uint8_t nd_health_hue(int h);

/* PULSE (nd_pulse.c) */
extern char nd_pulse_host[64];
void nd_pulse_enter(void);
void nd_pulse_poll(bool hold);          /* hold: stop the pings (traceroute wants the slots) */
void nd_pulse_leave(void);
void nd_pulse_draw(int y);              /* fits itself to the area */
void nd_pulse_toggle(void);
void nd_pulse_clear(void);
bool nd_pulse_running(void);           /* pings out right now */
bool nd_pulse_paused(void);            /* PAUSE pressed: the key reads RUN */
int nd_pulse_last_event(uint32_t *at);  /* 0 none, 1 reply, -1 timeout; for the header aerial */

/* DNS RACE (nd_dns.c) */
extern char nd_dns_name[64];
void nd_dns_enter(void);
void nd_dns_poll(void);
void nd_dns_leave(void);
int nd_dns_draw(int y);
void nd_dns_race(void);
void nd_dns_clear(void);
bool nd_dns_racing(void);

/* DISCOVER (nd_disc.c) */
void nd_disc_enter(void);
void nd_disc_poll(void);
void nd_disc_leave(void);
int nd_disc_draw(int y);
void nd_disc_toggle(void);
void nd_disc_clear(void);
bool nd_disc_running(void);
int nd_disc_count(void);

/* WHO AM I (nd_who.c) */
void nd_who_enter(void);
void nd_who_poll(void);                 /* every frame: also keeps the board clock's second edge */
void nd_who_leave(void);
int nd_who_draw(int y);
void nd_who_lookup(void);
void nd_who_ntp(void);
bool nd_who_busy(void);
#endif
