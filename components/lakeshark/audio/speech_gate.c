#include "speech_gate.h"

#include <string.h>

/* How long the same words stay unsaid, and how long news may wait. An urgent
   line is repeated sooner than a routine one and kept longer. */
static const uint32_t REPEAT_MS[SPEAK_RANK_COUNT] = { 120000, 60000, 30000 };
static const uint32_t STALE_MS[SPEAK_RANK_COUNT]  = {  10000, 30000, 120000 };

static uint32_t age(uint32_t now, uint32_t then) { return now - then; }   /* across wraparound */

static uint32_t hash_of(const char *s)
{
    uint32_t h = 2166136261u;
    for (; *s; s++) h = (h ^ (uint8_t)(*s >= 'A' && *s <= 'Z' ? *s + 32 : *s)) * 16777619u;
    return h;
}

int speech_fix_change(speech_field_t *s, bool running, bool fixed)
{
    if (!running) { s->fix = false; s->different = 0; return 0; }
    if (s->fix == fixed) { s->different = 0; return 0; }
    if (++s->different < 3) return 0;
    s->fix = fixed;
    s->different = 0;
    return fixed ? 1 : -1;
}

int speech_battery_change(speech_field_t *s, bool powered, int percent)
{
    if (percent < 0 || percent > 100) return 0;
    if (powered || percent >= 20) { s->battery = 0; return 0; }
    const int level = percent <= 5 ? 2 : percent <= 15 ? 1 : 0;
    if (level <= s->battery) return 0;
    s->battery = (uint8_t)level;
    return level;
}

uint32_t speech_gate_defaults(void)
{
    return 0;   /* Additional announcements are opt-in. */
}

void speech_gate_init(speech_gate_t *g, uint32_t on)
{
    memset(g, 0, sizeof(*g));
    g->on = on;
}

bool speech_gate_is_on(const speech_gate_t *g, speak_kind_t k)
{
    return (unsigned)k < SPEAK_KIND_COUNT && (g->on >> k & 1u);
}

void speech_gate_set(speech_gate_t *g, speak_kind_t k, bool on)
{
    if ((unsigned)k >= SPEAK_KIND_COUNT) return;
    if (on) { g->on |= 1u << k; return; }
    g->on &= ~(1u << k);
    for (int i = 0; i < SPEECH_GATE_WAIT; i++) if (g->wait[i].kind == k) g->wait[i].used = false;
}

static void drop_stale(speech_gate_t *g, uint32_t now)
{
    for (int i = 0; i < SPEECH_GATE_WAIT; i++) {
        speak_item_t *w = &g->wait[i];
        if (w->used && age(now, w->at_ms) > STALE_MS[w->rank]) w->used = false;
    }
}

speak_result_t speech_gate_offer(speech_gate_t *g, speak_kind_t k, speak_rank_t rank,
                                 const char *text, uint32_t now, bool muted)
{
    if (!text || !*text || (unsigned)k >= SPEAK_KIND_COUNT || (unsigned)rank >= SPEAK_RANK_COUNT) return SPEAK_NOTHING;
    if (!speech_gate_is_on(g, k)) return SPEAK_OFF;
    if (muted) return SPEAK_MUTED;
    drop_stale(g, now);

    /* A new fix makes a queued loss obsolete, even when the fix itself
       is a repeat. Never read stale status after the radio goes quiet. */
    if (k == SPEAK_GPS || k == SPEAK_TRACK || k == SPEAK_BATTERY)
        for (int i = 0; i < SPEECH_GATE_WAIT; i++)
            if (g->wait[i].kind == k && strcmp(g->wait[i].text, text)) g->wait[i].used = false;
    const uint32_t h = hash_of(text);
    for (int i = 0; i < SPEECH_GATE_SAID; i++)
        if (g->said[i].used && g->said[i].hash == h && age(now, g->said[i].at_ms) < REPEAT_MS[rank]) return SPEAK_REPEAT;

    speak_item_t *at = NULL, *least = NULL;
    for (int i = 0; i < SPEECH_GATE_WAIT; i++) {
        speak_item_t *w = &g->wait[i];
        if (!w->used) { if (!at) at = w; continue; }
        if (hash_of(w->text) == h) {                          /* waiting already: it may only gain rank */
            if (rank > w->rank) w->rank = (uint8_t)rank;
            return SPEAK_REPEAT;
        }
        if (!least || w->rank < least->rank || (w->rank == least->rank && (int32_t)(w->order - least->order) < 0)) least = w;
    }
    if (!at) {
        /* Full: the oldest of the least important makes room. For an equal rank the newer news wins. */
        if (least->rank > rank) return SPEAK_FULL;
        at = least;
    }
    size_t n = strlen(text);
    if (n >= sizeof(at->text)) {
        n = sizeof(at->text) - 1;
        while (n && text[n] != ' ') n--;
        if (!n) return SPEAK_NOTHING;
    }
    memcpy(at->text, text, n);
    at->text[n] = 0;
    at->at_ms = now;
    at->order = g->order++;
    at->kind = (uint8_t)k;
    at->rank = (uint8_t)rank;
    at->used = true;
    return SPEAK_WAITS;
}

bool speech_gate_take(speech_gate_t *g, const speech_gate_now_t *s, uint32_t now,
                      speak_item_t *out, speech_gate_do_t *how)
{
    if (s->muted) {                                           /* muted means nothing, not later */
        for (int i = 0; i < SPEECH_GATE_WAIT; i++) g->wait[i].used = false;
        return false;
    }
    drop_stale(g, now);
    speak_item_t *best = NULL;
    for (int i = 0; i < SPEECH_GATE_WAIT; i++) {
        speak_item_t *w = &g->wait[i];
        if (!w->used) continue;
        if (!best || w->rank > best->rank || (w->rank == best->rank && (int32_t)(w->order - best->order) < 0)) best = w;
    }
    if (!best) return false;
    if (s->live && best->rank < SPEAK_URGENT) return false;   /* the radio comes first */
    const bool cut = s->speaking >= 0;
    if (cut && !(best->rank == SPEAK_URGENT && s->speaking < SPEAK_URGENT)) return false;

    *out = *best;
    best->used = false;
    *how = (speech_gate_do_t){ .lower = s->live, .cut = cut };
    g->said[g->said_next].hash = hash_of(out->text);
    g->said[g->said_next].at_ms = now;
    g->said[g->said_next].used = true;
    g->said_next = (uint8_t)((g->said_next + 1) % SPEECH_GATE_SAID);
    return true;
}

int speech_gate_waiting(const speech_gate_t *g)
{
    int n = 0;
    for (int i = 0; i < SPEECH_GATE_WAIT; i++) n += g->wait[i].used;
    return n;
}
