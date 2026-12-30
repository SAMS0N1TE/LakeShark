
#include "../../core/ls_mem_plain.h"
#include "adsb_decode.h"
#include "adsb_state.h"
#include "mode-s.h"
#include "event_bus.h"
#include "perf.h"
#include "audio_events.h"
#include "plane_audio.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "esp_attr.h"
#include <string.h>
#include <math.h>
#include <stdlib.h>
#include "ls_cold.h"
#include "../../../../app-sdk/lib/lap_air_window.h"
#include "freertos/FreeRTOS.h"

static portMUX_TYPE s_window_lock = portMUX_INITIALIZER_UNLOCKED;
static EXT_RAM_BSS_ATTR lap_air_window_t s_window;
static bool s_measuring;

void adsb_window_read(bool start, adsb_window_t *out)
{
    portENTER_CRITICAL(&s_window_lock);
    const int64_t now = esp_timer_get_time();
    if (start) {
        lap_air_window_start(&s_window, now, 60000000);
        __atomic_store_n(&s_measuring, true, __ATOMIC_RELEASE);
    }
    const int64_t elapsed = now - s_window.start_us;
    const bool done = s_window.duration_us && elapsed >= s_window.duration_us;
    if (done) __atomic_store_n(&s_measuring, false, __ATOMIC_RELEASE);
    *out = (adsb_window_t){done ? s_window.duration_us : s_window.duration_us ? (uint32_t)elapsed : 0,
                           s_window.good, s_window.distinct, s_window.overflow};
    portEXIT_CRITICAL(&s_window_lock);
}

static void count_frame(const struct mode_s_msg *mm)
{
    if (!__atomic_load_n(&s_measuring, __ATOMIC_ACQUIRE)) return;
    uint32_t id = ((uint32_t)mm->aa1 << 16) | ((uint32_t)mm->aa2 << 8) | mm->aa3;
    if (mm->msgtype == 18 && (!mm->me_ok || mm->addr_nonicao)) id = 0;
    const int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&s_window_lock);
    lap_air_window_add(&s_window, now, id);
    if (now >= s_window.start_us + s_window.duration_us)
        __atomic_store_n(&s_measuring, false, __ATOMIC_RELEASE);
    portEXIT_CRITICAL(&s_window_lock);
}


static const char *TAG = "adsb_decode";

#define GATE_MIN_MSGS         3
#define GATE_WINDOW_US        (10 * 1000000LL)
#define GATE_CRC_SHAKY_NUMER  1
#define GATE_CRC_SHAKY_DENOM  2
#define LOST_TIMEOUT_US       (120 * 1000000LL)

static EXT_RAM_BSS_ATTR mode_s_t s_state;
static uint16_t *s_mag_buf     = NULL;
static int       s_mag_buf_len = 0;
/* One long frame plus the sample phase correction looks behind. */
#define ADSB_MAG_TAIL 241
static int s_mag_carry, s_mag_start;

void adsb_decode_reset_stream(void)
{
    s_mag_carry = s_mag_start = 0;
}

static int cpr_nl(double lat)
{
    if (lat < 0) lat = -lat;
    if (lat < 10.47047130) return 59;
    if (lat < 14.82817437) return 58;
    if (lat < 18.18626357) return 57;
    if (lat < 21.02939493) return 56;
    if (lat < 23.54504487) return 55;
    if (lat < 25.82924707) return 54;
    if (lat < 27.93898710) return 53;
    if (lat < 29.91135686) return 52;
    if (lat < 31.77209708) return 51;
    if (lat < 33.53993436) return 50;
    if (lat < 35.22899598) return 49;
    if (lat < 36.85025108) return 48;
    if (lat < 38.41241892) return 47;
    if (lat < 39.92256684) return 46;
    if (lat < 41.38651832) return 45;
    if (lat < 42.80914012) return 44;
    if (lat < 44.19454951) return 43;
    if (lat < 45.54626723) return 42;
    if (lat < 46.86733252) return 41;
    if (lat < 48.16039128) return 40;
    if (lat < 49.42776439) return 39;
    if (lat < 50.67150166) return 38;
    if (lat < 51.89342469) return 37;
    if (lat < 53.09516153) return 36;
    if (lat < 54.27817472) return 35;
    if (lat < 55.44378444) return 34;
    if (lat < 56.59318756) return 33;
    if (lat < 57.72747354) return 32;
    if (lat < 58.84763776) return 31;
    if (lat < 59.95459277) return 30;
    if (lat < 61.04917774) return 29;
    if (lat < 62.13216659) return 28;
    if (lat < 63.20427479) return 27;
    if (lat < 64.26616523) return 26;
    if (lat < 65.31845310) return 25;
    if (lat < 66.36171008) return 24;
    if (lat < 67.39646774) return 23;
    if (lat < 68.42322022) return 22;
    if (lat < 69.44242631) return 21;
    if (lat < 70.45451075) return 20;
    if (lat < 71.45986473) return 19;
    if (lat < 72.45884545) return 18;
    if (lat < 73.45177442) return 17;
    if (lat < 74.43893416) return 16;
    if (lat < 75.42056257) return 15;
    if (lat < 76.39684391) return 14;
    if (lat < 77.36789461) return 13;
    if (lat < 78.33374083) return 12;
    if (lat < 79.29428225) return 11;
    if (lat < 80.24923213) return 10;
    if (lat < 81.19801349) return 9;
    if (lat < 82.13956981) return 8;
    if (lat < 83.07199445) return 7;
    if (lat < 83.99173563) return 6;
    if (lat < 84.89166191) return 5;
    if (lat < 85.75541621) return 4;
    if (lat < 86.53536998) return 3;
    if (lat <= 87.00000000) return 2;
    return 1;
}


