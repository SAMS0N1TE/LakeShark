/* The day's log of what the engine was told, one short text line an event,
   and the dry run that plays it back: "what would have happened today".
   Pure C; rt_svc.c keeps the file. */
#ifndef RT_DAY_H
#define RT_DAY_H

#include "rt_engine.h"

#ifdef __cplusplus
extern "C" {
#endif

#define RT_DAY_LINE 224

/* One event as a line, newline included; 0 when it does not fit. */
size_t rt_day_format(const rt_event_t *ev, int64_t ms, char *out, size_t cap);
/* The first line of a run, and again whenever the clock is set. */
size_t rt_day_clock(rt_now_t now, bool start, char *out, size_t cap);
/* False: not an event line. */
bool rt_day_parse(const char *line, size_t len, int64_t *ms, rt_event_t *ev);

typedef struct {
    rt_engine_t *e;
    rt_now_t now;                   /* on the replay's own clock */
    int64_t  base, last_file_ms;    /* file time to replay time, across restarts */
    bool     started;
    uint8_t  mask;                  /* what was listening */
    int64_t  mask_until;
    int64_t  gps_until;
    uint32_t lines, bad;
    int32_t  heard_s[RT_SOURCES], gps_s, total_s;   /* how long each was on */
    int64_t  first_s, last_s;       /* local time the log covers */
} rt_replay_t;

/* `e` holds the rules, already powered on by this call. */
void rt_replay_begin(rt_replay_t *r, rt_engine_t *e);
void rt_replay_line(rt_replay_t *r, const char *line, size_t len);
void rt_replay_text(rt_replay_t *r, const char *text, size_t len);   /* whole lines */
void rt_replay_end(rt_replay_t *r);

#ifdef __cplusplus
}
#endif
#endif
