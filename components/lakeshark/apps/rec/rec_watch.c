#include "rec_watch.h"
#include "ls_lora.h"
#include <stddef.h>
#include <limits.h>
#include <string.h>

static uint32_t magnitude(int32_t v) { return v < 0 ? (uint32_t)(-(int64_t)v) : (uint32_t)v; }
int rec_watch_receiver_want(int visible_mode, int rec_mode, bool enabled)
{ return visible_mode < 0 && enabled ? rec_mode : visible_mode; }
int rec_watch_receiver_want_source(int visible_mode, int rec_mode, bool enabled, rec_source_t source)
{
    if(source!=REC_SOURCE_RTL)return visible_mode==rec_mode?-1:visible_mode;
    return rec_watch_receiver_want(visible_mode,rec_mode,enabled);
}
bool rec_watch_frequency_ok(rec_source_t source,bool hackrf,uint32_t caps,uint32_t hz)
{
    if(source==REC_SOURCE_SX1262)return ls_lora_rx_range_ok(caps,hz,hz);
    if(source==REC_SOURCE_CC1101)return (hz>=300000000u && hz<=348000000u) ||
        (hz>=387000000u && hz<=464000000u) || (hz>=779000000u && hz<=928000000u);
    if(source!=REC_SOURCE_RTL)return false;
    return hz>=(hackrf?1000000u:24000000u) && hz<=(hackrf?UINT32_MAX:1766000000u);
}
static bool matches(const rec_watch_record_t *r, uint32_t hz, const int32_t *p, int n)
{
    if (!r->event.id || r->event.frequency != hz) return false;
    rec_ook24_t previous, incoming;
    if (rec_decode_ook24(p,n,&incoming) && rec_decode_ook24(r->pulse,r->event.edges,&previous))
        return incoming.value == previous.value;
    if (r->event.edges != n) return false;
    for (int i = 0; i < n; i++) {
        if ((p[i] < 0) != (r->pulse[i] < 0)) return false;
        uint32_t a = magnitude(p[i]), b = magnitude(r->pulse[i]);
        uint32_t tolerance = b / 8;
        if (tolerance < 30) tolerance = 30;
        if ((a > b ? a-b : b-a) > tolerance) return false;
    }
    return true;
}
/* An FSK packet heard only in part - the LR2021's I/Q stream loses a few
   ms now and then, and the decode ends early - came in as a new pattern:
   a top-ranked one, so each fragment cluttered READ and could push out a
   good capture. One that agrees edge for edge with the start of a pattern
   already kept (same frequency and bit rate, at least half of it, the last
   edge left out because a cut frame ends mid-bit) is that pattern heard
   again; and a whole frame that a kept fragment is the start of replaces
   it. 1: the incoming is the start of r; 2: r is the start of the
   incoming; 0: neither. */
static int fsk_prefix(const rec_watch_record_t *r, uint32_t hz, const int32_t *p, int n,
                      const rec_fsk_mod_t *mod)
{
    if (!mod || !mod->bitrate || !r->event.id || r->event.frequency != hz ||
        r->event.bitrate != mod->bitrate || r->event.edges == n) return 0;
    const int shorter = n < r->event.edges ? n : r->event.edges;
    const int longer = n < r->event.edges ? r->event.edges : n;
    if (shorter < 24 || shorter * 2 < longer) return 0;
    for (int i = 0; i < shorter - 1; i++) {
        if ((p[i] < 0) != (r->pulse[i] < 0)) return 0;
        uint32_t a = magnitude(p[i]), b = magnitude(r->pulse[i]);
        uint32_t tolerance = b / 8;
        if (tolerance < 30) tolerance = 30;
        if ((a > b ? a-b : b-a) > tolerance) return 0;
    }
    return n < r->event.edges ? 1 : 2;
}
/* The same frame three times in a row: a remote, whatever its code is.
   Ranked by a decoded 24-bit code alone, a 12-bit CAME remote was noise, and
   every press of one was lost once sixteen decoded codes held the catalog.
   Frames end at spaces of about the longest one's length, and noise does not
   say eight edges or more three times over. */
