
#include "adsb_state.h"
#include "esp_attr.h"
#include "esp_timer.h"
#include <stdio.h>
#include <string.h>
#include <math.h>
#include <stdlib.h>
#include "ls_cold.h"

#define GATE_WINDOW_US (10 * 1000000LL)

static EXT_RAM_BSS_ATTR adsb_aircraft_t s_aircraft[ADSB_MAX_TRACKED];
static uint32_t        s_selected_icao = 0;
/* Who found no row in the last minute, by address: messages of one are one. */
#define AWAY_N 16
static EXT_RAM_BSS_ATTR struct { uint32_t key, at_s; } s_away[AWAY_N];

/* Written by the decoder, read by the UI. A point is stored before the
   count that publishes it moves, so a reader sees a whole point or none. */
typedef struct {
    adsb_trail_pt_t pt[ADSB_TRAIL_N];
    uint32_t        icao;
    volatile int    head, n;
    int             squawk, squawk_pending;
    /* When each was last heard agreeing, for consumers that must not act on
       an old one. The emergency state is the aircraft-status message's. */
    int64_t         squawk_ts_us, emergency_ts_us;
    uint8_t         emergency, emergency_pending;
} adsb_extra_t;
EXT_RAM_BSS_ATTR static adsb_extra_t s_extra[ADSB_MAX_TRACKED];

static bool s_replay;
void adsb_state_set_replay(bool on) { __atomic_store_n(&s_replay, on, __ATOMIC_RELEASE); }
bool adsb_state_replay(void) { return __atomic_load_n(&s_replay, __ATOMIC_ACQUIRE); }

static int slot_of(const adsb_aircraft_t *a);
static struct { bool known; double lat, lon; } s_here;
void adsb_state_set_here(bool known, double lat, double lon)
{
    s_here.known = false;
    s_here.lat = lat;
    s_here.lon = lon;
    s_here.known = known && isfinite(lat) && isfinite(lon) && fabs(lat) <= 90 && fabs(lon) <= 180;
}
bool adsb_state_here(double *lat, double *lon)
{
    *lat = s_here.lat;
    *lon = s_here.lon;
    return s_here.known && !adsb_state_replay();
}

double adsb_state_nm(double lat1, double lon1, double lat2, double lon2)
{
    const double r = 3.141592653589793 / 180.0, y = sin((lat2 - lat1) * r / 2), x = sin((lon2 - lon1) * r / 2);
    const double h = y * y + cos(lat1 * r) * cos(lat2 * r) * x * x;
    return 2 * 3440.065 * asin(sqrt(h > 1 ? 1 : h));
}
bool adsb_state_beyond(double lat, double lon)
{
    return s_here.known && !s_replay && adsb_state_nm(s_here.lat, s_here.lon, lat, lon) > 400;
}

/* How far it can have gone: its own speed with room to spare, or that of a
   fast jet while it has not said one. A mile more for late clocks. */
static double can_fly_nm(const adsb_aircraft_t *a, int64_t dt, int64_t now)
{
    double kt = 700;
    if (a->velocity_valid && now - a->velocity_ts_us < 60000000) {
        kt = a->velocity * 1.3 + 80;
        if (kt < 200) kt = 200;
    }
    return 1 + kt * (double)(dt < 0 ? 0 : dt) / 3600e6;
}

#define POS_OLD_US  120000000LL     /* after this a position says nothing */
#define POS_CAND_US  30000000LL

