/* Tracker presence follows the BUGHUNT store app's five-minute gap and
 * owner-state checks. Keep a radio identity intact across observations. */
#include "watch_core.h"
#include <math.h>
#include <string.h>

#define GAP_S 300u
#define PLACE_M 125.0

const char *watch_word(unsigned event)
{
    switch(event) {
    case WATCH_FLOCK: return "FLOCK";
    case WATCH_POLICE: return "POLICE GEAR";
    case WATCH_FOLLOW: return "TRACKER FOLLOWS";
    case WATCH_REPEAT: return "VEHICLE AGAIN";
    default: return "";
    }
}

static bool different(watch_place_t a, watch_place_t b)
{
    const double dy = ((double)b.lat - a.lat) * 0.11132;
    if(fabs(dy) >= PLACE_M) return true;
    double dlon = fabs((double)b.lon - a.lon);
    if(dlon > 180000000.0) dlon = 360000000.0 - dlon;
    const double dx = dlon * 0.11132 * cos(a.lat * 1.745329252e-8);
    return dx * dx + dy * dy >= PLACE_M * PLACE_M;
}

static void break_track(watch_track_t *t)
{
    t->nofix = t->seen_near = false;
    t->nsites = 0;
}

void watch_break_presence(watch_core_t *w)
{
    for(unsigned i = 0; i < WATCH_CAP; i++) break_track(&w->track[i]);
}

static watch_track_t *lookup(watch_core_t *w, const uint8_t mac[6], unsigned radio,
                             unsigned type, unsigned category)
{
    watch_track_t *victim = &w->track[0];
    for(unsigned i = 0; i < WATCH_CAP; i++) {
        watch_track_t *t = &w->track[i];
        const watch_row_t *r = &t->row;
        if(r->count && r->radio == radio && r->type == type && nc_category(r->id) == category &&
           !memcmp(r->mac, mac, 6)) return t;
        const watch_row_t *v = &victim->row;
        if(!r->count || (!r->found && v->found) ||
           (v->count && !!r->found == !!v->found && r->last < v->last)) victim = t;
    }
    memset(victim, 0, sizeof(*victim));
    return victim;
}

static bool follows(watch_track_t *t, unsigned owner, uint32_t now, const watch_place_t *place)
{
    if(owner == NC_NEAR) {
        break_track(t);
        t->seen_near = true;
        return false;
    }
    if(t->seen_near && owner != NC_SEPARATED) return false;
    t->seen_near = false;
    if(!place) {
        if(!t->nofix) { t->nofix = true; t->nofix_since = now; }
        return now - t->nofix_since >= 900u;
    }
    t->nofix = false;
    if(!t->nsites) t->fixed_since = now;
    if(t->nsites < 3) {
        bool distinct = true;
        for(unsigned i = 0; i < t->nsites; i++) distinct &= different(t->sites[i], *place);
        if(distinct) t->sites[t->nsites++] = *place;
    }
    return t->nsites >= 3 && now - t->fixed_since >= 600u;
}

unsigned watch_note(watch_core_t *w, nc_match_t m, const uint8_t mac[6], unsigned radio,
                    unsigned type, int8_t rssi, uint32_t now, const watch_place_t *place,
                    watch_row_t *event)
{
    const unsigned category = nc_category(m.id);
    unsigned kind;
    switch(category) {
    case NC_FLOCK: kind = WATCH_FLOCK; break;
    case NC_POLICE: kind = WATCH_POLICE; break;
    case NC_TRACKER: if(m.hint) return 0; kind = WATCH_FOLLOW; break;
    case NC_VEHICLE: kind = WATCH_REPEAT; break;
    default: return 0;
    }
    watch_track_t *t = lookup(w, mac, radio, type, category);
    watch_row_t *r = &t->row;
    const bool again = r->count && (now - r->last >= GAP_S ||
                                  (place && t->nsites && different(t->sites[0], *place)));
    if(!r->count) {
        memcpy(r->mac, mac, 6);
        r->radio = radio; r->type = type; r->id = m.id; r->hint = m.hint;
        r->first = now; r->best = rssi;
    } else if(r->hint && !m.hint) {
        r->id = m.id; r->hint = false;
    }
    if(r->count && now - r->last > GAP_S) break_track(t);
    r->last = now;
    if(r->count != UINT32_MAX) r->count++;
    if(rssi > r->best) r->best = rssi;
    if(place) { r->place = *place; r->placed = true; }
    if(r->found) return 0;
    bool ready = true;
    if(kind == WATCH_FOLLOW) ready = follows(t, m.owner, now, place);
    if(kind == WATCH_REPEAT) {
        if(place && !t->nsites) { t->sites[0] = *place; t->nsites = 1; }
        ready = again;
    }
    if(!ready) return 0;
    r->found = kind;
    r->serial = ++w->serial;
    *event = *r;
    return kind;
}
