#include "speech.h"
#include "speech_text.h"
#include "voice_player.h"
#include "words/word_reader.h"
#include "audio_out.h"
#include "settings.h"

#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_attr.h"
#include "esp_timer.h"
#include "sdkconfig.h"

#include <dirent.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>

static const char *TAG = "speech";

#if CONFIG_LS_APP_MODULES && CONFIG_LS_TDP4_UNIVERSAL && !CONFIG_LS_APP_MODULES_SMALL && !CONFIG_COMPILER_CXX_EXCEPTIONS
#define SPEECH_MODULE 1
#endif

/* 12.2 KB of parameter tracks per second of speech; 64 KB holds a
   five-second sentence. Longer sentences are split, not refused. */
#define SPEECH_ARENA_BYTES (64 * 1024)
/* The longest contact phrase peaked at 2.6 KB of stack on the board; `say`
   prints what is left. PSRAM: the worker never touches flash or NVS. */
#define SPEECH_STACK_BYTES 8192
#define SPEECH_QUEUE_LEN   4
/* Lowest working priority: under load (dual-band ADS-B plus UAT on this core)
   synthesis ran slower than real time and, never blocking, starved IDLE1
   into the task watchdog. Speech slows down; the receivers do not. */
#define SPEECH_PRIO        1
#define SPEECH_CORE        tskNO_AFFINITY   /* takes whichever core has room */
/* Synthesis gives the core away at least this often. */
#define SPEECH_YIELD_US    10000
/* Lowest priority is right while the speaker has plenty queued. It is not
   when the cores are busy with something it cannot outrank: a desk window
   drawing MAP (prio 4, core 1), the bridge sending it to the PC (prio 2,
   core 0) and the map's own renderers (prio 1, round robin with this) left
   synthesis slower than real time, so ADS-B call-outs started late and
   broke up into gaps. Under BEHIND ms of audio queued, synthesis runs at the
   UI's priority, still yielding every SPEECH_YIELD_US and still under every
   receiver (ADS-B rx is 5), until it is AHEAD again. */
#define SPEECH_PRIO_BEHIND 4
#define SPEECH_BEHIND_MS   300
#define SPEECH_AHEAD_MS    700
/* The files and the memory of a voice from the card go back after this much silence. */
#define PACK_REST_MS       10000

typedef struct {
    char     text[SPEECH_TEXT_MAX];
    char    *long_text;  /* Owned by this queue entry, released by the worker. */
    uint32_t gen;
    uint32_t id;      /* nonzero for a caller waiting in speech_say() */
    bool     local;   /* Never forward field alerts to the radio gateway. */
    bool     quiet;   /* speech_measure(): made in full, heard by nobody */
    speech_clip_t *clip;
} speech_req_t;

typedef struct {
    int64_t first_us;
    int64_t sink_us;
    int64_t yield_us;
    bool    stopped;
    bool    raised, quiet, local;
    speech_clip_t *clip;
    uint32_t gen, samples;
    int32_t  lead_ms;   /* quiet: the least there would have been left to play */
} speech_job_t;

static QueueHandle_t     s_q;
static TaskHandle_t      s_task;
static SemaphoreHandle_t s_sync_lock;
static SemaphoreHandle_t s_done;
static uint8_t          *s_arena;
static volatile bool     s_ready;
static volatile uint32_t s_gen;
static uint32_t          s_next_id;
static volatile uint32_t s_done_id;
static volatile speech_voice_t  s_voice = SPEECH_VOICE_GLITCH;
static volatile int              s_volume = 100;
static volatile bool             s_clear;
static char                      s_pack[SPEECH_VOICE_NAME_MAX];   /* a voice from the card, or empty */
static portMUX_TYPE              s_pack_lock = portMUX_INITIALIZER_UNLOCKED;
_Static_assert(SPEECH_VOICE_NAME_MAX <= VOICE_ID_MAX, "an id must fit");
static volatile speech_result_t s_sync_result;
static speech_stats_t    s_stats;

/* A second listener for everything spoken (radio B's FM voice gateway puts
   it on the air): 16 kHz PCM, called in the speech task, must not block. */