bool adsb_state_offer_position(adsb_aircraft_t *a, double lat, double lon, int64_t now, int64_t since, bool unsure)
{
    if (!a || !(lat >= -90 && lat <= 90 && lon >= -180 && lon <= 180)) return false;
    const bool coarse = a->pos_valid && a->pos_from == ADSB_BY_VDL2;    /* nothing to weigh a good one by */
    const bool have = !coarse && a->pos_valid && now >= a->pos_ts_us && now - a->pos_ts_us < POS_OLD_US;
    const bool cand = a->cand_us && now - a->cand_us < POS_CAND_US;
    bool take, moved = false;
    if (have) take = adsb_state_nm(a->lat, a->lon, lat, lon) <= can_fly_nm(a, now - a->pos_ts_us, now);
    else take = !unsure && !adsb_state_beyond(lat, lon);
    if (!take && cand && since > a->cand_us &&
        adsb_state_nm(a->cand_lat, a->cand_lon, lat, lon) <= can_fly_nm(a, now - a->cand_us, now))
        take = moved = true;
    if (!take) {
        if (a->pos_refused < UINT16_MAX) a->pos_refused++;
        /* The one waiting stays until it is old or frames of its own came. */
        if (!cand || since > a->cand_us) {
            a->cand_lat = (float)lat;
            a->cand_lon = (float)lon;
            a->cand_us = now;
        }
        return false;
    }
    /* The way it is said to have come was never flown. */
    if ((moved || coarse) && a->pos_valid) {
        const int slot = slot_of(a);
        if (slot >= 0) s_extra[slot].n = s_extra[slot].head = 0;
    }
    /* A fix on the existing track breaks the run of conflicting reports. */
    a->cand_us = 0;
    a->pos_agreed = have || moved;
    a->lat = (float)lat;
    a->lon = (float)lon;
    a->pos_valid = true;
    a->pos_ts_us = now;
    a->pos_from = ADSB_BY_1090;
    return true;
}

void adsb_state_level(adsb_aircraft_t *a, int band, int kind, int level10)
{
    if (!a || (unsigned)band > 1 || !kind) return;
    if (a->level_kind[band] != kind) a->level10[band] = (int16_t)level10;
    else a->level10[band] = (int16_t)(a->level10[band] + (level10 - a->level10[band]) / 4);
    a->level_kind[band] = (uint8_t)kind;
}

void adsb_state_count(adsb_aircraft_t *a, int64_t now)
{
    if (!a->rate_us || now - a->rate_us > 30000000) { a->rate_us = now; a->rate_n = 0; a->rate10 = 0; }
    a->rate_n++;
    if (now - a->rate_us < 4000000) return;
    a->rate10 = (int16_t)(a->rate_n * 10000000LL / (now - a->rate_us));
    a->rate_us = now;
    a->rate_n = 0;
}
int adsb_state_rate10(const adsb_aircraft_t *a, int64_t now)
{
    return a && now - a->rate_us < 10000000 ? a->rate10 : 0;
}

static int slot_of(const adsb_aircraft_t *a)
{
    const int i = (int)(a - s_aircraft);
    return (i >= 0 && i < ADSB_MAX_TRACKED) ? i : -1;
}

static void extra_reset(int slot, uint32_t icao)
{
    adsb_extra_t *e = &s_extra[slot];
    e->n = 0;
    e->head = 0;
    e->icao = icao;
    e->squawk = e->squawk_pending = 0;
    e->squawk_ts_us = e->emergency_ts_us = 0;
    e->emergency = e->emergency_pending = 0;
}

LS_COLD void adsb_state_init(void)
{
    memset(s_aircraft, 0, sizeof(s_aircraft));
    for (int i = 0; i < ADSB_MAX_TRACKED; i++) extra_reset(i, 0);
    s_selected_icao = 0;
    memset(s_away, 0, sizeof(s_away));
}

adsb_aircraft_t *adsb_state_find_or_create(uint32_t icao)
{
    return adsb_state_find_address(icao, 0);
}

const char *adsb_state_source_label(const adsb_aircraft_t *a, int64_t now)
{
    if (!a) return "--";
    bool modes = (a->sources & 1) && now - a->source_seen_us[0] <= ADSB_FIELD_STALE_US;
    bool uat = (a->sources & 2) && now - a->source_seen_us[1] <= ADSB_FIELD_STALE_US;
    if (modes && uat) return "BOTH";
    if (uat) return "UAT";
    if (modes) return "1090";
    for (int by = ADSB_BY_VDL2; by < ADSB_BY_N; by++)
        if (a->last_seen_us && a->source_seen_us[by] == a->last_seen_us) return by == ADSB_BY_ACARS ? "ACARS" : "VDL2";
    const int radio = a->sources & 3;
    return radio == 3 ? "BOTH*" : radio == 2 ? "UAT*" : "1090*";
}

