/* See ls_mesh.h for the shape of the port and why polling is the
   right fit for this board. This file is the platform layer and nothing
   else: upstream/ is unmodified MeshCore and must stay that way, so every
   accommodation for this hardware lives here. */
#include "ls_tx_unlock.h"
#include "ls_mesh.h"
#include "ls_radios.h"
#include "w16_lora.h"
#include "ls_mesh_pacing.h"
#include "ls_tshare.h"

#include <string.h>
#include <ctype.h>
#include <new>
#include <stdio.h>
#include <sys/stat.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_attr.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_heap_caps.h"
#include "nvs_flash.h"
#include "ls_nvs_safe.h"
#include "esp_memory_utils.h"
#include "nvs.h"

#include "MeshCore.h"
#include "Mesh.h"
#include "Dispatcher.h"
#include "Identity.h"
#include "Utils.h"
#include "StaticPoolPacketManager.h"
#include "SimpleMeshTables.h"
#include "helpers/AdvertDataHelpers.h"

extern "C" {
/* ls_board.h FIRST, and it is not optional. An undefined macro in an
   #if is silently 0, so without this the whole file compiled as the "board
   has no LoRa" stub and linked six do-nothing functions - on a board whose
   SX1262 had already been measured receiving at -116 dBm. It built clean and
   it did nothing, which is the worst combination available. */
#include "ls_board.h"

/* The Nano (runtime pins, LoRa on a header) is short of internal RAM: its
   mesh tables live in PSRAM. Task-side data only, never touched from an ISR. */
#if defined(LS_BOARD_PINS_RUNTIME) && LS_BOARD_PINS_RUNTIME
#define MESH_TABLE EXT_RAM_BSS_ATTR
#else
#define MESH_TABLE
#endif
#include "ls_lora.h"
#include "ls_decoded.h"
#include "ls_rtc.h"
#include "ls_gps.h"
#include "ls_gauge.h"
#include "ls_rlog.h"
#include "ls_nodes.h"
#include "ls_observation.h"
#include "../apps/tui/geo/ls_geo.h"
#include "ls_track.h"
#include "ls_track_log.h"
}

#if !defined(LS_HAS_LORA)
#error "LS_HAS_LORA is not defined - ls_board.h was not included"
#endif

static const char *TAG = "ls_mesh";

#if LS_HAS_LORA

static const uint8_t PUBLIC_PSK[16] = {
    0x8B, 0x33, 0x87, 0xE9, 0xC5, 0xCD, 0xEA, 0x6A,
    0xC9, 0xE5, 0xED, 0xBA, 0xA1, 0x15, 0xCD, 0x72
};

MESH_TABLE static mesh::GroupChannel s_chan[LS_MESH_MAX_CHANNELS];
MESH_TABLE static ls_mesh_chan_t     s_chan_meta[LS_MESH_MAX_CHANNELS];
static bool               s_chan_ready[LS_MESH_MAX_CHANNELS];
static int                s_chan_active;
static bool               s_public_ready;

static int b64_decode(const char *in, uint8_t *out, int out_max)
{
    static const char *TBL =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    unsigned acc = 0;                            /* only the low 14 bits are ever needed */
    int bits = 0, n = 0;
    for (const char *p = in; *p; p++) {
        if (*p == '=' || *p == ' ' || *p == '\r' || *p == '\n') continue;
        const char *q = strchr(TBL, *p);
        if (!q) return -1;                       /* not base64 at all */
        acc = ((acc << 6) | (unsigned)(q - TBL)) & 0x3FFFu;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (n >= out_max) return -1;
            out[n++] = (uint8_t)((acc >> bits) & 0xFF);
        }
    }
    return n;
}

static void b64_encode(const uint8_t *in, int n, char *out, size_t cap)
{
    static const char *TBL =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t o = 0;
    for (int i = 0; i < n && o + 5 <= cap; i += 3) {
        const uint32_t v = (uint32_t)in[i] << 16 | (i + 1 < n ? (uint32_t)in[i + 1] << 8 : 0) |
                           (i + 2 < n ? in[i + 2] : 0);
        out[o++] = TBL[v >> 18 & 63];
        out[o++] = TBL[v >> 12 & 63];
        out[o++] = i + 1 < n ? TBL[v >> 6 & 63] : '=';
        out[o++] = i + 2 < n ? TBL[v & 63] : '=';
    }
    out[o] = 0;
}

/* A hashtag channel, as the MeshCore apps make them: the secret is the first
   16 bytes of SHA-256 of the name with its '#', so anyone who types the same
   name is on it. Lower case, so #Carrier and #carrier are one channel. */
static bool hashtag_key(const char *tag, char *b64, size_t cap)
{
    char name[LS_MESH_CHAN_NAME];
    size_t n = 0;
    for (const char *p = tag; *p && n + 1 < sizeof(name); p++)
        if (*p != ' ') name[n++] = (char)tolower((unsigned char)*p);
    name[n] = 0;
    if (n < 2 || name[0] != '#') return false;
    uint8_t key[16];
    mesh::Utils::sha256(key, sizeof(key), (const uint8_t *)name, (int)n);
    b64_encode(key, sizeof(key), b64, cap);
    return true;
}

static void chan_build(int i)
{
    s_chan_ready[i] = false;
    if (i == 0) {
        memset(&s_chan[0], 0, sizeof(s_chan[0]));
        memcpy(s_chan[0].secret, PUBLIC_PSK, sizeof(PUBLIC_PSK));
        mesh::Utils::sha256(s_chan[0].hash, PATH_HASH_SIZE,
                            s_chan[0].secret, sizeof(PUBLIC_PSK));
        s_chan_ready[0] = true;
        return;
    }
    if (!s_chan_meta[i].psk[0]) return;
    uint8_t key[32];
    const int len = b64_decode(s_chan_meta[i].psk, key, sizeof(key));
    if (len != 16 && len != 32) return;          /* the only lengths upstream takes */
    memset(&s_chan[i], 0, sizeof(s_chan[i]));
    memcpy(s_chan[i].secret, key, (size_t)len);
    mesh::Utils::sha256(s_chan[i].hash, PATH_HASH_SIZE, s_chan[i].secret, len);
    s_chan_ready[i] = true;
}

EXT_RAM_BSS_ATTR static ls_mesh_msg_t s_msgs[LS_MESH_MAX_MSGS];
static int             s_msg_count;      /* how many slots are filled  */
static int             s_msg_head;       /* next slot to write         */
static volatile uint32_t s_msg_seq;
static uint32_t s_msg_id;
static volatile uint32_t s_incoming_seq;

/* The message history, on the card. */

#define MSGLOG_PATH      "/sdcard/lakeshark/mesh.log"
#define MSGLOG_SETTLE_US 4000000

/* The LoRa settings MeshCore last applied. Another owner (FM, P25 or ADS-B
   on the LR2021, LoRa Labs, a capture) retunes the chip; the mesh put them
   back only at start, so after FM it listened, and sent, on FM's frequency
   (seen: 144.39 MHz). Restored every time the radio comes back. */
static ls_lora_cfg_t s_mesh_lora_cfg;
static bool          s_mesh_lora_cfg_valid;
static bool          s_was_held;
static void mesh_cfg_applied(const ls_lora_cfg_t *c) { s_mesh_lora_cfg = *c; s_mesh_lora_cfg_valid = true; }
#define MESH_TX_WANT_US    (8 * 1000 * 1000)   /* a DM's ACK and retries */
#define MESH_TX_EVICT_US   (2500 * 1000)
static ls_radio_t *mesh_radio(void)
{
    ls_radio_t *r = ls_radio_for_job(LS_RADIO_JOB_MESHCORE);
    return r ? r : ls_radio_main();
}
/* A W16 on the USB port, on a board with no LoRa part: it listens, never sends. */
#if defined(LS_TV_RX_USB) && LS_TV_RX_USB
static const ls_radio_lora_t *W16(void) { return ls_w16_lora(); }
#else
static const ls_radio_lora_t *W16(void) { return nullptr; }
#endif
/* A board with its own radio and a W16 on USB: while an app has the radio the
   mesh goes on listening through the W16. Set and cleared by the mesh task
   alone, between two rounds of its loop, so one round has one radio. */
static const ls_radio_lora_t *volatile s_ears;
static const ls_radio_lora_t *ML(void) { const ls_radio_lora_t *w = s_ears; if (!w) w = W16(); return w ? w : ls_radio_lora(mesh_radio()); }
extern "C" bool ls_mesh_listen_only(void) { return W16() != nullptr; }
/* MeshCore and Meshtastic nodes always send a checksum. A packet that says it
   has none went through the chip unchecked, so it is noise or damage: it counts
   as a bad one and goes no further. */
static int mesh_poll(uint8_t *buf, size_t max, float *rssi, float *snr)
{
    const int n = ML()->poll(buf, max, rssi, snr);
    return n > 0 && ML()->rx_no_crc && ML()->rx_no_crc() ? -1 : n;
}
static bool radio_away(void)
{
    ls_radio_t *r = mesh_radio();
    return ls_radio_claimed(r) || ls_radio_occupant_paused(r);
}

#define SIGHTLOG_PATH "/sdcard/lakeshark/sightings.log"
#define SIGHT_MOVE_M  50.0f
#define SIGHT_MAX     512

typedef struct {
    uint32_t t;
    char     id[17];
    char     name[LS_MESH_PEER_NAME];
    int32_t  our_lat_e7, our_lon_e7;
    int16_t  rssi_dbm;
    uint8_t  flags;
    uint8_t  pad;
} ls_sight_rec_t;

#define SIGHT_F_EPOCH 0x01

static ls_rlog_t s_sightlog;

/* The peers, on the card - and only the half of a peer that keeps. */

#define PEERLOG_PATH "/sdcard/lakeshark/peers.log"

typedef struct {
    char     id[17];
    uint8_t  pub_key[32];
    char     name[LS_MESH_PEER_NAME];
    uint8_t  type;
    uint8_t  has_loc;
    int32_t  lat_e6, lon_e6;
} ls_mesh_peer_rec_t;

static ls_rlog_t      s_peerlog;
/* Bumped when a peer's IDENTITY changes - a new node, a name, a
   type, a position - and NOT when one is merely heard again. Every packet
   touches a peer; almost none of them change what the card holds, and a
   sequence that moved on every packet would rewrite the file for the life of
   the session and never settle. */
static volatile uint32_t s_peer_ident_seq;
static uint32_t       s_peerlog_seq;
static int64_t        s_peerlog_due_us;

static ls_rlog_t      s_msglog;
static ls_mesh_msg_t *s_msglog_buf;
static uint32_t       s_msglog_seq;      /* the s_msg_seq we last saw change */
/* The sequence numbers the card has: stopping writes a log only when it is
   behind (TURN OFF rewrote both every time, 1.2 to 2.8 s on the bench). */
static uint32_t       s_msglog_saved, s_peerlog_saved;
static int64_t        s_msglog_due_us;   /* 0 when there is nothing pending  */

/* Hashes of our own recent sends, so a relayed copy coming back can
   be recognised. Four is enough: a flood is relayed within a second or two
   or not at all, and holding more would only keep matching stale traffic.
   `slot` is the index in s_msgs the hash belongs to. */
#define SENT_TRACK 4
typedef struct {
    uint8_t  hash[MAX_HASH_SIZE];
    int      slot;
    bool     used;
} sent_track_t;
/* The peers that matched the last searchPeersByHash. Upstream calls
   that, then calls getPeerSharedSecret with an index into what it returned,
   so the mapping back to our table has to survive between the two calls.
   Single-threaded: both happen inside one Dispatcher::loop. */
#define PEER_MATCH_MAX 4
static int s_match[PEER_MATCH_MAX];
static int s_match_n;

#define ACK_TRACK 4
typedef struct { uint32_t expect; int slot; bool used; } ack_track_t;
static ack_track_t s_ack[ACK_TRACK];
static int         s_ack_head;

static sent_track_t s_sent[SENT_TRACK];
static int          s_sent_head;

static bool            s_auto_listen = true;   /* , safe: emits nothing */
static bool            s_auto_tx     = false;  /* , never on by default */

static char            s_name[LS_MESH_NAME_MAX + 1];
static ls_mesh_radio_t s_radio_cfg;
static bool s_radio_stored;


MESH_TABLE static float    s_scope[LS_MESH_SCOPE_N];
static int      s_scope_head;
static int64_t  s_scope_next_us;
static int64_t  s_advert_next_us;

MESH_TABLE static ls_mesh_peer_t  s_peers[LS_MESH_MAX_PEERS];
static int             s_peer_count;
MESH_TABLE static ls_mesh_event_t s_events[LS_MESH_MAX_EVENTS];
static int             s_ev_head;          /* next slot to write */
static volatile uint32_t s_ev_seq;

static uint32_t mesh_now(void)
{
    time_t now = time(NULL);
    if (now > 1735689600) return (uint32_t)now;
    return (uint32_t)(esp_timer_get_time() / 1000000);
}

/* See the header. The same clock every stamp in this file uses. */
extern "C" uint32_t ls_mesh_now(void) { return mesh_now(); }

static void id_hex(char out[17], const uint8_t *key)
{
    for (int i = 0; i < 8; i++) sprintf(&out[i * 2], "%02X", key[i]);
    out[16] = 0;
}

static void note_event(ls_mesh_ev_kind_t kind, const char *id,
                       float rssi, float snr, uint16_t len)
{
    ls_mesh_event_t *e = &s_events[s_ev_head];
    e->t    = mesh_now();
    e->kind = kind;
    e->rssi = rssi;
    e->snr  = snr;
    e->len  = len;
    /* memcpy plus an explicit terminator, not strncpy: the id is exactly 16
       characters and the field is 17, so strncpy(dst, src, 16) copies the lot
       and writes no NUL - which is correct here and is also exactly what
       -Wstringop-truncation exists to complain about. Say what is meant. */
    if (id) { memcpy(e->id, id, 16); e->id[16] = 0; }
    else    { e->id[0] = 0; }
    s_ev_head = (s_ev_head + 1) % LS_MESH_MAX_EVENTS;
    s_ev_seq++;
}

static void load_settings(void);
static esp_err_t save_setting_blob(const char *key, const void *val, size_t n);

static void publish_message(const ls_mesh_msg_t &msg)
{
    ls_decoded_t d = {};
    d.kind = LS_DECODED_MESH;
    d.at_us = esp_timer_get_time();
    const ls_lora_cfg_t *cfg = ls_lora_cfg();
    if (cfg) d.freq_hz = cfg->freq_hz;
    snprintf(d.from, sizeof(d.from), "%s", msg.sender);
    snprintf(d.text, sizeof(d.text), "%.*s", (int)sizeof(d.text) - 1, msg.text);
    ls_decoded_publish(&d);
}

/* `peer` is the other end of a DM, NULL for a channel message on slot
   `chan`. Both are set before the sequence moves, so a screen that reads the
   message at once never sees a private one as public. */
static int note_msg(const char *text, bool mine, uint8_t chan, const char *peer)
{
    const int slot = s_msg_head;
    for (auto &a : s_ack) if (a.used && a.slot == slot) a.used = false;
    for (auto &a : s_sent) if (a.used && a.slot == slot) a.used = false;
    ls_mesh_msg_t *m = &s_msgs[slot];
    m->id = ++s_msg_id;
    /* The slot is reused round the ring: every field is written. */
    m->direct = peer != NULL;
    if (peer) { memcpy(m->peer, peer, 16); m->peer[16] = 0; }
    else      m->peer[0] = 0;
    m->chan   = peer ? 0 : chan;
    m->t      = mesh_now();
    m->mine   = mine;
    m->state  = mine ? LS_MSG_QUEUED : LS_MSG_IN;
    m->sender[0] = 0;
    m->relays = 0;
    snprintf(m->text, sizeof(m->text), "%s", text ? text : "");
    s_msg_head = (s_msg_head + 1) % LS_MESH_MAX_MSGS;
    if (s_msg_count < LS_MESH_MAX_MSGS) s_msg_count++;
    s_msg_seq++;
    if (!mine) s_incoming_seq++;
    return slot;
}

MESH_TABLE static struct { mesh::Packet *packet; uint32_t id; int slot; } s_delivery[LS_MESH_MAX_MSGS];
static mesh::Packet *s_outbound_packet;
static bool s_on_air, s_rx_fault;
static int64_t s_rx_retry_us;

static void delivery_bind(mesh::Packet *packet, int slot)
{
    s_delivery[slot] = { packet, s_msgs[slot].id, slot };
}
static void delivery_state(mesh::Packet *packet, ls_mesh_msg_state_t state)
{
    for (auto &d : s_delivery) if (d.packet == packet) {
        auto &m = s_msgs[d.slot];
        if (m.id == d.id && m.mine &&
            (m.state == LS_MSG_QUEUED || m.state == LS_MSG_SENDING)) {
            m.state = state; s_msg_seq++;
        }
    }
}
static void delivery_free(mesh::Packet *packet)
{
    delivery_state(packet, LS_MSG_FAILED);
    for (auto &d : s_delivery) if (d.packet == packet) d.packet = nullptr;
}
static esp_err_t mesh_receive()
{
    esp_err_t err = ML()->receive();
    s_rx_fault = err != ESP_OK;
    s_rx_retry_us = esp_timer_get_time() + 1000000;
    return err;
}

/* Did this packet start here? Compares against the hashes of our
   recent sends. A match means a neighbour relayed our message and we heard
   it come back - the implicit acknowledgement. */
static void check_own_echo(mesh::Packet *pkt)
{
    if (!pkt) return;
    uint8_t h[MAX_HASH_SIZE];
    pkt->calculatePacketHash(h);
    for (int i = 0; i < SENT_TRACK; i++) {
        if (!s_sent[i].used) continue;
        if (memcmp(s_sent[i].hash, h, MAX_HASH_SIZE) != 0) continue;
        const int slot = s_sent[i].slot;
        if (slot >= 0 && slot < LS_MESH_MAX_MSGS && s_msgs[slot].mine) {
            s_msgs[slot].state = LS_MSG_HEARD;
            if (s_msgs[slot].relays < 255) s_msgs[slot].relays++;
            s_msg_seq++;
        }
        return;
    }
}

/* Hearing somebody is hearing somebody, whatever the packet was. */

static int peer_index(const char *id)
{
    if (!id || !*id) return -1;
    for (int i = 0; i < s_peer_count; i++)
        if (!strcmp(s_peers[i].id, id)) return i;
    return -1;
}

static void note_sighting(int pi);

static int16_t tenths(float v)
{
    if (!(v > -3000.0f && v < 3000.0f)) return LS_NODE_SIG_UNKNOWN;
    return (int16_t)(v * 10.0f + (v < 0 ? -0.5f : 0.5f));
}

static void nodes_feed(int pi, bool heard, int hops)
{
    if (pi < 0 || pi >= s_peer_count) return;
    const ls_mesh_peer_t *p = &s_peers[pi];
    ls_node_t n;
    ls_node_init(&n, LS_NODE_NET_MESHCORE, ls_node_id_from_hex(p->id));
    snprintf(n.name, sizeof(n.name), "%s", p->name);
    memcpy(n.key_fp, p->pub_key, sizeof(n.key_fp));
    n.flags |= LS_NODE_F_KEY;
    if (p->has_loc) {
        n.lat_e7 = p->lat_e6 * 10;
        n.lon_e7 = p->lon_e6 * 10;
        n.flags |= LS_NODE_F_POS;
    }
    n.role = p->type <= LS_NODE_ROLE_SENSOR ? (uint8_t)p->type : (uint8_t)LS_NODE_ROLE_UNKNOWN;
    n.src = LS_NODE_SRC_MESH;
    if (!heard) { ls_nodes_restore(&n); return; }
    n.rssi_tenths = tenths(p->rssi);
    n.snr_tenths = tenths(p->snr);
    n.via = 0;
    if (hops >= 0 && hops < LS_NODE_HOPS_UNKNOWN) n.hops = (uint8_t)hops;
    ls_nodes_heard(&n);
}

static void touch_peer(int pi, float rssi, float snr)
{
    if (pi < 0 || pi >= s_peer_count) return;
    /* Every way of hearing a node passes through here (), so
       this is the one place the sighting log has to be fed from. It writes
       at most once per node per fifty metres, so the cost on a busy mesh is
       a distance comparison. */
    note_sighting(pi);
    s_peers[pi].last_heard = mesh_now();
    /* The signal from a data frame is as real a measurement as the one from
       an advert, and far more recent. Adverts are the only other source and
       they are minutes apart. */
    s_peers[pi].rssi = rssi;
    s_peers[pi].snr  = snr;
    nodes_feed(pi, true, -1);
}

