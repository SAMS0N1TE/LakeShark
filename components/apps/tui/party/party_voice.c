#include "party_voice.h"
#include "party_codec.h"
#include "party_io.h"
#include <stdlib.h>
#include <string.h>

#ifdef ESP_PLATFORM
#include "esp_attr.h"
#include "freertos/FreeRTOS.h"
static portMUX_TYPE snapshot_lock = portMUX_INITIALIZER_UNLOCKED;
#define SNAP_LOCK() portENTER_CRITICAL(&snapshot_lock)
#define SNAP_UNLOCK() portEXIT_CRITICAL(&snapshot_lock)
#else
#define SNAP_LOCK() ((void)0)
#define SNAP_UNLOCK() ((void)0)
#define EXT_RAM_BSS_ATTR
#endif

#define JITTER_MS 150
#define HOLD_MS 300
#define PRESS_MS 30000
#define SLOTS 20

typedef struct {
    bool used;
    uint16_t seq;
    party_ima_t ima;
    uint8_t data[PARTY_VOICE_BYTES];
} slot_t;

static EXT_RAM_BSS_ATTR struct {
    party_voice_stats_t stats;
    bool tx, rx, heard, ended, held, announced;
    const char *error;
    uint8_t who, bytes;
    uint16_t talk, seq, limit;
    uint32_t began, last, due;
    uint16_t finished[256];
    bool finished_valid[256];
    party_ima_t encoder;
    slot_t slots[SLOTS];
    int16_t pcm[PARTY_VOICE_BYTES * 2];
    uint8_t encoded[PARTY_VOICE_BYTES];
    int16_t *clip;
    unsigned remaining, offset;
} V;
static uint16_t next_talk;
static party_voice_stats_t published = { .state = PARTY_VOICE_UNAVAILABLE, .why = "join a party" };
static void publish(uint32_t now);

static const char *unavailable(void)
{
    const party_t *p = party_state();
    if (!p || !p->running) return "join a party";
    if (p->prof.mode == PARTY_MODE_LONG) return "LoRa in LONG is too slow for voice";
    if (!p->link_up || !p->link.up || p->link.why) return "radio unavailable";
    if (p->link.bulk_via == PARTY_VIA_LORA) return "no common fast radio mode";
    if (p->link.mtu < PARTY_VOICE_OVERHEAD + 40) return "link MTU too small";
    return NULL;
}

static int period(void) { return V.bytes / 4; }

static bool emit(int type)
{
    party_voice_msg_t v = { .talk = V.talk, .seq = V.seq, .codec = PARTY_IMA8,
        .bytes = V.bytes, .predictor = V.encoder.predictor, .index = V.encoder.index };
    if (type == PARTY_TALK_FRAME) {
        party_ima_encode(&V.encoder, V.pcm, V.encoded, V.bytes);
        v.data = V.encoded;
    }
    return party_voice_emit(type, &v);
}

static void finish(bool announce)
{
    if (V.tx && announce && V.announced) emit(PARTY_TALK_END);
    if (V.rx) {
        V.finished_valid[V.who] = true;
        V.finished[V.who] = V.talk;
    }
    if (V.rx || (V.tx && !V.clip)) party_io_voice_end();
    free(V.clip);
    V.clip = NULL;
    V.tx = V.rx = false;
    V.stats.mic_level = V.stats.rx_level = 0;
}

void party_voice_reset(void)
{
    finish(false);
    memset(&V, 0, sizeof(V));
    next_talk = party_io_random();
    publish(party_io_ms());
}

