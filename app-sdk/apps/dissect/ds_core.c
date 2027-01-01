#include "ds_core.h"
#include "ds_store.h"
#include "lap_dissect.h"

#include <math.h>
#include <stddef.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DS_CHUNK_PAIRS 8192u
#define DS_SLICE_MS 25u          /* measuring stops for the screen once it has taken this long */
#define DS_MEMORY_LIMIT (3584u * 1024u)   /* of the 4 MiB app cap: I/Q + one 1 MB lap_sig workspace + bits, 512 KB spare */
#define DS_FILES "/sdcard/apps_data/dissect/files"
#define DS_CAPDIR DS_FILES "/caps"
#define DS_PREF_FOLDER 40        /* settings prefs: the project open last, PJ_FOLDER bytes */

typedef struct {
    ds_cap_t cap;
    uint32_t bandwidth;
    uint32_t align[DS_MSG_MAX];
    uint32_t level;              /* live: mean power of the loud stretch (IQ8 units), 0 unknown */
    bool save_iq, save_info, persisted, reload, iq_written, iq_touched, live, bundled;
    bool want_keep;              /* imported into a project: kept once it is read */
    bool from_card;              /* read from the card, not heard now */
    int8_t move_to;              /* -2 automatic, -1 new, otherwise chosen protocol */
} capture_t;

typedef struct {
    ds_proto_t proto;
    lap_sig_chain_t guess;
    uint32_t id;
    uint32_t ref_id;
    uint16_t ref_msg;
    bool find, refresh;
    bool stored;                /* its fields came from the card: they stay until a new burst joins */
} protocol_t;

typedef struct {
    ds_listen_cfg_t listen;
    ds_send_cfg_t send;
    int8_t rx, tx;
    bool auto_analyse;
    uint32_t last_id, last_proto_id;
    _Alignas(uint32_t) uint8_t prefs[DS_UI_PREFS];
} settings_t;

typedef struct {
    int handle;
    capture_t *entry;
    uint32_t offset;
} burst_read_t;

static capture_t slots[DS_CAP_MAX], *captures[DS_CAP_MAX];
static protocol_t protocols[DS_PROTO_MAX];
static ds_radio_t radios[LAP_RADIOS_MAX];
static uint32_t radio_at;
static int ncaps, nprotos, nradios, selected;
static uint32_t next_id, next_proto_id, iq_bytes, heap_bytes;
static bool follow;
static settings_t settings, settings_written;
static int settings_job;
static uint32_t settings_at;
static bool settings_retry;
static ds_listen_cfg_t applied;
static int listening, importing;
static bool import_keep;         /* the running import goes into the project */
static lap_burst_status_t listen_status;
static uint32_t last_overflows;
/* LISTEN stays on until the owner stops it: when the board ends the session
   (the mesh took the radio to send, a restart found it still busy) DISSECT
   asks again every second instead of going quiet. */
static bool want_listen;
static struct {
    uint32_t request_hz, open_id, deadline, previous_hz;
    int previous_radio;
    bool active, show, receive_only;
} signal;
static uint32_t listen_retry_at;
#define LISTEN_RETRY_MS 1000u
/* The radio LISTEN runs on, by name: the board's list can move under a saved
   index, so a failed restart looks the radio up again before giving up. */
static char rx_name[sizeof(((lap_radio_info_t *)0)->name)];
static uint8_t rx_kind;
static unsigned listen_fails;
#define LISTEN_FAILS_MAX 6u
static float spectrum[512];
static uint32_t spectrum_seq, spectrum_source_seq;
static ds_note_t note;
static ds_work_t work;
static burst_read_t reader;
static lap_sig_ws_t ws;
static uint8_t raw_tmp[DS_BIT_MAX], dec_tmp[DS_BIT_MAX];
static uint32_t pair_tmp[DS_BIT_MAX];
static uint8_t code_tmp[DS_BIT_MAX] __attribute__((aligned(8)));   /* lap_sig workspace */
static struct {
    capture_t *entry;
    int msg;
    uint32_t n, original_n;
    uint8_t bits[DS_BIT_MAX], original[DS_BIT_MAX];
} edit;
static ds_send_status_t send_status;
/* FSK by packet (SX1262): the radio makes its own preamble, then sends a
   sync of 8..32 bits and up to 255 bytes. */
#define PK_MAX_BITS 2328u
#define PK_PAYLOAD 255u

typedef struct { uint32_t errors, columns, copies; int32_t first; } check_look_t;

static struct {
    lap_bits_config_t cfg;
    lap_packet_config_t pk;     /* by_packet sends */
    uint16_t pk_len, pk_sent;   /* payload bytes; copies sent so far */
    uint32_t pk_again;          /* next copy not before (ms) */
    lap_sig_params_t sig;
    lap_sig_chain_t chain;
    uint8_t packed[LAP_BITS_MAX / 8];
    uint8_t expected[DS_BIT_MAX];
    uint32_t expected_n, sync_at, sync_n, deadline, offset, pairs;
    uint16_t unread;
    lap_burst_meta_t meta;
    int handle, listener;
    int8_t *iq;
    uint32_t bandwidth;
    bool resume, keep, preamble;
    uint8_t read_stage;
    /* On/off keying goes out several copies to a send, the gap as zero chips */
    uint32_t copy_bits, gap_chips;
    uint16_t join, rest;        /* copies in one send; copies left for a last, shorter one */
    uint32_t again;             /* when that one goes (ms), 0 none waits */
    int before;                 /* the handle it follows */
    uint32_t air_us;            /* what the earlier sends took */
    bool own_gain, clipped;
    /* How the check's recording is sliced: as it was read by itself, and as
       the clock that was sent would have it. */
    lap_sig_params_t slice, known;
    bool retry;
    check_look_t first_look;
} tx;
/* What the last checks taught about the gain a USB tuner needs next to this
   sender, on top of check_gain_for(), and the step that overloaded it. Kept
   for as long as the radio is. */
static struct { int8_t radio; int16_t step, loud; } check_gain = {.radio = -1};

static void post(uint8_t level, const char *message, char key, const char *label)
{
    snprintf(note.text, sizeof(note.text), "%s", message);
    snprintf(note.key_label, sizeof(note.key_label), "%s", label ? label : "");
    note.level = level;
    note.key = key;
    note.at_ms = lap_millis();
    ++note.serial;
}

void ds_tell(uint8_t level, const char *text) { post(level, text, 0, NULL); }

static capture_t *entry(int i) { return i >= 0 && i < ncaps ? captures[i] : NULL; }
static pj_proto_t *project_match(const capture_t *e);
static void revive(int p, const pj_proto_t *k);
static bool near_to(const capture_t *e, uint8_t mod, float baud, uint64_t center);
static protocol_t *protocol(int i) { return i >= 0 && i < nprotos ? &protocols[i] : NULL; }

static int index_of(const capture_t *e)
{
    for (int i = 0; i < ncaps; ++i) if (captures[i] == e) return i;
    return -1;
}

static bool tx_busy(void)
{
    return send_status.state >= DS_TX_ARMING && send_status.state <= DS_TX_HEARING;
}

static void save_protocol(int p, bool automatic)
{
    for (int i = 0; i < ncaps; ++i) {
        capture_t *e = captures[i];
        if (automatic && e->persisted && (signal.receive_only || e->bundled)) continue;
        if (e->cap.proto == p && (e->cap.mark & DS_MARK_STAR)) e->save_info = true;
    }
}

static void recount(int p)
{
    protocol_t *z = protocol(p);
    if (!z) return;
    ds_proto_t *q = &z->proto;
    int ref = -1;
    q->ncap = q->nmsg = 0;
    for (int i = 0; i < ncaps; ++i) {
        const ds_cap_t *c = &captures[i]->cap;
        if (c->proto != p) continue;
        ++q->ncap;
        if (c->stage != DS_ST_DONE) continue;
        if (c->id == z->ref_id && z->ref_msg < c->nmsg) ref = q->nmsg + z->ref_msg;
        q->nmsg += c->nmsg;
    }
    q->ref = (int16_t)(ref < 0 ? 0 : ref);
    if (!z->stored) z->find = true;
    z->refresh = true;
}

static void remove_empty_protocol(int p)
{
    protocol_t *z = protocol(p);
    if (!z) return;
    recount(p);
    if (z->proto.ncap) return;
    memmove(z, z + 1, (size_t)(nprotos - p - 1) * sizeof(*z));
    --nprotos;
    for (int i = 0; i < ncaps; ++i) {
        capture_t *e = captures[i];
        if (e->cap.proto > p) --e->cap.proto;
        if (e->move_to == p) e->move_to = -2;
        else if (e->move_to > p) --e->move_to;
    }
}

static void release(void *ptr, size_t n)
{
    if (ptr) {
        free(ptr);
        heap_bytes -= (uint32_t)n;
    }
}

/* The measurement under way: it takes several frames on a long capture and
   lives in the workspace, so anything else that uses that ends it (it then
   starts over). */
static struct { const int8_t *iq; uint32_t id, took, slices, longest; } measuring;

static void release_iq(ds_cap_t *c)
{
    if (!c->iq) return;
    if (measuring.iq == c->iq) measuring.iq = NULL;
    iq_bytes -= 2u * c->pairs;
    release(c->iq, 2u * c->pairs);
    c->iq = NULL;
}

static void release_bits(ds_cap_t *c)
{
    release(c->raw_pair, c->nraw * sizeof(*c->raw_pair));
    release(c->raw, c->nraw);
    release(c->dec, c->ndec);
    c->raw_pair = NULL;
    c->raw = c->dec = NULL;
    c->nraw = c->ndec = c->nmsg = 0;
}

static void forget(int i)
{
    capture_t *e = captures[i];
    const int p = e->cap.proto;
    if (reader.entry == e) reader = (burst_read_t){0};
    if (edit.entry == e) ds_edit_close();
    if (send_status.cap == i) send_status.cap = -1;
    else if (send_status.cap > i) --send_status.cap;
    if (send_status.check_cap == i) send_status.check_cap = -1;
    else if (send_status.check_cap > i) --send_status.check_cap;
    release_iq(&e->cap);
    release_bits(&e->cap);
    memset(e, 0, sizeof(*e));
    --ncaps;
    memmove(captures + i, captures + i + 1, (size_t)(ncaps - i) * sizeof(*captures));
    if (selected > i) --selected;
    else if (selected == i && selected == ncaps) --selected;
    remove_empty_protocol(p);
}

static bool evict(const capture_t *protect, bool for_slot)
{
    for (int i = 0; i < ncaps; ++i) {
        capture_t *e = captures[i];
        if (e == protect || e == reader.entry || e->want_keep || (e->cap.mark & DS_MARK_STAR)) continue;
        if (for_slot || i != selected || follow) {
            forget(i);
            return true;
        }
    }
    return false;
}

static void *allocate(size_t n, const capture_t *protect)
{
    if (!n) return NULL;
    while (heap_bytes + n > DS_MEMORY_LIMIT)
        if (!evict(protect, false)) return NULL;
    void *p = malloc(n);
    if (p) heap_bytes += (uint32_t)n;
    return p;
}

/* Frees the samples of the oldest finished capture that can spare them and
   keeps the capture in the list. card: only ones kept on the card (they load
   back when looked at); otherwise decoded ones, whose bits stay for BITS,
   EDIT and SEND (their SIGNAL view says "samples not kept"). */
static bool drop_iq(const capture_t *protect, bool card)
{
    for (int i = 0; i < ncaps; ++i) {
        capture_t *e = captures[i];
        if (i == selected || e == protect || e == reader.entry || e == edit.entry || i == send_status.cap ||
            !e->cap.iq || e->reload || e->save_iq || e->cap.stage != DS_ST_DONE ||
            (e->cap.mark & DS_MARK_SAVING)) continue;
        if (card ? !e->persisted : (e->persisted || (e->cap.mark & DS_MARK_STAR) || !e->cap.nraw)) continue;
        release_iq(&e->cap);
        return true;
    }
    return false;
}

static int8_t *allocate_iq(uint32_t pairs, const capture_t *protect)
{
    const uint32_t bytes = 2u * pairs;
    /* A full budget used to forget the oldest capture outright, so a run of
       480 ms bursts left only six or seven in the list. Samples go first,
       decoded bits stay; a capture leaves only when nothing else can give. */
    while (iq_bytes + bytes > DS_IQ_BUDGET)
        if (!drop_iq(protect, true) && !drop_iq(protect, false) && !evict(protect, false)) return NULL;
    int8_t *p = allocate(bytes, protect);
    if (p) iq_bytes += bytes;
    return p;
}

/* lap_sig wants its workspace 8-byte aligned and malloc here only promises
   4: an unlucky block made every estimate fail with ESPACE ("unreadable").
   The block is kept as allocated (ws_block) and ws points 8-aligned into it. */
static void *ws_block;

static void scratch_free(void)
{
    release(ws_block, ws.size + 8u);
    ws_block = NULL;
    ws = (lap_sig_ws_t){0};
}

static bool scratch(size_t bytes, const capture_t *protect)
{
    measuring.iq = NULL;
    if (ws.size >= bytes) return true;
    scratch_free();
    ws_block = allocate(bytes + 8u, protect);
    if (!ws_block) return false;
    ws.buf = (void *)(((uintptr_t)ws_block + 7u) & ~(uintptr_t)7u);
    ws.size = bytes;
    return true;
}

/* The oldest kept capture nobody is looking at leaves memory. It stays on the
   card and in its project, and loads again when it is opened. */
static bool unload(void)
{
    for (int i = 0; i < ncaps; ++i) {
        const capture_t *e = captures[i];
        if (!e->persisted || e->save_iq || e->save_info || e->reload || (e->cap.mark & DS_MARK_SAVING) ||
            (e->cap.stage != DS_ST_DONE && e->cap.stage != DS_ST_FAILED) ||
            i == selected || e == reader.entry || e == edit.entry || i == send_status.cap) continue;
        forget(i);
        return true;
    }
    return false;
}

/* Room in the list: kept captures give way first while they hold more than
   half of it, so new ones are not pushed out by what the card has anyway. */
static bool make_room(void)
{
    int kept = 0;
    for (int i = 0; i < ncaps; ++i) kept += captures[i]->persisted;
    return (kept > DS_CAP_MAX / 2 && unload()) || evict(NULL, true) || unload();
}

static capture_t *new_capture(uint32_t id)
{
    if (ncaps == DS_CAP_MAX && !make_room()) return NULL;
    capture_t *e = slots;
    while (e->cap.id) ++e;
    memset(e, 0, sizeof(*e));
    e->cap.id = id ? id : ++next_id;
    if (e->cap.id > next_id) next_id = e->cap.id;
    e->cap.proto = -1;
    e->cap.over.center = INT16_MIN;
    e->move_to = -2;
    int pos = ncaps++;
    while (pos && captures[pos - 1]->cap.id > e->cap.id) {
        captures[pos] = captures[pos - 1];
        --pos;
    }
    captures[pos] = e;
    if (selected >= pos) ++selected;
    return e;
}

static uint64_t carrier(const ds_cap_t *c)
{
    return (uint64_t)((int64_t)c->meta.center_hz + (int32_t)c->sig.offset_hz);
}

static lap_burst_config_t burst_cfg(const ds_listen_cfg_t *l)
{
    return (lap_burst_config_t){
        .size = sizeof(lap_burst_config_t), .version = 1,
        .center_hz = l->center_hz, .bandwidth_hz = l->bandwidth_hz,
        .gain_tenths_db = l->gain_tenths_db, .trigger_tenths_db = l->trigger_tenths_db,
        .pre_ms = l->pre_ms, .hang_ms = l->hang_ms, .max_ms = l->max_ms, .min_us = l->min_us,
    };
}

static int radio_note(int i, int err, const char *fallback)
{
    const ds_radio_t *r = ds_radio(i);
    char message[64];
    if (r && (r->info.busy || err == LAP_RX_EBUSY || err == DS_EBUSY))
        snprintf(message, sizeof(message), "%s is busy%s%.30s", r->info.name,
                 r->info.why[0] ? ": " : "", r->info.why);
    else if (r && r->info.why[0])
        snprintf(message, sizeof(message), "%s: %s", r->info.name, r->info.why);
    else snprintf(message, sizeof(message), "%s", fallback);
    post(DS_NOTE_WARN, message, 'r', "RADIO");
    return err;
}

static void find_rx(void);
static void remember_rx(void);

static void refresh_radios(void)
{
    lap_radio_info_t info[LAP_RADIOS_MAX];
    const int n = lap_radio_list(info, LAP_RADIOS_MAX);
    if (n < 0) return;
    nradios = n;
    for (int i = 0; i < n; ++i) {
        ds_radio_t *r = &radios[i];
        lap_radio_modes_t modes = {.size = sizeof(modes), .version = 1};
        *r = (ds_radio_t){.info = info[i]};
        r->can_listen = info[i].present && (info[i].features & LAP_RXF_BURST);
        if (!info[i].present || lap_radio_modes(i, &modes) < 0) continue;
        r->min_dbm = (int8_t)modes.min_power_dbm;
        r->max_dbm = (int8_t)modes.max_power_dbm;
        if (!(modes.modes & LAP_MODE_TX_BITS)) {
            /* An SX1262 has no raw bits, but its FSK packet engine sends
               preamble, a sync of up to 32 bits and 255 bytes: enough for
               most decoded FSK messages. */
            if (info[i].kind != LAP_RADIO_KIND_SX1262 ||
                (modes.modes & (LAP_MODE_TX_PACKET | LAP_MODE_FSK)) != (LAP_MODE_TX_PACKET | LAP_MODE_FSK)) continue;
            r->can_send = r->by_packet = true;
            /* 2.12 lists no range for it: the chip's own (the driver checks it too) */
            if (!r->info.max_hz) { r->info.min_hz = 150000000u; r->info.max_hz = 960000000u; }
            r->send_mods = (1u << LAP_BITS_FSK) | (1u << LAP_BITS_GFSK);
            r->send_max_bits = PK_MAX_BITS;
            continue;
        }
        r->can_send = true;
        r->send_mods = (1u << LAP_BITS_FSK) | (1u << LAP_BITS_GFSK) | (1u << LAP_BITS_OOK);
        /* 2.12 has a mode query but no size query. LR2021 packet payloads
           have 255 bytes, with up to 16 additional bits in the FSK sync. */
        r->send_max_bits = info[i].kind == LAP_RADIO_KIND_LR2021 ? 2055 : LAP_BITS_MAX;
    }
    find_rx();
    const ds_radio_t *r = ds_radio(settings.rx), *t = ds_radio(settings.tx);
    if (!r || !r->can_listen) {
        settings.rx = -1;
        for (int i = 0; i < n; ++i) if (radios[i].can_listen) { settings.rx = (int8_t)i; break; }
    }
    if (!t || !t->can_send) {
        settings.tx = -1;
        for (int i = 0; i < n; ++i) if (radios[i].can_send) {
            settings.tx = (int8_t)i;
            if (i != settings.rx) break;
        }
    }
}

int ds_radios(void) { return nradios; }
const ds_radio_t *ds_radio(int i) { return i >= 0 && i < nradios ? &radios[i] : NULL; }
int ds_rx_radio(void) { return settings.rx; }
int ds_tx_radio(void) { return settings.tx; }
int ds_check_radio(void)
{
    if (settings.rx >= 0 && settings.rx != settings.tx) return settings.rx;
    for (int i = 0; i < nradios; ++i)
        if (i != settings.tx && radios[i].can_listen) return i;
    return -1;
}

int ds_set_rx_radio(int i)
{
    const ds_radio_t *r = ds_radio(i);
    if (!r || !r->can_listen) return radio_note(i, DS_ENORADIO, "pick a listening radio");
    if (i == settings.rx) return 0;
    if (tx_busy() || r->info.busy) return radio_note(i, DS_EBUSY, "the radio is busy");
    bool restart = ds_listening();
    ds_listen_stop();
    settings.rx = (int8_t)i;
    remember_rx();
    return restart ? ds_listen_start() : 0;
}

int ds_set_tx_radio(int i)
{
    const ds_radio_t *r = ds_radio(i);
    if (!r || !r->can_send) return radio_note(i, DS_ENORADIO, "pick a sending radio");
    if (tx_busy()) return radio_note(i, DS_EBUSY, "a send is already running");
    settings.tx = (int8_t)i;
    return 0;
}

ds_listen_cfg_t *ds_listen_cfg(void) { return &settings.listen; }
bool ds_listening(void) { return listening > 0 || tx.resume || want_listen; }
const lap_burst_status_t *ds_listen_status(void) { return ds_listening() ? &listen_status : NULL; }

static void stop_session(int *handle)
{
    if (*handle <= 0) return;
    if (reader.handle == *handle && reader.entry) forget(index_of(reader.entry));
    lap_burst_stop(*handle);
    *handle = 0;
}

static void remember_rx(void)
{
    const ds_radio_t *r = ds_radio(settings.rx);
    if (!r) return;
    snprintf(rx_name, sizeof(rx_name), "%s", r->info.name);
    rx_kind = r->info.kind;
    listen_fails = 0;
}

/* After a fresh list: put settings.rx back on the radio LISTEN was using. */
static void find_rx(void)
{
    if (!rx_name[0]) return;
    for (int i = 0; i < nradios; ++i)
        if (radios[i].can_listen && radios[i].info.kind == rx_kind && !strcmp(radios[i].info.name, rx_name)) {
            settings.rx = (int8_t)i;
            return;
        }
}

const char *ds_listen_wait(void)
{
    if (!want_listen || listening > 0 || tx.resume || tx_busy()) return NULL;
    const ds_radio_t *r = ds_radio(settings.rx);
    return r && r->info.why[0] ? r->info.why : NULL;
}

int ds_listen_start(void)
{
    if (listening > 0 || tx.resume) return 0;
    listen_fails = 0;
    const ds_radio_t *r = ds_radio(settings.rx);
    if (!r || !r->can_listen) { want_listen = false; return radio_note(settings.rx, DS_ENORADIO, "pick a listening radio"); }
    if (tx_busy() && settings.rx == send_status.check_radio)
        return radio_note(settings.rx, DS_EBUSY, "checking a send");
    lap_burst_config_t cfg = burst_cfg(&settings.listen);
    int h = lap_burst_start(settings.rx, &cfg);
    if (h == LAP_RX_EBUSY) {
        /* someone has the radio for a moment: keep LISTEN on and ask again */
        want_listen = true;
        listen_retry_at = lap_millis() + LISTEN_RETRY_MS;
        listen_status = (lap_burst_status_t){.size = sizeof(listen_status), .version = 1,
            .radio = settings.rx, .center_hz = cfg.center_hz, .state = LAP_BURST_OPENING};
        refresh_radios();       /* who has it, for the screen */
        return 0;
    }
    if (h < 0) { want_listen = false; return radio_note(settings.rx, h, "could not start listening"); }
    want_listen = true;
    listening = h;
    remember_rx();
    applied = settings.listen;
    listen_status = (lap_burst_status_t){.size = sizeof(listen_status), .version = 1,
        .radio = settings.rx, .center_hz = cfg.center_hz, .state = LAP_BURST_OPENING};
    spectrum_source_seq = 0;
    spectrum_seq = 0;
    return 0;
}

void ds_listen_stop(void)
{
    want_listen = false;
    tx.resume = false;
    stop_session(&listening);
    if (signal.active) {
        settings.listen.center_hz = signal.previous_hz;
        settings.rx = (int8_t)signal.previous_radio;
        rx_name[0] = 0;
        signal.active = false;
    }
}

