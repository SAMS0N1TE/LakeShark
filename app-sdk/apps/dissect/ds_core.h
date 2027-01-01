/* DISSECT core: the app's state and work, with no drawing and no input.
 *
 * Listens on one radio for bursts and keeps each as a capture; analyses
 * every capture with lap_sig (modulation, symbol rate, bits, messages);
 * groups captures of one format into a protocol with its line coding and
 * labelled fields; edits one message; sends it on a radio; and, with a
 * second radio, hears the send back and compares it bit for bit.
 *
 * Both front ends (ds_hand.c for the handheld, ds_desk.c for a desk
 * window) read this state and call these functions. Everything runs on the
 * screen task: ds_tick() once a frame does a bounded slice of work (burst
 * reads, one analysis stage, one file job), so no frame stalls.
 *
 * Indexes: radios are lap_radio_list indexes. Captures are 0..ds_caps()-1,
 * oldest first; deleting one shifts the later ones down. Protocols are
 * 0..ds_protos()-1. Pointers returned here stay valid until the next
 * ds_tick() or any call that changes the thing they point at.
 */
#ifndef DS_CORE_H
#define DS_CORE_H

#include "lakeshark_app.h"
#include "lap_sig.h"

#define DS_CAP_MAX      32      /* captures in the list */
#define DS_PROTO_MAX    8       /* protocols */
#define DS_FIELD_MAX    16      /* fields per protocol */
#define DS_MSG_MAX      24      /* messages per capture */
#define DS_BIT_MAX      6144    /* raw bits per capture (all its messages) */
#define DS_PAIRS_MAX    250000u /* longest capture kept: 1 s at the LR2021's 250k */
#define DS_IQ_BUDGET    (2304u * 1024u) /* I/Q bytes kept in RAM (nine 500 ms captures at 250k); see ds_cap_t.iq */
#define DS_NAME_LEN     20

/* Errors from the calls below (beside LAP_* errors passed through). */
enum {
    DS_OK = 0,
    DS_EINVAL = -100,           /* bad index or argument */
    DS_ENORADIO = -101,         /* no radio picked, or it cannot do this */
    DS_EBUSY = -102,            /* the radio or the sender is busy */
    DS_ENOTREADY = -103,        /* the capture is not analysed yet */
    DS_ECANTSEND = -104,        /* this modulation cannot be sent (PSK, chirp, ASK on FSK-only) */
    DS_ETOOLONG = -105,         /* more bits than the radio sends in one go */
    DS_ENOMEM = -106,
};

/* ---- life --------------------------------------------------------------- */

void ds_init(void);             /* enter(): allocate, load settings and starred captures */
void ds_free(void);             /* leave(): stop sessions, save settings */
void ds_tick(void);             /* once a frame, before drawing */

/* ---- radios ------------------------------------------------------------- */

typedef struct {
    lap_radio_info_t info;      /* name, kind, features, present, busy, why */
    bool can_listen;            /* LAP_RXF_BURST */
    bool can_send;              /* LAP_MODE_TX_BITS, or FSK packets (by_packet) */
    bool by_packet;             /* no raw bits: FSK preamble + sync + payload (SX1262) */
    uint8_t send_mods;          /* 1 << LAP_BITS_FSK | 1 << LAP_BITS_GFSK | 1 << LAP_BITS_OOK it takes */
    uint16_t send_max_bits;     /* the backend's limit, <= LAP_BITS_MAX */
    int8_t min_dbm, max_dbm;    /* its send power range */
} ds_radio_t;
int ds_radios(void);            /* refreshed by ds_tick about once a second */
const ds_radio_t *ds_radio(int i);
/* The radio picked to listen and the one to send on (saved). The check
   radio is the listening radio when it differs from the sending one, else
   any other radio that can listen; -1 when there is none (a one-radio board
   sends unchecked). */
int  ds_rx_radio(void);
int  ds_tx_radio(void);
int  ds_check_radio(void);
int  ds_set_rx_radio(int i);    /* restarts listening there when it was on */
int  ds_set_tx_radio(int i);

/* ---- listening ---------------------------------------------------------- */