static party_voice_state_t start(int16_t *clip, unsigned samples)
{
    uint32_t now = party_io_ms();
    V.error = NULL;
    if (unavailable()) return PARTY_VOICE_UNAVAILABLE;
    if (V.tx) return clip ? PARTY_VOICE_BUSY : PARTY_VOICE_TALKING;
    if (V.rx && now - V.last >= HOLD_MS && V.seq >= V.limit) finish(false);
    if (V.rx || (V.heard && now - V.last < HOLD_MS)) return PARTY_VOICE_BUSY;
    if (!(party_io_voice_caps() & PARTY_CAP_TALK)) {
        V.error = "receive only: no microphone";
        return PARTY_VOICE_UNAVAILABLE;
    }
    if (V.held) return PARTY_VOICE_BUSY;
    if (!clip && !party_io_voice_begin(true)) {
        V.error = "audio busy";
        return PARTY_VOICE_UNAVAILABLE;
    }
    const party_t *p = party_state();
    int bytes = p->link.mtu - PARTY_VOICE_OVERHEAD;
    V.bytes = bytes < PARTY_VOICE_BYTES ? bytes & ~3 : PARTY_VOICE_BYTES;
    V.tx = true;
    V.held = !clip;
    V.clip = clip;
    V.remaining = samples;
    V.offset = V.seq = 0;
    V.encoder = (party_ima_t){0};
    V.talk = ++next_talk;
    V.who = p->me;
    V.began = now;
    V.due = now + period();
    V.announced = clip && emit(PARTY_TALK_START);
    V.stats.latency_ms = JITTER_MS + period();
    return PARTY_VOICE_TALKING;
}

party_voice_state_t party_voice_clip(int16_t *clip, unsigned samples)
{
    party_io_lock();
    party_voice_state_t state = start(clip, samples);
    publish(party_io_ms());
    party_io_unlock();
    return state;
}

party_voice_state_t party_ptt_down(void) { return party_voice_clip(NULL, 0); }

void party_ptt_up(void)
{
    party_io_lock();
    if (V.tx) finish(true);
    V.held = false;
    V.error = NULL;
    publish(party_io_ms());
    party_io_unlock();
}

static void publish(uint32_t now)
{
    party_voice_stats_t view = V.stats;
    const party_t *p = party_state();
    if (p && p->running) {
        view.voice_air_ms = p->link.voice_air_ms;
        view.sent = p->link.voice_frames_tx;
        view.tx_dropped += p->link.voice_expired;
    }
    view.why = unavailable();
    view.talker = V.who;
    if (view.why) view.state = PARTY_VOICE_UNAVAILABLE;
    else if (V.tx) {
        uint32_t elapsed = now - V.began;
        view.seconds_left = elapsed < PRESS_MS ? (PRESS_MS - elapsed + 999) / 1000 : 0;
        view.state = PARTY_VOICE_TALKING;
    } else if (V.rx) view.state = PARTY_VOICE_LISTENING;
    else if (V.error) { view.state = PARTY_VOICE_UNAVAILABLE; view.why = V.error; }
    else if (V.held || (V.heard && now - V.last < HOLD_MS)) {
        view.state = PARTY_VOICE_BUSY;
        view.why = V.held ? "release PTT" : "channel busy";
    } else {
        view.talker = 0;
        view.why = !(party_io_voice_caps() & PARTY_CAP_TALK) ? "receive only: no microphone" : NULL;
        view.state = view.why ? PARTY_VOICE_UNAVAILABLE : PARTY_VOICE_IDLE;
    }
    SNAP_LOCK();
    published = view;
    SNAP_UNLOCK();
}

/* A screen frame never waits behind a card operation on the PARTY lock. */
void party_voice_stats(party_voice_stats_t *out)
{
    SNAP_LOCK();
    *out = published;
    SNAP_UNLOCK();
}

