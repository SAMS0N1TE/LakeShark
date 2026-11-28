#include "party_io.h"
#include "party_codec.h"
#include "../ls_mic_level.h"
#include "audio_out.h"
#include "ls_audio_hw.h"
#include "ls_board.h"
#include "sdkconfig.h"
#include "esp_attr.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdlib.h>
#include <string.h>

#include "call_recorder.h"
#include <stdio.h>

/* The last talk heard, kept on the card as a WAV to hear again (and for
   the bench to compare with what was sent). */
typedef struct recording {
    struct recording *next;
    unsigned n;
    int16_t pcm[8000 * 30];
} recording_t;
static recording_t *recording, *pending, *last_pending;
static bool saving;

static void save_talk(void)
{
    for (;;) {
        party_io_lock();
        recording_t *r = pending;
        if (r) pending = r->next;
        if (!pending) last_pending = NULL;
        if (!r) saving = false;
        party_io_unlock();
        if (!r) return;
        party_io_mkdir("/sdcard/party");
        party_io_mkdir("/sdcard/party/voice");
        const char *path = "/sdcard/party/voice/last.wav";
        const char *tmp = "/sdcard/party/voice/last.tmp";
        FILE *f = fopen(tmp, "wb");
        uint8_t h[44];
        call_wav_header(h, 8000, r->n * 2);
        bool ok = f && fwrite(h, 1, sizeof(h), f) == sizeof(h) &&
                  fwrite(r->pcm, 2, r->n, f) == r->n;
        if (f && fclose(f)) ok = false;
        if (ok && rename(tmp, path)) {
            /* FAT needs the old name freed before replacing it. */
            ok = !remove(path) && !rename(tmp, path);
        }
        if (!ok) { remove(tmp); puts("party voice: could not save last.wav"); }
        free(r);
    }
}

enum { OFF, CAPTURE, PLAY };
#define RING 2048
static EXT_RAM_BSS_ATTR struct {
    int mode;
    unsigned generation, head, tail;
    bool worker, failed;
    int16_t pcm[RING];
} A;
static EXT_RAM_BSS_ATTR int16_t stereo[PARTY_VOICE_BYTES * 4];
static EXT_RAM_BSS_ATTR int16_t block[PARTY_VOICE_BYTES * 2];
static party_decim_t filter;
static ls_mic_level_t gain;

uint8_t party_io_voice_caps(void)
{
    return (LS_HAS_AUDIO ? PARTY_CAP_VOICE : 0) | (LS_HAS_MIC ? PARTY_CAP_TALK : 0);
}

/* The worker owns codec calls. A generation change discards an in-flight read. */
static void audio_job(void)
{
    unsigned generation = 0;
    bool lease = false;
    int previous = OFF;
    int16_t last_sample = 0;
    for (;;) {
        party_io_lock();
        unsigned gen = A.generation;
        int mode = A.mode;
        int n = 0;
        if (mode == PLAY && generation == gen) {
            while (A.tail != A.head && n < (int)(sizeof(block) / sizeof(*block)))
                block[n++] = A.pcm[A.tail++ % RING];
        }
        party_io_unlock();
        if (generation != gen || mode == OFF) {
            if (lease) { audio_out_media_release(); lease = false; }
            if (previous == PLAY) audio_out_park_hold(false);
            generation = gen;
            previous = mode;
            if (mode == CAPTURE) {
                /* The media lease pauses speaker writes between DMA blocks. */
                lease = ls_audio_hw_has_mic() && audio_out_media_acquire() == ESP_OK;
                if (lease && ls_audio_hw_set_fs(16000, 16, I2S_SLOT_MODE_STEREO) != ESP_OK) {
                    audio_out_media_release();
                    lease = false;
                }
                if (lease) ls_audio_hw_in_gain(36.0f);
                memset(&filter, 0, sizeof(filter));
                ls_mic_level_reset(&gain, 16000);
                if (!lease) {
                    party_io_lock();
                    if (gen == A.generation) A.failed = true;
                    party_io_unlock();
                }
            } else if (mode == PLAY) {
                last_sample = 0;
                audio_out_park_hold(true);
                ls_audio_hw_park(false);
            } else {
                party_io_lock();
                bool done = A.mode == OFF;
                if (done) A.worker = false;
                party_io_unlock();
                if (done) return;
            }
        }
        if (mode == CAPTURE && lease) {
            size_t bytes = 0;
            bool ok = ls_audio_hw_read(stereo, sizeof(stereo), &bytes) == ESP_OK && bytes >= 8;
            int frames = bytes / 4;
            ls_mic_level_run(&gain, stereo, frames, 2);
            n = 0;
            for (int i = 0; i + 1 < frames; i += 2)
                block[n++] = party_decimate(&filter, stereo[2*i], stereo[2*i+2]);
            party_io_lock();
            if (gen == A.generation) {
                A.failed = !ok;
                for (int i = 0; i < n; i++) {
                    if (A.head - A.tail == RING) A.tail++;
                    A.pcm[A.head++ % RING] = block[i];
                }
            }
            party_io_unlock();
            if (!ok) { audio_out_media_release(); lease = false; }
        } else if (n) {
            /* Feed the same 16 kHz mono ring as FM. Keep interpolation
               history local so another live source can use its own. */
            for (int i = 0; i < n; i++) {
                stereo[2*i] = ((int)last_sample + block[i]) / 2;
                stereo[2*i+1] = last_sample = block[i];
            }
            audio_write_mono(stereo, 2*n);
            audio_out_play_now();
        } else vTaskDelay(1);
    }
}

bool party_io_voice_begin(bool capture)
{
    if (!A.worker && !party_io_run(audio_job)) return false;
    A.worker = true;
    A.mode = capture ? CAPTURE : PLAY;
    A.generation++;
    A.head = A.tail = 0;
    A.failed = false;
    if (!capture) recording = party_io_alloc(sizeof(*recording));
    return true;
}

void party_io_voice_end(void)
{
    A.mode = OFF;
    A.generation++;
    if (recording) {
        if (last_pending) last_pending->next = recording;
        else pending = recording;
        last_pending = recording;
        recording = NULL;
        if (!saving) saving = party_io_run(save_talk);
    }
}

int party_io_voice_read(int16_t *pcm, int n)
{
    if (A.failed) return -1;
    if (A.head - A.tail < (unsigned)n) return 0;
    for (int i = 0; i < n; i++) pcm[i] = A.pcm[A.tail++ % RING];
    return n;
}

void party_io_voice_play(const int16_t *pcm, int n)
{
    if (recording && recording->n + n <= 8000 * 30) {
        memcpy(recording->pcm + recording->n, pcm, n * sizeof(*pcm));
        recording->n += n;
    }
    for (int i = 0; i < n; i++) {
        if (A.head - A.tail == RING) A.tail++;
        A.pcm[A.head++ % RING] = pcm[i];
    }
}
