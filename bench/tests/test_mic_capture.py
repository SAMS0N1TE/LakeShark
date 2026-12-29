"""The App SDK's microphone worker over the board's own read path and a copy of the I2S driver's queue.

A pass that comes too late loses sound in the driver; every lost sample has to turn up in status.dropped.
"""
import unittest

from test_audio_reinit import ROOT, body, run_c

HARNESS = r'''
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <stdatomic.h>
#define CHECK(x) do {if(!(x)){fprintf(stderr,"line %d: %s\n",__LINE__,#x);return 1;}}while(0)
#define IRAM_ATTR
#define EXT_RAM_BSS_ATTR
#define MIC_N 4096u
#define MIC_BLOCK 512u
#define MIC_BLOCKS 4
typedef int esp_err_t;
enum { ESP_OK, ESP_FAIL, ESP_ERR_INVALID_ARG, ESP_ERR_INVALID_STATE, ESP_ERR_NOT_SUPPORTED, ESP_ERR_TIMEOUT };
enum { LAP_IO_EIO = -5, LAP_OPERATION_READY = 1, LAP_OPERATION_DONE = 2 };
typedef void *i2s_chan_handle_t;
typedef struct { size_t size; } i2s_event_data_t;
/* i2s_common.c: six buffers of 256 stereo frames, a queue of five, the oldest pushed out by the next one. */
enum { FRAMES = 256, QUEUE = 5 };
static int16_t buffers[QUEUE + 1][2 * FRAMES], *queue[QUEUE], *current; static int queued, filling, filled; static size_t at = FRAMES * 4;
static uint32_t heard; static int waits;                     /* frames the microphone has made */
static bool on_rx_lost(i2s_chan_handle_t h, i2s_event_data_t *ev, void *ctx);
static void air(int frames)
{
    for (; frames--; heard++) {
        buffers[filling][2 * filled] = (int16_t)(heard & 0x7fff); buffers[filling][2 * filled + 1] = -1;
        if (++filled < FRAMES) continue;
        if (queued == QUEUE) { i2s_event_data_t ev = { FRAMES * 4 }; memmove(queue, queue + 1, (QUEUE - 1) * sizeof(queue[0])); queued--; on_rx_lost(0, &ev, 0); }
        queue[queued++] = buffers[filling]; filling = (filling + 1) % (QUEUE + 1); filled = 0;
    }
}
static esp_err_t i2s_channel_read(i2s_chan_handle_t h, void *dest, size_t size, size_t *got, uint32_t timeout)
{
    (void)h; *got = 0; if (timeout) waits++;
    while (size) {
        if (at == FRAMES * 4 || !current || QUEUE - queued <= 1) {
            if (!queued) return ESP_ERR_TIMEOUT;
            current = queue[0]; memmove(queue, queue + 1, (QUEUE - 1) * sizeof(queue[0])); queued--; at = 0;
        }
        size_t n = FRAMES * 4 - at; if (n > size) n = size;
        memcpy((char *)dest + *got, (char *)current + at, n); size -= n; at += n; *got += n;
    }
    return ESP_OK;
}
static void *s_dev = (void *)1, *s_rx = (void *)1; static int s_rx_lock; static int64_t s_last_read_us;
static bool data_lock(int *l) { (void)l; return true; }
static void data_unlock(int l) { (void)l; }
static bool ls_audio_hw_parked(void) { return false; }
static esp_err_t ls_audio_hw_park(bool p) { (void)p; return ESP_OK; }
static int64_t esp_timer_get_time(void) { return 0; }
static volatile uint32_t s_rx_lost;
static struct { struct { int error, state; uint32_t dropped, transferred; } status; bool acquired, voice; int level; int16_t pcm[MIC_N]; unsigned head, tail; uint32_t total, lost, last; } p4_mic;
static struct { int id; struct { int state; uint32_t dropped; } status; } p4_streams[2];
static void mic_fail(void) { p4_mic.status.error = LAP_IO_EIO; p4_mic.status.state = LAP_OPERATION_DONE; p4_mic.acquired = false; }
static void ls_mic_level_run(int *m, int16_t *pcm, size_t n, int ch) { (void)m; (void)pcm; (void)n; (void)ch; }
static void mic_record(const int16_t *pcm, unsigned n) { (void)pcm; (void)n; }
@BODIES@
static uint32_t now;
/* Passes of so many ms, an app that empties its queue each time: everything is there or counted, in order. */
static int run(int ms, int passes, uint32_t *took, uint32_t *lost)
{
    memset(&p4_mic, 0, sizeof(p4_mic)); p4_mic.acquired = true; p4_mic.last = now; mic_begin();
    const uint32_t start = heard - (uint32_t)filled; uint32_t want = start & 0x7fff, holes = 0; *took = 0;
    for (int i = 0; i < passes; i++) {
        air(ms * 16); now += (uint32_t)ms; mic_pass(now);
        for (; p4_mic.tail != p4_mic.head; p4_mic.tail++, ++*took) {
            const uint32_t v = (uint32_t)p4_mic.pcm[p4_mic.tail % MIC_N];
            if (v != want) holes += (v - want) & 0x7fff;
            want = (v + 1) & 0x7fff;
        }
    }
    *lost = p4_mic.status.dropped;
    CHECK(!p4_mic.status.error && holes == *lost);
    CHECK(*took + *lost + (uint32_t)filled == heard - start);
    return 0;
}
int main(void)
{
    uint32_t took, lost;
    air(50000);                                     /* nobody listened for three seconds: not the app's loss */
    CHECK(!run(20, 200, &took, &lost) && !lost);
    CHECK(!run(40, 200, &took, &lost) && !lost);
    CHECK(!run(64, 200, &took, &lost) && !lost);
    CHECK(!run(100, 200, &took, &lost)); CHECK(lost > 200 * 300 && lost < 200 * 340);      /* 100 ms came, 80 were kept */
    CHECK(!run(400, 20, &took, &lost)); CHECK(took >= 20 * 1280 - 256 && lost > 0);
    CHECK(waits == 0);                              /* the worker never sleeps in the driver */
    /* a microphone that stops is said so after a second, as before */
    p4_mic.last = now; mic_pass(now + 900); mic_pass(now + 900); CHECK(!p4_mic.status.error);
    mic_pass(now + 2000); CHECK(p4_mic.status.error == LAP_IO_EIO && !p4_mic.acquired);
    return 0;
}
'''


class MicCaptureTest(unittest.TestCase):
    def test_every_lost_sample_is_counted(self):
        hw = (ROOT / 'components/lakeshark/board/ls_audio_hw.c').read_text(encoding='utf-8')
        lap = (ROOT / 'components/apps/tui/ls_lap_sound.c').read_text(encoding='utf-8')
        bodies = [body(hw, start) for start in ('static IRAM_ATTR bool on_rx_lost(', 'uint32_t ls_audio_hw_read_lost(void)', 'static esp_err_t hw_read_waiting(',
                                                'static esp_err_t read_with(', 'esp_err_t ls_audio_hw_read_waiting(')]
        bodies += [body(lap, start) for start in ('static int mic_take(', 'static unsigned mic_lost(', 'static void mic_begin(', 'static void mic_pass(')]
        self.assertIn('.on_recv_q_ovf = on_rx_lost', hw)
        run_c(HARNESS.replace('@BODIES@', '\n'.join(bodies)))


if __name__ == '__main__':
    unittest.main()