int ds_listen_apply(void)
{
    if (listening <= 0) return 0;
    ds_listen_cfg_t *l = &settings.listen;
    if (l->bandwidth_hz != applied.bandwidth_hz || l->trigger_tenths_db != applied.trigger_tenths_db ||
        l->pre_ms != applied.pre_ms || l->hang_ms != applied.hang_ms || l->max_ms != applied.max_ms ||
        l->min_us != applied.min_us) {
        ds_listen_stop();
        return ds_listen_start();
    }
    int r = 0;
    if (l->center_hz != applied.center_hz) {
        r = lap_burst_tune(listening, l->center_hz);
        if (!r) applied.center_hz = l->center_hz;
    }
    if (!r && l->gain_tenths_db != applied.gain_tenths_db) {
        r = lap_burst_gain(listening, l->gain_tenths_db);
        if (!r) applied.gain_tenths_db = l->gain_tenths_db;
    }
    if (r < 0) radio_note(settings.rx, r, "could not change listening settings");
    return r;
}

int ds_spectrum(float *db, int bins, uint32_t *seq)
{
    if (!db || !seq || bins < 8 || bins > 512 || listening <= 0 || !spectrum_seq) return 0;
    /* Each draw asks for a fresh copy into its own stack array. */
    for (int i = 0; i < bins; ++i) {
        int j = i * 512 / bins, end = (i + 1) * 512 / bins;
        float peak = spectrum[j++];
        while (j < end) { if (spectrum[j] > peak) peak = spectrum[j]; ++j; }
        db[i] = peak;
    }
    *seq = spectrum_seq;
    return 1;
}

static const ds_preset_t presets[] = {
    {"433.92 key fobs", "doorbells and weather sensors", 433920000, 0, 12, 600},
    {"315 key fobs", "remotes and switches", 315000000, 0, 12, 600},
    {"868.3 sensors", "European sensors and meters", 868300000, 0, 12, 600},
    {"915 ISM", "sensors and telemetry", 915000000, 0, 12, 600},
};
int ds_presets(void) { return sizeof(presets) / sizeof(*presets); }
const ds_preset_t *ds_preset(int i) { return i >= 0 && i < ds_presets() ? &presets[i] : NULL; }
int ds_preset_apply(int i)
{
    const ds_preset_t *p = ds_preset(i);
    if (!p) return DS_EINVAL;
    settings.listen.center_hz = p->center_hz;
    settings.listen.bandwidth_hz = p->bandwidth_hz;
    settings.listen.hang_ms = p->hang_ms;
    settings.listen.max_ms = p->max_ms;
    return ds_listen_apply();
}

int ds_caps(void) { return ncaps; }
const ds_cap_t *ds_cap(int i) { const capture_t *e = entry(i); return e ? &e->cap : NULL; }
int ds_sel(void) { return selected; }
void ds_select(int i) { if (i == -1 || entry(i)) selected = i; }
bool *ds_follow(void) { return &follow; }
bool *ds_auto_analyse(void) { return &settings.auto_analyse; }
const ds_work_t *ds_work(void) { return &work; }
const ds_note_t *ds_note(void) { return &note; }
uint8_t *ds_ui_prefs(void) { return settings.prefs; }
ds_send_cfg_t *ds_send_cfg(void) { return &settings.send; }

const int8_t *ds_cap_iq(int i, uint32_t *pairs)
{
    capture_t *e = entry(i);
    if (pairs) *pairs = 0;
    if (!e) return NULL;
    if (!e->cap.iq || e->reload) {
        if (e->persisted && (e->cap.mark & DS_MARK_STAR)) e->reload = true;
        return NULL;
    }
    if (pairs) *pairs = e->cap.stage == DS_ST_READING && reader.entry == e ? reader.offset : e->cap.pairs;
    return e->cap.iq;
}

int ds_cap_rename(int i, const char *name)
{
    capture_t *e = entry(i);
    if (!e || !name) return DS_EINVAL;
    snprintf(e->cap.name, sizeof(e->cap.name), "%s", name);
    if (e->cap.mark & DS_MARK_STAR) e->save_info = true;
    return 0;
}

int ds_cap_override(int i, const ds_override_t *o)
{
    capture_t *e = entry(i);
    if (!e || !o || o->mod > LAP_SIG_CHIRP || !isfinite(o->baud) || o->baud < 0.0f) return DS_EINVAL;
    if (e->cap.stage == DS_ST_READING) return DS_ENOTREADY;
    if (!e->cap.iq && !e->persisted) return DS_ENOTREADY;
    e->cap.over = *o;
    e->cap.stage = DS_ST_ESTIMATE;
    e->reload = !e->cap.iq;
    if (edit.entry == e) ds_edit_close();
    if (e->cap.mark & DS_MARK_STAR) e->save_info = true;
    recount(e->cap.proto);
    return 0;
}

int ds_cap_reanalyse(int i)
{
    const ds_override_t o = {.center = INT16_MIN};
    return ds_cap_override(i, &o);
}

static void arrivals(int h, uint32_t bandwidth)
{
    if (h <= 0 || reader.entry) return;
    lap_burst_meta_t m;
    if (lap_burst_next(h, &m) != 1 || !m.pairs) return;
    capture_t *e = new_capture(0);
    if (!e) { post(DS_NOTE_WARN, "all captures are kept", 0, NULL); return; }
    ds_cap_t *c = &e->cap;
    c->meta = m;
    e->live = h == listening;
    e->bundled = e->live && signal.active;
    e->want_keep = h == importing && import_keep;
    e->bandwidth = bandwidth;
    c->pairs = m.pairs > DS_PAIRS_MAX ? DS_PAIRS_MAX : m.pairs;
    if (c->pairs < m.pairs) c->mark |= DS_MARK_PARTIAL;
    c->iq = allocate_iq(c->pairs, e);
    if (!c->iq) {
        forget(index_of(e));
        post(DS_NOTE_WARN, "no room for another capture", 0, NULL);
        return;
    }
    c->got_ms = lap_millis();
    lap_time_t now = {0};
    lap_time(&now);
    if (now.year > 2000)
        snprintf(c->clock, sizeof(c->clock), "%02u:%02u:%02u",
                 (unsigned)now.hour % 24, (unsigned)now.minute % 60, (unsigned)now.second % 60);
    const uint32_t khz = (uint32_t)((m.center_hz + 5000) / 10000);
    snprintf(c->name, sizeof(c->name), "%lu.%02lu #%lu",
             (unsigned long)(khz / 100), (unsigned long)(khz % 100), (unsigned long)c->id);
    if (follow || selected < 0) selected = index_of(e);
    reader = (burst_read_t){h, e, 0};
}

static uint32_t chunk(uint32_t left) { return left < DS_CHUNK_PAIRS ? left : DS_CHUNK_PAIRS; }

static float trigger_floor(const lap_burst_meta_t *m);

/* The LR2021's s0-250 route levels its I/Q: a packet sits about 6 dB over
   the air the trigger saw, and after a burst the chip holds its gain down,
   so the end of a capture is quieter than the air. Read whole, that mix of
   levels looked like on/off keying (an FSK packet came out "OOK 100k" or
   "unreadable"), while a capture the packet filled read right. So a live
   capture is cut to its loudest stretch over the trigger floor first. The
   trigger has already held on through every pause shorter than its HANG: a
   remote's copies some 11 ms apart are one stretch, not the longest of six. */
#define TRIM_BLOCK_US 500u
#define TRIM_GAP_MS   10u       /* this long under the floor ends the stretch, or HANG and a little */
#define TRIM_MIN_US   2000u     /* shorter than this is not worth cutting to */

static void trim_to_signal(capture_t *e)
{
    ds_cap_t *c = &e->cap;
    const float floor = trigger_floor(&c->meta);
    const uint32_t rate = c->meta.rate_hz;
    if (!e->live || floor <= 0.0f || !c->iq || rate < 20000u) return;
    const uint32_t bp = (uint32_t)((uint64_t)rate * TRIM_BLOCK_US / 1000000u);
    const uint32_t nb = bp ? c->pairs / bp : 0;
    if (nb < 8) return;
    const uint32_t hang = settings.listen.hang_ms + 2u;
    const uint32_t gap = (hang > TRIM_GAP_MS ? hang : TRIM_GAP_MS) * 1000u / TRIM_BLOCK_US, need = TRIM_MIN_US / TRIM_BLOCK_US;
    const float over = 2.0f * floor * (float)bp;    /* 3 dB over the floor, summed */
    uint32_t best_a = 0, best_b = 0, best_n = 0, a = 0, last = 0, n = 0;
    uint64_t energy = 0, best_energy = 0;
    bool in = false;
    for (uint32_t b = 0; b < nb; ++b) {
        uint32_t sum = 0;
        for (uint32_t i = b * bp; i < (b + 1u) * bp; ++i) {
            const int32_t x = c->iq[2u * i], y = c->iq[2u * i + 1u];
            sum += (uint32_t)(x * x + y * y);
        }
        if ((float)sum <= over) {
            if (in && b - last > gap) {
                if (n > best_n) { best_a = a; best_b = last; best_n = n; best_energy = energy; }
                in = false;
            }
            continue;
        }
        if (!in) { in = true; a = b; n = 0; energy = 0; }
        last = b;
        ++n;
        energy += sum;
    }
    if (in && n > best_n) { best_a = a; best_b = last; best_n = n; best_energy = energy; }
    if (best_n < need) return;
    e->level = (uint32_t)(best_energy / ((uint64_t)best_n * bp));
    const uint32_t first = best_a ? (best_a - 1u) * bp : 0;
    uint32_t end = (best_b + 2u) * bp;
    if (best_b + 1u >= nb || end > c->pairs) end = c->pairs;
    lap_log("dissect trim id %lu pairs %lu loud %lu..%lu of %lu blocks n %lu",
            (unsigned long)c->id, (unsigned long)c->pairs, (unsigned long)best_a,
            (unsigned long)best_b, (unsigned long)nb, (unsigned long)best_n);
    if (first == 0 && end == c->pairs) return;
    const uint32_t keep = end - first, cut = c->pairs - keep;
    memmove(c->iq, c->iq + 2u * first, 2u * (size_t)keep);
    int8_t *p = realloc(c->iq, 2u * (size_t)keep);
    if (p) c->iq = p;
    iq_bytes -= 2u * cut;
    heap_bytes -= 2u * cut;
    c->pairs = keep;
    c->meta.pairs = c->meta.pairs > cut ? c->meta.pairs - cut : keep;
    c->meta.trigger_pair = c->meta.trigger_pair > first ? c->meta.trigger_pair - first : 0;
    c->meta.start_us += (uint64_t)first * 1000000u / rate;
}

static void read_burst(void)
{
    ds_cap_t *c = &reader.entry->cap;
    uint32_t n = chunk(c->pairs - reader.offset);
    int r = lap_burst_read(reader.handle, reader.offset, c->iq + 2u * reader.offset, n);
    if (r <= 0) {
        c->stage = DS_ST_FAILED;
        c->err = (int16_t)(r < 0 ? r : LAP_SIG_ENOSIGNAL);
        release_iq(c);
        reader = (burst_read_t){0};
        if (signal.active) {
            ds_listen_stop();
            post(DS_NOTE_WARN, "could not read the signal", 0, NULL);
        }
    } else if ((reader.offset += (uint32_t)r) == c->pairs) {
        trim_to_signal(reader.entry);
        const bool one = reader.entry->bundled;
        c->stage = settings.auto_analyse || one ? DS_ST_ESTIMATE : DS_ST_QUEUED;
        reader = (burst_read_t){0};
        if (one) {
            ds_listen_stop();
            follow = false;
            signal.show = true;
        }
    }
}

static const lap_sig_chain_t *chain_for(const ds_cap_t *c)
{
    const ds_proto_t *p = ds_proto(c->proto);
    return p ? &p->chain : &LAP_SIG_CHAINS[LAP_SIG_CHAIN_NRZ];
}

static int start_protocol(const capture_t *e, int guess)
{
    if (nprotos == DS_PROTO_MAX) return DS_ENOMEM;
    int i = nprotos++;
    protocol_t *z = &protocols[i];
    memset(z, 0, sizeof(*z));
    ds_proto_t *p = &z->proto;
    z->id = ++next_proto_id;
    snprintf(p->name, sizeof(p->name), "PROTO %d", i + 1);
    p->mod = e->cap.sig.mod;
    p->baud = e->cap.sig.baud;
    p->center_hz = carrier(&e->cap);
    p->chain = z->guess = LAP_SIG_CHAINS[guess];
    p->chain_pick = -1;
    return i;
}

static bool near_to(const capture_t *e, uint8_t mod, float baud, uint64_t center)
{
    uint64_t hz = carrier(&e->cap);
    uint64_t distance = hz > center ? hz - center : center - hz;
    uint32_t limit = e->bandwidth / 20;
    if (limit < 25000) limit = 25000;
    return mod == e->cap.sig.mod && distance <= limit && fabsf(e->cap.sig.baud - baud) <= 0.03f * baud;
}

static bool matches(const capture_t *e, const ds_proto_t *p) { return near_to(e, p->mod, p->baud, p->center_hz); }

static lap_sig_msgs_t raw_set(ds_cap_t *c)
{
    return (lap_sig_msgs_t){c->msg, c->nmsg, DS_MSG_MAX, c->raw, c->nraw, DS_BIT_MAX, c->raw_pair};
}

static int guess_chain(ds_cap_t *c)
{
    lap_sig_msgs_t m = raw_set(c);
    int i = lap_sig_guess_chain(&m);
    return i >= 0 && i < LAP_SIG_CHAINS_N ? i : LAP_SIG_CHAIN_NRZ;
}

static void attach(capture_t *e)
{
    ds_cap_t *c = &e->cap;
    int old = c->proto, p = e->move_to;
    e->move_to = -2;
    if (p == -2) {
        const ds_proto_t *z = ds_proto(old);
        if (z && matches(e, z)) p = old;
        else {
            for (int i = 0; i < nprotos; ++i)
                if (matches(e, &protocols[i].proto)) { p = i; break; }
        }
    }
    if (p < 0) {
        /* -2: nothing in memory fits, but the project may know it */
        const pj_proto_t *known = p == -2 ? project_match(e) : NULL;
        c->proto = -1;
        remove_empty_protocol(old);
        p = start_protocol(e, guess_chain(c));
        if (known) revive(p, known);
        c->proto = (int8_t)(p < 0 ? -1 : p);
    } else {
        c->proto = (int8_t)p;
        if (!e->from_card) protocol(p)->stored = false;
        if (old != p) remove_empty_protocol(old);
    }
}

static const lap_sig_field_t *checksum(const ds_proto_t *p)
{
    if (p) for (int f = 0; f < p->nfield; ++f)
        if (p->field[f].type == LAP_SIG_F_CHECKSUM && p->field[f].crc >= 0) return &p->field[f];
    return NULL;
}

static int crc_ok(const lap_sig_field_t *f, const uint8_t *b, uint32_t n)
{
    if (!f || !b || f->crc < 0 || f->crc >= LAP_SIG_NCRC || f->end > n || f->data_end > n ||
        f->data_end < f->data_start || f->end - f->start != LAP_SIG_CRCS[f->crc].order) return -1;
    uint32_t actual = 0;
    for (uint32_t i = f->start; i < f->end; ++i) actual = (actual << 1) | b[i];
    return actual == lap_sig_crc(&LAP_SIG_CRCS[f->crc], b + f->data_start, f->data_end - f->data_start);
}

static void apply_override(ds_cap_t *c)
{
    lap_sig_params_t *p = &c->sig;
    const ds_override_t *o = &c->over;
    if (o->mod) { p->mod = o->mod; p->have |= LAP_SIG_HAVE_MOD; }
    if (o->baud) {
        p->baud = o->baud;
        p->sps = (float)c->meta.rate_hz / o->baud;
        p->have |= LAP_SIG_HAVE_SPS;
    }
    if (o->center != INT16_MIN) { p->center = o->center; p->leak = 0; p->have |= LAP_SIG_HAVE_CENTER; }
    if (o->tolerance) { p->tolerance = o->tolerance; p->have |= LAP_SIG_HAVE_TOL; }
    if (o->noise_sq) { p->noise_sq = o->noise_sq; p->have |= LAP_SIG_HAVE_NOISE; }
    if (o->pause_symbols) p->pause_symbols = o->pause_symbols;
    if (!p->bits_per_symbol) p->bits_per_symbol = 1;
}

static void fail_capture(ds_cap_t *c, int err)
{
    int p = c->proto;
    c->stage = DS_ST_FAILED;
    c->err = (int16_t)err;
    c->proto = -1;
    remove_empty_protocol(p);
}

static float trigger_floor(const lap_burst_meta_t *m)
{
    int floor = m->floor_tenths_dbfs;
    /* The trigger uses Q8 power, scaled by 128 squared; its zero sentinel is -1200. */
    if (floor < -662 || floor >= 0 || floor >= m->peak_tenths_dbfs) return 0.0f;
    return 16384.0f * powf(10.0f, (float)floor / 100.0f);
}

static int begin_estimate(capture_t *e)
{
    ds_cap_t *c = &e->cap;
    float floor = e->live ? trigger_floor(&c->meta) : 0.0f;
    /* A burst only a few dB over the floor (the LR2021's levelled route)
       sits under the estimator's own threshold, the loudest noise sample it
       expects, and reads "no signal". Put the threshold halfway, in dB,
       between the floor and the burst's measured level instead. */
    uint32_t threshold = 0;
    if (floor > 0.0f && e->level >= 2.0f * floor && e->level < 16.0f * floor)
        threshold = (uint32_t)sqrtf(floor * (float)e->level);
    return lap_sig_estimate_begin(c->iq, c->pairs, c->meta.rate_hz, floor, threshold, &ws);
}

static void estimate(capture_t *e)
{
    ds_cap_t *c = &e->cap;
    const uint32_t began = lap_millis();
    int r = LAP_SIG_OK;
    if (measuring.iq != c->iq || measuring.id != c->id) {
        if (!scratch(lap_sig_ws_need(c->pairs), e)) { release_bits(c); fail_capture(c, DS_ENOMEM); return; }
        r = begin_estimate(e);
        measuring.iq = c->iq;
        measuring.id = c->id;
        measuring.took = measuring.slices = measuring.longest = 0;
    }
    /* A frame's worth at a time: the screen waits for this. */
    lap_sig_params_t sig = {0};
    if (r == LAP_SIG_OK)
        do r = lap_sig_estimate_step(&ws, c->pairs, &sig);
        while (r == LAP_SIG_MORE && lap_millis() - began < DS_SLICE_MS);
    const uint32_t slice = lap_millis() - began;
    measuring.took += slice;
    ++measuring.slices;
    if (slice > measuring.longest) measuring.longest = slice;
    if (r == LAP_SIG_MORE) return;
    measuring.iq = NULL;
    release_bits(c);
    c->sig = sig;
    lap_log("dissect est id %lu pairs %lu trig %lu floor %d peak %d flags %lx r %d mod %u baud %d"
            " dev %d segs %u noise %lu snr %d level %lu ms %lu in %lu longest %lu",
            (unsigned long)c->id, (unsigned long)c->pairs, (unsigned long)c->meta.trigger_pair,
            (int)c->meta.floor_tenths_dbfs, (int)c->meta.peak_tenths_dbfs,
            (unsigned long)c->meta.flags, r, (unsigned)c->sig.mod, (int)c->sig.baud,
            (int)c->sig.deviation_hz, (unsigned)c->sig.segments, (unsigned long)c->sig.noise_sq,
            (int)c->sig.snr_db, (unsigned long)e->level, (unsigned long)measuring.took,
            (unsigned long)measuring.slices, (unsigned long)measuring.longest);
    apply_override(c);
    unsigned needed = LAP_SIG_HAVE_MOD | LAP_SIG_HAVE_SPS;
    c->err = (int16_t)r;
    if (c->sig.mod == LAP_SIG_CHIRP) {
        attach(e);
        c->stage = DS_ST_DONE;
        recount(c->proto);
    } else if ((r == LAP_SIG_OK || r == LAP_SIG_EUNSURE || c->over.mod || c->over.baud) &&
               (c->sig.have & needed) == needed && c->sig.sps >= 1.0f) {
        c->stage = DS_ST_DEMOD;
    } else fail_capture(c, r ? r : LAP_SIG_EUNSURE);
}

static void demodulate(capture_t *e)
{
    ds_cap_t *c = &e->cap;
    if (!scratch(lap_sig_ws_need(c->pairs), e)) { fail_capture(c, DS_ENOMEM); return; }
    lap_sig_msgs_t m = {c->msg, 0, DS_MSG_MAX, raw_tmp, 0, DS_BIT_MAX, pair_tmp};
    const uint32_t began = lap_millis();
    int r = lap_sig_demod(c->iq, c->pairs, c->meta.rate_hz, &c->sig, &ws, &m);
    lap_log("dissect demod id %lu r %d msgs %lu bits %lu ms %lu", (unsigned long)c->id, r,
            (unsigned long)m.nmsg, (unsigned long)m.nbit, (unsigned long)(lap_millis() - began));
    if (!m.nmsg) { fail_capture(c, r < 0 ? r : LAP_SIG_ENOSIGNAL); return; }
    c->nraw = m.nbit;
    c->raw = allocate(m.nbit, e);
    c->raw_pair = allocate(m.nbit * sizeof(*c->raw_pair), e);
    if (!c->raw || !c->raw_pair) { release_bits(c); fail_capture(c, DS_ENOMEM); return; }
    memcpy(c->raw, raw_tmp, m.nbit);
    memcpy(c->raw_pair, pair_tmp, m.nbit * sizeof(*c->raw_pair));
    c->nmsg = (uint16_t)m.nmsg;
    if (r < 0) c->err = (int16_t)r;
    attach(e);
    c->stage = DS_ST_DECODE;
}

static void decode(capture_t *e)
{
    ds_cap_t *c = &e->cap;
    const lap_sig_chain_t *chain = chain_for(c);
    lap_sig_ws_t code = {code_tmp, sizeof(code_tmp)};
    uint32_t used = 0;
    for (int m = 0; m < c->nmsg; ++m) {
        const lap_sig_msg_t *raw = &c->msg[m];
        lap_sig_code_stat_t st = {0};
        int n = lap_sig_code(chain, true, c->raw + raw->first_bit, raw->nbits,
                             dec_tmp + used, DS_BIT_MAX - used, &code, &st);
        if (n < 0) { fail_capture(c, n); return; }
        c->dfirst[m] = used;
        c->dlen[m] = (uint32_t)n;
        c->derr[m] = (uint16_t)st.errors;
        c->crc_ok[m] = -1;
        c->same_as[m] = (uint8_t)m;
        e->align[m] = 0;
        for (int j = 0; j < m; ++j) {
            if (c->dlen[j] == (uint32_t)n && !memcmp(dec_tmp + c->dfirst[j], dec_tmp + used, (size_t)n)) {
                c->same_as[m] = (uint8_t)j;
                break;
            }
        }
        used += (uint32_t)n;
    }
    release(c->dec, c->ndec);
    c->dec = allocate(used, e);
    c->ndec = c->dec ? used : 0;
    if (used && !c->dec) { fail_capture(c, DS_ENOMEM); return; }
    if (used) memcpy(c->dec, dec_tmp, used);
    c->stage = DS_ST_DONE;
#ifdef DISSECT_SIM_TEST
    lap_log("dissect decoded id %lu mod %u baud %u offset %d proto %d bits %lu",
            (unsigned long)c->id, c->sig.mod, (unsigned)c->sig.baud, (int)c->sig.offset_hz,
            c->proto, (unsigned long)c->ndec);
#endif
    if ((e->cap.mark & DS_MARK_STAR) && !e->bundled && !signal.receive_only) e->save_info = true;
    recount(c->proto);
}