static void note_peer(const mesh::Identity &id_obj, const char *id,
                      const AdvertDataParser *adv, float rssi, float snr)
{
    uint32_t now = mesh_now();
    ls_mesh_peer_t *found = NULL;
    for (int i = 0; i < s_peer_count; i++)
        if (!strcmp(s_peers[i].id, id)) { found = &s_peers[i]; break; }

    if (found) {
        found->last_heard = now;
        found->adverts++;
        found->rssi = rssi;
        found->snr  = snr;
        memcpy(found->pub_key, id_obj.pub_key, sizeof(found->pub_key));
        if (adv && adv->isValid()) {
            /* Compared before it is written, so the card is rewritten
               when a node CHANGES its name and not every time it repeats
               it. */
            if (found->type != adv->getType()) s_peer_ident_seq++;
            found->type = adv->getType();
            if (adv->hasName()) {
                if (strncmp(found->name, adv->getName(), sizeof(found->name)))
                    s_peer_ident_seq++;
                snprintf(found->name, sizeof(found->name), "%s", adv->getName());
            }
            /* An exact 0,0 is not a place, it is a zeroed struct. */

            if (adv->hasLatLon() && !(adv->getLat() == 0 && adv->getLon() == 0)) {
                if (!found->has_loc || found->lat_e6 != adv->getLat() ||
                    found->lon_e6 != adv->getLon())
                    s_peer_ident_seq++;
                found->has_loc = true;
                found->lat_e6 = adv->getLat();
                found->lon_e6 = adv->getLon();
            }
        }
        return;
    }
    /* A node nobody has seen before is always worth writing down. */
    s_peer_ident_seq++;
    ls_mesh_peer_t *slot;
    if (s_peer_count < LS_MESH_MAX_PEERS) {
        slot = &s_peers[s_peer_count++];
    } else {
        /* Evict the one heard longest ago. A table this small will churn on a
           busy mesh, and the least useful entry is the stalest one. */
        slot = &s_peers[0];
        for (int i = 1; i < s_peer_count; i++)
            if (s_peers[i].last_heard < slot->last_heard) slot = &s_peers[i];
    }
    memset(slot, 0, sizeof(*slot));
    memcpy(slot->id, id, 16); slot->id[16] = 0;
    memcpy(slot->pub_key, id_obj.pub_key, sizeof(slot->pub_key));
    slot->first_heard = slot->last_heard = now;
    slot->adverts = 1;
    slot->rssi = rssi;
    slot->snr  = snr;
    if (adv && adv->isValid()) {
        slot->type = adv->getType();
        if (adv->hasName())
            snprintf(slot->name, sizeof(slot->name), "%s", adv->getName());
        /* The same guard as the refresh branch above. Both copy a
           position in, so a check in only one of them protects a peer that
           was already known and not the one that just appeared. */
        if (adv->hasLatLon() && !(adv->getLat() == 0 && adv->getLon() == 0)) {
            slot->has_loc = true;
            slot->lat_e6 = adv->getLat();
            slot->lon_e6 = adv->getLon();
        }
    }
}

/* ---- mesh::MillisecondClock ------------------------------------------- */

class LsMillis : public mesh::MillisecondClock {
public:
    unsigned long getMillis() override
    {
        return (unsigned long)(esp_timer_get_time() / 1000);
    }
};

/* ---- mesh::RTCClock ---------------------------------------------------- */

class LsRtcClock : public mesh::RTCClock {
public:
    uint32_t getCurrentTime() override
    {

        time_t now = time(NULL);
        if (now > 1735689600) return (uint32_t)now;
        return (uint32_t)(esp_timer_get_time() / 1000000);
    }

    void setCurrentTime(uint32_t t) override
    {
        /* A time learned over the air is not authoritative enough to move
           this board's clock - accepting one would let any neighbour set it.
           Recorded and ignored on purpose. */
        ESP_LOGD(TAG, "peer offered time %lu; not adopting it", (unsigned long)t);
    }
};

/* ---- mesh::RNG --------------------------------------------------------- */

class LsRng : public mesh::RNG {
public:
    void random(uint8_t *dest, size_t sz) override
    {
        /* This makes the node's identity key. The P4's generator alone does
           not promise enough for that: core/ls_random.h mixes in noise read at
           boot, for every caller. */
        esp_fill_random(dest, sz);
    }
};

/* ---- mesh::MainBoard --------------------------------------------------- */

class LsBoard : public mesh::MainBoard {
public:
    /* The real gauge now. MeshCore uses this for telemetry and for
       its own low-battery behaviour, and 0 read as "flat" to anything that
       looked. */
    uint16_t getBattMilliVolts() override
    {
        ls_gauge_t g;
        return ls_gauge_get(&g) ? g.millivolts : 0;
    }
    const char *getManufacturerName() const override { return "LakeShark T-Display-P4"; }
    void reboot() override { esp_restart(); }
    uint8_t getStartupReason() const override { return BD_STARTUP_NORMAL; }
};

/* ---- mesh::Radio ------------------------------------------------------- */

/* Inspector state is shared with the TUI; packets remain owned by the Mesh task. */
static portMUX_TYPE s_inspect_lock = portMUX_INITIALIZER_UNLOCKED;
EXT_RAM_BSS_ATTR static ls_inspect_tracker_t s_inspect;
static bool s_inspect_initialized;
static void inspect_init_locked()
{
    if (!s_inspect_initialized) { ls_inspect_init(&s_inspect); s_inspect_initialized = true; }
}
static bool s_inspect_queued, s_inspect_packet_busy;
static mesh::Packet *s_inspect_tx_packet;
static uint8_t s_inspect_route[72], s_inspect_count, s_inspect_width;
static bool s_inspect_route_known;
static uint32_t inspect_ms() { return (uint32_t)(esp_timer_get_time() / 1000); }
EXT_RAM_BSS_ATTR static struct { char id[17]; uint8_t path[72], count, width; } s_inspect_routes[LS_MESH_MAX_PEERS];
/* Peers allowed to read this node's telemetry: empty, so nobody, until the
   user adds one. Guarded by s_inspect_lock; stored in NVS. */
MESH_TABLE static ls_inspect_allow_t s_telem_allow;
/* The typed login password, held only until the login is built. */
static char s_login_pw[LS_INSPECT_PASSWORD_MAX + 1];

static void inspect_route_save(const char *id, const uint8_t *path, uint8_t encoded, bool reverse)
{
    unsigned count = encoded & 63, width = (encoded >> 6) + 1;
    if (count > 24 || width > 3 || count * width > MAX_PATH_SIZE) return;
    portENTER_CRITICAL(&s_inspect_lock);
    int slot = -1;
    for (int i = 0; i < LS_MESH_MAX_PEERS; i++) {
        if (!strcmp(s_inspect_routes[i].id, id)) { slot = i; break; }
        if (slot < 0 && !s_inspect_routes[i].id[0]) slot = i;
    }
    if (slot < 0) slot = id[0] % LS_MESH_MAX_PEERS;
    if (slot >= 0) {
        auto &r = s_inspect_routes[slot];
        memcpy(r.id, id, 17); r.count = count; r.width = width;
        for (unsigned i = 0; i < count; i++)
            memcpy(r.path + i * width, path + (reverse ? count - i - 1 : i) * width, width);
    }
    portEXIT_CRITICAL(&s_inspect_lock);
}

typedef struct {
    ls_tshare_t s;
    ls_tshare_log_t log;
    uint8_t buf[256], mc[256];
    int mc_len;
    float mc_rssi, mc_snr;
    uint32_t hop_n, hop_max_us;
    uint64_t hop_sum_us;
    int64_t retry_us;
    uint8_t detect;
    char preset[12];
} share_box_t;
static share_box_t *s_share;
static volatile int s_share_req = -1;
#define SHARE_REQ_CLEAR 9

static bool share_on() { return s_share && s_share->s.mode != LS_TSHARE_OFF; }

static bool share_mt_cfg(const share_box_t *b, ls_lora_cfg_t *c)
{
    *c = s_mesh_lora_cfg;
    return ls_tshare_mt_preset(b->preset, c);
}

static bool share_is_mc(const ls_lora_cfg_t *c)
{
    const ls_lora_cfg_t &m = s_mesh_lora_cfg;
    return c && c->freq_hz == m.freq_hz && c->sf == m.sf && c->bw_hz == m.bw_hz && c->sync_word == m.sync_word &&
           c->preamble == m.preamble;
}

static bool share_plan(share_box_t *b)
{
    ls_lora_cfg_t mt;
    if (!share_mt_cfg(b, &mt)) return false;
    const uint32_t hop = b->hop_n ? (uint32_t)(b->hop_sum_us / b->hop_n) : 0;
    ls_tshare_plan(&s_mesh_lora_cfg, &mt, hop > LS_TSHARE_HOP_US ? hop : LS_TSHARE_HOP_US, b->detect, &b->s.plan);
    return true;
}

static bool share_go(share_box_t *b, uint8_t slot)
{
    ls_lora_cfg_t c = s_mesh_lora_cfg;
    if (slot == LS_TSHARE_MT && !share_mt_cfg(b, &c)) return false;
    const ls_radio_lora_t *L = ML();
    const int64_t t0 = esp_timer_get_time();
    esp_err_t e = L->rx_hop ? L->rx_hop(&c) : ESP_ERR_NOT_SUPPORTED;
    if (e != ESP_OK) {
        e = L->configure(&c);
        if (e == ESP_OK) e = L->receive();
    }
    const uint32_t us = (uint32_t)(esp_timer_get_time() - t0);
    b->hop_n++;
    b->hop_sum_us += us;
    if (us > b->hop_max_us) b->hop_max_us = us;
    if (b->hop_n == 64 && b->s.mode == LS_TSHARE_ON) (void)share_plan(b);
    return e == ESP_OK;
}

static bool share_to_mc()
{
    share_box_t *b = s_share;
    if (share_is_mc(ML()->cfg())) return true;
    if (!share_go(b, LS_TSHARE_MC)) return false;
    ls_tshare_at(&b->s, LS_TSHARE_MC, esp_timer_get_time());
    return true;
}

static void share_note(uint8_t net, const uint8_t *p, int n, float rssi, float snr)
{
    share_box_t *b = s_share;
    if (!b) return;
    ls_tshare_rec_t r = {};
    r.net = net;
    if (net == LS_TSHARE_MT) {
        ls_tshare_mt_hdr_t h;
        if (!ls_tshare_mt_header(p, n, &h)) return;
        r.from = h.from;
        r.id = h.id;
        ls_node_t node;
        ls_node_init(&node, LS_NODE_NET_MESHTASTIC, h.from);
        node.rssi_tenths = tenths(rssi);
        node.snr_tenths = tenths(snr);
        node.hops = (uint8_t)(h.hop_start >= h.hop_limit ? h.hop_start - h.hop_limit : 0);
        node.src = LS_NODE_SRC_MESH;
        ls_nodes_heard(&node);
    } else if (!ls_tshare_mc_frame(p, n, &r.from, &r.id, NULL)) {
        return;
    }
    ls_tshare_log_add(&b->log, &r);
}

static uint32_t mesh_airtime_ms(int len)
{
    return share_on() ? (ls_tshare_toa_us(&s_mesh_lora_cfg, len) + 999u) / 1000u : ML()->airtime_ms(len);
}

class LsRadio : public mesh::Radio {
public:
    int recvRaw(uint8_t *bytes, int sz) override
    {
        if (share_on()) {
            share_box_t *b = s_share;
            const int k = b->mc_len < sz ? b->mc_len : sz;
            if (k <= 0) return 0;
            b->mc_len = 0;
            memcpy(bytes, b->mc, (size_t)k);
            _rssi = b->mc_rssi;
            _snr = b->mc_snr;
            _rx++;
            note_event(LS_MESH_EV_RX, NULL, _rssi, _snr, (uint16_t)k);
            share_note(LS_TSHARE_MC, bytes, k, _rssi, _snr);
            return k;
        }
        const int64_t now = esp_timer_get_time();
        const ls_lora_cfg_t *cfg = ML()->cfg();
        const uint32_t ms = cfg ? ls_mesh_poll_ms(cfg->sf, cfg->bw_hz, cfg->preamble) : 1;
        if (ms != _poll_ms) { _poll_ms = ms; _poll_due = 0; }
        if (now < _poll_due) return 0;
        _poll_due = now + (int64_t)ms * 1000;
        float rssi = 0, snr = 0;
        int n = mesh_poll(bytes, (size_t)sz, &rssi, &snr);
        if (n > 0) {
            _rssi = rssi; _snr = snr; _rx++;
            note_event(LS_MESH_EV_RX, NULL, rssi, snr, (uint16_t)n);
            share_note(LS_TSHARE_MC, bytes, n, rssi, snr);
            return n;
        }
        if (n < 0) { _bad++; note_event(LS_MESH_EV_ERR, NULL, 0, 0, 0); }
        return 0;
    }

    uint32_t getEstAirtimeFor(int len_bytes) override
    {
        return mesh_airtime_ms(len_bytes);
    }

    /* Upstream's scoring: a stronger, cleaner packet is worth relaying
       sooner. Kept identical to RadioLibWrappers so this node behaves the
       same as every other MeshCore node on the air. */
    float packetScore(float snr, int packet_len) override
    {
        uint32_t t = mesh_airtime_ms(packet_len);
        return (snr + 20.0f) / (float)(t == 0 ? 1 : t);
    }

    bool startSendRaw(const uint8_t *bytes, int len) override
    {
        if (!_tx_enabled || radio_away()) return false;
        if (share_on() && !share_to_mc()) return false;
        bool probe = false;
        if (s_inspect_tx_packet && len >= 2) {
            int path_offset = ((bytes[0] & PH_ROUTE_MASK) == ROUTE_TYPE_TRANSPORT_FLOOD ||
                (bytes[0] & PH_ROUTE_MASK) == ROUTE_TYPE_TRANSPORT_DIRECT) ? 5 : 1;
            if (path_offset < len) {
                int payload_offset = path_offset + 1 + (bytes[path_offset] & 63) * ((bytes[path_offset] >> 6) + 1);
                probe = payload_offset + s_inspect_tx_packet->payload_len == len &&
                    ((bytes[0] >> PH_TYPE_SHIFT) & PH_TYPE_MASK) == s_inspect_tx_packet->getPayloadType() &&
                    !memcmp(bytes + payload_offset, s_inspect_tx_packet->payload, s_inspect_tx_packet->payload_len);
            }
        }
        if (probe) {
            portENTER_CRITICAL(&s_inspect_lock);
            ls_inspect_tick(&s_inspect, inspect_ms());
            bool waiting = s_inspect.result.state == LS_INSPECT_WAITING;
            portEXIT_CRITICAL(&s_inspect_lock);
            if (!waiting) return false;
        }
        /* Dispatcher applies its airtime budget; ls_lora_send applies the antenna gate. */
        if (ML()->send(bytes, (size_t)len) != ESP_OK) return false;
        if (probe) {
            portENTER_CRITICAL(&s_inspect_lock);
            ls_inspect_transmitted(&s_inspect, inspect_ms());
            portEXIT_CRITICAL(&s_inspect_lock);
        }
        s_on_air = true;
        delivery_state(s_outbound_packet, LS_MSG_SENDING);
        _tx++;
        note_event(LS_MESH_EV_TX, NULL, 0, 0, (uint16_t)len);
        return true;
    }

    bool isSendComplete() override { return ML()->send_done(); }
    void onSendFinished() override { s_on_air = false; mesh_receive(); _poll_due = 0; }

    uint32_t pollWaitMs() const {
        const int64_t left = _poll_due - esp_timer_get_time();
        return left > 1000 ? (uint32_t)(left / 1000) : 1;
    }
    void pollNow() { _poll_due = 0; }

    bool isInRecvMode() const override { return ML()->is_receiving(); }
    bool isReceiving() override { return share_on() && ls_tshare_holding(&s_share->s); }

    float getLastRSSI() const override { return _rssi; }
    float getLastSNR()  const override { return _snr; }

    int getNoiseFloor() const override
    {
        float dbm = 0;
        if (ML()->rssi_inst(&dbm) != ESP_OK) return 0;
        return (int)dbm;
    }

    void setTxEnabled(bool on) { _tx_enabled = on; }
    bool txEnabled() const     { return _tx_enabled; }

    uint32_t rx() const { return _rx; }
    uint32_t bad() const { return _bad; }
    uint32_t tx() const { return _tx; }

private:
    int64_t _poll_due = 0;
    uint32_t _poll_ms = 0;
    float _rssi = 0, _snr = 0;
    /* Off until armed. A stack that starts advertising the instant it boots
       is a stack that transmits without anyone having said so. */
    bool  _tx_enabled = false;
    uint32_t _rx = 0, _bad = 0, _tx = 0;
};

static LsRadio *s_radio;

static void share_fetch(share_box_t *b)
{
    float rssi = 0, snr = 0;
    const int n = mesh_poll(b->buf, sizeof(b->buf) - 1, &rssi, &snr);
    ls_tshare_got(&b->s, n);
    if (n == 0) (void)ML()->receive();
    if (n <= 0) return;
    if (b->s.slot == LS_TSHARE_MT) {
        share_note(LS_TSHARE_MT, b->buf, n, rssi, snr);
        return;
    }
    memcpy(b->mc, b->buf, (size_t)n);
    b->mc_len = n;
    b->mc_rssi = rssi;
    b->mc_snr = snr;
    s_radio->pollNow();
}

static void share_apply(share_box_t *b, int64_t now)
{
    const int req = s_share_req;
    if (req < 0) return;
    s_share_req = -1;
    if (req == SHARE_REQ_CLEAR) {
        memset(&b->log, 0, sizeof(b->log));
        b->hop_n = b->hop_max_us = 0;
        b->hop_sum_us = 0;
        ls_tshare_begin(&b->s, b->s.mode, b->s.slot, now);
        return;
    }
    const bool was = b->s.mode != LS_TSHARE_OFF;
    if (req == LS_TSHARE_OFF) {
        ls_tshare_begin(&b->s, LS_TSHARE_OFF, LS_TSHARE_MC, now);
        if (was && ML()->configure(&s_mesh_lora_cfg) == ESP_OK) (void)mesh_receive();
        return;
    }
    if (!share_plan(b)) return;
    ls_tshare_begin(&b->s, (uint8_t)req, LS_TSHARE_MC, now);
    if (!share_go(b, LS_TSHARE_MC)) b->s.hop_fail++;
}

static void share_service()
{
    share_box_t *b = s_share;
    if (!b) return;
    const int64_t now = esp_timer_get_time();
    share_apply(b, now);
    if (b->s.mode == LS_TSHARE_OFF || s_on_air) return;
    const ls_radio_lora_t *L = ML();
    const int f = L->rx_peek ? L->rx_peek() : -1;
    if (f < 0) {
        if (now >= b->retry_us && !L->is_transmitting()) {
            b->retry_us = now + 50000;
            (void)share_go(b, b->s.slot);
        }
        return;
    }
    const ls_tshare_act_t a = ls_tshare_step(&b->s, now, f);
    if (a == LS_TSHARE_FETCH) share_fetch(b);
    else if (a == LS_TSHARE_HOP) {
        const bool ok = share_go(b, ls_tshare_target(&b->s));
        ls_tshare_hopped(&b->s, esp_timer_get_time(), ok);
    }
}

static LsRng *s_rng;

/* ---- the node ---------------------------------------------------------- */

class LsMesh : public mesh::Mesh {
public:
    LsMesh(LsRadio &radio, LsMillis &ms, LsRng &rng, LsRtcClock &rtc,
           mesh::PacketManager &mgr, mesh::MeshTables &tables)
        : mesh::Mesh(radio, ms, rng, rtc, mgr, tables) {}

    float getAirtimeBudgetFactor() const override
    {
        return LS_TX_UNLOCKED ? 0.0f : mesh::Dispatcher::getAirtimeBudgetFactor();
    }

    void onAdvertRecv(mesh::Packet *packet, const mesh::Identity &id,
                      uint32_t timestamp, const uint8_t *app_data,
                      size_t app_data_len) override
    {
        char hex[17];
        id_hex(hex, id.pub_key);
        /* Read what they call themselves. Without this every peer is
           eight hex characters and a repeater is indistinguishable from a
           handset - which is most of what you want to know about a mesh. */
        AdvertDataParser adv(app_data, (uint8_t)app_data_len);
        /* Reached only after Mesh.cpp:268 verified the signature, so this is
           a peer that proved it holds the private key - not merely a frame
           that arrived. Worth being precise about: the peer table is what the
           interface shows as "who is out there". */
        /* mesh::Packet carries SNR but not RSSI - upstream only stores the
           one. The radio's last reading is the right substitute here because
           this is called from the same loop that just received the frame. */
        float snr  = packet ? packet->getSNR() : 0.0f;
        float rssi = s_radio ? s_radio->getLastRSSI() : 0.0f;
        note_peer(id, hex, &adv, rssi, snr);
#ifdef ESP_PLATFORM
        if (adv.isValid() && adv.hasLatLon() && adv.getLat()>=-90000000 && adv.getLat()<=90000000 &&
            adv.getLon()>=-180000000 && adv.getLon()<=180000000) {
            lap_observation_t r = {};
            r.size=sizeof(r); r.version=1; r.source=LAP_OBS_MC; r.metric=LAP_OBS_FIX;
            r.reporter=ls_node_id_from_hex(hex); r.seq=timestamp;
            r.flags=LAP_OBS_LOCATED|LAP_OBS_UNVERIFIED;
            r.lat_e7=adv.getLat()*10; r.lon_e7=adv.getLon()*10;
            snprintf(r.name,sizeof(r.name),"%.11s",adv.hasName()?adv.getName():hex);
            ls_obs_put(&r,(uint32_t)(esp_timer_get_time()/1000));
        }
#endif
        nodes_feed(peer_index(hex), true, packet ? (packet->isRouteFlood() ? packet->getPathHashCount() : 0) : -1);
        if (packet && packet->isRouteFlood())
            inspect_route_save(hex, packet->path, packet->path_len, true);
        note_event(LS_MESH_EV_ADVERT, hex, rssi, snr, 0);
        ESP_LOGI(TAG, "advert from %s%s%s t=%lu", hex,
                 adv.isValid() && adv.hasName() ? " " : "",
                 adv.isValid() && adv.hasName() ? adv.getName() : "",
                 (unsigned long)timestamp);
        _adverts++;
    }

