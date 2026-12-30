#include "ls_lap_context.h"
/* Opt-in mixer/capture and worker-owned bounded WAV streams. */
#include "ls_lap_net_audio.h"
#include "ls_lap_radio.h"
#include "../../../app-sdk/include/lap_nfm.h"
#include "ls_mic_level.h"
#if LAP_DEVICE
#include "audio/audio_out.h"
#include "board/ls_audio_hw.h"
#endif
#define MIX_N 2048u
#define MIC_N 4096u
#define MIC_BLOCK 512u
#define MIC_BLOCKS 4                       /* at most in one pass: more than the hardware can keep */
#define WAV_MAX 960000u
static atomic_flag lock = ATOMIC_FLAG_INIT;
#if !LAP_DEVICE
#include <stdlib.h>
static bool sim_muted, sim_live;
static int sim_mic_level = 1200;
static FILE *sim_input, *sim_output;
static ls_lap_sound_host_t host_audio;
ls_lap_sound_host_t *ls_lap_sound_host(void) { return &host_audio; }
void ls_lap_sound_script(const char *c) {
    if (!av_take(&lock))
        return;
    if (!strncmp(c, "micpcm=", 7))
        sim_mic_level = atoi(c + 7);
    else if (!strncmp(c, "audiomute=", 10))
        sim_muted = atoi(c + 10) != 0;
    else if (!strncmp(c, "audiolive=", 10))
        sim_live = atoi(c + 10) != 0;
    else if (!strncmp(c, "micwav=", 7)) {
        if (sim_input)
            fclose(sim_input);
        sim_input = fopen(c + 7, "rb");
        if (sim_input)
            fseek(sim_input, 44, SEEK_SET);
    } else if (!strncmp(c, "mixpcm=", 7)) {
        if (sim_output) {
            fflush(sim_output);
            fclose(sim_output);
        }
        sim_output = fopen(c + 7, "wb");
    }
    av_give(&lock);
}
#endif
static atomic_bool mic_indicators[LS_LAP_CONTEXTS];
#define mic_indicator mic_indicators[ls_lap_context_index()]
static LS_LAP_POOL unsigned p4_epoch_slots[LS_LAP_CONTEXTS], serial;
#define p4_epoch (p4_epoch_slots[ls_lap_context_index()])

static LS_LAP_POOL atomic_int p4_canceled_slots[LS_LAP_CONTEXTS][2], p4_mic_cancel_slots[LS_LAP_CONTEXTS], p4_record_stop_slots[LS_LAP_CONTEXTS], p4_published_slots[LS_LAP_CONTEXTS][2], p4_mic_published_slots[LS_LAP_CONTEXTS];
#define p4_canceled (p4_canceled_slots[ls_lap_context_index()])
#define p4_mic_cancel (p4_mic_cancel_slots[ls_lap_context_index()])
#define p4_mic_published (p4_mic_published_slots[ls_lap_context_index()])
#define p4_published (p4_published_slots[ls_lap_context_index()])
#define p4_record_stop (p4_record_stop_slots[ls_lap_context_index()])

static LS_LAP_POOL uint32_t p4_paced_slots[LS_LAP_CONTEXTS];
#define p4_paced (p4_paced_slots[ls_lap_context_index()])

typedef struct {
    int16_t pcm[MIX_N];
    unsigned head, tail;
    uint32_t consumed, dropped;
    int volume, duck;
    bool enabled;
} mix_channel;
static EXT_RAM_BSS_ATTR mix_channel p4_mix_slots[LS_LAP_CONTEXTS][3];
#define p4_mix (p4_mix_slots[ls_lap_context_index()])
static uint32_t mixed_at;
static bool mixed_clock, mixing;           /* mixing: the last pass had something to play */
static unsigned active_mixers(void) {
    unsigned n=0; for(unsigned i=0;i<LS_LAP_CONTEXTS;i++) n+=atomic_load(&ls_lap_av_actives[i]); return n;
}

static EXT_RAM_BSS_ATTR struct mic_capture {
    int id;
    bool acquired;
    bool voice;
    ls_mic_level_t level;
    lap_operation_t status;
    int16_t pcm[MIC_N];
    unsigned head, tail;
    uint32_t total, lost, last;            /* lost: the count so far; last: when something came, ms */
    unsigned waiting;                      /* the simulator's stand-in for the DMA */
} p4_mic_slots[LS_LAP_CONTEXTS];
#define p4_mic (p4_mic_slots[ls_lap_context_index()])

static EXT_RAM_BSS_ATTR struct stream {
    int id, channel;
    unsigned epoch;
    bool started;
    char path[128];
    FILE *file;
    uint32_t bytes, limit, remaining;
    lap_operation_t status;
} p4_streams_slots[LS_LAP_CONTEXTS][2];
#define p4_streams (p4_streams_slots[ls_lap_context_index()])