static int cpr_mod(int a, int b)
{
    if (b <= 0) return 0;
    const int r = a % b;
    return r < 0 ? r + b : r;
}

/* The same, for the fractional reference terms in a local decode. */
static double cpr_fmod_pos(double a, double b)
{
    const double r = fmod(a, b);
    return r < 0.0 ? r + b : r;
}


#define CPR_LOCAL_MAX_AGE_US 60000000LL
#define CPR_LOCAL_MAX_NM     60.0
#define CPR_GROUND_MAX_NM    30.0    /* a ground zone is 90 miles high */


/* `turn` is 360 in the air; on the ground the zones are a quarter as large. */
static bool cpr_decode_local(double turn, double ref_lat, double ref_lon,
                             int raw_lat, int raw_lon, bool odd,
                             double *out_lat, double *out_lon)
{
    const double dlat = turn / (odd ? 59.0 : 60.0);
    const double clat = raw_lat / 131072.0;
    const double clon = raw_lon / 131072.0;

    const double j = floor(ref_lat / dlat) +
                     floor(0.5 + cpr_fmod_pos(ref_lat, dlat) / dlat - clat);
    const double lat = dlat * (j + clat);
    if (!(lat >= -90.0 && lat <= 90.0)) return false;

    int nl = cpr_nl(lat);
    int ni = odd ? nl - 1 : nl;
    if (ni < 1) ni = 1;

    const double dlon = turn / ni;
    const double m = floor(ref_lon / dlon) +
                     floor(0.5 + cpr_fmod_pos(ref_lon, dlon) / dlon - clon);
    double lon = dlon * (m + clon);
    if (lon >= 180.0)  lon -= 360.0;
    if (lon < -180.0)  lon += 360.0;
    if (!(lon >= -180.0 && lon <= 180.0)) return false;

    const double rad = M_PI / 180.0;
    const double dy = (lat - ref_lat) * rad;
    const double dx = (lon - ref_lon) * rad;
    double h = sin(dy / 2.0) * sin(dy / 2.0) +
               cos(lat * rad) * cos(ref_lat * rad) *
               sin(dx / 2.0) * sin(dx / 2.0);
    if (h > 1.0) h = 1.0;
    if (2.0 * 3440.065 * asin(sqrt(h)) > (turn < 360.0 ? CPR_GROUND_MAX_NM : CPR_LOCAL_MAX_NM)) return false;

    *out_lat = lat;
    *out_lon = lon;
    return true;
}