int ds_protos(void) { return nprotos; }
const ds_proto_t *ds_proto(int p) { const protocol_t *z = protocol(p); return z ? &z->proto : NULL; }

int ds_proto_rename(int p, const char *name)
{
    protocol_t *z = protocol(p);
    if (!z || !name) return DS_EINVAL;
    snprintf(z->proto.name, sizeof(z->proto.name), "%s", name);
    save_protocol(p, false);
    return 0;
}

int ds_proto_chain(int p, int chain)
{
    protocol_t *z = protocol(p);
    if (!z || chain < -1 || chain >= LAP_SIG_CHAINS_N) return DS_EINVAL;
    z->proto.chain_pick = (int8_t)chain;
    z->proto.chain = chain < 0 ? z->guess : LAP_SIG_CHAINS[chain];
    for (int i = 0; i < ncaps; ++i) {
        capture_t *e = captures[i];
        if (e->cap.proto != p || e->cap.stage != DS_ST_DONE || !e->cap.nraw) continue;
        if (edit.entry == e) ds_edit_close();
        e->cap.stage = DS_ST_DECODE;
    }
    recount(p);
    save_protocol(p, false);
    return 0;
}

int ds_cap_move(int cap, int p)
{
    capture_t *e = entry(cap);
    if (!e || p < -1 || (p >= 0 && !protocol(p))) return DS_EINVAL;
    if (e->cap.stage != DS_ST_DONE || !e->cap.nraw) return DS_ENOTREADY;
    if (p == e->cap.proto && p >= 0) return 0;
    if (p < 0 && nprotos == DS_PROTO_MAX) return DS_ENOMEM;
    e->move_to = (int8_t)p;
    if (edit.entry == e) ds_edit_close();
    e->cap.stage = DS_ST_DECODE;
    recount(e->cap.proto);
    return 0;
}

int ds_proto_rows(int p) { const ds_proto_t *q = ds_proto(p); return q ? q->nmsg : 0; }

bool ds_proto_row(int p, int k, int *c, int *m)
{
    if (k < 0 || k >= ds_proto_rows(p)) return false;
    for (int i = 0; i < ncaps; ++i) {
        const ds_cap_t *e = &captures[i]->cap;
        if (e->proto != p || e->stage != DS_ST_DONE) continue;
        if (k < e->nmsg) {
            if (c) *c = i;
            if (m) *m = k;
            return true;
        }
        k -= e->nmsg;
    }
    return false;
}

int ds_proto_ref(int p, int row)
{
    int c, m;
    if (!ds_proto_row(p, row, &c, &m)) return DS_EINVAL;
    protocol_t *z = protocol(p);
    z->proto.ref = (int16_t)row;
    z->ref_id = captures[c]->cap.id;
    z->ref_msg = (uint16_t)m;
    return 0;
}

uint32_t ds_msg_bits(int c, int m, const uint8_t **bits)
{
    const ds_cap_t *e = ds_cap(c);
    if (bits) *bits = NULL;
    if (!e || e->stage != DS_ST_DONE || m < 0 || m >= e->nmsg || !e->dec) return 0;
    if (bits) *bits = e->dec + e->dfirst[m];
    return e->dlen[m];
}

uint32_t ds_msg_raw(int c, int m, const uint8_t **bits)
{
    const ds_cap_t *e = ds_cap(c);
    if (bits) *bits = NULL;
    if (!e || m < 0 || m >= e->nmsg || !e->raw) return 0;
    if (bits) *bits = e->raw + e->msg[m].first_bit;
    return e->msg[m].nbits;
}

uint32_t ds_proto_align(int p, int k)
{
    int c, m;
    return ds_proto_row(p, k, &c, &m) ? captures[c]->align[m] : 0;
}

uint32_t ds_proto_diff(int p, int k, uint8_t *mask, uint32_t cap)
{
    const ds_proto_t *z = ds_proto(p);
    int a, am, r, rm;
    if (!mask || !z || !ds_proto_row(p, k, &a, &am) || !ds_proto_row(p, z->ref, &r, &rm)) return 0;
    const uint8_t *ab, *rb;
    uint32_t x = captures[a]->align[am], y = captures[r]->align[rm];
    uint32_t an = x + ds_msg_bits(a, am, &ab), rn = y + ds_msg_bits(r, rm, &rb);
    uint32_t n = an > rn ? an : rn, first = x > y ? x : y;
    if (n > cap) n = cap;
    memset(mask, 0, n);
    for (uint32_t j = first; j < n; ++j)
        mask[j] = (uint8_t)(j >= an || j >= rn || ab[j - x] != rb[j - y]);
    return n;
}

static uint64_t field_value(const lap_sig_field_t *f, const uint8_t *bits, uint32_t n)
{
    lap_sig_msg_t m = {.nbits = n};
    lap_sig_msgs_t set = {&m, 1, 1, (uint8_t *)bits, n, n, NULL};
    return bits ? lap_sig_field_value(&set, 0, f) : 0;
}

uint64_t ds_field_value(int p, int f, int k)
{
    const ds_proto_t *z = ds_proto(p);
    int c, m;
    if (!z || f < 0 || f >= z->nfield || !ds_proto_row(p, k, &c, &m)) return 0;
    const uint8_t *bits;
    uint32_t n = ds_msg_bits(c, m, &bits);
    return field_value(&z->field[f], bits, n);
}

const char *ds_field_type_name(uint8_t type)
{
    static const char *const names[] = {"FIELD", "PREAMBLE", "SYNC", "LENGTH", "SRC", "DST",
                                        "SEQ", "TYPE", "DATA", "CRC", "FIELD"};
    return type < sizeof(names) / sizeof(*names) ? names[type] : names[0];
}

static uint8_t field_show(uint8_t type)
{
    if (type == LAP_SIG_F_LENGTH || type == LAP_SIG_F_SEQ) return LAP_SIG_SHOW_DEC;
    return type == LAP_SIG_F_PREAMBLE ? LAP_SIG_SHOW_BIT : LAP_SIG_SHOW_HEX;
}

static bool valid_field(const lap_sig_field_t *f)
{
    return f && f->type >= LAP_SIG_F_PREAMBLE && f->type <= LAP_SIG_F_CUSTOM &&
           f->show <= LAP_SIG_SHOW_DEC && f->start < f->end && f->end <= DS_BIT_MAX &&
           f->crc >= -1 && f->crc < LAP_SIG_NCRC && f->data_start <= f->data_end && f->data_end <= DS_BIT_MAX;
}

static int insert_field(ds_proto_t *p, const lap_sig_field_t *field, const char *name, bool manual)
{
    if (p->nfield == DS_FIELD_MAX) return DS_ENOMEM;
    int i = p->nfield++;
    while (i && p->field[i - 1].start > field->start) {
        p->field[i] = p->field[i - 1];
        memcpy(p->field_name[i], p->field_name[i - 1], sizeof(p->field_name[i]));
        --i;
    }
    uint32_t low = (1u << i) - 1u;
    p->manual = (uint16_t)((p->manual & low) | ((p->manual & ~low) << 1) | ((uint32_t)manual << i));
    p->field[i] = *field;
    snprintf(p->field_name[i], sizeof(p->field_name[i]), "%s", name);
    return i;
}

static void erase_field(ds_proto_t *p, int f)
{
    size_t tail = --p->nfield - f;
    memmove(p->field + f, p->field + f + 1, tail * sizeof(*p->field));
    memmove(p->field_name + f, p->field_name + f + 1, tail * sizeof(*p->field_name));
    const uint32_t low = (1u << f) - 1u;
    p->manual = (uint16_t)((p->manual & low) | ((p->manual >> 1) & ~low));
}

int ds_field_add(int p, uint8_t type, uint16_t start, uint16_t end)
{
    protocol_t *z = protocol(p);
    lap_sig_field_t f = {.type = type, .show = field_show(type), .crc = -1, .start = start, .end = end};
    if (!z || !valid_field(&f)) return DS_EINVAL;
    int r = insert_field(&z->proto, &f, "", true);
    if (r >= 0) { z->refresh = true; save_protocol(p, false); }
    return r;
}

int ds_field_set(int p, int f, const lap_sig_field_t *field)
{
    protocol_t *z = protocol(p);
    if (!z || f < 0 || f >= z->proto.nfield || !valid_field(field)) return DS_EINVAL;
    char name[sizeof(z->proto.field_name[0])];
    memcpy(name, z->proto.field_name[f], sizeof(name));
    lap_sig_field_t copy = *field;
    if (copy.type != z->proto.field[f].type && copy.show == z->proto.field[f].show)
        copy.show = field_show(copy.type);
    erase_field(&z->proto, f);
    insert_field(&z->proto, &copy, name, true);
    z->refresh = true;
    save_protocol(p, false);
    return 0;
}

int ds_field_name(int p, int f, const char *name)
{
    protocol_t *z = protocol(p);
    if (!z || !name || f < 0 || f >= z->proto.nfield) return DS_EINVAL;
    snprintf(z->proto.field_name[f], sizeof(z->proto.field_name[f]), "%s", name);
    z->proto.manual |= (uint16_t)(1u << f);
    save_protocol(p, false);
    return 0;
}

int ds_field_remove(int p, int f)
{
    protocol_t *z = protocol(p);
    if (!z || f < 0 || f >= z->proto.nfield) return DS_EINVAL;
    erase_field(&z->proto, f);
    z->refresh = true;
    save_protocol(p, false);
    return 0;
}

int ds_proto_find_fields(int p)
{
    protocol_t *z = protocol(p);
    if (!z) return DS_EINVAL;
    z->stored = false;
    z->find = true;
    return 0;
}

static const lap_sig_field_t *anchor(const ds_proto_t *p)
{
    const lap_sig_field_t *pre = NULL;
    if (p) for (int f = 0; f < p->nfield; ++f) {
        if (p->field[f].type == LAP_SIG_F_SYNC) return &p->field[f];
        if (p->field[f].type == LAP_SIG_F_PREAMBLE) pre = &p->field[f];
    }
    return pre;
}

static uint32_t find_pattern(const uint8_t *bits, uint32_t n, const uint8_t *pattern, uint32_t width,
                             uint32_t near)
{
    if (!bits || !width || width > n) return UINT32_MAX;
    if (near <= n - width && !memcmp(bits + near, pattern, width)) return near;
    for (uint32_t i = 0; i <= n - width; ++i)
        if (bits[i] == pattern[0] && !memcmp(bits + i, pattern, width)) return i;
    return UINT32_MAX;
}

static void refresh_fields(int p, bool find)
{
    protocol_t *z = protocol(p);
    ds_proto_t *q = &z->proto;
    const int rows = q->nmsg;
    if (!rows) return;

    if (find) {
        size_t nbits = 0;
        for (int i = 0; i < ncaps; ++i) {
            const ds_cap_t *c = &captures[i]->cap;
            if (c->proto == p && c->stage == DS_ST_DONE) nbits += c->ndec;
        }
        const size_t row_bytes = (size_t)rows * sizeof(lap_sig_msg_t);
        /* a byte a bit of the longest message keeps the checksum search quick */
        const size_t hist_bytes = nbits <= 256 * sizeof(uint32_t) ? 256 * sizeof(uint32_t) : DS_BIT_MAX;
        /* Finding fields is optional under memory pressure. The scratch
           allocation must not evict members while building this table. */
        size_t need = hist_bytes + row_bytes + nbits;
        if (ws.size < need && heap_bytes - ws.size + need <= DS_MEMORY_LIMIT)
            scratch(need, NULL);
        if (nbits && ws.size >= need) {
            measuring.iq = NULL;
            lap_sig_msg_t *msgs = (lap_sig_msg_t *)((uint8_t *)ws.buf + hist_bytes);
            uint8_t *bits = (uint8_t *)msgs + row_bytes;
            uint32_t first = 0, row = 0;
            for (int i = 0; i < ncaps; ++i) {
                const ds_cap_t *c = &captures[i]->cap;
                if (c->proto != p || c->stage != DS_ST_DONE || !c->ndec) continue;
                memcpy(bits + first, c->dec, c->ndec);
                for (int m = 0; m < c->nmsg; ++m)
                    if (c->dlen[m]) msgs[row++] = (lap_sig_msg_t){.first_bit = first + c->dfirst[m], .nbits = c->dlen[m]};
                first += c->ndec;
            }
            lap_sig_msgs_t set = {msgs, row, row, bits, first, first, NULL};
            lap_sig_field_t found[DS_FIELD_MAX];
            lap_sig_ws_t hist = {ws.buf, hist_bytes};
            int count = lap_sig_find_fields(&set, &hist, found, DS_FIELD_MAX);
            if (count >= 0) {
                for (int i = q->nfield - 1; i >= 0; --i)
                    if (!(q->manual & (1u << i))) erase_field(q, i);
                for (int f = 0; f < count; ++f) {
                    bool covered = false;
                    for (int i = 0; i < q->nfield; ++i) {
                        const lap_sig_field_t *manual = &q->field[i];
                        if ((q->manual & (1u << i)) &&
                            (manual->type == found[f].type ||
                             (manual->start < found[f].end && found[f].start < manual->end)))
                            covered = true;
                    }
                    if (!covered) insert_field(q, &found[f], "", false);
                }
                save_protocol(p, true);
            }
        }
    }

    int c0, m0;
    const uint8_t *pattern = NULL;
    uint32_t start = 0, width = 0, latest = 0;
    const lap_sig_field_t *a = anchor(q);
    if (a && ds_proto_row(p, 0, &c0, &m0)) {
        uint32_t n = ds_msg_bits(c0, m0, &pattern);
        if (a->end <= n) {
            start = a->start;
            width = a->end - a->start;
            pattern += start;
        }
    }
    const lap_sig_field_t *crc = checksum(q);
    for (int i = 0; i < ncaps; ++i) {
        capture_t *e = captures[i];
        const ds_cap_t *c = &e->cap;
        if (c->proto != p || c->stage != DS_ST_DONE) continue;
        for (int m = 0; m < c->nmsg; ++m) {
            const uint8_t *bits = c->dec ? c->dec + c->dfirst[m] : NULL;
            uint32_t pos = find_pattern(bits, c->dlen[m], pattern, width, start);
            e->align[m] = pos;
            if (pos != UINT32_MAX && pos > latest) latest = pos;
            e->cap.crc_ok[m] = (int8_t)crc_ok(crc, bits, c->dlen[m]);
        }
    }
    for (int i = 0; i < ncaps; ++i) {
        capture_t *e = captures[i];
        if (e->cap.proto != p || e->cap.stage != DS_ST_DONE) continue;
        for (int m = 0; m < e->cap.nmsg; ++m)
            e->align[m] = e->align[m] == UINT32_MAX ? 0 : latest - e->align[m];
    }

}

static void run_analysis(void)
{
    capture_t *e = entry(work.cap);
    if (e) {
        ds_cap_t *c = &e->cap;
        switch (c->stage) {
        case DS_ST_QUEUED: c->stage = DS_ST_ESTIMATE; break;
        case DS_ST_ESTIMATE: estimate(e); break;
        case DS_ST_DEMOD: demodulate(e); break;
        case DS_ST_DECODE:
            if (e->move_to != -2) attach(e);
            decode(e);
            break;
        }
        return;
    }
    for (int i = 0; i < nprotos; ++i) if (protocols[i].find || protocols[i].refresh) {
        bool find = protocols[i].find;
        protocols[i].find = protocols[i].refresh = false;
        refresh_fields(i, find);
        return;
    }
}

static void refresh_work(void)
{
    work = (ds_work_t){.cap = -1};
    for (int i = 0; i < ncaps; ++i) {
        const capture_t *e = captures[i];
        int stage = e->cap.stage;
        if (stage < DS_ST_QUEUED || stage > DS_ST_DECODE) continue;
        if (stage == DS_ST_QUEUED && !settings.auto_analyse) { ++work.waiting; continue; }
        if (stage != DS_ST_DECODE && (!e->cap.iq || e->reload)) { ++work.waiting; continue; }
        if (work.cap < 0) {
            work.cap = i;
            work.stage = (uint8_t)stage;
        } else ++work.waiting;
    }
    if (work.cap < 0 && reader.entry) {
        work.cap = index_of(reader.entry);
        work.stage = DS_ST_READING;
    }
}

static const ds_proto_t *edit_proto(void) { return edit.entry ? ds_proto(edit.entry->cap.proto) : NULL; }

int ds_edit_open(int c, int m)
{
    const uint8_t *bits;
    uint32_t n = ds_msg_bits(c, m, &bits);
    if (!n) return DS_ENOTREADY;
    edit.entry = entry(c);
    edit.msg = m;
    edit.n = edit.original_n = n;
    memcpy(edit.original, bits, n);
    memcpy(edit.bits, bits, n);
    return 0;
}

void ds_edit_close(void) { edit.entry = NULL; edit.n = edit.original_n = 0; }
bool ds_editing(void) { return edit.entry != NULL; }
int ds_edit_cap(void) { return index_of(edit.entry); }
int ds_edit_msg(void) { return edit.entry ? edit.msg : -1; }
uint32_t ds_edit_bits(const uint8_t **bits)
{
    if (bits) *bits = edit.entry ? edit.bits : NULL;
    return edit.n;
}

uint32_t ds_edit_changed(uint8_t *mask, uint32_t cap)
{
    uint32_t n = edit.n > edit.original_n ? edit.n : edit.original_n;
    if (!edit.entry || !mask) return 0;
    if (n > cap) n = cap;
    for (uint32_t i = 0; i < n; ++i)
        mask[i] = (uint8_t)(i >= edit.n || i >= edit.original_n || edit.bits[i] != edit.original[i]);
    return n;
}

bool ds_edit_dirty(void)
{
    return edit.entry && (edit.n != edit.original_n || memcmp(edit.bits, edit.original, edit.n));
}

int ds_edit_crc_ok(void) { return crc_ok(checksum(edit_proto()), edit.bits, edit.n); }

static void fix_edit(void)
{
    const lap_sig_field_t *crc = checksum(edit_proto());
    if (settings.send.fix_crc && crc) lap_sig_crc_fix(crc, edit.bits, edit.n);
}

int ds_edit_flip(uint32_t bit)
{
    if (!edit.entry || bit >= edit.n) return DS_EINVAL;
    edit.bits[bit] ^= 1;
    fix_edit();
    return 0;
}

int ds_edit_put(uint32_t first, uint32_t n, const uint8_t *bits)
{
    if (!edit.entry || !bits || first > edit.n || n > edit.n - first) return DS_EINVAL;
    memmove(edit.bits + first, bits, n);
    for (uint32_t i = 0; i < n; ++i) edit.bits[first + i] = edit.bits[first + i] != 0;
    fix_edit();
    return 0;
}

int ds_edit_insert(uint32_t at, uint32_t n)
{
    if (!edit.entry || at > edit.n || n > DS_BIT_MAX - edit.n) return DS_EINVAL;
    memmove(edit.bits + at + n, edit.bits + at, edit.n - at);
    memset(edit.bits + at, 0, n);
    edit.n += n;
    fix_edit();
    return 0;
}

int ds_edit_remove(uint32_t at, uint32_t n)
{
    if (!edit.entry || at > edit.n || n > edit.n - at) return DS_EINVAL;
    memmove(edit.bits + at, edit.bits + at + n, edit.n - at - n);
    edit.n -= n;
    fix_edit();
    return 0;
}

static const lap_sig_field_t *edit_field(int f)
{
    const ds_proto_t *p = edit_proto();
    return p && f >= 0 && f < p->nfield ? &p->field[f] : NULL;
}

uint64_t ds_edit_field(int f) { return field_value(edit_field(f), edit.bits, edit.n); }

int ds_edit_field_set(int f, uint64_t value)
{
    const lap_sig_field_t *field = edit_field(f);
    if (!field || field->end > edit.n || field->end - field->start > 64) return DS_EINVAL;
    uint32_t n = field->end - field->start;
    /* The library reverses whole octets for little-endian field values. */
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t shift = n - 1 - i;
        if (field->little_endian && n % 8 == 0) shift = (i / 8) * 8 + (7 - i % 8);
        edit.bits[field->start + i] = (uint8_t)((value >> shift) & 1u);
    }
    fix_edit();
    return 0;
}

int ds_edit_field_step(int f, int delta) { return ds_edit_field_set(f, ds_edit_field(f) + (uint64_t)(int64_t)delta); }

void ds_edit_revert(void)
{
    if (!edit.entry) return;
    edit.n = edit.original_n;
    memcpy(edit.bits, edit.original, edit.n);
}

static uint32_t encoded_size(const lap_sig_chain_t *chain, uint32_t n)
{
    for (int i = 0; i < chain->nstep; ++i) if (chain->step[i].op == LAP_SIG_OP_EDGE) n *= 2;
    return n;
}

#define RUN_GAP_US  200000u     /* the next copy of a held button starts within this */
#define AUTO_COPIES 5u          /* for a capture that holds one copy and no more were heard */
#define AUTO_GAP_CHIPS 31u      /* the pause the common fixed-code remotes leave */
#define JOIN_MAX_MS 900u        /* the LR2021's longest upload; the check reads 1 s */

typedef struct {
    uint32_t gap_chips;
    uint16_t join;              /* copies that fit one send, 1 = one send each */
} send_plan_t;

/* A held button reaches the list as one capture a copy when its pause is
   longer than HANG. Follow the same message from capture to capture, both
   ways from this one. Returns the copies in that run, *gap_us their shortest
   spacing (a copy that was missed must not stretch it). */
static unsigned held_run(const capture_t *e, int msg, uint32_t *gap_us)
{
    const ds_cap_t *c = &e->cap;
    const uint32_t n = c->dlen[msg], rate = c->meta.rate_hz;
    unsigned copies = 1;
    *gap_us = UINT32_MAX;
    if (!e->live || !rate || !c->dec || (c->mark & DS_MARK_CHECK)) return 1;
    for (int back = 0; back < 2; ++back) {
        uint64_t at = c->meta.start_us +
                      (uint64_t)(back ? c->msg[msg].start_pair : c->msg[msg].end_pair) * 1000000u / rate;
        for (bool found = true; found && copies < 64u;) {
            uint64_t next = 0;
            uint32_t gap = RUN_GAP_US + 1u;
            found = false;
            for (int i = 0; i < ncaps; ++i) {
                const ds_cap_t *o = &captures[i]->cap;
                /* The same rate and tuning stand for the same radio. */
                if (!captures[i]->live || o->stage != DS_ST_DONE || !o->dec || (o->mark & DS_MARK_CHECK) ||
                    o->meta.rate_hz != rate || o->meta.center_hz != c->meta.center_hz) continue;
                for (int j = 0; j < o->nmsg; ++j) {
                    if (o->dlen[j] != n || memcmp(o->dec + o->dfirst[j], c->dec + c->dfirst[msg], n)) continue;
                    const uint64_t start = o->meta.start_us + (uint64_t)o->msg[j].start_pair * 1000000u / rate;
                    const uint64_t end = o->meta.start_us + (uint64_t)o->msg[j].end_pair * 1000000u / rate;
                    if (back ? end > at || at - end >= gap : start < at || start - at >= gap) continue;
                    gap = (uint32_t)(back ? at - end : start - at);
                    next = back ? start : end;
                    found = true;
                }
            }
            if (!found) break;
            at = next;
            ++copies;
            if (gap < *gap_us) *gap_us = gap;
        }
    }
    return copies;
}