static void (*volatile s_tap)(const int16_t *pcm16k, int n);
void speech_set_tap(void (*tap)(const int16_t *pcm16k, int n)) { s_tap = tap; }

static bool speech_breathe(speech_job_t *j, int64_t now)
{
    if (!j->yield_us) j->yield_us = now;
    else if (now - j->yield_us >= SPEECH_YIELD_US) {
        vTaskDelay(1);
        j->yield_us = esp_timer_get_time();
    }
    return true;
}

#ifdef SPEECH_MODULE
/* Only the speech worker initializes the synthesizer. A low-priority boot
   attempt overlaps the rest of startup. Retry if the module was installed
   after boot or if there was too little memory at the first attempt. */
static bool prepare_synth(void)
{
    static bool ready;
    if (!ready) ready = speech_engine_init() == SPEECH_ENGINE_OK;
    return ready;
}
#endif

static bool speech_sink(const int16_t *pcm, int n, void *ctx)
{
    speech_job_t *j = (speech_job_t *)ctx;
    if (j->gen != __atomic_load_n(&s_gen, __ATOMIC_ACQUIRE)) { j->stopped = true; return false; }
    if (!j->quiet && (audio_out_live_active() || audio_is_muted())) { j->stopped = true; return false; }
    if (!n) return speech_breathe(j, esp_timer_get_time());         /* a voice still at work: nothing to play yet */
    if (j->quiet) {
        if (j->clip) {
            speech_clip_t *c = j->clip;
            if (n > c->capacity - c->used) {
                j->stopped = true;
                return false;
            }
            memcpy(c->pcm + c->used, pcm, n * sizeof(*pcm));
            c->used += n;
        }
        const int64_t now = esp_timer_get_time();
        if (!j->first_us) j->first_us = now;
        const int32_t lead = (int32_t)(j->samples / (SPEECH_RATE_HZ / 1000)) - (int32_t)((now - j->first_us) / 1000);
        if (!j->samples || lead < j->lead_ms) j->lead_ms = lead;
        j->samples += (uint32_t)n;
        return speech_breathe(j, now);
    }
    void (*const tap)(const int16_t *, int) = s_tap;
    if (tap && !j->local) tap(pcm, n);

    /* The speech level is not applied here: audio_out applies it after the
       equalizer, whose leveler would otherwise undo it. */
    const int64_t t0 = esp_timer_get_time();
    const bool ok = audio_write_speech(pcm, n);
    const int64_t t1 = esp_timer_get_time();
    j->sink_us += t1 - t0;
    if (!ok) { j->stopped = true; return false; }
    if (!j->first_us) j->first_us = t1;
    /* How far ahead of the speaker this is, and the priority that keeps it so. */
    const uint32_t queued_ms = audio_out_ring_avail() / (AUDIO_RATE_HZ / 1000 * (uint32_t)sizeof(int16_t));
    if (!j->raised && queued_ms < SPEECH_BEHIND_MS) {
        vTaskPrioritySet(NULL, SPEECH_PRIO_BEHIND);
        j->raised = true;
        s_stats.raised++;
    } else if (j->raised && queued_ms >= SPEECH_AHEAD_MS) {
        vTaskPrioritySet(NULL, SPEECH_PRIO);
        j->raised = false;
    }
    /* The engine only stops here, between chunks; a full ring already
       sleeps in audio_write_speech, an empty one never does. */
    return speech_breathe(j, t1);
}