/* Where an even and an odd report say it is, without knowing anything else. */
static bool cpr_decode(const adsb_aircraft_t *a, double *out_lat, double *out_lon)
{
    if (!a->cpr_even.valid || !a->cpr_odd.valid) return false;
    int64_t dt = a->cpr_even.ts_us - a->cpr_odd.ts_us;
    if (dt < 0) dt = -dt;
    if (dt > 10000000LL) return false;

    double rlat0 = a->cpr_even.raw_lat / 131072.0;
    double rlat1 = a->cpr_odd.raw_lat  / 131072.0;
    double rlon0 = a->cpr_even.raw_lon / 131072.0;
    double rlon1 = a->cpr_odd.raw_lon  / 131072.0;

    double dlat0 = 360.0 / 60.0;
    double dlat1 = 360.0 / 59.0;
    int    j     = (int)floor(59.0 * rlat0 - 60.0 * rlat1 + 0.5);

    double lat0 = dlat0 * (cpr_mod(j, 60) + rlat0);
    double lat1 = dlat1 * (cpr_mod(j, 59) + rlat1);
    if (lat0 >= 270.0) lat0 -= 360.0;
    if (lat1 >= 270.0) lat1 -= 360.0;
    if (cpr_nl(lat0) != cpr_nl(lat1)) return false;

    
    bool even_newer = a->cpr_even.ts_us >= a->cpr_odd.ts_us;
    double lat  = even_newer ? lat0 : lat1;
    double rlon = even_newer ? rlon0 : rlon1;
    int    nl   = cpr_nl(lat);
    int    ni   = even_newer ? nl : nl - 1;
    if (ni < 1) ni = 1;

    int    m   = (int)floor(rlon0 * (nl - 1) - rlon1 * nl + 0.5);
    double lon = (360.0 / ni) * (cpr_mod(m, ni) + rlon);
    if (lon >= 180.0)  lon -= 360.0;
    if (lon < -180.0)  lon += 360.0;

    
    if (!(lat >= -90.0 && lat <= 90.0 && lon >= -180.0 && lon <= 180.0))
        return false;

    *out_lat = lat;
    *out_lon = lon;
    return true;
}

/* One report in the air. The aircraft's own last place reads it first: motion
   between an even and an odd report can make a valid pair read as another zone.
   The pair is read too. If it keeps saying something else, the last place was
   the wrong one. */
static bool air_position(adsb_aircraft_t *a, const struct mode_s_msg *mm, int64_t now)
{
    double lat = 0, lon = 0, plat = 0, plon = 0;
    const bool pair = cpr_decode(a, &plat, &plon);
    const int64_t since = a->cpr_even.ts_us < a->cpr_odd.ts_us ? a->cpr_even.ts_us : a->cpr_odd.ts_us;
    if (a->pos_valid && now >= a->pos_ts_us && now - a->pos_ts_us < CPR_LOCAL_MAX_AGE_US &&
        cpr_decode_local(360.0, a->lat, a->lon, mm->raw_latitude, mm->raw_longitude, mm->fflag != 0, &lat, &lon)) {
        if (!pair || adsb_state_nm(lat, lon, plat, plon) < 0.5) {
            if (adsb_state_offer_position(a, lat, lon, now, now, false)) return true;
        } else if (!(a->cand_us && since > a->cand_us && now - a->cand_us < 30000000 &&
                     adsb_state_nm(a->cand_lat, a->cand_lon, plat, plon) < 5)) {
            /* They read one report and differ. The pair's place waits. */
            if (adsb_state_offer_position(a, lat, lon, now, now, false)) {
                a->pos_agreed = false;
                if (!a->cand_us || since > a->cand_us) { a->cand_lat = (float)plat; a->cand_lon = (float)plon; a->cand_us = now; }
                return true;
            }
        }
    }
    return pair && adsb_state_offer_position(a, plat, plon, now, since, a->cpr_even.repaired || a->cpr_odd.repaired);
}

/* One on the ground: the code repeats every 90 miles, so it needs a place to
   start from, its own last one or the receiver's. */
static bool ground_position(adsb_aircraft_t *a, const struct mode_s_msg *mm, int64_t now)
{
    double lat, lon, hlat, hlon;
    const bool own = a->pos_valid && now >= a->pos_ts_us && now - a->pos_ts_us < 10 * CPR_LOCAL_MAX_AGE_US;
    if (own) { hlat = a->lat; hlon = a->lon; }
    else if (!adsb_state_here(&hlat, &hlon)) return false;
    return cpr_decode_local(90.0, hlat, hlon, mm->raw_latitude, mm->raw_longitude, mm->fflag != 0, &lat, &lon) &&
           adsb_state_offer_position(a, lat, lon, now, now, !own || mm->errorbit >= 0);
}

/* The circle the type code promises, metres; 0 for "not said". */
static int type_radius(int tc)
{
    static const uint16_t AIR[10] = { 8, 25, 185, 370, 926, 1852, 3704, 14816, 37040, 0 };
    static const uint16_t GROUND[4] = { 8, 25, 185, 0 };
    if (tc >= 9 && tc <= 18) return AIR[tc - 9];
    if (tc >= 5 && tc <= 8) return GROUND[tc - 5];
    return tc == 20 ? 8 : tc == 21 ? 25 : 0;
}

static void say(audio_evt_kind_t kind, uint32_t icao, const char *callsign, bool shaky)
{
    if (!adsb_state_replay()) audio_events_publish(kind, icao, callsign, shaky);
}

