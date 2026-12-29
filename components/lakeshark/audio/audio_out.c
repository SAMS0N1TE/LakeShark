#include "audio_out.h"
#include "../core/ls_mem_plain.h"
#include "audio_eq.h"
#include "audio_pcm_ring.h"
#include "audio_speech_level.h"
#include "audio_voice_up.h"
#include "tone.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/stream_buffer.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "esp_attr.h"
#include "ls_audio_hw.h"
#include "ls_board.h"
#include "settings.h"
#include <math.h>
#include <string.h>
#include <stdatomic.h>
#include "ls_cold.h"

static const char *TAG = "audio_out";

/* P25 voice held for proof is released in one piece - up to two LDUs held
   plus the LDU2 that proved the call, 540 ms - and the next LDU lands 180 ms
   later (p25_voice_hold.h). At 600 ms that left one frame of jitter before
   audio_write_mono dropped whole chunks. The ring is PSRAM; this costs no
   internal RAM. */
#define RING_MS         1000
#define PREBUF_MS       280
#define RING_BYTES      (AUDIO_RATE_HZ * RING_MS  / 1000 * (int)sizeof(int16_t))
#define PREBUF_BYTES    (AUDIO_RATE_HZ * PREBUF_MS / 1000 * (int)sizeof(int16_t))
#define CHUNK_FRAMES    256
#define IDLE_DROP_US    400000
/* 2 ms ramps at the edges of a silence the ring forced on the sound. */
#define DECLICK_FRAMES  32
/* Silence this long parks the I2S clocks (ls_audio_hw_park); the next
   write starts them again. */
#define PARK_IDLE_US    2000000

static volatile int      s_volume = 35;
static volatile bool     s_muted  = false;
/* Off: the clocks keep running on silence, as before parking existed. */
static volatile bool     s_idle_park = true;
static atomic_uint       s_park_holds;
/* Held: the equalizer is skipped. Its VOICE preset is made for radio voice
   (200 Hz high-pass, punch harmonics, +10.6 dB make-up into a limiter) and
   clipped LAKE TV's music on every loud note. */