static bool says_it_thrice(const int32_t *p, int n)
{
    uint32_t gap = 0;
    for (int i = 0; i < n; i++) if (p[i] < 0 && magnitude(p[i]) > gap) gap = magnitude(p[i]);
    if (gap < 3000) return false;
    int from = 0, length = 0, alike = 0;
    for (int i = 0; i < n; i++) {
        if (p[i] > 0 || magnitude(p[i]) < gap - gap / 4) continue;
        const int len = i - from;               /* the gap itself is not compared */
        bool same = len >= 8 && len == length;
        for (int k = 0; same && k < len; k++) {
            const int32_t now = p[from + k], was = p[from + k - len - 1];
            const uint32_t a = magnitude(now), b = magnitude(was);
            const uint32_t tolerance = b / 8 < 30 ? 30 : b / 8;
            same = (now < 0) == (was < 0) && (a > b ? a - b : b - a) <= tolerance;
        }
        alike = same ? alike + 1 : 0;
        if (alike == 2) return true;
        length = len;
        from = i + 1;
    }
    return false;
}
int rec_watch_observe(rec_watch_catalog_t *c, uint32_t hz,
    const int32_t *p, int n, uint32_t boot, uint64_t ms,
    int peak, int reason, bool *novel)
{
    return rec_watch_observe_from(c, REC_SOURCE_RTL, hz, p, n, boot, ms, peak, reason, novel);
}
int rec_watch_observe_from(rec_watch_catalog_t *c, rec_source_t source, uint32_t hz,
    const int32_t *p, int n, uint32_t boot, uint64_t ms,
    int peak, int reason, bool *novel)
{
    return rec_watch_observe_mod(c,source,hz,p,n,boot,ms,peak,reason,NULL,novel);
}
/* Rank alone let one radio shut another out for good: with sixteen archived
   FSK packets in the catalog, every burst the keyboard's CC1101 heard ranked
   below all of them and was lost, even when the remote was pressed again.
   So a radio takes a slot from one that holds more than it does and more
   than its share: while it is below its own share, only something heard once;
   when it has nothing of its own to give up, anything not pinned, heard once
   first. Oldest first in both. One-off noise then reuses its own slots, so it
   costs the others REC_WATCH_SHARE at most. -1: `slot`, the choice by rank,
   stands. */