static uint32_t ms_chips(uint32_t ms, uint32_t bitrate)
{
    return (uint32_t)(((uint64_t)ms * bitrate + 999u) / 1000u);
}

static int prepare_send(int ci, int m, lap_bits_config_t *cfg, send_plan_t *plan,
                        const uint8_t **bits, char *why, size_t cap)
{
    *plan = (send_plan_t){.join = 1};
    if (signal.receive_only || (entry(ci) && entry(ci)->bundled)) {
        snprintf(why, cap, "receive-only capture");
        return DS_ECANTSEND;
    }
    const ds_cap_t *c = ds_cap(ci);
    const ds_radio_t *r = ds_radio(settings.tx);
    uint32_t n = m == -1 && edit.entry == entry(ci) ? ds_edit_bits(bits) : ds_msg_bits(ci, m, bits);
    if (tx_busy()) { snprintf(why, cap, "a send is already running"); return DS_EBUSY; }
    if (c && c->sig.mod == LAP_SIG_CHIRP) { snprintf(why, cap, "chirps are not sent"); return DS_ECANTSEND; }
    if (c && c->sig.mod == LAP_SIG_PSK) { snprintf(why, cap, "PSK has no sender"); return DS_ECANTSEND; }
    if (!c || c->stage != DS_ST_DONE || !n) { snprintf(why, cap, "choose a decoded message"); return DS_ENOTREADY; }
    if (!r || !r->can_send) { snprintf(why, cap, "pick a sending radio"); return DS_ENORADIO; }
    if (r->info.busy && !(listening && settings.rx == settings.tx)) {
        snprintf(why, cap, "%s is busy%s%.28s", r->info.name, r->info.why[0] ? ": " : "", r->info.why);
        return DS_EBUSY;
    }
    int check = ds_check_radio();
    const ds_radio_t *ck = ds_radio(check);
    if (settings.send.check && ck && ck->info.busy && !(listening && settings.rx == check)) {
        snprintf(why, cap, "%s is busy%s%.28s", ck->info.name, ck->info.why[0] ? ": " : "", ck->info.why);
        return DS_EBUSY;
    }
    *cfg = (lap_bits_config_t){.size = sizeof(*cfg), .version = 1, .port = LAP_PORT_TX,
        .bt_tenths = settings.send.bt_tenths, .power_dbm = settings.send.power_dbm};
    if (lap_sig_tx_settings(&c->sig, c->meta.center_hz, &cfg->modulation, &cfg->bitrate,
                            &cfg->deviation_hz, &cfg->frequency_hz) < 0) {
        snprintf(why, cap, "could not measure how to send it");
        return DS_ENOTREADY;
    }
    if (cfg->modulation == LAP_BITS_FSK && cfg->bt_tenths) cfg->modulation = LAP_BITS_GFSK;
    if (!(r->send_mods & (1u << cfg->modulation))) {
        snprintf(why, cap, "%s cannot send this modulation", r->info.name);
        return DS_ECANTSEND;
    }
    int64_t hz = (int64_t)cfg->frequency_hz + settings.send.trim_hz;
    if (hz <= 0 || (uint64_t)hz < r->info.min_hz || (uint64_t)hz > r->info.max_hz) {
        snprintf(why, cap, "frequency is out of range for %s", r->info.name);
        return DS_ECANTSEND;
    }
    if (settings.send.check && ck && ((uint64_t)hz < ck->info.min_hz || (uint64_t)hz > ck->info.max_hz)) {
        snprintf(why, cap, "needs a second LR2021 at this frequency");
        return DS_ENORADIO;
    }
    cfg->frequency_hz = (uint64_t)hz;
    cfg->nbits = encoded_size(chain_for(c), n);
    uint32_t limit = r->send_max_bits;
    if (r->info.kind == LAP_RADIO_KIND_LR2021 && cfg->modulation == LAP_BITS_OOK) limit = 2040;
    if (r->info.kind == LAP_RADIO_KIND_HACKRF) {
        uint32_t rate = cfg->bitrate * 4;
        if (rate < 2000000u) rate = 2000000u;
        uint32_t nyquist = 2u * (cfg->bitrate + cfg->deviation_hz);
        if (rate < nyquist) rate = nyquist;
        uint32_t max = (uint32_t)(UINT64_C(32767) * cfg->bitrate / rate);
        if (limit > max) limit = max;
    }
    if (cfg->nbits > limit) {
        snprintf(why, cap, "longer than %s sends (%lu bits)", r->info.name, (unsigned long)limit);
        return DS_ETOOLONG;
    }
    int msg = m < 0 ? edit.msg : m;
    cfg->repeat = settings.send.repeat;
    cfg->gap_ms = settings.send.gap_ms;
    if (!cfg->repeat || cfg->gap_ms == UINT16_MAX) {
        unsigned copies = 0;
        int first = c->same_as[msg];
        uint64_t gaps = 0;
        unsigned ngap = 0;
        int previous = -1;
        for (int i = first; i < c->nmsg; ++i) {
            if (c->same_as[i] != first) continue;
            ++copies;
            if (previous >= 0) {
                uint32_t end = c->msg[previous].end_pair;
                if (c->msg[i].start_pair > end) gaps += c->msg[i].start_pair - end;
                ++ngap;
            }
            previous = i;
        }
        uint32_t run_us = UINT32_MAX;
        const bool ook = cfg->modulation == LAP_BITS_OOK;
        if (ook && copies < 2) {
            copies = held_run(entry(ci), msg, &run_us);
            if (copies < 2) copies = AUTO_COPIES;
        }
        if (!cfg->repeat) cfg->repeat = copies ? (uint16_t)copies : 1;
        if (cfg->gap_ms == UINT16_MAX) {
            if (!ngap) {
                /* After the last message comes only the end of the capture. */
                const int before = !ook || msg + 1 < c->nmsg ? msg : msg - 1;
                gaps = before >= 0 ? c->msg[before].pause_pairs : 0;
                ngap = 1;
            }
            uint64_t us = c->meta.rate_hz ? gaps * 1000000u / ngap / c->meta.rate_hz : 0;
            if (ook && !us) {
                /* The capture ended, so the pause was longer than HANG. */
                uint32_t chips = ms_chips(settings.listen.hang_ms + 1u, cfg->bitrate);
                if (chips < AUTO_GAP_CHIPS) chips = AUTO_GAP_CHIPS;
                us = run_us != UINT32_MAX ? run_us : (uint64_t)chips * 1000000u / cfg->bitrate;
            }
            plan->gap_chips = (uint32_t)((us * cfg->bitrate + 500000u) / 1000000u);
            us = (us + 500u) / 1000u;
            cfg->gap_ms = (uint16_t)(us > 10000u ? 10000u : us);
        } else plan->gap_chips = ms_chips(cfg->gap_ms, cfg->bitrate);
    } else plan->gap_chips = ms_chips(cfg->gap_ms, cfg->bitrate);
    if (cfg->repeat > 64 || cfg->gap_ms > 10000) {
        snprintf(why, cap, "too many copies or too long a gap");
        return DS_EINVAL;
    }
    /* A receiver wants the copies at the remote's own spacing, and a radio
       that loads each copy afresh cannot keep it. */
    if (cfg->modulation == LAP_BITS_OOK && cfg->repeat > 1 && plan->gap_chips) {
        const uint32_t step = cfg->nbits + plan->gap_chips;
        uint32_t most = (uint32_t)((uint64_t)cfg->bitrate * JOIN_MAX_MS / 1000u) & ~7u;
        if (most > limit) most = limit;
        uint32_t join = (most + plan->gap_chips) / step;
        if (join > DS_MSG_MAX) join = DS_MSG_MAX;
        if (join > cfg->repeat) join = cfg->repeat;
        if (join > 1) plan->join = (uint16_t)join;
    }
    return 0;
}

bool ds_send_plan(int c, int m, uint16_t *copies, uint16_t *gap_ms)
{
    char why[64];
    lap_bits_config_t cfg;
    send_plan_t plan;
    const uint8_t *bits;
    if (prepare_send(c, m, &cfg, &plan, &bits, why, sizeof(why)) < 0) return false;
    *copies = cfg.repeat;
    *gap_ms = cfg.gap_ms;
    return true;
}

const char *ds_send_blocked(int c, int m)
{
    static char why[64];
    lap_bits_config_t cfg;
    send_plan_t plan;
    const uint8_t *bits;
    return prepare_send(c, m, &cfg, &plan, &bits, why, sizeof(why)) < 0 ? why : NULL;
}

static void free_check_iq(void)
{
    if (tx.iq) {
        iq_bytes -= 2u * tx.pairs;
        release(tx.iq, 2u * tx.pairs);
        tx.iq = NULL;
    }
}

static void end_check(void)
{
    stop_session(&tx.listener);
    free_check_iq();
    tx.read_stage = 0;
}

static void send_failed(int error, const char *why)
{
    end_check();
    send_status.state = DS_TX_FAILED;
    send_status.err = (int16_t)error;
    snprintf(send_status.why, sizeof(send_status.why), "%s", why);
    lap_log("dissect send failed r %d radio %d: %s", error, send_status.radio, why);
    post(DS_NOTE_ALARM, why, 'r', "RADIO");
}

int ds_send(int c, int m)
{
    char why[64];
    const uint8_t *bits;
    lap_bits_config_t cfg;
    send_plan_t plan;
    int r = prepare_send(c, m, &cfg, &plan, &bits, why, sizeof(why));
    if (r < 0) {
        post(DS_NOTE_WARN, why, r == DS_EBUSY || r == DS_ENORADIO ? 'r' : 0, "RADIO");
        return r;
    }
    const capture_t *e = entry(c);
    const uint32_t n = m < 0 ? edit.n : e->cap.dlen[m];
    memset(&tx, 0, sizeof(tx));
    tx.cfg = cfg;
    tx.copy_bits = cfg.nbits;
    tx.gap_chips = plan.gap_chips;
    tx.join = plan.join;
    if (plan.join > 1) {
        tx.cfg.nbits = plan.join * (cfg.nbits + plan.gap_chips) - plan.gap_chips;
        tx.cfg.repeat = cfg.repeat / plan.join;
        tx.rest = cfg.repeat % plan.join;
        /* Further apart than the check's HANG, so each send is a burst. */
        if (tx.cfg.gap_ms <= 9980u) tx.cfg.gap_ms += 20u;
    }
    tx.sig = e->cap.sig;
    tx.chain = *chain_for(&e->cap);
    const lap_sig_field_t *a = anchor(ds_proto(e->cap.proto));
    if (a && a->end <= n && (a->type == LAP_SIG_F_SYNC || a->end < n)) {
        tx.preamble = a->type == LAP_SIG_F_PREAMBLE;
        tx.sync_at = tx.preamble ? a->end : a->start;
        tx.sync_n = a->end - a->start;
    }
    memcpy(tx.expected, bits, n);
    tx.expected_n = n;
    tx.keep = settings.send.keep_check;
    int check = settings.send.check ? ds_check_radio() : -1;
    send_status = (ds_send_status_t){
        .state = DS_TX_ARMING, .radio = settings.tx, .check_radio = (int8_t)check,
        .cap = (int16_t)c, .msg = (int16_t)m, .nbits = cfg.nbits, .modulation = cfg.modulation,
        .frequency_hz = cfg.frequency_hz, .bitrate = cfg.bitrate, .deviation_hz = cfg.deviation_hz,
        .repeat = cfg.repeat, .gap_ms = cfg.gap_ms, .queued_ms = lap_millis(),
        .first_error = -1, .check_cap = -1, .check_gain = -1, .next_gain = -1,
    };
    tx.deadline = send_status.queued_ms + 1500u;
    return 0;
}

const ds_send_status_t *ds_send_status(void) { return &send_status; }

void ds_send_cancel(void)
{
    if (!tx_busy()) return;
    if (tx.handle > 0) lap_tx_cancel(tx.handle);
    end_check();
    send_status.state = DS_TX_FAILED;
    send_status.err = LAP_IO_ECANCELLED;
    snprintf(send_status.why, sizeof(send_status.why), "send cancelled");
    post(DS_NOTE_INFO, "send cancelled", 0, NULL);
}

static bool expired(uint32_t at) { return (int32_t)(lap_millis() - at) >= 0; }

#ifdef DISSECT_SIM_TEST
static unsigned sim_test_stage, sim_test_shown;
static bool sim_test_started, sim_test_loaded;

/* What a tuner hands over beside a loud sender: the marks flattened at the
   top, its DC loop pulled along and let go slowly, and the sender's leftover
   carrier standing in the spaces. */
static void sim_test_heard(void)
{
    const char *which = getenv("DISSECT_SIM_CASE");
    if (!which || strcmp(which, "loud") || !tx.iq || send_status.modulation != LAP_BITS_OOK) return;
    uint32_t top = 1, from = tx.pairs, end = 0;
    for (uint32_t i = 0; i < 2u * tx.pairs; ++i) if ((uint32_t)abs(tx.iq[i]) > top) top = (uint32_t)abs(tx.iq[i]);
    for (uint32_t i = 0; i < tx.pairs; ++i) {
        if (abs(tx.iq[2u * i]) + abs(tx.iq[2u * i + 1u]) <= (int)top / 2) continue;
        if (from == tx.pairs) from = i;
        end = i + 1u;
    }
    float loop[2] = {0.0f, 0.0f}, left[2] = {1.0f, 0.0f}, turn[2] = {1.0f, 0.0f};
    for (uint32_t i = 0; i < tx.pairs; ++i) {
        float x = 10.0f * tx.iq[2u * i] / (float)top, y = 10.0f * tx.iq[2u * i + 1u] / (float)top;
        if (x * x + y * y >= 16.0f) {           /* a mark: where its carrier is, and how it turns */
            const float size = sqrtf(x * x + y * y), re = x / size, im = y / size;
            turn[0] += (re * left[0] + im * left[1] - turn[0]) / 64.0f;
            turn[1] += (im * left[0] - re * left[1] - turn[1]) / 64.0f;
            left[0] = re;
            left[1] = im;
        } else if (i >= from && i < end) {
            const float size = sqrtf(turn[0] * turn[0] + turn[1] * turn[1]);
            x = (left[0] * turn[0] - left[1] * turn[1]) / size;
            y = (left[0] * turn[1] + left[1] * turn[0]) / size;
            left[0] = x;
            left[1] = y;
        }
        const float size = sqrtf(x * x + y * y), gain = size > 0.0f ? tanhf(size) / size : 0.0f;
        x *= gain;
        y *= gain;
        loop[0] += (x - loop[0]) / 250.0f;
        loop[1] += (y - loop[1]) / 250.0f;
        tx.iq[2u * i] = (int8_t)lrintf(90.0f * (x - 0.5f * loop[0]));
        tx.iq[2u * i + 1u] = (int8_t)lrintf(90.0f * (y - 0.5f * loop[1]));
    }
    tx.meta.peak_tenths_dbfs = -30;
}

/* The bits as they are handed to the radio, for the test to take apart. */
static void sim_test_sent(void)
{
    lap_log("dissect sent nbits %lu repeat %u rest %u bitrate %lu", (unsigned long)tx.cfg.nbits,
            tx.cfg.repeat, tx.rest, (unsigned long)tx.cfg.bitrate);
    const uint32_t bytes = (tx.cfg.nbits + 7u) / 8u;
    for (uint32_t at = 0; at < bytes; at += 48) {
        char line[97] = "";
        for (uint32_t n = 0; n < 48 && at + n < bytes; ++n) snprintf(line + 2 * n, 3, "%02X", tx.packed[at + n]);
        lap_log("dissect chips %s", line);
    }
}
#endif

/* Split send bits (one per byte) into what an FSK packet engine sends:
   its own preamble (as long as the leading 1010 run), a sync of 8..32 bits,
   then whole bytes, MSB first. NULL when it fits, else why not. */
static const char *packet_split(const uint8_t *bits, uint32_t n)
{
    const uint32_t rate = tx.cfg.bitrate, dev = tx.cfg.deviation_hz;
    if (rate < 600u || rate > 300000u || dev < 600u || dev > 200000u)
        return "baud or deviation is outside SX1262 range";
    uint32_t run = n ? 1u : 0u;
    while (run < n && bits[run] != bits[run - 1]) ++run;
    const uint32_t strip = run >= 8u ? run : 0u;
    const uint32_t rem = n - strip;
    if (rem < 16u) return "too short to send as a packet";
    const uint32_t sb = rem >= 40u ? 32u : (rem - 8u) / 8u * 8u;
    const uint32_t body = rem - sb, bytes = (body + 7u) / 8u;
    if (bytes > PK_PAYLOAD) return "longer than an SX1262 packet (255 bytes)";
    uint32_t word = 0;
    for (uint32_t i = 0; i < sb; ++i) if (bits[strip + i]) word |= 1u << (31u - i);
    memset(tx.packed, 0, bytes);
    for (uint32_t i = 0; i < body; ++i)
        if (bits[strip + sb + i]) tx.packed[i / 8u] |= (uint8_t)(0x80u >> (i % 8u));
    tx.pk_len = (uint16_t)bytes;
    tx.pk = (lap_packet_config_t){
        .size = sizeof(tx.pk), .version = 1, .frequency_hz = tx.cfg.frequency_hz,
        .bitrate = rate, .bandwidth_hz = rate + 2u * dev, .deviation_hz = dev, .sync_word = word,
        .preamble = (uint16_t)(strip ? (strip > 4000u ? 4000u : strip) : 8u),
        .modulation = LAP_MOD_FSK, .sync_bits = (uint8_t)sb, .payload_bytes = (uint8_t)bytes,
        .power_dbm = tx.cfg.power_dbm, .port = LAP_PORT_TX,
    };
    return NULL;
}

static void packet_send(void)
{
    int h = lap_tx_packet(send_status.radio, &tx.pk, tx.packed, tx.pk_len);
    if (h < 0) {
        send_failed(h, h == LAP_RX_EBUSY ? "sending radio is busy" :
                       h == LAP_IO_EPOWER ? "power is outside the radio range" :
                       h == LAP_RX_ERANGE ? "send settings are outside radio range" : "radio could not send");
        return;
    }
    tx.handle = h;
    ++tx.pk_sent;
    send_status.state = DS_TX_SENDING;
}

/* The gain for a USB tuner beside the sender, tenths of a dB: its AGC is set
   for weak signals and near 30 dB clipped at 0 dBm, while 0 dB heard nothing
   of -9 dBm. 15 dB up to -9 dBm, falling to none at +5 dBm. */
static int check_gain_for(int power_dbm)
{
    return power_dbm <= -9 ? 150 : power_dbm >= 5 ? 0 : (5 - power_dbm) * 150 / 14;
}

#define CHECK_GAIN_UP   150     /* after a check that heard nothing */
#define CHECK_GAIN_DOWN 100     /* after one that was overloaded; not the same step, or it swings */
#define CHECK_LOUD      (-40)   /* tenths of a dBFS: a tuner this full is overloaded, clipped or not */
#define CHECK_GAIN_ANY  INT16_MAX

static int check_gain_now(const ds_radio_t *r, int radio, int power_dbm)
{
    if (check_gain.radio != radio) {
        check_gain.radio = (int8_t)radio;
        check_gain.step = 0;
        check_gain.loud = CHECK_GAIN_ANY;
    }
    const int top = r->info.gain_max > 0 && r->info.gain_max < 450 ? r->info.gain_max : 450;
    const int gain = check_gain_for(power_dbm) + check_gain.step;
    return gain < 0 ? 0 : gain > top ? top : gain;
}

/* After the send: what the next check should use, -1 when it stays. */
static int check_gain_learn(const ds_radio_t *r, int radio, int power_dbm, bool silent, bool loud)
{
    const int was = check_gain_now(r, radio, power_dbm);
    const int16_t step = check_gain.step;
    if (!silent && !loud) return -1;
    /* From the gain it really had, so a limit does not pile up steps. */
    const int had = was - check_gain_for(power_dbm);
    if (loud) {
        check_gain.loud = (int16_t)had;
        check_gain.step = (int16_t)(had - CHECK_GAIN_DOWN);
    } else {
        /* Up, but not to what was too much. Silence right under that says the
           radios have moved apart, and then it no longer counts. */
        const int under = check_gain.loud - CHECK_GAIN_DOWN / 2;
        if (had >= under) check_gain.loud = CHECK_GAIN_ANY;
        check_gain.step = (int16_t)(had + CHECK_GAIN_UP >= check_gain.loud ? under : had + CHECK_GAIN_UP);
    }
    const int next = check_gain_now(r, radio, power_dbm);
    if (next == was) { check_gain.step = step; return -1; }
    return next;
}

static int send_bits_now(void)
{
    int h = lap_tx_bits(send_status.radio, &tx.cfg, tx.packed);
    if (h < 0) {
        const char *reason = h == LAP_RX_EBUSY ? "sending radio is busy" :
                             h == LAP_IO_EPOWER ? "power is outside the radio range" :
                             h == LAP_IO_ESIZE ? "message is too long for the radio" :
                             h == LAP_RX_ERANGE ? "send settings are outside radio range" : "radio could not send";
        send_failed(h, reason);
        return h;
    }
    tx.handle = h;
    send_status.state = DS_TX_SENDING;
    return h;
}

static void arm_send(void)
{
    int ck = send_status.check_radio;
    if (ck >= 0 && tx.listener <= 0) {
        if (listening && settings.rx == ck) {
            if (reader.handle == listening) return;
            stop_session(&listening);
            tx.resume = true;
            listen_status.state = LAP_BURST_PAUSED;
            listen_status.waiting = 0;
            return;
        }
        lap_burst_config_t cfg = burst_cfg(&settings.listen);
        cfg.center_hz = tx.cfg.frequency_hz;
#ifdef DISSECT_SIM_TEST
        /* Detune the second SIM-only check beyond the simulated filter. */
        if (sim_test_stage == 2) cfg.center_hz += 1000000;
#endif
        cfg.bandwidth_hz = 0;
        cfg.min_us = 0;
        cfg.hang_ms = 12;
        /* Joined copies are one burst: a receiver busy with the end of one
           would miss the start of the next. */
        if (tx.join > 1 && send_status.gap_ms > 8u)
            cfg.hang_ms = (uint16_t)(send_status.gap_ms > 496u ? 500u : send_status.gap_ms + 4u);
        cfg.flags = LAP_BURST_ONLY_TX;
        const ds_radio_t *cr = ds_radio(ck);
        tx.own_gain = cfg.gain_tenths_db == LAP_GAIN_AUTO && cr &&
            (cr->info.kind == LAP_RADIO_KIND_RTL || cr->info.kind == LAP_RADIO_KIND_HACKRF);
        if (tx.own_gain)
            cfg.gain_tenths_db = send_status.check_gain = (int16_t)check_gain_now(cr, ck, tx.cfg.power_dbm);
        uint64_t duration = ((uint64_t)(tx.cfg.nbits + 16u) * 1000u + tx.cfg.bitrate - 1) / tx.cfg.bitrate;
        duration += cfg.hang_ms + 18u;
        if (duration > cfg.max_ms) cfg.max_ms = (uint16_t)(duration > 2000u ? 2000u : duration);
        int h = lap_burst_start(ck, &cfg);
        if (h == LAP_RX_EBUSY && !expired(tx.deadline)) return;
        if (h < 0) { send_failed(h, "could not start the check radio"); return; }
        tx.listener = h;
        return;
    }
    if (tx.listener > 0) {
        lap_burst_status_t st;
        int r = lap_burst_status(tx.listener, &st);
        if (r < 0 || st.state < 0) { send_failed(r < 0 ? r : st.state, "check radio could not listen"); return; }
        if (st.state != LAP_BURST_LISTENING) {
            if (expired(tx.deadline)) send_failed(DS_EBUSY, "check radio did not get ready");
            return;
        }
        tx.bandwidth = st.bandwidth_hz;
    }
    lap_sig_ws_t code = {code_tmp, sizeof(code_tmp)};
    int n = lap_sig_code(&tx.chain, false, tx.expected, tx.expected_n, raw_tmp,
                         LAP_BITS_MAX, &code, NULL);
    if (n < 0 || (uint32_t)n != tx.copy_bits) { send_failed(n < 0 ? n : DS_ECANTSEND, "could not make the send bits"); return; }
    const ds_radio_t *sender = ds_radio(send_status.radio);
    if (sender && sender->by_packet) {
        const char *why = packet_split(raw_tmp, (uint32_t)n);
        if (why) { send_failed(DS_ECANTSEND, why); return; }
        tx.pk_sent = 0;
        packet_send();
        return;
    }
    for (unsigned k = 1; k < tx.join; ++k) {
        uint8_t *to = raw_tmp + k * ((uint32_t)n + tx.gap_chips);
        memset(to - tx.gap_chips, 0, tx.gap_chips);
        memcpy(to, raw_tmp, (uint32_t)n);
    }
    lap_sig_pack(raw_tmp, tx.cfg.nbits, tx.packed, sizeof(tx.packed));
#ifdef DISSECT_SIM_TEST
    sim_test_sent();
#endif
    send_bits_now();
}