static void emit_contact_event(evt_kind_t kind, const adsb_aircraft_t *a, bool shaky)
{
    if (adsb_state_replay()) return;
    evt_contact_t c = {
        .icao        = a->icao,
        .altitude    = a->altitude,
        .velocity    = a->velocity,
        .heading     = a->heading,
        .lat         = a->lat,
        .lon         = a->lon,
        .pos_valid   = a->pos_valid,
        .vert_rate   = a->vert_rate,
        .crc_shaky   = shaky,
    };
    if (a->callsign[0]) {
        memcpy(c.callsign, a->callsign, sizeof(c.callsign) - 1);
        c.callsign[sizeof(c.callsign) - 1] = '\0';
    }
    event_bus_publish_contact(kind, "ADS-B", &c);
}

static void on_lost(adsb_aircraft_t *a)
{
    if (a->announced) {
        say(AUDIO_EVT_LOST_CONTACT, a->icao, a->callsign, false);
    }
    emit_contact_event(EVT_CONTACT_LOST, a, false);
}

static void on_late_announce(adsb_aircraft_t *a)
{
    say(AUDIO_EVT_NEW_CONTACT, a->icao, a->callsign, true);
    emit_contact_event(EVT_CONTACT_CONFIRMED, a, true);
}


static void on_msg(mode_s_t *self, struct mode_s_msg *mm)
{
    (void)self;
    if (mm->signal) {
        /* Full scale is a mean magnitude of 127.5 a side, 360 steps each. */
        mm->level10 = (int)lround(200.0 * log10(mm->signal / (4.0 * 127.5 * 360.0)));
        mm->have_level = 2;
    }
    adsb_decode_on_message(mm);
}

static void (*s_tap)(air_frame_t *, int64_t);
void adsb_decode_tap(void (*tap)(air_frame_t *, int64_t)) { __atomic_store_n(&s_tap, tap, __ATOMIC_RELEASE); }
static void tap(air_frame_t *f)
{
    void (*to)(air_frame_t *, int64_t) = __atomic_load_n(&s_tap, __ATOMIC_ACQUIRE);
    if (to && !adsb_state_replay()) to(f, esp_timer_get_time());
}
static void tap_modes(const struct mode_s_msg *mm)
{
    air_frame_t f = { .band = LAP_AIR_BAND_1090, .n = (uint8_t)(mm->msgbits / 8),
                      .level10 = mm->have_level ? (int16_t)mm->level10 : LAP_AIR_LEVEL_NONE,
                      .flags = (uint8_t)((mm->have_level == 2 ? LAP_AIR_F_DBFS : 0) | (mm->errorbit >= 0 ? LAP_AIR_F_REPAIRED : 0)) };
    if (f.n > MODE_S_LONG_MSG_BYTES) return;
    memcpy(f.data, mm->msg, f.n);
    /* As received: a repaired bit is put back, so a replay repairs it again and
       trusts the frame no more than the first time. */
    if (mm->errorbit >= 0 && mm->errorbit < f.n * 8) f.data[mm->errorbit / 8] ^= (uint8_t)(0x80 >> mm->errorbit % 8);
    else if (mm->errorbit >= 0) return;
    tap(&f);
}