static bool away_now(int i, uint32_t s) { return s_away[i].key && s - s_away[i].at_s < 60; }
unsigned adsb_state_turned_away(void)
{
    const uint32_t s = (uint32_t)(esp_timer_get_time() / 1000000);
    unsigned n = 0;
    for (int i = 0; i < AWAY_N; i++) n += away_now(i, s);
    return n;
}
static void turned_away(uint32_t key, int64_t now)
{
    const uint32_t s = (uint32_t)(now / 1000000);
    int put = -1;
    for (int i = 0; i < AWAY_N; i++) {
        if (s_away[i].key == key) { s_away[i].at_s = s; return; }
        if (put < 0 && !away_now(i, s)) put = i;
    }
    if (put >= 0) { s_away[put].key = key; s_away[put].at_s = s; }
}
static void has_row(uint32_t key)
{
    for (int i = 0; i < AWAY_N; i++) if (s_away[i].key == key) s_away[i].key = 0;
}

static adsb_aircraft_t *make_room(int64_t now)
{
    adsb_aircraft_t *out = NULL;
    for (int i = 0; i < ADSB_MAX_TRACKED; i++) {
        adsb_aircraft_t *a = &s_aircraft[i];
        const int64_t quiet = now - a->last_seen_us;
        if (quiet < (a->good_msg_count < 3 ? 5000000 : 15000000)) continue;
        if (s_selected_icao && adsb_state_key(a) == s_selected_icao) continue;
        if (!out || a->last_seen_us < out->last_seen_us) out = a;
    }
    return out;
}

adsb_aircraft_t *adsb_state_heard_text(uint32_t icao, const char *reg, const char *flight, int by, int64_t heard)
{
    if ((by != ADSB_BY_ACARS && by != ADSB_BY_VDL2) || adsb_state_replay()) return NULL;
    adsb_aircraft_t *a = NULL;
    if (icao) a = adsb_state_find_address(icao, 0);
    else if (reg && reg[0])
        for (int i = 0; i < ADSB_MAX_TRACKED && !a; i++)
            if (s_aircraft[i].active && !strcmp(s_aircraft[i].reg, reg)) a = &s_aircraft[i];
    if (!a) return NULL;
    if (heard <= a->text_us) return a;                      /* this message is known */
    a->text_us = heard;
    a->sources |= (uint8_t)(1u << by);
    if (heard > a->source_seen_us[by]) a->source_seen_us[by] = heard;
    if (heard > a->last_seen_us) a->last_seen_us = heard;
    if (a->text_msgs < UINT16_MAX) a->text_msgs++;
    if (reg && reg[0]) snprintf(a->reg, sizeof(a->reg), "%s", reg);
    if (flight && flight[0]) snprintf(a->flight, sizeof(a->flight), "%s", flight);
    return a;
}

adsb_aircraft_t *adsb_state_find_address(uint32_t icao, uint8_t qualifier)
{
    if (icao > 0xFFFFFF || qualifier > 5) return NULL;
    /* ADS-B and TIS-B ICAO addresses share an identity. Other address
       namespaces must never alias a 1090 ICAO target with the same bits. */
    if (qualifier == 2) qualifier = 0;
    adsb_aircraft_t *empty = NULL;
    for (int i = 0; i < ADSB_MAX_TRACKED; i++) {
        if (s_aircraft[i].active && s_aircraft[i].icao == icao &&
            s_aircraft[i].address_qualifier == qualifier)
            return &s_aircraft[i];
        if (!s_aircraft[i].active && !empty)
            empty = &s_aircraft[i];
    }
    const uint32_t key = icao | ((uint32_t)qualifier << 24);
    if (!empty && !(empty = make_room(esp_timer_get_time()))) turned_away(key, esp_timer_get_time());
    if (empty) {
        has_row(key);
        memset(empty, 0, sizeof(*empty));
        empty->icao          = icao;
        empty->address_qualifier = qualifier;
        empty->active        = true;
        empty->first_seen_us = esp_timer_get_time();
        for (size_t i = 0; i < sizeof(empty->alt_history) / sizeof(empty->alt_history[0]); i++)
            empty->alt_history[i] = ADSB_ALT_UNKNOWN;
        extra_reset(slot_of(empty), icao);
    }
    return empty;
}