static int share_slot(const rec_watch_catalog_t *c, rec_source_t source, int slot)
{
    int held[REC_SOURCE_COUNT] = {0};
    for (int i = 0; i < REC_WATCH_SLOTS; i++)
        if (c->record[i].event.id && c->record[i].event.source < REC_SOURCE_COUNT)
            held[c->record[i].event.source]++;
    if (slot >= 0 && (!c->record[slot].event.id || c->record[slot].event.source != source ||
                      held[source] >= REC_WATCH_SHARE)) return -1;
    const int floor = held[source] > REC_WATCH_SHARE ? held[source] : REC_WATCH_SHARE;
    int take = -1;
    for (int i = 0; i < REC_WATCH_SLOTS; i++) {
        const rec_watch_event_t *e = &c->record[i].event;
        if (e->pinned || e->source >= REC_SOURCE_COUNT || held[e->source] <= floor ||
            (slot >= 0 && e->count > 1)) continue;
        const rec_watch_event_t *best = take < 0 ? NULL : &c->record[take].event;
        if (!best || (e->count > 1) < (best->count > 1) ||
            ((e->count > 1) == (best->count > 1) && e->order < best->order)) take = i;
    }
    return take;
}
int rec_watch_observe_mod(rec_watch_catalog_t *c, rec_source_t source, uint32_t hz,
    const int32_t *p, int n, uint32_t boot, uint64_t ms,
    int peak, int reason, const rec_fsk_mod_t *mod, bool *novel)
{
    if (novel) *novel = false;
    if (source >= REC_SOURCE_COUNT || !c || !p || n < 6 || n > REC_WATCH_EDGES || !hz ||
        c->sequence == UINT64_MAX) return -1;
    uint64_t span = 0;
    for (int i = 0; i < n; i++) {
        if (!p[i] || p[i] == INT32_MIN || (i && (p[i]>0)==(p[i-1]>0))) return -1;
        span += magnitude(p[i]);
    }
    if (span > UINT32_MAX) return -1;
    if (!c->archive_id) c->archive_id=((uint64_t)boot<<32)|hz;
    rec_ook24_t incoming;
    /* A demodulated capture is a packet whose sync word matched: as
       qualified as a decoded OOK24 frame. Ranked as noise, it could never
       take a slot from a full catalog and every FSK packet was lost. */
    int incoming_rank=(mod && mod->bitrate) || rec_decode_ook24(p,n,&incoming) || says_it_thrice(p,n)?3:1;
    int slot = -1, slot_rank=99, slot_class=99;
    for (int i = 0; i < REC_WATCH_SLOTS; i++) {
        const int prefix = c->record[i].event.source == source ?
                           fsk_prefix(&c->record[i], hz, p, n, mod) : 0;
        if (c->record[i].event.source == source && (prefix || matches(&c->record[i], hz, p, n))) {
            rec_watch_event_t *e = &c->record[i].event;
            if (e->count < UINT32_MAX) e->count++;
            e->last_ms = ms; e->last_boot = boot; e->order = ++c->sequence;
            if (peak > e->peak) e->peak = peak;
            if (prefix == 2) {
                memcpy(c->record[i].pulse, p, (size_t)n * sizeof(*p));
                e->edges = (uint16_t)n; e->span_us = (uint32_t)span; e->end_reason = (uint8_t)reason;
            }
            return i;
        }
        const rec_watch_record_t *candidate=&c->record[i];
        rec_ook24_t decoded;
        int rank=!candidate->event.id?0:
            candidate->event.bitrate ||
            rec_decode_ook24(candidate->pulse,candidate->event.edges,&decoded) ||
            says_it_thrice(candidate->pulse,candidate->event.edges)?3:
            candidate->event.count>1?2:1;
        /* Which source it belongs to, as a tiebreaker only - an empty slot
           first, then one this source already owns, then anyone's.

           This is what stops a talkative receiver from clearing the others
           out. Sixteen slots are shared, so a source hearing a frame every
           three seconds will take every one of them inside a minute, and the
           captures it evicts are the ones somebody spent a field session
           collecting on a different radio.

           It sits BELOW rank on purpose. Rank is the existing protection -
           noise never evicts something decoded or repeated - and fairness
           between sources must not be able to talk it into dropping good
           data to spare another source's junk. Rank first, then whose it is,
           then age. */
        const int klass = !candidate->event.id ? 0
                        : candidate->event.source == (uint8_t)source ? 1 : 2;
        const bool better = slot<0 || rank<slot_rank ||
            (rank==slot_rank && (klass<slot_class ||
             (klass==slot_class &&
              candidate->event.order<c->record[slot].event.order)));
        /* One-off noise cannot evict a repeated or decoded observation. */
        if (!candidate->event.pinned && rank<=incoming_rank && better) {
            slot=i; slot_rank=rank; slot_class=klass;
        }
    }
    const int shared = share_slot(c, source, slot);
    if (shared >= 0) slot = shared;
    if (slot < 0 || c->next_id == UINT32_MAX) {
        if (c->rejected < UINT32_MAX) c->rejected++;
        return -1;
    }
    rec_watch_record_t *r = &c->record[slot];
    memset(r, 0, sizeof(*r));
    r->event = (rec_watch_event_t){.id=++c->next_id, .frequency=hz, .count=1,
        .first_boot=boot, .last_boot=boot, .first_ms=ms, .last_ms=ms,
        .order=++c->sequence, .span_us=(uint32_t)span, .edges=(uint16_t)n,
        .peak=peak, .end_reason=(uint8_t)reason, .source=(uint8_t)source};
    if (mod) {
        r->event.bitrate=mod->bitrate;
        r->event.deviation_hz=mod->deviation_hz;
        r->event.sync_word=mod->sync_word;
        r->event.preamble_bits=mod->preamble_bits;
        r->event.bandwidth_khz=mod->bandwidth_khz;
    }
    memcpy(r->pulse, p, (size_t)n * sizeof(*p));
    if (novel) *novel = true;
    return slot;
}
bool rec_watch_pin(rec_watch_catalog_t *c, uint32_t id, bool pin)
{
    if (!c || !id || c->sequence == UINT64_MAX) return false;
    for (int i=0; i<REC_WATCH_SLOTS; i++) if (c->record[i].event.id == id) {
        c->record[i].event.pinned = pin;
        ++c->sequence;
        return true;
    }
    return false;
}
uint32_t rec_watch_crc(const void *data, size_t len)
{
    const uint8_t *p = data;
    uint32_t crc = UINT32_MAX;
    while (len--) {
        crc ^= *p++;
        for (int b=0; b<8; b++) crc = (crc >> 1) ^ (0xedb88320u & (0u-(crc&1u)));
    }
    return ~crc;
}

