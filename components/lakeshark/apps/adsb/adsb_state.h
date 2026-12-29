
#ifndef ADSB_STATE_H
#define ADSB_STATE_H

#include <stdint.h>
#include <stdbool.h>
#include "uat_decode.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ADSB_MAX_TRACKED 64
/* What an aircraft is heard by: `sources` has the bits, source_seen_us the times. */
enum { ADSB_BY_1090, ADSB_BY_UAT, ADSB_BY_VDL2, ADSB_BY_ACARS, ADSB_BY_N };
#define ADSB_ALT_UNKNOWN INT32_MIN
#define ADSB_FIELD_STALE_US (15 * 1000000LL)

typedef struct {
    int     raw_lat;
    int     raw_lon;
    int64_t ts_us;
    bool    valid;
    bool    repaired;            /* a bit of it was corrected: less sure */
} adsb_cpr_frame_t;

typedef struct {
    uint32_t         icao;
    uint8_t          address_qualifier, uat_qualifier, sources;
    int64_t          source_seen_us[ADSB_BY_N];
    char             callsign[9];
    int              altitude;
    int              velocity;
    int              heading;
    float            lat;
    float            lon;
    bool             pos_valid;
    /* When the position was last derived. A single frame can only be decoded
       against a fix that is still recent. */
    int64_t          pos_ts_us;
    int              ew_velocity;
    int              ns_velocity;
    int              vert_rate;
    bool             altitude_valid, velocity_valid, heading_valid, vert_rate_valid;
    bool             heading_is_track, airspeed_valid;
    int              airspeed, airspeed_type;
    int64_t          altitude_ts_us, velocity_ts_us, heading_ts_us, vert_rate_ts_us;
    int64_t          airspeed_ts_us;
    int              msg_count;
    int64_t          last_seen_us;
    bool             active;

    int64_t          first_seen_us;
    int              good_msg_count;
    int              crc_err_count;
    bool             announced;

    /* The emitter category an identification message carries: its
       type code (4 is set A, 3 is B, 2 is C, 1 is D) and the category within
       that set - A7 is a rotorcraft. Zero until an identification is heard.
       Two bytes in the padding after `announced`, so the table does not
       grow. */
    uint8_t          emitter_tc;
    uint8_t          emitter_ca;
    /* The last message came from a ground station's relay (TIS-B or ADS-R),
       not the aircraft. Fits the padding as well. */
    uint8_t          rebroadcast;

    int              pending_alt;
    int              pending_vel;
    int              pending_hdg;
    int              pending_vs;

    uint16_t         mt_df11;
    uint16_t         mt_df17_pos;
    uint16_t         mt_df17_vel;
    uint16_t         mt_df17_id;
    uint16_t         mt_surv;
    uint16_t         mt_other;

    int32_t          alt_history[32];
    uint8_t          alt_history_head;

    adsb_cpr_frame_t cpr_even;
    adsb_cpr_frame_t cpr_odd;

    /* A position that contradicts the last one waits here for a second that
       agrees with it (adsb_state_offer_position). */
    float            cand_lat, cand_lon;
    int64_t          cand_us;            /* 0: none waits */
    uint16_t         pos_refused;        /* positions not taken, all told */
    bool             pos_agreed;         /* two positions in a row fitted */
    bool             on_ground;
    int64_t          ground_ts_us;
    /* How good the aircraft says its position is: half its reports lie within
       a fraction of this. 0 when it does not say. */
    int              pos_radius_m;
    uint8_t          pos_from;          /* Link that supplied the accepted position */
    uint8_t          version, nacp;      /* type 31; nacp 0 unknown */
    /* From its own messages (ACARS, VDL2): the tail and the airline's number. */
    char             reg[9], flight[9];
    uint16_t         text_msgs;
    int64_t          text_us;            /* the last one */
    /* How it is heard, smoothed: [0] 1090, [1] 978. kind 0 none, 1 dBm,
       2 dB under full scale. */
    int16_t          level10[2];
    uint8_t          level_kind[2];
    uint16_t         rate_n;
    int16_t          rate10;             /* messages in ten seconds */
    int64_t          rate_us;
} adsb_aircraft_t;

void                   adsb_state_init(void);
/* While a log is played back the table holds aircraft of then, not of now.
   What acts on aircraft (voice, contacts, rules, WARDRIVE, the map's memory,
   apps) asks this first; what only draws them says REPLAY. */
