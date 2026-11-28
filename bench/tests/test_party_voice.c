#include "party/party_voice.h"
#include "party/party_codec.h"
#include "party/party_io.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails;
#define CHECK(e) do { if (!(e)) { printf("FAIL line %d: %s\n", __LINE__, #e); fails++; } } while (0)
static uint32_t now = 100000;
int64_t esp_timer_get_time(void) { return (int64_t)now * 1000; }
void ls_shim_time_set(int64_t t) { now = t / 1000; }
int party_wd_poll(party_find_t *out, int max, uint32_t since,
    bool (*want)(uint16_t,const char *,const uint8_t *,uint8_t), bool *running,bool *hooked)
{
    (void)out; (void)max; (void)since; (void)want;
    *running = *hooked = false; return 0;
}
extern void (*lssim_party_speaker)(const int16_t *, int);
int party_console_command(int argc, char **argv);
static void tick(int ms) { for (int i = 0; i < ms; i += 5) { now += 5; party_tick(); } }
static party_voice_stats_t stats(void) { party_voice_stats_t s; party_voice_stats(&s); return s; }

static void codec(void)
{
    for (int noise = 0; noise <= 1; noise++) {
        party_ima_t state = {0};
        uint32_t rng = 761;
        double signal = 0, error = 0, filtered = 0;
        for (int frame = 0; frame < 100; frame++) {
            int16_t pcm[320], decoded[320];
            uint8_t data[160];
            for (int i = 0; i < 320; i++) {
                rng = rng * 1664525u + 1013904223u;
                filtered = .88 * filtered + .12 * ((int)(rng >> 16) - 32768);
                double t = (320 * frame + i) / 8000.;
                pcm[i] = noise ? (filtered + 4200*sin(2*M_PI*140*t)) *
                            (.6+.4*sin(2*M_PI*3*t)) : 16000*sin(2*M_PI*440*t);
            }
            party_ima_t start = state;
            party_ima_encode(&state, pcm, data, 160);
            party_ima_decode(start, data, decoded, 160);
            for (int i = 0; i < 320; i++) {
                double e = pcm[i] - decoded[i];
                signal += (double)pcm[i]*pcm[i]; error += e*e;
            }
        }
        double snr = 10*log10(signal/error);
        printf("%s SNR %.2f dB\n", noise ? "speech-like noise" : "440 Hz sine", snr);
        CHECK(snr > (noise ? 17 : 25));
    }
    party_decim_t filter = {0};
    for (int i = 0; i < 100; i++) {
        int16_t v = party_decimate(&filter,20000,-20000);
        if (i > 30) CHECK(abs(v) < 30);
    }
}

#define FRAMES 40
static struct { uint8_t data[200]; int n; } air[FRAMES+2];
static unsigned played;
static int16_t last_pcm[360];
static bool expected_gap, any_pcm;
static void speaker(const int16_t *pcm, int n)
{
    CHECK(n == 360);
    if (expected_gap && played % 10 == 5) {
        for (int i = 0; i < n; i++) CHECK(pcm[i] == last_pcm[i]/2);
    }
    memcpy(last_pcm, pcm, n*sizeof(*pcm));
    for (int i = 0; i < n; i++) if (pcm[i]) any_pcm = true;
    played++;
}
static void replay(int i, int member)
{
    air[i].data[3] = member;
    CHECK(party_loop_inject(air[i].data, air[i].n, -70, 5));
}

static void talk(int loss, int peer)
{
    tick(350);
    party_voice_stats_t before = stats();
    CHECK(party_ptt_down() == PARTY_VOICE_TALKING);
    tick(FRAMES*45);
    party_ptt_up();
    int n, count = 0;
    uint8_t d[200];
    bool bulk;
    while (party_loop_take(d,&n,&bulk)) {
        if (!party_voice_type(d[0]&31)) continue;
        CHECK(count < FRAMES+2 && bulk && d[4] == PARTY_ALL);
        if (count >= FRAMES+2) break;
        memcpy(air[count].data,d,n);
        air[count++].n = n;
    }
    CHECK(count == FRAMES+2);
    if (count != FRAMES+2) return;
    expected_gap = loss;
    played = 0; any_pcm = false;
    replay(0,peer); tick(5);
    CHECK(party_ptt_down() == PARTY_VOICE_BUSY);
    for (int i = 0; i < FRAMES; i++) {
        if (!loss || i%10 != 5) {
            if (i == 7) { replay(9,peer); replay(8,peer); }
            else replay(i+1,peer);
        }
        if (i == 15) replay(3,peer);
        tick(45);
    }
    replay(FRAMES+1,peer); tick(200);
    party_voice_stats_t s = stats();
    CHECK(s.received-before.received == FRAMES - (loss ? 4 : 0));
    CHECK(s.lost-before.lost == (loss ? 4 : 0));
    CHECK(s.late > before.late && any_pcm && played == FRAMES);
    CHECK(s.voice_air_ms > before.voice_air_ms);
    CHECK(party_ptt_down() == PARTY_VOICE_BUSY);
    printf("loop %d%% loss: %lu received, %lu concealed, %u played\n",loss?10:0,
          (unsigned long)(s.received-before.received),(unsigned long)(s.lost-before.lost),played);
}