typedef struct {
    uint64_t center_hz;
    uint32_t bandwidth_hz;      /* 0 = the radio's widest burst filter */
    int32_t gain_tenths_db;     /* LAP_GAIN_AUTO or fixed */
    int16_t trigger_tenths_db;  /* over the floor; 0 = 6.0 dB */
    uint16_t pre_ms, hang_ms, max_ms;
    uint32_t min_us;
} ds_listen_cfg_t;
/* The settings in use (saved). Change fields, then ds_listen_apply(): a
   running session is retuned (center, gain) or restarted (the rest). */
ds_listen_cfg_t *ds_listen_cfg(void);
int  ds_listen_apply(void);
int  ds_listen_start(void);     /* 0 or a negative error; state in ds_listen_status */
void ds_listen_stop(void);
bool ds_listening(void);        /* a session is open (opening, listening or paused) */
/* The last worker snapshot, refreshed every tick while a session is open;
   NULL when none is. */
const lap_burst_status_t *ds_listen_status(void);
/* NULL, or who holds the radio while LISTEN is on and waits for it ("in use by SENTRY"). */
const char *ds_listen_wait(void);
/* The listening spectrum (lap_burst_spectrum): 1 when a new line was copied. */
int  ds_spectrum(float *db, int bins, uint32_t *seq);

/* Starting points for common devices; applying one sets the frequency,
   filter and timing and keeps the radio and gain. */
typedef struct {
    const char *name;           /* "433.92 OOK" */
    const char *detail;         /* "key fobs, doorbells, weather sensors" */
    uint64_t center_hz;
    uint32_t bandwidth_hz;
    uint16_t hang_ms, max_ms;
} ds_preset_t;
int  ds_presets(void);
const ds_preset_t *ds_preset(int i);
int  ds_preset_apply(int i);

/* ---- captures ----------------------------------------------------------- */

enum {                          /* ds_cap_t.stage */
    DS_ST_READING = 0,          /* still copying samples from the session */
    DS_ST_QUEUED,               /* waiting for the analyser */
    DS_ST_ESTIMATE,             /* lap_sig_estimate running next */
    DS_ST_DEMOD,
    DS_ST_DECODE,               /* coding and fields of its protocol */
    DS_ST_DONE,
    DS_ST_FAILED,               /* err says why (LAP_SIG_ENOSIGNAL, ...) */
};
enum {                          /* ds_cap_t.mark */
    DS_MARK_STAR = 1u,          /* kept: saved to the card, never dropped */
    DS_MARK_CHECK = 2u,         /* heard back during this app's own send */
    DS_MARK_EDITED = 4u,        /* made from an edit (a send that was kept) */
    DS_MARK_PARTIAL = 8u,       /* longer than DS_PAIRS_MAX: the start only */
    DS_MARK_SAVING = 16u,       /* a file job is writing it */
};
/* Analysis settings the owner set by hand; zero fields mean "estimate". */
typedef struct {
    uint8_t mod;                /* LAP_SIG_* or 0 */
    float baud;                 /* or 0 */
    int16_t center;             /* demod units, or INT16_MIN */
    uint16_t tolerance;         /* or 0 */
    uint32_t noise_sq;          /* or 0 */
    uint16_t pause_symbols;     /* or 0 */
} ds_override_t;
typedef struct {
    uint32_t id;                /* unique, never reused; the file name */
    char name[DS_NAME_LEN];     /* "433.92 #3" until renamed */
    lap_burst_meta_t meta;      /* as the session gave it */
    uint32_t got_ms;            /* lap_millis when it arrived (0: loaded from the card) */
    char clock[9];              /* "12:04:31" local time it arrived, "" unknown */
    uint32_t mark;              /* DS_MARK_* */
    /* I/Q: NULL while dropped from RAM (only the analysis is kept); a starred
       capture reloads from the card when ds_cap_iq asks for it. */
    int8_t *iq;
    uint32_t pairs;
    /* analysis */
    uint8_t stage;              /* DS_ST_* */
    int16_t err;                /* LAP_SIG_* when FAILED or EUNSURE */
    lap_sig_params_t sig;       /* what the analyser used (estimate + override) */
    ds_override_t over;
    int8_t proto;               /* protocol it belongs to, -1 none yet */
    lap_sig_msg_t msg[DS_MSG_MAX];   /* raw demod: first_bit/nbits index raw[] */
    uint16_t nmsg;
    uint8_t *raw;               /* one byte a bit */
    uint32_t nraw;
    uint32_t *raw_pair;         /* the pair each raw bit starts at */
    /* decoded through the protocol's coding: message m is
       dec[dfirst[m] .. dfirst[m] + dlen[m]) */
    uint8_t *dec;
    uint32_t ndec;
    uint32_t dfirst[DS_MSG_MAX], dlen[DS_MSG_MAX];
    uint16_t derr[DS_MSG_MAX];  /* coding errors per message (Manchester violations) */
    int8_t crc_ok[DS_MSG_MAX];  /* 1 good, 0 bad, -1 no checksum field */
    uint8_t same_as[DS_MSG_MAX];/* index of the first identical message in this capture (repeats) */
} ds_cap_t;
int  ds_caps(void);
const ds_cap_t *ds_cap(int i);
/* The selected capture (-1 none). New captures do not move the selection
   unless ds_follow is on (the default while listening). */