static int new_id(void) {
    serial = serial % 0xfffffff + 1;
    return serial;
}
bool ls_lap_mic_active(void) { for(unsigned i=0;i<LS_LAP_CONTEXTS;i++) if(atomic_load(&mic_indicators[i])) return true; return false; }
static atomic_uint sounded_ms;
bool ls_lap_sound_playing(void) { const unsigned t = atomic_load(&sounded_ms); return t && (int32_t)(ls_lap_av_now() - t) < 1000; }
static int access(uint32_t hw) { return ls_lap_av_access(hw, false); }
static void reset_mix(void) {
    memset(p4_mix, 0, sizeof(p4_mix));
    for (int i = 0; i < 3; i++) {
        p4_mix[i].volume = 100;
        p4_mix[i].duck = 30;
    }
    p4_paced = ls_lap_av_now();
    if(!mixed_clock || (active_mixers()==1 && atomic_load(&ls_lap_av_active))) { mixed_at=p4_paced; mixed_clock=true; }
}
int lap_mixer_config(int channel, int volume, int duck) {
    int e = access(LAP_HW_SPEAKER);
    if (e)
        return e;
    if (channel < 0 || channel >= 3 || volume < 0 || volume > 100 || duck < 0 || duck > 100)
        return LAP_IO_EINVAL;
    if (!av_take(&lock))
        return LAP_IO_EBUSY;
    if (p4_epoch != atomic_load(&ls_lap_av_epoch)) {
        av_give(&lock);
        return LAP_IO_EAGAIN;
    }
    p4_mix[channel].enabled = true;
    p4_mix[channel].volume = volume;
    p4_mix[channel].duck = duck;
    av_give(&lock);
    ls_lap_av_wake();
    return 0;
}
int lap_mixer_write(int channel, const int16_t *pcm, int n) {
    int e = access(LAP_HW_SPEAKER);
    if (e)
        return e;
    if (channel < 0 || channel >= 3 || n < 0 || n > (int)MIX_N ||
        (n && !ls_lap_api_readable(pcm, n * sizeof(*pcm))))
        return LAP_IO_EINVAL;
    if (!av_take(&lock))
        return LAP_IO_EBUSY;
    if (p4_epoch != atomic_load(&ls_lap_av_epoch) || !p4_mix[channel].enabled) {
        av_give(&lock);
        return LAP_IO_EAGAIN;
    }
    unsigned room = MIX_N - (p4_mix[channel].head - p4_mix[channel].tail);
    if (n > (int)room)
        n = room;
    for (int i = 0; i < n; i++)
        p4_mix[channel].pcm[p4_mix[channel].head++ % MIX_N] = pcm[i];
    av_give(&lock);
    ls_lap_av_wake();
    return n;
}
void lap_mixer_clear(int channel) {
    if (!ls_lap_api_inside() || channel < 0 || channel >= 3 || !av_take(&lock))
        return;
    p4_mix[channel].tail = p4_mix[channel].head;
    av_give(&lock);
}
int lap_mixer_status(int channel, lap_operation_t *out) {
    int e = access(LAP_HW_SPEAKER);
    if (e)
        return e;
    if (channel < 0 || channel >= 3 || !ls_lap_api_readable(out, sizeof(*out)))
        return LAP_IO_EINVAL;
    if (!av_take(&lock))
        return LAP_IO_EBUSY;
    *out = av_status(p4_mix[channel].head == p4_mix[channel].tail ? LAP_OPERATION_DONE : LAP_OPERATION_READY, 0);
    out->transferred = p4_mix[channel].consumed;
    out->dropped = p4_mix[channel].dropped;
    av_give(&lock);
    return 0;
}
static int mic_open(bool voice) {
    if (!(ls_lap_granted() & LAP_CAP_MIC))
        return LAP_IO_EACCES;
    int e = access(LAP_HW_MIC);
    if (e)
        return e;
    if (!av_take(&lock))
        return LAP_IO_EBUSY;
    int h = LAP_IO_EBUSY;
    if (!p4_mic.id && p4_epoch == atomic_load(&ls_lap_av_epoch) && ls_lap_resource_claim(LS_LAP_LEASE_MIC,true)) {
        atomic_store(&p4_mic_published, 0);
        memset(&p4_mic, 0, sizeof(p4_mic));
        p4_mic.id = h = new_id();
        p4_mic.voice = voice;
        atomic_store(&p4_mic_published, h);
        p4_mic.status = av_status(LAP_OPERATION_PENDING, 0);
        atomic_store(&mic_indicator, true);
    }
    av_give(&lock);
    ls_lap_av_wake();
    return h;
}
int lap_mic_open(void) { return mic_open(false); }
int lap_mic_open_voice(void) { return mic_open(true); }