void adsb_decode_on_message(struct mode_s_msg *mm)
{

    uint32_t icao = ((uint32_t)mm->aa1 << 16) |
                    ((uint32_t)mm->aa2 <<  8) |
                     (uint32_t)mm->aa3;

    if (!mm->crcok) {
        perf_count_msg_bad();
        return;
    }
    perf_count_msg_good();
    perf_mark_good_msg(esp_timer_get_time());
    tap_modes(mm);

    /* A DF18 whose layout is not decoded, or whose address is not an ICAO
       one, is a good frame but not an aircraft in the ICAO-keyed table: a
       non-ICAO address could belong to a different airframe than the ICAO
       address with the same bits. */
    if (mm->msgtype == 18 && (!mm->me_ok || mm->addr_nonicao))
        return;

    adsb_aircraft_t *a = adsb_state_find_or_create(icao);
    if (!a) return;

    int64_t now = esp_timer_get_time();
    if (a->msg_count == 0)
        emit_contact_event(EVT_CONTACT_NEW, a, false);

    a->last_seen_us = now;
    a->sources |= 1;
    a->source_seen_us[0] = now;
    a->msg_count++;
    a->good_msg_count++;
    adsb_state_count(a, now);
    adsb_state_level(a, 0, mm->have_level, mm->level10);

    if (mm->msgtype == 11) {
        a->mt_df11++;
    } else if (mm->me_ok) {
        /* DF17, and DF18 where it is laid out the same. They share the DF17
           counters. */
        a->rebroadcast = mm->rebroadcast ? 1 : 0;
        if (mm->metype >= 1 && mm->metype <= 4) {
            a->mt_df17_id++;
            /* Kept for the detail page: what kind of aircraft the
               transponder says it is. The low three bits of the first ME
               byte are the category within the set the type code names. */
            a->emitter_tc = (uint8_t)mm->metype;
            a->emitter_ca = (uint8_t)mm->mesub;
        }
        else if (mm->metype >= 5 && mm->metype <= 22 && mm->metype != 19) a->mt_df17_pos++;
        else if (mm->metype == 19) a->mt_df17_vel++;
        else if (mm->metype == 31 && mm->adsb_version >= 0) {
            a->mt_other++;
            a->version = (uint8_t)mm->adsb_version;
            a->nacp = (uint8_t)mm->nacp;
        }
        else                                            a->mt_other++;
        if (mm->emergency_ok) {
            adsb_state_set_emergency(a, mm->emergency_state);
            if (mm->status_identity) adsb_state_set_squawk(a, mm->status_identity);
        }
    } else if (mm->msgtype == 4 || mm->msgtype == 5 ||
               mm->msgtype == 20 || mm->msgtype == 21) {
        a->mt_surv++;
        /* Identity replies carry the Mode A code where altitude replies
           carry altitude. */
        if (mm->msgtype == 5 || mm->msgtype == 21) adsb_state_set_squawk(a, mm->identity);
    } else {
        a->mt_other++;
    }

    bool had_callsign = (a->callsign[0] != '\0');
    plane_category_t prev_cat = plane_classify(a->icao,
                                               had_callsign ? a->callsign : NULL);

    if (mm->flight[0]) {
        char cand[9];
        strncpy(cand, mm->flight, 8);
        cand[8] = '\0';
        for (int i = 7; i >= 0 && cand[i] == ' '; i--) cand[i] = '\0';

        int len = (int)strlen(cand);
        bool valid = (len >= 3 && len <= 8 && cand[0] != ' ');
        bool has_digit = false;
        bool has_letter = false;
        for (int i = 0; cand[i] && valid; i++) {
            char c = cand[i];
            if (c == '?' || c == ' ') { valid = false; break; }
            if (c >= 'A' && c <= 'Z')      has_letter = true;
            else if (c >= '0' && c <= '9') has_digit  = true;
            else                            valid     = false;
        }

        if (valid && !has_letter) valid = false;
        (void)has_digit;

        if (valid) {
            static char     pending_cand[9];
            static uint32_t pending_icao;

            if (a->callsign[0] == '\0') {

                strcpy(a->callsign, cand);
                emit_contact_event(EVT_CONTACT_IDENT, a, false);
            } else if (strcmp(a->callsign, cand) != 0) {

                if (pending_icao == icao && strcmp(pending_cand, cand) == 0) {
                    strcpy(a->callsign, cand);
                    pending_icao = 0;
                    pending_cand[0] = '\0';
                    emit_contact_event(EVT_CONTACT_IDENT, a, false);
                } else {
                    strncpy(pending_cand, cand, 8);
                    pending_cand[8] = '\0';
                    pending_icao = icao;
                }
            } else {

                if (pending_icao == icao) {
                    pending_icao = 0;
                    pending_cand[0] = '\0';
                }
            }
        }
    }

    /* Satellite height is hundreds of feet off the pressure altitude every
       other aircraft gives: taken only from one that gives no other. */
    if (mm->altitude_is_valid && (!mm->gnss_height || !a->altitude_valid || now - a->altitude_ts_us > 60000000)) {
        int v = mm->altitude;
        if (v >= -1000 && v <= 60000) {
            int prev = a->altitude;
            int delta = v > prev ? v - prev : prev - v;
            if (!a->altitude_valid || delta < 5000 || a->pending_alt == v) {
                a->altitude = v;
                a->altitude_valid = true;
                a->altitude_ts_us = now;
                a->pending_alt = 0;

                adsb_state_push_altitude(a, v);
            } else {
                a->pending_alt = v;
            }
        }
    }
    if (mm->heading_is_valid) {
        int v = mm->heading;
        if (v >= 0 && v <= 359) {
            int prev = a->heading;
            int delta = v > prev ? v - prev : prev - v;
            if (delta > 180) delta = 360 - delta;
            if (!a->heading_valid || delta < 90 || a->pending_hdg == v) {
                a->heading = v;
                a->heading_valid = true;
                a->heading_is_track = mm->heading_is_track;
                a->heading_ts_us = now;
                a->pending_hdg = 0;
            } else {
                a->pending_hdg = v;
            }
        }
    }
    if (mm->velocity_is_valid) {
        int v = mm->velocity;
        if (v >= 0 && v <= 6000) {
            int prev = a->velocity;
            int delta = v > prev ? v - prev : prev - v;
            if (!a->velocity_valid || delta < 200 || a->pending_vel == v) {
                a->velocity = v;
                a->velocity_valid = true;
                a->velocity_ts_us = now;
                a->pending_vel = 0;
            } else {
                a->pending_vel = v;
            }
        }
    }
    if (mm->ew_is_valid) {
        int v = mm->ew_dir ? -mm->ew_velocity : mm->ew_velocity;
        if (v >= -6000 && v <= 6000) a->ew_velocity = v;
    }
    if (mm->ns_is_valid) {
        int v = mm->ns_dir ? -mm->ns_velocity : mm->ns_velocity;
        if (v >= -6000 && v <= 6000) a->ns_velocity = v;
    }
    if (mm->vert_rate_is_valid) {
        int v = mm->vert_rate_sign ? -mm->vert_rate : mm->vert_rate;

        if (v >= -10000 && v <= 10000) {
            int prev = a->vert_rate;
            int delta = v > prev ? v - prev : prev - v;
            if (!a->vert_rate_valid || delta < 2000 || a->pending_vs == v) {
                a->vert_rate = v;
                a->vert_rate_valid = true;
                a->vert_rate_ts_us = now;
                a->pending_vs = 0;
            } else {
                a->pending_vs = v;
            }
        }
    }

    if (mm->airspeed_is_valid) {
        a->airspeed = mm->airspeed;
        a->airspeed_type = mm->airspeed_type;
        a->airspeed_valid = true;
        a->airspeed_ts_us = now;
    }

    if (!a->announced) {
        int64_t wall_age = now - a->first_seen_us;
        if (a->good_msg_count >= GATE_MIN_MSGS && wall_age <= GATE_WINDOW_US) {
            int total_local = perf_get_crc_good() + perf_get_crc_err();
            bool shaky = total_local > 0 &&
                (perf_get_crc_err() * GATE_CRC_SHAKY_DENOM) >
                (total_local       * GATE_CRC_SHAKY_NUMER);
            a->announced = true;
            say(AUDIO_EVT_NEW_CONTACT, icao, a->callsign, shaky);
            emit_contact_event(EVT_CONTACT_CONFIRMED, a, shaky);
        } else if (wall_age > GATE_WINDOW_US) {
            a->announced = true;
            say(AUDIO_EVT_NEW_CONTACT, icao, a->callsign, true);
        }
    } else if (mm->flight[0]) {

        plane_category_t new_cat = plane_classify(a->icao, a->callsign);
        if (prev_cat == PLANE_UNKNOWN && new_cat != PLANE_UNKNOWN)
            say(AUDIO_EVT_NEW_CONTACT, icao, a->callsign, false);
    }

    
    if (mm->me_ok && mm->metype >= 5 && mm->metype <= 22 && mm->metype != 19) {
        const int64_t ts = esp_timer_get_time();
        const bool was_valid = a->pos_valid;
        bool got;
        if (mm->on_ground) {
            got = ground_position(a, mm, ts);
            a->on_ground = true;
            a->ground_ts_us = ts;
            /* Its next report in the air is no pair with one from before. */
            a->cpr_even.valid = a->cpr_odd.valid = false;
        } else {
            const adsb_cpr_frame_t one = { mm->raw_latitude, mm->raw_longitude, ts, true, mm->errorbit >= 0 };
            if (mm->fflag == 0) a->cpr_even = one;
            else a->cpr_odd = one;
            a->on_ground = false;
            got = air_position(a, mm, ts);
        }
        if (got) {
            a->pos_radius_m = type_radius(mm->metype);
            perf_mark_position(ts);
            adsb_state_push_position(a);
        }
        if (got && !was_valid) {
            if (a->announced) {
                say(AUDIO_EVT_POSITION, icao, a->callsign, false);
                emit_contact_event(EVT_CONTACT_POSITION, a, false);
            }
        }
    }

    if (mm->me_ok) {
        if (mm->metype != 19 && mm->altitude_is_valid)
            emit_contact_event(EVT_CONTACT_ALTITUDE, a, false);
        else if (mm->metype == 19 && mm->velocity_is_valid)
            emit_contact_event(EVT_CONTACT_VELOCITY, a, false);
    }

    perf_set_active_count(adsb_state_active_count());
}