static atomic_uint       s_eq_holds;
static bool              s_ready  = false;
static atomic_bool s_capture_owned;
static atomic_bool       s_media_request = false, s_media_owned = false;
/* Selected settings and codec restoration are one transaction. */
static StaticSemaphore_t s_settings_memory;
static SemaphoreHandle_t s_settings_lock;
static unsigned s_settings_once;
static void settings_lock(void)
{
    unsigned expected = 0;
    if (__atomic_compare_exchange_n(&s_settings_once, &expected, 1, false,
                                    __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
        s_settings_lock = xSemaphoreCreateMutexStatic(&s_settings_memory);
        __atomic_store_n(&s_settings_once, 2, __ATOMIC_RELEASE);
    } else while (__atomic_load_n(&s_settings_once, __ATOMIC_ACQUIRE) != 2) vTaskDelay(1);
    xSemaphoreTake(s_settings_lock, portMAX_DELAY);
}
static void settings_unlock(void) { xSemaphoreGive(s_settings_lock); }
#if defined(LS_BOARD_CODEC_I2C_BUS)
static bool              s_volume_applied = false;
#endif

#define AUDIO_TASK_STACK  4096

static StreamBufferHandle_t s_ring     = NULL;
static StaticStreamBuffer_t s_ring_ctrl;
static uint8_t             *s_ring_buf = NULL;
static SemaphoreHandle_t    s_push_lock = NULL;
static TaskHandle_t         s_task     = NULL;

static int16_t s_mono[CHUNK_FRAMES];
static int16_t s_stereo[CHUNK_FRAMES * 2];
static int16_t s_silence[CHUNK_FRAMES * 2];

static _Atomic uint32_t s_audio_drops = 0;
static volatile uint32_t s_underruns   = 0;
/* Underruns count every empty 16 ms chunk, including the drain after each
 * over. A cut is a silence that audio then resumed from, which is what a
 * listener hears; s_cut_run is the silence in progress, in chunks. */
static volatile uint32_t s_cuts        = 0;
static volatile uint32_t s_cut_worst_ms = 0;
static uint32_t s_cut_run;
static volatile bool     s_reprime     = false;
static volatile bool     s_play_now    = false;
/* When live radio audio last reached the ring. FM and P25 voice both
   arrive through audio_write_mono; speech arrives through the blocking
   variant. All three push into the same stream buffer, so before this they
   interleaved chunk by chunk and came out as two voices over each other with
   static between them. P25 voice only started actually decoding once the
   HDU/ESS work landed, which is why speech had the speaker to itself until
   now. Live traffic wins; speech yields. */
/* In 1024 us ticks: 32 bits, so a read from the other core cannot tear. */
static volatile uint32_t s_live_tick   = 0;
static volatile bool     s_live_seen   = false;
static volatile uint32_t s_tts_yielded = 0;
#define AUDIO_LIVE_HOLD_TICKS (300000 / 1024)
#define AUDIO_NOW_TICK()      ((uint32_t)(esp_timer_get_time() >> 10))

/* Every byte into the ring is counted under s_push_lock, every byte out by
   the player alone, so a position in the ring is a byte count and
   differences stay right across wrap. Speech is discarded by moving
   s_skip_to past it: the player drops what it reads before that point. Only
   the player ever resets the ring itself. */
static volatile uint32_t s_wr_bytes    = 0;
static volatile uint32_t s_rd_bytes    = 0;
static _Atomic uint32_t s_live_end, s_squelch_cut;
static volatile uint32_t s_speech_end  = 0;
static volatile uint32_t s_skip_to     = 0;
static volatile bool     s_speech_stop = false;
/* Speech still in the ring and its level, applied by the player after the
   equalizer (audio_speech_level.h). Written under s_push_lock; the player
   reads without it, and the worst a stale read does is play something
   quieter. */
static audio_speech_span_t s_speech_span;
static volatile int32_t    s_speech_gain = AUDIO_SPEECH_UNITY;

/* Codec reconfiguration is asked for here and done by the player between
   writes: closing the codec under a write in progress is not safe. */
static volatile uint32_t s_codec_reset_req  = 0;
static volatile uint32_t s_codec_reset_done = 0;
/* 0 idle, 1 pending, 2 executing, 3 completed. Timeout can cancel pending
 * work; a claimed command always acknowledges before its storage is reused. */
static portMUX_TYPE s_owner_lock = portMUX_INITIALIZER_UNLOCKED;
static unsigned s_reinit_state;
static bool s_reinit_swap;
static esp_err_t s_reinit_result;

LS_COLD void audio_out_speech_level_set(int pct) { s_speech_gain = audio_speech_gain(pct); }

uint32_t audio_drops_get(void)     { return s_audio_drops; }
uint32_t audio_underruns_get(void) { return s_underruns; }
uint32_t audio_cuts_get(void)      { return s_cuts; }
uint32_t audio_cut_worst_ms_get(void) { return s_cut_worst_ms; }
uint32_t audio_out_ring_avail(void){ return s_ring ? (uint32_t)xStreamBufferBytesAvailable(s_ring) : 0; }

void audio_out_play_now(void) { s_play_now = true; }
void audio_out_idle_park_set(bool on) { s_idle_park = on; }
bool audio_out_idle_park_get(void) { return s_idle_park; }
void audio_out_park_hold(bool hold)
{
    if (hold) atomic_fetch_add(&s_park_holds, 1);
    else atomic_fetch_sub(&s_park_holds, 1);
}
void audio_out_eq_hold(bool hold)
{
    if (hold) atomic_fetch_add(&s_eq_holds, 1);
    else atomic_fetch_sub(&s_eq_holds, 1);
}

/* audio grab: a copy of exactly what goes to the codec, after the equalizer
   and including the silence written when the ring runs dry. The codec's
   volume comes after this, so a grab at any volume reads the same samples. */
static int16_t *volatile s_grab;
static volatile uint32_t s_grab_n, s_grab_cap;
static void grab_feed(const void *buf, size_t bytes)
{
    int16_t *g = s_grab;
    if (!g) return;
    const int16_t *st = (const int16_t *)buf;
    uint32_t n = s_grab_n;
    for (size_t i = 0; i < bytes / 4 && n < s_grab_cap; i++) g[n++] = st[i * 2];
    s_grab_n = n;
}
uint32_t audio_out_grab(int16_t *buf, uint32_t samples, int timeout_ms)
{
    s_grab_n = 0;
    s_grab_cap = samples;
    s_grab = buf;
    const int64_t end = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    while (s_grab_n < samples && esp_timer_get_time() < end) vTaskDelay(pdMS_TO_TICKS(20));
    s_grab = NULL;
    vTaskDelay(pdMS_TO_TICKS(30));      /* the player may be inside grab_feed */
    return s_grab_n;
}

static inline size_t IRAM_ATTR ring_send_locked(const void *p, size_t want)
{
    /* A partial PCM16 sample shifts every following sample by one byte,
       turning otherwise valid decoded voice into sustained static. */
    const size_t whole = audio_pcm_write_bytes(want, xStreamBufferSpacesAvailable(s_ring));
    const size_t sent = whole ? xStreamBufferSend(s_ring, p, whole, 0) : 0;
    s_wr_bytes += (uint32_t)sent;
    return sent;
}

/* Cues (boot chime, beeps, chirps) skip the equalizer. The default VOICE
   preset high-passes at 200 Hz, adds 6 dB at 300 Hz, punch harmonics and
   +10.6 dB make-up into a limiter, so the chime's chord clipped at every note
   onset: the "cracking" boot tone (2026-10-20). Cue bytes are marked like
   speech and played exactly as generated; the codec volume still applies. */
static audio_speech_span_t s_cue_span;
static inline size_t ring_send_cue_locked(const void *p, size_t want)
{
    const size_t whole = audio_pcm_write_bytes(want, xStreamBufferSpacesAvailable(s_ring));
    if (!whole) return 0;
    audio_speech_span_add(&s_cue_span, s_rd_bytes, s_wr_bytes,
                          s_wr_bytes + (uint32_t)whole);
    const size_t sent = xStreamBufferSend(s_ring, p, whole, 0);
    s_wr_bytes += (uint32_t)sent;
    return sent;
}
static inline bool in_cue(uint32_t pos)
{
    return (int32_t)(pos - s_cue_span.begin) >= 0 && (int32_t)(s_cue_span.end - pos) > 0;
}
/* The equalizer over a chunk, run by run, leaving cue samples untouched. */
static void eq_outside_cues(int16_t *mono, int frames, uint32_t pos)
{
    for (int i = 0; i < frames; ) {
        const bool cue = in_cue(pos + 2u * (uint32_t)i);
        int j = i + 1;
        while (j < frames && in_cue(pos + 2u * (uint32_t)j) == cue) j++;
        if (!cue) audio_eq_process(mono + i, j - i);
        i = j;
    }
}

/* Speech into the ring: the same send, with the speech span marked first. */
static inline size_t ring_send_speech_locked(const void *p, size_t want)
{
    const size_t whole = audio_pcm_write_bytes(want, xStreamBufferSpacesAvailable(s_ring));
    if (!whole) return 0;
    audio_speech_span_add(&s_speech_span, s_rd_bytes, s_wr_bytes,
                          s_wr_bytes + (uint32_t)whole);
    const size_t sent = xStreamBufferSend(s_ring, p, whole, 0);
    s_wr_bytes += (uint32_t)sent;
    return sent;
}

/* Native apps listening to the receiver (lap_audio_listen). Set once. */
static void (*volatile s_tap)(const int16_t *samples, int n);
void audio_out_set_tap(void (*tap)(const int16_t *samples, int n)) { s_tap = tap; }

void audio_out_squelch_close(void)
{
    /* Ring positions are even byte counts. Bit zero flags a pending cut,
       including a cut right at counter wrap. Never wait on the RX task. */
    if (s_ready && !s_muted && !s_media_request)
        atomic_store(&s_squelch_cut, atomic_load(&s_live_end) | 1u);
}

void audio_write_mono(const int16_t *samples, int n)
{
    (void)audio_write_live(samples, n);
}

int audio_write_live(const int16_t *samples, int n)
{
    if (s_media_request) return 0;
    /* Before mute and volume: an app hears the receiver even when the speaker is off. */
    void (*tap)(const int16_t *, int) = s_tap;
    if (tap && samples && n > 0) tap(samples, n);
    if (!s_ready || s_muted || n <= 0 || !s_ring) return 0;

    /* Live radio audio claims the speaker. */
    s_live_tick = AUDIO_NOW_TICK();
    s_live_seen = true;

    if (xSemaphoreTake(s_push_lock, 0) != pdTRUE) {
        s_audio_drops++;
        return 0;
    }
    /* Speech not yet played would make this transmission wait behind it. */
    if ((int32_t)(s_speech_end - s_rd_bytes) > 0 &&
        (int32_t)(s_speech_end - s_skip_to) > 0) {
        s_skip_to = s_speech_end;
        s_tts_yielded++;
    }
    const size_t want = (size_t)n * sizeof(int16_t);
    const size_t sent = ring_send_locked(samples, want);
    if (sent) atomic_store(&s_live_end, s_wr_bytes);
    xSemaphoreGive(s_push_lock);

    if (sent < want) s_audio_drops++;
    return sent / sizeof(int16_t);
}

void audio_write_cue(const int16_t *samples, int n)
{
    if (s_media_request) return;
    if (!s_ready || s_muted || n <= 0 || !s_ring) return;
    if (xSemaphoreTake(s_push_lock, 0) != pdTRUE) return;
    const size_t want = (size_t)n * sizeof(int16_t);
    const size_t sent = ring_send_cue_locked(samples, want);
    xSemaphoreGive(s_push_lock);
    if (sent < want) s_audio_drops++;
}

/* The same, but waits up to timeout_ms for another writer to finish instead
   of dropping the samples. For a sound that must arrive whole. */
bool audio_write_cue_wait(const int16_t *samples, int n, int timeout_ms)
{
    if (s_media_request) return false;
    if (!s_ready || s_muted || n <= 0 || !s_ring) return false;
    if (xSemaphoreTake(s_push_lock, pdMS_TO_TICKS(timeout_ms)) != pdTRUE) return false;
    const size_t want = (size_t)n * sizeof(int16_t);
    const size_t sent = ring_send_cue_locked(samples, want);
    xSemaphoreGive(s_push_lock);
    if (sent < want) s_audio_drops++;
    return sent == want;
}

/**/
bool audio_out_live_active(void)
{
    if (!s_live_seen) return false;
    return (uint32_t)(AUDIO_NOW_TICK() - s_live_tick) < AUDIO_LIVE_HOLD_TICKS;
}

void audio_out_speech_begin(void) { s_speech_stop = false; }

void audio_out_speech_discard(void)
{
    s_speech_stop = true;
    if (!s_ready || !s_push_lock) return;
    if (xSemaphoreTake(s_push_lock, pdMS_TO_TICKS(50)) != pdTRUE) return;
    if ((int32_t)(s_speech_end - s_skip_to) > 0) s_skip_to = s_speech_end;
    xSemaphoreGive(s_push_lock);
}

uint32_t audio_out_tts_yielded(void) { return s_tts_yielded; }

bool audio_write_speech(const int16_t *samples, int n)
{
    if (!s_ready || n <= 0 || !s_ring) return false;

    const uint8_t *p = (const uint8_t *)samples;
    size_t remaining = (size_t)n * sizeof(int16_t);
    int64_t stalled_since = 0;

    while (remaining > 0) {
        if (s_muted || s_speech_stop || s_media_request) return false;
        /* A transmission, or one about to resume, has the speaker. */
        if (audio_out_live_active()) { s_tts_yielded++; return false; }

        size_t sent = 0;
        if (xSemaphoreTake(s_push_lock, pdMS_TO_TICKS(20)) == pdTRUE) {
            /* Again under the lock: radio that arrived since the check above
               must not end up queued behind this. */
            if (audio_out_live_active()) {
                xSemaphoreGive(s_push_lock);
                s_tts_yielded++;
                return false;
            }
            if (s_speech_stop) {
                xSemaphoreGive(s_push_lock);
                return false;
            }
            sent = ring_send_speech_locked(p, remaining);
            if (sent) s_speech_end = s_wr_bytes;
            xSemaphoreGive(s_push_lock);
        }
        if (sent) {
            p += sent; remaining -= sent;
            stalled_since = 0;
            continue;
        }
        /* Waiting for room happens without the lock, so radio audio is
           never held up behind speech. */
        const int64_t now = esp_timer_get_time();
        if (!stalled_since) stalled_since = now;
        else if (now - stalled_since > 1000000) { s_audio_drops++; return false; }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    return true;
}

void audio_write_p25_voice(const int16_t *src8k, int n)
{
    if (n <= 0) return;
    static EXT_RAM_BSS_ATTR int16_t up16k[2 * AUDIO_VOICE_UP_MAX];
    static EXT_RAM_BSS_ATTR audio_voice_up_t up;
    int i = 0;
    while (i < n) {
        int chunk_in = n - i;
        if (chunk_in > AUDIO_VOICE_UP_MAX) chunk_in = AUDIO_VOICE_UP_MAX;
        audio_voice_up(&up, src8k + i, chunk_in, up16k);
        audio_write_mono(up16k, chunk_in * 2);
        i += chunk_in;
    }
}

#define AUDIO_DIAG_TONE 0

#if AUDIO_DIAG_TONE == 2

static void diag_ringtone_task(void *arg)
{
    (void)arg;
    static int16_t buf[160];
    float ph = 0.0f;
    const float dph = 2.0f * 3.14159265f * 1000.0f / (float)AUDIO_RATE_HZ;
    for (;;) {
        for (int i = 0; i < 160; i++) {
            buf[i] = (int16_t)(6000.0f * sinf(ph));
            ph += dph; if (ph > 6.2831853f) ph -= 6.2831853f;
        }
        audio_write_mono(buf, 160);
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}
#endif

/* AUDIO_PREBUFFER_BEGIN: production policy exercised by bench/quality.py. */
static bool audio_prebuffer_ready(size_t available, bool force, int64_t now,
                                  int64_t *waiting_since)
{
    if (!available) { *waiting_since = -1; return false; }
    if (*waiting_since < 0) *waiting_since = now;
    if (force || available >= (size_t)PREBUF_BYTES ||
        now - *waiting_since >= (int64_t)PREBUF_MS * 1000) {
        *waiting_since = -1;
        return true;
    }
    return false;
}
/* AUDIO_PREBUFFER_END */

/* The player's helpers stay out of IRAM: internal RAM is the scarcest
   thing on this board, and the player's own stack is PSRAM anyway. */

static void __attribute__((noinline)) player_codec_reset(void)
{
    settings_lock();
    esp_err_t err = ls_audio_hw_set_fs(AUDIO_RATE_HZ, 16, I2S_SLOT_MODE_STEREO);
    if (err != ESP_OK) ESP_LOGW(TAG, "reset set_fs: %s", esp_err_to_name(err));
    int set = 0;
    esp_err_t volume_err = ls_audio_hw_volume(s_volume, &set);
#if defined(LS_BOARD_CODEC_I2C_BUS)
    s_volume_applied = volume_err == ESP_OK;
#endif
    if (volume_err != ESP_OK)
        ESP_LOGW(TAG, "reset volume %d not confirmed: %s", s_volume, esp_err_to_name(volume_err));
    /* Media closes muted. Restore the user's mute setting as well as rate
       and volume before returning this codec to radio/tone playback. */
    esp_err_t mute_err = ls_audio_hw_mute(s_muted);
    if (mute_err != ESP_OK) ESP_LOGW(TAG, "reset mute: %s", esp_err_to_name(mute_err));
    ESP_LOGW(TAG, "audio_out_reset: set_fs=%s vol=%d ring_avail=%u",
             esp_err_to_name(err), s_volume, (unsigned)audio_out_ring_avail());
    settings_unlock();
}

/* Empties the ring. Producers never block on it, so the reset only fails
   if the lock cannot be had; then it is tried again next pass. */
static bool __attribute__((noinline)) player_reprime(void)
{
    if (xSemaphoreTake(s_push_lock, pdMS_TO_TICKS(20)) != pdTRUE) return false;
    xStreamBufferReset(s_ring);
    s_rd_bytes = s_wr_bytes;
    s_skip_to = s_wr_bytes;
    xSemaphoreGive(s_push_lock);
    audio_eq_reset_state();
    return true;
}

/* Drops the part of a chunk just read that lies before s_skip_to. Returns
   the bytes left to play, moved to the front of the chunk. */
static size_t __attribute__((noinline)) player_skip(int16_t *mono, size_t got,
                                                    uint32_t *pos)
{
    const uint32_t start = s_rd_bytes;
    s_rd_bytes = start + (uint32_t)got;
    const int32_t skip = (int32_t)(s_skip_to - start);
    *pos = start;
    if (skip <= 0) return got;
    if ((size_t)skip >= got) return 0;
    memmove(mono, (uint8_t *)mono + skip, got - (size_t)skip);
    *pos = start + (uint32_t)skip;
    return got - (size_t)skip;
}

/* A write that fails returns at once; without the pause a closed codec
   would have this priority-11 task spinning. */
static void __attribute__((noinline)) player_write(const void *buf, size_t bytes)
{
    size_t wr = 0;
    grab_feed(buf, bytes);
    if (ls_audio_hw_write((void *)buf, bytes, &wr, portMAX_DELAY) != ESP_OK) {
        s_audio_drops++;
        vTaskDelay(pdMS_TO_TICKS(5));
    }
}

static void player_fade(int16_t *stereo, int16_t last)
{
    for (int i = 0; i < CHUNK_FRAMES; i++) {
        const int16_t v = i < DECLICK_FRAMES
            ? (int16_t)(last * (DECLICK_FRAMES - i) / DECLICK_FRAMES) : 0;
        stereo[i * 2] = stereo[i * 2 + 1] = v;
    }
    player_write(stereo, CHUNK_FRAMES * 2 * sizeof(int16_t));
}

/* Nothing to play: write silence, or once idle for PARK_IDLE_US, park the
   clocks and wait without writing. */
static void __attribute__((noinline)) player_idle(const int16_t *silence, int64_t *idle_since)
{
    const int64_t now = esp_timer_get_time();
    if (*idle_since < 0) *idle_since = now;
    /* Parked: the hardware layer switches the amplifier off once the codec
       has settled. */
    if (ls_audio_hw_parked()) {
        (void)ls_audio_hw_park(true);
        vTaskDelay(pdMS_TO_TICKS(20));
        return;
    }
    if (s_idle_park && !atomic_load(&s_park_holds) && now - *idle_since >= PARK_IDLE_US &&
        ls_audio_hw_park(true) == ESP_OK) return;
    player_write(silence, CHUNK_FRAMES * 2 * sizeof(int16_t));
}

static void audio_player_task(void *arg)
{
    (void)arg;
    int16_t *mono    = s_mono;
    int16_t *stereo  = s_stereo;
    int16_t *silence = s_silence;
    bool     playing   = false;
    int64_t  last_data = 0;
    int64_t  waiting_since = -1;
    int64_t  idle_since = -1;
    /* The last sample sent, so a run that ends without warning ramps to zero
       instead of stepping there, and audio that starts after silence ramps
       up: a step at full volume is a click. */
    int16_t  last_out = 0;
    bool     ramp_in = false;
    bool     eq_held = false;

#if AUDIO_DIAG_TONE == 1
    {
        ls_audio_hw_mute(false);
        float ph = 0.0f;
        const float dph = 2.0f * 3.14159265f * 1000.0f / (float)AUDIO_RATE_HZ;
        for (;;) {
            for (int i = 0; i < CHUNK_FRAMES; i++) {
                int16_t s = (int16_t)(6000.0f * sinf(ph));
                ph += dph; if (ph > 6.2831853f) ph -= 6.2831853f;
                stereo[i * 2] = s; stereo[i * 2 + 1] = s;
            }
            size_t wr = 0;
            ls_audio_hw_write(stereo, CHUNK_FRAMES * 4, &wr, portMAX_DELAY);
        }
    }
#endif

    for (;;) {
        /* Acknowledge between hardware writes, never by suspending a task
           that may still hold the codec's lock. */
        if (s_media_request) {
            s_media_owned = true;
            vTaskDelay(pdMS_TO_TICKS(5));
            continue;
        }
        s_media_owned = false;
        unsigned pending = 1;
        if (__atomic_compare_exchange_n(&s_reinit_state, &pending, 2, false,
                                         __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
            settings_lock();
            s_reinit_result = ls_audio_hw_reinit(s_reinit_swap, s_volume, s_muted);
#if defined(LS_BOARD_CODEC_I2C_BUS)
            s_volume_applied = s_reinit_result == ESP_OK;
#endif
            settings_unlock();
            __atomic_store_n(&s_reinit_state, 3, __ATOMIC_RELEASE);
            s_reprime = true;
        }
        const uint32_t reset_req = s_codec_reset_req;
        if (reset_req != s_codec_reset_done) {
            player_codec_reset();
            s_codec_reset_done = reset_req;
            s_reprime = true;
        }
        if (s_reprime && player_reprime()) {
            s_reprime = false;
            playing = false;
            waiting_since = -1;
        }
        const uint32_t cut = atomic_exchange(&s_squelch_cut, 0);
        const uint32_t end = cut & ~1u;
        if (cut && (int32_t)(end - s_rd_bytes) >= 0) {
            if ((int32_t)(end - s_rd_bytes) > 0 && (int32_t)(end - s_skip_to) > 0)
                s_skip_to = end;
            if (playing && last_out) player_fade(stereo, last_out);
            last_out = 0;
            ramp_in = true;
            audio_eq_reset_state();
        }
        if (!playing) {
            size_t avail = xStreamBufferBytesAvailable(s_ring);

            bool force = s_play_now && avail > 0;
            if (force) s_play_now = false;

            if (audio_prebuffer_ready(avail, force, esp_timer_get_time(),
                                      &waiting_since)) {
                playing = true;
                ramp_in = true;
                idle_since = -1;
                last_data = esp_timer_get_time();
            } else {
                player_idle(silence, &idle_since);
                continue;
            }
        }

        size_t got = xStreamBufferReceive(s_ring, mono, CHUNK_FRAMES * sizeof(int16_t),
                                          pdMS_TO_TICKS(20));
        uint32_t pos = 0;
        if (got) {
            last_data = esp_timer_get_time();
            if (s_cut_run) {
                ramp_in = true;
                const uint32_t ms = s_cut_run * CHUNK_FRAMES * 1000u / AUDIO_RATE_HZ;
                s_cuts++;
                if (ms > s_cut_worst_ms) s_cut_worst_ms = ms;
                s_cut_run = 0;
            }
            got = player_skip(mono, got, &pos);
            if (!got) continue;
        }
        int frames = (int)(got / sizeof(int16_t));

        if (frames > 0) {
            const bool hold_eq = atomic_load(&s_eq_holds) != 0;
            if (hold_eq != eq_held) { eq_held = hold_eq; audio_eq_reset_state(); }
            if (!hold_eq) eq_outside_cues(mono, frames, pos);
            audio_speech_level_apply(&s_speech_span, pos, mono, frames, s_speech_gain);
            if (ramp_in) {
                ramp_in = false;
                for (int i = 0; i < frames && i < DECLICK_FRAMES; i++)
                    mono[i] = (int16_t)(mono[i] * i / DECLICK_FRAMES);
            }
            last_out = mono[frames - 1];
            for (int i = 0; i < frames; i++) {
                int16_t s = mono[i];
                stereo[i * 2] = s; stereo[i * 2 + 1] = s;
            }
            player_write(stereo, (size_t)frames * 4);
        } else {

            if (esp_timer_get_time() - last_data > IDLE_DROP_US) {
                playing = false;
                s_cut_run = 0;              /* the over ended: not a cut */
            } else {
                s_underruns++;
                s_cut_run++;
                if (last_out) {
                    player_fade(stereo, last_out);
                    last_out = 0;
                } else {
                    player_write(silence, CHUNK_FRAMES * 2 * sizeof(int16_t));
                }
            }
        }
    }
}

LS_COLD esp_err_t audio_out_init(void)
{
    if (s_ready) return ESP_OK;

    s_muted = settings_get_audio_mute();
    /* Gate here, not at the call sites. */

#if !LS_HAS_AUDIO
    ESP_LOGW(TAG, "no codec driver for this board - audio output disabled");
    return ESP_OK;
#else
    esp_err_t init_err = ls_audio_hw_init(false);
    if (init_err != ESP_OK) return init_err;

    esp_err_t err = ls_audio_hw_set_fs(AUDIO_RATE_HZ, 16, I2S_SLOT_MODE_STEREO);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "codec set_fs failed: %s (continuing)", esp_err_to_name(err));
    }

    s_volume = settings_get_volume();
    int set = 0;
    esp_err_t volume_err = ls_audio_hw_volume(s_volume, &set);
#if defined(LS_BOARD_CODEC_I2C_BUS)
    s_volume_applied = volume_err == ESP_OK;
#endif
    if (volume_err != ESP_OK)
        ESP_LOGW(TAG, "codec volume %d not confirmed: %s", s_volume, esp_err_to_name(volume_err));

    ls_audio_hw_mute(s_muted);
    audio_eq_init(AUDIO_RATE_HZ);

    s_push_lock = xSemaphoreCreateMutex();

    /* The stream payload is only touched from normal task context; keeping its
       queue in internal RAM needlessly competes with USB/I2S DMA and
       makes audio startup depend on heap contiguity after enumeration. */
    const size_t storage_bytes = audio_pcm_storage_bytes(RING_BYTES);
    s_ring_buf = ls_mem_plain(heap_caps_malloc(storage_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (s_ring_buf && s_push_lock) {
        s_ring = xStreamBufferCreateStatic(storage_bytes, 1, s_ring_buf, &s_ring_ctrl);
    }
    if (!s_ring || !s_push_lock) {
        ESP_LOGE(TAG, "audio ring/lock alloc failed");
        goto fail;
    }

    BaseType_t ok = xTaskCreatePinnedToCoreWithCaps(audio_player_task, "audio_out",
                                                    AUDIO_TASK_STACK, NULL, 11,
                                                    &s_task, 1,
                                                    MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (ok != pdTRUE) {
        ESP_LOGE(TAG, "audio task create failed");
        goto fail;
    }

    snd_test_init();

    s_ready = true;
    ESP_LOGI(TAG, "audio_out ready: ring=%dms prebuf=%dms vol=%d",
             RING_MS, PREBUF_MS, s_volume);
#if AUDIO_DIAG_TONE == 2
    ls_audio_hw_mute(false);
    xTaskCreatePinnedToCore(diag_ringtone_task, "diag_tone", 3072, NULL, 5, NULL, 1);
#endif
    return ESP_OK;
fail:
    if (s_ring) { vStreamBufferDelete(s_ring); s_ring = NULL; }
    heap_caps_free(s_ring_buf); s_ring_buf = NULL;
    if (s_push_lock) { vSemaphoreDelete(s_push_lock); s_push_lock = NULL; }
    ls_audio_hw_deinit();
    s_task = NULL;
    return ESP_ERR_NO_MEM;
#endif /* LS_HAS_AUDIO */
}

static void audio_mute_change(bool toggle, bool muted)
{
    settings_lock();
    bool next = toggle ? !s_muted : muted;
    if(next == s_muted) {settings_unlock();return;}
    s_muted = next;
    settings_set_audio_mute(s_muted);
    if (s_muted) s_reprime = true;
    /* s_ready is false on a board whose codec was never initialised,
       and the handle behind this call is NULL there.  audio_out_ensure_unmuted
       already checked; this one did not, so the console's `mute` command was
       a reachable path into an uninitialised codec. */
    if (s_ready) ls_audio_hw_mute(s_muted);
    settings_unlock();
}

void audio_toggle_mute(void) {audio_mute_change(true,false);}
void audio_mute_set(bool muted) {audio_mute_change(false,muted);}

void audio_out_ensure_unmuted(void)
{
    settings_lock();
    if (s_ready && !s_muted) ls_audio_hw_mute(false);
    settings_unlock();
}

void audio_out_reprime(void) { s_reprime = true; }

/* Waits, up to half a second, for the player to reconfigure the codec
   between two of its writes. */
void audio_out_reset(void)
{
    if (!s_ready) return;
    const uint32_t want = ++s_codec_reset_req;
    for (int i = 0; i < 100 && (int32_t)(s_codec_reset_done - want) < 0; i++)
        vTaskDelay(pdMS_TO_TICKS(5));
    if ((int32_t)(s_codec_reset_done - want) < 0)
        ESP_LOGW(TAG, "audio_out_reset: player has not taken the reset yet");
}

/* When the media lease was taken (0: free). While it is held every other
   sound is dropped, so the console's 'audio' reports it. */
static volatile int64_t s_media_since_us;
bool audio_out_media_held(int64_t *since_us)
{
    const bool held = s_media_request || s_media_owned;
    if (since_us) *since_us = held ? s_media_since_us : 0;
    return held;
}

esp_err_t audio_out_media_acquire(void)
{
    portENTER_CRITICAL(&s_owner_lock);
    if (!s_ready || s_capture_owned || s_media_request || s_media_owned || __atomic_load_n(&s_reinit_state, __ATOMIC_ACQUIRE)) {
        portEXIT_CRITICAL(&s_owner_lock);
        return ESP_ERR_INVALID_STATE;
    }
    s_media_request = true;
    portEXIT_CRITICAL(&s_owner_lock);
    for (int i = 0; i < 100 && !s_media_owned; ++i) vTaskDelay(pdMS_TO_TICKS(5));
    if (s_media_owned) { s_media_since_us = esp_timer_get_time(); return ESP_OK; }
    s_media_request = false;
    return ESP_ERR_TIMEOUT;
}

void audio_out_media_release(void)
{
    if (!s_media_request) return;
    s_media_since_us = 0;
    ++s_codec_reset_req;
    s_reprime = true;
    s_media_request = false;
    /* Wait for the acknowledgement to clear before a subsequent acquire. */
    for (int i = 0; i < 100 && s_media_owned; ++i) vTaskDelay(pdMS_TO_TICKS(5));
}

bool audio_is_muted(void) { return s_muted; }
int  audio_volume_get(void) { return s_volume; }

void audio_volume_delta(int d)
{
    audio_volume_set(s_volume + d);
}

/* A level a finger dragging a slider left on the codec without saving it
   (audio_volume_preview). The set that ends the drag asks for that same
   level, and must save it rather than take it as nothing to do. */
static bool s_volume_unsaved;

/* Puts v on the codec under settings_lock: 1 when it changed, 0 when it was
   already there, -1 when the codec did not take it. */
static int volume_apply_locked(int v)
{
#if defined(LS_BOARD_CODEC_I2C_BUS)
    /* Do not cache a failed codec write as an applied volume, or the
       equal-value shortcut prevents a later retry after the bus recovers. */
    if (v == s_volume && s_volume_applied) return 0;
    int set = 0;
    esp_err_t err = ls_audio_hw_volume(v, &set);
    s_volume_applied = err == ESP_OK;
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "codec volume %d not confirmed: %s", v, esp_err_to_name(err));
        return -1;
    }
    s_volume = v;
#else
    if (v == s_volume) return 0;
    s_volume = v;
    int set = 0;
    ls_audio_hw_volume(s_volume, &set);
#endif
    return 1;
}

void audio_volume_set(int v)
{
    settings_lock();
    if (v < 0)   v = 0;
    if (v > 100) v = 100;
    const int applied = volume_apply_locked(v);
    if (applied > 0 || (applied == 0 && s_volume_unsaved)) {
        settings_set_volume(s_volume);
        s_volume_unsaved = false;
    }
    settings_unlock();
}

void audio_volume_preview(int v)
{
    settings_lock();
    if (v < 0)   v = 0;
    if (v > 100) v = 100;
    if (volume_apply_locked(v) > 0) s_volume_unsaved = true;
    settings_unlock();
}

esp_err_t audio_out_reinit(bool swap)
{
    portENTER_CRITICAL(&s_owner_lock);
    if (!s_ready || s_capture_owned || s_media_request || s_media_owned || __atomic_load_n(&s_reinit_state, __ATOMIC_ACQUIRE)) {
        portEXIT_CRITICAL(&s_owner_lock);
        return ESP_ERR_INVALID_STATE;
    }
    s_reinit_swap = swap;
    __atomic_store_n(&s_reinit_state, 1, __ATOMIC_RELEASE);
    portEXIT_CRITICAL(&s_owner_lock);
    for (int i = 0; i < 200; ++i) {
        if (__atomic_load_n(&s_reinit_state, __ATOMIC_ACQUIRE) == 3) break;
        vTaskDelay(pdMS_TO_TICKS(5));
    }
    unsigned pending = 1;
    if (__atomic_compare_exchange_n(&s_reinit_state, &pending, 0, false,
                                     __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return ESP_ERR_TIMEOUT;
    while (__atomic_load_n(&s_reinit_state, __ATOMIC_ACQUIRE) != 3) vTaskDelay(1);
    esp_err_t result = s_reinit_result;
    __atomic_store_n(&s_reinit_state, 0, __ATOMIC_RELEASE);
    return result;
}

esp_err_t audio_out_capture_acquire(void) {
    portENTER_CRITICAL(&s_owner_lock);
    bool ok=s_ready && !s_capture_owned && !s_media_request && !s_media_owned && !__atomic_load_n(&s_reinit_state,__ATOMIC_ACQUIRE);
    if(ok)s_capture_owned=true;
    portEXIT_CRITICAL(&s_owner_lock);
    return ok?ESP_OK:ESP_ERR_INVALID_STATE;
}
void audio_out_capture_release(void) {
    portENTER_CRITICAL(&s_owner_lock);s_capture_owned=false;portEXIT_CRITICAL(&s_owner_lock);
}

bool audio_out_app_cues_available(void) {return s_ready&&!s_media_request&&!s_media_owned&&!__atomic_load_n(&s_reinit_state,__ATOMIC_ACQUIRE);}