#if LAP_DEVICE && CONFIG_LS_TDP4_UNIVERSAL
#include "audio/speech.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
/* The worker never holds an app pointer. One bounded scratch clip is
   shared by the device, identified by both app slot and launch epoch. */
static EXT_RAM_BSS_ATTR int16_t rendered[SPEECH_RATE_HZ * 10];
static speech_clip_t clip = {.pcm=rendered,.capacity=sizeof rendered / sizeof *rendered};
static int clip_id;
static unsigned clip_epoch,clip_slot;
int lap_voice_play(const int16_t *pcm,int n) {
    if(!(ls_lap_granted() & LAP_CAP_RADIO_RX)) return LAP_IO_EACCES;
    int e=access(LAP_HW_SPEAKER);
    if(e) return e;
    if(n<=0 || n>(int)MIX_N || !ls_lap_api_readable(pcm,n*sizeof *pcm)) return LAP_IO_EINVAL;
    if(audio_is_muted()) return n;
    if(audio_out_ring_avail()>=3200 || !audio_out_app_cues_available()) return LAP_IO_EAGAIN;
    int sent=audio_write_live(pcm,n);
    if(sent) audio_out_play_now();
    return sent;
}
/* The sound task holds the lock for a moment every pass. An app takes a busy
   answer as a lost message, so wait it out here. */
static bool clip_take(void) {
    for(int i=0;i<20;i++) {
        if(av_take(&lock)) return true;
        vTaskDelay(1);
    }
    return false;
}
int lap_voice_prepare(const char *text) {
    char copy[81];
    if(!ls_lap_av_string(copy,sizeof copy,text) || !copy[0]) return LAP_IO_EINVAL;
    if(!clip_take()) return LAP_IO_EBUSY;
    int id=LAP_IO_EBUSY;
    if(!clip_id || speech_clip_result(&clip)) {
        clip_id=0;
        if(speech_clip_start(&clip,copy)) {
            clip_epoch=atomic_load(&ls_lap_av_epoch);
            clip_slot=ls_lap_context_index();
            clip_id=id=new_id();
        } else id=LAP_IO_EIO;
    }
    av_give(&lock);
    return id;
}
int lap_voice_read(int h,int offset,int16_t *pcm,int n) {
    if(offset<0 || n<0 || n>512 || (n && !ls_lap_api_readable(pcm,n*sizeof *pcm))) return LAP_IO_EINVAL;
    extern int ls_lap_clip_block(int,int,int16_t *,int);
    return ls_lap_clip_block(h,offset,pcm,n);
}
int ls_lap_clip_block(int h,int offset,int16_t *pcm,int n) {
    if(!clip_take()) return LAP_IO_EBUSY;
    int rc=LAP_IO_ECLOSED;
    if(h>0 && h==clip_id && clip_slot==ls_lap_context_index() && clip_epoch==atomic_load(&ls_lap_av_epoch)) {
        int len=speech_clip_result(&clip);
        if(len<0) rc=LAP_IO_EIO;
        else if(!n) rc=len;
        else if(offset>=len) rc=0;
        else {
            rc=n<len-offset?n:len-offset;
            memcpy(pcm,rendered+offset,rc*sizeof *pcm);
        }
    }
    av_give(&lock);
    return rc;
}
#else
int lap_voice_play(const int16_t *pcm,int n) { return lap_mixer_write(LAP_MIX_VOICE,pcm,n); }
int lap_voice_prepare(const char *text) { (void)text;return LAP_IO_ENOTSUP; }
int lap_voice_read(int h,int offset,int16_t *pcm,int n) {
    (void)h;(void)offset;(void)pcm;(void)n;return LAP_IO_ENOTSUP;
}
#endif
int lap_mic_read(int h, int16_t *pcm, int max, lap_operation_t *status) {
    int e = access(LAP_HW_MIC);
    if (e)
        return e;
    if (h <= 0)
        return LAP_IO_ECLOSED;
    if (max < 0 || max > (int)MIC_N || (max && !ls_lap_api_readable(pcm, max * sizeof(*pcm))) ||
        !ls_lap_api_readable(status, sizeof(*status)))
        return LAP_IO_EINVAL;
    if (!av_take(&lock))
        return LAP_IO_EBUSY;
    int n = LAP_IO_ECLOSED;
    if (p4_mic.id == h && p4_epoch == atomic_load(&ls_lap_av_epoch) && atomic_load(&p4_mic_cancel) != h) {
        *status = p4_mic.status;
        unsigned k = p4_mic.head - p4_mic.tail;
        if (k > (unsigned)max)
            k = max;
        for (unsigned i = 0; i < k; i++)
            pcm[i] = p4_mic.pcm[p4_mic.tail++ % MIC_N];
        n = k ? (int)k : p4_mic.status.error ? p4_mic.status.error : LAP_IO_EAGAIN;
    }
    av_give(&lock);
    return n;
}
#if defined(ESP_PLATFORM) && CONFIG_LS_TDP4_UNIVERSAL
/* The DMR producer reads the owner's FIFO into firmware memory. A zero
   length read validates a handle and begins the call: what the ring holds
   was captured before the key went down, and carrying it would leave the
   codec that far behind the speaker for the whole transmission. Lost samples
   are counted, not an error: the receiver closing costs some every time. */