int  ds_sel(void);
void ds_select(int i);
bool *ds_follow(void);
/* Its I/Q, reloading a starred capture from the card in the background:
   NULL until it is in RAM (then pairs is set). Keeps it from being dropped
   while it is the selection. */
const int8_t *ds_cap_iq(int i, uint32_t *pairs);
int  ds_cap_delete(int i);
int  ds_cap_star(int i, bool on);       /* starring saves it */
void ds_capture_signal(uint32_t hz);
void ds_open_saved(uint32_t id);
bool ds_take_signal_view(void);
bool ds_receiving_signal(void);
int  ds_cap_rename(int i, const char *name);
int  ds_cap_override(int i, const ds_override_t *o);  /* reanalyses */
int  ds_cap_reanalyse(int i);           /* clears the override too */
int  ds_clear(void);                    /* every capture not starred */
/* Analysis on or off for new captures (saved; on by default). Off, they
   wait as QUEUED until ds_cap_reanalyse or this is turned on. */
bool *ds_auto_analyse(void);

/* What the analyser is doing: the capture and stage it runs next, and how
   many wait; cap is -1 when idle. */
typedef struct { int cap; uint8_t stage; uint16_t waiting; } ds_work_t;
const ds_work_t *ds_work(void);

/* ---- protocols: captures of one format ---------------------------------- */

/* A new capture joins the protocol with the same modulation, a symbol rate
   within 3 percent and a centre within the larger of 25 kHz and 5 percent
   of the filter; otherwise it starts a new one (up to DS_PROTO_MAX; then it
   stays at proto -1). Fields are found again whenever a protocol gains a
   message, keeping the ones the owner made or changed. */
typedef struct {
    char name[16];              /* "PROTO 1" until renamed */
    uint8_t mod;                /* LAP_SIG_* of its members */
    float baud;
    uint64_t center_hz;
    lap_sig_chain_t chain;      /* the coding its messages are decoded with */
    int8_t chain_pick;          /* LAP_SIG_CHAIN_* the owner picked, -1 guessed */
    lap_sig_field_t field[DS_FIELD_MAX];
    char field_name[DS_FIELD_MAX][12];
    uint8_t nfield;
    uint16_t manual;            /* bit f: field f was made or changed by hand */
    uint16_t ncap, nmsg;        /* members */
    int16_t ref;                /* the row the diff compares against (ds_proto_row) */
} ds_proto_t;
int  ds_protos(void);
const ds_proto_t *ds_proto(int p);
int  ds_proto_rename(int p, const char *name);
int  ds_proto_chain(int p, int chain);  /* LAP_SIG_CHAIN_*, -1 guess; decodes again */
int  ds_proto_find_fields(int p);       /* runs the finder now, keeps manual fields */
int  ds_proto_ref(int p, int row);
int  ds_cap_move(int cap, int p);       /* p -1: a new protocol */
/* Fields: add returns the new index (fields stay sorted by start). */
int  ds_field_add(int p, uint8_t type, uint16_t start, uint16_t end);
int  ds_field_set(int p, int f, const lap_sig_field_t *field);
int  ds_field_name(int p, int f, const char *name);
int  ds_field_remove(int p, int f);
/* The field type's short name: "PREAMBLE", "SYNC", "LENGTH", "SRC", "DST",
   "SEQ", "TYPE", "DATA", "CRC", "FIELD". */
const char *ds_field_type_name(uint8_t type);

/* The protocol table: every message of every member capture, captures in
   list order, messages in order, repeats included. Row k -> capture c and
   message m. */