static void keep_heard(void)
{
    if (!tx.keep || !tx.iq) return;
    capture_t *e = new_capture(0);
    if (!e) { post(DS_NOTE_WARN, "no room to keep the check", 0, NULL); return; }
    ds_cap_t *c = &e->cap;
    c->meta = tx.meta;
    e->live = true;
    c->pairs = tx.pairs;
    c->iq = tx.iq;
    tx.iq = NULL;
    e->bandwidth = tx.bandwidth;
    c->got_ms = lap_millis();
    c->mark = DS_MARK_CHECK;
    if (tx.pairs < tx.meta.pairs) c->mark |= DS_MARK_PARTIAL;
    snprintf(c->name, sizeof(c->name), "Check #%lu", (unsigned long)c->id);
    c->stage = settings.auto_analyse ? DS_ST_ESTIMATE : DS_ST_QUEUED;
    send_status.check_cap = (int16_t)index_of(e);
}

/* Line bits of one copy against what was sent: the wrong ones, *len the bits
   compared (0 when it does not decode), *first_bit the first wrong one. */
static uint32_t compare_copy(const uint8_t *line, uint32_t nbits, uint32_t *len, int32_t *first_bit)
{
    lap_sig_ws_t code = {code_tmp, sizeof(code_tmp)};
    int count = lap_sig_code(&tx.chain, true, line, nbits, dec_tmp, DS_BIT_MAX, &code, NULL);
    *len = 0;
    *first_bit = -1;
    if (count <= 0) return 0;
    uint32_t n = (uint32_t)count, offset = 0, wanted = tx.sync_at, wrong = 0;
    if (tx.sync_n) {
        bool preamble = tx.preamble;
        uint32_t start = preamble ? wanted - tx.sync_n : wanted;
        uint32_t pos = find_pattern(dec_tmp, n, tx.expected + start, tx.sync_n, start);
        if (pos != UINT32_MAX) offset = pos + (preamble ? tx.sync_n : 0);
        else if (wanted < n) offset = wanted;
    }
    uint32_t expected = tx.expected_n - wanted, heard = n - offset;
    *len = expected > heard ? expected : heard;
    for (uint32_t bit = 0; bit < *len; ++bit) {
        if (bit >= expected || bit >= heard || tx.expected[wanted + bit] != dec_tmp[offset + bit]) {
            if (!wrong) *first_bit = (int32_t)(wanted + bit);
            ++wrong;
        }
    }
    return wrong;
}

/* Read the recording's clock and carrier, for display and to slice it. What
   was sent is known, so its clock is measured close to that; another one is
   reported only when the sent one does not fit. */
static void measure_check(uint32_t rate)
{
    ds_send_status_t *s = &send_status;
    const float floor = trigger_floor(&tx.meta);
    lap_sig_params_t measured = {0};
    const bool strength = tx.sig.mod == LAP_SIG_OOK || tx.sig.mod == LAP_SIG_ASK;
    tx.first_look = (check_look_t){0};
    tx.slice = tx.sig;
    tx.slice.leak = 0;
    tx.slice.baud = (float)s->bitrate;
    tx.slice.sps = (float)rate / (float)s->bitrate;
    tx.slice.tolerance = tx.slice.sps >= 1.0f ? (uint16_t)fminf((float)tx.slice.tolerance, tx.slice.sps * 0.25f) : 0;
    if (tx.slice.mod == LAP_SIG_FSK) tx.slice.center = 0;
    tx.known = tx.slice;
    const bool keeps = lap_sig_estimate_known(tx.iq, tx.pairs, rate, floor, &ws, &tx.known) == LAP_SIG_OK;
    const float baud = tx.known.baud;
    tx.known.baud = tx.slice.baud;
    tx.known.sps = tx.slice.sps;

    lap_sig_estimate_floor(tx.iq, tx.pairs, rate, floor, &ws, &measured);
    const bool same = (measured.have & LAP_SIG_HAVE_SPS) && fabsf(measured.baud - tx.slice.baud) <= 0.03f * tx.slice.baud;
    if (!s->check_bits) {
        s->check_level_tenths_dbfs = tx.meta.peak_tenths_dbfs;
        s->check_offset_hz = (float)(int32_t)((int64_t)tx.meta.center_hz - (int64_t)s->frequency_hz) + measured.offset_hz;
        s->check_baud = same || !keeps ? measured.baud : baud;
    }
    if (measured.have & LAP_SIG_HAVE_NOISE) tx.slice.noise_sq = measured.noise_sq;
    tx.retry = false;
    if (!strength) return;
    if (same && (measured.mod == LAP_SIG_OOK || measured.mod == LAP_SIG_ASK)) {
        tx.slice.center = measured.center;
        tx.slice.offset_hz = measured.offset_hz;
        tx.slice.leak = measured.leak;
        tx.slice.leak_times = measured.leak_times;
        tx.retry = true;
    } else tx.slice = tx.known;
}

static void compare_check(void)
{
    ds_send_status_t *s = &send_status;
    lap_sig_msgs_t msg = {0};
    lap_sig_msg_t slices[DS_MSG_MAX];
    uint32_t rate = tx.meta.rate_hz;
    if (scratch(lap_sig_ws_need(tx.pairs), entry(s->cap))) {
        if (tx.read_stage == 2) {
#ifdef DISSECT_SIM_TEST
            sim_test_heard();
#endif
            measure_check(rate);
            tx.read_stage = 3;
            return;
        }
        msg = (lap_sig_msgs_t){slices, 0, DS_MSG_MAX, raw_tmp, 0, DS_BIT_MAX, NULL};
        lap_sig_demod(tx.iq, tx.pairs, rate, &tx.slice, &ws, &msg);
    }
    uint32_t errors = UINT32_MAX, columns = 0, copies = 0;
    uint32_t all_errors = 0, all_columns = 0;
    int32_t first = -1, all_first = -1;
    uint32_t lead = s->have_result ? s->result.lead_bits : 0;
    for (uint32_t i = 0; i < msg.nmsg; ++i) {
        const lap_sig_msg_t *m = &msg.msg[i];
        uint32_t prefix = lead;
        const ds_radio_t *r = ds_radio(s->radio);
        if (!s->have_result && r && r->info.kind == LAP_RADIO_KIND_LR2021 &&
            s->modulation != LAP_BITS_OOK && m->nbits == s->nbits + 8u) {
            static const uint8_t preamble[] = {1, 0, 1, 0, 1, 0, 1, 0};
            if (!memcmp(msg.bit + m->first_bit, preamble, sizeof(preamble))) prefix = sizeof(preamble);
        }
        if (m->nbits <= prefix) continue;
        /* Joined copies with a gap too short to end a message come as one. */
        bool split = true;
        for (uint32_t at = prefix; split && at < m->nbits; at += tx.copy_bits + tx.gap_chips) {
            uint32_t take = m->nbits - at, len = 0;
            int32_t first_bit = -1;
            split = tx.join > 1 && take > tx.copy_bits + tx.gap_chips / 2u;
            if (split) take = tx.copy_bits;
            const uint32_t wrong = compare_copy(msg.bit + m->first_bit + at, take, &len, &first_bit);
            if (!len) continue;
            if (wrong < errors) { errors = wrong; columns = len; first = first_bit; }
            /* A scrap is not a copy; half of one is, with its errors. */
            if (tx.join > 1 && 2u * take >= tx.copy_bits) {
                ++copies;
                all_errors += wrong;
                all_columns += len;
                if (all_first < 0) all_first = first_bit;
            }
        }
    }
    if (copies) { errors = all_errors; columns = all_columns; first = all_first; }
    /* Wrong bits may be wrong slicing: look again at the level the sent clock
       gives, and go by the better of the two. */
    if (tx.retry && (!columns || errors)) {
        tx.retry = false;
        tx.first_look = (check_look_t){errors, columns, copies, first};
        tx.slice = tx.known;
        return;
    }
    if (tx.first_look.columns && (!columns || copies < tx.first_look.copies ||
        (copies == tx.first_look.copies && (uint64_t)errors * tx.first_look.columns >= (uint64_t)tx.first_look.errors * columns))) {
        errors = tx.first_look.errors;
        columns = tx.first_look.columns;
        copies = tx.first_look.copies;
        first = tx.first_look.first;
    }
    tx.first_look = (check_look_t){0};
    /* Nearly all the bits at the clock that was sent: that was the clock. */
    if (errors < columns / 10u && fabsf(s->check_baud - (float)s->bitrate) > 0.03f * (float)s->bitrate)
        s->check_baud = (float)s->bitrate;
    if (tx.join > 1) s->heard += (uint16_t)(copies ? copies : 1u);
    if (columns) {
        s->check_bits += columns;
        s->check_errors += errors;
        if (s->first_error < 0) s->first_error = first;
    }
    else ++tx.unread;
    keep_heard();
    free_check_iq();
    tx.read_stage = 0;
}

static void finish_send(void)
{
    ds_send_status_t *s = &send_status;
    if (s->check_radio >= 0) {
        s->verdict = !s->heard ? DS_CHECK_SILENT : !s->check_bits ? DS_CHECK_UNREAD :
                     s->check_errors ? DS_CHECK_ERRORS : tx.unread ? DS_CHECK_UNREAD : DS_CHECK_SAME;
        const ds_radio_t *cr = ds_radio(s->check_radio);
        if (tx.own_gain && cr)
            s->next_gain = (int16_t)check_gain_learn(cr, s->check_radio, tx.cfg.power_dbm,
                s->verdict == DS_CHECK_SILENT, s->heard &&
                (tx.clipped || s->check_level_tenths_dbfs >= CHECK_LOUD));
        if (s->verdict == DS_CHECK_SILENT) snprintf(s->why, sizeof(s->why), "check radio heard nothing");
        if (s->verdict == DS_CHECK_UNREAD) snprintf(s->why, sizeof(s->why), "could not read the burst");
        if (s->verdict == DS_CHECK_ERRORS && s->check_level_tenths_dbfs >= CHECK_LOUD)
            snprintf(s->why, sizeof(s->why), "too loud for the check radio");
    }
    end_check();
    s->state = DS_TX_DONE;
    post(s->verdict >= DS_CHECK_ERRORS ? DS_NOTE_WARN : DS_NOTE_GOOD,
         s->why[0] ? s->why : s->verdict == DS_CHECK_SAME ? "heard back the same bits" :
         s->verdict == DS_CHECK_ERRORS ? "heard back different bits" : "sent", 0, NULL);
}

static bool send_tick(void)
{
    ds_send_status_t *s = &send_status;
    if (s->state == DS_TX_ARMING) {
        if (listening && settings.rx == s->check_radio && reader.handle == listening) return false;
        arm_send();
        return true;
    }
    if (s->state == DS_TX_SENDING) {
        const ds_radio_t *sender = ds_radio(s->radio);
        const bool packet = sender && sender->by_packet;
        if (packet && tx.handle <= 0) {         /* between copies */
            if (expired(tx.pk_again)) packet_send();
            return true;
        }
        if (tx.again) {                         /* before the last, shorter send */
            if (expired(tx.again)) { tx.again = 0; send_bits_now(); }
            return true;
        }
        lap_io_status_t status;
        int r = lap_tx_status(tx.handle, &status);
        if (r < 0 || status.state == LAP_IO_FAILED || status.state == LAP_IO_CANCELLED) {
            send_failed(r < 0 ? r : status.error, "send did not finish");
            return true;
        }
        if (status.state == LAP_IO_DONE && packet && tx.pk_sent < tx.cfg.repeat) {
            tx.handle = 0;
            tx.pk_again = lap_millis() + tx.cfg.gap_ms;
            return true;
        }
        if (status.state == LAP_IO_DONE) {
            s->have_result = !packet && lap_tx_bits_result(tx.handle, &s->result) == 0;
            if (s->have_result) s->result.airtime_us += tx.air_us;
            if (tx.rest) {
                tx.air_us = s->have_result ? s->result.airtime_us : 0;
                tx.before = tx.handle;
                tx.cfg.nbits = tx.rest * (tx.copy_bits + tx.gap_chips) - tx.gap_chips;
                tx.cfg.repeat = 1;
                tx.rest = 0;
                tx.again = (lap_millis() + tx.cfg.gap_ms) | 1u;
                return true;
            }
            if (tx.listener <= 0) finish_send();
            else {
                s->state = DS_TX_HEARING;
                tx.deadline = lap_millis() + 1000u;
            }
        }
    }
    if (s->state != DS_TX_HEARING && s->state != DS_TX_SENDING) return false;
    if (tx.read_stage >= 2) {
        compare_check();
        return true;
    }
    if (tx.read_stage == 1) {
        uint32_t n = chunk(tx.pairs - tx.offset);
        int r = lap_burst_read(tx.listener, tx.offset, tx.iq + 2u * tx.offset, n);
        if (r <= 0) { free_check_iq(); tx.read_stage = 0; ++tx.unread; }
        else if ((tx.offset += (uint32_t)r) == tx.pairs) tx.read_stage = 2;
        return true;
    }
    lap_burst_meta_t meta;
    if (tx.listener > 0 && lap_burst_next(tx.listener, &meta) == 1) {
        if ((meta.tx == tx.handle || (tx.before && meta.tx == tx.before)) && meta.pairs) {
            if (tx.join <= 1) ++s->heard;
            if (meta.flags & LAP_BURST_CLIPPED) tx.clipped = true;
            tx.meta = meta;
            tx.pairs = meta.pairs > DS_PAIRS_MAX ? DS_PAIRS_MAX : meta.pairs;
            tx.offset = 0;
            tx.iq = allocate_iq(tx.pairs, entry(s->cap));
            if (tx.iq) tx.read_stage = 1;
            else ++tx.unread;
        }
        return true;
    }
    if (s->state == DS_TX_HEARING && (s->heard >= s->repeat || expired(tx.deadline))) finish_send();
    return false;
}

enum {
    FILE_IDLE, FILE_DATA, FILE_APPDIR, FILE_FILES, FILE_CAPDIR, FILE_LOAD_INFO, FILE_LOAD_IQ,
    FILE_SAVE_IQ, FILE_SAVE_INFO, FILE_REMOVE_INFO, FILE_REMOVE_IQ, FILE_EXPORT,
    FILE_IMPORT_COPY, FILE_IMPORT_STAGE, FILE_IMPORT_CLEAN, FILE_BUNDLE_START
};

/* The first byte creates the file, samples start at 4096, then the facts
   are written at byte 1. An interrupted first save has no readable header. */
#define DS_BUNDLE_HEAD LAP_DISSECT_HEADER_BYTES

static struct {
    int state, job;
    uint32_t id, offset, count;
    struct { uint32_t id; bool bundled; } remove[DS_CAP_MAX];
    unsigned nremove, nload, iload;
    bool ready, bundled;
    struct { uint32_t id; bool bundled; } load[DS_CAP_MAX];
    uint32_t want_open;         /* a capture the user opened that is not in memory */
    uint32_t held_since;        /* a project request waits for unsaved captures */
    char text[4096];
    uint8_t iq_chunk[2u * DS_CHUNK_PAIRS];
    struct {
        bool active, pc;
        uint32_t proto_id;
        int row, request;
        char name[33];
    } export;
    struct {
        int picker, scope, stream, job;
        bool pending, clean;
        uint32_t offset, n;
        char name[24];
        uint8_t bytes[4096];
    } import;
} files;

static capture_t *entry_id(uint32_t id)
{
    for (int i = 0; i < ncaps; ++i) if (captures[i]->cap.id == id) return captures[i];
    return NULL;
}

static void cap_path(char *path, size_t cap, uint32_t id, const char *extension)
{
    snprintf(path, cap, "%s/%lu.%s", st_dir(), (unsigned long)id, extension);
}

/* Names are quoted as hex so arbitrary UI text cannot create sidecar records. */
static void name_hex(const char *s, char *out, size_t capacity)
{
    const char hex[] = "0123456789abcdef";
    size_t i = 0;
    while (*s && i + 2 < capacity) {
        unsigned c = (unsigned char)*s++;
        out[i++] = hex[c >> 4];
        out[i++] = hex[c & 15];
    }
    if (!i && capacity > 1) out[i++] = '-';
    out[i] = '\0';
}

