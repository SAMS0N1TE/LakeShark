/* API 2.20 lap_talk_*, lap_pages_read, lap_xlate_load: the app's side of the
   voice log, the pager log and the translator's languages. The logs belong to
   the board: an app reads copies, newest first. */
#include "../../../app-sdk/include/lakeshark_app.h"
#include "ls_lap_api.h"
#include "ls_lap_context.h"
#include "ls_lap_radio.h"
#include "ls_pager_log.h"
#include "ls_talk.h"
#include <stdio.h>
#include <string.h>
#include "esp_timer.h"

_Static_assert((int)LAP_TALK_P25 == (int)LS_TALK_P25 && (int)LAP_TALK_DMR == (int)LS_TALK_DMR && (int)LAP_TALK_NXDN == (int)LS_TALK_NXDN, "systems");
_Static_assert((int)LAP_TALK_ENC == (int)LS_TALK_ENC && (int)LAP_TALK_EMERGENCY == (int)LS_TALK_EMERGENCY && (int)LAP_TALK_DIRECT == (int)LS_TALK_DIRECT &&
               (int)LAP_TALK_HEARD == (int)LS_TALK_HEARD, "flags");

uint32_t lap_talk_seq(void) { return ls_talk_seq(); }

int lap_talk_read(lap_talk_t *out, int max, size_t size, unsigned systems)
{
    if (!ls_lap_api_inside() || size != sizeof(*out) || max < 1 || max > LAP_TALK_MAX || !ls_lap_api_readable(out, (size_t)max * sizeof(*out))) return LAP_RX_EINVAL;
    if (!(ls_lap_granted() & LAP_CAP_RADIO_RX)) return LAP_RX_EACCES;
    const uint32_t now = ls_talk_now();
    int n = 0;
    for (int i = 0; i < ls_talk_count() && n < max; i++) {
        const ls_talk_t *t = ls_talk_at(i);
        if (!t || (systems && !(systems & t->sys))) continue;
        lap_talk_t *o = &out[n++];
        memset(o, 0, sizeof(*o));
        o->size = sizeof(*o);
        o->version = 1;
        o->system = t->sys;
        o->slot = t->slot;
        o->flags = t->flags & (LS_TALK_ENC | LS_TALK_EMERGENCY | LS_TALK_DIRECT | LS_TALK_HEARD);
        if (ls_talk_live(t, now)) o->flags |= LAP_TALK_LIVE;
        o->quality = t->quality == LS_TALK_NO_QUALITY ? -1 : (int8_t)t->quality;
        o->talkgroup = t->tg;
        o->radio = t->unit;
        o->hz = t->hz;
        o->began_ms = now - t->start_ms;
        o->ended_ms = now - t->last_ms;
        snprintf(o->name, sizeof(o->name), "%.*s", (int)sizeof(t->name), t->name);
    }
    return n;
}

int lap_pages_read(lap_page_log_t *out, int max, size_t size, int skip)
{
    if (!ls_lap_api_inside() || size != sizeof(*out) || max < 1 || max > LAP_PAGES_MAX || skip < 0 || !ls_lap_api_readable(out, (size_t)max * sizeof(*out))) return LAP_RX_EINVAL;
    if (!(ls_lap_granted() & LAP_CAP_RADIO_RX)) return LAP_RX_EACCES;
    const int64_t now = esp_timer_get_time();
    int n = 0;
    for (; n < max; n++) {
        const ls_pager_page_t *g = ls_pager_at(skip + n);
        if (!g) break;
        lap_page_log_t *o = &out[n];
        memset(o, 0, sizeof(*o));
        o->size = sizeof(*o);
        o->version = 1;
        o->serial = g->serial;
        o->address = g->p.address;
        o->baud = g->p.baud;
        o->type = g->p.type;
        o->function = g->p.function;
        o->flex = g->p.protocol != FM_PAGE_PROTOCOL_POCSAG;
        o->age_s = now > g->p.ts_us ? (uint32_t)((now - g->p.ts_us) / 1000000) : 0;
        snprintf(o->text, sizeof(o->text), "%s", g->p.text);
    }
    return n;
}