adsb_aircraft_t *adsb_state_update_uat(const uat_fix_t *fix, int64_t now)
{
    if (!fix) return NULL;
    adsb_aircraft_t *a = adsb_state_find_address(fix->address, fix->qualifier);
    if (!a) return NULL;
    if (fix->callsign[0]) memcpy(a->callsign, fix->callsign, sizeof(a->callsign));
    a->uat_qualifier = fix->qualifier;
    a->sources |= 2;
    a->source_seen_us[1] = now;
    a->last_seen_us = now;
    a->msg_count++;
    a->good_msg_count++;
    adsb_state_count(a, now);
    a->rebroadcast = fix->qualifier == 2 || fix->qualifier == 3;
    if (fix->altitude_valid) {
        int delta = abs(fix->altitude - a->altitude);
        if (!a->altitude_valid || delta < 5000 || a->pending_alt == fix->altitude) {
            a->altitude = fix->altitude;
            a->altitude_valid = true;
            a->altitude_ts_us = now;
            a->pending_alt = 0;
            adsb_state_push_altitude(a, a->altitude);
        } else a->pending_alt = fix->altitude;
    }
    if (fix->velocity_valid) {
        a->ns_velocity = fix->ns_velocity;
        a->ew_velocity = fix->ew_velocity;
        int speed = (int)lround(hypot(fix->ns_velocity, fix->ew_velocity));
        if (!a->velocity_valid || abs(speed - a->velocity) < 200 || a->pending_vel == speed) {
            a->velocity = speed;
            a->velocity_valid = true;
            a->velocity_ts_us = now;
            a->pending_vel = 0;
        } else a->pending_vel = speed;
        if (speed) {
            int heading = (int)lround(atan2(fix->ew_velocity, fix->ns_velocity) * (180.0 / 3.141592653589793));
            if (heading < 0) heading += 360;
            if (heading >= 360) heading -= 360;
            int delta = abs(heading - a->heading);
            if (delta > 180) delta = 360 - delta;
            if (!a->heading_valid || delta < 90 || a->pending_hdg == heading) {
                a->heading = heading;
                a->heading_valid = a->heading_is_track = true;
                a->heading_ts_us = now;
                a->pending_hdg = 0;
            } else a->pending_hdg = heading;
        }
    }
    if (fix->vert_rate_valid) {
        if (!a->vert_rate_valid || abs(fix->vert_rate - a->vert_rate) < 2000 || a->pending_vs == fix->vert_rate) {
            a->vert_rate = fix->vert_rate;
            a->vert_rate_valid = true;
            a->vert_rate_ts_us = now;
            a->pending_vs = 0;
        } else a->pending_vs = fix->vert_rate;
    }
    if (fix->position && isfinite(fix->lat) && isfinite(fix->lon) &&
        adsb_state_offer_position(a, fix->lat, fix->lon, now, now, false)) {
        a->pos_from = ADSB_BY_UAT;
        /* NIC 1 to 11: the circle it is sure to be in. */
        static const uint16_t NIC_M[12] = { 0, 37040, 14816, 7408, 3704, 1852, 1111, 370, 185, 75, 25, 8 };
        a->pos_radius_m = fix->nic < 12 ? NIC_M[fix->nic] : 0;
        a->on_ground = fix->airground == 2;
        if (a->on_ground) a->ground_ts_us = now;
        adsb_state_push_position(a);
    }
    return a;
}

const adsb_aircraft_t *adsb_state_get(int slot)
{
    if (slot < 0 || slot >= ADSB_MAX_TRACKED) return NULL;
    return &s_aircraft[slot];
}

int adsb_state_active_count(void)
{
    int n = 0;
    for (int i = 0; i < ADSB_MAX_TRACKED; i++)
        if (s_aircraft[i].active) n++;
    return n;
}

