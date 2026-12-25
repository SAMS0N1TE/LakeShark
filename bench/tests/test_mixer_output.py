"""The App SDK's mixer as the board runs it, over a stand-in for the speaker's queue: on time after late passes, and nothing lost unsaid."""
import unittest

from test_audio_reinit import ROOT, body, run_c

HARNESS = r'''
#define LAP_DEVICE 1
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdatomic.h>
#define CHECK(x) do {if(!(x)){fprintf(stderr,"line %d: %s\n",__LINE__,#x);return 1;}}while(0)
#define EXT_RAM_BSS_ATTR
#define MIX_N 2048u
#define LS_LAP_CONTEXTS 2
static atomic_bool ls_lap_av_actives[LS_LAP_CONTEXTS];
typedef struct { int16_t pcm[MIX_N]; unsigned head, tail; uint32_t consumed, dropped; int volume, duck; bool enabled; } mix_channel;
static mix_channel p4_mix_slots[LS_LAP_CONTEXTS][3];
static uint32_t mixed_at; static bool mixing;
static unsigned queue, sent, most_queued, starts, waited; static bool muted, busy;
static bool audio_is_muted(void) { return muted; }
static bool audio_out_live_active(void) { return false; }
static uint32_t audio_out_ring_avail(void) { return queue * 2; }
static bool audio_out_app_cues_available(void) { return true; }
static void audio_out_play_now(void) { starts++; }
static bool audio_write_cue_wait(const int16_t *p, int n, int timeout)
{
    (void)p; waited += timeout != 0;
    if (busy || (queue + (unsigned)n) > 16000) return false;
    queue += (unsigned)n; sent += (unsigned)n; if (queue > most_queued) most_queued = queue;
    return true;
}
static uint32_t the_time; static uint32_t ls_lap_av_now(void) { return the_time; }
static atomic_uint sounded_ms;
@BODY@
int main(void)
{
    static const unsigned MS[] = { 20, 40, 80, 100 };
    ls_lap_av_actives[1] = true;
    mix_channel *m = &p4_mix_slots[1][1]; m->volume = m->duck = 100;
    uint32_t now = 0;
    for (int k = 0; k < 4; k++) {
        const uint32_t start = now += 1000;        /* a second of quiet before */
        unsigned given = 0, was = m->consumed; queue = sent = most_queued = 0;
        mix_pass(now); CHECK(!sent);
        uint32_t began = 0;
        while (m->consumed - was < 80000) {
            while (given < 80000 && m->head - m->tail < MIX_N) { m->pcm[m->head++ % MIX_N] = 1000; given++; }
            now += MS[k]; queue = queue > MS[k] * 16 ? queue - MS[k] * 16 : 0;
            CHECK(mix_pass(now)); if (!began) began = now;
            CHECK(now - start < 7000);
        }
        CHECK(now - began >= 5000 - MS[k] && now - began <= 5000 + MS[k]);
        CHECK(sent >= 80000 && most_queued <= MIX_N);              /* the queue does not pile up */
        CHECK(!m->dropped);
    }
    CHECK(starts && !waited);
    /* somebody else has the queue: said, not lost in silence */
    for (int i = 0; i < 1600; i++) m->pcm[m->head++ % MIX_N] = 1;
    mix_pass(now += 20); busy = true; mix_pass(now += 20); busy = false; mix_pass(now += 20);
    CHECK(m->dropped == 320);
    muted = true; mix_pass(now += 20); CHECK(m->dropped == 640);
    /* a stall of a second plays what a channel can hold and goes on; two passes in one millisecond play nothing twice */
    muted = false; const uint32_t c = m->consumed; mix_pass(now += 1000); CHECK(m->consumed - c == 320 && !mix_pass(now));
    /* the screen keeps its pace for a second after the last sound, in the dark as well */
    the_time = now; CHECK(ls_lap_sound_playing()); the_time = now + 999; CHECK(ls_lap_sound_playing());
    the_time = now + 1001; mix_pass(the_time); CHECK(!ls_lap_sound_playing());
    return 0;
}
'''


class MixerOutputTest(unittest.TestCase):
    def test_on_time_and_counted(self):
        lap = (ROOT / 'components/apps/tui/ls_lap_sound.c').read_text(encoding='utf-8')
        run_c(HARNESS.replace('@BODY@', body(lap, 'bool ls_lap_sound_playing(void)') + '\n' + body(lap, 'static bool mix_pass(uint32_t now)')))


if __name__ == '__main__':
    unittest.main()
