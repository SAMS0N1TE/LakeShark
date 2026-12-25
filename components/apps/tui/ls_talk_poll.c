/* What fills the talk log (ls_talk.h): P25 and DMR as their receivers publish
   them. Reads only; nothing here runs in a decoder. */
#include "ls_talk.h"

#include <string.h>

#include "dmr_watch.h"
#include "esp_attr.h"
#include "nxdn_watch.h"
#include "p25_health.h"
#include "p25_state.h"
#include "p25_tg_observed.h"
#include "screens/main/p25_calls_live.h"

#define P25_GAP_MS LS_TALK_P25_GAP_MS

EXT_RAM_BSS_ATTR static p25_tg_observed_snapshot_t s;   /* the UI task's copy */

static void poll_p25(uint32_t now)
{
    static uint32_t gen, ok0, bad0;
    static uint16_t on_tg;
    if (!p25_tg_observed_read(&s) || s.generation == gen) return;
    gen = s.generation;
    uint16_t tg = 0;
    uint32_t unit = 0, ms = 0;
    bool on = false;
    p25_calls_live_now(&tg, &unit, &on, &ms);
    if (!on) tg = 0;
    const uint32_t ok = (uint32_t)P25.dsd_bch_ok_count, bad = (uint32_t)P25.dsd_bch_fail_count;
    if (tg != on_tg) { on_tg = tg; ok0 = ok; bad0 = bad; }
    for (int i = 0; i < s.count; i++) {
        const p25_tg_observed_row_t *r = &s.rows[i];
        if (!r->talkgroup || now - r->last_seen_ms > P25_GAP_MS) continue;
        /* A row is a talkgroup on a channel. After it moved both are fresh for
           a while; who talks now belongs to the later one alone. */
        bool old = false;
        for (int k = 0; k < s.count && !old; k++)
            old = s.rows[k].talkgroup == r->talkgroup && now - s.rows[k].last_seen_ms < now - r->last_seen_ms;
        if (old) continue;
        ls_talk_t t = {.start_ms = r->last_seen_ms, .last_ms = r->last_seen_ms, .tg = r->talkgroup,
                       .hz = (uint32_t)r->channel_hz, .sys = LS_TALK_P25, .quality = LS_TALK_NO_QUALITY};
        if (P25.grant_observed.talkgroup == r->talkgroup) {
            t.unit = P25.grant_observed.source;
            if (P25.grant_observed.service_options & 0x40) t.flags |= LS_TALK_ENC;
            if (P25.grant_observed.service_options & 0x80) t.flags |= LS_TALK_EMERGENCY;
        }
        if (tg && r->talkgroup == tg) {
            t.unit = unit;
            t.flags = LS_TALK_HEARD | (P25.p25_enc_muted ? LS_TALK_ENC : 0);
            const uint32_t good = ok - ok0, all = good + (bad - bad0);
            if (all >= 8 && all < 1000000u) t.quality = (uint8_t)(good * 100u / all);
            if (P25.p25_lcw_alias_ready) memcpy(t.name, P25.p25_lcw_alias, strnlen(P25.p25_lcw_alias, sizeof(t.name) - 1));
        }
        ls_talk_note(&t, P25_GAP_MS);
    }
}

static void poll_dmr(uint32_t now)
{
    EXT_RAM_BSS_ATTR static dmr_watch_t w;
    if (!dmr_watch_get(&w)) return;
    for (unsigned i = 0; i < 2; i++) {
        const dmr_call_t *c = &w.call[i];
        if (!c->have_lc || !c->start_us) continue;
        const uint32_t last = (uint32_t)(c->last_us / 1000), start = (uint32_t)(c->start_us / 1000);
        if (now - last > 4000u) continue;
        ls_talk_t t = {.start_ms = start, .last_ms = last, .tg = c->lc.destination, .unit = c->lc.source,
                       .hz = s_tune_freq_hz, .sys = LS_TALK_DMR, .slot = (uint8_t)(i + 1), .quality = LS_TALK_NO_QUALITY,
                       .flags = (uint8_t)(LS_TALK_HEARD | (c->encrypted ? LS_TALK_ENC : 0) | (c->group ? 0 : LS_TALK_DIRECT))};
        /* A voice burst every 60 ms is a call received whole. */
        if (last - start >= 600u) {
            const uint32_t got = c->voice_bursts * 6000u / (last - start);
            t.quality = (uint8_t)(got > 100u ? 100u : got);
        }
        strncpy(t.name, c->alias.text, sizeof(t.name) - 1);
        ls_talk_note(&t, 0);
    }
}

/* P25's control messages by kind. Every message is in one: what the parser
   does not count by name (channel plans, clock, services) is OTHER. */
static void kinds_p25(void)
{
    EXT_RAM_BSS_ATTR static p25_health_snapshot_t h;
    static uint32_t seen;
    if (!p25_health_read(&h)) return;
    if (h.sequence == seen && ls_talk_kinds_at(LS_TALK_P25, 0)) return;     /* once a second */
    seen = h.sequence;
    uint32_t t[LS_TALK_KINDS] = {0};
    for (int i = 0; i < s.count; i++) t[LS_TALK_K_GRANT] += s.rows[i].hits;     /* as poll_p25 read them */
    t[LS_TALK_K_UNIT] = h.msg_units; t[LS_TALK_K_SITE] = h.msg_site;
    t[LS_TALK_K_DATA] = h.msg_data; t[LS_TALK_K_MAKER] = h.tsbk_vendor;
    uint32_t named = 0;
    for (int k = 0; k < LS_TALK_K_OTHER; k++) named += t[k];
    t[LS_TALK_K_OTHER] = h.tsbk_valid > named ? h.tsbk_valid - named : 0;
    ls_talk_kinds_note(LS_TALK_P25, t);
}
static void kinds_dmr(const dmr_watch_t *w)
{
    /* Calls named, speech, control, data; the rest are bursts that said nothing of theirs. */
    uint32_t t[LS_TALK_KINDS] = {[LS_TALK_K_GRANT] = w->lc_ok + w->lc_fixed + w->emb_lc_ok, [LS_TALK_K_UNIT] = w->voice_bursts,
                                 [LS_TALK_K_SITE] = w->csbk_ok, [LS_TALK_K_DATA] = w->data_hdr_ok};
    ls_talk_kinds_note(LS_TALK_DMR, t);
}

void ls_talk_poll(unsigned sys)
{
    static uint32_t due;
    const uint32_t now = ls_talk_now();
    if ((int32_t)(now - due) < 0) return;
    /* On a beat, so that four samples are a second whatever a frame takes. */
    due = now - due < 250u ? due + 250u : now + 250u;
    poll_p25(now);
    poll_dmr(now);
    uint32_t syncs = (uint32_t)P25.dsd_sync_count;
    uint8_t voice[2] = {0};
    if (sys == LS_TALK_DMR) {
        EXT_RAM_BSS_ATTR static dmr_watch_t w;
        static uint32_t had[2];
        syncs = dmr_watch_get(&w) ? w.bursts : 0;
        for (int i = 0; i < 2; i++) {
            const uint32_t n = w.call[i].voice_bursts, more = n >= had[i] ? n - had[i] : n;
            had[i] = n;
            voice[i] = (uint8_t)(more > 255u ? 255u : more);
        }
        kinds_dmr(&w);
    }
    else if (sys == LS_TALK_NXDN) { EXT_RAM_BSS_ATTR static nxdn_watch_t w; syncs = nxdn_watch_get(&w) ? w.syncs : 0; }
    else kinds_p25();
    ls_talk_air_note(sys, s_tune_freq_hz, P25.iq_level, syncs, voice);
}