void adsb_state_age_out(int64_t now_us, int64_t timeout_us,
                        void (*on_lost)(adsb_aircraft_t *),
                        void (*on_late_announce)(adsb_aircraft_t *))
{
    for (int i = 0; i < ADSB_MAX_TRACKED; i++) {
        adsb_aircraft_t *a = &s_aircraft[i];
        if (!a->active) continue;

        if (!a->announced && a->good_msg_count >= 1 &&
            (now_us - a->first_seen_us) > GATE_WINDOW_US) {
            a->announced = true;
            if (on_late_announce) on_late_announce(a);
        }

        /* A text comes every few minutes, not twice a second. */
        const bool texts = a->last_seen_us && (a->source_seen_us[ADSB_BY_ACARS] == a->last_seen_us ||
                                               a->source_seen_us[ADSB_BY_VDL2] == a->last_seen_us);
        if (now_us - a->last_seen_us > (texts ? 10 * timeout_us : timeout_us)) {
            if (on_lost) on_lost(a);
            a->active = false;

            if (s_selected_icao == adsb_state_key(a)) s_selected_icao = 0;
        }
    }
}

void adsb_state_push_altitude(adsb_aircraft_t *a, int alt_ft)
{
    if (!a) return;

    a->alt_history[a->alt_history_head] = alt_ft;
    a->alt_history_head = (a->alt_history_head + 1) %
        (sizeof(a->alt_history) / sizeof(a->alt_history[0]));
}

static int find_selected_slot(void)
{
    if (s_selected_icao == 0) return -1;
    for (int i = 0; i < ADSB_MAX_TRACKED; i++) {
        if (s_aircraft[i].active && adsb_state_key(&s_aircraft[i]) == s_selected_icao)
            return i;
    }
    return -1;
}

static int find_first_active(void)
{
    for (int i = 0; i < ADSB_MAX_TRACKED; i++)
        if (s_aircraft[i].active) return i;
    return -1;
}

void adsb_select_set_icao(uint32_t icao)
{
    s_selected_icao = icao;
}

uint32_t adsb_select_get_icao(void)
{

    if (find_selected_slot() < 0) s_selected_icao = 0;
    return s_selected_icao;
}

const adsb_aircraft_t *adsb_select_get(void)
{
    int slot = find_selected_slot();
    if (slot < 0) {

        slot = find_first_active();
        if (slot < 0) return NULL;
        s_selected_icao = adsb_state_key(&s_aircraft[slot]);
    }
    return &s_aircraft[slot];
}

static void select_step(int direction)
{
    int cur = find_selected_slot();
    if (cur < 0) {

        cur = (direction > 0) ? -1 : ADSB_MAX_TRACKED;
    }
    for (int n = 0; n < ADSB_MAX_TRACKED; n++) {
        cur = (cur + direction + ADSB_MAX_TRACKED) % ADSB_MAX_TRACKED;
        if (s_aircraft[cur].active) {
            s_selected_icao = adsb_state_key(&s_aircraft[cur]);
            return;
        }
    }

    s_selected_icao = 0;
}

void adsb_select_next(void) { select_step(+1); }
void adsb_select_prev(void) { select_step(-1); }

void adsb_select_index(int *out_index, int *out_total)
{
    int total = 0, idx = -1;
    int sel = find_selected_slot();
    for (int i = 0; i < ADSB_MAX_TRACKED; i++) {
        if (!s_aircraft[i].active) continue;
        if (i == sel) idx = total;
        total++;
    }
    if (out_index) *out_index = idx;
    if (out_total) *out_total = total;
}

#include "../../../apps/tui/geo/ls_geo.h"
void adsb_state_push_position(adsb_aircraft_t *a)
{
    const int slot = a ? slot_of(a) : -1;
    if (slot < 0 || !a->pos_valid) return;
#if defined(ESP_PLATFORM) && LS_HAS_CARTOCORE
    /* Positions enter here after decode, before trail thinning. */
    if(a->pos_ts_us>0 && a->sources && !adsb_state_replay()) {
        static EXT_RAM_BSS_ATTR int64_t sampled[ADSB_MAX_TRACKED];
        if(sampled[slot]!=a->pos_ts_us) {
            sampled[slot]=a->pos_ts_us;
            ls_geo_feed(GEO_SERIES(GEO_AIR,a->altitude/5000,
                        a->source_seen_us[1]>a->source_seen_us[0]?978:1090),
                        a->lat,a->lon,0,GEO_TARGET);
        }
    }
#endif
    adsb_extra_t *e = &s_extra[slot];
    if (e->icao != a->icao) extra_reset(slot, a->icao);
    if (e->n > 0) {
        const adsb_trail_pt_t *last = &e->pt[(e->head + ADSB_TRAIL_N - 1) % ADSB_TRAIL_N];
        if (a->pos_ts_us - last->ts_us < ADSB_TRAIL_GAP_US) return;
    }
    e->pt[e->head] = (adsb_trail_pt_t){ a->lat, a->lon, a->altitude, a->pos_ts_us };
    e->head = (e->head + 1) % ADSB_TRAIL_N;
    if (e->n < ADSB_TRAIL_N) e->n++;
}