static speech_result_t speak_one(const speech_req_t *r)
{
    if (r->gen != __atomic_load_n(&s_gen, __ATOMIC_ACQUIRE)) {
        s_stats.stopped++;
        return SPEECH_STOPPED;
    }

    const char *text = r->long_text ? r->long_text : r->text;
    if (!r->quiet) {
        if (audio_out_live_active() || audio_is_muted()) { s_stats.stopped++; return SPEECH_STOPPED; }
        audio_out_speech_begin();
    }
    speech_job_t job = { .gen = r->gen, .quiet = r->quiet, .local = r->local, .clip = r->clip };
    speech_engine_stats_t st = { 0 };
    const uint32_t under0 = audio_underruns_get();
    const int64_t t0 = esp_timer_get_time();
    int rc;
    const bool want_clear = s_clear;
    /* The voice from the card says all of the text or none of it. */
    char pack[SPEECH_VOICE_NAME_MAX];
    portENTER_CRITICAL(&s_pack_lock);
    memcpy(pack, s_pack, sizeof(pack));
    portEXIT_CRITICAL(&s_pack_lock);
    voice_say_t by_pack = VOICE_SAY_NO;
    static bool had_pack;
    if (had_pack && !pack[0]) voice_player_rest();
    had_pack = pack[0] != 0;
    if (pack[0] || want_clear) {
        /* Selection wakes the background module loader. Give the first
           preview a chance to use the chosen voice without blocking the UI. */
        for (int i = 0; i < 50; i++) {
            const bool player = !pack[0] || voice_player_ready();
            if (word_reader_ready() && player) break;
            if (!speech_sink(NULL, 0, &job)) { s_stats.stopped++; return SPEECH_STOPPED; }
            vTaskDelay(pdMS_TO_TICKS(20));
        }
    }
    const bool clear = want_clear && word_reader_ready();
    if (pack[0]) {
        by_pack = voice_player_say(pack, text, speech_sink, &job, &st.samples);
        if (by_pack == VOICE_SAY_NO) {
            if (job.clip) job.clip->used = 0;
            s_stats.pack_not++; st.samples = 0;
        }
        else if (by_pack == VOICE_SAY_DONE) s_stats.pack_spoken++;
    }
    if (by_pack != VOICE_SAY_NO) {
        rc = by_pack == VOICE_SAY_DONE ? SPEECH_ENGINE_OK : SPEECH_ENGINE_STOPPED;
#ifdef SPEECH_MODULE
    } else if (!prepare_synth()) {
        rc = SPEECH_ENGINE_NO_MEMORY;
#endif
    } else {
        speech_engine_clear_words(clear);
        speech_engine_reader(clear ? word_reader_word : NULL);
        /* Words take more room than the text they come from: a sentence at a time. */
        char part[240];
        const char *p = text;
        rc = SPEECH_ENGINE_NO_PHONES;
        while (*p) {
            if (clear) {
                if (!speech_text_next(&p, part, sizeof(part))) break;
            } else {
                size_t len = strnlen(p, sizeof(part) - 1);
                if (p[len]) {
                    size_t cut = len;
                    while (cut && (p[cut] != ' ' || !strchr(".?!", p[cut-1]))) --cut;
                    if (!cut) {
                        cut = len;
                        while (cut && p[cut] != ' ') --cut;
                    }
                    if (cut) len = cut;
                }
                memcpy(part, p, len);
                part[len] = 0;
                p += len;
            }
            speech_engine_stats_t one;
            speech_voice_t voice = s_voice;
            if (r->clip && voice == SPEECH_VOICE_GLITCH) voice = SPEECH_VOICE_CALM;
            const int got = speech_engine_say(voice, part, s_arena, SPEECH_ARENA_BYTES,
                                              speech_sink, &job, &one);
            st.units += one.units;
            st.samples += one.samples;
            if (one.arena_peak > st.arena_peak) st.arena_peak = one.arena_peak;
            if (got == SPEECH_ENGINE_NO_PHONES) continue;
            rc = got;
            if (rc != SPEECH_ENGINE_OK) break;
        }
    }
    const int64_t total = esp_timer_get_time() - t0;
    if (job.raised) vTaskPrioritySet(NULL, SPEECH_PRIO);
    /* Gaps in this sentence that the speaker filled with silence, counted up
       to the end of synthesis (the tail still playing is not in it). */
    s_stats.last_underruns = audio_underruns_get() - under0;

    const uint32_t first_ms = job.first_us ? (uint32_t)((job.first_us - t0) / 1000) : 0;
    const uint32_t synth_ms = (uint32_t)((total - job.sink_us) / 1000);
    s_stats.last_first_ms = first_ms;
    s_stats.last_synth_ms = synth_ms;
    s_stats.last_audio_ms = st.samples / (SPEECH_RATE_HZ / 1000);
    s_stats.last_units    = st.units;
    s_stats.last_lead_ms  = job.lead_ms;
    if (first_ms > s_stats.max_first_ms) s_stats.max_first_ms = first_ms;
    if (synth_ms > s_stats.max_synth_ms) s_stats.max_synth_ms = synth_ms;
    if (st.arena_peak > s_stats.arena_peak) s_stats.arena_peak = st.arena_peak;

    if (rc == SPEECH_ENGINE_OK) { s_stats.spoken++; return SPEECH_SPOKEN; }
    if (rc == SPEECH_ENGINE_STOPPED || job.stopped) { s_stats.stopped++; return SPEECH_STOPPED; }
    s_stats.failed++;
    s_stats.last_error = rc;
    if (!r->clip) ESP_LOGW(TAG, "not spoken (%d): \"%s\"", rc, r->text);
    return SPEECH_FAILED;
}