void                   adsb_state_set_replay(bool on);
bool                   adsb_state_replay(void);
adsb_aircraft_t       *adsb_state_find_or_create(uint32_t icao);
adsb_aircraft_t       *adsb_state_find_address(uint32_t address, uint8_t qualifier);
adsb_aircraft_t       *adsb_state_update_uat(const uat_fix_t *, int64_t now_us);
static inline uint32_t adsb_state_key(const adsb_aircraft_t *a)
{
    return a ? a->icao | ((uint32_t)a->address_qualifier << 24) : 0;
}
static inline const char *adsb_position_source(const adsb_aircraft_t *a)
{
    return a->pos_from == ADSB_BY_UAT ? "978" : a->pos_from == ADSB_BY_VDL2 ? "VDL2" : "1090";
}
const char            *adsb_state_source_label(const adsb_aircraft_t *, int64_t now_us);
const adsb_aircraft_t *adsb_state_get(int slot);
int                    adsb_state_active_count(void);
void                   adsb_state_age_out(int64_t now_us, int64_t timeout_us,
                                          void (*on_lost)(adsb_aircraft_t *),
                                          void (*on_late_announce)(adsb_aircraft_t *));

void                   adsb_state_push_altitude(adsb_aircraft_t *a, int alt_ft);

/* A full table gives the place of the aircraft that has been silent longest,
   never the selected one, nor one heard in the last 15 seconds (5 for one that
   was heard once or twice). How many aircraft found
   no place in the last minute, 16 at the most: */
unsigned               adsb_state_turned_away(void);
/* The row of an aircraft that sent a text message, by its address (`icao`,
   0 when not known) or its tail; made when there is none and the address is
   known. `by` is ADSB_BY_ACARS or _VDL2. A flight number alone finds nobody:
   two aircraft fly one number on one day. */
adsb_aircraft_t       *adsb_state_heard_text(uint32_t icao, const char *reg, const char *flight, int by, int64_t heard_us);

/* Where each aircraft has been: one point per position report, at most
   one every ADSB_TRAIL_GAP_US, the newest ADSB_TRAIL_N kept. Held beside
   the table in PSRAM rather than in it, so the table's internal RAM does not
   grow. */
#define ADSB_TRAIL_N      48
#define ADSB_TRAIL_GAP_US (4 * 1000000LL)

typedef struct {
    float   lat, lon;
    int32_t altitude;
    int64_t ts_us;
} adsb_trail_pt_t;

/* Call after a new position has been written to `a`. */
void                   adsb_state_push_position(adsb_aircraft_t *a);
/* How far off its position may be, in metres, by its own word. 0: it does not say. */
int                    adsb_state_accuracy_m(const adsb_aircraft_t *a);
/* A position from any receiver. Taken when the aircraft can have flown there
   since the last one. A first one, or one after two minutes without, is taken
   at once unless `unsure` (a repaired frame, or out of the radio's reach).
   Anything else waits: false now, and true with the next that agrees with it
   and was read from other frames (`since` is when the oldest of them came). */
bool                   adsb_state_offer_position(adsb_aircraft_t *a, double lat, double lon, int64_t now_us,
                                                 int64_t since_us, bool unsure);
/* Where the receiver is, for the reach. Positions beyond 400 nm wait for a second. */
void                   adsb_state_set_here(bool known, double lat, double lon);
bool                   adsb_state_beyond(double lat, double lon);
bool                   adsb_state_here(double *lat, double *lon);
void                   adsb_state_level(adsb_aircraft_t *a, int band, int kind, int level10);
/* Messages a second in tenths over the last few seconds, 0 once it is silent. */
int                    adsb_state_rate10(const adsb_aircraft_t *a, int64_t now_us);
void                   adsb_state_count(adsb_aircraft_t *a, int64_t now_us);
double                 adsb_state_nm(double lat1, double lon1, double lat2, double lon2);
/* Oldest first; returns how many were written. */
int                    adsb_state_trail(int slot, adsb_trail_pt_t *out, int max);

/* The Mode A code from DF5/DF21 replies, accepted once two agree. 0 until
   then; the code itself is octal digits written as a decimal number, the
   way it is read out (7700). */
void                   adsb_state_set_squawk(adsb_aircraft_t *a, int code);
int                    adsb_state_squawk(int slot);
/* The same, and when it was last heard agreeing (esp_timer, 0 if never). */
int                    adsb_state_squawk_at(int slot, int64_t *ts_us);

/* The emergency state of an aircraft-status message (type code 28), accepted
   once two reports agree: 0 none, 1 general, 2 medical, 3 minimum fuel,
   4 no communications, 5 unlawful interference, 6 downed aircraft. The
   timestamp is when it was last heard agreeing, so a consumer can ignore a
   state the aircraft stopped sending. */
void                   adsb_state_set_emergency(adsb_aircraft_t *a, int state);
int                    adsb_state_emergency(int slot, int64_t *ts_us);

void                   adsb_select_set_icao(uint32_t icao);
uint32_t               adsb_select_get_icao(void);
const adsb_aircraft_t *adsb_select_get(void);
void                   adsb_select_next(void);
void                   adsb_select_prev(void);
void                   adsb_select_index(int *out_index, int *out_total);

#ifdef __cplusplus
}
#endif

#endif