    /* Every received packet passes here on its way into the mesh.
       Checking for our own echo BEFORE chaining matters: Mesh::onRecvPacket
       drops anything already in the hasSeen table, and our own flood is
       exactly the thing that will be in it. */

    bool allowPacketForward(const mesh::Packet *packet) override
    {
        (void)packet;
        return s_radio_cfg.repeat && ls_mesh_tx_enabled();
    }

    mesh::DispatcherAction onRecvPacket(mesh::Packet *pkt) override
    {
        if (pkt && pkt->getPayloadType() == PAYLOAD_TYPE_TRACE) {
            if (pkt->payload_len < 9 || pkt->path_len > LS_INSPECT_HOPS) return ACTION_RELEASE;
            unsigned width = 1u << (pkt->payload[8] & 3);
            unsigned bytes = pkt->payload_len - 9;
            if (!bytes || bytes % width || bytes / width > LS_INSPECT_HOPS ||
                pkt->path_len > bytes / width) return ACTION_RELEASE;
        }
        check_own_echo(pkt);
#if defined(ESP_PLATFORM) && LS_HAS_CARTOCORE
        if(pkt && s_radio) {
            const unsigned band=s_mesh_lora_cfg.freq_hz/100000;
            const unsigned via=pkt->getPathHashCount()!=0;
            ls_geo_feed(GEO_SERIES(via?GEO_RELAY:GEO_MESH,0,band),0,0,s_radio->getLastRSSI(),GEO_LISTENER);
            ls_geo_feed(GEO_SERIES(GEO_SNR,via,band),0,0,pkt->getSNR(),GEO_LISTENER);
        }
#endif
        /* Say what arrived, before the stack decides what to do with
           it. A frame that passes CRC and then vanishes is the hardest thing
           to diagnose from the outside - "rx=3, peers=0" says something was
           heard and nothing was understood, and does not say which of the
           several possible reasons it was. Payload type and length answer
           most of it in one line. */
        if (pkt) {
            /* For an advert the payload STARTS with the sender's
               public key, so four bytes of it says whose advert this is.
               Without that, "type=4 len=106" is indistinguishable between
               a peer announcing itself and our own advert being relayed
               back at us - and the two want completely different actions. */
            char who[12] = "";
            if (pkt->getPayloadType() == PAYLOAD_TYPE_ADVERT && pkt->payload_len >= 4)
                snprintf(who, sizeof(who), " from %02X%02X%02X%02X",
                         pkt->payload[0], pkt->payload[1],
                         pkt->payload[2], pkt->payload[3]);
            ESP_LOGI(TAG, "rx type=%u len=%u path=%u route=%s%s",
                     (unsigned)pkt->getPayloadType(),
                     (unsigned)pkt->payload_len,
                     (unsigned)pkt->getPathHashCount(),
                     pkt->isRouteFlood() ? "flood" : "direct", who);
        }
        return mesh::Mesh::onRecvPacket(pkt);
    }

    /* Which of our known peers could this packet be addressed to.
       The hash is a prefix of the destination's public key, so more than one
       peer can match and upstream expects every one of them - it tries each
       secret in turn. */
    int searchPeersByHash(const uint8_t *hash) override
    {
        s_match_n = 0;
        for (int i = 0; i < s_peer_count && s_match_n < PEER_MATCH_MAX; i++) {
            mesh::Identity id(s_peers[i].pub_key);
            if (id.isHashMatch(hash)) s_match[s_match_n++] = i;
        }
        return s_match_n;
    }

    /* The ed25519 key exchange. Nothing is stored: the secret is
       derived from our private key and their public key each time it is
       wanted, so there is no shared-secret cache to go stale when a peer
       rotates its identity. */
    void getPeerSharedSecret(uint8_t *dest_secret, int peer_idx) override
    {
        if (peer_idx < 0 || peer_idx >= s_match_n) return;
        self_id.calcSharedSecret(dest_secret, s_peers[s_match[peer_idx]].pub_key);
    }

    /* TELEM and STATUS requests from peers the user allowed. Anyone else
       gets silence, as does everyone while transmit is disarmed. */
    void answer_request(mesh::Packet *packet, int pi, const uint8_t *secret,
                        const uint8_t *data, size_t len)
    {
        if (!ls_mesh_tx_enabled() || radio_away() || ML()->fsk_active()) return;
        ls_inspect_self_t me = {};
        me.percent = -1;
        ls_gauge_t g;
        if (ls_gauge_get(&g) && g.millivolts) { me.millivolts = g.millivolts; me.percent = (int8_t)g.percent; }
        me.uptime_s = (uint32_t)(esp_timer_get_time() / 1000000);
        me.rx_packets = s_radio->rx(); me.tx_packets = s_radio->tx();
        me.airtime_s = (uint32_t)(getTotalAirTime() / 1000);
        me.noise_dbm = (int16_t)s_radio->getNoiseFloor();
        /* Position only when the user chose to share it in adverts. */
        if (s_radio_cfg.share_loc == 1) {
            ls_gps_state_t gs;
            ls_gps_get(&gs);
            if (gs.fix) { me.has_loc = true; me.lat_e6 = (int32_t)(gs.lat_deg * 1e6); me.lon_e6 = (int32_t)(gs.lon_deg * 1e6); }
        } else if (s_radio_cfg.share_loc == 2) {
            me.has_loc = true; me.lat_e6 = s_radio_cfg.lat_e6; me.lon_e6 = s_radio_cfg.lon_e6;
        }
        touch_peer(pi, s_radio->getLastRSSI(), packet->getSNR());
        uint8_t reply[96];
        portENTER_CRITICAL(&s_inspect_lock);
        size_t n = ls_inspect_answer(&s_telem_allow, inspect_ms(), s_peers[pi].id, data, len, &me,
            s_radio->getLastRSSI(), packet->getSNR(), reply, sizeof(reply));
        portEXIT_CRITICAL(&s_inspect_lock);
        if (!n) return;
        mesh::Identity dest(s_peers[pi].pub_key);
        mesh::Packet *out;
        if (packet->isRouteFlood()) {
            /* The path back rides with the answer, as a repeater does it. */
            out = createPathReturn(dest, secret, packet->path, packet->path_len,
                PAYLOAD_TYPE_RESPONSE, reply, n);
            if (out) sendFlood(out, 500, packet->getPathHashSize());
        } else {
            out = createDatagram(PAYLOAD_TYPE_RESPONSE, dest, secret, reply, n);
            if (out) sendFlood(out, 500);
        }
        ESP_LOGI(TAG, "answered %s request from %s", data[4] == 1 ? "status" : "telemetry", s_peers[pi].id);
    }

    void onPeerDataRecv(mesh::Packet *packet, uint8_t type, int sender_idx,
                        const uint8_t *secret, uint8_t *data, size_t len) override
    {
        if (type == PAYLOAD_TYPE_REQ && sender_idx >= 0 && sender_idx < s_match_n) {
            answer_request(packet, s_match[sender_idx], secret, data, len);
            return;
        }
        if (type == PAYLOAD_TYPE_RESPONSE && sender_idx >= 0 && sender_idx < s_match_n) {
            portENTER_CRITICAL(&s_inspect_lock);
            ls_inspect_telemetry(&s_inspect, inspect_ms(), s_peers[s_match[sender_idx]].id,
                data, len, s_radio->getLastRSSI(), packet->getSNR());
            portEXIT_CRITICAL(&s_inspect_lock);
            return;
        }
        if (type != PAYLOAD_TYPE_TXT_MSG) return;
        if (len < 5) return;
        if ((data[4] >> 2) != 0) return;          /* not plain text */
        if (sender_idx < 0 || sender_idx >= s_match_n) return;

        const int pi = s_match[sender_idx];

        /* They just transmitted to us. That is the freshest evidence
           this table will ever get about that peer, and until now it was
           thrown away in favour of an advert from minutes ago. */
        touch_peer(pi, s_radio ? s_radio->getLastRSSI() : 0.0f,
                   packet ? packet->getSNR() : 0.0f);

        /* Terminated at the decrypted length, as BaseChatMesh does: a text
           that fills the last cipher block has no zero padding after it,
           and the ACK hash below would run on into the rest of the buffer.
           Mesh.cpp decrypts into MAX_PACKET_PAYLOAD and len is always
           shorter, so data[len] is inside it. */
        data[len] = 0;

        char text[LS_MESH_MSG_LEN];
        size_t n = len - 5;
        if (n >= sizeof(text)) n = sizeof(text) - 1;
        memcpy(text, &data[5], n);
        text[n] = 0;

        const int slot = note_msg(text, false, 0, s_peers[pi].id);
        snprintf(s_msgs[slot].sender, sizeof(s_msgs[slot].sender), "%s",
                 s_peers[pi].name[0] ? s_peers[pi].name : s_peers[pi].id);
        publish_message(s_msgs[slot]);

        /* Acknowledge it, exactly as BaseChatMesh.cpp:229 does:
           four bytes of sha256 over the payload and the SENDER's public key,
           then the attempt byte, then one random byte so two acks for
           identical messages do not dedupe against each other. */
        const int text_len = (int)strlen((char *)&data[5]);
        uint8_t ack_hash[6];
        mesh::Utils::sha256(ack_hash, 4, data, 5 + text_len,
                            s_peers[pi].pub_key, PUB_KEY_SIZE);
        ack_hash[4] = data[5 + text_len + 1];
        /* Mesh::_rng is private; our own RNG instance is the same object
           the stack was constructed with, so this is the same source. */
        if (s_rng) s_rng->random(&ack_hash[5], 1);

        mesh::Packet *ack = createAck(ack_hash, 6);
        if (ack) sendFlood(ack);
        ESP_LOGI(TAG, "dm from %s: %s", s_peers[pi].id, text);
    }

    /* The far end answered. This is the only place a message becomes
       ACKED, and it means the recipient itself replied - not that somebody
       relayed it. */
    void onAckRecv(mesh::Packet *packet, uint32_t ack_crc) override
    {
        for (int i = 0; i < ACK_TRACK; i++) {
            if (!s_ack[i].used || s_ack[i].expect != ack_crc) continue;
            const int slot = s_ack[i].slot;
            if (slot >= 0 && slot < LS_MESH_MAX_MSGS && s_msgs[slot].mine) {
                s_msgs[slot].state = LS_MSG_ACKED;
                s_msg_seq++;
            }
            /* An ack is the strongest proof of life there is. */

            if (slot >= 0 && slot < LS_MESH_MAX_MSGS) {
                const int pi = peer_index(s_msgs[slot].peer);
                if (pi >= 0)
                    touch_peer(pi, s_radio ? s_radio->getLastRSSI() : 0.0f,
                               packet ? packet->getSNR() : 0.0f);
            }

            s_ack[i].used = false;
            packet->markDoNotRetransmit();   /* it was for us */
            ESP_LOGI(TAG, "ack received");
            return;
        }
    }

    /* Current companions return a flood DM's ACK inside an authenticated
     * path-return packet. Ignoring this made delivered reports look unacked. */
    bool onPeerPathRecv(mesh::Packet *packet,int sender_idx,const uint8_t *secret,
                        uint8_t *path,uint8_t path_len,uint8_t extra_type,
                        uint8_t *extra,uint8_t extra_len) override
    {
        (void)secret;
        if (sender_idx >= 0 && sender_idx < s_match_n) {
            const char *id = s_peers[s_match[sender_idx]].id;
            inspect_route_save(id, path, path_len, false);
            if (extra_type == PAYLOAD_TYPE_RESPONSE) {
                portENTER_CRITICAL(&s_inspect_lock);
                ls_inspect_telemetry(&s_inspect, inspect_ms(), id, extra, extra_len,
                    s_radio->getLastRSSI(), packet->getSNR());
                portEXIT_CRITICAL(&s_inspect_lock);
                return false;
            }
        }
        if(sender_idx<0 || sender_idx>=s_match_n || extra_type!=PAYLOAD_TYPE_ACK || extra_len<4)return false;
        uint32_t ack;memcpy(&ack,extra,4);
        const char *sender=s_peers[s_match[sender_idx]].id;
        for(int i=0;i<ACK_TRACK;i++) {
            const int slot=s_ack[i].slot;
            if(s_ack[i].used && s_ack[i].expect==ack && slot>=0 && slot<LS_MESH_MAX_MSGS &&
               s_msgs[slot].mine && !strcasecmp(s_msgs[slot].peer,sender)) {
                onAckRecv(packet,ack);break;
            }
        }
        return false; /* No route cache here; subsequent DMs still use flood. */
    }

    void onTraceRecv(mesh::Packet *packet, uint32_t tag, uint32_t auth,
                     uint8_t flags, const uint8_t *snrs, const uint8_t *hashes,
                     uint8_t bytes) override
    {
        if (auth != 0) return;
        portENTER_CRITICAL(&s_inspect_lock);
        ls_inspect_trace(&s_inspect, inspect_ms(), tag, flags, hashes, bytes,
            (const int8_t *)snrs, packet->path_len, s_radio->getLastRSSI(), packet->getSNR());
        portEXIT_CRITICAL(&s_inspect_lock);
    }

    void logTx(mesh::Packet *p, int len) override { delivery_state(p, LS_MSG_SENT); inspect_packet_done(p, false); }
    void logTxFail(mesh::Packet *p, int len) override { delivery_state(p, LS_MSG_FAILED); inspect_packet_done(p, true); }
    mesh::Packet *inspect_packet = nullptr;
    void inspect_packet_done(mesh::Packet *p, bool failed)
    {
        if (p != inspect_packet) return;
        inspect_packet = nullptr; s_inspect_tx_packet = nullptr;
        portENTER_CRITICAL(&s_inspect_lock);
        s_inspect_packet_busy = false;
        if (!failed) s_inspect.last_ms = inspect_ms();
        if (failed) ls_inspect_finish(&s_inspect, inspect_ms(), LS_INSPECT_REFUSED);
        portEXIT_CRITICAL(&s_inspect_lock);
    }
    void inspect_cancel()
    {
        if (!inspect_packet) return;
        for (int i = 0; i < _mgr->getOutboundTotal(); i++) {
            if (_mgr->getOutboundByIdx(i) == inspect_packet) {
                auto p = _mgr->removeOutboundByIdx(i);
                inspect_packet_done(p, false);
                releasePacket(p);
                return;
            }
        }
    }

    /* Tell the stack we hold the public channel. Upstream's Mesh
       calls this with the channel hash off the wire; returning our channel
       when it matches is the whole of what "being on a channel" means. */
    int searchChannelsByHash(const uint8_t *hash, mesh::GroupChannel channels[],
                             int max_matches) override
    {
        if (max_matches < 1) return 0;
        int n = 0;
        for (int i = 0; i < LS_MESH_MAX_CHANNELS && n < max_matches; i++) {
            if (!s_chan_ready[i]) continue;
            if (memcmp(hash, s_chan[i].hash, PATH_HASH_SIZE) != 0) continue;
            channels[n++] = s_chan[i];
        }
        return n;
    }

    /* Group text, parsed exactly as BaseChatMesh.cpp:367 does:
         data[0..3] timestamp, data[4] text type, data[5..] "name: message".
       The length checks are upstream's, kept because a short or unsupported
       frame here is attacker-controlled input, not a programming error. */
    void onGroupDataRecv(mesh::Packet *packet, uint8_t type,
                         const mesh::GroupChannel &channel,
                         uint8_t *data, size_t len) override
    {
        (void)packet;
        if (type != PAYLOAD_TYPE_GRP_TXT) return;
        if (len < 5) return;
        if ((data[4] >> 2) != 0) return;     /* not a plain text type */

        char text[LS_MESH_MSG_LEN];
        size_t n = len - 5;
        if (n >= sizeof(text)) n = sizeof(text) - 1;
        memcpy(text, &data[5], n);
        text[n] = 0;
        /* The payload may be zero-padded by the block cipher; trim so the
           feed does not carry invisible trailing rubbish. */
        for (size_t i = 0; i < n; i++) if (!text[i]) { break; }
        /* Which of our slots it came on, so the screen can mark a private
           channel's message and answer on that channel. */
        uint8_t chan = 0;
        for (int i = 0; i < LS_MESH_MAX_CHANNELS; i++)
            if (s_chan_ready[i] &&
                !memcmp(channel.secret, s_chan[i].secret, sizeof(channel.secret))) {
                chan = (uint8_t)i;
                break;
            }
        const int slot = note_msg(text, false, chan, NULL);
        publish_message(s_msgs[slot]);
        ESP_LOGI(TAG, "msg: %s", text);
    }

    void logRxRaw(float snr, float rssi, const uint8_t raw[], int len) override
    {
        (void)raw;
        ESP_LOGD(TAG, "raw %d bytes rssi=%.1f snr=%.1f", len, rssi, snr);
    }

    uint32_t adverts() const { return _adverts; }

private:
    uint32_t _adverts = 0;
};

/* ---- module state ------------------------------------------------------ */

#define MESH_POOL 12

#define MESH_TASK_STACK 8192
/* This permanent polling stack does not need DMA capability.  Keep it in
 * internal RTC RAM so Wi-Fi, USB and their endpoint descriptors retain the
 * contiguous ordinary DRAM they require during a full-feature boot. */
static RTC_NOINIT_ATTR StackType_t s_mesh_stack[MESH_TASK_STACK / sizeof(StackType_t)]
    __attribute__((aligned(16)));
static StaticTask_t s_mesh_tcb;

static LsMillis   *s_ms;
static LsRtcClock *s_rtc;
static LsBoard    *s_board;
/* The mesh objects are plain RAM with no DMA and no ISR users, so they live in
   external RAM: the pool, tables and queues together were ~7 KB of the boot
   heap that audio, RTL and the health mutex then could not get. */
template <class T, class... A> static T *psram_new(A &&...a)
{
    void *m = heap_caps_malloc(sizeof(T), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!m) m = heap_caps_malloc(sizeof(T), MALLOC_CAP_8BIT);
    return m ? new (m) T(static_cast<A &&>(a)...) : nullptr;
}

/* StaticPoolPacketManager's behaviour with its storage in one external-RAM
   block (upstream's `new` per packet and per queue column lands in internal). */
class LsPoolManager : public mesh::PacketManager {
    struct Q { mesh::Packet **pkt; uint8_t *pri; uint32_t *when; int size, num; };
    Q _unused, _send, _rx;
    uint8_t *_storage = nullptr;