int  ds_proto_rows(int p);
bool ds_proto_row(int p, int k, int *c, int *m);
/* The bit offset that lines row k up with the others on the sync field (or
   the preamble end), for drawing the table aligned; 0 when there is none. */
uint32_t ds_proto_align(int p, int k);
/* Columns (aligned bits) where row k differs from the protocol's reference
   row: mask[j] = 1. Returns the columns written. */
uint32_t ds_proto_diff(int p, int k, uint8_t *mask, uint32_t cap);
/* A field's value in row k (lap_sig_field_value on the decoded bits). */
uint64_t ds_field_value(int p, int f, int k);

/* Decoded bits of message m of capture c: returns the count and points
   *bits at one byte a bit. Raw (before decoding) with ds_msg_raw. */
uint32_t ds_msg_bits(int c, int m, const uint8_t **bits);
uint32_t ds_msg_raw(int c, int m, const uint8_t **bits);

/* ---- editing one message ------------------------------------------------ */

/* One edit buffer: a copy of a message's decoded bits. Field edits keep the
   field's width; the checksum is rewritten after every change while
   ds_send_cfg()->fix_crc is on. */
int  ds_edit_open(int c, int m);
void ds_edit_close(void);
bool ds_editing(void);
int  ds_edit_cap(void);
int  ds_edit_msg(void);
uint32_t ds_edit_bits(const uint8_t **bits);
uint32_t ds_edit_changed(uint8_t *mask, uint32_t cap);  /* differs from the original */
bool ds_edit_dirty(void);
int  ds_edit_flip(uint32_t bit);
int  ds_edit_put(uint32_t first, uint32_t n, const uint8_t *bits);
int  ds_edit_insert(uint32_t at, uint32_t n);           /* zeros */
int  ds_edit_remove(uint32_t at, uint32_t n);
uint64_t ds_edit_field(int f);                          /* field f of the capture's protocol */
int  ds_edit_field_set(int f, uint64_t value);
int  ds_edit_field_step(int f, int delta);              /* +1 / -1, wraps at the width */
int  ds_edit_crc_ok(void);                              /* 1, 0, or -1 no checksum field */
void ds_edit_revert(void);

/* ---- sending ------------------------------------------------------------ */

typedef struct {
    int8_t power_dbm;           /* default 0 */
    uint16_t repeat;            /* 0 = as many copies as were heard, 5 for a lone OOK one */
    uint16_t gap_ms;            /* 0xFFFF = the pause as it was heard */
    int32_t trim_hz;            /* added to the estimated carrier */
    uint8_t bt_tenths;          /* GFSK when > 0, else plain FSK */
    bool fix_crc;               /* rewrite the checksum after edits (default on) */
    bool check;                 /* hear it back on the check radio (default on when there is one) */
    bool keep_check;            /* keep what the check heard as a capture (default off) */
} ds_send_cfg_t;
ds_send_cfg_t *ds_send_cfg(void);       /* saved */

enum {                          /* ds_send_status_t.state */
    DS_TX_IDLE = 0,
    DS_TX_ARMING,               /* the check radio's session is opening */
    DS_TX_SENDING,              /* queued or on the air */
    DS_TX_HEARING,              /* sent; waiting up to 1 s for the check burst */
    DS_TX_DONE,
    DS_TX_FAILED,               /* err and why */
};
enum {                          /* ds_send_status_t.verdict */
    DS_CHECK_NONE = 0,          /* not checked (off, or no second radio) */
    DS_CHECK_SAME,              /* heard, every bit as sent */
    DS_CHECK_ERRORS,            /* heard with bit errors */
    DS_CHECK_UNREAD,            /* heard a burst but could not slice it */
    DS_CHECK_SILENT,            /* nothing heard */
};
typedef struct {
    uint8_t state;              /* DS_TX_* */
    int16_t err;
    char why[40];               /* plain words when FAILED or a check went wrong */
    int8_t radio, check_radio;
    int16_t cap, msg;           /* what was sent; msg -1 = the edit buffer */
    uint32_t nbits;             /* line bits handed to lap_tx_bits */
    uint8_t modulation;         /* LAP_BITS_* */
    uint64_t frequency_hz;
    uint32_t bitrate, deviation_hz;
    uint16_t repeat, gap_ms;
    uint32_t queued_ms;         /* lap_millis when queued */
    bool have_result;
    lap_bits_result_t result;   /* what the radio put on the air */
    /* the check */
    uint8_t verdict;            /* DS_CHECK_* */
    uint16_t heard;             /* copies heard */
    uint32_t check_bits;        /* bits compared (from the sync on) */
    uint32_t check_errors;
    int32_t first_error;        /* bit index, -1 none */
    int16_t check_level_tenths_dbfs;
    float check_offset_hz;      /* heard carrier minus sent carrier */
    float check_baud;           /* heard symbol rate */
    int16_t check_cap;          /* the kept capture, -1 not kept */
    int16_t check_gain;         /* tenths of a dB DISSECT set on the check radio, -1 the user's or AUTO */
    int16_t next_gain;          /* what it will use next after hearing nothing or clipping, -1 no change */
} ds_send_status_t;
/* Sends message m of capture c (m -1: the edit buffer) on the send radio
   with the capture's estimated carrier, rate and deviation: the decoded
   bits are encoded again through the protocol's coding. 0 when started. */