int ls_lap_dmr_mic_read(unsigned slot, unsigned epoch, int mic, int16_t *dst, int max, unsigned *lost) {
    if (max < 0 || max > 320 || (max && !dst))
        return LAP_IO_EINVAL;
    if (slot >= LS_LAP_CONTEXTS || mic <= 0)
        return LAP_IO_ECLOSED;
    if (!av_take(&lock))
        return max ? 0 : LAP_IO_EBUSY;

    struct mic_capture *capture = &p4_mic_slots[slot];
    int n = LAP_IO_ECLOSED;
    if (lost) *lost = capture->status.dropped;
    if (atomic_load(&ls_lap_av_actives[slot]) && epoch == atomic_load(&ls_lap_av_epochs[slot]) &&
        epoch == p4_epoch_slots[slot] && capture->id == mic && capture->voice &&
        atomic_load(&p4_mic_cancel_slots[slot]) != mic) {
        n = capture->status.error;
        if (!n) {
            if (capture->status.state == LAP_OPERATION_DONE)
                n = LAP_IO_ECLOSED;
            else if (!max)
                capture->tail = capture->head;
            else {
                unsigned count = capture->head - capture->tail;
                n = count < (unsigned)max ? (int)count : max;
                for (int i = 0; i < n; i++)
                    dst[i] = capture->pcm[capture->tail++ % MIC_N];
            }
        }
    }
    av_give(&lock);
    return n;
}
#endif
void lap_mic_close(int h) {
    if (ls_lap_api_inside() && h > 0)
        av_close(&p4_mic_cancel, &p4_mic_published, h);
    ls_lap_av_wake();
}

static int stream_open(int index, int channel, const char *name, uint32_t limit, int capture) {
    int e = access(LAP_HW_SD | (index ? LAP_HW_MIC : LAP_HW_SPEAKER));
    if (e)
        return e;
    char copied[49], path[128];
    if (!ls_lap_av_string(copied, sizeof(copied), name) || !ls_lap_api_data_path(path, sizeof(path), copied))
        return LAP_IO_EINVAL;
    if (!av_take(&lock))
        return LAP_IO_EBUSY;
    if (index == 1 && (capture != p4_mic.id || atomic_load(&p4_mic_cancel) == p4_mic.id || p4_mic.status.error ||
                       !(ls_lap_granted() & LAP_CAP_MIC))) {
        av_give(&lock);
        return LAP_IO_ECLOSED;
    }
    if (p4_streams[1 - index].id && p4_streams[1 - index].status.state != LAP_OPERATION_DONE &&
        !strcmp(p4_streams[1 - index].path, path)) {
        av_give(&lock);
        return LAP_IO_EBUSY;
    }
    int h = LAP_IO_EBUSY;
    if (!p4_streams[index].id && p4_epoch == atomic_load(&ls_lap_av_epoch)) {
        struct stream *s = &p4_streams[index];
        memset(s, 0, sizeof(*s));
        s->id = h = new_id() * 2 + index;
        atomic_store(&p4_published[index], h);
        s->epoch = p4_epoch;
        s->channel = channel;
        s->limit = limit;
        s->status = av_status(LAP_OPERATION_PENDING, 0);
        strcpy(s->path, path);
    }
    av_give(&lock);
    ls_lap_av_wake();
    return h;
}
int lap_sample_play(int channel, const char *name) {
    if (channel < 0 || channel >= 3)
        return LAP_IO_EINVAL;
    return stream_open(0, channel, name, WAV_MAX, 0);
}
int lap_audio_record_start(int h, const char *name, uint32_t max_ms) {
    if (!h || !max_ms || max_ms > 30000)
        return LAP_IO_EINVAL;
    return stream_open(1, 0, name, max_ms * 32, h);
}
int lap_audio_record_stop(int h) {
    int e = access(LAP_HW_SD);
    if (e)
        return e;
    if (!av_take(&lock))
        return LAP_IO_EBUSY;
    bool valid = p4_streams[1].id == h && p4_streams[1].epoch == atomic_load(&ls_lap_av_epoch) &&
                 atomic_load(&p4_canceled[1]) != h;
    if (valid)
        atomic_store(&p4_record_stop, h);
    av_give(&lock);
    ls_lap_av_wake();
    return valid ? 0 : LAP_IO_ECLOSED;
}

