"""WARDRIVE searches for cells on a board where CELL WATCH was never opened.

The LTE decoder is in CELL's module, the search worker and WARDRIVE's list of bands are not. This
builds the board's own code in one program: cell_monitor.c with the fake receivers of
test_cell_monitor.c, the calls of ls_mod_stubs.c in between, and WARDRIVE's cell_keep()
(wd_feed_board.c). The loader is a fake that refuses to load while a receiver is held."""
import pathlib
import shutil
import subprocess
import tempfile
import unittest

from test_audio_reinit import ROOT, body

CELL = ROOT / 'components/lakeshark/apps/cell'
TUI = ROOT / 'components/apps/tui'
RUNNER = [str(ROOT / 'bench' / f) for f in ('harness/ls_test.c', 'harness/shim_impl.c', 'shims/freertos_shim.c',
                                            'shims/freertos_stack_hwm.c')]

DRIVE = r'''
#include "ls_mod.h"
#define CELL_FN(sym, load) ls_mod_hold_sym("cell", #sym, load)
#define DECODER(name) module_##name
%(stubs)s
#include "test_cell_monitor.c"

/* ---- the module loader */
static bool on_board, loaded;
static int loads, asked;
static unsigned generation = 1;
unsigned ls_mod_generation(void) { return generation; }
void ls_mod_used(const char *id) { (void)id; }
void *ls_mod_sym(const char *id, const char *name, bool load)
{
    if (strcmp(id, "cell")) abort();
    if (!loaded && load) {
        asked++;
        /* No receiver may be held: reading and linking the file takes a while. */
        if (rtl_uses || lr_opens || sweeps) abort();
        if (on_board) { loaded = true; loads++; generation++; }
    }
    if (!loaded) return NULL;
    if (!strcmp(name, "cell_look")) return (void *)module_cell_look;
    if (!strcmp(name, "cell_look_workspace_size")) return (void *)module_cell_look_workspace_size;
    return NULL;
}

void *ls_mod_hold_sym(const char *id, const char *name, bool load)
{
    return ls_mod_sym(id,name,load);
}
void ls_mod_drop(const char *id) { if (strcmp(id,"cell")) abort(); }

/* ---- WARDRIVE */
enum { WD_REGION_NA, WD_REGION_EU, WD_REGION_AU };
static const char *screen = "WARDRIVE";
static int ls_tui_screen_current(void) { return 0; }
static const char *ls_tui_screen_name(int i) { (void)i; return screen; }
static const char *ls_tui_radio_claimed(void) { return NULL; }
static bool ls_lap_wants_receiver(void) { return false; }
static bool on_wardrive(void) { return !strcmp(screen, "WARDRIVE"); }
static cell_status_t s_cell;
#define monitor_state state
%(wardrive)s

static void work(void) { notifications = 0; if (!setjmp(end_job)) task(NULL); }

LS_CASE(a_drive_finds_cells_with_cell_watch_never_opened)
{
    reset_job(); plateau_mode = cells_mode = true; worker = (TaskHandle_t)1;
    on_board = true; loaded = false; generation++; loads = asked = 0; memset(&C, 0, sizeof(C));
    LS_CHECK(!loaded);
    unsigned found = 0;
    for (int i = 0; i < 5; i++) {               /* the five bands of a round */
        rtl_uses = lr_opens = sweeps = tuned_count = 0;
        cell_keep(1000 + (uint32_t)i);
        LS_CHECK(C.ours && !C.waiting);
        work();
        LS_CHECK(!state.busy && !state.failed && !state.no_decoder);
        found += cell_n;
    }
    LS_EQ_INT(loads, 1);
    LS_CHECK(found >= 3);
}
LS_CASE(a_board_without_the_file_says_so_and_does_not_keep_searching)
{
    reset_job(); plateau_mode = cells_mode = true; worker = (TaskHandle_t)1;
    on_board = loaded = false; generation++; loads = asked = 0; memset(&C, 0, sizeof(C));
    rtl_uses = lr_opens = sweeps = 0;
    /* An hour of drive, looked at every 100 ms. */
    int said = 0, jobs = 0;
    for (uint32_t t = 1000; t < 3601000; t += 100) {
        cell_keep(t);
        if (state.busy) { jobs++; work(); }
        else said += !strcmp(C.busy, "needs the CELL app");
    }
    LS_CHECK(jobs >= 1 && jobs <= 61);          /* a look for the file each minute */
    LS_EQ_INT(rtl_uses, 0); LS_EQ_INT(sweeps, 0); LS_EQ_INT(loads, 0);
    LS_CHECK(said > 35000);
    /* The file arrives: the next look finds it and the drive goes on. */
    on_board = true; C.next_ms = 0;
    cell_keep(3700000); work(); cell_keep(3700100);
    LS_CHECK(loads == 1 && !state.no_decoder && !C.busy[0]);
}
'''


def between(text, start, end):
    a = text.index(start)
    return text[a:text.index(end, a)]


class WardriveCellSearch(unittest.TestCase):
    def test_drive(self):
        stubs = (TUI / 'ls_mod_stubs.c').read_text(encoding='utf-8')
        feed = (TUI / 'wardrive/wd_feed_board.c').read_text(encoding='utf-8')
        lifted = '\n'.join(['#include <string.h>', '#include "cell_look.h"',
                            body(stubs, 'size_t cell_look_workspace_size(uint32_t rate)'),
                            body(stubs, 'bool cell_look(const uint8_t *iq')])
        drive = between(feed, 'static struct {\n    bool want;', '/* Rows of cell_bands').replace('#if WD_HAS_CELL', '')
        drive += between(feed, '/* Rows of cell_bands', 'static void cell_let_go')
        drive += body(feed, 'static void cell_keep(uint32_t now)')
        fw = ROOT / 'components/lakeshark'
        with tempfile.TemporaryDirectory() as tmp:
            src = pathlib.Path(tmp) / 'drive.c'
            exe = pathlib.Path(tmp) / 'drive.exe'
            src.write_text(DRIVE % {'stubs': lifted, 'wardrive': drive}, encoding='utf-8')
            dirs = [CELL, fw / 'dsp', fw / 'radio', fw / 'board', fw / 'core', TUI, ROOT / 'components/ls_textpack/include',
                    ROOT / 'bench/tests', ROOT / 'bench/shims', ROOT / 'bench/harness', ROOT / 'components/ls_tasks/include']
            done = subprocess.run([shutil.which('gcc'), '-std=gnu11', '-g', '-DHOST_TEST',
                                   *[f'-I{d}' for d in dirs if d.is_dir()], str(src), str(CELL / 'cell_core.c'),
                                   str(fw / 'dsp/ls_sweep_core.c'), *RUNNER, '-o', str(exe), '-lm'],
                                  capture_output=True, text=True)
            self.assertEqual(done.returncode, 0, done.stderr[-3000:])
            ran = subprocess.run([str(exe)], capture_output=True, text=True, timeout=300)
            said = [l for l in (ran.stdout + ran.stderr).splitlines() if not l.startswith('CELL_')]
            self.assertEqual(ran.returncode, 0, '\n'.join(said)[-3000:])
            self.assertIn('a_drive_finds_cells_with_cell_watch_never_opened', ran.stdout + ran.stderr)


if __name__ == '__main__':
    unittest.main()