int  ds_send(int c, int m);
const ds_send_status_t *ds_send_status(void);
void ds_send_cancel(void);
/* Why message m of capture c cannot be sent right now, or NULL when it can
   ("PSK: no sender for it", "LR2021 B is busy: MESH has it", ...). */
const char *ds_send_blocked(int c, int m);
/* The copies and the gap a send would use now, AS HEARD worked out. False
   when it cannot be sent. */
bool ds_send_plan(int c, int m, uint16_t *copies, uint16_t *gap_ms);

/* ---- files -------------------------------------------------------------- */

/* Starred captures live in /sdcard/apps_data/dissect/files/caps/ (I/Q and
   a text sidecar with the analysis, fields and name) and come back on the
   next open. Export writes protocol p's table as text into files/ for
   lap_desktop_save_file or the card; returns its file name or NULL. */
const char *ds_export(int p);
/* The same, then the PC's save dialog once the file is written (desk window
   on a LakeShark Desktop that can save). 0 started, <0 DS_E* or LAP_SYS_E*. */
int  ds_export_pc(int p);
/* Import: cuts bursts from a picked LSR2 or .sub file into captures (copied
   into files/ first, then lap_burst_start(-1, ...)). Starts the picker;
   progress in ds_note. */
int  ds_import(void);
int  ds_import_keep(void);              /* and keeps every burst in the open project */

/* ---- projects ------------------------------------------------------------ */

/* The open project, its list and everything done to files is in ds_store.h
   (st_*). The captures above are the part of it that is in memory, newest
   first, and the unkept ones; these join the two. */
uint32_t ds_project_serial(void);       /* changes when a project has been opened */
/* The listening settings as the user set them, without what AUTO TRIGGER
   added: what the project remembers. */
void ds_own_listen(const ds_listen_cfg_t *l);
int  ds_cap_by_id(uint32_t id);         /* its index, -1 while it is only on the card */
/* Selects it, from the card when it has to; ds_take_signal_view says when. */
int  ds_cap_open(uint32_t id);
int  ds_proto_by_id(uint32_t id);       /* -1 while no capture in memory uses it */
uint32_t ds_proto_id(int p);

/* ---- what to tell the owner --------------------------------------------- */

/* The newest message for the status line: plain words, its weight, and the
   key that gets out of it when it is a blocked state ("LR2021 A is busy:
   MESH has it" with key 'r' RADIO). */
enum { DS_NOTE_INFO = 0, DS_NOTE_GOOD, DS_NOTE_WARN, DS_NOTE_ALARM };
typedef struct {
    char text[64];
    uint8_t level;              /* DS_NOTE_* */
    char key;                   /* 0 or the key letter */
    char key_label[12];         /* "RADIO", "GAIN", ... */
    uint32_t at_ms;             /* lap_millis when posted */
    uint32_t serial;            /* changes with every new note */
} ds_note_t;
const ds_note_t *ds_note(void);
/* A note from the front end (a tap that had nothing to act on). */
void ds_tell(uint8_t level, const char *text);

/* Bytes the front end keeps with the settings (view, zoom, ...): saved and
   loaded with the core's own. */
#define DS_UI_PREFS 64
uint8_t *ds_ui_prefs(void);

#endif /* DS_CORE_H */
