/* The card of whatever is selected on MAP. */
#include "mk.h"
#include "esp_timer.h"
#include "ls_gps.h"
#include "ls_mesh.h"
#include "ls_nodes.h"
#include "ls_tz.h"
#include "../ls_coords.h"
#include "../ls_extnodes.h"
#include "../ls_geo.h"
#include "../ls_map_marks.h"
#include "../ls_rid.h"
#include "../ls_suntimes.h"
#include "../experiments/rs41_store.h"
#include "../wx/ls_wx_layer.h"
#include "apps/adsb/adsb_state.h"
#include "apps/fm/ais_store.h"
#include "apps/fm/aprs_store.h"
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

const mk_host *mk_h;

void mk_add(mk_card *c, const char *name, uint8_t hue, const char *fmt, ...)
{
    if (c->n >= (int)(sizeof c->f / sizeof c->f[0])) return;
    mk_field *f = &c->f[c->n++];
    f->name = name;
    f->hue = hue ? hue : TUI_WHITE | TUI_BRIGHT;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(f->text, sizeof f->text, fmt, ap);
    va_end(ap);
    f->wide = strlen(f->text) > 15;
}

void mk_range(char *out, size_t cap, double m)
{
    const bool us = ls_units_imperial();
    const double far = m / (us ? LS_GEO_M_PER_MILE : 1000);
    if (far < (us ? 0.19 : 1)) snprintf(out, cap, "%.0f %s", us ? m * 3.28084 : m, us ? "ft" : "m");
    else snprintf(out, cap, far < 10 ? "%.2f %s" : far < 100 ? "%.1f %s" : "%.0f %s", far, us ? "mi" : "km");
}
void mk_height(char *out, size_t cap, double m)
{
    const bool us = ls_units_imperial();
    const long v = lround(us ? m * 3.28084 : m), r = labs(v) >= 1000 ? (v + (v < 0 ? -12 : 12)) / 25 * 25 : v;
    if (labs(r) >= 1000) snprintf(out, cap, "%s%ld,%03ld %s", r < 0 ? "-" : "", labs(r) / 1000, labs(r) % 1000, us ? "ft" : "m");
    else snprintf(out, cap, "%ld %s", r, us ? "ft" : "m");
}
void mk_ago(char *out, size_t cap, uint32_t s)
{
    if ((int32_t)s < 0) s = 0;                /* heard a moment ahead of the clock it is measured by */
    if (s > 315360000) snprintf(out, cap, "not known");           /* ten years: its clock was not set */
    else if (s < 90) snprintf(out, cap, "%lu s ago", (unsigned long)s);
    else if (s < 5400) snprintf(out, cap, "%lu min ago", (unsigned long)(s / 60));
    else if (s < 172800) snprintf(out, cap, "%lu h ago", (unsigned long)(s / 3600));
    else snprintf(out, cap, "%lu days ago", (unsigned long)(s / 86400));
}
void mk_from(char *out, size_t cap, double lat0, double lon0, double lat1, double lon1)
{
    double brg = 0, m = 0;
    ls_geo_bearing_range(lat0, lon0, lat1, lon1, &brg, &m);
    if (m < 15) { snprintf(out, cap, "here"); return; }
    char far[16];
    mk_range(far, sizeof far, m);
    snprintf(out, cap, "%s %s %03d", far, ls_geo_compass(brg), (int)lround(brg) % 360);
}

uint8_t mk_hue(uint8_t kind, uint8_t sub)
{
    switch (kind) {
    case MK_AIR: return TUI_YELLOW | TUI_BRIGHT;
    case MK_PEER: return TUI_MAGENTA | TUI_BRIGHT;
    case MK_NODE: return (sub == LS_NODE_NET_MESHCORE ? TUI_MAGENTA : sub == LS_NODE_NET_LORAWAN ? TUI_YELLOW :
                          sub == LS_NODE_NET_PARTY ? TUI_CYAN : TUI_GREEN) | TUI_BRIGHT;
    case MK_HEARD: case MK_LINE: return TUI_GREEN | TUI_BRIGHT;
    case MK_SHIP: return TUI_CYAN | TUI_BRIGHT;
    case MK_SONDE: return TUI_YELLOW | TUI_BRIGHT;
    case MK_DRONE: return TUI_RED | TUI_BRIGHT;
    default: return TUI_CYAN | TUI_BRIGHT;
    }
}

