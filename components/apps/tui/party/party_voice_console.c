/* In every image: joining, leaving and a WAV sent as a talk are what a
   user can do on the screen too, and two boards are tested with them. */
#include "party_voice.h"
#include "party_io.h"
#include "esp_attr.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>

static uint32_t le32(const uint8_t *b)
{
    return b[0] | (unsigned)b[1]<<8 | (unsigned)b[2]<<16 | (uint32_t)b[3]<<24;
}
static unsigned le16(const uint8_t *b) { return b[0] | (unsigned)b[1]<<8; }

static int sample(const uint8_t *p, int bits, int format)
{
    if (format == 3) {
        float v;
        memcpy(&v, p, 4);
        return !isfinite(v) ? 0 : v >= 1 ? 32767 : v <= -1 ? -32768 : (int)(v * 32768);
    }
    return bits == 8 ? ((int)p[0] - 128) * 256 : (int16_t)le16(p + bits / 8 - 2);
}

/* Convert on the console task before taking the channel. The input rate
   sets the two low-pass sections once, outside the sample loop. The loop is
   single precision: the P4 has no double FPU, and in double a 7.5 s WAV
   took 19 s to convert on the LR (11-28). */
static int16_t *read_clip(FILE *f, unsigned *length)
{
    uint8_t h[16];
    if (fread(h, 1, 12, f) != 12 || memcmp(h,"RIFF",4) || memcmp(h+8,"WAVE",4)) return NULL;
    unsigned rate = 0, channels = 0, bits = 0, format = 0, align = 0;
    uint32_t bytes;
    for (;;) {
        if (fread(h, 1, 8, f) != 8) return NULL;
        bytes = le32(h + 4);
        if (!memcmp(h, "data", 4)) break;
        if (bytes > INT_MAX - 1) return NULL;
        if (!memcmp(h, "fmt ", 4)) {
            if (bytes < 16 || fread(h, 1, 16, f) != 16) return NULL;
            format = le16(h); channels = le16(h+2); rate = le32(h+4);
            align = le16(h+12); bits = le16(h+14);
            bytes -= 16;
        }
        if (fseek(f, bytes + (bytes & 1), SEEK_CUR)) return NULL;
    }
    if (!rate || rate > 384000 || (channels != 1 && channels != 2) ||
        (format != 1 && !(format == 3 && bits == 32)) ||
        (bits != 8 && bits != 16 && bits != 24 && bits != 32) ||
        align != channels * bits / 8 || bytes < align) return NULL;
    uint32_t frames = bytes / align;
    if (frames > 30 * rate) frames = 30 * rate;
    unsigned cap = ((uint64_t)frames * 8000 + rate - 1) / rate;
    int16_t *out = party_io_alloc(cap * sizeof(*out));
    if (!out) return NULL;
    const float k = rate > 8000 ? (float)tan(3.14159265358979 * 3500 / rate) : 0;
    float a[2], b[2], c[2], z1[2] = {0}, z2[2] = {0};
    for (int j = 0; j < 2; j++) {
        const float q = j ? 1.30656296f : 0.54119610f;
        const float norm = 1 / (1 + k/q + k*k);
        a[j] = k*k*norm; b[j] = 2*(k*k-1)*norm; c[j] = (1-k/q+k*k)*norm;
    }
    unsigned phase = 0, count = 0;
    float previous = 0;
    EXT_RAM_BSS_ATTR static uint8_t input[4096];   /* console task: one send at a time */
    while (frames) {
        unsigned n = sizeof(input) / align;
        if (n > frames) n = frames;
        if (fread(input, align, n, f) != n) { free(out); return NULL; }
        for (unsigned i = 0; i < n; i++) {
            const uint8_t *p = input + i * align;
            float x = (float)sample(p, bits, format);
            if (channels == 2) x = (x + (float)sample(p + bits/8, bits, format)) * 0.5f;
            if (rate > 8000) for (int j = 0; j < 2; j++) {
                const float y = a[j]*x + z1[j];
                z1[j] = 2*a[j]*x - b[j]*y + z2[j];
                z2[j] = a[j]*x - c[j]*y;
                x = y;
            }
            phase += 8000;
            while (phase >= rate) {
                phase -= rate;
                const float y = x + (previous - x) * (float)phase / 8000.0f;
                out[count++] = y < -32768 ? -32768 : y > 32767 ? 32767 : (int)y;
            }
            previous = x;
        }
        frames -= n;
    }
    *length = count;
    if (!count) { free(out); return NULL; }
    return out;
}