    static void qinit(Q &q, uint8_t *&blk, int n)
    {
        q.pkt  = reinterpret_cast<mesh::Packet **>(blk); blk += sizeof(mesh::Packet *) * n;
        q.when = reinterpret_cast<uint32_t *>(blk);      blk += sizeof(uint32_t) * n;
        q.pri  = blk;                                    blk += (n + 7) & ~7;
        q.size = n; q.num = 0;
    }
    static bool qadd(Q &q, mesh::Packet *p, uint8_t pri, uint32_t when)
    {
        if (q.num == q.size) return false;
        q.pkt[q.num] = p; q.pri[q.num] = pri; q.when[q.num] = when; q.num++;
        return true;
    }
    static mesh::Packet *qremove(Q &q, int i)
    {
        if (i < 0 || i >= q.num) return nullptr;
        mesh::Packet *p = q.pkt[i];
        q.num--;
        for (; i < q.num; i++) { q.pkt[i] = q.pkt[i + 1]; q.pri[i] = q.pri[i + 1]; q.when[i] = q.when[i + 1]; }
        return p;
    }
    static mesh::Packet *qget(Q &q, uint32_t now)
    {
        uint8_t best = 0xFF; int idx = -1;
        for (int j = 0; j < q.num; j++) {
            if ((int32_t)(q.when[j] - now) > 0) continue;
            if (q.pri[j] < best) { best = q.pri[j]; idx = j; }
        }
        return idx < 0 ? nullptr : qremove(q, idx);
    }
    static int qbefore(const Q &q, uint32_t now)
    {
        if (now == 0xFFFFFFFF) return q.num;
        int n = 0;
        for (int j = 0; j < q.num; j++) if ((int32_t)(q.when[j] - now) <= 0) n++;
        return n;
    }

public:
    bool ok = false;
    explicit LsPoolManager(int pool)
    {
        const size_t qbytes = (sizeof(mesh::Packet *) + sizeof(uint32_t)) * (size_t)pool + (((size_t)pool + 7) & ~(size_t)7);
        uint8_t *blk = static_cast<uint8_t *>(heap_caps_malloc(
            qbytes * 3 + 16 + sizeof(mesh::Packet) * (size_t)pool, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (!blk) return;
        _storage = blk;
        qinit(_unused, blk, pool); qinit(_send, blk, pool); qinit(_rx, blk, pool);
        mesh::Packet *pk = reinterpret_cast<mesh::Packet *>(((uintptr_t)blk + 7) & ~(uintptr_t)7);
        for (int i = 0; i < pool; i++) qadd(_unused, new (&pk[i]) mesh::Packet(), 0, 0);
        ok = true;
    }
    ~LsPoolManager() { heap_caps_free(_storage); }
    void drain() {
        while (_send.num) free(qremove(_send, 0));
        while (_rx.num) free(qremove(_rx, 0));
    }
    mesh::Packet *allocNew() override { return qremove(_unused, 0); }
    void free(mesh::Packet *p) override { delivery_free(p); qadd(_unused, p, 0, 0); }
    void queueOutbound(mesh::Packet *p, uint8_t pri, uint32_t at) override
    { if (!qadd(_send, p, pri, at)) free(p); }
    mesh::Packet *getNextOutbound(uint32_t now) override { return s_outbound_packet = qget(_send, now); }
    /* A send refused is a packet lost, so they wait for the board's radio. */
    int getOutboundCount(uint32_t now) const override { return s_ears ? 0 : qbefore(_send, now); }
    int getOutboundTotal() const override { return _send.num; }
    int getFreeCount() const override { return _unused.num; }
    bool pending() const { return _send.num || _rx.num; }
    mesh::Packet *getOutboundByIdx(int i) override { return (i >= 0 && i < _send.num) ? _send.pkt[i] : nullptr; }
    mesh::Packet *removeOutboundByIdx(int i) override { return qremove(_send, i); }
    void queueInbound(mesh::Packet *p, uint32_t at) override { if (!qadd(_rx, p, 0, at)) free(p); }
    mesh::Packet *getNextInbound(uint32_t now) override { return qget(_rx, now); }
};
static LsPoolManager *s_mgr;
static SimpleMeshTables        *s_tables;
static LsMesh     *s_mesh;

static TaskHandle_t s_task;
static bool mesh_occupant_running(void) { return s_task != nullptr; }
static void mesh_occupant_wake(void) { if (s_task) xTaskNotifyGive(s_task); }
__attribute__((constructor)) static void mesh_occupant_bind(void)
{
    ls_radio_job_bind(LS_RADIO_JOB_MESHCORE, mesh_occupant_running, mesh_occupant_wake);
}
static volatile bool s_stop;
static volatile uint32_t s_loops;
static char s_self_id[17];

template <class T> static void psram_delete(T *&p)
{
    if (p) { p->~T(); heap_caps_free(p); p = nullptr; }
}
static void mesh_objects_free()
{
    psram_delete(s_mesh); psram_delete(s_tables); psram_delete(s_mgr);
    psram_delete(s_radio); psram_delete(s_board); psram_delete(s_rng);
    psram_delete(s_rtc); psram_delete(s_ms);
}

/* Callers wait with small argument captures; only the owner touches packets.
   A call the owner has not picked up within MESH_CALL_WAIT_US is withdrawn
   and refused: the owner can sit in a radio call for as long as another
   radio holds the chip, and a UI caller waiting on it without limit froze
   the screen until the stall watchdog rebooted the board. A call the owner
   has started is always waited out, because it writes into the caller's
   stack. */
#define MESH_CALL_WAIT_US 500000
static portMUX_TYPE s_call_lock = portMUX_INITIALIZER_UNLOCKED;
static struct MeshCall {
    void (*run)(void *);
    void *arg;
    bool busy, done, started;
} s_calls[4];

static void mesh_stats_publish();
static void mesh_stats_clear();

template <class F> static int mesh_call(F fn, int refused = ESP_ERR_INVALID_STATE)
{
    if (!s_task || xTaskGetCurrentTaskHandle() == s_task) return fn();
    struct Request { F *fn; int result; } req = { &fn, 0 };
    int slot = -1;
    portENTER_CRITICAL(&s_call_lock);
    if (!s_stop) for (int i = 0; i < 4; i++) if (!s_calls[i].busy) {
        slot = i;
        s_calls[i] = { [](void *arg) {
            auto *r = static_cast<Request *>(arg); r->result = (*r->fn)();
        }, &req, true, false, false };
        break;
    }
    portEXIT_CRITICAL(&s_call_lock);
    if (slot < 0) return refused;
    xTaskNotifyGive(s_task);
    const int64_t give_up = esp_timer_get_time() + MESH_CALL_WAIT_US;
    for (;;) {
        bool withdrawn = false;
        portENTER_CRITICAL(&s_call_lock);
        const bool done = s_calls[slot].done;
        if (done) s_calls[slot].busy = false;
        else if (!s_calls[slot].started && (s_stop || esp_timer_get_time() >= give_up)) {
            s_calls[slot].busy = false;
            withdrawn = true;
        }
        portEXIT_CRITICAL(&s_call_lock);
        if (done) return req.result;
        if (withdrawn) {
            ESP_LOGW(TAG, "mesh task busy: call withdrawn");
            return refused;
        }
        vTaskDelay(pdMS_TO_TICKS(1) ? pdMS_TO_TICKS(1) : 1);
    }
}

static void mesh_calls_service()
{
    for (auto &call : s_calls) {
        portENTER_CRITICAL(&s_call_lock);
        const bool pending = call.busy && !call.done && !call.started;
        if (pending) call.started = true;
        portEXIT_CRITICAL(&s_call_lock);
        if (!pending) continue;
        call.run(call.arg);
        /* Before done: a caller that changed state reads it back at once. */
        mesh_stats_publish();
        portENTER_CRITICAL(&s_call_lock);
        call.done = true;
        portEXIT_CRITICAL(&s_call_lock);
    }
}

extern "C" void ls_mesh_inspect_get(ls_inspect_tracker_t *out)
{
    if (!out) return;
    portENTER_CRITICAL(&s_inspect_lock);
    inspect_init_locked();
    *out = s_inspect;
    portEXIT_CRITICAL(&s_inspect_lock);
}
extern "C" void ls_mesh_inspect_set_options(ls_inspect_options_t o)
{
    portENTER_CRITICAL(&s_inspect_lock);
    inspect_init_locked();
    ls_inspect_options(&s_inspect, o);
    portEXIT_CRITICAL(&s_inspect_lock);
}
static ls_inspect_state_t inspect_request(const char *id, ls_inspect_kind_t kind,
    const uint8_t *route, uint8_t count, uint8_t width, const char *password)
{
    if (s_task && xTaskGetCurrentTaskHandle() != s_task)
        return (ls_inspect_state_t)mesh_call([&]() -> int {
            return inspect_request(id, kind, route, count, width, password);
        }, LS_INSPECT_NOT_PERMITTED);
    int pi = id ? peer_index(id) : -1;
    if (pi < 0 || count > 24 || (route && (width < 1 || width > 3 || count * width > MAX_PATH_SIZE))) return LS_INSPECT_REFUSED;
    if ((kind == LS_INSPECT_TRACE || kind == LS_INSPECT_STATUS) && s_peers[pi].type != LS_MESH_ROLE_REPEATER)
        return LS_INSPECT_NOT_PERMITTED;
    /* Repeaters and rooms answer only a logged-in client. */
    const bool login_role = s_peers[pi].type == LS_MESH_ROLE_REPEATER || s_peers[pi].type == LS_MESH_ROLE_ROOM;
    if (kind == LS_INSPECT_LOGIN) {
        uint8_t probe[4 + LS_INSPECT_PASSWORD_MAX];
        if (!login_role) return LS_INSPECT_NOT_PERMITTED;
        if (!ls_inspect_login_build(probe, sizeof(probe), 0, password ? password : "")) return LS_INSPECT_REFUSED;
    }
    bool allowed = s_task && ls_mesh_tx_enabled() && !radio_away() && !ML()->fsk_active();
    portENTER_CRITICAL(&s_inspect_lock);
    inspect_init_locked();
    if (s_inspect_queued || s_inspect_packet_busy) {
        portEXIT_CRITICAL(&s_inspect_lock); return LS_INSPECT_REFUSED;
    }
    if (ls_inspect_needs_login(&s_inspect, id, kind, login_role)) {
        portEXIT_CRITICAL(&s_inspect_lock); return LS_INSPECT_NEEDS_LOGIN;
    }
    uint32_t candidate = s_inspect.result.tag + 1;
    if (!candidate) candidate = 1;
    ls_inspect_state_t state = ls_inspect_begin(&s_inspect, inspect_ms(), candidate, id, kind, allowed);
    if (state == LS_INSPECT_WAITING) {
        uint32_t tag = s_rtc ? s_rtc->getCurrentTimeUnique() : mesh_now();
        s_inspect.result.tag = tag < candidate ? candidate : tag;
        s_inspect_count = 0; s_inspect_width = 1; s_inspect_route_known = route != nullptr;
        if (route) {
            s_inspect_count = count; s_inspect_width = width;
            memcpy(s_inspect_route, route, count * width);
        } else {
            for (const auto &r : s_inspect_routes) if (!strcmp(r.id, id)) {
                s_inspect_count = r.count; s_inspect_width = r.width; s_inspect_route_known = true;
                memcpy(s_inspect_route, r.path, r.count * r.width); break;
            }
        }
        if (kind == LS_INSPECT_TRACE && s_inspect_width == 3) {
            /* TRACE encodes power-of-two hash widths, so use two-byte prefixes. */
            for (int i = 0; i < s_inspect_count; i++)
                memmove(s_inspect_route + i * 2, s_inspect_route + i * 3, 2);
            s_inspect_width = 2;
        }
        if (kind == LS_INSPECT_TRACE) {
            (void)ls_inspect_route(&s_inspect, s_inspect_route, s_inspect_count,
                s_inspect_width, s_peers[pi].pub_key);
        }
        if (kind == LS_INSPECT_LOGIN) snprintf(s_login_pw, sizeof(s_login_pw), "%s", password ? password : "");
        s_inspect_queued = true;
    }
    portEXIT_CRITICAL(&s_inspect_lock);
    return state;
}
/* LOGIN here is a guest login with a blank password. */
extern "C" ls_inspect_state_t ls_mesh_inspect_request(const char *id, ls_inspect_kind_t kind,
    const uint8_t *route, uint8_t count, uint8_t width)
{
    return inspect_request(id, kind, route, count, width, "");
}
extern "C" ls_inspect_state_t ls_mesh_inspect_login(const char *id, const char *password)
{
    return inspect_request(id, LS_INSPECT_LOGIN, NULL, 0, 1, password);
}

static void inspect_service()
{
    char id[17]; uint32_t tag = 0; ls_inspect_kind_t kind = LS_INSPECT_TRACE;
    uint8_t route[98], count = 0, width = 1; bool known = false;
    char pw[LS_INSPECT_PASSWORD_MAX + 1] = "";
    portENTER_CRITICAL(&s_inspect_lock);
    inspect_init_locked();
    ls_inspect_tick(&s_inspect, inspect_ms());
    bool waiting = s_inspect.result.state == LS_INSPECT_WAITING;
    bool queued = s_inspect_queued && waiting;
    bool repeat = !s_inspect_packet_busy && ls_inspect_repeat_due(&s_inspect, inspect_ms());
    if (repeat) {
        memcpy(id, s_inspect.result.peer, 17); kind = s_inspect.result.kind;
        count = s_inspect_count; width = s_inspect_width; known = s_inspect_route_known;
        memcpy(route, s_inspect_route, count * width);
    }
    s_inspect_queued = false;
    if (queued) {
        memcpy(id, s_inspect.result.peer, 17); tag = s_inspect.result.tag; kind = s_inspect.result.kind;
        memcpy(pw, s_login_pw, sizeof(pw)); memset(s_login_pw, 0, sizeof(s_login_pw));
        if (kind == LS_INSPECT_TRACE) {
            count = s_inspect.result.hop_count; width = s_inspect.result.hash_size;
            memcpy(route, s_inspect.result.hashes, count * width);
        } else {
            count = s_inspect_count; width = s_inspect_width; known = s_inspect_route_known;
            memcpy(route, s_inspect_route, count * width);
        }
    }
    portEXIT_CRITICAL(&s_inspect_lock);
    if (repeat) {
        (void)inspect_request(id, kind, known ? route : nullptr, count, width, "");
        return;
    }
    if (!waiting || !ls_mesh_tx_enabled() || radio_away() || ML()->fsk_active()) {
        mesh_calls_service();
    s_mesh->inspect_cancel();
        if (waiting) {
            portENTER_CRITICAL(&s_inspect_lock);
            ls_inspect_finish(&s_inspect, inspect_ms(), LS_INSPECT_NOT_PERMITTED);
            portEXIT_CRITICAL(&s_inspect_lock);
        }
        return;
    }
    if (!queued) return;
    int pi = peer_index(id);
    mesh::Packet *p = nullptr;
    if (pi >= 0) {
        if (kind == LS_INSPECT_TRACE) p = s_mesh->createTrace(tag, 0, width == 2 ? 1 : 0);
        else if (kind == LS_INSPECT_LOGIN) {
            /* ANON_REQ: the timestamp, then the password; blank is the guest login. */
            uint8_t data[4 + LS_INSPECT_PASSWORD_MAX];
            size_t n = ls_inspect_login_build(data, sizeof(data), tag, pw);
            uint8_t secret[32]; s_mesh->self_id.calcSharedSecret(secret, s_peers[pi].pub_key);
            mesh::Identity dest(s_peers[pi].pub_key);
            if (n) p = s_mesh->createAnonDatagram(PAYLOAD_TYPE_ANON_REQ, s_mesh->self_id, dest, secret, data, n);
            memset(data, 0, sizeof(data));
        } else {
            uint8_t data[13], nonce[4];
            s_rng->random(nonce, 4);
            ls_inspect_request_build(data, tag, kind, nonce);
            uint8_t secret[32]; s_mesh->self_id.calcSharedSecret(secret, s_peers[pi].pub_key);
            mesh::Identity dest(s_peers[pi].pub_key);
            p = s_mesh->createDatagram(PAYLOAD_TYPE_REQ, dest, secret, data, sizeof(data));
        }
    }
    memset(pw, 0, sizeof(pw));
    if (!p) {
        portENTER_CRITICAL(&s_inspect_lock);
        ls_inspect_finish(&s_inspect, inspect_ms(), LS_INSPECT_REFUSED);
        portEXIT_CRITICAL(&s_inspect_lock); return;
    }
    s_mesh->inspect_packet = p; s_inspect_tx_packet = p;
    portENTER_CRITICAL(&s_inspect_lock); s_inspect_packet_busy = true; portEXIT_CRITICAL(&s_inspect_lock);
    if (kind == LS_INSPECT_TRACE) s_mesh->sendDirect(p, route, count * width);
    else if (known) s_mesh->sendDirect(p, route, count | ((width - 1) << 6));
    else s_mesh->sendFlood(p);
}

/* Identity lives in NVS. A mesh node that generates a fresh key pair on
   every boot is a different node every time - it cannot be addressed, and it
   pollutes its neighbours' peer tables. */
static bool load_or_create_identity(mesh::LocalIdentity &id, LsRng &rng)
{
    nvs_handle_t h;
    uint8_t blob[PUB_KEY_SIZE + PRV_KEY_SIZE];
    size_t len = sizeof(blob);

    if (nvs_open("meshcore", NVS_READWRITE, &h) != ESP_OK) return false;

    if (nvs_get_blob(h, "identity", blob, &len) == ESP_OK && len == sizeof(blob)) {
        BufferStream in(blob, sizeof(blob), sizeof(blob));
        bool ok = id.readFrom(in);
        nvs_close(h);
        if (ok) { ESP_LOGI(TAG, "identity loaded from NVS"); return true; }
        ESP_LOGW(TAG, "stored identity did not parse; making a new one");
        nvs_open("meshcore", NVS_READWRITE, &h);
    }

    id = mesh::LocalIdentity(&rng);
    BufferStream out(blob, sizeof(blob));
    if (!id.writeTo(out) || out.length() != sizeof(blob)) {
        nvs_close(h);
        ESP_LOGE(TAG, "could not serialise the new identity");
        return false;
    }
    esp_err_t err = nvs_set_blob(h, "identity", blob, sizeof(blob));
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    if (err != ESP_OK) {

        ESP_LOGW(TAG, "identity not saved (%s); it will change on reboot",
                 esp_err_to_name(err));
    } else {
        ESP_LOGI(TAG, "new identity created and saved");
    }
    return true;
}

/* Settings live in the same NVS namespace as the identity, because
   they are the same kind of thing: what this node IS between reboots. */
static void load_settings(void)
{
    nvs_handle_t h;
    if (nvs_open("meshcore", NVS_READONLY, &h) != ESP_OK) return;
    size_t len = sizeof(s_name);
    if (nvs_get_str(h, "name", s_name, &len) != ESP_OK) s_name[0] = 0;
    len = sizeof(s_radio_cfg);
    if (nvs_get_blob(h, "radio", &s_radio_cfg, &len) != ESP_OK || len != sizeof(s_radio_cfg)) {

        memset(&s_radio_cfg, 0, sizeof(s_radio_cfg));
    }
    s_radio_stored = s_radio_cfg.freq_hz || s_radio_cfg.sf || s_radio_cfg.bw_hz ||
        s_radio_cfg.power_dbm || s_radio_cfg.cr || s_radio_cfg.sync_word || s_radio_cfg.crc_on;
    uint8_t radio_valid;
    if (nvs_get_u8(h, "radiovalid", &radio_valid) == ESP_OK) s_radio_stored = radio_valid != 0;
    for (int i = 1; i < LS_MESH_MAX_CHANNELS; i++) {
        char key[12];
        snprintf(key, sizeof(key), "chname%d", i);
        size_t l = sizeof(s_chan_meta[i].name);
        if (nvs_get_str(h, key, s_chan_meta[i].name, &l) != ESP_OK)
            s_chan_meta[i].name[0] = 0;
        snprintf(key, sizeof(key), "chpsk%d", i);
        l = sizeof(s_chan_meta[i].psk);
        if (nvs_get_str(h, key, s_chan_meta[i].psk, &l) != ESP_OK)
            s_chan_meta[i].psk[0] = 0;
    }
    uint8_t a = 0;
    if (nvs_get_u8(h, "chactive", &a) == ESP_OK && a < LS_MESH_MAX_CHANNELS)
        s_chan_active = a;

    uint8_t v = 1;
    if (nvs_get_u8(h, "autolisten", &v) == ESP_OK) s_auto_listen = (v != 0);
    v = 0;
    if (nvs_get_u8(h, "autotx", &v) == ESP_OK)     s_auto_tx = (v != 0);
    char allow[LS_INSPECT_ALLOW_MAX][17];
    len = sizeof(allow);
    if (nvs_get_blob(h, "telallow", allow, &len) == ESP_OK && len == sizeof(allow)) {
        portENTER_CRITICAL(&s_inspect_lock);
        memset(&s_telem_allow, 0, sizeof(s_telem_allow));
        for (auto &id : allow) { id[16] = 0; ls_inspect_allow_set(&s_telem_allow, id, true); }
        portEXIT_CRITICAL(&s_inspect_lock);
    }
    nvs_close(h);
}

/* Setters are reached from the console, whose stack may be TCM, and from tasks
   with PSRAM or RTC stacks; NVS needs a DRAM stack, so they all go through
   ls_nvs_run (inline when the caller's stack is DRAM). */
struct SaveReq {
    const char *key;
    const char *str;
    const void *blob;
    size_t      n;
    uint8_t     u8;
    int         kind;    /* 0 str, 1 u8, 2 blob */
};

static esp_err_t save_setting_job(void *ctx)
{
    const SaveReq *r = static_cast<const SaveReq *>(ctx);
    nvs_handle_t h;
    esp_err_t err = nvs_open("meshcore", NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    switch (r->kind) {
    case 0:  err = nvs_set_str(h, r->key, r->str); break;
    case 1:  err = nvs_set_u8(h, r->key, r->u8); break;
    default: err = nvs_set_blob(h, r->key, r->blob, r->n); break;
    }
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err;
}

static esp_err_t save_setting_str(const char *key, const char *val)
{
    SaveReq r = { key, val, nullptr, 0, 0, 0 };
    return ls_nvs_run(save_setting_job, &r, 0);
}

static esp_err_t save_setting_u8(const char *key, uint8_t v)
{
    SaveReq r = { key, nullptr, nullptr, 0, v, 1 };
    return ls_nvs_run(save_setting_job, &r, 0);
}

static esp_err_t save_setting_blob(const char *key, const void *val, size_t n)
{
    SaveReq r = { key, nullptr, val, n, 0, 2 };
    return ls_nvs_run(save_setting_job, &r, 0);
}

extern "C" bool ls_mesh_telem_allowed(const char *id)
{
    portENTER_CRITICAL(&s_inspect_lock);
    bool yes = ls_inspect_allowed(&s_telem_allow, id);
    portEXIT_CRITICAL(&s_inspect_lock);
    return yes;
}
extern "C" int ls_mesh_telem_allow_count(void)
{
    portENTER_CRITICAL(&s_inspect_lock);
    int n = ls_inspect_allow_count(&s_telem_allow);
    portEXIT_CRITICAL(&s_inspect_lock);
    return n;
}
extern "C" esp_err_t ls_mesh_telem_allow(const char *id, bool allow)
{
    char list[LS_INSPECT_ALLOW_MAX][17];
    portENTER_CRITICAL(&s_inspect_lock);
    bool ok = ls_inspect_allow_set(&s_telem_allow, id, allow);
    for (int i = 0; i < LS_INSPECT_ALLOW_MAX; i++) memcpy(list[i], s_telem_allow.id[i], 17);
    portEXIT_CRITICAL(&s_inspect_lock);
    if (!ok) return id && strlen(id) == 16 ? ESP_ERR_NO_MEM : ESP_ERR_INVALID_ARG;
    return save_setting_blob("telallow", list, sizeof(list));
}

static bool our_position(int32_t *lat_e7, int32_t *lon_e7,
                         uint32_t *t, uint8_t *flags)
{
    ls_gps_state_t g;
    ls_gps_get(&g);
    if (!ls_gps_fix_current(&g, esp_timer_get_time())) return false;
    *lat_e7 = (int32_t)(g.lat_deg * 1e7);
    *lon_e7 = (int32_t)(g.lon_deg * 1e7);
    if (g.year >= 2020) {
        /* The receiver's own UTC, for the same reason the track uses it: this
           board's RTC may never have been set. */
        *flags = SIGHT_F_EPOCH;
        *t = (uint32_t)time(NULL);
        if (*t < 1735689600u) { *flags = 0; *t = mesh_now(); }
    } else {
        *flags = 0;
        *t = mesh_now();
    }
    return true;
}

static void note_sighting(int pi)
{
    if (!s_sightlog.open || pi < 0 || pi >= s_peer_count) return;

    int32_t lat = 0, lon = 0;
    uint32_t when = 0;
    uint8_t flags = 0;
    if (!our_position(&lat, &lon, &when, &flags)) return;

    ls_mesh_peer_t *p = &s_peers[pi];
    if (p->logged_any) {
        const float moved = ls_track_distance_m(p->logged_lat_e7,
                                                p->logged_lon_e7, lat, lon);
        if (moved < SIGHT_MOVE_M) return;
    }

    ls_sight_rec_t r;
    memset(&r, 0, sizeof(r));
    r.t = when;
    snprintf(r.id, sizeof(r.id), "%s", p->id);
    snprintf(r.name, sizeof(r.name), "%s", p->name);
    r.our_lat_e7 = lat;
    r.our_lon_e7 = lon;
    r.rssi_dbm = (int16_t)p->rssi;
    r.flags = flags;
    if (!ls_rlog_append(&s_sightlog, &r)) return;

    p->logged_lat_e7 = lat;
    p->logged_lon_e7 = lon;
    p->logged_any = true;
}

static void sight_waypoints(void *file)
{
    FILE *f = (FILE *)file;
    if (!f || !s_sightlog.open) return;

    const int n = ls_rlog_count(&s_sightlog);
    for (int i = 0; i < n; i++) {
        ls_sight_rec_t r;
        if (ls_rlog_read_at(&s_sightlog, i, &r) != 1) break;

        ls_track_pt_t pt;
        memset(&pt, 0, sizeof(pt));
        pt.lat_e7 = r.our_lat_e7;
        pt.lon_e7 = r.our_lon_e7;

        char desc[48];
        snprintf(desc, sizeof(desc), "%s at %d dBm",
                 r.id, (int)r.rssi_dbm);

        char line[256];
        const int len = ls_track_gpx_waypoint(line, sizeof(line), &pt,
                                              r.name[0] ? r.name : r.id, desc);
        if (len) fwrite(line, 1, (size_t)len, f);
    }
}

extern "C" int ls_mesh_sightings(void) { return ls_rlog_count(&s_sightlog); }

extern "C" bool ls_mesh_sight_clear(void)
{
    for (int i = 0; i < s_peer_count; i++) s_peers[i].logged_any = false;
    return ls_rlog_clear(&s_sightlog);
}

/* Write the peers out. Called only from the mesh task.

   One record per peer, in table order - there is no ring behaviour wanted
   here, the table IS the set of peers and replacing it wholesale is what
   keeps the card and the table saying the same thing. A peer that ages out
   of the table should age out of the card with it. */
static void peerlog_flush(void)
{
    if (!s_peerlog.open) return;

    const uint32_t seq = s_peer_ident_seq;
    bool ok = true;
    ls_rlog_clear(&s_peerlog);
    for (int i = 0; i < s_peer_count; i++) {
        ls_mesh_peer_rec_t r;
        memset(&r, 0, sizeof(r));
        snprintf(r.id, sizeof(r.id), "%s", s_peers[i].id);
        memcpy(r.pub_key, s_peers[i].pub_key, sizeof(r.pub_key));
        snprintf(r.name, sizeof(r.name), "%s", s_peers[i].name);
        r.type    = s_peers[i].type;
        r.has_loc = s_peers[i].has_loc ? 1 : 0;
        r.lat_e6  = s_peers[i].lat_e6;
        r.lon_e6  = s_peers[i].lon_e6;
        if (!ls_rlog_append(&s_peerlog, &r)) { ok = false; break; }
    }
    if (ok) s_peerlog_saved = seq;
}

static void peerlog_service(void)
{
    if (!s_peerlog.open) return;
    const uint32_t seq = s_peer_ident_seq;
    if (seq != s_peerlog_seq) {
        s_peerlog_seq   = seq;
        s_peerlog_due_us = esp_timer_get_time() + 4000000;
        return;
    }
    if (!s_peerlog_due_us || esp_timer_get_time() < s_peerlog_due_us) return;
    s_peerlog_due_us = 0;
    peerlog_flush();
}

static void peerlog_open(void)
{
    mkdir("/sdcard/lakeshark", 0777);
    if (!ls_rlog_open(&s_peerlog, PEERLOG_PATH,
                      sizeof(ls_mesh_peer_rec_t), LS_MESH_MAX_PEERS)) {
        ESP_LOGI(TAG, "no peer history (no card)");
        return;
    }

    int restored = 0;
    for (int i = 0; i < LS_MESH_MAX_PEERS && s_peer_count < LS_MESH_MAX_PEERS; i++) {
        ls_mesh_peer_rec_t r;
        /* One at a time, for the stack reason above. */
        if (ls_rlog_read_at(&s_peerlog, i, &r) != 1) break;
        r.id[16] = 0;
        r.name[sizeof(r.name) - 1] = 0;
        if (!r.id[0] || peer_index(r.id) >= 0) continue;
        ls_mesh_peer_t *p = &s_peers[s_peer_count];
        memset(p, 0, sizeof(*p));
        snprintf(p->id, sizeof(p->id), "%s", r.id);
        memcpy(p->pub_key, r.pub_key, sizeof(p->pub_key));
        snprintf(p->name, sizeof(p->name), "%s", r.name);
        p->type    = r.type;
        p->has_loc = r.has_loc != 0;
        p->lat_e6  = r.lat_e6;
        p->lon_e6  = r.lon_e6;
        s_peer_count++;
        nodes_feed(s_peer_count - 1, false, -1);
        restored++;
    }
    s_peerlog_seq    = s_peer_ident_seq;
    s_peerlog_saved  = s_peer_ident_seq;
    s_peerlog_due_us = 0;
    ESP_LOGI(TAG, "peers: %d restored as contacts, none heard yet", restored);
}

/* Write the ring out, oldest first. Called only from the mesh task,
   which is the only thing that touches s_msgs. */
static void msglog_flush(void)
{
    if (!s_msglog.open) return;
    if (!s_msglog_buf) {
        s_msglog_buf = (ls_mesh_msg_t *)heap_caps_malloc(
            sizeof(ls_mesh_msg_t) * LS_MESH_MAX_MSGS, MALLOC_CAP_SPIRAM);
        if (!s_msglog_buf) { s_msglog.open = false; return; }
    }
    const uint32_t seq = s_msg_seq;
    const int n = ls_mesh_messages(s_msglog_buf, LS_MESH_MAX_MSGS);
    if (ls_rlog_replace(&s_msglog, s_msglog_buf, n)) s_msglog_saved = seq;
}

static void msglog_service(void)
{
    if (!s_msglog.open) return;

    const uint32_t seq = s_msg_seq;
    if (seq != s_msglog_seq) {
        s_msglog_seq    = seq;
        s_msglog_due_us = esp_timer_get_time() + MSGLOG_SETTLE_US;
        return;
    }
    if (!s_msglog_due_us || esp_timer_get_time() < s_msglog_due_us) return;
    s_msglog_due_us = 0;
    msglog_flush();
}

/* Open the log and read what is in it back into the live ring.

   The records come back oldest first, so writing them into slots 0..n-1 with
   the head following puts the ring in the same arrangement the file is in.
   A card that is not there, or a file whose geometry no longer matches this
   build's ls_mesh_msg_t, leaves the ring empty and every later call a no-op -
   which is what the firmware did before this existed. */
typedef struct {
    uint32_t t;
    bool mine, direct;
    char peer[17];
    ls_mesh_msg_state_t state;
    uint8_t relays;
    char text[84];
    uint8_t chan;
} mesh_legacy_msg_t;

static int msglog_restore_legacy(FILE *f)
{
    ls_rlog_header_t h;
    if (fread(&h, sizeof(h), 1, f) != 1 || h.magic != LS_RLOG_MAGIC ||
        h.version != LS_RLOG_VERSION || h.rec_size != sizeof(mesh_legacy_msg_t) ||
        h.capacity != LS_MESH_MAX_MSGS || h.count > h.capacity || h.head >= h.capacity)
        return false;
    if (!s_msglog_buf) s_msglog_buf = (ls_mesh_msg_t *)heap_caps_malloc(
        sizeof(ls_mesh_msg_t) * LS_MESH_MAX_MSGS, MALLOC_CAP_SPIRAM);
    if (!s_msglog_buf) return -1;
    for (uint32_t i = 0; i < h.count; i++) {
        mesh_legacy_msg_t old;
        uint32_t slot = (h.head + h.capacity - h.count + i) % h.capacity;
        if (fseek(f, sizeof(h) + slot * sizeof(old), SEEK_SET) != 0 ||
            fread(&old, sizeof(old), 1, f) != 1) return -1;
        auto &m = s_msglog_buf[i]; memset(&m, 0, sizeof(m));
        m.t = old.t; m.mine = old.mine; m.direct = old.direct;
        memcpy(m.peer, old.peer, 16); m.peer[16] = 0;
        m.state = old.state == LS_MSG_SENDING ? LS_MSG_FAILED : old.state;
        m.relays = old.relays; m.chan = old.chan;
        memcpy(m.text, old.text, sizeof(old.text)); m.text[sizeof(old.text) - 1] = 0;
    }
    memcpy(s_msgs, s_msglog_buf, h.count * sizeof(*s_msgs));
    s_msg_count = h.count; s_msg_head = h.count % LS_MESH_MAX_MSGS;
    return true;
}

static void msglog_open(void)
{
    mkdir("/sdcard/lakeshark", 0777);      /* already-exists is the normal case */
    FILE *history = fopen(MSGLOG_PATH, "rb");
    int legacy = history ? msglog_restore_legacy(history) : 0;
    if (history) fclose(history);
    if (legacy < 0) { ESP_LOGW(TAG, "history upgrade deferred"); return; }
    if (!ls_rlog_open(&s_msglog, MSGLOG_PATH,
                      sizeof(ls_mesh_msg_t), LS_MESH_MAX_MSGS)) {
        ESP_LOGI(TAG, "no message history (no card)");
        return;
    }
    const int n = legacy ? s_msg_count : ls_rlog_read(&s_msglog, s_msgs, LS_MESH_MAX_MSGS);
    if (n > 0) {
        for (int i = 0; i < n; i++) {
            s_msgs[i].id = ++s_msg_id;
            s_msgs[i].peer[16] = 0;
            s_msgs[i].sender[LS_MESH_PEER_NAME - 1] = 0;
            s_msgs[i].text[LS_MESH_MSG_LEN - 1] = 0;
            if (s_msgs[i].mine && (s_msgs[i].state == LS_MSG_QUEUED || s_msgs[i].state == LS_MSG_SENDING))
                s_msgs[i].state = LS_MSG_FAILED;
        }
        s_msg_count = n;
        s_msg_head  = n % LS_MESH_MAX_MSGS;
        s_msg_seq++;
    }
    if (legacy) msglog_flush();
    s_msglog_seq    = s_msg_seq;
    s_msglog_saved  = s_msg_seq;
    s_msglog_due_us = 0;
    ESP_LOGI(TAG, "message history: %d restored", n);
}

static portMUX_TYPE s_outbox_lock = portMUX_INITIALIZER_UNLOCKED;
static struct { char id[17], text[80]; int64_t expires; } s_outbox;

extern "C" bool ls_mesh_queue_dm(const char *id, const char *text)
{
    if (!id || strlen(id)!=16 || !text || !*text || strlen(text)>=80 ||
        !ls_mesh_running() || !ls_mesh_tx_enabled() || radio_away()) return false;
    portENTER_CRITICAL(&s_outbox_lock);
    const int64_t now=esp_timer_get_time();
    bool ok=ls_mesh_running() && ls_mesh_tx_enabled() && !radio_away() &&
            s_outbox.expires<=now;
    if(ok) {
        snprintf(s_outbox.id,sizeof(s_outbox.id),"%s",id);
        snprintf(s_outbox.text,sizeof(s_outbox.text),"%s",text);
        s_outbox.expires=now+5000000;
    }
    portEXIT_CRITICAL(&s_outbox_lock);
    if (ok) xTaskNotifyGive(s_task);
    return ok;
}

static TickType_t mesh_wait_ticks()
{
    if (share_on() && !s_on_air) return 1;
    uint32_t ms = s_on_air ? 10 : s_radio->pollWaitMs();
    /* Keep the existing TX completion/budget and delayed-queue cadence.
       Notifications service commands without forcing another bus poll. */
    if ((s_on_air || s_mgr->pending()) && ms > 10) ms = 10;
    TickType_t ticks = pdMS_TO_TICKS(ms);
    return ticks ? ticks : 1;
}

#if LS_W16_HOST && !LS_TV_RX_USB
extern "C" bool ls_tv_running(void) __attribute__((weak));
static void ears_close(void);
static bool ears_open(int64_t held_us)
{
    if (s_ears) {
        if (!ls_tv_running || !ls_tv_running()) return true;
        ears_close();                            /* LAKE TV wants the board quiet */
        return false;
    }
    /* A scan or a page that borrows the radio for a moment is not worth it. */
    if (held_us < 1500000 || !s_mesh_lora_cfg_valid || share_on() || (ls_tv_running && ls_tv_running())) return false;
    const ls_radio_lora_t *w = ls_w16_lora();
    if (!w || w->configure(&s_mesh_lora_cfg) != ESP_OK) return false;
    s_ears = w;
    s_rx_retry_us = 0;
    ESP_LOGI(TAG, "the W16 listens for the mesh meanwhile");
    return true;
}
static void ears_close(void)
{
    const ls_radio_lora_t *w = s_ears;
    s_ears = nullptr;
    if (w) w->park();
}
#else
static bool ears_open(int64_t) { return false; }
static void ears_close(void) { }
#endif
static bool board_fsk(void) { return (s_ears ? ls_radio_lora(mesh_radio()) : ML())->fsk_active(); }

static void mesh_task(void *arg)
{
    (void)arg;
    ESP_LOGI(TAG, "background task up");
    int64_t held_at = 0;
    while (!s_stop) {
        /* Held: the radio belongs to somebody else. Everything that
           touches it is skipped - the dispatcher, the advert timer and the
           RSSI sample - and nothing else is: the message log still settles
           and still writes, because that is a card and not a radio. */
        mesh_calls_service();
        inspect_service();
        ls_radio_t *const mr = mesh_radio();
        ls_radio_reap(mr);
        const bool away = ls_radio_claimed(mr) || board_fsk();
        if (away) {
            ls_radio_paused(mr, true);
            if (!s_was_held) held_at = esp_timer_get_time();
            s_was_held = true;
        }
        if (away && !ears_open(esp_timer_get_time() - held_at)) {
            msglog_service();
            peerlog_service();
            mesh_stats_publish();
            /* A call wakes it at once; the logs settle at 10 a second. At 100
               a second it took 5% of core 0 under LAKE TV. */
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(100));
            continue;
        }
        if (!away) ls_radio_paused(mr, false);
        if (!away && s_was_held) {
            s_was_held = false;
            ears_close();
            if (s_mesh_lora_cfg_valid) {
                const esp_err_t e = ML()->configure(&s_mesh_lora_cfg);
                if (e != ESP_OK) ESP_LOGW(TAG, "radio back, settings not restored: %s", esp_err_to_name(e));
                else ESP_LOGI(TAG, "radio back: %.4f MHz SF%u restored", s_mesh_lora_cfg.freq_hz / 1e6,
                              (unsigned)s_mesh_lora_cfg.sf);
                s_rx_retry_us = 0;
            }
            if (share_on() && share_go(s_share, LS_TSHARE_MC)) ls_tshare_at(&s_share->s, LS_TSHARE_MC, esp_timer_get_time());
        }

        share_service();

        if (!s_on_air && !ML()->is_receiving() && esp_timer_get_time() >= s_rx_retry_us)
            mesh_receive();
        if (s_mgr->pending()) s_radio->pollNow();
        s_mesh->loop();
        decltype(s_outbox) outgoing;
        portENTER_CRITICAL(&s_outbox_lock);
        outgoing=s_outbox;
        if (s_ears) outgoing.expires = 0; else s_outbox.expires = 0;    /* kept until it can be sent */
        portEXIT_CRITICAL(&s_outbox_lock);
        if(outgoing.expires>esp_timer_get_time())
            (void)ls_mesh_send_dm_id(outgoing.id,outgoing.text);
        s_loops++;

        /* Periodic self-advert. This is how a mesh node stays visible:
           a neighbour that has never heard you cannot route to you. Off by
           default, because it transmits, and it does nothing at all while
           the transmitter is disarmed. */
        if (s_radio_cfg.advert_secs && ls_mesh_tx_enabled() && !s_ears) {
            const int64_t now_a = esp_timer_get_time();
            if (s_advert_next_us == 0)
                s_advert_next_us = now_a + (int64_t)s_radio_cfg.advert_secs * 1000000;
            else if (now_a >= s_advert_next_us) {
                s_advert_next_us = now_a + (int64_t)s_radio_cfg.advert_secs * 1000000;
                ls_mesh_advertise();
            }
        }

        /* One RSSI sample every 100 ms while receiving. Skipped while
           transmitting - the reading is meaningless then, and ls_lora_rssi_inst
           refuses anyway, which would write a zero and put a false notch in
           the trace. */
        const int64_t now_us = esp_timer_get_time();
        if (now_us >= s_scope_next_us) {
            s_scope_next_us = now_us + 100000;
            float dbm = 0;
            if (ML()->rssi_inst(&dbm) == ESP_OK) {
                s_scope[s_scope_head] = dbm;
                s_scope_head = (s_scope_head + 1) % LS_MESH_SCOPE_N;
            }
        }
        msglog_service();
        peerlog_service();

        /* Neither backend has a direct P4 IRQ wake path. Block until work
           arrives or the configuration-derived RX polling budget expires. */
        mesh_stats_publish();
        ulTaskNotifyTake(pdTRUE, mesh_wait_ticks());
    }
    ears_close();
    s_mesh->inspect_cancel();
    portENTER_CRITICAL(&s_inspect_lock);
    s_inspect_queued = false;
    ls_inspect_finish(&s_inspect, inspect_ms(), LS_INSPECT_NOT_PERMITTED);
    portEXIT_CRITICAL(&s_inspect_lock);
    ESP_LOGI(TAG, "background task down");
    /* Stop owns deletion, after suspension, before this storage is reused. */
    vTaskSuspend(NULL);
}

extern "C" esp_err_t ls_mesh_start(void)
{
    if (ls_radio_claimed(mesh_radio())) return ESP_ERR_INVALID_STATE;
    if (s_task) return ESP_OK;

    /* Console tasks may have TCM stacks. Identity/settings access can disable
       the flash cache, which requires a DRAM stack on ESP32-P4. */
    uint8_t stack_marker;
    if (!esp_ptr_in_dram(&stack_marker)) {
        /* Reuse reserved DRAM: a late start cannot rely on a contiguous DMA
           heap allocation after display and radio buffers have been created. */
        return ls_nvs_call([](void *) -> esp_err_t {
            esp_err_t result = ls_mesh_start();
            ESP_LOGI(TAG, "start worker stack headroom %u bytes",
                     (unsigned)uxTaskGetStackHighWaterMark(nullptr));
            return result;
        }, nullptr, 0);
    }

    /* The radio first: everything else is pointless without it, and this is
       the step that can actually fail. */
    ls_lora_cfg_t cfg;
    ls_lora_cfg_default(&cfg);          /* US915 910.525 MHz SF7 BW62.5k */

    load_settings();
    if (s_radio_cfg.freq_hz)   cfg.freq_hz   = s_radio_cfg.freq_hz;
    if (s_radio_cfg.sf)      { cfg.sf        = s_radio_cfg.sf;
                               cfg.preamble  = (cfg.sf <= 8) ? 32 : 16; }
    if (s_radio_cfg.bw_hz)     cfg.bw_hz     = s_radio_cfg.bw_hz;
    if (ls_mesh_radio_stored()) cfg.power_dbm = s_radio_cfg.power_dbm;
    if (s_radio_cfg.cr)        cfg.cr        = s_radio_cfg.cr;
    if (s_radio_cfg.sync_word) cfg.sync_word = s_radio_cfg.sync_word;
    if (s_radio_cfg.freq_hz) {
        /* The image calibration band has to follow the frequency or the
           receiver quietly loses several dB. Chosen from the band the
           frequency actually falls in, not from a stored guess. */
        const uint32_t mhz = s_radio_cfg.freq_hz / 1000000u;
        if (mhz >= 902 && mhz <= 928)      { cfg.cal_min_mhz = 902; cfg.cal_max_mhz = 928; }
        else if (mhz >= 863 && mhz <= 870) { cfg.cal_min_mhz = 863; cfg.cal_max_mhz = 870; }
    }

    if (s_radio_cfg.crc_on)    cfg.crc_on    = (s_radio_cfg.crc_on == 2);
    esp_err_t err = ML()->configure(&cfg);
    if (err == ESP_OK) mesh_cfg_applied(&cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "radio not configured: %s", esp_err_to_name(err));
        ML()->park();
        return err;
    }

    if (!s_mesh) {
        s_ms     = psram_new<LsMillis>();
        s_rtc    = psram_new<LsRtcClock>();
        s_rng    = psram_new<LsRng>();
        s_board  = psram_new<LsBoard>();
        s_radio  = psram_new<LsRadio>();
        s_mgr    = psram_new<LsPoolManager>(MESH_POOL);
        s_tables = psram_new<SimpleMeshTables>();
        if (!s_ms || !s_rtc || !s_rng || !s_board || !s_radio || !s_mgr || !s_mgr->ok || !s_tables)
            { mesh_objects_free(); ML()->park(); return ESP_ERR_NO_MEM; }

        s_mesh = psram_new<LsMesh>(*s_radio, *s_ms, *s_rng, *s_rtc, *s_mgr, *s_tables);
        if (!s_mesh) { mesh_objects_free(); ML()->park(); return ESP_ERR_NO_MEM; }

        if (!load_or_create_identity(s_mesh->self_id, *s_rng)) { mesh_objects_free(); ML()->park(); return ESP_FAIL; }
        for (int i = 0; i < 8; i++)
            sprintf(&s_self_id[i * 2], "%02X", s_mesh->self_id.pub_key[i]);

    }

    /* The public channel: hash is the first PATH_HASH_SIZE bytes of
       SHA256(secret), which is what upstream's addChannel does. */
    for (int i = 0; i < LS_MESH_MAX_CHANNELS; i++) chan_build(i);
    s_public_ready = s_chan_ready[0];
    if (s_chan_active < 0 || s_chan_active >= LS_MESH_MAX_CHANNELS ||
        !s_chan_ready[s_chan_active])
        s_chan_active = 0;

    s_radio->setTxEnabled(false);
    s_mesh->begin();
    err = mesh_receive();
    if (err != ESP_OK) { mesh_objects_free(); ML()->park(); return err; }

    /* Before the task exists, because the task is the only other thing that
       touches the ring. */
    if (!s_msglog.open) msglog_open();
    if (!s_peerlog.open) peerlog_open();
    /* And the sighting log, plus the registration that puts its
       waypoints into an exported track. */
    if (!s_sightlog.open && ls_rlog_open(&s_sightlog, SIGHTLOG_PATH, sizeof(ls_sight_rec_t),
                     SIGHT_MAX))
        ls_track_set_waypoint_source(sight_waypoints);

    mesh_stats_clear();
    s_stop = false;
    s_task = xTaskCreateStaticPinnedToCore(mesh_task, "meshcore", MESH_TASK_STACK,
        nullptr, 4, s_mesh_stack, &s_mesh_tcb, 0);
    if (!s_task) {
        ESP_LOGE(TAG, "could not create the task");
        ML()->park();
        mesh_objects_free();
        return ESP_ERR_NO_MEM;
    }
    /* Manual starts always listen disarmed; boot applies its TX preference. */
    s_advert_next_us = 0;
    ESP_LOGI(TAG, "MeshCore up as %s, transmit DISARMED", s_self_id);
    return ESP_OK;
}

extern "C" esp_err_t ls_mesh_stop(void)
{
    if (radio_away() || ML()->fsk_active()) return ESP_ERR_INVALID_STATE;
    if (!s_task) return ESP_OK;
    if (s_share) s_share->s.mode = LS_TSHARE_OFF;
    const int64_t t0 = esp_timer_get_time();
    s_stop = true;
    xTaskNotifyGive(s_task);
    for (int i = 0; i < 100 && eTaskGetState(s_task) != eSuspended; i++)
        vTaskDelay(pdMS_TO_TICKS(10));
    if (eTaskGetState(s_task) != eSuspended) {
        ESP_LOGW(TAG, "stop pending; task has not released the radio");
        return ESP_ERR_TIMEOUT;
    }
    const int64_t t1 = esp_timer_get_time();
    /* The suspended owner cannot re-arm RX or start another transmission. */
    for (int i = 0; i < 100 && !ML()->send_done(); i++)
        vTaskDelay(pdMS_TO_TICKS(10));
    const int64_t t2 = esp_timer_get_time();
    const esp_err_t err = ML()->park();
    const int64_t t3 = esp_timer_get_time();
    if (err != ESP_OK) return err;
    vTaskDelete(s_task);
    s_on_air = false;
    s_radio->setTxEnabled(false);
    s_mgr->drain();
    memset(s_ack, 0, sizeof(s_ack));
    memset(s_sent, 0, sizeof(s_sent));
    portENTER_CRITICAL(&s_outbox_lock);
    s_outbox.expires = 0;
    portEXIT_CRITICAL(&s_outbox_lock);
    for (auto &m : s_msgs) if (m.mine && (m.state == LS_MSG_QUEUED || m.state == LS_MSG_SENDING))
        { m.state = LS_MSG_FAILED; s_msg_seq++; }
    /* The task is gone, so nothing else is writing s_msgs: a last write here
       is what keeps the tail of a conversation the debounce had not got
       round to yet. */
    if (s_msg_seq != s_msglog_saved) msglog_flush();
    if (s_peer_ident_seq != s_peerlog_saved) peerlog_flush();
    mesh_objects_free();
    memset(s_delivery, 0, sizeof(s_delivery));
    s_task = nullptr;
    mesh_stats_clear();
    const int64_t t4 = esp_timer_get_time();
    /* TURN OFF in RADIOS read as laggy: say where a slow stop went. */
    if (t4 - t0 > 300000)
        ESP_LOGW(TAG, "stop took %lld ms: task %lld, send %lld, park %lld, logs %lld",
                 (long long)(t4 - t0) / 1000, (long long)(t1 - t0) / 1000, (long long)(t2 - t1) / 1000,
                 (long long)(t3 - t2) / 1000, (long long)(t4 - t3) / 1000);
    return ESP_OK;
}

extern "C" bool ls_mesh_running(void) { return s_task != nullptr && !s_stop; }

extern "C" bool ls_mesh_radio_held(void) { return ls_radio_held(ls_radio_main()); }
extern "C" bool ls_mesh_radio_hold(bool on) { return ls_radio_hold(ls_radio_main(), on); }
extern "C" void ls_mesh_radio_hold_end(void *task) { ls_radio_hold_end(ls_radio_main(), task); }
extern "C" bool ls_mesh_radio_hold_bg(bool on) { return ls_radio_hold_bg(ls_radio_main(), on); }
extern "C" bool ls_mesh_radio_hold_svc(bool on) { return ls_radio_hold_svc(ls_radio_main(), on); }
extern "C" bool ls_mesh_radio_held_svc(void) { return ls_radio_held_svc(ls_radio_main()); }
extern "C" bool ls_mesh_radio_svc_yield(void) { return ls_radio_svc_yield(ls_radio_main()); }
extern "C" bool ls_mesh_radio_wanted(void) { return ls_radio_wanted(ls_radio_main()); }
extern "C" void ls_mesh_radio_front(bool on) { ls_radio_front(mesh_radio(), on); }
extern "C" void ls_mesh_radio_bg_allow(bool on)
{
    /* A radio app came on screen: the window a mesh send keeps for its ACK
       (8 s) ends now, or the new app waits it out ("ADS-B loaded slow"). */
    ls_radio_bg_allow(ls_radio_main(), on);
    if (mesh_radio() != ls_radio_main()) ls_radio_bg_allow(mesh_radio(), on);
}

/* Before a send: a background receiver gives the socket back and MeshCore
   takes it again. A foreground owner (LoRa Labs, a capture) keeps it, and
   the send is refused as before. Waits on the caller's task, never MeshCore's. */
static void mesh_tx_evict(void)
{
    ls_radio_t *const r = mesh_radio();
    if (!s_task || ls_radio_held_fg(r) || ls_radio_blocked(r)) return;
    ls_radio_want_for(r, MESH_TX_WANT_US);
    xTaskNotifyGive(s_task);
    if (xTaskGetCurrentTaskHandle() == s_task) return;
    const int64_t until = esp_timer_get_time() + MESH_TX_EVICT_US;
    while ((ls_radio_bg(r) || ls_radio_svc_holds(r) || ls_radio_occupant_paused(r)) &&
           esp_timer_get_time() < until)
        vTaskDelay(pdMS_TO_TICKS(20));
    /* MeshCore re-arms the part on its next loop. */
    vTaskDelay(pdMS_TO_TICKS(60));
}
extern "C" bool ls_mesh_radio_bg(void) { return ls_radio_bg(ls_radio_main()); }
extern "C" void ls_mesh_radio_block(bool on) { ls_radio_block(ls_radio_main(), on); }
extern "C" bool ls_mesh_radio_blocked(void) { return ls_radio_blocked(ls_radio_main()); }

extern "C" void ls_mesh_socket_get(ls_mesh_socket_t *out)
{
    if (!out) return;
    ls_radio_info_t info;
    ls_radio_info(ls_radio_main(), &info);
    memset(out, 0, sizeof(*out));
    snprintf(out->chip, sizeof(out->chip), "%s", info.chip);
    snprintf(out->owner, sizeof(out->owner), "%s", info.owner);
    snprintf(out->mode, sizeof(out->mode), "%s", info.mode);
    out->present = info.present;
    out->held = info.held;
    out->blocked = info.blocked;
    out->receiving = info.receiving;
    out->transmitting = info.transmitting;
    out->armed = !out->held && s_task && ls_mesh_tx_enabled();
}

extern "C" void ls_mesh_set_tx(bool on)
{
    if (s_task && xTaskGetCurrentTaskHandle() != s_task) {
        mesh_call([&]() -> int { ls_mesh_set_tx(on); return 0; });
        return;
    }
    if (s_radio) s_radio->setTxEnabled(on && !s_stop && !W16());
}

extern "C" bool ls_mesh_tx_enabled(void)
{
    return s_radio && s_radio->txEnabled();
}

static portMUX_TYPE s_stats_lock = portMUX_INITIALIZER_UNLOCKED;
static ls_mesh_stats_t s_stats_pub;
static MESH_TABLE ls_mesh_peer_t s_peer_pub[LS_MESH_MAX_PEERS];
static int s_peer_pub_count;
static bool s_peer_requested, s_peer_copy;

extern "C" int ls_mesh_peers_snapshot(ls_mesh_peer_t *out, int max)
{
    if (!out || max <= 0 || s_stop || !s_task) return 0;
    __atomic_store_n(&s_peer_requested, true, __ATOMIC_RELEASE);
    if (__atomic_test_and_set(&s_peer_copy, __ATOMIC_ACQUIRE)) return -1;
    int n = __atomic_load_n(&s_peer_pub_count, __ATOMIC_ACQUIRE);
    if (n > max) n = max;
    memcpy(out, s_peer_pub, n * sizeof(*out));
    __atomic_clear(&s_peer_copy, __ATOMIC_RELEASE);
    return n;
}

static void mesh_stats_fill(ls_mesh_stats_t *out);

/* Owner only: what other tasks read. */
static void mesh_stats_publish()
{
    /* Publish on demand, on the owner task. Neither side spins and the
       PSRAM copy never runs with interrupts disabled. */
    if (__atomic_load_n(&s_peer_requested, __ATOMIC_ACQUIRE) &&
        !__atomic_test_and_set(&s_peer_copy, __ATOMIC_ACQUIRE)) {
        __atomic_store_n(&s_peer_requested, false, __ATOMIC_RELEASE);
        __atomic_store_n(&s_peer_pub_count, ls_mesh_peers(s_peer_pub, LS_MESH_MAX_PEERS), __ATOMIC_RELEASE);
        __atomic_clear(&s_peer_copy, __ATOMIC_RELEASE);
    }
    ls_mesh_stats_t st;
    mesh_stats_fill(&st);
    portENTER_CRITICAL(&s_stats_lock);
    s_stats_pub = st;
    portEXIT_CRITICAL(&s_stats_lock);
}

static void mesh_stats_clear()
{
    __atomic_store_n(&s_peer_pub_count, 0, __ATOMIC_RELEASE);
    portENTER_CRITICAL(&s_stats_lock);
    memset(&s_stats_pub, 0, sizeof(s_stats_pub));
    portEXIT_CRITICAL(&s_stats_lock);
}

extern "C" void ls_mesh_get_stats(ls_mesh_stats_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    if (s_task && xTaskGetCurrentTaskHandle() != s_task) {
        /* Other tasks copy what the owner last published and never wait on
           it. The status bar asks every frame; it used to queue a call and
           wait for the owner, and an owner held up on the radio froze the
           UI on RADIOS until the stall watchdog rebooted the board. */
        if (s_stop) return;
        portENTER_CRITICAL(&s_stats_lock);
        *out = s_stats_pub;
        portEXIT_CRITICAL(&s_stats_lock);
        return;
    }
    mesh_stats_fill(out);
}

static void mesh_stats_fill(ls_mesh_stats_t *out)
{
    memset(out, 0, sizeof(*out));
    out->running     = s_task != nullptr && !s_stop;
    out->held        = radio_away();
    out->on_air      = s_on_air;
    out->ears        = s_ears != nullptr;
    out->receiving   = out->running && (!out->held || out->ears) && ML()->is_receiving();
    out->rx_fault    = s_rx_fault;
    out->radio_ready = ML()->cfg() != nullptr;
    out->loops       = s_loops;
    if (s_radio) {
        out->tx_enabled = s_radio->txEnabled();
        out->rx_packets = s_radio->rx();
        out->rx_bad     = s_radio->bad();
        out->tx_packets = s_radio->tx();
        out->last_rssi  = s_radio->getLastRSSI();
        out->last_snr   = s_radio->getLastSNR();
    }
    if (s_mesh) {
        out->airtime_ms   = (uint32_t)s_mesh->getTotalAirTime();
        out->tx_budget_ms = (uint32_t)s_mesh->getRemainingTxBudget();
    }
    memcpy(out->self_id, s_self_id, sizeof(out->self_id));
}

extern "C" esp_err_t ls_mesh_advertise(void)
{
    if (s_task && xTaskGetCurrentTaskHandle() != s_task)
        return mesh_call([&]() -> int { return ls_mesh_advertise(); });
    if (!s_mesh || !s_task || s_stop || radio_away()) return ESP_ERR_INVALID_STATE;
    if (!ls_mesh_tx_enabled()) return ESP_ERR_NOT_ALLOWED;
    /* With app_data now, not bare. A bare advert verifies and relays
       but carries no name and no type, so peers cannot name us and a
       repeater's neighbour table - which filters on ADV_TYPE_REPEATER -
       ignores us entirely. That was observed on the bench: the T-Beam
       relayed our packets all afternoon and its `neighbors` list stayed
       empty. */
    const uint8_t role = s_radio_cfg.role ? s_radio_cfg.role : LS_MESH_ROLE_CHAT;
    uint8_t app_data[MAX_ADVERT_DATA_SIZE];
    uint8_t app_len;

    bool have_loc = false;
    double lat = 0, lon = 0;
    if (s_radio_cfg.share_loc == 1) {
        ls_gps_state_t g;
        ls_gps_get(&g);
        if (ls_gps_fix_current(&g, esp_timer_get_time())) { have_loc = true; lat = g.lat_deg; lon = g.lon_deg; }
    } else if (s_radio_cfg.share_loc == 2) {
        have_loc = true;
        lat = s_radio_cfg.lat_e6 / 1e6;
        lon = s_radio_cfg.lon_e6 / 1e6;
    }

    if (have_loc) {
        AdvertDataBuilder b(role, ls_mesh_name(), lat, lon);
        app_len = b.encodeTo(app_data);
    } else {
        AdvertDataBuilder b(role, ls_mesh_name());
        app_len = b.encodeTo(app_data);
    }

    mesh::Packet *pkt = s_mesh->createAdvert(s_mesh->self_id, app_data, app_len);
    if (!pkt) return ESP_ERR_NO_MEM;
    s_mesh->sendFlood(pkt);
    return ESP_OK;
}

extern "C" int ls_mesh_channels(ls_mesh_chan_t *out, int max)
{
    if (!out || max <= 0) return 0;
    const int n = max < LS_MESH_MAX_CHANNELS ? max : LS_MESH_MAX_CHANNELS;
    for (int i = 0; i < n; i++) {
        out[i] = s_chan_meta[i];
        out[i].fixed = (i == 0);
        if (i == 0) {
            snprintf(out[i].name, sizeof(out[i].name), "Public");
            snprintf(out[i].psk, sizeof(out[i].psk), "izOH6cXN6mrJ5e26oRXNcg==");
        }
    }
    return n;
}

extern "C" int ls_mesh_channel_active(void) { return s_chan_active; }

extern "C" esp_err_t ls_mesh_set_channel_active(int idx)
{
    if (s_task && xTaskGetCurrentTaskHandle() != s_task)
        return mesh_call([&]() -> int { return ls_mesh_set_channel_active(idx); });
    if (idx < 0 || idx >= LS_MESH_MAX_CHANNELS) return ESP_ERR_INVALID_ARG;

    if (!s_chan_ready[idx]) return ESP_ERR_INVALID_STATE;
    s_chan_active = idx;
    return save_setting_u8("chactive", (uint8_t)idx);
}

extern "C" esp_err_t ls_mesh_set_channel(int idx, const char *name, const char *psk_b64)
{
    if (s_task && xTaskGetCurrentTaskHandle() != s_task)
        return mesh_call([&]() -> int { return ls_mesh_set_channel(idx, name, psk_b64); });
    if (idx < 1 || idx >= LS_MESH_MAX_CHANNELS) return ESP_ERR_INVALID_ARG;

    char tag_name[LS_MESH_CHAN_NAME], tag_key[LS_MESH_CHAN_PSK];
    if (psk_b64 && psk_b64[0] == '#') {          /* a hashtag channel: the key comes from the name */
        if (!hashtag_key(psk_b64, tag_key, sizeof(tag_key))) return ESP_ERR_INVALID_ARG;
        size_t n = 0;
        for (const char *p = psk_b64; *p && n + 1 < sizeof(tag_name); p++)
            if (*p != ' ') tag_name[n++] = (char)tolower((unsigned char)*p);
        tag_name[n] = 0;
        name = tag_name;
        psk_b64 = tag_key;
    }
    if (psk_b64) {
        if (*psk_b64) {
            uint8_t key[32];
            const int len = b64_decode(psk_b64, key, sizeof(key));
            if (len != 16 && len != 32) return ESP_ERR_INVALID_ARG;
        }
        snprintf(s_chan_meta[idx].psk, sizeof(s_chan_meta[idx].psk), "%s", psk_b64);
    }
    if (name)
        snprintf(s_chan_meta[idx].name, sizeof(s_chan_meta[idx].name), "%s", name);

    chan_build(idx);
    /* A slot that just became unusable must not stay selected. */
    if (!s_chan_ready[idx] && s_chan_active == idx) s_chan_active = 0;

    char key[12];
    snprintf(key, sizeof(key), "chname%d", idx);
    esp_err_t err = save_setting_str(key, s_chan_meta[idx].name);
    snprintf(key, sizeof(key), "chpsk%d", idx);
    if (err == ESP_OK) err = save_setting_str(key, s_chan_meta[idx].psk);
    return err;
}

extern "C" const char *ls_mesh_band_name(int band)
{
    switch (band) {
        case LS_MESH_BAND_US915: return "US915";
        case LS_MESH_BAND_EU868: return "EU868";
        case LS_MESH_BAND_AU915: return "AU915";
        default: return "custom";
    }
}

extern "C" int ls_mesh_band_current(void)
{
    ls_mesh_radio_t r;
    ls_mesh_get_radio(&r);
    const uint32_t mhz = r.freq_hz / 1000000u;
    /* 915-928 first: it sits inside the US range, and Argentina, Australia
       and New Zealand only have this upper part. */
    if (r.freq_hz >= 915000000u && r.freq_hz <= 928000000u) return LS_MESH_BAND_AU915;
    if (r.freq_hz >= LS_MESH_US915_MIN_HZ && r.freq_hz <= LS_MESH_US915_MAX_HZ) return LS_MESH_BAND_US915;
    if (mhz >= 863 && mhz <= 870) return LS_MESH_BAND_EU868;
    return LS_MESH_BAND__COUNT;      /* reads as "custom" */
}

extern "C" esp_err_t ls_mesh_set_band(int band)
{
    ls_mesh_radio_t r;
    ls_mesh_get_radio(&r);
    /* MeshCore's own defaults for each band, so a preset lands this node
       where the rest of the mesh already is. */
    switch (band) {
        /* US: 910.525 MHz, BW 62.5 kHz, SF7, CR 4/5. */
        case LS_MESH_BAND_US915: r.freq_hz = 910525000u; r.bw_hz = 62500u; r.sf = 7; r.cr = 5; break;
        /* EU/UK narrow, the preset the European meshes (Poland included)
           use: 869.618 MHz, BW 62.5 kHz, SF8, CR 4/8. The frequency alone
           would leave SF7 and CR 4/5 from the US default, which no EU node
           decodes. */
        case LS_MESH_BAND_EU868: r.freq_hz = 869618000u; r.bw_hz = 62500u; r.sf = 8; r.cr = 8; break;
        /* 915-928 (Argentina, Australia, New Zealand): MeshCore's Australia
           preset, 915.800 MHz, BW 250 kHz, SF10, CR 4/5. 910.525 is outside
           this band; in Argentina 905-915 belongs to mobile networks. */
        case LS_MESH_BAND_AU915: r.freq_hz = 915800000u; r.bw_hz = 250000u; r.sf = 10; r.cr = 5; break;
        default: return ESP_ERR_INVALID_ARG;
    }
    return ls_mesh_set_radio(&r);
}

extern "C" bool ls_mesh_auto_listen(void) { return s_auto_listen; }
extern "C" bool ls_mesh_auto_tx(void)     { return s_auto_tx; }

extern "C" esp_err_t ls_mesh_set_auto(bool listen, bool tx)
{
    if (s_task && xTaskGetCurrentTaskHandle() != s_task)
        return mesh_call([&]() -> int { return ls_mesh_set_auto(listen, tx); });
    const bool tx_changed = tx != s_auto_tx;
    esp_err_t err = save_setting_u8("autolisten", listen ? 1 : 0);
    if (err == ESP_OK) err = save_setting_u8("autotx", tx ? 1 : 0);
    if (err == ESP_OK) { s_auto_listen = listen; s_auto_tx = tx; }
    /* Apply immediately to a stack that is already up, so the setting and
       the state never disagree while you are looking at them. */
    if (tx_changed && err == ESP_OK && s_task && s_radio) s_radio->setTxEnabled(tx);
    return err;
}

extern "C" int ls_mesh_primary(void)
{
    return ls_radio_job(ls_radio_main()) == LS_RADIO_JOB_MESHTASTIC ? 1 : 0;
}

/* Until the next restart only: the board always starts on MeshCore and
   never switches to an app by itself (owner, 2026-11-07). */
static ls_radio_t *mesh_spare(void)
{
    for (int i = 1; i < ls_radio_count(); i++) {
        ls_radio_t *r = ls_radio_at(i);
        if (!ls_radio_remote(r) && ls_radio_lora(r) && ls_radio_lora(r)->present()) return r;
    }
    return nullptr;
}

extern "C" esp_err_t ls_mesh_set_primary(int p)
{
    ls_radio_t *spare = p ? mesh_spare() : nullptr;
    const bool was = s_task != nullptr, moving = spare || mesh_radio() != ls_radio_main();
    if (s_task && (p || moving)) {
        const esp_err_t e = ls_mesh_stop();
        if (e != ESP_OK && moving) return e;
    }
    const esp_err_t err = ls_radio_assign(ls_radio_main(), p ? LS_RADIO_JOB_MESHTASTIC : LS_RADIO_JOB_MESHCORE);
    if (err != ESP_OK) return err;
    if (spare && ls_radio_assign(spare, LS_RADIO_JOB_MESHCORE) == ESP_OK && (was || s_auto_listen))
        (void)ls_mesh_start();
    /* back to MeshCore: it comes up as at boot (paused while an app holds the radio) */
    if (!p && !s_task && (was || s_auto_listen)) (void)ls_mesh_start();
    return ESP_OK;
}

extern "C" int ls_mesh_share_cmd(int argc, char **argv)
{
    const char *v = argc > 0 ? argv[0] : "stats";
    if (!s_share) {
        share_box_t *b = (share_box_t *)heap_caps_calloc(1, sizeof(share_box_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!b) { printf("share: no memory\n"); return 1; }
        snprintf(b->preset, sizeof(b->preset), "MediumFast");
        b->detect = LS_TSHARE_DETECT_SYMS;
        s_share = b;
    }
    share_box_t *b = s_share;
    static const char *const MODES[] = { "off", "on", "mc", "mt" };
    int req = -1;
    for (int i = 0; i < 4; i++) if (!strcmp(v, MODES[i])) req = i;
    if (req > 0) {
        if (!s_task || !s_mesh_lora_cfg_valid) { printf("share: mesh not running\n"); return 1; }
        if (!ML()->rx_hop || !ML()->rx_peek || ML()->rx_peek() < 0) { printf("share: this radio cannot hop in place\n"); return 1; }
        if (argc > 1) b->detect = (uint8_t)atoi(argv[1]);
    }
    if (!strcmp(v, "clear")) req = SHARE_REQ_CLEAR;
    if (req >= 0) {
        s_share_req = req;
        if (s_task) xTaskNotifyGive(s_task);
        printf("share: %s\n", v);
        return 0;
    }
    if (!strcmp(v, "preset") && argc > 1) {
        ls_lora_cfg_t c = s_mesh_lora_cfg;
        if (!ls_tshare_mt_preset(argv[1], &c)) { printf("share: unknown preset\n"); return 1; }
        snprintf(b->preset, sizeof(b->preset), "%s", argv[1]);
    }
    static const char NET[2][3] = { "MC", "MT" };
    const ls_tshare_t *s = &b->s;
    ls_lora_cfg_t mt;
    share_mt_cfg(b, &mt);
    printf("share %s %s, MT %s %lu SF%u, det %u\nplan %lu/%lu us %u/%u pm, hops %lu avg %lu max %lu fail %lu\n",
           MODES[s->mode & 3], NET[s->slot & 1], b->preset, (unsigned long)mt.freq_hz, (unsigned)mt.sf, b->detect,
           (unsigned long)s->plan.dwell_us[0], (unsigned long)s->plan.dwell_us[1], s->plan.expect_pm[0], s->plan.expect_pm[1],
           (unsigned long)b->hop_n, (unsigned long)(b->hop_n ? b->hop_sum_us / b->hop_n : 0), (unsigned long)b->hop_max_us,
           (unsigned long)s->hop_fail);
    const int64_t now = esp_timer_get_time();
    for (int i = 0; i < LS_TSHARE_SLOTS; i++)
        printf("%s on %lu pm, rx %lu bad %lu holds %lu lost %lu, new %lu dup %lu\n", NET[i],
               (unsigned long)ls_tshare_permille(s, (uint8_t)i, now), (unsigned long)s->st[i].frames,
               (unsigned long)s->st[i].bad, (unsigned long)s->st[i].holds, (unsigned long)s->st[i].lost,
               (unsigned long)b->log.uniq[i], (unsigned long)b->log.dup[i]);
    for (int i = 0; i < LS_TSHARE_SENDERS; i++) {
        const ls_tshare_sender_t *w = &b->log.who[i];
        if (w->uniq + w->dup)
            printf("  %s %08lx new %lu dup %lu\n", NET[w->net & 1], (unsigned long)w->from, (unsigned long)w->uniq,
                   (unsigned long)w->dup);
    }
    return 0;
}

extern "C" void ls_mesh_boot(void)
{
    load_settings();
    if (!s_auto_listen) return;
    const esp_err_t err = ls_mesh_start();
    if (err == ESP_OK) {
        ls_mesh_set_tx(s_auto_tx);
        if (s_auto_tx && s_radio_cfg.advert_boot) ls_mesh_advertise();
    }
    if (err != ESP_OK) {
        /* A radio that is absent or busy at boot is not a reason to stop
           booting. Say so once and carry on. */
        ESP_LOGW(TAG, "auto listen: %s", esp_err_to_name(err));
    }
}

extern "C" int ls_mesh_scope(float *out, int max)
{
    if (s_stop && s_task && xTaskGetCurrentTaskHandle() != s_task) return 0;
    if (s_task && xTaskGetCurrentTaskHandle() != s_task)
        return mesh_call([&]() -> int { return ls_mesh_scope(out, max); }, 0);
    if (!out || max <= 0) return 0;
    int n = max < LS_MESH_SCOPE_N ? max : LS_MESH_SCOPE_N;
    /* Oldest first, so the caller draws left to right and time runs the way
       everyone reads it. */
    int start = (s_scope_head - n + LS_MESH_SCOPE_N * 2) % LS_MESH_SCOPE_N;
    for (int i = 0; i < n; i++) out[i] = s_scope[(start + i) % LS_MESH_SCOPE_N];
    return n;
}

extern "C" esp_err_t ls_mesh_add_contact(const char *hex, const char *name)
{
    if (s_task && xTaskGetCurrentTaskHandle() != s_task)
        return mesh_call([&]() -> int { return ls_mesh_add_contact(hex, name); });
    if (!hex) return ESP_ERR_INVALID_ARG;
    /* 64 hex characters, nothing else. A short key would address a
       different node, silently. */
    size_t n = strlen(hex);
    if (n != PUB_KEY_SIZE * 2) return ESP_ERR_INVALID_SIZE;

    uint8_t key[PUB_KEY_SIZE];
    for (size_t i = 0; i < PUB_KEY_SIZE; i++) {
        unsigned byte = 0;
        char pair[3] = { hex[i * 2], hex[i * 2 + 1], 0 };
        char *end = NULL;
        byte = (unsigned)strtoul(pair, &end, 16);
        if (end != pair + 2) return ESP_ERR_INVALID_ARG;
        key[i] = (uint8_t)byte;
    }

    char id[17];
    id_hex(id, key);

    /* A node already in the table keeps what was heard from it: saving it
       from its page must not make it look silent, nor put it first in line
       for eviction. */
    const bool heard = peer_index(id) >= 0;
    mesh::Identity ident(key);
    /* No advert, so no signal reading and no advert count - the table shows
       it as never heard, which is exactly what it is. */
    if (!heard) note_peer(ident, id, NULL, 0.0f, 0.0f);

    for (int i = 0; i < s_peer_count; i++) {
        if (strcmp(s_peers[i].id, id)) continue;
        if (name && *name && strncmp(s_peers[i].name, name, sizeof(s_peers[i].name))) {
            snprintf(s_peers[i].name, sizeof(s_peers[i].name), "%s", name);
            s_peer_ident_seq = s_peer_ident_seq + 1;   /* the card gets the new name */
        }
        if (heard) break;
        /* And the TIME, which the comment above has claimed since this was written and the code did not do. */

        s_peers[i].adverts     = 0;      /* it announced nothing   */
        s_peers[i].last_heard  = 0;      /* and at no time         */
        s_peers[i].first_heard = 0;
        s_peers[i].rssi        = 0.0f;
        s_peers[i].snr         = 0.0f;
        break;
    }
    nodes_feed(peer_index(id), false, -1);
    ESP_LOGI(TAG, "contact added by key: %s", id);
    return ESP_OK;
}

extern "C" bool ls_mesh_peer_at(int rank, ls_mesh_peer_t *out)
{
    if (s_stop && s_task && xTaskGetCurrentTaskHandle() != s_task) return false;
    if (s_task && xTaskGetCurrentTaskHandle() != s_task)
        return mesh_call([&]() -> int { return ls_mesh_peer_at(rank, out); }, 0);
    if (!out || rank < 0 || rank >= s_peer_count) return false;
    /* Same ranking ls_mesh_peers() produces, without building the list.
       Ties - every peer restored at boot has last_heard 0 - go by table
       order, or two tied peers would share a rank and the second would
       never be listed. */
    for (int i = 0; i < s_peer_count; i++) {
        int r = 0;
        for (int j = 0; j < s_peer_count; j++)
            if (j != i && (s_peers[j].last_heard > s_peers[i].last_heard ||
                           (s_peers[j].last_heard == s_peers[i].last_heard && j < i)))
                r++;
        if (r == rank) { *out = s_peers[i]; return true; }
    }
    return false;
}

extern "C" int ls_mesh_messages(ls_mesh_msg_t *out, int max)
{
    if (s_stop && s_task && xTaskGetCurrentTaskHandle() != s_task) return 0;
    if (s_task && xTaskGetCurrentTaskHandle() != s_task)
        return mesh_call([&]() -> int { return ls_mesh_messages(out, max); }, 0);
    if (!out || max <= 0) return 0;
    /* Oldest first: a chat is read downward, and a screen that shows the
       last N wants the last N in order, not reversed. */
    int n = s_msg_count < max ? s_msg_count : max;
    int start = (s_msg_head - n + LS_MESH_MAX_MSGS * 2) % LS_MESH_MAX_MSGS;
    for (int i = 0; i < n; i++)
        out[i] = s_msgs[(start + i) % LS_MESH_MAX_MSGS];
    return n;
}

extern "C" uint32_t ls_mesh_msg_seq(void) { return s_msg_seq; }
extern "C" uint32_t ls_mesh_incoming_seq(void) { return s_incoming_seq; }

extern "C" const char *ls_mesh_name(void)
{
    if (s_name[0]) return s_name;

    return s_self_id[0] ? s_self_id : "LakeShark";
}

extern "C" esp_err_t ls_mesh_set_name(const char *name)
{
    if (s_task && xTaskGetCurrentTaskHandle() != s_task)
        return mesh_call([&]() -> int { return ls_mesh_set_name(name); });
    if (!name || !*name) return ESP_ERR_INVALID_ARG;

    size_t j = 0;
    for (size_t i = 0; name[i] && j < LS_MESH_NAME_MAX; i++) {
        char c = name[i];
        if (c == ':' || (unsigned char)c < 0x20 || (unsigned char)c > 0x7E) continue;
        s_name[j++] = c;
    }
    s_name[j] = 0;
    if (!j) return ESP_ERR_INVALID_ARG;
    return save_setting_str("name", s_name);
}

extern "C" void ls_mesh_get_radio(ls_mesh_radio_t *out)
{
    if (out) memset(out, 0, sizeof(*out));
    if (s_stop && s_task && xTaskGetCurrentTaskHandle() != s_task) return;
    if (s_task && xTaskGetCurrentTaskHandle() != s_task) {
        mesh_call([&]() -> int { ls_mesh_get_radio(out); return 0; });
        return;
    }
    if (!out) return;
    /* The behaviour fields live only in the stored settings; the radio ones
       are read back from the radio when it is up, because that is what is
       actually on the air. */
    *out = s_radio_cfg;
    const ls_lora_cfg_t *c = ML()->cfg();
    if (c) {
        out->freq_hz   = c->freq_hz;
        out->sf        = c->sf;
        out->bw_hz     = c->bw_hz;
        out->power_dbm = c->power_dbm;
        out->cr        = c->cr;
        out->sync_word = c->sync_word;
        out->crc_on    = c->crc_on ? 2 : 1;
    }
}

extern "C" esp_err_t ls_mesh_set_radio(const ls_mesh_radio_t *cfg)
{
    if (s_task && xTaskGetCurrentTaskHandle() != s_task)
        return mesh_call([&]() -> int { return ls_mesh_set_radio(cfg); });
    if (radio_away() || s_on_air) return ESP_ERR_INVALID_STATE;
    if (!cfg) return ESP_ERR_INVALID_ARG;
    if (cfg->role > LS_MESH_ROLE_SENSOR || cfg->share_loc > 2 ||
        cfg->lat_e6 < -90000000 || cfg->lat_e6 > 90000000 ||
        cfg->lon_e6 < -180000000 || cfg->lon_e6 > 180000000) return ESP_ERR_INVALID_ARG;
    ls_lora_cfg_t lc;
    ls_lora_cfg_default(&lc);
    lc.freq_hz   = cfg->freq_hz;
    lc.sf        = cfg->sf;
    lc.bw_hz     = cfg->bw_hz;
    lc.power_dbm = cfg->power_dbm;
    if (cfg->cr)        lc.cr        = cfg->cr;
    if (cfg->sync_word) lc.sync_word = cfg->sync_word;
    if (cfg->crc_on)    lc.crc_on    = (cfg->crc_on == 2);
    {
        const uint32_t mhz = cfg->freq_hz / 1000000u;
        if (mhz >= 902 && mhz <= 928)      { lc.cal_min_mhz = 902; lc.cal_max_mhz = 928; }
        else if (mhz >= 863 && mhz <= 870) { lc.cal_min_mhz = 863; lc.cal_max_mhz = 870; }
    }

    lc.preamble  = (lc.sf <= 8) ? 32 : 16;

    esp_err_t err = ML()->configure(&lc);
    if (err != ESP_OK) return err;
    mesh_cfg_applied(&lc);
    esp_err_t rx_err = mesh_receive();

    s_radio_cfg = *cfg;
    if (s_radio_cfg.role == LS_MESH_ROLE_REPEATER) s_radio_cfg.repeat = 1;
    err = save_setting_blob("radio", &s_radio_cfg, sizeof(s_radio_cfg));
    if (err == ESP_OK) err = save_setting_u8("radiovalid", 1);
    if (err == ESP_OK) s_radio_stored = true;
    return err == ESP_OK ? rx_err : err;
}

/* Everything after the peer has been identified, which is the same
   whether the caller named a row or a node. Split out so the two entry
   points cannot drift: the payload layout, the acknowledgement hash and the
   shared secret are the protocol, and one copy of the protocol is the rule
   this file already keeps with upstream. */
static esp_err_t send_dm_to(int pi, const char *text)
{

    /* Resolve the caller's row WITHOUT materialising the list. */

    if (pi < 0 || pi >= s_peer_count) return ESP_ERR_NOT_FOUND;

    /* The payload, from BaseChatMesh.cpp:408:
         [0..3] timestamp   [4] attempt & 3   [5..] text NUL       */
    uint8_t temp[5 + LS_MESH_MSG_LEN + 2];
    const uint32_t ts = s_rtc ? s_rtc->getCurrentTimeUnique() : mesh_now();
    memcpy(temp, &ts, 4);
    temp[4] = 0;
    int tlen = (int)strlen(text);
    if (5 + tlen + CIPHER_MAC_SIZE + CIPHER_BLOCK_SIZE - 1 > MAX_PACKET_PAYLOAD)
        return ESP_ERR_INVALID_SIZE;
    memcpy(&temp[5], text, (size_t)tlen);
    temp[5 + tlen] = 0;

    uint32_t expect = 0;
    mesh::Utils::sha256((uint8_t *)&expect, 4, temp, 5 + tlen,
                        s_mesh->self_id.pub_key, PUB_KEY_SIZE);

    uint8_t secret[PUB_KEY_SIZE];
    s_mesh->self_id.calcSharedSecret(secret, s_peers[pi].pub_key);

    mesh::Identity dest(s_peers[pi].pub_key);
    mesh::Packet *pkt = s_mesh->createDatagram(PAYLOAD_TYPE_TXT_MSG, dest, secret,
                                               temp, (size_t)(5 + tlen));
    if (!pkt) return ESP_ERR_NO_MEM;
    const int slot = note_msg(text, true, 0, s_peers[pi].id);
    snprintf(s_msgs[slot].sender, sizeof(s_msgs[slot].sender), "%s", ls_mesh_name());
    delivery_bind(pkt, slot);
    s_mesh->sendFlood(pkt);

    s_ack[s_ack_head].expect = expect;
    s_ack[s_ack_head].slot   = slot;
    s_ack[s_ack_head].used   = true;
    s_ack_head = (s_ack_head + 1) % ACK_TRACK;
    return ESP_OK;
}

/* Resolve the caller's row WITHOUT materialising the list. */

extern "C" esp_err_t ls_mesh_send_dm(int peer_index, const char *text)
{
    if (s_task && xTaskGetCurrentTaskHandle() != s_task) {
        mesh_tx_evict();
        return mesh_call([&]() -> int { return ls_mesh_send_dm(peer_index, text); });
    }
    if (!s_mesh || !s_task || s_stop || radio_away()) return ESP_ERR_INVALID_STATE;
    if (!text || !*text) return ESP_ERR_INVALID_ARG;
    if (!ls_mesh_tx_enabled()) return ESP_ERR_NOT_ALLOWED;
    if (peer_index < 0 || peer_index >= s_peer_count) return ESP_ERR_NOT_FOUND;

    /* The row `mesh peers` printed: ls_mesh_peer_at's ranking, ties by
       table order. */
    int pi = -1;
    for (int i = 0; i < s_peer_count; i++) {
        int rank = 0;
        for (int j = 0; j < s_peer_count; j++)
            if (j != i && (s_peers[j].last_heard > s_peers[i].last_heard ||
                           (s_peers[j].last_heard == s_peers[i].last_heard && j < i)))
                rank++;
        if (rank == peer_index) { pi = i; break; }
    }
    return send_dm_to(pi, text);
}

extern "C" esp_err_t ls_mesh_send_dm_id(const char *id, const char *text)
{
    if (s_task && xTaskGetCurrentTaskHandle() != s_task) {
        mesh_tx_evict();
        return mesh_call([&]() -> int { return ls_mesh_send_dm_id(id, text); });
    }
    if (!s_mesh || !s_task || s_stop || radio_away()) return ESP_ERR_INVALID_STATE;
    if (!text || !*text) return ESP_ERR_INVALID_ARG;
    if (!ls_mesh_tx_enabled()) return ESP_ERR_NOT_ALLOWED;
    /* No rank, no row, no sort. The id IS the peer, so nothing that
       happens to the list between locking a chat and sending on it can move
       the message to a different node. */
    return send_dm_to(peer_index(id), text);
}

extern "C" bool ls_mesh_peer_known(const char *id)
{
    if (s_stop && s_task && xTaskGetCurrentTaskHandle() != s_task) return false;
    if (s_task && xTaskGetCurrentTaskHandle() != s_task)
        return mesh_call([&]() -> int { return ls_mesh_peer_known(id); }, 0);
    return peer_index(id) >= 0;
}

extern "C" int ls_mesh_dm_state(const char *id,const char *text)
{
    if (s_stop && s_task && xTaskGetCurrentTaskHandle() != s_task) return -1;
    if (s_task && xTaskGetCurrentTaskHandle() != s_task)
        return mesh_call([&]() -> int { return ls_mesh_dm_state(id, text); }, -1);
    if(!id || !text || !*text)return -1;
    for(int i=0;i<s_msg_count;i++) {
        const int slot=(s_msg_head-1-i+LS_MESH_MAX_MSGS)%LS_MESH_MAX_MSGS;
        const ls_mesh_msg_t &m=s_msgs[slot];
        if(m.mine && m.direct && !strcasecmp(m.peer,id) && !strcmp(m.text,text))return m.state;
    }
    return -1;
}

extern "C" int ls_mesh_forget_peer(const char *id)
{
    if (s_stop && s_task && xTaskGetCurrentTaskHandle() != s_task) return 0;
    if (s_task && xTaskGetCurrentTaskHandle() != s_task)
        return mesh_call([&]() -> int { return ls_mesh_forget_peer(id); }, 0);
    const bool every = !id || !*id || !strcasecmp(id, "all");
    portENTER_CRITICAL(&s_inspect_lock);
    ls_inspect_session_drop(&s_inspect, id);
    if (every) memset(&s_telem_allow, 0, sizeof(s_telem_allow));
    else ls_inspect_allow_set(&s_telem_allow, id, false);
    for (auto &r : s_inspect_routes)
        if (!id || !*id || !strcasecmp(id, "all") || !strcasecmp(r.id, id)) r.id[0] = 0;
    if (!id || !*id || !strcasecmp(id, "all") || !strcasecmp(s_inspect.result.peer, id))
        s_inspect.options.repeat_minutes = 0;
    portEXIT_CRITICAL(&s_inspect_lock);
    if (!id || !*id || !strcasecmp(id, "all")) {
        const int n = s_peer_count;
        s_peer_count = 0;
        ls_nodes_clear(LS_NODE_NET_MESHCORE);

        s_peer_ident_seq++;
        peerlog_flush();
        return n;
    }

    const int i = peer_index(id);
    if (i < 0) return 0;
    /* Order in this table is not meaningful - ls_mesh_peers sorts by
       last_heard for display - so closing the gap with the last entry is
       correct and cheaper than shifting. */
    s_peers[i] = s_peers[s_peer_count - 1];
    s_peer_count--;
    ls_nodes_forget(LS_NODE_NET_MESHCORE, ls_node_id_from_hex(id));
    s_peer_ident_seq++;
    peerlog_flush();
    return 1;
}

extern "C" esp_err_t ls_mesh_send_text(const char *text)
{
    return ls_mesh_send_text_on(s_chan_active, text);
}

extern "C" esp_err_t ls_mesh_send_text_on(int chan, const char *text)
{
    if (s_task && xTaskGetCurrentTaskHandle() != s_task) {
        mesh_tx_evict();
        return mesh_call([&]() -> int { return ls_mesh_send_text_on(chan, text); });
    }
    if (!s_mesh || !s_task || s_stop || radio_away()) return ESP_ERR_INVALID_STATE;
    if (chan < 0 || chan >= LS_MESH_MAX_CHANNELS || !s_chan_ready[chan])
        return ESP_ERR_INVALID_STATE;
    if (!text || !*text) return ESP_ERR_INVALID_ARG;
    if (!ls_mesh_tx_enabled()) return ESP_ERR_NOT_ALLOWED;

    /* The wire format, from BaseChatMesh.cpp:475:
         [0..3] timestamp   [4] TXT_TYPE_PLAIN   [5..] "name: message" NUL
       The timestamp is not used for ordering - upstream's comment calls it
       "mostly an extra blob to help make packet_hash unique", which matters
       because two identical messages would otherwise dedupe against each
       other and the second would vanish. */
    uint8_t temp[5 + LS_MESH_MSG_LEN + 8];
    uint32_t ts = s_rtc ? s_rtc->getCurrentTimeUnique() : mesh_now();
    memcpy(temp, &ts, 4);
    temp[4] = 0;                            /* TXT_TYPE_PLAIN */

    int prefix = snprintf((char *)&temp[5], LS_MESH_MSG_LEN, "%s: ", ls_mesh_name());
    if (prefix < 0) return ESP_FAIL;
    int room = LS_MESH_MSG_LEN - 1 - prefix;
    if (room <= 0) return ESP_ERR_INVALID_SIZE;
    int tlen = (int)strlen(text);
    if (tlen > room || 5 + prefix + tlen + 1 + CIPHER_BLOCK_SIZE - 1 > MAX_PACKET_PAYLOAD)
        return ESP_ERR_INVALID_SIZE;
    memcpy(&temp[5 + prefix], text, (size_t)tlen);
    temp[5 + prefix + tlen] = 0;

    mesh::Packet *pkt = s_mesh->createGroupDatagram(PAYLOAD_TYPE_GRP_TXT,
                                                    s_chan[chan],
                                                    temp, (size_t)(5 + prefix + tlen));
    if (!pkt) return ESP_ERR_NO_MEM;

    /* The hash BEFORE sendFlood: the packet is owned by the dispatcher once
       it is queued and must not be touched afterwards. */
    uint8_t h[MAX_HASH_SIZE];
    pkt->calculatePacketHash(h);

    const int slot = note_msg((const char *)&temp[5], true, (uint8_t)chan, NULL);
    delivery_bind(pkt, slot);
    s_mesh->sendFlood(pkt);
    memcpy(s_sent[s_sent_head].hash, h, MAX_HASH_SIZE);
    s_sent[s_sent_head].slot = slot;
    s_sent[s_sent_head].used = true;
    s_sent_head = (s_sent_head + 1) % SENT_TRACK;
    return ESP_OK;
}

extern "C" int ls_mesh_peers(ls_mesh_peer_t *out, int max)
{
    if (s_stop && s_task && xTaskGetCurrentTaskHandle() != s_task) return 0;
    if (s_task && xTaskGetCurrentTaskHandle() != s_task)
        return mesh_call([&]() -> int { return ls_mesh_peers(out, max); }, 0);
    if (!out) return s_peer_count;
    if (max <= 0) return 0;
    int n = s_peer_count < max ? s_peer_count : max;
    memcpy(out, s_peers, (size_t)n * sizeof(*out));
    /* Most recently heard first: a screen that shows three of twelve should
       show the three that matter. Insertion sort - n is at most 12. */
    for (int i = 1; i < n; i++) {
        ls_mesh_peer_t key = out[i];
        int j = i - 1;
        while (j >= 0 && out[j].last_heard < key.last_heard) { out[j + 1] = out[j]; j--; }
        out[j + 1] = key;
    }
    return n;
}

extern "C" int ls_mesh_events(ls_mesh_event_t *out, int max)
{
    if (s_stop && s_task && xTaskGetCurrentTaskHandle() != s_task) return 0;
    if (s_task && xTaskGetCurrentTaskHandle() != s_task)
        return mesh_call([&]() -> int { return ls_mesh_events(out, max); }, 0);
    if (!out || max <= 0) return 0;
    int n = 0;
    for (int i = 1; i <= LS_MESH_MAX_EVENTS && n < max; i++) {
        int idx = (s_ev_head - i + LS_MESH_MAX_EVENTS * 2) % LS_MESH_MAX_EVENTS;
        if (s_events[idx].kind == LS_MESH_EV_NONE) continue;
        out[n++] = s_events[idx];
    }
    return n;
}

extern "C" uint32_t ls_mesh_event_seq(void) { return s_ev_seq; }

extern "C" void ls_mesh_diagnostics(void)
{
    ls_mesh_stats_t st;
    ls_mesh_get_stats(&st);
    for (int i = 0; i < ls_radio_count(); i++) {
        ls_radio_info_t ri;
        ls_radio_info(ls_radio_at(i), &ri);
        printf("radio %d %s %s via=0x%02x %s job=%s owner=%s mode=%s%s%s\n", i, ri.name, ri.bus,
               (unsigned)ri.via, ri.present ? ri.chip : "absent", ls_radio_job_name(ri.job), ri.owner,
               ri.mode, ri.held ? " held" : "", ri.blocked ? " blocked" : "");
    }
    if (!st.running) {
        printf("mesh: not running - 'mesh start'\n");
        return;
    }
    printf("mesh: node %s  transmit %s\n", st.self_id,
           st.tx_enabled ? "ARMED" : "disarmed");
    /* High-water mark, so nobody has to guess again. This is the
       LOWEST free stack the task has ever had, which is the only number
       that means anything - the idle figure is what got this wrong. */
    if (s_task)
        printf("mesh: stack headroom %u bytes of %d (low water)\n",
               (unsigned)uxTaskGetStackHighWaterMark(s_task), MESH_TASK_STACK);

    {
        /* Who is asking for the radio: a foreground holder gets it once every
           background holder has let go and the loop says it has paused. */
        ls_radio_t *const mr = mesh_radio();
        ls_radio_holders_t fg, bg;
        ls_radio_holders_copy(mr, &fg, &bg);
        const bool blocked = ls_radio_blocked(mr), held = ls_radio_occupant_paused(mr);
        printf("mesh: radio hold fg=%u bg=%u blocked=%d paused=%d send_done=%d", fg.count, bg.count,
               blocked, held, ML()->send_done());
        if (s_ears) printf(" W16 listens meanwhile, on air=%d", s_ears->is_receiving());
        for (unsigned i = 0; i < fg.count && i < 8; i++) printf(" fg:%s", pcTaskGetName((TaskHandle_t)fg.task[i]));
        for (unsigned i = 0; i < bg.count && i < 8; i++) printf(" bg:%s", pcTaskGetName((TaskHandle_t)bg.task[i]));
        printf("\n");
        {
            const int64_t left = ls_radio_want_until(mr) - esp_timer_get_time();
            printf("mesh: wants its radio: mesh screen=%d radio app on screen=%d send=%lld ms\n",
                   (int)ls_radio_front_wanted(mr), (int)ls_radio_bg_allowed(mr),
                   (long long)(left > 0 ? left / 1000 : 0));
        }
    }
    printf("mesh: tx budget %lu ms remaining in the duty-cycle window\n",
           (unsigned long)(s_mesh ? s_mesh->getRemainingTxBudget() : 0));
    printf("mesh: loops=%lu rx=%lu bad=%lu tx=%lu airtime=%lu ms\n",
           (unsigned long)st.loops, (unsigned long)st.rx_packets,
           (unsigned long)st.rx_bad, (unsigned long)st.tx_packets,
           (unsigned long)st.airtime_ms);
    if (st.rx_packets)
        printf("mesh: last rssi=%.1f dBm snr=%.1f dB\n", st.last_rssi, st.last_snr);
    /* The feed, with delivery state, so the implicit acknowledgement
       is visible without a screen. `*` means a neighbour relayed it back. */
    /* Walk the ring in place. */

    const int nm = s_msg_count;
    if (nm) {
        const int start = (s_msg_head - nm + LS_MESH_MAX_MSGS * 2) % LS_MESH_MAX_MSGS;
        printf("mesh: %d message%s\n", nm, nm == 1 ? "" : "s");
        for (int i = 0; i < nm; i++) {
            const ls_mesh_msg_t *m = &s_msgs[(start + i) % LS_MESH_MAX_MSGS];
            char mark = '<';
            if (m->mine) {
                mark = m->state == LS_MSG_SENDING ? '.'
                     : m->state == LS_MSG_HEARD   ? '*' : '>';
            }
            printf("  %c %s%s\n", mark, m->text,
                   m->state == LS_MSG_HEARD ? "   [relayed]" : "");
        }
    }

    /* Fetched once, outside the loop: it was being rebuilt on every
       iteration, and it is 272 bytes on a caller stack that has already
       been overflowed twice (, ). */
    ls_mesh_chan_t chans[LS_MESH_MAX_CHANNELS];
    ls_mesh_channels(chans, LS_MESH_MAX_CHANNELS);
    for (int i = 0; i < LS_MESH_MAX_CHANNELS; i++) {
        if (!s_chan_ready[i] && i) continue;
        printf("mesh: channel %d %-10s %s\n", i,
               chans[i].name[0] ? chans[i].name : "(unnamed)",
               i == s_chan_active ? "<- sending here" : "");
    }

    printf("mesh: auto listen %s, auto transmit %s\n",
           s_auto_listen ? "on" : "off",
           s_auto_tx ? "ON - this board can emit from boot" : "off");

    const ls_lora_cfg_t *c = ML()->cfg();
    if (c)
        printf("mesh: %.4f MHz SF%u BW%lu CR4/%u sync 0x%02X\n",
               c->freq_hz / 1e6, (unsigned)c->sf, (unsigned long)c->bw_hz,
               (unsigned)c->cr, (unsigned)c->sync_word);

    if (ls_mesh_radio_stored())
        printf("mesh: these are STORED settings and override the built-in "
               "defaults - 'mesh radio default' to go back to them\n");
}

/* True when any field of the stored blob is set, which is what makes
   ls_mesh_start prefer it over the compiled default. */
extern "C" bool ls_mesh_radio_stored(void)
{
    return s_radio_stored;
}

extern "C" esp_err_t ls_mesh_radio_default(void)
{
    if (s_task && xTaskGetCurrentTaskHandle() != s_task)
        return mesh_call([&]() -> int { return ls_mesh_radio_default(); });
    if (radio_away() || s_on_air || ML()->fsk_active())
        return ESP_ERR_INVALID_STATE;
    memset(&s_radio_cfg, 0, sizeof(s_radio_cfg));
    esp_err_t err = save_setting_blob("radio", &s_radio_cfg,
                                      sizeof(s_radio_cfg));
    if (err == ESP_OK) err = save_setting_u8("radiovalid", 0);
    if (err != ESP_OK) return err;
    s_radio_stored = false;

    ls_lora_cfg_t lc;
    ls_lora_cfg_default(&lc);
    err = ML()->configure(&lc);
    if (err == ESP_OK) mesh_cfg_applied(&lc);
    if (err == ESP_OK) err = mesh_receive();
    return err;
}

#else  /* board has no LoRa */

extern "C" ls_inspect_state_t ls_mesh_inspect_request(const char *, ls_inspect_kind_t, const uint8_t *, uint8_t, uint8_t) { return LS_INSPECT_NOT_PERMITTED; }
extern "C" void ls_mesh_inspect_get(ls_inspect_tracker_t *o) { if(o) ls_inspect_init(o); }
extern "C" void ls_mesh_inspect_set_options(ls_inspect_options_t) {}
extern "C" ls_inspect_state_t ls_mesh_inspect_login(const char *, const char *) { return LS_INSPECT_NOT_PERMITTED; }
extern "C" bool ls_mesh_telem_allowed(const char *) { return false; }
extern "C" int ls_mesh_telem_allow_count(void) { return 0; }
extern "C" esp_err_t ls_mesh_telem_allow(const char *, bool) { return ESP_ERR_NOT_SUPPORTED; }

extern "C" esp_err_t ls_mesh_start(void) { return ESP_ERR_NOT_SUPPORTED; }
extern "C" esp_err_t ls_mesh_stop(void) { return ESP_OK; }
extern "C" bool ls_mesh_running(void) { return false; }
extern "C" bool ls_mesh_listen_only(void) { return false; }
extern "C" void ls_mesh_set_tx(bool on) { (void)on; }
extern "C" bool ls_mesh_tx_enabled(void) { return false; }
extern "C" void ls_mesh_get_stats(ls_mesh_stats_t *o) { if (o) memset(o, 0, sizeof(*o)); }
extern "C" esp_err_t ls_mesh_advertise(void) { return ESP_ERR_NOT_SUPPORTED; }

extern "C" int ls_mesh_peers(ls_mesh_peer_t *o, int m) { (void)o; (void)m; return 0; }
extern "C" int ls_mesh_peers_snapshot(ls_mesh_peer_t *, int) { return 0; }
extern "C" esp_err_t ls_mesh_add_contact(const char *h, const char *n)
{ (void)h; (void)n; return ESP_ERR_NOT_SUPPORTED; }
extern "C" int ls_mesh_messages(ls_mesh_msg_t *o, int m) { (void)o; (void)m; return 0; }
extern "C" int ls_mesh_scope(float *o, int m) { (void)o; (void)m; return 0; }
extern "C" int ls_mesh_channels(ls_mesh_chan_t *o, int m) { (void)o; (void)m; return 0; }
extern "C" int ls_mesh_channel_active(void) { return 0; }
extern "C" esp_err_t ls_mesh_set_channel_active(int i) { (void)i; return ESP_ERR_NOT_SUPPORTED; }
extern "C" esp_err_t ls_mesh_set_channel(int i, const char *n, const char *p)
{ (void)i; (void)n; (void)p; return ESP_ERR_NOT_SUPPORTED; }
extern "C" const char *ls_mesh_band_name(int b) { (void)b; return "-"; }
extern "C" int ls_mesh_band_current(void) { return 0; }
extern "C" esp_err_t ls_mesh_set_band(int b) { (void)b; return ESP_ERR_NOT_SUPPORTED; }
extern "C" bool ls_mesh_radio_stored(void) { return false; }
extern "C" esp_err_t ls_mesh_radio_default(void) { return ESP_ERR_NOT_SUPPORTED; }
extern "C" bool ls_mesh_auto_listen(void) { return false; }
extern "C" bool ls_mesh_auto_tx(void) { return false; }
extern "C" esp_err_t ls_mesh_set_auto(bool l, bool t) { (void)l; (void)t; return ESP_ERR_NOT_SUPPORTED; }
extern "C" void ls_mesh_boot(void) {}
extern "C" int ls_mesh_primary(void) { return 0; }
extern "C" esp_err_t ls_mesh_set_primary(int p) { (void)p; return ESP_ERR_NOT_SUPPORTED; }
extern "C" int ls_mesh_share_cmd(int argc, char **argv) { (void)argc; (void)argv; return 1; }
extern "C" uint32_t ls_mesh_msg_seq(void) { return 0; }
extern "C" uint32_t ls_mesh_incoming_seq(void) { return 0; }
extern "C" const char *ls_mesh_name(void) { return "LakeShark"; }
extern "C" esp_err_t ls_mesh_set_name(const char *n) { (void)n; return ESP_ERR_NOT_SUPPORTED; }
extern "C" void ls_mesh_get_radio(ls_mesh_radio_t *o) { if (o) memset(o, 0, sizeof(*o)); }
extern "C" esp_err_t ls_mesh_set_radio(const ls_mesh_radio_t *c) { (void)c; return ESP_ERR_NOT_SUPPORTED; }
extern "C" esp_err_t ls_mesh_send_text(const char *t) { (void)t; return ESP_ERR_NOT_SUPPORTED; }
extern "C" esp_err_t ls_mesh_send_text_on(int c, const char *t) { (void)c; (void)t; return ESP_ERR_NOT_SUPPORTED; }
extern "C" esp_err_t ls_mesh_send_dm(int i, const char *t) { (void)i; (void)t; return ESP_ERR_NOT_SUPPORTED; }
extern "C" esp_err_t ls_mesh_send_dm_id(const char *i, const char *t)
{ (void)i; (void)t; return ESP_ERR_NOT_SUPPORTED; }
extern "C" bool ls_mesh_queue_dm(const char *i, const char *t)
{ (void)i; (void)t; return false; }
extern "C" int ls_mesh_dm_state(const char *i,const char *t)
{ (void)i; (void)t; return -1; }
extern "C" bool ls_mesh_peer_known(const char *i) { (void)i; return false; }
extern "C" int ls_mesh_forget_peer(const char *i) { (void)i; return 0; }
extern "C" int ls_mesh_events(ls_mesh_event_t *o, int m) { (void)o; (void)m; return 0; }
extern "C" uint32_t ls_mesh_event_seq(void) { return 0; }
extern "C" void ls_mesh_diagnostics(void) { printf("mesh: board has no LoRa radio\n"); }

extern "C" uint32_t ls_mesh_now(void) { return 0; }
extern "C" bool ls_mesh_peer_at(int rank, ls_mesh_peer_t *out)
{ (void)rank; (void)out; return false; }
extern "C" bool ls_mesh_radio_hold(bool on) { (void)on; return false; }
extern "C" void ls_mesh_radio_hold_end(void *) { }
extern "C" bool ls_mesh_radio_held(void) { return false; }
extern "C" bool ls_mesh_radio_hold_bg(bool on) { (void)on; return false; }
extern "C" bool ls_mesh_radio_hold_svc(bool on) { (void)on; return false; }
extern "C" bool ls_mesh_radio_held_svc(void) { return false; }
extern "C" bool ls_mesh_radio_svc_yield(void) { return false; }
extern "C" bool ls_mesh_radio_wanted(void) { return false; }
extern "C" void ls_mesh_radio_front(bool on) { (void)on; }
extern "C" void ls_mesh_radio_bg_allow(bool on) { (void)on; }
extern "C" bool ls_mesh_radio_bg(void) { return false; }
extern "C" void ls_mesh_radio_block(bool on) { (void)on; }
extern "C" bool ls_mesh_radio_blocked(void) { return false; }
extern "C" int  ls_mesh_sightings(void) { return 0; }
extern "C" bool ls_mesh_sight_clear(void) { return false; }

#endif
