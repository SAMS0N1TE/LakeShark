#include "ls_talk.h"

#include <string.h>

#include "esp_attr.h"
#include "esp_timer.h"

EXT_RAM_BSS_ATTR static ls_talk_t s_log[LS_TALK_MAX];
static uint16_t s_head, s_n, s_serial;
static uint32_t s_seq;

#define P25_GAP_MS LS_TALK_P25_GAP_MS

uint32_t ls_talk_now(void) { return (uint32_t)(esp_timer_get_time() / 1000); }
int ls_talk_count(void) { return s_n; }
uint32_t ls_talk_seq(void) { return s_seq; }
void ls_talk_clear(void) { s_head = s_n = 0; s_seq++; }

EXT_RAM_BSS_ATTR static ls_talk_air_t s_air[LS_TALK_AIR];
static uint16_t s_air_head, s_air_n;
static uint32_t s_air_hz, s_air_syncs, s_air_ms;
static uint8_t s_air_sys;

void ls_talk_air_note(unsigned sys, uint32_t hz, float level, uint32_t syncs, const uint8_t voice[2])
{
    const uint32_t now = ls_talk_now();
    /* Another channel or receiver is another minute. A P25 receiver hopping
       after a call stays on one system, so only the system starts it over. */
    if (sys != s_air_sys || (sys != LS_TALK_P25 && hz != s_air_hz) || now - s_air_ms > 1000u) { s_air_n = 0; s_air_sys = (uint8_t)sys; s_air_syncs = syncs; }
    s_air_hz = hz;
    s_air_ms = now;
    const uint32_t more = syncs - s_air_syncs;
    s_air_syncs = syncs;
    level = level < 0 ? 0 : level > 1 ? 1 : level;
    s_air[s_air_head] = (ls_talk_air_t){(uint8_t)(level * 100.0f + 0.5f), (uint8_t)(more > 0x80000000u ? 0 : more > 255u ? 255u : more),
                                        {voice ? voice[0] : 0, voice ? voice[1] : 0}};
    s_air_head = (uint16_t)((s_air_head + 1) % LS_TALK_AIR);
    if (s_air_n < LS_TALK_AIR) s_air_n++;
}
const ls_talk_air_t *ls_talk_air_at(unsigned sys, int back, uint32_t *hz)
{
    if (sys != s_air_sys || back < 0 || back >= s_air_n) return NULL;
    if (hz) *hz = s_air_hz;
    return &s_air[(s_air_head + LS_TALK_AIR - 1 - back) % LS_TALK_AIR];
}

EXT_RAM_BSS_ATTR static uint8_t s_bin[LS_TALK_KIND_BINS][LS_TALK_KINDS];
EXT_RAM_BSS_ATTR static uint32_t s_kind[LS_TALK_KINDS];
static uint32_t s_bin_ms, s_kind_ms;
static uint8_t s_bin_head, s_bin_n, s_bin_sys;

void ls_talk_kinds_note(unsigned sys, const uint32_t total[LS_TALK_KINDS])
{
    const uint32_t now = ls_talk_now();
    if (sys != s_bin_sys || !s_bin_n || now - s_kind_ms > 2u * LS_TALK_KIND_MS) {
        memset(s_bin, 0, sizeof(s_bin));
        memcpy(s_kind, total, sizeof(s_kind));
        s_bin_sys = (uint8_t)sys; s_bin_head = 0; s_bin_n = 1; s_bin_ms = now;
    }
    s_kind_ms = now;
    while (now - s_bin_ms >= LS_TALK_KIND_MS) {
        s_bin_ms += LS_TALK_KIND_MS;
        s_bin_head = (uint8_t)((s_bin_head + 1) % LS_TALK_KIND_BINS);
        memset(s_bin[s_bin_head], 0, sizeof(s_bin[0]));
        if (s_bin_n < LS_TALK_KIND_BINS) s_bin_n++;
    }
    for (int k = 0; k < LS_TALK_KINDS; k++) {
        /* A count that went back was started over by its receiver. */
        const uint32_t more = total[k] >= s_kind[k] ? total[k] - s_kind[k] : total[k], sum = s_bin[s_bin_head][k] + (more > 255u ? 255u : more);
        s_bin[s_bin_head][k] = (uint8_t)(sum > 255u ? 255u : sum);
        s_kind[k] = total[k];
    }
}
const uint8_t *ls_talk_kinds_at(unsigned sys, int back)
{
    if (sys != s_bin_sys || back < 0 || back >= s_bin_n) return NULL;
    return s_bin[(s_bin_head + LS_TALK_KIND_BINS - back) % LS_TALK_KIND_BINS];
}
uint32_t ls_talk_kind_total(unsigned sys, unsigned kind) { return sys == s_bin_sys && kind < LS_TALK_KINDS ? s_kind[kind] : 0; }

static ls_talk_t *at(int back)
{
    if (back < 0 || back >= s_n) return NULL;
    return &s_log[(s_head + LS_TALK_MAX - 1 - back) % LS_TALK_MAX];
}
const ls_talk_t *ls_talk_at(int back) { return at(back); }

bool ls_talk_live(const ls_talk_t *t, uint32_t now_ms)
{
    return t && !(t->flags & LS_TALK_MOVED) && now_ms - t->last_ms <= (t->sys == LS_TALK_P25 ? P25_GAP_MS : 1500u);
}

void ls_talk_note(const ls_talk_t *t, uint32_t gap_ms)
{
    ls_talk_t *e = NULL, *k;
    /* Open entries are among the newest: a site has a few dozen channels. */
    for (int i = 0; i < 40 && !e && (k = at(i)); i++)
        if (k->sys == t->sys && k->slot == t->slot && k->tg == t->tg && k->hz == t->hz && !(k->flags & LS_TALK_MOVED) &&
            (!k->unit || !t->unit || k->unit == t->unit) &&
            (int32_t)(t->start_ms - k->last_ms) <= (int32_t)gap_ms && (int32_t)(t->last_ms - k->start_ms) >= 0) e = k;
    if (!e) {
        /* A P25 site carries a talkgroup on one channel: granted another, the
           call on the first is over, however short a time ago it was heard. */
        for (int i = 0; t->sys == LS_TALK_P25 && i < 40 && (k = at(i)); i++)
            if (k->sys == t->sys && k->tg == t->tg && k->hz != t->hz && (int32_t)(t->start_ms - k->last_ms) >= 0) k->flags |= LS_TALK_MOVED;
        e = &s_log[s_head];
        s_head = (uint16_t)((s_head + 1) % LS_TALK_MAX);
        if (s_n < LS_TALK_MAX) s_n++;
        *e = *t;
        e->serial = ++s_serial;
        s_seq++;
        return;
    }
    if ((int32_t)(t->last_ms - e->last_ms) > 0) { e->last_ms = t->last_ms; s_seq++; }
    if (t->unit) e->unit = t->unit;
    e->flags |= t->flags;
    if (t->quality != LS_TALK_NO_QUALITY) e->quality = t->quality;
    if (t->name[0]) memcpy(e->name, t->name, sizeof(e->name));
}
