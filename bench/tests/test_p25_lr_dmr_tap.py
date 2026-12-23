"""The LR2021 P25 block feeds the DMR watcher what the SDR loop feeds it."""
import pathlib
import shutil
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]


def block(source, start_text, end_text):
    start = source.index(start_text)
    return source[start:source.index(end_text, start) + len(end_text)]


def function(source, signature):
    start = source.index(signature)
    opening = source.index('{', start)
    depth = 0
    for pos in range(opening, len(source)):
        depth += (source[pos] == '{') - (source[pos] == '}')
        if not depth:
            return source[start:pos + 1]
    raise ValueError(signature)


HARNESS = r'''
#include <assert.h>
#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
typedef enum { DEMOD_C4FM, DEMOD_CQPSK } demod_mode_t;
typedef struct { int unused; } p25_lr_frontend_t;
typedef struct { int unused; } p25_lr_direct_t;
typedef struct { int released; } lr2021_iq_queue;
typedef struct { uint32_t generation; uint64_t first_pair; const uint8_t *data; size_t bytes; } lr2021_iq_block;
#define DSD_SAMPLE_RING_SIZE 4096
#define LS_RADIO_OK 0
#define portENTER_CRITICAL(l) (void)(l)
#define portEXIT_CRITICAL(l) (void)(l)
#define ESP_LOGW(tag, ...) (void)(tag)
static struct {
    float iq_level; uint64_t iq_bytes_total, iq_bytes_sec, audio_samples_sec;
    int ring_fill; unsigned lr_iq_good, lr_iq_sample_rate, lr_fe_permille, lr_dsp_permille;
    volatile bool lr_dmr_listen;
} P25;
static float p25_rx_power;
static struct { demod_mode_t mode; bool phase2; } s_dsp;
static struct { int write_idx, read_idx; int16_t buf[DSD_SAMPLE_RING_SIZE]; } s_ring;
static bool dsd_ring_push(void *r, int16_t v)
{ (void)r; s_ring.buf[s_ring.write_idx] = v; s_ring.write_idx = (s_ring.write_idx + 1) % DSD_SAMPLE_RING_SIZE; return true; }
static struct { unsigned p25_tsbk_wacn, p25_tsbk_sysid, nac; } s_dsd_state;
static struct { uint32_t ring_drops; } s_acquisition_status;
static int s_acquisition_lock, s_radio_control;
static uint32_t s_radio_freq_hz;
static bool phase2_takes_it, direct_now;
static int demod_gives, dmr_calls, dmr_count, old_blocks, direct_blocks, phase2_asked, demod_48k;
static int nxdn_calls, nxdn_count;
static const int16_t *nxdn_from;
static const int16_t *dmr_from;
static int64_t esp_timer_get_time(void) { static int64_t t; return t += 100; }
static void p25_lr_record_feed(const lr2021_iq_block *b) { (void)b; }
static void p25_lr_take_feed(const lr2021_iq_block *b) { (void)b; }
static size_t p25_lr_frontend_process(p25_lr_frontend_t *f, const uint8_t *d, size_t n, float *iq, size_t cap)
{ (void)f; (void)d; (void)cap; old_blocks++; for (size_t i = 0; i < n / 2; i++) iq[i] = 0.25f; return n / 4; }
/* The direct front end: 48 kHz out, and the level with it. */
static size_t p25_lr_direct_process(p25_lr_direct_t *f, const uint8_t *d, size_t n, float *iq, size_t cap, float *peak)
{ (void)f; (void)d; (void)cap; direct_blocks++; for (size_t i = 0; i < n / 5; i++) iq[i] = 0.5f; *peak = 0.5f; return n / 10; }
static void lr2021_iq_queue_release(lr2021_iq_queue *q) { q->released++; }
static bool p25_lr_front_pick(void *f) { (void)f; return direct_now; }
static bool p25_p2_rx_float(void *dsp, const float *iq, int pairs, uint32_t hz, unsigned w, unsigned s, uint16_t nac)
{ (void)dsp; (void)iq; (void)pairs; (void)hz; (void)w; (void)s; (void)nac; phase2_asked++; return phase2_takes_it; }
static int dsp_process_float_iq(void *dsp, const float *iq, int pairs, int16_t *audio, int cap)
{ (void)dsp; (void)iq; (void)pairs; (void)cap; for (int i = 0; i < demod_gives; i++) audio[i] = (int16_t)(i + 1); return demod_gives; }
static int dsp_process_48k_iq(void *dsp, const float *iq, int pairs, int16_t *audio, int cap)
{ (void)dsp; (void)iq; (void)pairs; (void)cap; demod_48k++; for (int i = 0; i < demod_gives; i++) audio[i] = (int16_t)(i + 1); return demod_gives; }
static void dmr_watch_samples(const int16_t *samples, int count) { dmr_calls++; dmr_count = count; dmr_from = samples; }
static void nxdn_samples(const int16_t *samples, int count) { nxdn_calls++; nxdn_count = count; nxdn_from = samples; }
/* dmr_app picks the slot and ages a call out; it has to run on blocks that
   feed the watcher nothing too, or a recording outlives the page. */
static int app_ticks;
static void dmr_app_tick(void) { app_ticks++; }
static int dsd_ring_available(void *r) { (void)r; return 0; }
static void ls_iq_control_set_streaming(void *c, bool on, int why) { (void)c; (void)on; (void)why; }
'''