static void console_clip(void)
{
    /* Stereo PCM at 44.1 kHz, with different left and right levels. */
    uint8_t header[44] = {'R','I','F','F',0,0,0,0,'W','A','V','E','f','m','t',' ',
        16,0,0,0,1,0,2,0,0x44,0xac,0,0,0x10,0xb1,2,0,4,0,16,0,'d','a','t','a'};
    uint32_t size = (44100 * 45 / 100) * 4, riff = size+36;
    memcpy(header+4,&riff,4); memcpy(header+40,&size,4);
    char path[300]; snprintf(path,sizeof(path),"%s/voice-test.wav",party_io_dir());
    FILE *f = fopen(path,"wb"); CHECK(f);
    if (!f) return;
    fwrite(header,1,44,f);
    for (unsigned i = 0; i < size/4; i++) {
        int16_t v[2] = {16000*sin(i*2*M_PI*400/44100),0};
        fwrite(v,sizeof(v),1,f);
    }
    fclose(f);
    char *args[] = {"party","voice","send",path};
    CHECK(!party_console_command(4,args));
    tick(700);
    int n, frames = 0, peak = 0;
    bool bulk;
    uint8_t d[200];
    while (party_loop_take(d,&n,&bulk)) {
        party_hdr_t h;
        party_msg_t m;
        if (party_decode(d,n,party_state()->key.party,&h,&m) != PARTY_TALK_FRAME) continue;
        CHECK(bulk && m.voice.seq == frames);
        int16_t pcm[360];
        party_ima_decode((party_ima_t){m.voice.predictor,m.voice.index},m.voice.data,pcm,m.voice.bytes);
        for (int i = 0; i < 360; i++) if (abs(pcm[i]) > peak) peak = abs(pcm[i]);
        frames++;
    }
    CHECK(frames == 10 && peak > 7000 && peak < 9500);
    remove(path);
}

int main(void)
{
    codec();
    CHECK(party_init_deferred());
    party_prof_file_t empty = {0}; party_prof_take(&empty);
    int pi = party_prof_new("VOICE");
    party_prof_t *pr = party_prof(pi);
    strcpy(pr->code,"voice bench");
    CHECK(party_start()); tick(200);
    unsigned me = party_state()->me;
    CHECK(me > 1 && me < 254);
    lssim_party_speaker = speaker;
    console_clip();
    talk(0,me-1); talk(1,me-1);
    tick(350);
    CHECK(party_ptt_down() == PARTY_VOICE_TALKING);
    replay(0,me+1); tick(10);
    CHECK(stats().state == PARTY_VOICE_TALKING);
    /* A new talk from the lower member, after the simultaneous higher one. */
    air[0].data[PARTY_HDR]++;
    replay(0,me-1); tick(10);
    CHECK(stats().state == PARTY_VOICE_LISTENING && stats().talker == me-1);
    party_ptt_up(); tick(500);
    CHECK(party_ptt_down() == PARTY_VOICE_TALKING && stats().seconds_left == 30);
    tick(29950);
    CHECK(stats().state == PARTY_VOICE_TALKING && stats().seconds_left == 1);
    tick(50);
    CHECK(party_ptt_down() == PARTY_VOICE_BUSY && stats().state == PARTY_VOICE_BUSY);
    party_link_stats_t at_cap;
    party_link_loop()->stats(&at_cap);
    tick(1000);
    CHECK(stats().sent == at_cap.voice_frames_tx);
    party_ptt_up();
    pr->mode = PARTY_MODE_LONG; party_prof_applied(); tick(100);
    CHECK(party_ptt_down() == PARTY_VOICE_UNAVAILABLE && strstr(stats().why,"LONG"));
    party_stop();
    _putenv("LSSIM_PARTY_NO_MIC=1");
    pr->mode = PARTY_MODE_AUTO;
    CHECK(party_start()); tick(250);
    CHECK(party_ptt_down() == PARTY_VOICE_UNAVAILABLE && strstr(stats().why,"microphone"));
    uint8_t d[PARTY_DGRAM_MAX];
    int len;
    bool bulk, hello = false;
    while (party_loop_take(d, &len, &bulk)) {
        party_hdr_t h; party_msg_t m;
        if (party_decode(d, len, party_state()->key.party, &h, &m) == PARTY_HELLO) {
            CHECK((m.hello.caps & (PARTY_CAP_VOICE | PARTY_CAP_TALK)) == PARTY_CAP_VOICE);
            hello = true;
        }
    }
    CHECK(hello);
    expected_gap = false;
    replay(0,me-1); tick(5);
    CHECK(stats().state == PARTY_VOICE_LISTENING);
    party_stop();
    _putenv("LSSIM_PARTY_NO_MIC=");
    return fails ? 1 : 0;
}
