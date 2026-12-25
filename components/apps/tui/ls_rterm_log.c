#include "ls_rterm_log.h"

#include <string.h>

#include "esp_attr.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"

static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
EXT_RAM_BSS_ATTR static ls_rdoor_io_t s_door[LS_RDOORS];
EXT_RAM_BSS_ATTR static struct { uint32_t sec, out, in; } s_sec[LS_RLOG_SECONDS];
EXT_RAM_BSS_ATTR static ls_rlog_event_t s_event[LS_RLOG_EVENTS];
static uint32_t s_events;

static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

static void second(uint32_t out, uint32_t in)
{
    const uint32_t sec = now_ms() / 1000u + 1u;      /* 0 is an empty place */
    const uint32_t i = sec % LS_RLOG_SECONDS;
    if (s_sec[i].sec != sec) { s_sec[i].sec = sec; s_sec[i].out = s_sec[i].in = 0; }
    s_sec[i].out += out;
    s_sec[i].in += in;
}

static void event(ls_rdoor_t d, ls_rlog_what_t what, uint32_t ip, uint32_t stayed)
{
    ls_rlog_event_t *e = &s_event[s_events++ % LS_RLOG_EVENTS];
    *e = (ls_rlog_event_t){ now_ms(), ip, stayed, (uint8_t)d, (uint8_t)what };
}

void ls_rterm_log_out(ls_rdoor_t d, uint32_t bytes)
{
    if (d >= LS_RDOORS || !bytes) return;
    portENTER_CRITICAL(&s_mux);
    s_door[d].out_bytes += bytes;
    second(bytes, 0);
    portEXIT_CRITICAL(&s_mux);
}

void ls_rterm_log_in(ls_rdoor_t d, uint32_t bytes, uint32_t keys, uint32_t taps)
{
    if (d >= LS_RDOORS) return;
    portENTER_CRITICAL(&s_mux);
    s_door[d].in_bytes += bytes;
    s_door[d].keys += keys;
    s_door[d].taps += taps;
    if (bytes) second(0, bytes);
    portEXIT_CRITICAL(&s_mux);
}

void ls_rterm_log_refused(ls_rdoor_t d, uint32_t ip)
{
    if (d >= LS_RDOORS) return;
    portENTER_CRITICAL(&s_mux);
    s_door[d].refused++;
    event(d, LS_RLOG_REFUSED, ip, 0);
    portEXIT_CRITICAL(&s_mux);
}

void ls_rterm_log_who(ls_rdoor_t d, bool on, uint32_t ip)
{
    if (d >= LS_RDOORS || (!on && !s_door[d].since_ms)) return;
    portENTER_CRITICAL(&s_mux);
    ls_rdoor_io_t *p = &s_door[d];
    const uint32_t now = now_ms();
    if (p->since_ms && (!on || p->ip != ip)) {
        event(d, LS_RLOG_WENT, p->ip, now - p->since_ms);
        p->since_ms = 0;
    }
    if (on && !p->since_ms) {
        p->since_ms = now ? now : 1;
        p->ip = ip;
        event(d, LS_RLOG_CAME, ip, 0);
    }
    portEXIT_CRITICAL(&s_mux);
}

void ls_rterm_log_get(ls_rterm_log_t *o)
{
    if (!o) return;
    memset(o, 0, sizeof(*o));
    portENTER_CRITICAL(&s_mux);
    memcpy(o->door, s_door, sizeof(o->door));
    const uint32_t sec = now_ms() / 1000u + 1u;
    for (uint32_t k = 0; k < LS_RLOG_SECONDS; k++) {
        const uint32_t want = sec - (LS_RLOG_SECONDS - 1u) + k, i = want % LS_RLOG_SECONDS;
        if (s_sec[i].sec == want && want) { o->out[k] = s_sec[i].out; o->in[k] = s_sec[i].in; }
    }
    o->events = s_events < LS_RLOG_EVENTS ? (int)s_events : LS_RLOG_EVENTS;
    for (int k = 0; k < o->events; k++) o->event[k] = s_event[(s_events - 1u - (uint32_t)k) % LS_RLOG_EVENTS];
    portEXIT_CRITICAL(&s_mux);
}