/* A separate bounded queue keeps elective speech behind live audio. A
   wakeup has no text, so it cannot be mistaken for a synchronous request. */
static EXT_RAM_BSS_ATTR speech_gate_t s_gate;
static portMUX_TYPE s_alert_lock = portMUX_INITIALIZER_UNLOCKED;
static uint32_t stamp(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

bool speech_alert_enabled(speak_kind_t kind)
{
    portENTER_CRITICAL(&s_alert_lock);
    const bool on = speech_gate_is_on(&s_gate, kind);
    portEXIT_CRITICAL(&s_alert_lock);
    return on;
}

void speech_alert_set(speak_kind_t kind, bool on)
{
    portENTER_CRITICAL(&s_alert_lock);
    speech_gate_set(&s_gate, kind, on);
    const uint32_t bits = s_gate.on;
    portEXIT_CRITICAL(&s_alert_lock);
    settings_speech_alerts_set(bits);
}

bool speech_alert(speak_kind_t kind, speak_rank_t rank, const char *text)
{
    if (!s_ready || audio_is_muted() || !text || strnlen(text, SPEECH_GATE_TEXT) >= SPEECH_GATE_TEXT)
        return false;
    const uint32_t now = stamp();
    portENTER_CRITICAL(&s_alert_lock);
    const bool wake = !speech_gate_waiting(&s_gate);
    const bool ok = speech_gate_offer(&s_gate, kind, rank, text, now, false) == SPEAK_WAITS;
    portEXIT_CRITICAL(&s_alert_lock);
    if (ok && wake) {
        static const speech_req_t empty;
        (void)xQueueSend(s_q, &empty, 0);
    }
    return ok;
}

static bool next_alert(speech_req_t *r, bool *waiting)
{
    static speak_item_t item;
    speech_gate_do_t how;
    const uint32_t now = stamp();
    const speech_gate_now_t state = { .muted = audio_is_muted(), .speaking = -1 };
    const bool live = audio_out_live_active();
    portENTER_CRITICAL(&s_alert_lock);
    const bool got = (!live || state.muted) && speech_gate_take(&s_gate, &state, now, &item, &how);
    *waiting = speech_gate_waiting(&s_gate) != 0;
    if (got) r->gen = __atomic_load_n(&s_gen, __ATOMIC_ACQUIRE);
    portEXIT_CRITICAL(&s_alert_lock);
    if (got) {
        memcpy(r->text, item.text, sizeof(r->text));
        r->long_text = NULL;
        r->local = true;
        r->clip = NULL;
        r->id = 0;
        r->quiet = false;
    }
    return got;
}

static void speech_task(void *arg)
{
    (void)arg;
#ifdef SPEECH_MODULE
    if (!prepare_synth()) ESP_LOGW(TAG, "speech module unavailable at worker start");
#endif
    static speech_req_t r;
    bool rest = true, waiting;
    uint32_t last = 0;
    for (;;) {
        if (!next_alert(&r, &waiting)) {
            const TickType_t wait = waiting ? pdMS_TO_TICKS(200) :
                                    rest ? portMAX_DELAY : pdMS_TO_TICKS(PACK_REST_MS);
            if (xQueueReceive(s_q, &r, wait) != pdTRUE) {
                if (!rest && stamp() - last >= PACK_REST_MS) {
                    voice_player_rest();
                    word_reader_rest();
                    rest = true;
                }
                continue;
            }
            if (!r.text[0] && !r.long_text) continue;
        }
        rest = false;
        /* Someone waits to send a clip. At the lowest priority a 5 s message
           took a minute beside a LoRa SDR receiver. */
        if (r.clip) vTaskPrioritySet(NULL, SPEECH_PRIO_BEHIND);
        const speech_result_t res = speak_one(&r);
        if (r.clip) vTaskPrioritySet(NULL, SPEECH_PRIO);
        if (r.clip) {
            speech_clip_t *c = r.clip;
            r.clip = NULL;
            __atomic_store_n(&c->result, res == SPEECH_SPOKEN && c->used ? c->used : -1, __ATOMIC_RELEASE);
        }
        heap_caps_free(r.long_text);
        r.long_text = NULL;
        last = stamp();
        if (r.id) {
            s_sync_result = res;
            s_done_id = r.id;
            xSemaphoreGive(s_done);
        }
    }
}

esp_err_t speech_init(void)
{
    if (s_ready) return ESP_OK;

    /* Everything below is PSRAM; this proves it stays that way. */
    const size_t internal_before = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
#ifndef SPEECH_MODULE
    const int rc = speech_engine_init();
    if (rc != SPEECH_ENGINE_OK) {
        ESP_LOGW(TAG, "engine init failed (%d); speech off", rc);
        return ESP_ERR_NO_MEM;
    }
#endif
    s_arena = heap_caps_malloc(SPEECH_ARENA_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_q = xQueueCreateWithCaps(SPEECH_QUEUE_LEN, sizeof(speech_req_t),
                               MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_sync_lock = xSemaphoreCreateMutexWithCaps(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_done = xSemaphoreCreateBinaryWithCaps(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_arena || !s_q || !s_sync_lock || !s_done ||
        xTaskCreatePinnedToCoreWithCaps(speech_task, "speech", SPEECH_STACK_BYTES, NULL,
                                        SPEECH_PRIO, &s_task, SPEECH_CORE,
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdTRUE) {
        ESP_LOGW(TAG, "no memory for speech; speech off");
        if (s_done) vSemaphoreDeleteWithCaps(s_done);
        if (s_sync_lock) vSemaphoreDeleteWithCaps(s_sync_lock);
        if (s_q) vQueueDeleteWithCaps(s_q);
        heap_caps_free(s_arena);
        s_done = s_sync_lock = NULL;
        s_q = NULL;
        s_arena = NULL;
        s_task = NULL;
        return ESP_ERR_NO_MEM;
    }
    s_stats.arena_bytes = SPEECH_ARENA_BYTES;
    s_stats.stack_bytes = SPEECH_STACK_BYTES;
    s_ready = true;
    ESP_LOGI(TAG, "ready: voice %s, arena %u B, internal RAM used %d B",
             speech_voice_name(s_voice), (unsigned)SPEECH_ARENA_BYTES,
             (int)internal_before - (int)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    return ESP_OK;
}

bool speech_available(void) { return s_ready; }

/* Keep common callouts allocation-free. One long request holds one queue slot. */
static bool fill_req(speech_req_t *r, const char *text)
{
    if (!text || !*text) return false;
    r->gen = __atomic_load_n(&s_gen, __ATOMIC_ACQUIRE);
    const size_t n = strnlen(text, SPEECH_REQUEST_MAX);
    if (n == SPEECH_REQUEST_MAX) return false;
    r->long_text = NULL;
    if (n >= sizeof(r->text)) {
        r->long_text = heap_caps_malloc(n + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!r->long_text) return false;
        r->text[0] = 0;
    }
    memcpy(r->long_text ? r->long_text : r->text, text, n + 1);
    r->id = 0;
    r->quiet = false;
    r->local = false;
    r->clip = NULL;
    return true;
}

bool speech_clip_start(speech_clip_t *clip, const char *text)
{
    speech_req_t r;
    if (!s_ready || !clip || !clip->pcm || clip->capacity < 1 || !text ||
        strnlen(text, sizeof(r.text)) == sizeof(r.text) || !fill_req(&r, text)) return false;
    clip->used = 0;
    __atomic_store_n(&clip->result, 0, __ATOMIC_RELEASE);
    r.quiet = r.local = true;
    r.clip = clip;
    return xQueueSend(s_q, &r, 0) == pdTRUE;
}

static speech_result_t say_and_wait(const char *text, bool quiet)
{
    if (!s_ready) return SPEECH_UNAVAILABLE;
    speech_req_t r;
    if (!fill_req(&r, text)) return SPEECH_FAILED;

    /* One waiter at a time; a completion is matched to its request by id,
       so one left behind by a caller that gave up is not taken as this. */
    xSemaphoreTake(s_sync_lock, portMAX_DELAY);
    if (++s_next_id == 0) s_next_id = 1;
    r.id = s_next_id;
    r.quiet = quiet;
    speech_result_t res = SPEECH_FAILED;
    if (xQueueSend(s_q, &r, pdMS_TO_TICKS(200)) != pdTRUE) {
        heap_caps_free(r.long_text);
        s_stats.busy++;
        res = SPEECH_BUSY;
    } else {
        const TickType_t until = xTaskGetTickCount() + pdMS_TO_TICKS(r.long_text ? 900000 : 30000);
        for (;;) {
            const TickType_t now = xTaskGetTickCount();
            if ((int32_t)(until - now) <= 0) break;
            if (xSemaphoreTake(s_done, until - now) != pdTRUE) break;
            if (s_done_id == r.id) { res = s_sync_result; break; }
        }
    }
    xSemaphoreGive(s_sync_lock);
    return res;
}

speech_result_t speech_say(const char *text) { return say_and_wait(text, false); }
speech_result_t speech_measure(const char *text) { return say_and_wait(text, true); }

speech_result_t speech_say_async(const char *text)
{
    if (!s_ready) return SPEECH_UNAVAILABLE;
    speech_req_t r;
    if (!fill_req(&r, text)) return SPEECH_FAILED;
    if (xQueueSend(s_q, &r, 0) != pdTRUE) {
        heap_caps_free(r.long_text);
        s_stats.busy++;
        return SPEECH_BUSY;
    }
    return SPEECH_SPOKEN;
}

void speech_cancel(void)
{
    __atomic_add_fetch(&s_gen, 1, __ATOMIC_RELEASE);
    portENTER_CRITICAL(&s_alert_lock);
    memset(s_gate.wait, 0, sizeof(s_gate.wait));
    portEXIT_CRITICAL(&s_alert_lock);
    audio_out_speech_discard();
}

speech_voice_t speech_voice_get(void) { return s_voice; }

void speech_voice_set(speech_voice_t v)
{
    if ((int)v < 0 || v >= SPEECH_VOICE_COUNT) v = SPEECH_VOICE_GLITCH;
    s_voice = v;
}

bool speech_clear_get(void) { return s_clear; }
bool speech_read_marks(void)
{
    portENTER_CRITICAL(&s_pack_lock);
    const bool card = s_pack[0] != 0;
    portEXIT_CRITICAL(&s_pack_lock);
    return card || s_clear;
}
void speech_clear_set(bool on) { s_clear = on; if (on) word_reader_want(); }

int  speech_volume_get(void) { return s_volume; }

void speech_volume_set(int pct)
{
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    s_volume = pct;
    audio_out_speech_level_set(pct);
}

speech_voice_t speech_voice_step(int dir)
{
    const int n = SPEECH_VOICE_COUNT;
    const speech_voice_t v = (speech_voice_t)((((int)s_voice + dir) % n + n) % n);
    speech_voice_use(speech_voice_name(v));
    return v;
}

static void pack_set(const char *id)
{
    char p[SPEECH_VOICE_NAME_MAX] = "";
    strncpy(p, id, sizeof(p) - 1);
    portENTER_CRITICAL(&s_pack_lock);
    memcpy(s_pack, p, sizeof(s_pack));
    portEXIT_CRITICAL(&s_pack_lock);
}

bool speech_voice_use(const char *name)
{
    if (!name) return false;
    for (int v = 0; v < SPEECH_VOICE_COUNT; v++) {
        if (strcmp(name, speech_voice_name((speech_voice_t)v))) continue;
        pack_set("");
        speech_voice_set((speech_voice_t)v);
        settings_speech_voice_set(v);
        settings_speech_pack_set("");
        return true;
    }
    if (strlen(name) >= SPEECH_VOICE_NAME_MAX || !voice_id_ok(name)) return false;
    pack_set(name);
    (void)voice_player_ready();
    word_reader_want();
    settings_speech_pack_set(name);
    return true;
}

void speech_voice_used(char *out, size_t n)
{
    if (!out || !n) return;
    char p[SPEECH_VOICE_NAME_MAX];
    portENTER_CRITICAL(&s_pack_lock);
    memcpy(p, s_pack, sizeof(p));
    portEXIT_CRITICAL(&s_pack_lock);
    strncpy(out, p[0] ? p : speech_voice_name(s_voice), n - 1);
    out[n - 1] = 0;
}

/* LSV1 is self-contained. Keep reading standalone LSNV models and styles too. */
int speech_card_voices(char (*out)[SPEECH_VOICE_NAME_MAX], int max)
{
    if (!out || max <= 0) return 0;
    int n = 0;
    DIR *d = opendir(VOICE_PACK_DIR);
    for (struct dirent *e; d && n < max && (e = readdir(d));) {
        const char *dot = strrchr(e->d_name, '.');
        const size_t len = dot ? (size_t)(dot - e->d_name) : 0;
        if (!len || len >= SPEECH_VOICE_NAME_MAX) continue;
        const bool style = !strcmp(dot, ".sty");
        const bool bundle = !strcmp(dot, ".lsv");
        if (!bundle && !style && strcmp(dot, ".bin")) continue;
        memcpy(out[n], e->d_name, len);
        out[n][len] = 0;
        if (!voice_id_ok(out[n])) continue;
        bool exists = false;
        for (int i = 0; i < SPEECH_VOICE_COUNT; ++i)
            exists |= !strcmp(out[n], speech_voice_name((speech_voice_t)i));
        for (int i = 0; i < n; ++i) exists |= !strcmp(out[n], out[i]);
        if (exists) continue;
        if (!style && !bundle) {
            char path[sizeof(VOICE_PACK_DIR) + SPEECH_VOICE_NAME_MAX + 5] = VOICE_PACK_DIR "/", magic[4] = "";
            strcat(strcat(path, out[n]), ".bin");
            const int fd = open(path, O_RDONLY);
            const bool voice = fd >= 0 && read(fd, magic, 4) == 4 &&
                               (!memcmp(magic, "LSNV", 4) || !memcmp(magic, "LSV1", 4));
            if (fd >= 0) close(fd);
            if (!voice) continue;
        }
        n++;
    }
    if (d) closedir(d);
    return n;
}

void speech_voice_restore(void)
{
    const uint32_t bits = settings_speech_alerts_get();
    portENTER_CRITICAL(&s_alert_lock);
    s_gate.on = bits;
    portEXIT_CRITICAL(&s_alert_lock);
    char p[SPEECH_VOICE_NAME_MAX];
    speech_voice_set((speech_voice_t)settings_speech_voice_get());
    settings_speech_pack_get(p, sizeof(p));
    if (!voice_id_ok(p)) p[0] = 0;
    pack_set(p);
    if (p[0]) { (void)voice_player_ready(); word_reader_want(); }
}

void speech_stats_get(speech_stats_t *out)
{
    if (!out) return;
    *out = s_stats;
    out->available = s_ready;
    out->stack_unused = s_task ? (unsigned)uxTaskGetStackHighWaterMark(s_task) : 0;
}
