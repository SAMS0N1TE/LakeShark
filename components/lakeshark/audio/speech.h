#ifndef SPEECH_H
#define SPEECH_H

/* Spoken announcements. One worker owns the synthesizer; callers hand it
   text. Nothing here speaks over live radio: a transmission stops the
   announcement and the rest of it is discarded. */

#include "esp_err.h"
#include "speech_engine.h"
#include "speech_gate.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SPEECH_TEXT_MAX 192  /* inline storage and the ranked alert limit, including NUL */
#define SPEECH_REQUEST_MAX 4096

typedef enum {
    SPEECH_SPOKEN = 0,
    SPEECH_STOPPED,       /* live radio, mute or speech_cancel() */
    SPEECH_FAILED,        /* the engine refused the text or ran out of memory */
    SPEECH_BUSY,          /* the queue was full */
    SPEECH_UNAVAILABLE,   /* speech_init() did not succeed */
} speech_result_t;

typedef struct {
    bool     available;
    uint32_t spoken, stopped, failed, busy;
    int      last_error;          /* speech_engine code of the last failure */
    uint32_t last_first_ms;       /* request to first sample in the ring */
    uint32_t last_synth_ms;       /* time spent synthesizing, waits excluded */
    uint32_t last_audio_ms;       /* length of what was spoken */
    uint32_t last_units;
    uint32_t max_first_ms, max_synth_ms;
    size_t   arena_bytes, arena_peak;
    unsigned stack_bytes, stack_unused;
    uint32_t raised;              /* times synthesis fell behind the speaker and ran at the UI's priority */
    uint32_t pack_spoken, pack_not; /* texts said by the voice from the card, and those the built-in one took over */
    int32_t  last_lead_ms;        /* speech_measure(): the least sound that was ready ahead; below -280 there would have been a gap */
    uint32_t last_underruns;      /* speaker gaps while the last sentence was being made */
} speech_stats_t;

/* Allocates the arena and starts the worker. On any failure speech stays
   unavailable and the callers keep their tones. */
esp_err_t speech_init(void);
bool      speech_available(void);

/* Blocks until the text has been queued for playback, stopped or refused.
   Both say calls copy up to SPEECH_REQUEST_MAX - 1 bytes and refuse longer input. */
speech_result_t speech_say(const char *text);
/* Makes the sound in full and plays none of it: the times are in the stats. */
speech_result_t speech_measure(const char *text);
/* Silent, request-local synthesis. The caller owns both objects until
   speech_clip_result returns a sample count or a negative failure. */
typedef struct {
    int16_t *pcm;
    int capacity, used, result;
} speech_clip_t;
/* Built-in clip synthesis uses Calm when Glitch is selected. */
bool speech_clip_start(speech_clip_t *clip, const char *text);
static inline int speech_clip_result(const speech_clip_t *clip) {
    return __atomic_load_n(&clip->result, __ATOMIC_ACQUIRE);
}
/* Queues and returns at once; SPEECH_SPOKEN here means queued. */
speech_result_t speech_say_async(const char *text);
/* Stops what is being said and drops anything queued. */
void speech_cancel(void);
/* Also hand every spoken chunk (16 kHz PCM) to `tap`, NULL for none. Runs in
   the speech task: copy and return. */
void speech_set_tap(void (*tap)(const int16_t *pcm16k, int n));

speech_voice_t speech_voice_get(void);
void           speech_voice_set(speech_voice_t v);
/* Next (+1) or previous (-1) voice, saved to settings. */
speech_voice_t speech_voice_step(int dir);

/* Which voice speaks, as one setting for every page, app and key: "glitch",
   "dark", "female", "calm", or the id of a voice on the card
   (voice_player.h). Saved, and used from the next sentence on. The built-in
   voice chosen last stays the way back: it speaks when that one is not
   there. False, and nothing changed, for a name that cannot
   be one; a voice that is missing is not an error. */
#define SPEECH_VOICE_NAME_MAX 17
bool speech_voice_use(const char *name);
void speech_voice_used(char *out, size_t n);
/* Fills in the names of the voices on the card, at most `max`, and says how
   many. Reads the card: when a list is opened, not in a drawing. */
int speech_card_voices(char (*out)[SPEECH_VOICE_NAME_MAX], int max);
/* At boot: the saved choice. */
void speech_voice_restore(void);

/* How text is read. Off: as it always was. On: numbers, units, times, call
   signs and short forms become words first (speech_text.h) and more words are
   known to the engine. Works with every voice. */
bool speech_clear_get(void);
bool speech_read_marks(void);
bool speech_alert_enabled(speak_kind_t kind);
void speech_alert_set(speak_kind_t kind, bool on);
bool speech_alert(speak_kind_t kind, speak_rank_t rank, const char *text);
void speech_clear_set(bool on);

/* Speech level, 0-100 %, relative to radio audio and tones. It scales the
   speech linearly after the equalizer and never raises it; the volume of the
   codec still applies on top. In memory only; callers save it with
   settings_speech_volume_set(). */
int  speech_volume_get(void);
void speech_volume_set(int pct);

void speech_stats_get(speech_stats_t *out);

#ifdef __cplusplus
}
#endif

#endif