static int unhex(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

static void name_read(const char *in, char *out, size_t capacity)
{
    size_t i = 0;
    while (i + 1 < capacity && in[0] && in[1]) {
        int a = unhex(in[0]), b = unhex(in[1]);
        if (a < 0 || b < 0 || !(a || b)) break;
        out[i++] = (char)(a * 16 + b);
        in += 2;
    }
    out[i] = '\0';
}

static size_t add_text(char *dst, size_t used, size_t cap, const char *fmt, ...)
{
    if (used >= cap - 1) return used;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(dst + used, cap - used, fmt, ap);
    va_end(ap);
    if (n < 0) return used;
    return (size_t)n >= cap - used ? cap - 1 : used + (size_t)n;
}

static unsigned baud_milli(float baud)
{
    return baud > 0.0f && baud < 4000000.0f ? (unsigned)(baud * 1000.0f + 0.5f) : 0;
}

static size_t write_sidecar(const capture_t *e)
{
    char name[2 * DS_NAME_LEN + 1], tmp[33];
    const ds_cap_t *c = &e->cap;
    const ds_override_t *o = &c->over;
    name_hex(c->name, name, sizeof(name));
    size_t n = add_text(files.text, 0, sizeof(files.text),
        "DISSECT1\nname %s\ncapture %llu %lu %lu %lu %lu %lu %d %d %ld %lu\n"
        "override %u %u %d %u %lu %u\n",
        name, (unsigned long long)c->meta.center_hz, (unsigned long)c->meta.rate_hz, (unsigned long)c->pairs,
        (unsigned long)c->meta.pairs, (unsigned long)c->meta.trigger_pair, (unsigned long)e->bandwidth,
        c->meta.floor_tenths_dbfs, c->meta.peak_tenths_dbfs, (long)c->meta.gain_tenths_db,
        (unsigned long)(c->meta.flags & ~LAP_BURST_DURING_TX), o->mod, baud_milli(o->baud),
        o->center, o->tolerance, (unsigned long)o->noise_sq, o->pause_symbols);
    n = add_text(files.text, n, sizeof(files.text), "mark %lu\n",
                 (unsigned long)(c->mark & (DS_MARK_CHECK | DS_MARK_EDITED | DS_MARK_PARTIAL)));
    if (e->bundled) {
        n = add_text(files.text, n, sizeof(files.text), "facts %u %u %d %u %lu %d\n",
                     c->sig.mod, baud_milli(c->sig.baud), (int)c->sig.offset_hz,
                     c->nmsg, (unsigned long)c->ndec, c->err);
        if (c->clock[0]) n = add_text(files.text, n, sizeof(files.text), "clock %s\n", c->clock);
    }
    const protocol_t *z = protocol(c->proto);
    if (!z) return n;
    const ds_proto_t *p = &z->proto;
    name_hex(p->name, tmp, sizeof(tmp));
    int guess = LAP_SIG_CHAIN_NRZ;
    for (int i = 0; i < LAP_SIG_CHAINS_N; ++i)
        if (!strcmp(LAP_SIG_CHAINS[i].name, z->guess.name)) guess = i;
    n = add_text(files.text, n, sizeof(files.text), "protocol %lu %u %u %llu %d %d %s\n",
                 (unsigned long)z->id, p->mod, baud_milli(p->baud),
                 (unsigned long long)p->center_hz, p->chain_pick, guess, tmp);
    for (int i = 0; i < p->nfield; ++i) {
        const lap_sig_field_t *f = &p->field[i];
        name_hex(p->field_name[i], tmp, sizeof(tmp));
        n = add_text(files.text, n, sizeof(files.text), "field %u %u %u %d %u %u %u %u %u %s\n",
                     f->type, f->show, f->little_endian, f->crc, f->start, f->end, f->data_start,
                     f->data_end, (unsigned)((p->manual >> i) & 1), tmp);
    }
    return n;
}

/* The app libc does not need a scanf dependency for these integer records. */
static bool number(char **at, int64_t *value)
{
    char *p = *at;
    while (*p == ' ') ++p;
    bool neg = *p == '-';
    if (neg) ++p;
    if (*p < '0' || *p > '9') return false;
    int64_t n = 0;
    while (*p >= '0' && *p <= '9') {
        int d = *p++ - '0';
        if (n > (INT64_MAX - d) / 10) return false;
        n = n * 10 + d;
    }
    if (*p && *p != ' ') return false;
    *at = p;
    *value = neg ? -n : n;
    return true;
}

static bool numbers(char **at, int64_t *out, unsigned n)
{
    while (n--) if (!number(at, out++)) return false;
    while (**at == ' ') ++*at;
    return true;
}

static int proto_id(uint32_t id)
{
    for (int i = 0; i < nprotos; ++i) if (protocols[i].id == id) return i;
    return -1;
}

static bool read_sidecar(capture_t *e, int count)
{
    if (count < 9 || count >= (int)sizeof(files.text)) return false;
    files.text[count] = '\0';
    if (strncmp(files.text, "DISSECT1\n", 9)) return false;
    ds_cap_t *c = &e->cap;
    int pidx = -1;
    bool read_fields = false;
    char *line = files.text + 9;
    while (*line) {
        char *next = strchr(line, '\n');
        if (next) *next++ = '\0';
        else next = line + strlen(line);
        int64_t a[10];
        if (!strncmp(line, "name ", 5)) name_read(line + 5, c->name, sizeof(c->name));
        else if (!strncmp(line, "clock ", 6) && strlen(line + 6) == 8)
            memcpy(c->clock, line + 6, 9);
        else if (!strncmp(line, "capture ", 8)) {
            line += 8;
            if (!numbers(&line, a, 10) || a[0] <= 0 || a[0] > INT64_C(6000000000) ||
                a[1] <= 0 || a[1] > UINT32_MAX || a[2] <= 0 || a[2] > DS_PAIRS_MAX ||
                a[3] < a[2] || a[3] > UINT32_MAX || a[4] < 0 || a[4] > a[3]) return false;
            c->meta = (lap_burst_meta_t){.size = sizeof(c->meta), .version = 1,
                .center_hz = (uint64_t)a[0], .rate_hz = (uint32_t)a[1], .pairs = (uint32_t)a[3],
                .trigger_pair = (uint32_t)a[4], .floor_tenths_dbfs = (int16_t)a[6],
                .peak_tenths_dbfs = (int16_t)a[7], .gain_tenths_db = (int32_t)a[8], .flags = (uint32_t)a[9]};
            c->pairs = (uint32_t)a[2];
            e->bandwidth = (uint32_t)a[5];
        } else if (!strncmp(line, "override ", 9)) {
            line += 9;
            if (numbers(&line, a, 6) && a[0] >= 0 && a[0] <= LAP_SIG_CHIRP && a[1] >= 0 && a[1] <= UINT32_MAX)
                c->over = (ds_override_t){(uint8_t)a[0], (float)(uint32_t)a[1] / 1000.0f, (int16_t)a[2],
                    (uint16_t)a[3], (uint32_t)a[4], (uint16_t)a[5]};
        } else if (!strncmp(line, "mark ", 5)) {
            line += 5;
            if (number(&line, a)) c->mark |= (uint32_t)a[0] & (DS_MARK_CHECK | DS_MARK_EDITED | DS_MARK_PARTIAL);
        } else if (c->pairs && !strncmp(line, "protocol ", 9)) {
            line += 9;
            if (numbers(&line, a, 6) && a[0] > 0 && a[0] <= UINT32_MAX && a[1] >= LAP_SIG_OOK &&
                a[1] <= LAP_SIG_CHIRP && a[2] >= 0 && a[2] <= UINT32_MAX && a[3] > 0 &&
                a[3] <= INT64_C(6000000000) && a[4] >= -1 && a[4] < LAP_SIG_CHAINS_N &&
                a[5] >= 0 && a[5] < LAP_SIG_CHAINS_N) {
                pidx = proto_id((uint32_t)a[0]);
                if (pidx < 0) {
                    pidx = start_protocol(e, (int)a[5]);
                    if (pidx >= 0) {
                        protocol_t *z = protocol(pidx);
                        z->id = (uint32_t)a[0];
                        if (z->id > next_proto_id) next_proto_id = z->id;
                        z->proto.mod = (uint8_t)a[1];
                        z->proto.baud = (float)(uint32_t)a[2] / 1000.0f;
                        z->proto.center_hz = (uint64_t)a[3];
                        z->proto.chain_pick = (int8_t)a[4];
                        if (a[4] >= 0) z->proto.chain = LAP_SIG_CHAINS[a[4]];
                        name_read(line, z->proto.name, sizeof(z->proto.name));
                        read_fields = true;
                    }
                }
            }
        } else if (read_fields && !strncmp(line, "field ", 6)) {
            line += 6;
            if (numbers(&line, a, 9)) {
                lap_sig_field_t f = {(uint8_t)a[0], (uint8_t)a[1], (uint8_t)a[2], (int8_t)a[3],
                    (uint16_t)a[4], (uint16_t)a[5], (uint16_t)a[6], (uint16_t)a[7], 0.0f};
                char name[12];
                name_read(line, name, sizeof(name));
                if (valid_field(&f)) insert_field(&protocols[pidx].proto, &f, name, a[8] != 0);
            }
        }
        line = next;
    }
    if (!c->pairs) return false;
    c->proto = (int8_t)pidx;
    c->mark |= DS_MARK_STAR;
    c->stage = DS_ST_ESTIMATE;
    e->persisted = e->reload = e->from_card = true;
    if (read_fields && protocols[pidx].proto.nfield) protocols[pidx].stored = true;
    recount(pidx);
    return true;
}

static bool queue_remove(const capture_t *e)
{
    for (unsigned i = 0; i < files.nremove; ++i) if (files.remove[i].id == e->cap.id) return true;
    if (files.nremove == DS_CAP_MAX) return false;
    files.remove[files.nremove].id = e->cap.id;
    files.remove[files.nremove++].bundled = e->bundled;
    return true;
}

int ds_cap_delete(int i)
{
    capture_t *e = entry(i);
    if (!e) return DS_EINVAL;
    if (e->persisted || e->iq_touched) {
        if (st_busy()) { post(DS_NOTE_WARN, "still busy with the card", 0, NULL); return DS_EBUSY; }
        if (!queue_remove(e)) return DS_EBUSY;
        pj_drop(st_open_project(), e->cap.id);
        st_touch();
    }
    forget(i);
    return 0;
}

/* Every way in (OPTIONS, '*', the desk) says what happened: a refused star
   used to be silent, so a capture looked kept and was gone on the next open. */
int ds_cap_star(int i, bool on)
{
    capture_t *e = entry(i);
    if (!e) {
        post(DS_NOTE_WARN, "pick a capture in the list first", 0, NULL);
        return DS_EINVAL;
    }
    char t[64];
    const unsigned long id = (unsigned long)e->cap.id;
    if (st_busy()) {
        post(DS_NOTE_WARN, "still busy with the card", 0, NULL);
        return DS_EBUSY;
    }
    if (on) {
        if (e->bundled && e->cap.stage != DS_ST_DONE && e->cap.stage != DS_ST_FAILED) {
            post(DS_NOTE_INFO, "wait for DISSECT to finish measuring", 0, NULL);
            return DS_ENOTREADY;
        }
        if (e->cap.stage == DS_ST_READING) {
            snprintf(t, sizeof(t), "#%lu is still being read, keep it in a moment", id);
            post(DS_NOTE_WARN, t, 0, NULL);
            return DS_ENOTREADY;
        }
        if (!e->cap.iq && !e->persisted) {
            snprintf(t, sizeof(t), "#%lu has no I/Q left to keep", id);
            post(DS_NOTE_WARN, t, 0, NULL);
            return DS_ENOTREADY;
        }
        for (unsigned j = 0; j < files.nremove; ++j)
            if (files.remove[j].id == e->cap.id) {
                snprintf(t, sizeof(t), "#%lu is being removed from the card, try again", id);
                post(DS_NOTE_WARN, t, 0, NULL);
                return DS_EBUSY;
            }
        e->cap.mark |= DS_MARK_STAR;
        e->save_iq = !e->persisted;
        e->save_info = true;
        snprintf(t, sizeof(t), "saving capture #%lu", id);
        post(DS_NOTE_INFO, t, 0, NULL);
    } else {
        if ((e->persisted || e->iq_touched) && !queue_remove(e)) {
            snprintf(t, sizeof(t), "#%lu is still being written, try again", id);
            post(DS_NOTE_WARN, t, 0, NULL);
            return DS_EBUSY;
        }
        e->cap.mark &= ~DS_MARK_STAR;
        e->save_info = e->save_iq = false;
        snprintf(t, sizeof(t), "#%lu no longer kept", id);
        post(DS_NOTE_INFO, t, 0, NULL);
    }
    return 0;
}

int ds_clear(void)
{
    for (int i = ncaps - 1; i >= 0; --i) if (!(captures[i]->cap.mark & DS_MARK_STAR)) forget(i);
    return 0;
}

static const char *start_export(int p, bool pc)
{
    protocol_t *z = protocol(p);
    if (!z || files.export.active || files.export.request > 0 || !z->proto.nmsg) return NULL;
    snprintf(files.export.name, sizeof(files.export.name), "protocol-%lu-%lu.txt",
             (unsigned long)z->id, (unsigned long)lap_millis());
    files.export.active = true;
    files.export.pc = pc;
    files.export.proto_id = z->id;
    files.export.row = -1;
    post(DS_NOTE_INFO, "writing the protocol table", 0, NULL);
    return files.export.name;
}

const char *ds_export(int p) { return start_export(p, false); }

int ds_export_pc(int p)
{
    if (!(lap_desktop_features() & 2u)) return LAP_SYS_EUNSUPPORTED;
    return start_export(p, true) ? 0 : protocol(p) ? DS_EBUSY : DS_EINVAL;
}

/* ---- RAW .sub files: edge timings back into I/Q ----------------------------
   A Flipper or SUB-GHZ RAW file keeps only when the receiver's output went
   high and low, which is all an SX1262 or a CC1101 can give. Rebuilt as I/Q
   (on/off for OOK; the two tones for 2-FSK, at the deviation the file names)
   it is read like a live capture, so DISSECT takes those files apart on a
   board whose radio cannot LISTEN. */
#define SUB_TEXT_MAX (384u * 1024u)
#define SUB_GAP_US   20000u     /* an off this long ends one burst of an OOK file */
#define SUB_LEAD_US  2000u      /* quiet kept before and after each burst */
#define SUB_AMP      48.0f      /* the rebuilt signal, about -8.5 dBFS */
#define SUB_RATE     250000u

static char *sub_text;
static uint32_t sub_len, sub_cap;

static void sub_free(void)
{
    release(sub_text, sub_cap);
    sub_text = NULL;
    sub_len = sub_cap = 0;
}

static bool sub_append(const uint8_t *b, uint32_t n)
{
    if (sub_len + n + 1u > sub_cap) {
        uint32_t want = sub_cap ? sub_cap * 2u : 16384u;
        while (want < sub_len + n + 1u) want *= 2u;
        if (want > SUB_TEXT_MAX || heap_bytes + (want - sub_cap) > DS_MEMORY_LIMIT) return false;
        char *p = realloc(sub_text, want);
        if (!p) return false;
        heap_bytes += want - sub_cap;
        sub_text = p;
        sub_cap = want;
    }
    memcpy(sub_text + sub_len, b, n);
    sub_len += n;
    sub_text[sub_len] = 0;
    return true;
}

typedef struct {
    uint32_t hz, baud, dev;
    bool fsk, iq;
    uint32_t nedges;
} sub_info_t;

/* The number written just before `word` on a line ("4800" in "4800 baud"). */
static uint32_t sub_number_before(const char *line, const char *end, const char *word)
{
    size_t wl = strlen(word);
    for (const char *p = line; p + wl <= end; ++p) {
        if (memcmp(p, word, wl)) continue;
        const char *q = p;
        while (q > line && q[-1] == ' ') --q;
        const char *d = q;
        while (d > line && d[-1] >= '0' && d[-1] <= '9') --d;
        return d < q ? (uint32_t)strtoul(d, NULL, 10) : 0u;
    }
    return 0;
}

/* CC1101 DEVIATN (register 0x15) and the modulation in MDMCFG2 (0x12). */
static void sub_custom_preset(const char *p, const char *end, sub_info_t *s)
{
    int regs[48];
    for (int i = 0; i < 48; ++i) regs[i] = -1;
    while (p < end) {
        char *q;
        unsigned long reg = strtoul(p, &q, 16);
        if (q == p) break;
        p = q;
        unsigned long val = strtoul(p, &q, 16);
        if (q == p) break;
        p = q;
        if (!reg && !val) break;
        if (reg < 48) regs[reg] = (int)val;
    }
    if (regs[0x12] >= 0) s->fsk = ((regs[0x12] >> 4) & 7) == 0;
    if (regs[0x15] >= 0 && s->fsk && !s->dev) {
        const int m = regs[0x15] & 7, e = (regs[0x15] >> 4) & 7;
        s->dev = (uint32_t)(26000000.0f / 131072.0f * (8 + m) * (float)(1 << e) + 0.5f);
    }
}

/* One pass over the text: the header, and how many edges RAW_Data holds. */
static void sub_scan(sub_info_t *s)
{
    memset(s, 0, sizeof(*s));
    bool custom = false;
    for (const char *line = sub_text; line && *line;) {
        const char *end = strchr(line, '\n');
        if (!end) end = line + strlen(line);
        if (!strncmp(line, "Frequency:", 10)) s->hz = (uint32_t)strtoul(line + 10, NULL, 10);
        else if (!strncmp(line, "Preset:", 7)) {
            const char *v = line + 7;
            while (*v == ' ') ++v;
            if (!strncmp(v, "FuriHalSubGhzPreset2FSKDev238", 29)) { s->fsk = true; s->dev = 2380; }
            else if (!strncmp(v, "FuriHalSubGhzPreset2FSKDev476", 29)) { s->fsk = true; s->dev = 47607; }
            else if (!strncmp(v, "FuriHalSubGhzPresetCustom", 25)) custom = true;
        } else if (!strncmp(line, "Custom_preset_data:", 19)) {
            if (custom) sub_custom_preset(line + 19, end, s);
        } else if (line[0] == '#') {
            uint32_t b = sub_number_before(line, end, "baud"), d = sub_number_before(line, end, "Hz deviation");
            if (b) s->baud = b;
            if (d) { s->dev = d; s->fsk = true; }
        } else if (!strncmp(line, "IQ_Data:", 8)) s->iq = true;
        else if (!strncmp(line, "RAW_Data:", 9)) {
            const char *p = line + 9;
            for (;;) {
                char *q;
                long v = strtol(p, &q, 10);
                if (q == p || q > end) break;
                if (v) ++s->nedges;
                p = q;
            }
        }
        line = *end ? end + 1 : NULL;
    }
}

static uint32_t sub_edges(int32_t *out, uint32_t cap)
{
    uint32_t n = 0;
    for (const char *line = sub_text; line && *line && n < cap;) {
        const char *end = strchr(line, '\n');
        if (!end) end = line + strlen(line);
        if (!strncmp(line, "RAW_Data:", 9)) {
            const char *p = line + 9;
            while (n < cap) {
                char *q;
                long v = strtol(p, &q, 10);
                if (q == p || q > end) break;
                p = q;
                if (!v) continue;
                /* two runs the same way round are one run */
                if (n && (out[n - 1] > 0) == (v > 0)) out[n - 1] += (int32_t)v;
                else out[n++] = (int32_t)v;
            }
        }
        line = *end ? end + 1 : NULL;
    }
    return n;
}

static uint32_t sub_noise_state = 0x2545F491u;
static int sub_noise(void)
{
    sub_noise_state = sub_noise_state * 1664525u + 1013904223u;
    return (int)((sub_noise_state >> 24) % 5u) - 2;
}

static int8_t sub_clip(float v)
{
    return (int8_t)(v > 126.0f ? 126 : v < -126.0f ? -126 : (int)(v < 0.0f ? v - 0.5f : v + 0.5f));
}

/* One burst, edges [a, b), into a new capture. False when nothing more fits. */
static bool sub_capture(const sub_info_t *s, const int32_t *edge, uint32_t a, uint32_t b)
{
    uint64_t span = 0;
    for (uint32_t i = a; i < b; ++i) span += (uint32_t)(edge[i] < 0 ? -edge[i] : edge[i]);
    uint32_t rate = SUB_RATE;
    uint64_t total = span + 2u * SUB_LEAD_US;
    if (!s->fsk && total * rate / 1000000u > DS_PAIRS_MAX) {
        rate = (uint32_t)((uint64_t)DS_PAIRS_MAX * 1000000u / total);
        if (rate < 25000u) rate = 25000u;
    }
    uint64_t want = total * rate / 1000000u;
    uint32_t pairs = want > DS_PAIRS_MAX ? DS_PAIRS_MAX : (uint32_t)want;
    capture_t *e = new_capture(0);
    if (!e) return false;
    ds_cap_t *c = &e->cap;
    c->iq = allocate_iq(pairs, e);
    if (!c->iq) { forget(index_of(e)); return false; }
    c->pairs = pairs;
    if (pairs < want) c->mark |= DS_MARK_PARTIAL;
    const uint32_t lead = (uint32_t)((uint64_t)SUB_LEAD_US * rate / 1000000u);
    const float step = s->fsk ? 6.2831853f * (float)(s->dev ? s->dev : 20000u) / (float)rate : 0.0f;
    float re = SUB_AMP, im = 0.0f;
    const float cs = cosf(step), sn = sinf(step);
    uint64_t at_us = SUB_LEAD_US;
    uint32_t i = 0, k = a;
    for (; i < pairs && i < lead; ++i) {
        c->iq[2u * i] = (int8_t)sub_noise();
        c->iq[2u * i + 1u] = (int8_t)sub_noise();
    }
    for (; k < b && i < pairs; ++k) {
        const bool high = edge[k] > 0;
        at_us += (uint32_t)(high ? edge[k] : -edge[k]);
        uint64_t stop = at_us * rate / 1000000u;
        if (stop > pairs) stop = pairs;
        for (; i < stop; ++i) {
            if (s->fsk) {
                /* turn the phasor one step up or down, and hold its length */
                const float sgn = high ? sn : -sn;
                const float nre = re * cs - im * sgn, nim = re * sgn + im * cs;
                const float g = 1.5f - 0.5f * (nre * nre + nim * nim) / (SUB_AMP * SUB_AMP);
                re = nre * g;
                im = nim * g;
                c->iq[2u * i] = sub_clip(re + (float)sub_noise());
                c->iq[2u * i + 1u] = sub_clip(im + (float)sub_noise());
            } else {
                c->iq[2u * i] = sub_clip((high ? SUB_AMP : 0.0f) + (float)sub_noise());
                c->iq[2u * i + 1u] = (int8_t)sub_noise();
            }
        }
    }
    for (; i < pairs; ++i) {
        c->iq[2u * i] = (int8_t)sub_noise();
        c->iq[2u * i + 1u] = (int8_t)sub_noise();
    }
    c->meta = (lap_burst_meta_t){
        .size = sizeof(c->meta), .version = 1, .seq = c->id, .center_hz = s->hz, .rate_hz = rate,
        .pairs = (uint32_t)(want > UINT32_MAX ? UINT32_MAX : want), .trigger_pair = lead,
        .floor_tenths_dbfs = -361, .peak_tenths_dbfs = -85,
    };
    e->live = false;
    e->want_keep = import_keep;
    e->bandwidth = rate;
    lap_time_t now = {0};
    lap_time(&now);
    if (now.year > 2000)
        snprintf(c->clock, sizeof(c->clock), "%02u:%02u:%02u",
                 (unsigned)now.hour % 24, (unsigned)now.minute % 60, (unsigned)now.second % 60);
    const uint32_t khz = (uint32_t)((s->hz + 5000u) / 10000u);
    snprintf(c->name, sizeof(c->name), "%lu.%02lu #%lu",
             (unsigned long)(khz / 100), (unsigned long)(khz % 100), (unsigned long)c->id);
    c->stage = settings.auto_analyse ? DS_ST_ESTIMATE : DS_ST_QUEUED;
    if (follow || selected < 0) selected = index_of(e);
    return true;
}

/* The whole RAW file, cut at long offs (OOK) into captures. */
static int sub_import(void)
{
    sub_info_t s;
    sub_scan(&s);
    if (!s.hz || s.nedges < 6) return 0;
    const uint32_t cap = s.nedges;
    int32_t *edge = allocate((size_t)cap * sizeof(*edge), NULL);
    if (!edge) return DS_ENOMEM;
    const uint32_t n = sub_edges(edge, cap);
    int made = 0;
    uint32_t a = 0;
    /* leading offs are the air before the first press */
    while (a < n && edge[a] < 0) ++a;
    for (uint32_t k = a; k <= n; ++k) {
        const bool cut = k == n || (edge[k] < 0 && (uint32_t)-edge[k] >= SUB_GAP_US);
        if (!cut) continue;
        if (k - a >= 6) {
            if (!sub_capture(&s, edge, a, k)) break;
            ++made;
        }
        a = k + 1;
    }
    release(edge, (size_t)cap * sizeof(*edge));
    lap_log("dissect sub import hz %lu %s dev %lu baud %lu edges %lu captures %d",
            (unsigned long)s.hz, s.fsk ? "FSK" : "OOK", (unsigned long)s.dev,
            (unsigned long)s.baud, (unsigned long)n, made);
    return made;
}

static void end_import(const char *message, uint8_t level)
{
    sub_free();
    if (files.import.stream > 0) lap_stream_close(files.import.stream);
    if (files.import.scope > 0) lap_file_scope_close(files.import.scope);
    files.import.picker = files.import.scope = files.import.stream = 0;
    files.import.job = 0;
    files.import.pending = false;
    files.import.clean = true;
    post(level, message, 0, NULL);
}

static int start_import(bool keep)
{
    if (importing > 0 || files.import.picker > 0 || files.import.stream > 0 || files.import.clean)
        return DS_EBUSY;
    lap_file_picker_config_t cfg = {.size = sizeof(cfg), .version = 1, .flags = LAP_FILE_READ,
                                    .title = "Pick a .sub file or a recording"};
    int h = lap_file_picker(&cfg);
    if (h < 0) { post(DS_NOTE_WARN, "could not open the file picker", 0, NULL); return h; }
    import_keep = keep;
    files.import.picker = h;
    files.import.offset = 0;
    snprintf(files.import.name, sizeof(files.import.name), "import-%lu.iq", (unsigned long)lap_millis());
    return 0;
}

int ds_import(void) { return start_import(false); }
int ds_import_keep(void) { return start_import(true); }

/* Imported captures are kept one after another, each once it is read. */
static int unkept_imports(void)
{
    int n = 0;
    for (int i = 0; i < ncaps; ++i) {
        capture_t *e = captures[i];
        if (!e->want_keep) continue;
        if (e->cap.stage > DS_ST_READING && e->cap.iq && !st_busy()) {
            e->want_keep = false;
            (void)ds_cap_star(i, true);
        } else ++n;
    }
    return n;
}

static void import_tick(void)
{
    if (files.import.picker > 0) {
        int h = lap_file_picker_poll(files.import.picker);
        if (!h) return;
        files.import.picker = 0;
        if (h < 0) { post(DS_NOTE_INFO, "no file picked", 0, NULL); return; }
        files.import.scope = h;
        files.import.stream = lap_stream_open(h, "", LAP_FILE_READ);
        if (files.import.stream <= 0) { end_import("could not open the picked file", DS_NOTE_WARN); return; }
        post(DS_NOTE_INFO, "copying the picked file", 0, NULL);
    }
    if (files.import.stream <= 0 || files.import.pending || !files.ready) return;
    if (files.import.job <= 0) {
        int h = lap_stream_read(files.import.stream, sizeof(files.import.bytes));
        if (h == LAP_SYS_EBUSY) return;
        if (h <= 0) { end_import("could not read the picked file", DS_NOTE_WARN); return; }
        files.import.job = h;
        return;
    }
    int32_t n = 0;
    uint32_t next = 0; /* the firmware rejects a NULL next */
    int r = lap_storage_poll(files.import.job, files.import.bytes, sizeof(files.import.bytes), &n, &next);
    if (!r) return;
    files.import.job = 0;
    if (r < 0 || n < 0) { end_import("could not read the picked file", DS_NOTE_WARN); return; }
    if (n > 0) {
        if (!files.import.offset) {
            const uint8_t *b = files.import.bytes;
            bool sub = n >= 8 && !memcmp(b, "Filetype", 8);
            if (!sub && (n < 4 || memcmp(b, "LSR2", 4))) {
                end_import("pick a .sub file or an LSR2 recording", DS_NOTE_WARN);
                return;
            }
            char *dot = strchr(files.import.name, '.');
            snprintf(dot, sizeof(files.import.name) - (size_t)(dot - files.import.name), "%s", sub ? ".sub" : ".lsr");
        }
        if (strstr(files.import.name, ".sub") && !sub_append(files.import.bytes, (uint32_t)n)) {
            end_import("that .sub file is too big to read here", DS_NOTE_WARN);
            return;
        }
        files.import.n = (uint32_t)n;
        files.import.pending = true;
        return;
    }
    lap_stream_close(files.import.stream);
    lap_file_scope_close(files.import.scope);
    files.import.stream = files.import.scope = 0;
    if (!files.import.offset) { end_import("the picked file is empty", DS_NOTE_WARN); return; }
    if (sub_text) {
        sub_info_t s;
        sub_scan(&s);
        if (!s.iq) {
            /* RAW edges: rebuilt here, no cutter needed */
            const int made = s.nedges >= 6 ? sub_import() : 0;
            char msg[48];
            snprintf(msg, sizeof(msg), "read %d burst%s from the file", made, made == 1 ? "" : "s");
            end_import(made > 0 ? msg : made == DS_ENOMEM ? "no room to read that file" :
                       "no RAW edges in that file", made > 0 ? DS_NOTE_GOOD : DS_NOTE_WARN);
            return;
        }
        sub_free();
    }
    /* API 2.12 requires a plain app-root name. The files/ copy remains
       available to the owner after the temporary cutter input is removed. */
    lap_burst_config_t cfg = burst_cfg(&settings.listen);
    snprintf(cfg.file, sizeof(cfg.file), "%s", files.import.name);
    importing = lap_burst_start(-1, &cfg);
    if (importing <= 0) end_import("could not cut bursts from the file", DS_NOTE_WARN);
    else post(DS_NOTE_INFO, "cutting bursts from the file", 0, NULL);
}

/* ---- projects: what ds_store.c needs from here --------------------------- */

static uint32_t project_serial;
static ds_listen_cfg_t own_listen;      /* without what AUTO TRIGGER added */

uint32_t ds_project_serial(void) { return project_serial; }
void ds_own_listen(const ds_listen_cfg_t *l) { own_listen = *l; }

static pj_proto_t *project_match(const capture_t *e)
{
    pj_t *p = st_open_project();
    for (int i = 0; st_ready() && i < p->nprotos; ++i) {
        pj_proto_t *k = &p->proto[i];
        if (proto_id(k->id) < 0 && near_to(e, k->mod, (float)k->baud_milli / 1000.0f, k->center_hz)) return k;
    }
    return NULL;
}

/* Protocol p becomes the project's: its name, coding and fields. */
static void revive(int p, const pj_proto_t *k)
{
    protocol_t *z = protocol(p);
    if (!z) return;
    ds_proto_t *q = &z->proto;
    z->id = k->id;
    if (z->id > next_proto_id) next_proto_id = z->id;
    snprintf(q->name, sizeof(q->name), "%s", k->name);
    q->mod = k->mod;
    q->baud = (float)k->baud_milli / 1000.0f;
    q->center_hz = k->center_hz;
    q->chain_pick = k->pick;
    z->guess = LAP_SIG_CHAINS[k->guess];
    q->chain = LAP_SIG_CHAINS[k->pick >= 0 ? k->pick : k->guess];
    q->nfield = 0;
    q->manual = 0;
    for (int f = 0; f < k->nfield; ++f)
        if (valid_field(&k->field[f])) insert_field(q, &k->field[f], k->field_name[f], (k->manual >> f) & 1);
    z->stored = q->nfield > 0;
    z->find = !z->stored;
    z->refresh = true;
}

static void mirror_proto(pj_t *p, int i)
{
    static pj_proto_t k;
    const protocol_t *z = &protocols[i];
    const ds_proto_t *q = &z->proto;
    if (z->find || !q->center_hz) return;      /* still finding its fields */
    memset(&k, 0, sizeof(k));
    k.id = z->id;
    k.mod = q->mod;
    k.baud_milli = baud_milli(q->baud);
    k.center_hz = q->center_hz;
    k.pick = q->chain_pick;
    for (int c = 0; c < LAP_SIG_CHAINS_N; ++c) if (!strcmp(LAP_SIG_CHAINS[c].name, z->guess.name)) k.guess = (int8_t)c;
    snprintf(k.name, sizeof(k.name), "%s", q->name);
    k.nfield = q->nfield;
    k.manual = q->manual;
    for (int f = 0; f < q->nfield; ++f) {
        k.field[f] = q->field[f];
        k.field[f].score = 0.0f;
        snprintf(k.field_name[f], sizeof(k.field_name[f]), "%s", q->field_name[f]);
    }
    pj_proto_t *old = pj_proto(p, z->id);
    if (!old) {
        bool kept = pj_proto_worked(&k);
        for (int c = 0; c < ncaps && !kept; ++c) kept = captures[c]->cap.proto == i && captures[c]->persisted;
        if (!kept || !(old = pj_proto_slot(p, z->id))) return;
    }
    if (!memcmp(old, &k, sizeof(k))) return;
    *old = k;
    st_touch();
}

/* The open project follows what is in memory. */
static void mirror(pj_t *p)
{
    if (!st_ready()) return;
    if (!signal.active && !signal.request_hz && !signal.receive_only) {
        pj_listen_t l;
        memset(&l, 0, sizeof(l));
        const ds_listen_cfg_t *o = &own_listen;
        l.center_hz = o->center_hz; l.bandwidth_hz = o->bandwidth_hz; l.gain_tenths_db = o->gain_tenths_db;
        l.trigger_tenths_db = o->trigger_tenths_db; l.pre_ms = o->pre_ms; l.hang_ms = o->hang_ms;
        l.max_ms = o->max_ms; l.min_us = o->min_us;
        const ds_radio_t *rx = ds_radio(settings.rx);
        snprintf(l.radio, sizeof(l.radio), "%s", rx ? rx->info.name : p->listen.radio);
        if (l.center_hz && memcmp(&l, &p->listen, sizeof(l))) { p->listen = l; st_touch(); }
        char *const f = (char *)settings.prefs + DS_PREF_FOLDER;
        if (strncmp(f, st_folder(), PJ_FOLDER)) { memset(f, 0, PJ_FOLDER); snprintf(f, PJ_FOLDER, "%s", st_folder()); }
    }
    for (int i = 0; i < ncaps; ++i) {
        const capture_t *e = captures[i];
        const ds_cap_t *c = &e->cap;
        const bool kept = e->persisted && (c->mark & DS_MARK_STAR);
        pj_cap_t *k = pj_cap(p, c->id);
        if (kept && (!k || (k->flags & PJ_RAM)) && pj_kept(p) >= PJ_CAPS) continue;
        if (!k) {
            k = pj_add(p, c->id);
            if (!k) continue;
            k->flags = PJ_RAM;
            lap_time_t now = {0};
            lap_time(&now);
            if (now.synced && now.unix > 0 && c->got_ms) k->when = (uint32_t)now.unix;
        }
        const pj_cap_t was = *k;
        k->flags = (uint8_t)((k->flags & PJ_STAR) | (kept ? 0 : PJ_RAM) | (e->bundled ? PJ_BUNDLE : 0));
        memset(k->name, 0, sizeof(k->name));
        snprintf(k->name, sizeof(k->name), "%s", c->name);
        k->center_hz = c->meta.center_hz;
        k->rate_hz = c->meta.rate_hz;
        k->pairs = c->pairs;
        if (c->stage == DS_ST_DONE) {
            k->mod = c->sig.mod;
            k->baud_milli = baud_milli(c->sig.baud);
            k->offset_hz = (int32_t)c->sig.offset_hz;
            k->bits = c->ndec;
        }
        if (memcmp(&was, k, sizeof(was)) && !(was.flags & k->flags & PJ_RAM)) st_touch();
    }
    for (int i = p->ncaps - 1; i >= 0; --i)
        if ((p->cap[i].flags & PJ_RAM) && !entry_id(p->cap[i].id)) pj_drop(p, p->cap[i].id);
    for (int i = 0; i < nprotos; ++i) mirror_proto(p, i);
}

/* The project closes. Unkept captures exist nowhere else, so they stay in
   the list and come along. */
static void project_leave(void)
{
    for (int i = ncaps - 1; i >= 0; --i) {
        capture_t *e = captures[i];
        if (e->persisted) { forget(i); continue; }
        e->cap.mark &= ~(DS_MARK_STAR | DS_MARK_SAVING);
        e->save_iq = e->save_info = e->iq_written = e->iq_touched = false;
    }
    files.nload = files.iload = 0;
    files.want_open = 0;
}

static void project_load(const pj_cap_t *k)
{
    if (files.iload == files.nload) files.iload = files.nload = 0;
    if (files.nload == DS_CAP_MAX) return;
    files.load[files.nload].id = k->id;
    files.load[files.nload++].bundled = (k->flags & PJ_BUNDLE) != 0;
}

static void project_opened(pj_t *p)
{
    files.ready = true;
    ++project_serial;
    /* the newest ones; the rest load when they are opened */
    int from = p->ncaps;
    for (int room = DS_CAP_MAX - ncaps; from > 0 && room > 0; --room) --from;
    for (int i = from; i < p->ncaps; ++i) project_load(&p->cap[i]);
    const pj_listen_t *l = &p->listen;
    if (l->center_hz && !signal.receive_only && !signal.request_hz) {
        ds_listen_cfg_t *o = &settings.listen;
        o->center_hz = l->center_hz; o->bandwidth_hz = l->bandwidth_hz; o->gain_tenths_db = l->gain_tenths_db;
        o->trigger_tenths_db = l->trigger_tenths_db; o->pre_ms = l->pre_ms; o->hang_ms = l->hang_ms;
        o->max_ms = l->max_ms; o->min_us = l->min_us;
        int rx = -1;
        for (int i = 0; i < nradios; ++i)
            if (radios[i].can_listen && !strncmp(radios[i].info.name, l->radio, sizeof(l->radio) - 1)) rx = i;
        if (rx >= 0 && rx != settings.rx) ds_set_rx_radio(rx);
        else if (ds_listening()) ds_listen_apply();
    }
    own_listen = settings.listen;
}

static void project_gone(uint32_t id)
{
    const capture_t *e = entry_id(id);
    if (e) forget(index_of(e));
}

static void project_added(uint32_t id)
{
    const pj_cap_t *k = pj_cap(st_open_project(), id);
    if (k && ncaps + (int)(files.nload - files.iload) < DS_CAP_MAX) project_load(k);
}

static uint32_t project_new_id(void) { return ++next_id; }
static void project_seen_id(uint32_t id) { if (id > next_id) next_id = id; }

static const st_hooks_t project_hooks = {
    mirror, project_leave, project_opened, project_gone, project_added, project_new_id, project_seen_id, ds_tell,
};

int ds_cap_by_id(uint32_t id) { const capture_t *e = entry_id(id); return e ? index_of(e) : -1; }

int ds_cap_open(uint32_t id)
{
    const capture_t *e = entry_id(id);
    follow = false;
    if (e) {
        selected = index_of(e);
        signal.show = true;
        return 0;
    }
    const pj_cap_t *k = pj_cap(st_open_project(), id);
    if (!k || (k->flags & PJ_RAM)) return DS_EINVAL;
    files.want_open = id;
    post(DS_NOTE_INFO, "opening it from the card", 0, NULL);
    return 0;
}

int ds_proto_by_id(uint32_t id) { return proto_id(id); }
uint32_t ds_proto_id(int p) { const protocol_t *z = protocol(p); return z ? z->id : 0; }

/* Nothing of the open project waits to be written. */
static bool card_settled(void)
{
    if (files.nremove) return false;
    for (int i = 0; i < ncaps; ++i) {
        const capture_t *e = captures[i];
        if ((e->cap.mark & DS_MARK_STAR) && (e->save_iq || e->save_info)) return false;
    }
    return true;
}

/* The notes beside the samples could not be read (the power went while they
   were written): the project knows enough to read the samples again. */
static bool from_project(capture_t *e)
{
    const pj_cap_t *k = pj_cap(st_open_project(), e->cap.id);
    if (!k || e->bundled || !k->center_hz || !k->rate_hz || !k->pairs || k->pairs > DS_PAIRS_MAX) return false;
    ds_cap_t *c = &e->cap;
    c->meta = (lap_burst_meta_t){.size = sizeof(c->meta), .version = 1, .center_hz = k->center_hz,
                                 .rate_hz = k->rate_hz, .pairs = k->pairs};
    c->over = (ds_override_t){.center = INT16_MIN};
    c->pairs = k->pairs;
    c->proto = -1;
    c->mark = DS_MARK_STAR;
    c->stage = DS_ST_ESTIMATE;
    snprintf(c->name, sizeof(c->name), "%s", k->name);
    e->persisted = e->reload = e->save_info = e->from_card = true;
    return true;
}

/* What the project says about a loaded capture is newer than its own notes,
   which are not rewritten while it is out of memory. */
static void adopt(capture_t *e, int protos_before)
{
    pj_t *p = st_open_project();
    const pj_cap_t *k = pj_cap(p, e->cap.id);
    if (k && k->name[0] && !(k->flags & PJ_BARE) && strcmp(k->name, e->cap.name)) {
        snprintf(e->cap.name, sizeof(e->cap.name), "%s", k->name);
        e->save_info = true;
    }
    if (nprotos > protos_before) {
        const pj_proto_t *z = pj_proto(p, protocols[nprotos - 1].id);
        if (z) revive(nprotos - 1, z);
    }
}

static void file_result(int r)
{
    capture_t *e = entry_id(files.id);
    bool ok = r >= 0;
    switch (files.state) {
    case FILE_DATA: files.state = FILE_APPDIR; return;
    case FILE_APPDIR: files.state = FILE_FILES; return;
    case FILE_FILES: files.state = FILE_CAPDIR; return;
    case FILE_CAPDIR: {
        char first[PJ_FOLDER];
        snprintf(first, sizeof(first), "%.*s", PJ_FOLDER - 1, (const char *)settings.prefs + DS_PREF_FOLDER);
        st_start(&project_hooks, signal.receive_only ? "" : first);
        break;
    }
    case FILE_LOAD_INFO:
        if (ok && !e && (e = new_capture(files.id)) != NULL) {
            e->bundled = files.bundled;
            if (files.bundled)
                r = r == DS_BUNDLE_HEAD ? (int)strnlen(files.text, sizeof(files.text)) : 0;
            const int before = nprotos;
            if (read_sidecar(e, r)) adopt(e, before);
            else if (!from_project(e)) {
                forget(index_of(e));
                e = NULL;
            }
            if (e && selected < 0) selected = index_of(e);
        }
        if (files.want_open == files.id) {
            files.want_open = 0;
            if (e) {
                selected = index_of(e);
                signal.show = true;
            } else post(DS_NOTE_WARN, "could not read that capture", 0, NULL);
        }
        if (signal.open_id == files.id && files.bundled) {
            signal.open_id = 0;
            if (e) {
                selected = index_of(e);
                follow = false;
                signal.show = true;
            } else post(DS_NOTE_WARN, "could not open the saved capture", 0, NULL);
        }
        break;
    case FILE_LOAD_IQ:
        if (e) {
            if (!ok || (uint32_t)r != files.count) {
                release_iq(&e->cap);
                e->reload = false;
                if (e->cap.stage != DS_ST_DONE) fail_capture(&e->cap, r < 0 ? r : LAP_SD_EIO);
                post(DS_NOTE_WARN, "could not read the kept capture", 0, NULL);
            } else {
                memcpy(e->cap.iq + files.offset, files.iq_chunk, files.count);
                files.offset += files.count;
                if (files.offset < 2u * e->cap.pairs) return;
                e->reload = false;
            }
        }
        break;
    case FILE_BUNDLE_START:
        if (ok && r == 1 && e && (e->cap.mark & DS_MARK_STAR)) {
            files.state = FILE_SAVE_IQ;
            return;
        }
        /* The same recovery applies to the placeholder and the samples. */
        ok = false;
        /* fall through */
    case FILE_SAVE_IQ:
        if (e && (e->cap.mark & DS_MARK_STAR)) {
            if (ok && (uint32_t)r == files.count && files.offset + files.count < 2u * e->cap.pairs) {
                files.offset += files.count;
                return;
            }
            e->save_iq = false;
            e->iq_written = ok && (uint32_t)r == files.count;
            if (!e->iq_written) {
                e->save_info = false;
                post(DS_NOTE_WARN, "could not save the capture", 0, NULL);
            }
        }
        if (e) e->cap.mark &= ~DS_MARK_SAVING;
        break;
    case FILE_SAVE_INFO:
        if (e) {
            e->cap.mark &= ~DS_MARK_SAVING;
            if (ok && (uint32_t)r == files.count && (e->cap.mark & DS_MARK_STAR)) {
                const bool again = e->persisted;     /* its details, written once more */
                e->persisted = true;
                if (!again) post(DS_NOTE_GOOD, "capture kept on the card", 0, NULL);
            } else if (!ok || (uint32_t)r != files.count) post(DS_NOTE_WARN, "could not save capture details", 0, NULL);
        }
        break;
    case FILE_REMOVE_INFO:
        if (!files.remove[0].bundled && (ok || r == LAP_SD_ENOENT)) { files.state = FILE_REMOVE_IQ; return; }
        if (ok || r == LAP_SD_ENOENT) goto removed;
        post(DS_NOTE_WARN, "could not remove the kept capture", 0, NULL);
        break;
    case FILE_REMOVE_IQ:
    removed:
        if (e) e->persisted = e->iq_written = e->iq_touched = false;
        break;
    case FILE_EXPORT:
        if (!ok || (uint32_t)r != files.count) {
            files.export.active = false;
            post(DS_NOTE_WARN, "could not write the protocol table", 0, NULL);
        } else ++files.export.row;
        break;
    case FILE_IMPORT_COPY:
        if (ok && (uint32_t)r == files.count) { files.state = FILE_IMPORT_STAGE; return; }
        end_import("could not copy the picked file", DS_NOTE_WARN);
        break;
    case FILE_IMPORT_STAGE:
        if (ok && (uint32_t)r == files.count) {
            files.import.offset += files.import.n;
            files.import.pending = false;
        } else end_import("could not prepare the file for reading", DS_NOTE_WARN);
        break;
    case FILE_IMPORT_CLEAN:
        files.import.clean = false;
        break;
    }
    if (files.state == FILE_REMOVE_INFO || files.state == FILE_REMOVE_IQ)
        memmove(files.remove, files.remove + 1, (--files.nremove) * sizeof(*files.remove));
    files.state = FILE_IDLE;
    files.id = files.offset = 0;
}

static void export_done(bool ok)
{
    files.export.active = false;
    if (!ok) { post(DS_NOTE_WARN, "protocol changed during export", 0, NULL); return; }
    if (files.export.pc) {
        int h = lap_desktop_save_file(0, files.export.name, files.export.name);
        if (h < 0) { post(DS_NOTE_WARN, "could not open the PC save dialog", 0, NULL); return; }
        files.export.request = h;
    }
    post(DS_NOTE_GOOD, "protocol table written", 0, NULL);
}

static int export_job(const char *path)
{
    int p = proto_id(files.export.proto_id);
    const ds_proto_t *z = ds_proto(p);
    if (!z || files.export.row >= z->nmsg) { export_done(z != NULL); files.state = FILE_IDLE; return 0; }
    size_t n;
    if (files.export.row < 0) {
        n = add_text(files.text, 0, sizeof(files.text), "%s\nCapture\tMessage\tAligned at\tBits (hex)", z->name);
        for (int f = 0; f < z->nfield; ++f)
            n = add_text(files.text, n, sizeof(files.text), "\t%s [%u-%u]",
                         z->field_name[f][0] ? z->field_name[f] : ds_field_type_name(z->field[f].type),
                         z->field[f].start, z->field[f].end - 1);
    } else {
        int c, m;
        if (!ds_proto_row(p, files.export.row, &c, &m)) { export_done(false); files.state = FILE_IDLE; return 0; }
        const uint8_t *bits;
        uint32_t count = ds_msg_bits(c, m, &bits);
        n = add_text(files.text, 0, sizeof(files.text), "%lu\t%d\t%lu\t", (unsigned long)ds_cap(c)->id, m + 1,
                     (unsigned long)ds_proto_align(p, files.export.row));
        n += lap_sig_hex(bits, count, files.text + n, (uint32_t)(sizeof(files.text) - n));
        for (int f = 0; f < z->nfield; ++f) {
            const lap_sig_field_t *fd = &z->field[f];
            n = add_text(files.text, n, sizeof(files.text), "\t");
            if (fd->end > count || !bits) continue;
            if (fd->show == LAP_SIG_SHOW_DEC && fd->end - fd->start <= 64)
                n = add_text(files.text, n, sizeof(files.text), "%llu",
                             (unsigned long long)ds_field_value(p, f, files.export.row));
            else if (fd->show == LAP_SIG_SHOW_ASCII)
                n += lap_sig_ascii(bits + fd->start, fd->end - fd->start,
                                   files.text + n, (uint32_t)(sizeof(files.text) - n));
            else if (fd->show == LAP_SIG_SHOW_BIT) {
                for (uint32_t i = fd->start; i < fd->end && n + 2 < sizeof(files.text); ++i)
                    files.text[n++] = bits[i] ? '1' : '0';
                files.text[n] = 0;
            } else n += lap_sig_hex(bits + fd->start, fd->end - fd->start,
                                     files.text + n, (uint32_t)(sizeof(files.text) - n));
        }
    }
    n = add_text(files.text, n, sizeof(files.text), "\n");
    files.count = (uint32_t)n;
    return lap_sd_write(path, files.export.row < 0 ? 0 : LAP_SD_APPEND, files.text, files.count);
}

static void choose_file_work(void)
{
    if (!st_ready()) return;
    if (files.nremove) {
        files.state = FILE_REMOVE_INFO;
        files.id = files.remove[0].id;
        return;
    }
    /* other apps know their captures by the folder Unsorted has */
    if (signal.open_id && !st_folder()[0]) {
        files.state = FILE_LOAD_INFO;
        files.id = signal.open_id;
        files.bundled = true;
        return;
    }
    if (files.want_open) {
        const pj_cap_t *k = pj_cap(st_open_project(), files.want_open);
        files.state = FILE_LOAD_INFO;
        files.id = files.want_open;
        files.bundled = k && (k->flags & PJ_BUNDLE);
        return;
    }
    if (files.iload < files.nload) {
        unsigned next = files.iload++;
        files.state = FILE_LOAD_INFO;
        files.id = files.load[next].id;
        files.bundled = files.load[next].bundled;
        return;
    }
    if (files.import.pending) { files.state = FILE_IMPORT_COPY; return; }
    if (files.import.clean) { files.state = FILE_IMPORT_CLEAN; return; }
    if (files.export.active) { files.state = FILE_EXPORT; return; }
    for (int i = 0; i < ncaps; ++i) {
        capture_t *e = captures[i];
        if (e->reload) { files.state = FILE_LOAD_IQ; files.id = e->cap.id; return; }
        if (!(e->cap.mark & DS_MARK_STAR)) continue;
        if (e->save_iq && e->cap.iq) {
            files.state = e->bundled ? FILE_BUNDLE_START : FILE_SAVE_IQ;
            files.id = e->cap.id;
            return;
        }
        if (e->save_info && (e->persisted || e->iq_written)) {
            const protocol_t *p = protocol(e->cap.proto);
            if (e->bundled && ((e->cap.stage != DS_ST_DONE && e->cap.stage != DS_ST_FAILED) || (p && p->find))) continue;
            files.state = FILE_SAVE_INFO;
            files.id = e->cap.id;
            return;
        }
    }
}

static void settings_tick(void)
{
    if (settings_job >= 0) {
        int r = lap_sd_poll(settings_job);
        if (r == LAP_SD_PENDING) return;
        settings_retry = r < 0;
        settings_job = -1;
    }
    uint32_t now = lap_millis();
    if (!files.ready || signal.active || now - settings_at < 1500u) return;
    settings_at = now;
    settings.last_id = next_id;
    settings.last_proto_id = next_proto_id;
    if (!settings_retry && !memcmp(&settings, &settings_written, sizeof(settings))) return;
    int job = lap_settings_set("dissect", &settings, sizeof(settings));
    if (job >= 0) {
        settings_written = settings;
        settings_job = job;
        settings_retry = false;
    }
}

static bool file_tick(void)
{
    settings_tick();
    if (files.export.request > 0) {
        int r = lap_desktop_request_status(files.export.request);
        if (r) {
            files.export.request = 0;
            post(r > 0 ? DS_NOTE_GOOD : DS_NOTE_WARN, r > 0 ? "saved on the PC" : "PC save did not finish", 0, NULL);
        }
    }
    import_tick();
    if (files.job >= 0) {
        int r = lap_sd_poll(files.job);
        if (r == LAP_SD_PENDING) return false;
        const bool copied = files.state == FILE_LOAD_IQ;
        files.job = -1;
        file_result(r);
        return copied;
    }
    if (files.state == FILE_IDLE) {
        /* A project request goes before loading the rest of the old one, but
           not before what has to be saved there: 4 s, and it goes anyway. */
        bool go = card_settled();
        if (!st_busy() || go) files.held_since = lap_millis();
        else if (lap_millis() - files.held_since > 4000u) go = true;
        if (st_running() || (st_busy() && go)) return st_tick(true);
        choose_file_work();
        if (files.state == FILE_IDLE) return st_tick(go);
    }
    char path[128];
    capture_t *e = entry_id(files.id);
    int r;
    switch (files.state) {
    case FILE_DATA: r = lap_sd_mkdir("/sdcard/apps_data"); break;
    case FILE_APPDIR: r = lap_sd_mkdir("/sdcard/apps_data/dissect"); break;
    case FILE_FILES: r = lap_sd_mkdir(DS_FILES); break;
    case FILE_CAPDIR: r = lap_sd_mkdir(DS_CAPDIR); break;
    case FILE_LOAD_INFO:
        cap_path(path, sizeof(path), files.id, files.bundled ? "lsc" : "txt");
        r = lap_sd_read(path, 0, files.text, files.bundled ? DS_BUNDLE_HEAD : sizeof(files.text) - 1);
        break;
    case FILE_LOAD_IQ:
        if (!e) { files.state = FILE_IDLE; return false; }
        if (!e->cap.iq) {
            e->cap.iq = allocate_iq(e->cap.pairs, e);
            if (!e->cap.iq) { file_result(LAP_SD_EIO); return true; }
        }
        cap_path(path, sizeof(path), files.id, e->bundled ? "lsc" : "iq");
        files.count = 2u * chunk(e->cap.pairs - files.offset / 2u);
        r = lap_sd_read(path, files.offset + (e->bundled ? DS_BUNDLE_HEAD : 0), files.iq_chunk, files.count);
        break;
    case FILE_BUNDLE_START:
        if (!e || !(e->cap.mark & DS_MARK_STAR)) { file_result(LAP_SD_ENOENT); return false; }
        cap_path(path, sizeof(path), files.id, "lsc");
        r = lap_sd_write(path, 0, "D", 1);
        if (r >= 0) {
            e->iq_touched = true;
            e->cap.mark |= DS_MARK_SAVING;
        }
        break;
    case FILE_SAVE_IQ:
        if (!e || !(e->cap.mark & DS_MARK_STAR)) { file_result(LAP_SD_ENOENT); return false; }
        cap_path(path, sizeof(path), files.id, e->bundled ? "lsc" : "iq");
        files.count = 2u * chunk(e->cap.pairs - files.offset / 2u);
        r = lap_sd_write(path, files.offset + (e->bundled ? DS_BUNDLE_HEAD : 0),
                         e->cap.iq + files.offset, files.count);
        if (r >= 0) {
            e->iq_touched = true;
            e->cap.mark |= DS_MARK_SAVING;
        }
        break;
    case FILE_SAVE_INFO:
        if (!e || !(e->cap.mark & DS_MARK_STAR)) { file_result(LAP_SD_ENOENT); return false; }
        cap_path(path, sizeof(path), files.id, e->bundled ? "lsc" : "txt");
        files.count = (uint32_t)write_sidecar(e);
        if (e->bundled) {
            memset(files.text + files.count, 0, DS_BUNDLE_HEAD - files.count);
            files.count = DS_BUNDLE_HEAD - 1;
            r = lap_sd_write(path, 1, files.text + 1, files.count);
        } else r = lap_sd_write(path, 0, files.text, files.count);
        if (r != LAP_SD_EBUSY) e->save_info = false;
        if (r >= 0) e->cap.mark |= DS_MARK_SAVING;
        break;
    case FILE_REMOVE_INFO:
    case FILE_REMOVE_IQ:
        cap_path(path, sizeof(path), files.id, files.remove[0].bundled ? "lsc" :
                 files.state == FILE_REMOVE_INFO ? "txt" : "iq");
        r = lap_sd_remove(path);
        break;
    case FILE_EXPORT:
        snprintf(path, sizeof(path), DS_FILES "/%s", files.export.name);
        r = export_job(path);
        if (files.state == FILE_IDLE) return true;
        break;
    case FILE_IMPORT_COPY:
    case FILE_IMPORT_STAGE:
        snprintf(path, sizeof(path), "/sdcard/apps_data/dissect/%s%s",
                 files.state == FILE_IMPORT_COPY ? "files/" : "", files.import.name);
        files.count = files.import.n;
        r = lap_sd_write(path, files.import.offset, files.import.bytes, files.count);
        break;
    case FILE_IMPORT_CLEAN:
        snprintf(path, sizeof(path), "/sdcard/apps_data/dissect/%s", files.import.name);
        r = lap_sd_remove(path);
        break;
    default: return false;
    }
    if (r >= 0) files.job = r;
    else if (r != LAP_SD_EBUSY) file_result(r);
    return true;
}

static void listen_tick(void)
{
    if (listening > 0) {
        int r = lap_burst_status(listening, &listen_status);
        if (r < 0 || listen_status.state < 0) {
            /* the board ended it: LISTEN stays on and takes the radio back */
            post(DS_NOTE_WARN, "radio taken for a moment, listening again soon", 0, NULL);
            stop_session(&listening);
            want_listen = true;
            listen_retry_at = lap_millis() + LISTEN_RETRY_MS;
            listen_status.state = LAP_BURST_OPENING;
        } else {
            /* bins once a line exists (0 before); a new line only when the
               source's sequence moves, so the waterfall never repeats one */
            uint32_t src = spectrum_source_seq;
            if (lap_burst_spectrum(listening, spectrum, 512, &src) > 0 && src != spectrum_source_seq) {
                spectrum_source_seq = src;
                if (!++spectrum_seq) ++spectrum_seq;
            }
        }
    }
    if (want_listen && listening <= 0 && !tx.resume && !tx_busy() &&
        (int32_t)(lap_millis() - listen_retry_at) >= 0) {
        lap_burst_config_t cfg = burst_cfg(&settings.listen);
        const int h = lap_burst_start(settings.rx, &cfg);
        if (h > 0) {
            listening = h;
            applied = settings.listen;
            listen_status = (lap_burst_status_t){.size = sizeof(listen_status), .version = 1,
                .radio = settings.rx, .center_hz = cfg.center_hz, .state = LAP_BURST_OPENING};
            spectrum_source_seq = spectrum_seq = 0;
            remember_rx();
            post(DS_NOTE_GOOD, "listening again", 0, NULL);
        } else if (h == LAP_RX_EBUSY || h == LAP_RX_EAGAIN || h == LAP_RX_EIO || h == LAP_RX_ENOMEM) {
            /* the radio is coming back from someone else (mesh, a board
               app): keep LISTEN on and ask again, never give up on it */
            if (h != LAP_RX_EBUSY) lap_log("dissect listen retry r %d", h);
            refresh_radios();
            listen_retry_at = lap_millis() + (h == LAP_RX_EBUSY ? LISTEN_RETRY_MS : 2u * LISTEN_RETRY_MS);
        } else if (++listen_fails <= LISTEN_FAILS_MAX) {
            /* the board's radio list may have moved under the saved index:
               read it again, find the same radio by name, ask once more */
            lap_log("dissect listen retry %u r %d", listen_fails, h);
            refresh_radios();
            find_rx();
            listen_retry_at = lap_millis() + listen_fails * LISTEN_RETRY_MS;
        } else {
            lap_log("dissect listen gave up r %d", h);
            want_listen = false;
            radio_note(settings.rx, h, "could not listen again");
        }
    }
    if (tx.resume && !tx_busy()) {
        lap_burst_config_t cfg = burst_cfg(&settings.listen);
        int h = lap_burst_start(settings.rx, &cfg);
        if (h == LAP_RX_EBUSY && !expired(tx.deadline + 1500u)) return;
        tx.resume = false;
        if (h < 0) radio_note(settings.rx, h, "could not resume listening");
        else {
            listening = h;
            applied = settings.listen;
            listen_status.state = LAP_BURST_OPENING;
            spectrum_source_seq = spectrum_seq = 0;
        }
    }
}

void ds_capture_signal(uint32_t hz)
{
    if (tx_busy()) { post(DS_NOTE_WARN, "DISSECT is busy", 0, NULL); return; }
    ds_listen_stop();
    signal.receive_only = true;
    signal.open_id = 0;
    signal.request_hz = hz;
    follow = true;
    post(DS_NOTE_INFO, "arming one receive-only capture", 0, NULL);
}

void ds_open_saved(uint32_t id)
{
    if (tx_busy()) { post(DS_NOTE_WARN, "DISSECT is busy", 0, NULL); return; }
    ds_listen_stop();
    signal.receive_only = true;
    signal.request_hz = 0;
    signal.open_id = id;
    post(DS_NOTE_INFO, "opening saved capture", 0, NULL);
}

bool ds_take_signal_view(void)
{
    const bool show = signal.show;
    signal.show = false;
    return show;
}

bool ds_receiving_signal(void) { return signal.active || signal.request_hz; }

static void signal_tick(void)
{
    if (signal.active && expired(signal.deadline)) {
        ds_listen_stop();
        post(DS_NOTE_WARN, "no complete burst in 15 seconds", 0, NULL);
    }
    if ((signal.request_hz || signal.open_id) && st_ready() && st_folder()[0] && !st_busy()) (void)st_open("");
    if (!files.ready || !signal.request_hz || st_folder()[0]) return;

    const uint32_t hz = signal.request_hz;
    signal.request_hz = 0;
    int radio = -1;
    for (int i = 0; i < nradios; ++i) {
        const ds_radio_t *r = ds_radio(i);
        if (!r->can_listen || hz < r->info.min_hz || hz > r->info.max_hz) continue;
        if (radio < 0 || (ds_radio(radio)->info.busy && !r->info.busy)) radio = i;
        if (i == settings.rx && !r->info.busy) { radio = i; break; }
    }
    if (radio < 0) {
        post(DS_NOTE_WARN, "no burst receiver covers that frequency", 0, NULL);
        return;
    }
    signal.previous_hz = settings.listen.center_hz;
    signal.previous_radio = settings.rx;
    signal.deadline = lap_millis() + 15000;
    signal.active = true;
    settings.listen.center_hz = hz;
    settings.rx = (int8_t)radio;
    if (ds_listen_start() < 0) ds_listen_stop();
    else post(DS_NOTE_INFO, "waiting for one burst", 0, NULL);
}

#ifdef DISSECT_SIM_TEST
/* Copies and gaps: one frame alone, a capture with copies in it, a button
   held through several captures, then numbers the user set. */
static void sim_test_copies(void)
{
    static const struct { uint32_t bits; uint16_t repeat, gap_ms; } set[] = {
        {0, 0, UINT16_MAX}, {1, 0, UINT16_MAX}, {2, 0, UINT16_MAX}, {0, 7, 20}, {0, 40, UINT16_MAX}, {0, 3, 1}, {0, 1, 0},
    };
    static unsigned at;
    static bool sent, learned;
    if (!learned) {
        learned = true;
        ds_radio_t tuner = {.info = {.kind = LAP_RADIO_KIND_RTL, .gain_max = 496}};
        const int first = check_gain_now(&tuner, 5, -9);
        const int up = check_gain_learn(&tuner, 5, -9, true, false);
        const int up2 = check_gain_learn(&tuner, 5, -9, true, false);
        const int up3 = check_gain_learn(&tuner, 5, -9, true, false);
        const int down = check_gain_learn(&tuner, 5, -9, false, true);
        const int good = check_gain_learn(&tuner, 5, -9, false, false);
        const int kept = check_gain_now(&tuner, 5, -9);
        /* silence after that: up again, but not to what was too much, unless it goes on */
        const int again = check_gain_learn(&tuner, 5, -9, true, false);
        const int apart = check_gain_learn(&tuner, 5, -9, true, false);
        const int loud = check_gain_now(&tuner, 6, 22), floor = check_gain_learn(&tuner, 6, 22, false, true);
        lap_log("dissect gain %d %d %d %d by power, %d up %d %d %d down %d stays %d %d, silent %d %d, loud %d %d",
                check_gain_for(-17), check_gain_for(-9), check_gain_for(-2), check_gain_for(5),
                first, up, up2, up3, down, good, kept, again, apart, loud, floor);
        check_gain.radio = -1;
    }
    if (sent) {
        if (tx_busy() || tx.resume) return;
        lap_log("dissect heard baud %u sent %lu level %d", (unsigned)send_status.check_baud,
                (unsigned long)send_status.bitrate, send_status.check_level_tenths_dbfs);
        lap_log("dissect copies %u state %u verdict %u errors %lu bits %lu heard %u of %u gap %u air %lu %s", at,
                send_status.state, send_status.verdict, (unsigned long)send_status.check_errors,
                (unsigned long)send_status.check_bits, send_status.heard, send_status.repeat, send_status.gap_ms,
                (unsigned long)send_status.result.airtime_us, send_status.why);
        sent = false;
        ++at;
    }
    if (at >= sizeof(set) / sizeof(set[0]) || lap_millis() < 2500u) return;
    /* kinds in the order they came: one frame, copies inside, held */
    int cap = -1;
    unsigned same = 0;
    for (int i = ds_caps() - 1; i >= 0; --i) {
        const ds_cap_t *c = ds_cap(i);
        if (c->stage != DS_ST_DONE || (c->mark & DS_MARK_CHECK) || !c->nmsg) continue;
        const uint8_t *bits;
        /* the first two bits of the code name the kind, a wide pulse is a one */
        if (ds_msg_raw(i, 0, &bits) < 8) continue;
        const uint32_t kind = bits[1] * 2u + bits[5];
        if (kind == set[at].bits) { cap = i; ++same; }
    }
    if (!same || (set[at].bits == 2 && same < 3)) return;
    radios[1].send_max_bits = 2040;     /* as on the LR2021 */
    settings.send.repeat = set[at].repeat;
    settings.send.gap_ms = set[at].gap_ms;
    uint16_t copies = 0, gap = 0;
    const bool plan = ds_send_plan(cap, 0, &copies, &gap);
    const int r = ds_send(cap, 0);
    lap_log("dissect copies %u send %d plan %d x%u gap %u msgs %d start %lu", at, r, plan, copies, gap,
            ds_cap(cap)->nmsg, (unsigned long)ds_cap(cap)->meta.start_us);
    sent = true;
}

static void sim_test(void)
{
    const ds_radio_t *a = ds_radio(0), *b = ds_radio(1);
    if (!a || !b || a->info.kind != LAP_RADIO_KIND_SIM || b->info.kind != LAP_RADIO_KIND_SIM) return;
    if (!sim_test_started) {
        sim_test_started = ds_set_rx_radio(0) == 0 && ds_set_tx_radio(1) == 0 && ds_listen_start() == 0;
        return;
    }
    const char *which = getenv("DISSECT_SIM_CASE");
    if (which && (!strcmp(which, "copies") || !strcmp(which, "loud"))) { sim_test_copies(); return; }
    if (sim_test_stage == 0) {
        int ook = -1, fsk = -1;
        for (int i = 0; i < ds_caps(); ++i) {
            const ds_cap_t *c = ds_cap(i);
            if (c->stage != DS_ST_DONE) continue;
            if (!sim_test_loaded && !c->got_ms && (c->mark & DS_MARK_STAR) && c->iq) {
                const ds_proto_t *p = ds_proto(c->proto);
                if (p) for (int f = 0; f < p->nfield; ++f) {
                    if (!(p->manual & (1u << f)) || strcmp(p->field_name[f], "edited data")) continue;
                    lap_log("dissect restored %s rows %d field %s",
                            c->name, ds_proto_rows(c->proto), p->field_name[f]);
                    sim_test_loaded = true;
                }
            }
            if (ook < 0 && c->sig.mod == LAP_SIG_OOK) ook = i;
            if (fsk < 0 && c->sig.mod == LAP_SIG_FSK) fsk = i;
        }
        if (ook < 0 || fsk < 0) return;
        if (!sim_test_shown) {
            lap_log("dissect group captures %d protocols %d ook %d fsk %d",
                    ds_caps(), ds_protos(), ds_cap(ook)->proto, ds_cap(fsk)->proto);
            sim_test_shown = 1;
        }
        int p = ds_cap(ook)->proto;
        if (ds_proto(p) && ds_proto(p)->ncap >= 2 && ds_proto_rows(p) >= 2 && !protocols[p].find) {
            uint8_t difference[128];
            uint32_t n = ds_proto_diff(p, 1, difference, sizeof(difference));
            unsigned errors = 0;
            for (uint32_t i = 0; i < n; ++i) errors += difference[i];
            lap_log("dissect rows %d align %lu %lu diff %u", ds_proto_rows(p),
                    (unsigned long)ds_proto_align(p, 0), (unsigned long)ds_proto_align(p, 1), errors);
            int field = ds_field_add(p, LAP_SIG_F_CUSTOM, 24, 28);
            if (field >= 0) ds_field_name(p, field, "edited data");
            int r = ds_edit_open(ook, 0);
            if (!r) r = ds_edit_field_step(field, 1);
            if (!r) r = ds_send(ook, -1);
            lap_log("dissect edit/send %d dirty %d radio %d", r, ds_edit_dirty(), ds_tx_radio());
            sim_test_stage = r < 0 ? 4 : 1;
        }
    } else if (sim_test_stage <= 2 && (send_status.state == DS_TX_DONE || send_status.state == DS_TX_FAILED) && !tx.resume) {
        lap_log("dissect check %u state %u verdict %u errors %lu bits %lu heard %u %s",
                sim_test_stage, send_status.state, send_status.verdict, (unsigned long)send_status.check_errors,
                (unsigned long)send_status.check_bits, send_status.heard, send_status.why);
        ++sim_test_stage;
        if (sim_test_stage == 2) {
            int r = ds_send(ds_edit_cap(), -1);
            if (r < 0) { lap_log("dissect second send %d", r); sim_test_stage = 4; }
        } else {
            uint32_t n = ds_edit_bits(NULL);
            ds_edit_insert(n, DS_BIT_MAX - n);
            const char *reason = ds_send_blocked(ds_edit_cap(), -1);
            lap_log("dissect blocked %s", reason ? reason : "none");
            int i = ds_edit_cap();
            ds_cap_rename(i, "saved OOK");
            ds_cap_star(i, true);
            ds_export(ds_cap(i)->proto);
        }
    }
}
#endif

void ds_init(void)
{
    memset(&signal, 0, sizeof(signal));
    settings = (settings_t){
        .listen = {.center_hz = 433920000u, .gain_tenths_db = LAP_GAIN_AUTO, .trigger_tenths_db = 30,
                   .pre_ms = 10, .hang_ms = 12, .max_ms = 600},
        .send = {.gap_ms = UINT16_MAX, .fix_crc = true, .check = true},
        .rx = -1, .tx = -1, .auto_analyse = true,
    };
    settings_t saved;
    if (lap_settings_get("dissect", &saved, sizeof(saved)) == sizeof(saved)) settings = saved;
    own_listen = settings.listen;
    settings_written = settings;
    settings_job = -1;
    settings_at = lap_millis();
    settings_retry = false;
    next_id = settings.last_id;
    next_proto_id = settings.last_proto_id;
    selected = -1;
    follow = true;
    work = (ds_work_t){.cap = -1};
    send_status = (ds_send_status_t){.radio = -1, .check_radio = -1, .cap = -1, .msg = -1,
                                    .check_cap = -1, .first_error = -1};
    memset(&files, 0, sizeof(files));
    files.state = FILE_DATA;
    files.job = -1;
    memset(&note, 0, sizeof(note));
    refresh_radios();
    radio_at = lap_millis();
#ifdef DISSECT_SIM_TEST
    sim_test_stage = sim_test_shown = 0;
    sim_test_started = sim_test_loaded = false;
#endif
}

void ds_tick(void)
{
    static uint32_t mirrored_at;
    uint32_t now = lap_millis();
    if (!nradios || now - radio_at >= 1000u) {
        refresh_radios();
        radio_at = now;
    }
    signal_tick();
    listen_tick();
    refresh_work();
    if (send_tick()) goto end;
    if (reader.entry) {
        read_burst();
        goto end;
    }
    lap_burst_status_t import_status;
    if (importing > 0) {
        int r = lap_burst_status(importing, &import_status);
        if (r < 0 || import_status.state < 0 || (import_status.state == LAP_BURST_DONE && !import_status.waiting)) {
            stop_session(&importing);
            end_import(r >= 0 && import_status.state >= 0 ? "file imported" : "could not read I/Q from the file",
                       r >= 0 && import_status.state >= 0 ? DS_NOTE_GOOD : DS_NOTE_WARN);
        } else if (import_status.waiting && unkept_imports() < 3) {
            arrivals(importing, import_status.bandwidth_hz);
            goto end;
        }
    }
    if (listening > 0 && listen_status.overflows != last_overflows) {
        lap_log("dissect ovf %lu at %lu", (unsigned long)listen_status.overflows, (unsigned long)lap_millis());
        last_overflows = listen_status.overflows;
    }
    if (listening > 0 && listen_status.waiting) {
        arrivals(listening, listen_status.bandwidth_hz);
        goto end;
    }
    (void)unkept_imports();
    if (!file_tick()) run_analysis();
end:
    if (now - mirrored_at >= 100u) {
        mirrored_at = now;
        mirror(st_open_project());
    }
    refresh_work();
#ifdef DISSECT_SIM_TEST
    sim_test();
#endif
    return;
}

void ds_free(void)
{
    ds_listen_stop();
    ds_send_cancel();
    stop_session(&importing);
    if (files.export.request > 0) lap_desktop_request_cancel(files.export.request);
    if (files.import.job > 0) lap_storage_cancel(files.import.job);
    if (files.import.stream > 0) lap_stream_close(files.import.stream);
    if (files.import.scope > 0) lap_file_scope_close(files.import.scope);
    mirror(st_open_project());
    st_stop();
    settings.last_id = next_id;
    settings.last_proto_id = next_proto_id;
    lap_settings_set("dissect", &settings, sizeof(settings));
    while (ncaps) forget(ncaps - 1);
    scratch_free();
}