int mk_thing_of(const mk_ref *r)
{
    if (!mk_book) return -1;
    uint8_t kind = r->kind, sub = r->sub;
    uint64_t id = r->id;
    if (kind == MK_PEER) {
        int n = 0;
        const ls_mesh_peer_t *p = mk_h->list(MK_PEER, &n);
        if (r->index >= n) return -1;
        kind = MK_NODE; sub = LS_NODE_NET_MESHCORE; id = ls_node_id_from_hex(p[r->index].id);
    }
    return mk_log_find(mk_book, kind, sub, id);
}

static const adsb_aircraft_t *air(const mk_ref *r, int *slot)
{
    const int n = mk_h->air_max();
    for (int i = 0; i < n; i++) {
        const adsb_aircraft_t *a = mk_h->air(i);
        if (a && a->active && adsb_state_key(a) == (uint32_t)r->id) { *slot = i; return a; }
    }
    return NULL;
}
static uint32_t hash(const char *s)
{
    uint32_t h = 2166136261u;
    while (*s) h = (h ^ (uint8_t)*s++) * 16777619u;
    return h;
}
#define FIND(type, kind_, test) ({ int n_ = 0; const type *l_ = mk_h->list(kind_, &n_), *hit_ = NULL; \
    for (int i_ = 0; i_ < n_ && !hit_; i_++) { const type *p = &l_[i_]; if (test) hit_ = p; } hit_; })

bool mk_where(const mk_ref *r, double *lat, double *lon)
{
    int slot;
    switch (r->kind) {
    case MK_AIR: return air(r, &slot) && mk_h->air_at(slot, lat, lon);
    case MK_PEER: {
        int n = 0;
        const ls_mesh_peer_t *p = mk_h->list(MK_PEER, &n);
        if (r->index >= n || !p[r->index].has_loc) return false;
        *lat = p[r->index].lat_e6 * 1e-6; *lon = p[r->index].lon_e6 * 1e-6;
        return true;
    }
    case MK_NODE: {
        const ls_node_t *q = FIND(ls_node_t, MK_NODE, p->id == r->id && p->net == r->sub);
        if (!q) return false;
        *lat = q->lat_e7 * 1e-7; *lon = q->lon_e7 * 1e-7;
        return true;
    }
#define AT(type, kind_, test, y, x) { const type *q = FIND(type, kind_, test); if (!q) return false; *lat = q->y; *lon = q->x; return true; }
    case MK_HEARD: AT(ls_extnode_t, MK_HEARD, p->id == (uint32_t)r->id, lat, lon)
    case MK_SHIP: AT(ais_vessel_t, MK_SHIP, p->mmsi == (uint32_t)r->id, lat, lon)
    case MK_APRS: AT(aprs_packet_t, MK_APRS, hash(p->call) == (uint32_t)r->id, lat, lon)
    case MK_DRONE: AT(ls_rid_drone_t, MK_DRONE, p->serial == (uint32_t)r->id, lat, lon)
    case MK_MARK: { const ls_mark_t *m = ls_marks_at(r->index); if (!m) return false; *lat = m->lat; *lon = m->lon; return true; }
    case MK_LINE: { const ls_sketch_t *s = ls_sketch_at(r->index); if (!s) return false; *lat = s->lat[0]; *lon = s->lon[0]; return true; }
    case MK_ME: return mk_h->here(lat, lon, NULL);
    default: *lat = r->lat; *lon = r->lon; return r->kind != MK_NONE;
    }
}

void mk_name(char *out, size_t cap, const mk_ref *r)
{
    mk_card c;
    if (mk_card_build(&c, r, 0, NULL)) snprintf(out, cap, "%s", c.title);
    else out[0] = 0;
}

static void clock_words(char *out, size_t cap, time_t t)
{
    struct tm tm;
    char txt[8];
    if (t > 1600000000 && ls_tz_local(t, &tm)) { ls_tz_clock_text(txt, sizeof txt, tm.tm_hour, tm.tm_min, ls_tz_24h()); snprintf(out, cap, "%s", txt); }
    else snprintf(out, cap, "--");
}