int lap_audio_operation(int h, lap_operation_t *out) {
    int e = access(0);
    if (e)
        return e;
    if (!ls_lap_api_readable(out, sizeof(*out)))
        return LAP_IO_EINVAL;
    if (!av_take(&lock))
        return LAP_IO_EBUSY;
    int r = LAP_IO_ECLOSED;
    for (int i = 0; i < 2; i++)
        if (p4_streams[i].id == h && p4_streams[i].epoch == atomic_load(&ls_lap_av_epoch) &&
            atomic_load(&p4_canceled[i]) != h) {
            *out = p4_streams[i].status;
            r = 0;
            break;
        }
    av_give(&lock);
    return r;
}
void lap_audio_close(int h) {
    if (ls_lap_api_inside() && h > 0)
        av_close(&p4_canceled[(unsigned)h % 2], &p4_published[(unsigned)h % 2], h);
    ls_lap_av_wake();
}

static uint32_t u32(const uint8_t *p) {
    return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static void put32(uint8_t *p, uint32_t v) {
    for (int i = 0; i < 4; i++)
        p[i] = v >> (i * 8);
}
static bool header(FILE *f, uint32_t bytes) {
    uint8_t h[44] = {0};
    memcpy(h, "RIFF", 4);
    put32(h + 4, bytes + 36);
    memcpy(h + 8, "WAVEfmt ", 8);
    put32(h + 16, 16);
    h[20] = 1;
    h[22] = 1;
    put32(h + 24, 16000);
    put32(h + 28, 32000);
    h[32] = 2;
    h[34] = 16;
    memcpy(h + 36, "data", 4);
    put32(h + 40, bytes);
    return !fseek(f, 0, SEEK_SET) && fwrite(h, 1, sizeof(h), f) == sizeof(h);
}
static int wav_open(struct stream *s) {
    s->file = fopen(s->path, "rb");
    if (!s->file)
        return LAP_IO_EIO;
    uint8_t h[16];
    if (fread(h, 1, 12, s->file) != 12 || memcmp(h, "RIFF", 4) || memcmp(h + 8, "WAVE", 4))
        return LAP_IO_EINVAL;
    uint32_t riff = u32(h + 4);
    if (riff < 4 || riff > WAV_MAX + 4096)
        return LAP_IO_ELIMIT;
    uint32_t left = riff - 4;
    bool format = false;
    while (left >= 8) {
        if (fread(h, 1, 8, s->file) != 8)
            return LAP_IO_EIO;
        left -= 8;
        uint32_t n = u32(h + 4);
        if (n > left || n + (n & 1) > left)
            return LAP_IO_EINVAL;
        if (!memcmp(h, "fmt ", 4)) {
            if (n < 16 || fread(h, 1, 16, s->file) != 16)
                return LAP_IO_EINVAL;
            if (h[0] != 1 || h[1] || h[2] != 1 || h[3] || u32(h + 4) != 16000 || u32(h + 8) != 32000 ||
                h[12] != 2 || h[13] || h[14] != 16 || h[15])
                return LAP_IO_ENOTSUP;
            format = true;
            if (fseek(s->file, n - 16 + (n & 1), SEEK_CUR))
                return LAP_IO_EIO;
        } else if (!memcmp(h, "data", 4)) {
            if (!format || !n || (n & 1))
                return LAP_IO_EINVAL;
            if (n > WAV_MAX)
                return LAP_IO_ELIMIT;
            s->remaining = n;
            return 0;
        } else if (fseek(s->file, n + (n & 1), SEEK_CUR))
            return LAP_IO_EIO;
        left -= n + (n & 1);
    }
    return LAP_IO_EINVAL;
}
static void finish(struct stream *s, bool record, int error) {
    /* Even an immediate stop is a valid empty WAV. */
    if (record && !s->started && !s->file && !error) {
        s->started = true;
        s->file = fopen(s->path, "wb");
        if (!s->file)
            error = LAP_IO_EIO;
    }

    if (s->file) {
        if (record && !header(s->file, s->bytes))
            error = LAP_IO_EIO;
        if (fclose(s->file))
            error = LAP_IO_EIO;
        s->file = NULL;
    }
    s->status.state = LAP_OPERATION_DONE;
    s->status.error = error;
    s->status.transferred = s->bytes;
}
/* The microphone, up to a block: what is waiting, never waited for. Less than a block: that was all. */
#if LAP_DEVICE
static int mic_take(int16_t *pcm) {
    static EXT_RAM_BSS_ATTR int16_t stereo[2 * MIC_BLOCK];
    size_t bytes = 0;
    if (ls_audio_hw_read_waiting(stereo, sizeof(stereo), &bytes) != ESP_OK)
        return LAP_IO_EIO;
    if(p4_mic.voice) ls_mic_level_run(&p4_mic.level,stereo,bytes/4,2);
    for (unsigned j = 0; j < bytes / 4; j++)
        pcm[j] = stereo[j * 2];
    return bytes / 4;
}
static unsigned mic_lost(void) {
    const uint32_t all = ls_audio_hw_read_lost() / 4, more = (all - p4_mic.lost) & 0x3fffffff;
    p4_mic.lost = all;
    return more;
}
static void mic_begin(void) {              /* what lay there was heard before the app asked */
    static EXT_RAM_BSS_ATTR int16_t old[MIC_BLOCK];
    for (int i = 0; i < MIC_BLOCKS && mic_take(old) == (int)MIC_BLOCK; i++) {}
    (void)mic_lost();
}
#else
/* As the board's driver does it: 80 ms are kept, what comes on top of that is lost. */
static int mic_take(int16_t *pcm) {
    unsigned n = p4_mic.waiting < MIC_BLOCK ? p4_mic.waiting : MIC_BLOCK;
    p4_mic.waiting -= n;
    for (unsigned j = 0; j < n; j++)
        pcm[j] = ((p4_mic.total + j) % 32 < 16) ? sim_mic_level : -sim_mic_level;
    if (sim_input)
        for (unsigned got = 0, again = 0; got < n && again < 2;) {
            unsigned k = fread(pcm + got, sizeof(*pcm), n - got, sim_input);
            got += k;
            if (got == n)
                break;
            again = k ? 0 : again + 1;     /* round again; a file with nothing in it is given up */
            clearerr(sim_input);
            fseek(sim_input, 44, SEEK_SET);
        }
    return n;
}
static unsigned mic_lost(void) {
    const unsigned n = p4_mic.lost;
    p4_mic.lost = 0;
    return n;
}
static void mic_begin(void) { p4_mic.waiting = p4_mic.lost = 0; }
static void mic_hear(unsigned ms) {
    p4_mic.waiting += ms * 16;
    if (p4_mic.waiting <= 1280)
        return;
    const unsigned gone = p4_mic.waiting - 1280;
    p4_mic.waiting = 1280;
    p4_mic.lost += gone;
    if (sim_input)
        fseek(sim_input, 2L * gone, SEEK_CUR);
}
#endif
static void mic_fail(void) {
    p4_mic.status.error = LAP_IO_EIO;
    p4_mic.status.state = LAP_OPERATION_DONE;
#if LAP_DEVICE
    audio_out_capture_release();
#endif
    p4_mic.acquired = false;
    atomic_store(&mic_indicator, false);
    if (p4_streams[1].id && p4_streams[1].status.state != LAP_OPERATION_DONE)
        finish(&p4_streams[1], true, LAP_IO_EIO);
}
static void mic_record(const int16_t *pcm, unsigned got) {
    struct stream *s = &p4_streams[1];
    if (!s->id || s->status.state == LAP_OPERATION_DONE)
        return;
    if (!s->started) {
        s->started = true;
        s->file = fopen(s->path, "wb");
        if (!s->file || !header(s->file, 0))
            finish(s, true, LAP_IO_EIO);
        else {
            s->status.state = LAP_OPERATION_READY;
            fseek(s->file, 44, SEEK_SET);
        }
    }
    if (!s->file)
        return;
    unsigned k = got;
    if (k > (s->limit - s->bytes) / 2)
        k = (s->limit - s->bytes) / 2;
    static EXT_RAM_BSS_ATTR uint8_t data[2 * MIC_BLOCK];
    for (unsigned j = 0; j < k; j++) {
        data[2 * j] = pcm[j];
        data[2 * j + 1] = (uint16_t)pcm[j] >> 8;
    }
    unsigned written = fwrite(data, 2, k, s->file);
    s->bytes += written * 2;
    s->status.transferred = s->bytes;
    if (written != k)
        finish(s, true, LAP_IO_EIO);
    else if (s->bytes == s->limit)
        finish(s, true, 0);
}
static void mic_pass(uint32_t now) {
    static EXT_RAM_BSS_ATTR int16_t pcm[MIC_BLOCK];
    for (int i = 0, got = MIC_BLOCK; i < MIC_BLOCKS && got == (int)MIC_BLOCK; i++) {
        got = mic_take(pcm);
        if (got < 0 || (!got && now - p4_mic.last > 1000)) {      /* a second of nothing is no microphone */
            mic_fail();
            return;
        }
        if (!got)
            break;
        p4_mic.last = now;
        mic_record(pcm, got);
        for (int j = 0; j < got; j++) {
            if (p4_mic.head - p4_mic.tail == MIC_N)
                p4_mic.status.dropped++;
            else
                p4_mic.pcm[p4_mic.head++ % MIC_N] = pcm[j];
        }
        p4_mic.total += got;
        p4_mic.status.transferred = p4_mic.total;
    }
    const unsigned gone = mic_lost();      /* this pass came too late for these */
    p4_mic.status.dropped += gone;
    if (p4_streams[1].id && p4_streams[1].status.state != LAP_OPERATION_DONE)
        p4_streams[1].status.dropped += gone;
}
/* One hardware-rate mix across every resident, regardless of which slot
   the IO scheduler visits first. Each channel consumes exactly once.
   The time since the last pass is played in one go, up to what a channel can
   hold (128 ms); a sound that starts begins with a block. The speaker's queue
   keeps a second and is not fed over 200 ms, so nothing here waits for it. */
static bool mix_pass(uint32_t now) {
    static EXT_RAM_BSS_ATTR int16_t output[512];
    const unsigned elapsed = now - mixed_at, most = mixing ? MIX_N : 512;
    unsigned due = elapsed > most / 16 ? most : elapsed * 16;
    if (!due)
        return false;
    mixed_at = now;
    mixing = false;
#if LAP_DEVICE
    const bool dropping = audio_is_muted() || audio_out_live_active() || audio_out_ring_avail() >= 6400 ||
                          !audio_out_app_cues_available();
#else
    const bool dropping = sim_muted || sim_live;
#endif
    for (unsigned n; due; due -= n) {
        n = due > 512 ? 512 : due;
        uint32_t before[LS_LAP_CONTEXTS][3];
        for (unsigned s = 0; s < LS_LAP_CONTEXTS; s++)
            for (int i = 0; i < 3; i++)
                before[s][i] = p4_mix_slots[s][i].consumed;
        bool any = false, lost = dropping;
        for (unsigned j = 0; j < n; j++) {
            int32_t sum = 0;
            bool voice=false;
            for(unsigned s=0;s<LS_LAP_CONTEXTS;s++) if(atomic_load(&ls_lap_av_actives[s]))
                voice=voice||p4_mix_slots[s][2].head!=p4_mix_slots[s][2].tail;
            for(unsigned s=0;s<LS_LAP_CONTEXTS;s++) if(atomic_load(&ls_lap_av_actives[s]))
            for (int i = 0; i < 3; i++) {
                mix_channel *m=&p4_mix_slots[s][i];
                if (m->head != m->tail) {
                    any = true;
                    m->consumed++;
                    int volume = m->volume;
                    if (i != 2 && voice)
                        volume = volume * m->duck / 100;
                    sum += (int32_t)m->pcm[m->tail++ % MIX_N] * volume / 100;
                }
            }
            output[j] = sum > 32767 ? 32767 : sum < -32768 ? -32768 : sum;
        }
#if LAP_DEVICE
        if (any && !dropping)              /* no waiting: another writer has the queue, or it was taken away */
            lost = !audio_write_cue_wait(output, n, 0);
#else
        host_audio.count = n;
        host_audio.frames += n;
        memcpy(host_audio.pcm, output, n * sizeof(*output));
        if (sim_output && any)
            fwrite(output, sizeof(*output), n, sim_output);
#endif
        if (lost)
            for (unsigned s = 0; s < LS_LAP_CONTEXTS; s++)
                for (int i = 0; i < 3; i++)
                    p4_mix_slots[s][i].dropped += p4_mix_slots[s][i].consumed - before[s][i];
        mixing = mixing || any;
    }
    if (mixing)
        atomic_store(&sounded_ms, now | 1u);
#if LAP_DEVICE
    if (mixing && !dropping)
        audio_out_play_now();
#endif
    return mixing;
}
bool ls_lap_sound_service(void) {
    if (!av_take(&lock))
        return true;
    unsigned current = atomic_load(&ls_lap_av_epoch);
    bool changed = p4_epoch != current;
    if (changed) {
#if !LAP_DEVICE
        if (!active_mixers()) {
            if (sim_input) {
                fclose(sim_input);
                sim_input = NULL;
            }
            if (sim_output) {
                fclose(sim_output);
                sim_output = NULL;
            }
        }
#endif
        reset_mix();
        p4_epoch = current;
        if (p4_mic.id)
            av_cancel(&p4_mic_cancel, p4_mic.id);
    }
    for (int i = 0; i < 2; i++)
        if (p4_streams[i].id && (p4_streams[i].epoch != p4_epoch || atomic_load(&p4_canceled[i]) == p4_streams[i].id)) {
            finish(&p4_streams[i], i == 1, 0);
            atomic_store(&p4_published[i], 0);
            memset(&p4_streams[i], 0, sizeof(p4_streams[i]));
        }
    if (p4_mic.id && (changed || atomic_load(&p4_mic_cancel) == p4_mic.id)) {
        if (p4_streams[1].id && p4_streams[1].status.state != LAP_OPERATION_DONE)
            finish(&p4_streams[1], true, 0);
#if LAP_DEVICE
        if (p4_mic.acquired)
            audio_out_capture_release();
#endif
        atomic_store(&p4_mic_published, 0);
        memset(&p4_mic, 0, sizeof(p4_mic));
        ls_lap_resource_claim(LS_LAP_LEASE_MIC,false);
        atomic_store(&mic_indicator, false);
    }
    if (p4_streams[1].id && atomic_load(&p4_record_stop) == p4_streams[1].id && p4_streams[1].status.state != LAP_OPERATION_DONE)
        finish(&p4_streams[1], true, 0);
    bool busy = p4_mic.id != 0;
    if (p4_streams[0].id && p4_streams[0].status.state != LAP_OPERATION_DONE) {
        struct stream *s = &p4_streams[0];
        busy = true;
        if (!s->started) {
            int r = wav_open(s);
            s->started = true;
            if (r)
                finish(s, false, r);
            else {
                p4_mix[s->channel].enabled = true;
                s->status.state = LAP_OPERATION_READY;
            }
        }
        if (s->file) {
            /* As much as the mixer has taken: a block a pass was too little for a late one. */
            static EXT_RAM_BSS_ATTR uint8_t data[1024];
            for (unsigned n; s->file && (n = MIX_N - (p4_mix[s->channel].head - p4_mix[s->channel].tail)) > 0;) {
                if (n > s->remaining / 2)
                    n = s->remaining / 2;
                if (n > 512)
                    n = 512;
                if (fread(data, 2, n, s->file) != n) {
                    finish(s, false, LAP_IO_EIO);
                    break;
                }
                for (unsigned j = 0; j < n; j++)
                    p4_mix[s->channel].pcm[p4_mix[s->channel].head++ % MIX_N] =
                        (int16_t)(data[2 * j] | (unsigned)data[2 * j + 1] << 8);
                s->remaining -= n * 2;
                s->bytes += n * 2;
                s->status.transferred = s->bytes;
                if (s->remaining < 2)
                    finish(s, false, 0);
            }
        }
    }
    if (p4_mic.id && !p4_mic.acquired && !p4_mic.status.error) {
#if LAP_DEVICE
        int r = audio_out_capture_acquire();
        if (r || !ls_audio_hw_has_mic() || (p4_mic.voice && ls_audio_hw_in_gain(36.0f)!=ESP_OK)) {
            if (!r)
                audio_out_capture_release();
            p4_mic.status.error = r ? LAP_IO_EBUSY : LAP_IO_ENOTSUP;
            if (p4_streams[1].id && p4_streams[1].status.state != LAP_OPERATION_DONE)
                finish(&p4_streams[1], true, p4_mic.status.error);
            p4_mic.status.state = LAP_OPERATION_DONE;
            atomic_store(&mic_indicator, false);
        } else {
            p4_mic.acquired = true;
            p4_mic.last = ls_lap_av_now();
            mic_begin();
            if(p4_mic.voice) ls_mic_level_reset(&p4_mic.level,16000);
            p4_mic.status.state = LAP_OPERATION_READY;
        }
#else
        p4_mic.acquired = true;
        p4_mic.last = p4_paced = ls_lap_av_now();
        mic_begin();
        p4_mic.status.state = LAP_OPERATION_READY;
#endif
    }
    uint32_t now = ls_lap_av_now();
#if !LAP_DEVICE
    if (p4_mic.acquired && !p4_mic.status.error)
        mic_hear(now - p4_paced);
#endif
    p4_paced = now;
    if (p4_mic.acquired && !p4_mic.status.error)
        mic_pass(now);
    const bool any = mix_pass(now);
    for(unsigned s=0;s<LS_LAP_CONTEXTS;s++) if(atomic_load(&ls_lap_av_actives[s]))
        for (int i = 0; i < 3; i++) busy=busy||p4_mix_slots[s][i].head!=p4_mix_slots[s][i].tail;
    av_give(&lock);
    return busy || any;
}

#include "ls_lap_usage.h"
ls_lap_usage_t ls_lap_sound_usage(unsigned s) {
    ls_lap_usage_t v={sizeof(p4_mix_slots[s])+sizeof(p4_mic_slots[s])+sizeof(p4_streams_slots[s]),atomic_load(&p4_mic_published_slots[s])>0};
    for(int i=0;i<2;i++) v.handles+=atomic_load(&p4_published_slots[s][i])>0;
    for(int i=0;i<3;i++) v.handles+=p4_mix_slots[s][i].enabled;
    return v;
}
