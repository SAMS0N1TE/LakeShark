#ifndef AUDIO_OUT_H
#define AUDIO_OUT_H

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define AUDIO_RATE_HZ 16000

esp_err_t audio_out_init(void);
/* Exclusive decoder lease. Acquire only from the UI task after parking RF.
   Release only after the decoder has stopped writing; restores radio format. */
esp_err_t audio_out_media_acquire(void);
void audio_out_media_release(void);
/* True while MUSIC or CALLS replay holds the speaker; *since_us is when it
   was taken (esp_timer). Every other sound is dropped meanwhile. */
bool audio_out_media_held(int64_t *since_us);
/* SDK mic lease preserves the 16 kHz stereo codec format against media. */
esp_err_t audio_out_capture_acquire(void);
void audio_out_capture_release(void);
bool audio_out_app_cues_available(void);

/* Live radio audio (FM, P25 voice): it takes the speaker from speech. */
void audio_write_mono(const int16_t *samples, int n);
/* Same live voice output with a sample count for nonblocking producers. */
int audio_write_live(const int16_t *samples, int n);
/* One listener for that live audio as it arrives, before mute and volume:
   native apps (lap_audio_listen). Runs on the receiver's task; must not block. */
void audio_out_set_tap(void (*tap)(const int16_t *samples, int n));
/* Tones and chimes: same ring, but they neither stop nor discard speech. */
void audio_write_cue(const int16_t *samples, int n);
bool audio_write_cue_wait(const int16_t *samples, int n, int timeout_ms);

/* Speech into the ring, waiting for room. False means stop speaking: muted,
   live radio has the speaker, or the player stopped taking samples. Live
   audio that arrives while speech is still queued discards the speech. */
bool audio_write_speech(const int16_t *samples, int n);
/* Level of speech against everything else, 0-100 %, applied at the player
   after the equalizer; the codec volume still applies on top. Takes effect on
   speech already in the ring. */
void audio_out_speech_level_set(int pct);
/* Called before each announcement; clears a previous discard. */
void audio_out_speech_begin(void);
/* Stops audio_write_speech and drops speech still in the ring. */
void audio_out_speech_discard(void);

/* True while live radio audio (FM or P25 voice) is reaching the
   speaker. Speech yields to it instead of interleaving into the same ring. */
bool audio_out_live_active(void);
/* Speech stopped or discarded because live audio held the speaker. */
uint32_t audio_out_tts_yielded(void);

void audio_write_p25_voice(const int16_t *src8k, int n);

void audio_toggle_mute(void);
void audio_mute_set(bool muted);
bool audio_is_muted(void);
void audio_volume_delta(int d);
void audio_volume_set(int v);
/* The level a finger is dragging a volume slider through: heard at once and
   not saved. The audio_volume_set that ends the drag saves it. */
void audio_volume_preview(int v);
int  audio_volume_get(void);

void audio_out_ensure_unmuted(void);

void audio_out_reset(void);
esp_err_t audio_out_reinit(bool swap);
void audio_out_reprime(void);
/* Discard buffered live PCM up to this gate edge. Later writes survive. */
void audio_out_squelch_close(void);

void audio_out_play_now(void);
/* Whether the player parks the I2S clocks after 2 s of silence (default on). */
void audio_out_idle_park_set(bool on);
bool audio_out_idle_park_get(void);
/* Held: no idle park whatever the setting, for an app whose sounds come in
   bursts (games). Each burst after a park woke the clocks and the rail again. */
void audio_out_park_hold(bool hold);
/* Held: the radio equalizer is skipped (LAKE TV's music). */
void audio_out_eq_hold(bool hold);
/* Copies the next `samples` samples sent to the codec (left channel, after
   the equalizer) into buf; returns how many arrived before timeout_ms. */
uint32_t audio_out_grab(int16_t *buf, uint32_t samples, int timeout_ms);

uint32_t audio_drops_get(void);
uint32_t audio_underruns_get(void);
/* Silences inside an over that audio resumed from, and the longest, ms. */
uint32_t audio_cuts_get(void);
uint32_t audio_cut_worst_ms_get(void);
uint32_t audio_out_ring_avail(void);

#ifdef __cplusplus
}
#endif

#endif
