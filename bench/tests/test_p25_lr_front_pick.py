"""Which LR2021 front end P25 runs a block on, and what a change of it restarts."""
import pathlib
import shutil
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]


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
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#define LS_COLD
#define memory_order_release memory_order_seq_cst
typedef enum { DEMOD_C4FM, DEMOD_CQPSK } demod_mode_t;
typedef struct { bool filtered; float taps[65]; int resets; } p25_lr_frontend_t;
typedef struct { unsigned taps; bool filtered; int resets, designs; } p25_lr_direct_t;
typedef struct { p25_lr_frontend_t *frontend; p25_lr_direct_t *direct; bool direct_now; } p25_lr_feed_t;
static struct {
    unsigned channel_generation; bool dsd_nac_valid, demod_invert;
    volatile bool lr_fe_old; bool lr_fe_direct;
} P25;
static struct { demod_mode_t mode; bool phase2; float fir_coeffs[31]; int inits; } s_dsp;
static int s_ring, flushes, p2_stops;
static atomic_uint s_decode_tune_generation;
static bool p2_on, design_fails;
static bool p25_p2_enabled(void) { return p2_on; }
static void p25_p2_stop(void) { p2_stops++; }
static void dsd_ring_flush(int *ring) { (void)ring; flushes++; }
static void dsp_init(void *d) { (void)d; s_dsp.inits++; s_dsp.phase2 = false; s_dsp.mode = DEMOD_CQPSK; }
static void dsp_set_mode(void *d, demod_mode_t mode) { (void)d; s_dsp.mode = mode; }
static void dsp_set_gain(void *d, float gain) { (void)d; (void)gain; }
static float p25_demod_output_gain(demod_mode_t mode, bool inverted) { (void)mode; return inverted ? 9000 : -9000; }
static void p25_lr_frontend_reset(p25_lr_frontend_t *f) { f->resets++; }
static void p25_lr_direct_reset(p25_lr_direct_t *d) { if (d) d->resets++; }
static bool p25_lr_direct_design(p25_lr_direct_t *d, const p25_lr_frontend_t *f, const float *lpf)
{
    (void)lpf; d->designs++;
    if (design_fails) { d->taps = 0; return false; }
    d->taps = f->filtered ? 82 : 18; d->filtered = f->filtered; d->resets++;
    return true;
}
'''

MAIN = r'''
static p25_lr_frontend_t fe;
static p25_lr_direct_t direct;
static p25_lr_feed_t f = {.frontend = &fe, .direct = &direct};
/* What one call of the pick did beyond choosing. */
static int was_flushes, was_gen, was_inits, was_fe, was_direct, was_stops;
static bool pick(void)
{
    was_flushes = flushes; was_gen = (int)atomic_load(&s_decode_tune_generation); was_inits = s_dsp.inits;
    was_fe = fe.resets; was_direct = direct.resets; was_stops = p2_stops;
    return p25_lr_front_pick(&f);
}
#define DID(fl, in, fr, dr, st) (flushes - was_flushes == (fl) && \
    (int)atomic_load(&s_decode_tune_generation) - was_gen == (fl) && s_dsp.inits - was_inits == (in) && \
    fe.resets - was_fe == (fr) && direct.resets - was_direct == (dr) && p2_stops - was_stops == (st))
int main(void)
{
    /* A stream starts: the weights are built once for its kind, the direct
       front end is clean, and C4FM is on it without a restart. */
    p25_lr_front_begin(&f);
    assert(direct.designs == 1 && direct.taps == 18 && f.direct_now && P25.lr_fe_direct);
    assert(pick() && DID(0, 0, 0, 0, 0));
    p25_lr_front_begin(&f);                     /* a retune: same kind, no second design */
    assert(direct.designs == 1 && pick() && DID(0, 0, 0, 0, 0));
    fe.filtered = true; p25_lr_front_begin(&f); /* narrow to wide: the other kind */
    assert(direct.designs == 2 && direct.taps == 82);

    /* Phase II switches on: the 240 kHz front end takes over from nothing
       (reset), the demodulator too, the decoder restarts. Phase II sets its
       own demodulator up after that (p25_p2_rx_float). */
    p2_on = true;
    assert(!pick() && DID(1, 1, 1, 0, 0) && !P25.lr_fe_direct && !P25.dsd_nac_valid);
    assert(s_dsp.mode == DEMOD_C4FM && !s_dsp.phase2);
    assert(!pick() && DID(0, 0, 0, 0, 0));      /* and then nothing, block after block */
    s_dsp.phase2 = true; s_dsp.mode = DEMOD_CQPSK;

    /* Phase II off: its decoder stops, C4FM starts clean on the direct one. */
    p2_on = false;
    assert(pick() && DID(1, 1, 0, 1, 1) && P25.lr_fe_direct);
    assert(s_dsp.mode == DEMOD_C4FM && !s_dsp.phase2);
    assert(pick() && DID(0, 0, 0, 0, 0));

    /* `p25 lr fe old`, and back: each is one restart on a clean front end. */
    P25.lr_fe_old = true;
    assert(!pick() && DID(1, 1, 1, 0, 0) && !P25.lr_fe_direct);
    assert(!pick() && DID(0, 0, 0, 0, 0));
    /* On the old front end Phase II comes and goes as it always did: the
       240 kHz stream runs on through both, so no front end is reset. */
    p2_on = true;
    assert(!pick() && DID(1, 0, 0, 0, 0));
    s_dsp.phase2 = true; s_dsp.mode = DEMOD_CQPSK;
    p2_on = false;
    assert(!pick() && DID(1, 1, 0, 0, 1) && s_dsp.mode == DEMOD_C4FM);
    P25.lr_fe_old = false;
    assert(pick() && DID(1, 1, 0, 1, 0) && P25.lr_fe_direct);

    /* No memory for the direct one, or no weights: the old front end, quietly. */
    f.direct = 0; p25_lr_front_begin(&f);
    assert(!f.direct_now && !pick() && DID(0, 0, 0, 0, 0));
    f.direct = &direct; direct.taps = 0; design_fails = true; p25_lr_front_begin(&f);
    assert(!f.direct_now && !pick() && DID(0, 0, 0, 0, 0));
    return 0;
}
'''


class LrFrontPickTest(unittest.TestCase):
    def test_front_end_choice_and_restarts(self):
        compiler = shutil.which('gcc') or shutil.which('cc')
        if not compiler:
            raise RuntimeError('Host C compiler required')
        source = (ROOT/'components/lakeshark/apps/p25/p25_lr_iq_run.inc').read_text()
        # s_lr_p2_was sits between the functions in the source: declared here.
        production = 'static bool s_lr_p2_was;\n' + '\n'.join(function(source, signature) for signature in (
            'static void p25_lr_c4fm_begin(',
            'static LS_COLD void p25_lr_front_begin(',
            'static LS_COLD void p25_lr_front_change(',
            'static bool p25_lr_front_pick('))
        with tempfile.TemporaryDirectory() as directory:
            work = pathlib.Path(directory)
            src, exe = work/'pick.c', work/'pick.exe'
            src.write_text(HARNESS + production + MAIN)
            subprocess.run([compiler, '-std=c11', '-Wall', '-Werror', str(src), '-o', str(exe)], check=True)
            subprocess.run([str(exe)], check=True)


if __name__ == '__main__':
    unittest.main()
