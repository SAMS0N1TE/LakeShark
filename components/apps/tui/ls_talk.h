/* Who talked, when, to whom: one log for every voice receiver on the board.
   P25, DMR and NXDN write their transmissions here (the screens poll the
   receivers' published state; no decoder calls in), and the pages, the
   simulator and apps (lap_talk_*, API 2.20) read it back.

   A transmission is one entry: a talkgroup on a channel, the radio that
   spoke, when it started and when it was last heard. Another radio on the
   same talkgroup is another entry, so a conversation reads as turns. */
#ifndef LS_TALK_H
#define LS_TALK_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LS_TALK_MAX 192

enum { LS_TALK_P25 = 1, LS_TALK_DMR = 2, LS_TALK_NXDN = 4 };
enum {
    LS_TALK_ENC = 1,      /* sent encrypted                                  */
    LS_TALK_EMERGENCY = 2,
    LS_TALK_DIRECT = 4,   /* radio to radio: `tg` is the radio called        */
    LS_TALK_HEARD = 8,    /* the receiver was on it, not just told about it  */
    LS_TALK_MOVED = 16,   /* P25: over, its talkgroup was granted another channel */
};
#define LS_TALK_NO_QUALITY 255
#define LS_TALK_P25_GAP_MS 4000u    /* the control channel repeats a grant every few seconds */

typedef struct {
    uint32_t start_ms, last_ms;   /* esp_timer clock, milliseconds            */
    uint32_t tg, unit;            /* unit 0: never said                       */
    uint32_t hz;                  /* 0: not known                             */
    uint16_t serial;              /* one per entry, for a list's selection    */
    uint8_t sys, slot;            /* LS_TALK_P25..; time slot 1/2, 0 none      */
    uint8_t flags;
    uint8_t quality;              /* share of the call received, 0..100       */
    char name[14];                /* the name the radio sent, or empty        */
} ls_talk_t;

/* Extend the entry this belongs to, or start one. It belongs when system,
   slot, channel and talkgroup match, the radio is the same (or one of the two
   is not known yet) and it begins within gap_ms of the entry's end. UI task. */
void ls_talk_note(const ls_talk_t *t, uint32_t gap_ms);
/* Read what P25 and DMR publish. Any drawing page of those receivers calls it
   every frame; it works four times a second. */
void ls_talk_poll(unsigned sys);   /* sys: whose page it is */

/* What the receiver has on its channel, talk or no talk: the level it measures
   and the frame starts it found, four times a second for the last minute. */
#define LS_TALK_AIR 240
typedef struct {
    uint8_t level, syncs;         /* level 0..100                             */
    uint8_t voice[2];             /* DMR: speech bursts read in slot 1 and 2  */
} ls_talk_air_t;
/* A quarter of a second each; a gap of a second starts the minute over.
   `voice` may be NULL. */
void ls_talk_air_note(unsigned sys, uint32_t hz, float level, uint32_t syncs_total, const uint8_t voice[2]);
/* 0 is the newest; NULL past the end or for another system. `hz` may be NULL. */
const ls_talk_air_t *ls_talk_air_at(unsigned sys, int back, uint32_t *hz);

/* What a control channel is busy with, by kind, whoever talks or does not: a
   count of each since the receiver started and how many came in each five
   seconds of the last five minutes. Another receiver, or a page that was away
   for ten seconds, starts the five minutes over. */
enum { LS_TALK_K_GRANT, LS_TALK_K_UNIT, LS_TALK_K_SITE, LS_TALK_K_DATA, LS_TALK_K_MAKER, LS_TALK_K_OTHER, LS_TALK_KINDS };
#define LS_TALK_KIND_BINS 60
#define LS_TALK_KIND_MS 5000u
void ls_talk_kinds_note(unsigned sys, const uint32_t total[LS_TALK_KINDS]);
/* `back` 0 is the running five seconds; NULL past the end or for another system. */
const uint8_t *ls_talk_kinds_at(unsigned sys, int back);
uint32_t ls_talk_kind_total(unsigned sys, unsigned kind);

int ls_talk_count(void);
/* 0 is the newest. NULL past the end. */
const ls_talk_t *ls_talk_at(int back);
/* Changes with every note. */
uint32_t ls_talk_seq(void);
void ls_talk_clear(void);
uint32_t ls_talk_now(void);
/* On the air: heard in the last 1.5 s (P25's control channel repeats slower: 4 s). */
bool ls_talk_live(const ls_talk_t *t, uint32_t now_ms);

#ifdef __cplusplus
}
#endif
#endif
