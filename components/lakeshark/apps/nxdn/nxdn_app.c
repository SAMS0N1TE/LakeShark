#include "nxdn_app.h"

#include "nxdn_voice.h"
#include "nxdn_watch.h"

#if defined(ESP_PLATFORM)
#include "audio_out.h"
#include "esp_timer.h"
#define NOW_MS() ((uint32_t)(esp_timer_get_time() / 1000))
#else
#define NOW_MS() 0u
#endif

#define LISTEN_MS 2000u

static volatile uint32_t s_seen_ms;
static volatile bool s_seen;
static bool s_running, s_voice = true;
static int s_ran = -1;
static uint32_t s_tg;

void nxdn_app_seen(void)
{
    s_seen_ms = NOW_MS();
    s_seen = true;
}

bool nxdn_app_listening(void)
{
    return s_seen && NOW_MS() - s_seen_ms < LISTEN_MS;
}

bool nxdn_app_voice(void)
{
    return s_voice;
}

void nxdn_app_set_voice(bool on)
{
    s_voice = on;
}

static void pcm_out(const uint8_t d[NXDN_VCW_DIBITS], bool clear, void *ctx)
{
    (void)ctx;
    if (!s_voice) return;
    int16_t pcm[NXDN_PCM_SAMPLES];
    nxdn_voice_decode(d, clear, pcm);
#if defined(ESP_PLATFORM)
    audio_write_p25_voice(pcm, NXDN_PCM_SAMPLES);
#endif
}

static void learn(void)
{
    nxdn_watch_t w;
    if (!nxdn_watch_get(&w) || w.rx.ran < 0) return;
    const uint32_t tg = w.rx.call.msg && w.rx.call.group ? w.rx.call.dst : 0;
    if (w.rx.ran == s_ran && tg == s_tg) return;
    s_ran = w.rx.ran;
    s_tg = tg;
#if defined(ESP_PLATFORM)
    ls_chandb_board_nxdn((unsigned)s_ran, tg);
#endif
}

void nxdn_samples(const int16_t *samples, int count)
{
    if (!nxdn_app_listening()) {
        s_running = false;
        return;
    }
    if (!s_running) {
        nxdn_watch_reset();
        nxdn_watch_on_voice(pcm_out, NULL);
        nxdn_voice_reset();
        s_ran = -1;
        s_tg = 0;
        s_running = true;
    }
    nxdn_watch_samples(samples, count);
    learn();
}