MAIN = r'''
static bool one(p25_lr_feed_t *f, lr2021_iq_queue *q)
{
    static uint8_t data[2560];
    const lr2021_iq_block b = {.generation = 7, .first_pair = f->expected, .data = data, .bytes = sizeof(data)};
    dmr_calls = 0; dmr_count = 0; dmr_from = 0;
    nxdn_calls = 0; nxdn_count = 0; nxdn_from = 0; app_ticks = 0;
    const bool ok = p25_lr_block(f, q, &b, 7);
    assert(nxdn_calls == dmr_calls && nxdn_count == dmr_count && nxdn_from == dmr_from);
    assert(app_ticks == 1);
    return ok;
}
int main(void)
{
    static float iq[2 * 640];
    static int16_t audio[1024];
    p25_lr_frontend_t fe = {0};
    lr2021_iq_queue q = {0};
    p25_lr_feed_t f = {.frontend = &fe, .iq = iq, .audio = audio};

    /* Not while the DMR page is closed: the watcher costs CPU this path lacks. */
    s_dsp.mode = DEMOD_C4FM; demod_gives = 240;
    assert(one(&f, &q) && !dmr_calls);
    assert(s_ring.write_idx == 240);
    s_ring.write_idx = 0;

    /* Page open, Phase I C4FM: every discriminator sample of the block, once. */
    P25.lr_dmr_listen = true;
    assert(one(&f, &q));
    assert(dmr_calls == 1 && dmr_count == 240 && dmr_from == audio);
    assert(s_ring.write_idx == 240 && s_ring.buf[239] == 240);

    /* A block that demodulates to nothing feeds nothing. */
    demod_gives = 0;
    assert(one(&f, &q) && !dmr_calls);

    /* Phase II plays its own voice: the demodulator is not run, DMR hears nothing. */
    demod_gives = 240; phase2_takes_it = true;
    assert(one(&f, &q) && !dmr_calls);
    phase2_takes_it = false; s_dsp.phase2 = true;
    assert(one(&f, &q) && !dmr_calls);
    s_dsp.phase2 = false;

    /* CQPSK output is not a 4FSK discriminator. */
    s_dsp.mode = DEMOD_CQPSK;
    assert(one(&f, &q) && !dmr_calls);

    /* The direct front end (C4FM's default): its 48 kHz goes to the 48 kHz
       demodulator entry, Phase II is not asked, the level is the one it
       reports, and DMR hears the same discriminator samples. */
    s_dsp.mode = DEMOD_C4FM; direct_now = true;
    old_blocks = direct_blocks = phase2_asked = demod_48k = 0;
    s_ring.write_idx = 0; P25.iq_level = 0;
    assert(one(&f, &q));
    assert(direct_blocks == 1 && !old_blocks && demod_48k == 1 && !phase2_asked);
    assert(dmr_calls == 1 && dmr_count == 240 && dmr_from == audio);
    assert(s_ring.write_idx == 240 && s_ring.buf[239] == 240);
    assert(fabsf(P25.iq_level - 0.4f * 0.5f) < 1e-6f && p25_rx_power == P25.iq_level);
    /* Back on the 240 kHz front end: the meter is scanned from its output. */
    direct_now = false; P25.iq_level = 0;
    assert(one(&f, &q));
    assert(direct_blocks == 1 && old_blocks == 1 && demod_48k == 1 && phase2_asked == 1);
    assert(fabsf(P25.iq_level - 0.4f * 0.25f) < 1e-6f);

    /* A gap ends the run before anything is fed. */
    s_dsp.mode = DEMOD_C4FM; f.expected += 5;
    static uint8_t data[2560];
    const lr2021_iq_block late = {.generation = 7, .first_pair = 0, .data = data, .bytes = sizeof(data)};
    dmr_calls = 0; app_ticks = 0;
    assert(!p25_lr_block(&f, &q, &late, 7) && f.why == 1 && !dmr_calls && !app_ticks);
    return 0;
}
'''


class LrDmrTapTest(unittest.TestCase):
    def test_lr_block_feeds_dmr_in_c4fm_only(self):
        compiler = shutil.which('gcc') or shutil.which('cc')
        if not compiler:
            raise RuntimeError('Host C compiler required')
        source = (ROOT/'components/lakeshark/apps/p25/p25_lr_iq_run.inc').read_text()
        production = (block(source, 'typedef struct {\n    p25_lr_frontend_t *frontend;', '} p25_lr_feed_t;') + '\n' +
                      function(source, 'static bool p25_lr_block('))
        with tempfile.TemporaryDirectory() as directory:
            work = pathlib.Path(directory)
            src, exe = work/'tap.c', work/'tap.exe'
            src.write_text(HARNESS + production + MAIN)
            subprocess.run([compiler, '-std=c11', '-Wall', '-Werror', str(src), '-o', str(exe), '-lm'], check=True)
            subprocess.run([str(exe)], check=True)


if __name__ == '__main__':
    unittest.main()