void rec_watch_filter_status(rec_watch_status_t *out,rec_source_t source)
{
    if(!out)return;
    int count=0;
    for(int i=0;i<out->count && i<REC_WATCH_SLOTS;i++) if(out->event[i].source==source) {
        out->event[count]=out->event[i];out->decoded[count]=out->decoded[i];
        /* Every per-slot reading moves with its event: left in place, the
           list printed one capture beside another's decode and device. */
        out->pwm[count]=out->pwm[i];out->nrz[count]=out->nrz[i];
        if(count!=i) {
            memcpy(out->preview[count],out->preview[i],sizeof(out->preview[count]));
            memcpy(out->ism[count],out->ism[i],sizeof(out->ism[count]));
        }
        count++;
    }
    out->count=count;
}

int rec_watch_filter_pulses(int32_t *pulse,int edges,uint32_t min_us)
{
    if(!pulse || edges<0 || edges>REC_WATCH_EDGES)return 0;
    int out=0;
    for(int i=0;i<edges;i++) {
        if(!pulse[i] || pulse[i]==INT32_MIN)return 0;
        uint32_t width=magnitude(pulse[i]);
        if(width<min_us) {
            if(out) {
                int64_t joined=(int64_t)pulse[out-1]+(pulse[out-1]>0?(int64_t)width:-(int64_t)width);
                if(joined>INT32_MAX || joined< -INT32_MAX)return 0;
                pulse[out-1]=(int32_t)joined;
            }
        } else if(out && (pulse[out-1]>0)==(pulse[i]>0)) {
            int64_t joined=(int64_t)pulse[out-1]+pulse[i];
            if(joined>INT32_MAX || joined< -INT32_MAX)return 0;
            pulse[out-1]=(int32_t)joined;
        } else pulse[out++]=pulse[i];
    }
    if(out && pulse[0]<0){memmove(pulse,pulse+1,(--out)*sizeof(*pulse));}
    return out;
}

/* See rec_watch.h. Kept beside the filter it feeds rather than in the runtime,
   because the runtime needs FreeRTOS and so never reaches the bench, and a
   memcpy whose length is computed from an offsetof is exactly the kind of
   arithmetic that wants a test rather than a careful reading. */
size_t rec_watch_status_copy(rec_watch_status_t *dst,
                             const rec_watch_status_t *src, int count)
{
    if(!dst || !src) return 0;
    if(count<0) count=0;
    if(count>REC_WATCH_SLOTS) count=REC_WATCH_SLOTS;

    /* Everything ahead of the first array: the flags, the counters, the
       strings and count itself. */
    size_t moved = offsetof(rec_watch_status_t, event);
    memcpy(dst, src, moved);
    dst->count = count;
    if(count) {
        const size_t events  = (size_t)count * sizeof(dst->event[0]);
        const size_t preview = (size_t)count * sizeof(dst->preview[0]);
        const size_t decoded = (size_t)count * sizeof(dst->decoded[0]);
        /* The readings of the same slots, which the list draws beside them:
           left behind, the screen showed whatever its copy last held. */
        const size_t pwm     = (size_t)count * sizeof(dst->pwm[0]);
        const size_t nrz     = (size_t)count * sizeof(dst->nrz[0]);
        const size_t ism     = (size_t)count * sizeof(dst->ism[0]);
        memcpy(dst->event,   src->event,   events);
        memcpy(dst->preview, src->preview, preview);
        memcpy(dst->decoded, src->decoded, decoded);
        memcpy(dst->pwm,     src->pwm,     pwm);
        memcpy(dst->nrz,     src->nrz,     nrz);
        memcpy(dst->ism,     src->ism,     ism);
        moved += events + preview + decoded + pwm + nrz + ism;
    }
    return moved;
}