static void signal_field(mk_card *c, int rssi_tenths, int snr_tenths)
{
    if (rssi_tenths == LS_NODE_SIG_UNKNOWN || !rssi_tenths) return;
    const int dbm = rssi_tenths / 10;
    const uint8_t hue = dbm > -80 ? TUI_GREEN | TUI_BRIGHT : dbm > -105 ? TUI_YELLOW | TUI_BRIGHT : TUI_RED | TUI_BRIGHT;
    if (snr_tenths != LS_NODE_SIG_UNKNOWN) mk_add(c, "SIGNAL", hue, "%d dBm %.1f", dbm, snr_tenths / 10.0);
    else mk_add(c, "SIGNAL", hue, "%d dBm", dbm);
}

/* How near it came, out of the log. */
static void closest(mk_card *c, int thing, double lat, double lon, uint32_t now)
{
    if (thing < 0 || !mk_hold()) return;
    float best = 1e12f;
    const float ns = (float)lat, ew = cosf(ns * .0174532925f);
    uint32_t when = 0;
    const int used = mk_log_used(mk_book);
    int seen = 0;
    for (int i = 0; i < used; i++) {
        const mk_fix *f = mk_log_fix(mk_book, i);
        if (!f || f->thing != thing) continue;
        /* Flat is near enough for something that was in range. */
        const float dy = f->lat * 1e-6f - ns, dx = remainderf(f->lon * 1e-6f - (float)lon, 360) * ew, m = hypotf(dx, dy) * 111195;
        seen++;
        if (m < best) { best = m; when = f->t; }
    }
    mk_drop();
    if (seen < 3) return;
    char far[16], ago[16];
    mk_range(far, sizeof far, best);
    mk_ago(ago, sizeof ago, now > when ? now - when : 0);
    mk_add(c, "NEAREST", 0, "%s, %s", far, ago);
}

static const char *air_type(const adsb_aircraft_t *a)
{
    static const char *const A[] = { "AIRCRAFT", "LIGHT", "SMALL", "LARGE JET", "HIGH VORTEX", "HEAVY JET", "FAST JET", "HELICOPTER" };
    static const char *const B[] = { "AIRCRAFT", "GLIDER", "BALLOON", "PARACHUTIST", "ULTRALIGHT", "AIRCRAFT", "DRONE", "SPACECRAFT" };
    return a->emitter_ca > 7 ? A[0] : a->emitter_tc == 4 ? A[a->emitter_ca] : a->emitter_tc == 3 ? B[a->emitter_ca] :
           a->emitter_tc == 2 && a->emitter_ca ? "VEHICLE" : A[0];
}
static const char *ship_type(int t)
{
    return t >= 70 && t < 80 ? "CARGO" : t >= 80 && t < 90 ? "TANKER" : t >= 60 && t < 70 ? "PASSENGER" : t == 30 ? "FISHING" :
           t == 31 || t == 32 || t == 52 ? "TUG" : t == 36 ? "SAILING" : t == 37 ? "PLEASURE" : t == 50 ? "PILOT" : t == 51 ? "RESCUE" :
           t == 35 ? "MILITARY" : t == 55 ? "POLICE" : t >= 40 && t < 50 ? "FAST CRAFT" : "VESSEL";
}
static const char *const SHIP_DOES[] = { "under way", "at anchor", "no command", "restricted", "deep draught", "moored", "aground", "fishing", "sailing" };
static const char *const ROLES[] = { "NODE", "CLIENT", "REPEATER", "ROOM", "SENSOR", "TRACKER", "GATEWAY" };