void adsb_decode_on_uat(const uat_fix_t *fix)
{
    int64_t now = esp_timer_get_time();
    if (fix && fix->raw_n) {
        air_frame_t f = { .band = LAP_AIR_BAND_978, .n = fix->raw_n, .level10 = LAP_AIR_LEVEL_NONE };
        memcpy(f.data, fix->raw, fix->raw_n);
        tap(&f);
    }
    adsb_aircraft_t *a = adsb_state_update_uat(fix, now);
    if (!a) return;
    perf_count_msg_good();
    perf_mark_good_msg(now);
    if (a->msg_count == 1) emit_contact_event(EVT_CONTACT_NEW, a, false);
    if (!a->announced && a->good_msg_count >= GATE_MIN_MSGS) {
        a->announced = true;
        say(AUDIO_EVT_NEW_CONTACT, a->icao, a->callsign, false);
        emit_contact_event(EVT_CONTACT_CONFIRMED, a, false);
    }
    if (fix->position) perf_mark_position(now);
    perf_set_active_count(adsb_state_active_count());
}

void adsb_on_sample(uint8_t *iq, int len)
{
    if (!iq || len <= 0) return;
    int mag_len = len / 2;
    int total = s_mag_carry + mag_len;

    if (!s_mag_buf || s_mag_buf_len < total) {
        uint16_t *next = ls_mem_plain(heap_caps_malloc((mag_len + ADSB_MAG_TAIL) * sizeof(uint16_t),
                                          MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (!next) next = malloc((mag_len + ADSB_MAG_TAIL) * sizeof(uint16_t));
        if (!next) {
            ESP_LOGE(TAG, "OOM mag buffer");
            adsb_decode_reset_stream();
            return;
        }
        if (s_mag_carry) memcpy(next, s_mag_buf, s_mag_carry * sizeof(uint16_t));
        heap_caps_free(s_mag_buf);
        s_mag_buf = next;
        s_mag_buf_len = mag_len + ADSB_MAG_TAIL;
    }

    mode_s_compute_magnitude_vector(iq, s_mag_buf + s_mag_carry, mag_len * 2);

    uint32_t sum = 0, peak = 0;
    int samples = (mag_len + 15) / 16;
    if (samples > 0) {
        for (int i = 0; i < mag_len; i += 16) {
            sum += s_mag_buf[s_mag_carry + i];
            if (s_mag_buf[s_mag_carry + i] > peak) peak = s_mag_buf[s_mag_carry + i];
        }
        perf_set_mag((int)(sum / samples), (int)peak);
    }

#ifdef CONFIG_ENABLE_TUI
    extern void tui_waterfall_push(const uint16_t *mag, int mag_len);
    tui_waterfall_push(s_mag_buf + s_mag_carry, mag_len);
#endif

    uint32_t next = mode_s_detect_from(&s_state, s_mag_buf, total, s_mag_start, on_msg);
    int keep = next > 0 ? (int)next - 1 : 0;
    s_mag_carry = total - keep;
    s_mag_start = next > 0 ? 1 : 0;
    memmove(s_mag_buf, s_mag_buf + keep, s_mag_carry * sizeof(uint16_t));
}

static int s_last_rssi = ADSB_RSSI_NONE;

adsb_frame_result_t adsb_on_bytes(const uint8_t *msg, int nbytes, int level10, int have_level)
{
    uint8_t buf[MODE_S_LONG_MSG_BYTES] = { 0 };
    struct mode_s_msg mm;

    if (!msg || (nbytes != MODE_S_LONG_MSG_BYTES && nbytes != MODE_S_LONG_MSG_BYTES / 2))
        return ADSB_FRAME_BAD_CHIPS;
    memcpy(buf, msg, nbytes);
    memset(&mm, 0, sizeof(mm));   /* mode_s_decode leaves most fields alone for most DFs */
    /* A 7-byte buffer cannot hold a frame whose DF names 112 bits. */
    if (mode_s_msg_len_by_type(buf[0] >> 3) / 8 > nbytes)
        return ADSB_FRAME_BAD_CHIPS;

    if (have_level == 1) s_last_rssi = level10;

    mode_s_decode(&s_state, &mm, buf);
    mm.level10 = level10;
    mm.have_level = have_level;

    /* Count rejected CRCs at receiver level before any aircraft lookup. */
    if (mm.crcok && !adsb_state_replay()) count_frame(&mm);
    adsb_decode_on_message(&mm);
    return mm.crcok ? ADSB_FRAME_OK : ADSB_FRAME_BAD_CRC;
}

adsb_frame_result_t adsb_on_frame(const uint8_t *msg, int nbytes,
                                  int rssi_tenths_dbm)
{
    return adsb_on_bytes(msg, nbytes, rssi_tenths_dbm, rssi_tenths_dbm != ADSB_RSSI_NONE);
}

adsb_frame_result_t adsb_on_chips(const uint8_t *chips, int nbytes,
                                  int variant, int rssi_tenths_dbm)
{
    return adsb_on_chips_ex(chips, nbytes, variant, rssi_tenths_dbm, NULL);
}

adsb_frame_result_t adsb_on_chips_ex(const uint8_t *chips, int nbytes,
                                     int variant, int rssi_tenths_dbm,
                                     int *first_bad_bit)
{
    uint8_t buf[MODE_S_LONG_MSG_BYTES];
    mode_s_chip_info_t info;
    int bits;

    if (first_bad_bit) *first_bad_bit = -1;

    /* The detector fired: one preamble hit, as the RTL path counts them. */
    perf_count_burst();

    if (variant == ADSB_CHIPS_DF17_HEAD)
        bits = mode_s_msg_from_chips(chips, nbytes, 4, 0x8, buf, &info);
    else if (variant == ADSB_CHIPS_FULL)
        bits = mode_s_msg_from_chips(chips, nbytes, 0, 0, buf, &info);
    else
        return ADSB_FRAME_BAD_CHIPS;
    if (bits < 0)
        return ADSB_FRAME_BAD_CHIPS;
    if (first_bad_bit) *first_bad_bit = info.first_bad_bit;

    /* mode_s_detect's rule: nothing undecided in the first 56 bits (fewer
       than three when aggressive). Undecided pairs later in a long frame are
       left to the CRC. */
    if (info.bad_pairs > 0 && !(s_state.aggressive && info.bad_pairs < 3))
        return ADSB_FRAME_BAD_CHIPS;

    return adsb_on_frame(buf, bits / 8, rssi_tenths_dbm);
}

int adsb_last_rssi_tenths_dbm(void)
{
    return s_last_rssi;
}

void adsb_decode_init(void)
{
    mode_s_init(&s_state);
    adsb_decode_reset_stream();
    s_last_rssi = ADSB_RSSI_NONE;

    s_state.on_preamble = perf_count_burst;
    s_state.on_bad_crc = perf_count_msg_bad;
    adsb_state_init();
}

void adsb_periodic_age(int64_t now_us)
{
    adsb_state_age_out(now_us, LOST_TIMEOUT_US, on_lost, on_late_announce);
    perf_set_active_count(adsb_state_active_count());
}

LS_COLD void adsb_inject_fake_aircraft(void)
{
    if (adsb_state_replay()) return;
    static int s_test_seq = 0;

    uint32_t icao = 0x0000A0u + (uint32_t)(s_test_seq & 0x0F);

    adsb_aircraft_t *a = adsb_state_find_or_create(icao);
    if (!a) return;

    int64_t now = esp_timer_get_time();
    bool first_msg = (a->msg_count == 0);

    if (first_msg) emit_contact_event(EVT_CONTACT_NEW, a, false);

    a->last_seen_us = now;
    a->msg_count++;
    a->good_msg_count++;

    snprintf(a->callsign, sizeof(a->callsign), "TEST%04u",
             (unsigned)(s_test_seq % 10000));

    a->lat = 40.7580f + 0.005f * ((float)((s_test_seq * 7) % 21) - 10.0f);
    a->lon = -73.9855f + 0.005f * ((float)((s_test_seq * 11) % 21) - 10.0f);
    a->pos_valid = true;
    
    a->pos_ts_us = esp_timer_get_time();
    adsb_state_push_position(a);

    a->altitude  = 5000 + ((s_test_seq * 250) % 30000);
    a->velocity  = 200 + ((s_test_seq * 13) % 200);
    a->heading   = (s_test_seq * 23) % 360;
    a->vert_rate = -1500 + ((s_test_seq * 137) % 3000);
    a->altitude_valid = a->velocity_valid = a->heading_valid = a->vert_rate_valid = true;
    a->heading_is_track = true;
    a->altitude_ts_us = a->velocity_ts_us = a->heading_ts_us = a->vert_rate_ts_us = now;
    adsb_state_push_altitude(a, a->altitude);

    if (first_msg) {
        emit_contact_event(EVT_CONTACT_IDENT, a, false);
        emit_contact_event(EVT_CONTACT_CONFIRMED, a, false);
        a->announced = true;
        a->first_seen_us = now;
        say(AUDIO_EVT_NEW_CONTACT, icao, a->callsign, false);
    }
    emit_contact_event(EVT_CONTACT_POSITION, a, false);
    emit_contact_event(EVT_CONTACT_ALTITUDE, a, false);
    emit_contact_event(EVT_CONTACT_VELOCITY, a, false);

    perf_count_msg_good();
    perf_set_active_count(adsb_state_active_count());

    s_test_seq++;
}
