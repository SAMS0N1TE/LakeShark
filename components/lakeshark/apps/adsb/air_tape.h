/* The air log on the card, and its replay. Files are air_<UTC time>.log in the ADS-B
   folder, or air_<number>.log while the clock is not set. They show where the
   receiver stood: nothing here sends them anywhere. */
#ifndef LS_AIR_TAPE_H
#define LS_AIR_TAPE_H
#include "air_log.h"
#ifdef __cplusplus
extern "C" {
#endif
#ifndef LS_ADSB_LOG_DIR
#define LS_ADSB_LOG_DIR "/sdcard/adsb"
#endif
#ifndef AIR_TAPE_BYTES_MAX
#define AIR_TAPE_BYTES_MAX (64u << 20)      /* then the next file */
#endif

typedef struct {
    bool wanted, open;           /* switched on / a file is being written */
    const char *trouble;         /* why it stopped, or NULL */
    uint32_t frames, dropped, ms;
    uint32_t bytes;              /* in this file */
    char name[40];
} air_tape_status_t;

/* Any task: asks. The file is made and ended by air_tape_tick. */
void air_tape_want(bool on);
void air_tape_status(air_tape_status_t *out);
/* The receive task, for each good frame; f->ms is filled in here. Costs a copy. */
void air_tape_put(air_frame_t *f, int64_t now_us);
/* The writing task, about once a second; `last` ends the file. */
void air_tape_tick(int64_t now_us, bool last);
/* Gives the memory back, once neither task runs. */
void air_tape_free(void);

/* Replay, on the receive task except where said. Real time; quiet stretches over
   ten seconds are cut to two. */
typedef struct {
    bool open, ended;
    int64_t failed_until_us;     /* display a failed open without holding the receiver */
    uint32_t at_ms, all_ms;      /* place in the log, its length */
    uint32_t frames, bad;        /* played, lines that could not be read */
    uint32_t cut_ms;             /* quiet time left out so far */
    int64_t unix_s;              /* the clock of the log at this place, 0 unknown */
    char name[40];
} air_replay_status_t;
bool air_replay_open(const char *path, int64_t now_us);
/* 1: *f is due now. 0: nothing due. -1: the end. */
int  air_replay_next(int64_t now_us, air_frame_t *f);
void air_replay_close(void);
/* The frame through the same decoder as the air's; false: it was refused. */
bool air_replay_decode(const air_frame_t *f);
void air_replay_skip(uint32_t ms);                     /* any task: leave out so much */
void air_replay_status(air_replay_status_t *out);      /* any task */
#ifdef __cplusplus
}
#endif
#endif
