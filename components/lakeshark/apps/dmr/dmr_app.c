#include "dmr_app.h"

#include <string.h>

#include "call_archive.h"
#include "dmr_watch.h"

#if defined(ESP_PLATFORM)
#include "esp_timer.h"
#include "p25_state.h"
extern void audio_write_p25_voice(const int16_t *src8k, int n);
static int64_t now_us(void) { return esp_timer_get_time(); }
#else
static int64_t s_fake_us;
static int64_t now_us(void) { return s_fake_us += 1000; }
#endif

/* The call state is a kilobyte and the slot can only change between calls,
   so the choice is remade a few times a second rather than per I/Q block. */
#define SELECT_EVERY_US 100000

static dmr_listen_t s_filter;
static bool         s_filter_ready;
static bool         s_voice;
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

    /* A different slot, or a different talker on the same one, is a
       different call. An identity arriving late - 0 becoming a real ID
       part way in - is the same call learning its name, not a new one. */
    const bool moved = v->slot != s_rec_slot ||
                       (s_rec_tg && v->talkgroup && v->talkgroup != s_rec_tg) ||
                       (s_rec_src && v->source && v->source != s_rec_src);
    if (moved) archive_close();

    s_rec_slot = v->slot;
    if (v->talkgroup) s_rec_tg = v->talkgroup;
    if (v->source)    s_rec_src = v->source;
    s_recording = true;

    call_archive_audio(CALL_DMR, s_hz, v->talkgroup, v->source, v->clear,
                       pcm, (unsigned)n);
}

dmr_listen_t *dmr_app_filter(void)
{
    if (!s_filter_ready) { dmr_listen_init(&s_filter); s_filter_ready = true; }
    return &s_filter;
}

bool dmr_app_voice(void)
{
    return s_voice;
}

void dmr_app_set_voice(bool on)
{
    if (on == s_voice) return;
    s_voice = on;
    if (!on) { dmr_watch_listen_slot(0); archive_close(); }
    s_next_select = 0;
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
    if (!s_voice) return;

    const int64_t now = now_us();
    if (s_next_select && now < s_next_select) return;
    s_next_select = now + SELECT_EVERY_US;

    refresh_frequency();

    /* Both halves of the encrypted decision come from the same flag, set
       in the same tick: the one that lets the slot through and the one that
       lets the vocoder run on it. */
    const dmr_listen_t *filter = dmr_app_filter();
    dmr_watch_hear_encrypted(filter->hear_encrypted);

    dmr_watch_t w;
    if (!dmr_watch_get(&w)) return;
    /* Unless the operator asked for the noise, dmr_listen_select() refuses
       an encrypted call and nothing reaches the vocoder at all. */
    const unsigned slot = dmr_listen_select(filter, &w, now);
    dmr_watch_listen_slot(slot);
    /* Nothing worth hearing: let the file close rather than run on into
       whatever is selected next. */
    if (!slot) archive_close();
}