void party_voice_hear(const party_hdr_t *h, const party_voice_msg_t *m, uint32_t now)
{
    if (unavailable() || !(party_io_voice_caps() & PARTY_CAP_VOICE)) return;
    if (V.finished_valid[h->src] && V.finished[h->src] == m->talk) return;
    bool same = V.rx && h->src == V.who && m->talk == V.talk;
    if (!same) {
        if (h->type == PARTY_TALK_END) return;
        if ((V.tx || (V.rx && h->src != V.who && now - V.last < HOLD_MS)) &&
            h->src >= V.who) {
            if (V.tx) { V.heard = true; V.last = now; }
            return;
        }
        if (V.rx && h->src == V.who && (int16_t)(m->talk - V.talk) <= 0) return;
        const party_link_ops_t *link = party_io_link();
        if (V.tx && link->quiet) link->quiet();
        finish(false);
        if (!party_io_voice_begin(false)) return;
        V.rx = true;
        V.ended = false;
        V.error = NULL;
        V.who = h->src;
        V.talk = m->talk;
        V.bytes = m->bytes;
        V.seq = V.limit = m->seq;
        V.due = now + JITTER_MS;
        V.began = now;
        memset(V.slots, 0, sizeof(V.slots));
        memset(V.pcm, 0, sizeof(V.pcm));
        V.stats.latency_ms = JITTER_MS + period();
    }
    if (V.bytes != m->bytes) return;
    if (h->type == PARTY_TALK_START && same) return;
    if (m->seq < V.seq) { V.stats.late++; return; }
    if (h->type == PARTY_TALK_END) {
        if (m->seq < V.limit || V.ended) return;
        V.limit = m->seq;
        V.ended = true;
    } else if (h->type == PARTY_TALK_FRAME) {
        if (V.ended && m->seq >= V.limit) return;
        /* A stalled receiver skips old audio instead of building up delay. */
        if (m->seq - V.seq >= SLOTS) {
            unsigned skipped = m->seq - V.seq;
            V.stats.lost += skipped;
            V.seq = m->seq;
            V.due = now;
            memset(V.slots, 0, sizeof(V.slots));
        }
        slot_t *s = &V.slots[m->seq % SLOTS];
        if (s->used && s->seq == m->seq) return;
        s->used = true;
        s->seq = m->seq;
        s->ima = (party_ima_t){m->predictor, m->index};
        memcpy(s->data, m->data, V.bytes);
        V.stats.received++;
        if (m->seq >= V.limit) V.limit = m->seq + 1;
    }
    V.last = now;
    V.heard = true;
}

static uint8_t level(const int16_t *pcm, int n)
{
    int peak = 0;
    for (int i = 0; i < n; i++) {
        int a = abs((int)pcm[i]);
        if (a > peak) peak = a;
    }
    return peak * 100 / 32768;
}

static void transmit(uint32_t now)
{
    int n = V.bytes * 2;
    if (V.clip) {
        unsigned take = V.remaining < (unsigned)n ? V.remaining : (unsigned)n;
        memcpy(V.pcm, V.clip + V.offset, take * sizeof(int16_t));
        memset(V.pcm + take, 0, (n - take) * sizeof(int16_t));
        V.offset += take;
        V.remaining -= take;
    } else {
        int got = party_io_voice_read(V.pcm, n);
        if (got < 0) {
            finish(true);
            V.error = "microphone unavailable";
            return;
        }
        if (!got) return;
    }
    if (!V.announced) { emit(PARTY_TALK_START); V.announced = true; }
    V.stats.mic_level = level(V.pcm, n);
    if (!emit(PARTY_TALK_FRAME)) V.stats.tx_dropped++;
    V.seq++;
    V.due += period();
    if ((int32_t)(now - V.due) >= period()) V.due = now + period();
    if (V.clip && !V.remaining) finish(true);
}

bool party_voice_tick(uint32_t now)
{
    if ((V.tx || V.rx) && unavailable()) finish(false);
    if (V.tx) {
        if (now - V.began >= PRESS_MS) {
            const party_link_ops_t *link = party_io_link();
            if (link->quiet) link->quiet();
            finish(true);
        }
        else if ((int32_t)(now - V.due) >= 0) transmit(now);
    } else if (V.rx && (int32_t)(now - V.due) >= 0) {
        if ((V.ended && V.seq >= V.limit) || now - V.last >= HOLD_MS + JITTER_MS ||
            (now - V.last >= HOLD_MS && V.seq >= V.limit) || now - V.began >= PRESS_MS + JITTER_MS + 100) finish(false);
        else if (V.seq < V.limit || !V.ended) {
            slot_t *s = &V.slots[V.seq % SLOTS];
            if (s->used && s->seq == V.seq) {
                party_ima_decode(s->ima, s->data, V.pcm, V.bytes);
                s->used = false;
            } else {
                V.stats.lost++;
                for (int i = 0; i < 2 * V.bytes; i++) V.pcm[i] /= 2;
            }
            V.stats.rx_level = level(V.pcm, 2 * V.bytes);
            party_io_voice_play(V.pcm, 2 * V.bytes);
            V.seq++;
            V.due += period();
        }
    }
    publish(now);
    return V.tx || V.rx;
}
