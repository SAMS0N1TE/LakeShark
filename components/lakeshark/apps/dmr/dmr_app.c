#include "dmr_app.h"

#include <stdatomic.h>
#include <string.h>

#include "call_archive.h"
#include "dmr_watch.h"
#include "esp_timer.h"

#if defined(ESP_PLATFORM)
#include "freertos/FreeRTOS.h"
#include "p25_state.h"
extern void audio_write_p25_voice(const int16_t *src8k, int n);
static portMUX_TYPE s_filter_lock = portMUX_INITIALIZER_UNLOCKED;
#define FILTER_LOCK()   portENTER_CRITICAL(&s_filter_lock)
#define FILTER_UNLOCK() portEXIT_CRITICAL(&s_filter_lock)
#else
#define FILTER_LOCK()   ((void)0)
#define FILTER_UNLOCK() ((void)0)
#endif

static int64_t now_us(void) { return esp_timer_get_time(); }

/* The call state is a kilobyte and the slot can only change between calls,
   so the choice is remade a few times a second rather than per I/Q block. */
#define SELECT_EVERY_US 100000

/* Two tasks meet here. The UI writes what the operator asked for - the
   voice switch and the filter - and nothing else; the receive task, which
   alone feeds the watcher and the archive's DMR input, carries it out on
   its next tick. The archive's recorder has one producer, and this keeps
   it that way. */
static dmr_listen_t s_filter_shared;    /* the UI's copy, under the lock   */
static bool         s_filter_ready;
static atomic_bool  s_voice;            /* asked for, by the UI            */
static bool         s_voice_applied;    /* carried out, by the receiver    */
static bool         s_bound;
static int64_t      s_next_select;

/* What the open recording is of. The archive splits on its own when the
   talkgroup moves or the audio stops, but it cannot see a slot change
   where both slots carry the same talkgroup, and it should not have to. */
static uint32_t s_hz;
static unsigned s_rec_slot;
static uint32_t s_rec_tg, s_rec_src;
static bool     s_recording;

static void archive_close(void)
{
    if (!s_recording) return;
    call_archive_end(CALL_DMR, false);
    s_recording = false;
    s_rec_slot = 0;
    s_rec_tg = s_rec_src = 0;
}

static void sink(const dmr_voice_info_t *v, const int16_t *pcm, int n, void *ctx)
{
    (void)ctx;
#if defined(ESP_PLATFORM)
    audio_write_p25_voice(pcm, n);
#endif

    /* The one way speech that is not known to be clear reaches the archive:
       a Basic Privacy key was applied to it and the operator has asked for
       the result to be kept. The switch is read here, per frame, so turning
       it off stops the open recording at once. */
    const bool keep = v->clear ||
                      (v->descrambled && call_archive_option(CALL_OPT_DMR_BP));

    /* Voice nothing has named - a late entry before its LC, a system that
       encrypts its LC, a call that timed out in a fade - stays out of the
       archive unless it is kept as above; then it is filed under no
       talkgroup and no source, because none was heard. Otherwise it ends
       what is open the way a pause would, so a recording made while the
       call was named is kept, not thrown away with it. */
    if (!v->named && !keep) { archive_close(); return; }

    /* A different slot, or a different talker on the same one, is a
       different call. */
    const bool moved = v->slot != s_rec_slot || v->talkgroup != s_rec_tg ||
                       v->source != s_rec_src;
    if (moved) archive_close();

    s_rec_slot = v->slot;
    s_rec_tg = v->talkgroup;
    s_rec_src = v->source;
    s_recording = true;

    /* Named, `clear` is what its LC and EMB say (dmr_watch.c voice_out). An
       encrypted call that is not kept ends and discards whatever it would
       have added. */
    /* Said before the audio, because the archive reads it when a recording
       opens: what is kept under Basic Privacy is marked as such, so nobody
       later takes it for a call that was heard in the clear. */
    call_archive_descrambled(CALL_DMR, v->descrambled);
    call_archive_audio(CALL_DMR, s_hz, v->talkgroup, v->source, keep,
                       pcm, (unsigned)n);
}

void dmr_app_set_filter(const dmr_listen_t *filter)
{
    if (!filter) return;
    FILTER_LOCK();
    s_filter_shared = *filter;
    s_filter_ready = true;
    FILTER_UNLOCK();
}

static void filter_copy(dmr_listen_t *out)
{
    FILTER_LOCK();
    const bool ready = s_filter_ready;
    if (ready) *out = s_filter_shared;
    FILTER_UNLOCK();
    if (!ready) dmr_listen_init(out);
}

bool dmr_app_voice(void)
{
    return atomic_load(&s_voice);
}

void dmr_app_set_voice(bool on)
{
    atomic_store(&s_voice, on);
}

unsigned dmr_app_slot(void)
{
    return dmr_watch_listening_slot();
}

/* Where the recording says it was heard. The DMR path never tunes, so this
   is whatever the P25 receiver is sitting on. */
static void refresh_frequency(void)
{
#if defined(ESP_PLATFORM)
    ls_iq_control_status_t rx;
    p25_get_receiver_status(&rx);
    if (rx.effective_center_known && rx.tune_state != LS_IQ_RESULT_PENDING &&
        rx.tune_state != LS_IQ_RESULT_FAILED)
        s_hz = (uint32_t)rx.effective_center_hz;
#endif
}

void dmr_app_tick(void)
{
    if (!s_bound) {
        dmr_watch_set_voice(sink, NULL);
        s_bound = true;
    }
    const bool want = atomic_load(&s_voice);
    if (want != s_voice_applied) {
        s_voice_applied = want;
        s_next_select = 0;
        if (!want) { dmr_watch_listen_slot(0); archive_close(); }
    }
    if (!want) return;

    const int64_t now = now_us();
    if (s_next_select && now < s_next_select) return;
    s_next_select = now + SELECT_EVERY_US;

    refresh_frequency();

    /* Both halves of the encrypted decision come from the same flag, set
       in the same tick: the one that lets the slot through and the one that
       lets the vocoder run on it. */
    dmr_listen_t filter;
    filter_copy(&filter);
    dmr_watch_hear_encrypted(filter.hear_encrypted);

    dmr_watch_t w;
    if (!dmr_watch_get(&w)) return;
    /* Unless the operator asked for the noise, dmr_listen_select() refuses
       an encrypted call and nothing reaches the vocoder at all. A watcher
       that has stopped being fed ages its calls out the same way, so the
       recording closes 1.5 s after the samples stop. */
    const unsigned slot = dmr_listen_select(&filter, &w, now);
    dmr_watch_listen_slot(slot);
    /* Nothing worth hearing: let the file close rather than run on into
       whatever is selected next. */
    if (!slot) archive_close();
}

void dmr_app_stop(void)
{
    s_voice_applied = false;
    dmr_watch_listen_slot(0);
    archive_close();
}