int party_console_command(int argc, char **argv)
{
    if (argc == 3 && !strcmp(argv[1],"join")) {
        if (!party_init() || party_running()) { puts("party: leave the current party first"); return 1; }
        party_prof_t profile;
        party_prof_defaults(&profile);
        if (strlen(argv[2]) >= sizeof(profile.code)) return 1;
        snprintf(profile.code, sizeof(profile.code), "%s", argv[2]);
        if (!party_start_profile(&profile)) { puts("party: could not join"); return 1; }
        puts("party: joined");
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1],"leave")) { party_stop(); return 0; }
    if ((argc == 2 && !strcmp(argv[1],"status")) ||
        (argc == 3 && !strcmp(argv[1],"voice") && !strcmp(argv[2],"stats"))) {
        party_voice_stats_t s;
        party_voice_stats(&s);
        static const char *const states[] = {"idle","talking","listening","busy","unavailable"};
        party_io_lock();
        const party_t *p = party_state();
        bool joined = p && p->running;
        unsigned member = p ? p->me : 0;
        const char *via = !p || !p->link_up ? "-" : p->link.bulk_via == PARTY_VIA_FLRC ?
                          "FLRC" : p->link.bulk_via == PARTY_VIA_GFSK ? "GFSK" : "LoRa";
        party_io_unlock();
        printf("party %s member=%u bulk=%s ", joined ? "joined" : "off", member, via);
        printf("voice=%s %s talker=%u sent=%lu received=%lu lost=%lu late=%lu tx_dropped=%lu "
               "air_ms=%lu latency_ms=%u left_s=%u\n", states[s.state], s.why ? s.why : "",
               s.talker, (unsigned long)s.sent, (unsigned long)s.received, (unsigned long)s.lost,
               (unsigned long)s.late, (unsigned long)s.tx_dropped, (unsigned long)s.voice_air_ms,
               s.latency_ms, s.seconds_left);
        return 0;
    }
    if (argc == 4 && !strcmp(argv[1],"voice") && !strcmp(argv[2],"send")) {
        FILE *f = fopen(argv[3], "rb");
        unsigned n = 0;
        int16_t *clip = f ? read_clip(f, &n) : NULL;
        if (f) fclose(f);
        if (!clip) { puts("party: cannot read PCM WAV"); return 1; }
        if (party_voice_clip(clip,n) != PARTY_VOICE_TALKING) {
            party_voice_stats_t s;
            party_voice_stats(&s);
            puts(s.why ? s.why : "channel busy");
            free(clip);
            return 1;
        }
        printf("party: sending %u samples\n", n);
        return 0;
    }
    /* FILES from the console: the bench checks a transfer on the fast link
       between two boards without tapping through the FILES page. */
    if (argc == 4 && !strcmp(argv[1],"file") && !strcmp(argv[2],"send")) {
        char why[32] = "";
        if (!party_send_file(argv[3], why, sizeof(why))) { printf("party: not sent: %s\n", why[0] ? why : "?"); return 1; }
        puts("party: offering");
        return 0;
    }
    if (argc == 3 && !strcmp(argv[1],"file") && !strcmp(argv[2],"stats")) {
        static const char *const st[] = {"none","offer","send","wait","done","fail"};
        party_io_lock();
        const party_t *p = party_state();
        if (p) {
            const party_xfer_view_t *x = &p->tx;
            printf("out: %s %s %lu B chunks %u sent %u acked %u receivers %u done %u %lu ms %s\n",
                   st[x->state < 6 ? x->state : 0], x->name, (unsigned long)x->size, x->nchunks, x->sent, x->acked,
                   x->receivers, x->done, (unsigned long)(x->end_ms > x->start_ms ? x->end_ms - x->start_ms : 0), x->why);
            for (int i = 0; i < p->nrxf; i++)
                printf("in: %s from %s %lu/%lu B %s\n", p->rxf[i].name, p->rxf[i].from,
                       (unsigned long)p->rxf[i].got_bytes, (unsigned long)p->rxf[i].size,
                       st[p->rxf[i].state < 6 ? p->rxf[i].state : 0]);
        }
        party_io_unlock();
        return 0;
    }
    puts("party join CODE | leave | status | voice send WAV | voice stats | file send PATH | file stats");
    return 1;
}

#ifdef ESP_PLATFORM
#include "esp_console.h"
/* Where PARTY is linked into the firmware (the Nano's static build) the
   command registers from here; a module build registers it from
   ls_mod_stubs.c, which only knows PARTY as a module. */
void party_console_register(void)
{
    static const esp_console_cmd_t c = {
        .command = "party",
        .help = "PARTY: join CODE | leave | status | voice send WAV | voice stats | file send PATH | file stats",
        .func = &party_console_command,
    };
    esp_console_cmd_register(&c);
}
#endif