int adsb_state_trail(int slot, adsb_trail_pt_t *out, int max)
{
    if (slot < 0 || slot >= ADSB_MAX_TRACKED || !out || max <= 0) return 0;
    const adsb_extra_t *e = &s_extra[slot];
    if (!s_aircraft[slot].active || e->icao != s_aircraft[slot].icao) return 0;
    const int n = e->n < max ? e->n : max;
    const int head = e->head;
    for (int i = 0; i < n; i++)
        out[i] = e->pt[(head - n + i + 2 * ADSB_TRAIL_N) % ADSB_TRAIL_N];
    return n;
}

void adsb_state_set_squawk(adsb_aircraft_t *a, int code)
{
    const int slot = a ? slot_of(a) : -1;
    if (slot < 0 || code < 0 || code > 7777) return;
    adsb_extra_t *e = &s_extra[slot];
    if (e->icao != a->icao) extra_reset(slot, a->icao);
    if (code == e->squawk) {
        e->squawk_pending = 0;
        if (code) e->squawk_ts_us = esp_timer_get_time();
        return;
    }
    if (code == e->squawk_pending) {
        e->squawk = code;
        e->squawk_pending = 0;
        e->squawk_ts_us = esp_timer_get_time();
    }
    else e->squawk_pending = code;
}

void adsb_state_set_emergency(adsb_aircraft_t *a, int state)
{
    const int slot = a ? slot_of(a) : -1;
    if (slot < 0 || state < 0 || state > 6) return;   /* 7 is reserved */
    adsb_extra_t *e = &s_extra[slot];
    if (e->icao != a->icao) extra_reset(slot, a->icao);
    if (state == e->emergency) {
        e->emergency_pending = 0;
        if (state) e->emergency_ts_us = esp_timer_get_time();
        return;
    }
    /* Two agreeing reports, as for the Mode A code; the pending state is
       held plus one so that zero can mean none. */
    if (state + 1 == e->emergency_pending) {
        e->emergency = (uint8_t)state;
        e->emergency_pending = 0;
        e->emergency_ts_us = esp_timer_get_time();
    }
    else e->emergency_pending = (uint8_t)(state + 1);
}

int adsb_state_emergency(int slot, int64_t *ts_us)
{
    if (ts_us) *ts_us = 0;
    if (slot < 0 || slot >= ADSB_MAX_TRACKED) return 0;
    if (!s_aircraft[slot].active || s_extra[slot].icao != s_aircraft[slot].icao) return 0;
    if (ts_us) *ts_us = s_extra[slot].emergency_ts_us;
    return s_extra[slot].emergency;
}

int adsb_state_squawk_at(int slot, int64_t *ts_us)
{
    if (ts_us) *ts_us = 0;
    if (slot < 0 || slot >= ADSB_MAX_TRACKED) return 0;
    if (!s_aircraft[slot].active || s_extra[slot].icao != s_aircraft[slot].icao) return 0;
    if (ts_us) *ts_us = s_extra[slot].squawk_ts_us;
    return s_extra[slot].squawk;
}

int adsb_state_squawk(int slot)
{
    if (slot < 0 || slot >= ADSB_MAX_TRACKED) return 0;
    if (!s_aircraft[slot].active || s_extra[slot].icao != s_aircraft[slot].icao) return 0;
    return s_extra[slot].squawk;
}

int adsb_state_accuracy_m(const adsb_aircraft_t *a)
{
    static const uint16_t NACP_M[12] = { 0, 18520, 7408, 3704, 1852, 926, 556, 185, 93, 30, 10, 3 };
    return a->nacp > 0 && a->nacp < 12 ? NACP_M[a->nacp] : a->pos_radius_m;
}
