/* See adsb_filter.h. */
#include "adsb_filter.h"

#include <string.h>

adsb_filter_t adsb_filter;

bool adsb_filter_on(void)
{
    const adsb_filter_t *f = &adsb_filter;
    return f->below_ft || f->above_ft || f->within_nm > 0 || f->kind || f->source || f->airborne || f->placed;
}

void adsb_filter_clear(void) { memset(&adsb_filter, 0, sizeof(adsb_filter)); }

static bool of_kind(const adsb_aircraft_t *a, int kind)
{
    const int tc = a->emitter_tc, ca = a->emitter_ca;       /* 4: set A, 3: set B */
    switch (kind) {
    case ADSB_KIND_ROTOR:    return tc == 4 && ca == 7;
    case ADSB_KIND_LIGHT:    return (tc == 4 && ca == 1) || (tc == 3 && ca >= 1 && ca <= 4);
    case ADSB_KIND_AIRLINER: return tc == 4 && ca >= 3 && ca <= 5;
    default:                 return true;
    }
}

bool adsb_filter_shows(int slot, int64_t now)
{
    const adsb_filter_t *f = &adsb_filter;
    const adsb_aircraft_t *a = adsb_state_get(slot);
    if (!a || !a->active) return false;
    if (!adsb_filter_on() || adsb_state_key(a) == adsb_select_get_icao()) return true;
    const int squawk = adsb_state_squawk(slot);
    int64_t ts = 0;
    if (squawk == 7500 || squawk == 7600 || squawk == 7700) return true;
    if (adsb_state_emergency(slot, &ts) > 0 && now - ts <= 60000000) return true;

    const bool ground = a->on_ground && now - a->ground_ts_us < 60000000;
    if (f->airborne && ground) return false;
    if (f->placed && !a->pos_valid) return false;
    if (f->source && !(a->sources & f->source)) return false;
    if (!of_kind(a, f->kind)) return false;
    if (f->below_ft && !ground && !(a->altitude_valid && a->altitude < f->below_ft)) return false;
    if (f->above_ft && (ground || !a->altitude_valid || a->altitude < f->above_ft)) return false;
    if (f->within_nm > 0) {
        double lat, lon;
        if (adsb_state_here(&lat, &lon) &&
            (!a->pos_valid || adsb_state_nm(lat, lon, a->lat, a->lon) > f->within_nm)) return false;
    }
    return true;
}

int adsb_filter_hidden(int64_t now)
{
    int n = 0;
    if (!adsb_filter_on()) return 0;
    for (int i = 0; i < ADSB_MAX_TRACKED; i++) {
        const adsb_aircraft_t *a = adsb_state_get(i);
        n += a && a->active && !adsb_filter_shows(i, now);
    }
    return n;
}