bool mk_card_build(mk_card *c, const mk_ref *r, uint32_t past, const mk_at *then)
{
    memset(c, 0, sizeof *c);
    c->hue = mk_hue(r->kind, r->sub);
    c->thing = mk_thing_of(r);
    const int64_t us = esp_timer_get_time();
    const uint32_t now = mk_now();
    double lat = 0, lon = 0, hlat = 0, hlon = 0;
    const bool here = mk_h->here(&hlat, &hlon, NULL);
    char a[44], b[24];
    if (past) {
        /* An earlier moment has what the log has, and no more. */
        if (c->thing < 0 || !then) return false;
        const mk_at *o = &then[c->thing];
        const mk_thing *p = &mk_book->thing[c->thing];
        snprintf(c->title, sizeof c->title, "%s", p->name[0] ? p->name : "NO NAME");
        static const char *const WAS[MK_KINDS] = { "", "AIRCRAFT", "NODE", "NODE", "HEARD", "VESSEL", "STATION", "BALLOON", "DRONE", "WEATHER", "", "", "", "YOU" };
        snprintf(c->what, sizeof c->what, "%s", WAS[p->kind]);
        if (!o->on) { mk_add(c, "THEN", TUI_YELLOW | TUI_BRIGHT, "not heard yet, or gone quiet"); c->f[0].wide = 1; }
        else {
            if (o->value != MK_NO && (p->kind == MK_AIR || p->kind == MK_SONDE || p->kind == MK_DRONE || p->kind == MK_ME)) {
                mk_height(a, sizeof a, o->value);
                mk_add(c, "HEIGHT", 0, "%s", a);
            }
            if (o->value != MK_NO && p->kind == MK_SHIP) mk_add(c, "SPEED", 0, "%.1f kn", o->value / 10.0);
            if (o->course >= 0) mk_add(c, "HEADING", 0, "%03d %s", (int)lroundf(o->course) % 360, ls_geo_compass(o->course));
            if (o->level != MK_NO) signal_field(c, o->level, LS_NODE_SIG_UNKNOWN);
            if (here && p->kind != MK_ME) { mk_from(a, sizeof a, hlat, hlon, o->lat, o->lon); mk_add(c, "FROM YOU", 0, "%s", a); }
            mk_ago(a, sizeof a, o->age);
            mk_add(c, "HEARD", 0, o->age ? "%s, then" : "just then", a);
        }
        c->curve = p->kind != MK_NODE && p->kind != MK_HEARD && p->value != MK_NO;
        c->level = !c->curve && p->level != MK_NO;
        c->curve |= c->level;
        return true;
    }
    bool where = mk_where(r, &lat, &lon);
    int slot = 0;
    switch (r->kind) {
    case MK_AIR: {
        const adsb_aircraft_t *p = air(r, &slot);
        if (!p) return false;
        if (p->callsign[0]) snprintf(c->title, sizeof c->title, "%.8s", p->callsign);
        else snprintf(c->title, sizeof c->title, "%06lX", (unsigned long)p->icao);
        snprintf(c->what, sizeof c->what, "%s", air_type(p));
        const int sq = mk_h->squawk(slot);
        const bool alarm = sq == 7500 || sq == 7600 || sq == 7700;
        if (alarm) {
            c->hue = TUI_RED | TUI_BRIGHT;
            mk_add(c, "SQUAWK", TUI_RED | TUI_BRIGHT, "%04d %s", sq, sq == 7700 ? "EMERGENCY" : sq == 7600 ? "RADIO LOST" : "HIJACK");
            c->f[0].wide = 1;
        }
        mk_height(a, sizeof a, p->altitude * 0.3048);
        mk_add(c, "HEIGHT", 0, "%s%s", a, p->vert_rate > 200 ? " up" : p->vert_rate < -200 ? " down" : "");
        mk_add(c, "SPEED", 0, "%d kt", p->velocity);
        mk_add(c, "HEADING", 0, "%03d %s", p->heading, ls_geo_compass(p->heading));
        if (p->vert_rate > 200 || p->vert_rate < -200) mk_add(c, "CLIMB", p->vert_rate > 0 ? TUI_GREEN | TUI_BRIGHT : TUI_YELLOW | TUI_BRIGHT, "%+d ft/min", p->vert_rate);
        if (sq && !alarm) mk_add(c, "SQUAWK", 0, "%04d", sq);
        mk_add(c, "ID", 0, "%06lX %s", (unsigned long)p->icao, adsb_state_source_label(p, us));
        if (p->pos_ts_us > 0) {
            mk_ago(a, sizeof a, (uint32_t)((us - p->pos_ts_us) / 1000000));
            mk_add(c, "FIX", 0, "%s %s", adsb_position_source(p), a);
        }
        if (p->msg_count) mk_add(c, "MESSAGES", 0, "%d", p->msg_count);
        c->curve = true;
        break;
    }
    case MK_PEER: {
        int n = 0;
        const ls_mesh_peer_t *p = mk_h->list(MK_PEER, &n);
        if (r->index >= n) return false;
        p += r->index;
        snprintf(c->title, sizeof c->title, "%.16s", p->name[0] ? p->name : p->id);
        snprintf(c->what, sizeof c->what, "MeshCore %s", p->type == 2 ? "REPEATER" : p->type == 3 ? "ROOM" : p->type == 4 ? "SENSOR" : "NODE");
        if (p->last_heard) {
            const uint32_t clock = ls_mesh_now();
            signal_field(c, (int)lroundf(p->rssi * 10), (int)lroundf(p->snr * 10));
            mk_ago(a, sizeof a, clock > p->last_heard ? clock - p->last_heard : 0);
            mk_add(c, "HEARD", 0, "%s", a);
            mk_add(c, "ADVERTS", 0, "%lu", (unsigned long)p->adverts);
        } else mk_add(c, "HEARD", TUI_YELLOW | TUI_BRIGHT, "saved contact, not heard");
        mk_add(c, "ID", 0, "%.12s", p->id);
        c->curve = c->level = true;
        break;
    }
    case MK_NODE: {
        const ls_node_t *q = FIND(ls_node_t, MK_NODE, p->id == r->id && p->net == r->sub);
        if (!q) return false;
        if (q->name[0]) snprintf(c->title, sizeof c->title, "%s", q->name);
        else snprintf(c->title, sizeof c->title, "%08lX", (unsigned long)(q->id >> (q->net == LS_NODE_NET_MESHCORE ? 32 : 0)));
        static const char *const NETS[] = { "", "MeshCore", "Meshtastic", "LoRaWAN", "PARTY" };
        snprintf(c->what, sizeof c->what, "%s %s", q->net < LS_NODE_NETS ? NETS[q->net] : "", ROLES[q->role < 7 ? q->role : 0]);
        const uint32_t age = ls_nodes_age_s(q);
        if (q->seq) signal_field(c, q->rssi_tenths, q->snr_tenths);
        if (age != UINT32_MAX) { mk_ago(a, sizeof a, age); mk_add(c, "HEARD", 0, "%s", a); }
        else mk_add(c, "HEARD", TUI_YELLOW | TUI_BRIGHT, "saved, not heard");
        if (q->hops != LS_NODE_HOPS_UNKNOWN) mk_add(c, "HOPS", 0, q->hops ? "%d" : "direct", q->hops);
        if (q->heard_n) mk_add(c, "TIMES", 0, "%u", q->heard_n);
        if (q->flags & LS_NODE_F_ALT) { mk_height(a, sizeof a, q->alt_m); mk_add(c, "HEIGHT", 0, "%s", a); }
        if (q->short_name[0]) mk_add(c, "SHORT", 0, "%s", q->short_name);
        c->curve = c->level = true;
        break;
    }
    case MK_HEARD: {
        const ls_extnode_t *q = FIND(ls_extnode_t, MK_HEARD, p->id == (uint32_t)r->id);
        if (!q) return false;
        snprintf(c->title, sizeof c->title, "%s", q->name[0] ? q->name : q->short_name);
        snprintf(c->what, sizeof c->what, "FROM %.3s", q->src);
        signal_field(c, q->rssi_tenths ? q->rssi_tenths : LS_NODE_SIG_UNKNOWN, q->snr_tenths ? q->snr_tenths : LS_NODE_SIG_UNKNOWN);
        mk_ago(a, sizeof a, (uint32_t)((us - q->heard_us) / 1000000));
        mk_add(c, "HEARD", 0, "%s", a);
        c->curve = c->level = true;
        break;
    }
    case MK_SHIP: {
        const ais_vessel_t *q = FIND(ais_vessel_t, MK_SHIP, p->mmsi == (uint32_t)r->id);
        if (!q) return false;
        if (q->name[0]) snprintf(c->title, sizeof c->title, "%s", q->name);
        else snprintf(c->title, sizeof c->title, "%09lu", (unsigned long)q->mmsi);
        snprintf(c->what, sizeof c->what, "%s", ship_type(q->ship_type));
        if (q->sog < 1023) mk_add(c, "SPEED", 0, "%.1f kn", q->sog / 10.0);
        if (q->cog < 3600) mk_add(c, "COURSE", 0, "%03d %s", (q->cog + 5) / 10 % 360, ls_geo_compass(q->cog / 10.0));
        if (q->nav_status < 9) mk_add(c, "STATUS", 0, "%s", SHIP_DOES[q->nav_status]);
        if (q->destination[0]) mk_add(c, "BOUND", 0, "%s", q->destination);
        mk_add(c, "MMSI", 0, "%09lu", (unsigned long)q->mmsi);
        if (q->callsign[0]) mk_add(c, "CALL", 0, "%s", q->callsign);
        mk_ago(a, sizeof a, (uint32_t)((us - q->position_us) / 1000000));
        mk_add(c, "HEARD", 0, "%s", a);
        c->curve = true;
        break;
    }
    case MK_APRS: {
        const aprs_packet_t *q = FIND(aprs_packet_t, MK_APRS, hash(p->call) == (uint32_t)r->id);
        if (!q) return false;
        snprintf(c->title, sizeof c->title, "%s", q->call);
        snprintf(c->what, sizeof c->what, "APRS %s", q->weather ? "WEATHER" : "STATION");
        const bool imp = ls_units_imperial();
        if (q->temperature_valid) mk_add(c, "TEMP", 0, "%.0f %s", imp ? q->temperature_f : (q->temperature_f - 32) / 1.8, imp ? "F" : "C");
        if (q->humidity_valid) mk_add(c, "HUMIDITY", 0, "%d%%", q->humidity);
        if (q->wind_valid) mk_add(c, "WIND", 0, "%.0f %s %s", imp ? q->wind_mph : q->wind_mph * 1.609, imp ? "mph" : "km/h", ls_geo_compass(q->wind_deg));
        if (q->pressure_valid) mk_add(c, "PRESSURE", 0, imp ? "%.2f inHg" : "%.0f hPa", q->pressure_tenths_hpa * (imp ? .002952998 : .1));
        if (q->text[0]) { mk_add(c, "SAYS", 0, "%.40s", q->text); c->f[c->n - 1].wide = 1; }
        mk_ago(a, sizeof a, (uint32_t)((us - q->heard_us) / 1000000));
        mk_add(c, "HEARD", 0, "%s", a);
        break;
    }
    case MK_SONDE: {
        static EXT_RAM_BSS_ATTR rs41_sonde_t s;
        int i = 0;
        while (i < RS41_SONDES && !(rs41_store_copy(i, &s, us) && s.fix_us && hash(s.report.serial) == (uint32_t)r->id)) i++;
        if (i == RS41_SONDES) return false;
        lat = s.report.lat; lon = s.report.lon; where = true;
        snprintf(c->title, sizeof c->title, "%s", s.report.serial);
        snprintf(c->what, sizeof c->what, "%s BALLOON", s.report.kind == RS41_KIND_DFM ? "DFM" : "RS41");
        mk_height(a, sizeof a, s.report.alt);
        mk_add(c, "HEIGHT", 0, "%s", a);
        if (fabsf(s.report.climb) < 200) mk_add(c, "CLIMB", s.report.climb < 0 ? TUI_YELLOW | TUI_BRIGHT : TUI_GREEN | TUI_BRIGHT, ls_units_imperial() ? "%+.0f ft/min" : "%+.1f m/s", s.report.climb * (ls_units_imperial() ? 196.85 : 1));
        if (s.report.have_temp) mk_add(c, "TEMP", 0, ls_units_imperial() ? "%.0f F" : "%.0f C", s.report.temp_c * (ls_units_imperial() ? 1.8 : 1) + (ls_units_imperial() ? 32 : 0));
        if (s.report.hz) mk_add(c, "ON", 0, "%.3f MHz", s.report.hz / 1e6);
        mk_add(c, "BATTERY", 0, "%.1f V", s.report.battery);
        mk_ago(a, sizeof a, (uint32_t)((us - s.heard_us) / 1000000));
        mk_add(c, "HEARD", 0, "%s", a);
        c->curve = true;
        break;
    }
    case MK_DRONE: {
        const ls_rid_drone_t *q = FIND(ls_rid_drone_t, MK_DRONE, p->serial == (uint32_t)r->id);
        if (!q) return false;
        snprintf(c->title, sizeof c->title, "%.20s", q->uas_id[0] ? q->uas_id : q->self_id[0] ? q->self_id : "DRONE");
        snprintf(c->what, sizeof c->what, "DRONE");
        if (q->height_m > -999 && q->height_m < 9999) { mk_height(a, sizeof a, q->height_m); mk_add(c, "HEIGHT", 0, "%s", a); }
        if (q->speed_mps >= 0 && q->speed_mps < 200) mk_add(c, "SPEED", 0, "%.0f %s", q->speed_mps * (ls_units_imperial() ? 2.23694 : 3.6), ls_units_imperial() ? "mph" : "km/h");
        if (q->operator_valid) { mk_from(a, sizeof a, q->lat, q->lon, q->operator_lat, q->operator_lon); mk_add(c, "PILOT", TUI_MAGENTA | TUI_BRIGHT, "%s", a); }
        mk_add(c, "SIGNAL", 0, "%d dBm", q->rssi);
        mk_ago(a, sizeof a, (uint32_t)((us - q->location_us) / 1000000));
        mk_add(c, "FIX", 0, "%s %s", q->address_type == LS_RID_WIFI ? "Wi-Fi" : "BLE", a);
        c->curve = true;
        break;
    }
    case MK_WX: {
        const ls_weather *wx = (const ls_weather *)ls_wx_layer();
        wx_site s;
        if (!wx || !wx->site || !wx->site(r->id, &s)) return false;
        lat = s.lat; lon = s.lon; where = true;
        const bool imp = ls_units_imperial();
        snprintf(c->title, sizeof c->title, "%s", s.name[0] ? s.name : "STATION");
        snprintf(c->what, sizeof c->what, "%s", s.source == WX_APRS ? "APRS WEATHER" : s.source == WX_BEAM ? "BLE WEATHER" : "WEATHER SENSOR");
        if (s.flags & WX_T) mk_add(c, "TEMP", 0, "%.1f %s", imp ? s.temp * .018 + 32 : s.temp * .01, imp ? "F" : "C");
        if (s.flags & WX_H) mk_add(c, "HUMIDITY", 0, "%d%%", s.rh / 100);
        if (s.flags & WX_P) mk_add(c, "PRESSURE", 0, imp ? "%.2f inHg" : "%.1f hPa", s.pa * (imp ? .0002952998 : .01));
        if (s.flags & WX_W) mk_add(c, "WIND", 0, "%.0f %s", s.wind * (imp ? .0223694 : .036), imp ? "mph" : "km/h");
        if (s.flags & WX_G) mk_add(c, "GUST", 0, "%.0f %s", s.gust * (imp ? .0223694 : .036), imp ? "mph" : "km/h");
        if (s.flags & WX_R) mk_add(c, "RAIN", 0, imp ? "%.2f in" : "%.1f mm", s.rain * (imp ? .00039370 : .01));
        mk_ago(a, sizeof a, (uint32_t)((us - s.received) / 1000000));
        mk_add(c, "HEARD", 0, "%s", a);
        break;
    }
    case MK_MARK: {
        const ls_mark_t *m = ls_marks_at(r->index);
        if (!m) return false;
        snprintf(c->title, sizeof c->title, "%s", m->name);
        snprintf(c->what, sizeof c->what, "%s", m->origin.received ? "RECEIVED, NOT SAVED" : ls_mark_icon_name(m->icon));
        if (m->origin.sender[0]) mk_add(c, "FROM", 0, "%s", m->origin.sender);
        const time_t t = time(NULL);
        if (m->origin.created && t >= (time_t)m->origin.created) { mk_ago(a, sizeof a, (uint32_t)(t - m->origin.created)); mk_add(c, "PLACED", 0, "%s", a); }
        break;
    }
    case MK_LINE: {
        const ls_sketch_t *s = ls_sketch_at(r->index);
        if (!s) return false;
        snprintf(c->title, sizeof c->title, "%s", s->name);
        snprintf(c->what, sizeof c->what, "%s", s->origin.received ? "RECEIVED, NOT SAVED" : "LINE");
        mk_range(a, sizeof a, ls_sketch_length_m(s));
        mk_add(c, "LENGTH", 0, "%s", a);
        mk_add(c, "POINTS", 0, "%d", s->n);
        mk_from(a, sizeof a, s->lat[0], s->lon[0], s->lat[s->n - 1], s->lon[s->n - 1]);
        mk_add(c, "ENDS", 0, "%s", a);
        if (s->origin.sender[0]) mk_add(c, "FROM", 0, "%s", s->origin.sender);
        break;
    }
    case MK_ME: {
        ls_gps_state_t g;
        ls_gps_get(&g);
        bool live = false;
        if (!mk_h->here(&lat, &lon, &live)) return false;
        snprintf(c->title, sizeof c->title, live ? "YOU" : "HOME");
        snprintf(c->what, sizeof c->what, live ? "GPS" : "SAVED PLACE");
        if (live) {
            const bool imp = ls_units_imperial();
            mk_height(a, sizeof a, g.alt_m);
            mk_add(c, "HEIGHT", 0, "%s", a);
            mk_add(c, "SPEED", 0, "%.1f %s", g.speed_kts * (imp ? 1.15078 : 1.852), imp ? "mph" : "km/h");
            mk_add(c, "SKY", g.sats_used >= 6 ? TUI_GREEN | TUI_BRIGHT : TUI_YELLOW | TUI_BRIGHT, "%u satellites", g.sats_used);
            mk_add(c, "HDOP", 0, "%.1f", g.hdop);
            c->curve = true;
        }
        break;
    }
    case MK_PLACE: snprintf(c->title, sizeof c->title, "PLACE"); break;
    default: return false;
    }
    if (!where) return true;
    if (here && r->kind != MK_ME) {
        mk_from(a, sizeof a, hlat, hlon, lat, lon);
        mk_add(c, "FROM YOU", TUI_CYAN | TUI_BRIGHT, "%s", a);
        if (r->kind == MK_AIR || r->kind == MK_SHIP || r->kind == MK_DRONE) closest(c, c->thing, hlat, hlon, now);
    }
    if (r->kind == MK_PLACE || r->kind == MK_MARK || r->kind == MK_ME) {
        char grid[10];
        mk_add(c, "AT", 0, "%.5f, %.5f", lat, lon);
        if (ls_maidenhead_from(lat, lon, 3, grid, sizeof grid)) mk_add(c, "GRID", 0, "%s", grid);
        ls_suntimes_t sun;
        const time_t t = time(NULL);
        if (t > 1600000000 && ls_suntimes(t, lat, lon, &sun) && sun.rises) {
            clock_words(a, 12, sun.rise);
            clock_words(b, 12, sun.set);
            mk_add(c, "SUN", TUI_YELLOW | TUI_BRIGHT, "%s to %s", a, b);
        }
        /* What this board's own radios have measured there. */
        const ls_overlay *geo = ls_heat();
        geo_here heard[4];
        const int n = geo && geo->here ? geo->here(lat, lon, heard, 4) : 0;
        for (int i = 0; i < n; i++)
            mk_add(c, heard[i].name, TUI_GREEN | TUI_BRIGHT, "%d %s", heard[i].mean / 10, heard[i].unit);
        /* And who is near it. */
        if (r->kind == MK_PLACE && mk_book && mk_hold()) {
            int best = -1;
            double bm = 40000, brg;
            for (int i = 0; i < mk_book->things; i++) {
                const mk_thing *p = &mk_book->thing[i];
                if (p->kind == MK_ME || now - p->last > 900 || fabs(p->lat * 1e-6 - lat) > .4) continue;
                double m;
                ls_geo_bearing_range(lat, lon, p->lat * 1e-6, p->lon * 1e-6, &brg, &m);
                if (m < bm) { bm = m; best = i; }
            }
            if (best >= 0) {
                char far[16];
                mk_range(far, sizeof far, bm);
                mk_add(c, "NEAR", 0, "%s, %s", mk_book->thing[best].name[0] ? mk_book->thing[best].name : "unnamed", far);
            }
            mk_drop();
        }
    }
    return true;
}
