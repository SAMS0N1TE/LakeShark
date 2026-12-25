"""Exercise production CELL callbacks and metadata with host failure fakes."""
import os
import json
import pathlib
import shutil
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
CELL = ROOT / 'components/lakeshark/apps/cell'
UI = ROOT / 'components/apps/tui/screens/ext/scr_cell.c'


def function(source, signature):
    start = source.index(signature)
    opening = source.index('{', start)
    depth = 0
    for i in range(opening, len(source)):
        depth += (source[i] == '{') - (source[i] == '}')
        if not depth:
            return source[start:i + 1]
    raise ValueError(signature)


def run(source, extra=(), check=None):
    compiler = shutil.which('gcc') or shutil.which('cc')
    if not compiler:
        raise RuntimeError('Host C compiler required')
    with tempfile.TemporaryDirectory() as tmp:
        src = pathlib.Path(tmp) / 'cell.c'
        exe = pathlib.Path(tmp) / 'cell.exe'
        src.write_text(source)
        dirs = [CELL, ROOT/'components/lakeshark/board', ROOT/'components/lakeshark/radio', ROOT/'bench/shims',
                ROOT/'components/ls_textpack/include']
        subprocess.run([compiler, '-std=gnu11', '-Wall', '-Werror', *['-I'+str(p) for p in dirs],
                        '-include', 'ls_textpack.h',
                        str(src), *map(str, extra), '-lm', '-o', str(exe)], check=True)
        done = subprocess.run([str(exe)], check=True, stdout=subprocess.PIPE, text=True)
        if check:
            check(done.stdout)


PREFIX = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <math.h>
#include "cell_iq.h"
#include "cell_monitor.h"
#include "cell_core.h"
#define EXT_RAM_BSS_ATTR
#define ls_mem_plain(p) (p)
#define portENTER_CRITICAL(x) ((void)(x))
#define portEXIT_CRITICAL(x) ((void)(x))
#ifdef _WIN32
#include <process.h>
#include <stdlib.h>
/* mingw's tmpfile() writes to C:\ and fails without admin rights */
__attribute__((unused)) static FILE *host_tmpfile(void)
{
    static unsigned n;
    char path[300];
    const char *dir = getenv("TEMP");
    snprintf(path, sizeof(path), "%s/lscell%d_%u.tmp", dir ? dir : ".", _getpid(), n++);
    return fopen(path, "w+bD");
}
#define tmpfile host_tmpfile
#endif
'''


class CellReviewTest(unittest.TestCase):
    _preview_built = False
    _preview_failed = None

    @classmethod
    def preview(cls):
        """Link bench/out/cell/lssim-cell.exe once per run from this tree's sources.

        Relinking it before each render test rewrote an exe the previous test
        had just run; on Windows a scanner can still hold it, and the 3.4.0
        gate lost one link that way with no output kept. A failure here now
        carries cell_preview.py's own output."""
        if cls._preview_built:
            return
        if cls._preview_failed:         # once is enough: eight more tries took six minutes
            raise AssertionError(cls._preview_failed)
        result = subprocess.run([shutil.which('python'), str(ROOT/'bench/tests/cell_preview.py')],
                                text=True, capture_output=True)
        if result.returncode:
            cls._preview_failed = 'cell_preview.py failed before'
            raise AssertionError('cell_preview.py exited %d\n%s' % (
                result.returncode, (result.stdout + result.stderr)[-4000:]))
        cls._preview_built = True

    def render(self, name, env_extra=(), args=()):
        """One picture and its text, with only the CELL_ switches given."""
        self.preview()
        out = ROOT/'bench/out/cell'
        env = {k: v for k, v in os.environ.items() if not k.startswith('CELL_')}
        env.update(env_extra)
        result = subprocess.run([str(out/'lssim-cell.exe'), 'cell', '-D', '-F', '2', '-f', '3', '-d',
            '-o', str(out/(name+'.bmp')), *args], env=env, text=True, capture_output=True, check=True)
        (out/(name+'.txt')).write_text(result.stdout)
        return result.stdout

    def test_list_of_cells_names_flags_and_filters(self):
        """Every cell on its own row, the ones to check first in words that state what was measured."""
        high = {'CELL_HIGH': '1', 'CELL_BOOK': 'why'}
        for name, turn in [('list-p', ()), ('list-l', ('-l',))]:
            text = self.render(name, high, (*turn, '-k', 's'))
            for part in ('ALL 14', 'NAMED 9', 'CHECK 2', 'HACKRF', 'GAIN 68 dB', '12 of 43', 'Verizon',
                         'T-Mobile', 'Area was 4118, now 4129', 'Operator 310-099 is not one we list', 'STOP'):
                self.assertIn(part, text, name)
            self.assertNotIn('fake', text.lower())
        self.assertIn('US Cellular', self.render('list-p-all', high, ('-k', 's')))
        named = self.render('list-named', high, ('-k', '2'))
        self.assertIn('US Cellular', named)
        self.assertNotIn(' PCI 52 ', named)
        check = self.render('list-check', high, ('-k', '3'))
        self.assertIn('Area was 4118, now 4129', check)
        self.assertNotIn('Verizon', check)
        rows = self.render('list-tab', high).splitlines()
        y = next(l for l in rows if 'NAMED' in l and 'CHECK' in l)
        self.assertNotIn('US Cellular', self.render('list-tab-tap', high, ('-x', '45:%d' % int(y[:4]))))

    def test_cells_stand_by_tower_and_on_the_air(self):
        """With no search running the head shows what was found; the list has one block a tower."""
        sites = {'CELL_LR': '1', 'CELL_BOOK': 'sites'}
        for name, turn in [('sites-p', ()), ('sites-l', ('-l',)), ('sites-sq', ('--corep4x',))]:
            text = self.render(name, {**sites, 'CELL_STATE': 'failed'}, turn)
            for part in ('Verizon', 'site 50505', 'B13 751.0 MHz  -88 dBm', 'Not measured: B26 B71', 'empty', 'xxx'):
                self.assertIn(part, text, name)
            self.assertNotIn('---.---', text)
        text = self.render('sites-done', {**sites, 'CELL_STATE': 'done'})
        # 140 on three carriers is one line of 139's tower, and what is hours old stands apart.
        self.assertRegex(text, r'B13 751\.0 +B5 875\.5 +B5 886\.5')
        self.assertLess(text.index(' 301 '), text.index('HEARD EARLIER'))
        self.assertLess(text.index('HEARD EARLIER'), text.index(' 322 '))
        self.assertNotIn('xxx', text)
        # A tap on a mast picks it; with a page open it turns to that cell's.
        picked = self.render('sites-tap', {**sites, 'CELL_STATE': 'done'}, ('-x', '15:16'))
        self.assertIn('B12 740.0 MHz', picked)
        half = self.render('sites-half', {'CELL_LR': '1', 'CELL_BOOK': 'rtl', 'CELL_STATE': 'half'})
        self.assertIn('not yet', half)

    def test_since_the_last_visit(self):
        """What is new, gone, louder and weaker here, visit by visit, with the tower where the bearings cross."""
        past = {'CELL_LR': '1', 'CELL_BOOK': 'sites', 'CELL_STATE': 'done', 'CELL_PAST': '4', 'CELL_BEARINGS': '3'}
        whole = self.render('since-p', past)
        self.assertRegex(whole, r'SINCE \w+ \d+  2 new  1 lost  1 up  2 down')
        self.assertRegex(whole, r'site 50505 .*2\.1 mi NE')
        for name, turn in [('diff-p', ()), ('diff-l', ('-l',))]:
            text = self.render(name, past, (*turn, '-k', '4'))
            self.assertIn('NOT HEARD NOW  1', text, name)
            self.assertIn('VISIT BY VISIT', text, name)
            # the one that is gone, four visits at its level and now not heard
            self.assertRegex(text, r'B14 763\.0 +166 +-84 +-86 +-88 +-84 +---', name)
            self.assertRegex(text, r'B5 875\.5 +140( +---){4} +-104', name)
            self.assertNotIn('*   ALL', text, name)             # one lit tab
        tall = self.render('diff-words', past, ('-k', '4'))
        for part in ('never missed', 'first time', '+11 dB', '-18 dB'):
            self.assertIn(part, tall)
        # Without an earlier visit nothing is called new, and the tab says why it is empty.
        first = {k: v for k, v in past.items() if k != 'CELL_PAST'}
        self.assertNotIn('NEW', self.render('first-p', first))
        self.assertIn('DIFF -', self.render('first-diff', first, ('-k', '4')))

    def test_square_page_turns(self):
        """On a square glass a cell's page is three sheets, by key, tab and swipe; none is cut."""
        past = {'CELL_LR': '1', 'CELL_BOOK': 'sites', 'CELL_STATE': 'done', 'CELL_PAST': '4', 'CELL_BEARINGS': '3'}
        def sheet(name, keys):
            return self.render(name, past, ('--corep4x', '-x', '@enter' + keys))
        numbers = sheet('sq-numbers', '')
        for part in ('12929282', 'BEST AT', 'BEARING', 'TOWER', 'give or take', 'MAP', 'tower'):
            self.assertIn(part, numbers)
        self.assertNotIn('CHECKED', numbers)                    # nothing to check: no key for it
        visits = sheet('sq-visits', ',@right')
        self.assertIn('VISITS HERE', visits)
        self.assertIn('SAME CHANNEL OR SITE', visits)
        self.assertIn('LEVEL OF EACH CAPTURE', sheet('sq-levels', ',@right,@right'))
        self.assertIn('LEVEL OF EACH CAPTURE', sheet('sq-round', ',@left'))
        self.assertIn('VISITS HERE', sheet('sq-swipe', ',S40:14>8:14'))

    def test_what_each_radio_reads(self):
        """The sheet says what names need, in a rate, and marks the receiver in use."""
        lr = {'CELL_LR': '1', 'CELL_BOOK': 'sites', 'CELL_STATE': 'done'}
        for name, turn in [('reads-p', ()), ('reads-l', ('-l',)), ('reads-sq', ('--corep4x',))]:
            text = self.render(name, lr, (*turn, '-k', 'i'))
            self.assertIn('WHAT EACH RADIO READS', text, name)
            self.assertRegex(text, r'CARRIER +no +no +(yes, )?at 8 MS/s', name)
            self.assertRegex(text, r'9 of 21 (cells )?named by their own message', name)

    def test_page_of_one_cell(self):
        """The page gives identity, level, times, place and what the cell shares its mast with."""
        high = {'CELL_HIGH': '1', 'CELL_BOOK': 'why'}
        for name, turn in [('page-p', ()), ('page-l', ('-l',))]:
            text = self.render(name, high, (*turn, '-x', '@down,@down,@enter'))
            for part in ('AT&T', '310-410 313-100', '4120', '17945872', 'PCI 235', 'not calibrated', '1x, last', 'BEST AT', 'BACK'):
                self.assertIn(part, text, name)
        self.assertIn('SAME CHANNEL OR SITE', self.render('page-near', high, ('-x', '@down,@down,@enter')))
        why = self.render('page-why', high, ('-x', '@enter'))
        self.assertIn('WORTH A LOOK', why)
        self.assertIn('These are measurements', why)
        self.assertIn('CHECK 1', self.render('page-checked', high, ('-x', '@enter,+k,+q')))
        self.assertIn('Verizon? it has this channel in the US', self.render('page-rtl', {'CELL_BOOK': 'rtl'}, ('-x', '@enter')))

    def test_rtl_search_says_what_it_cannot_read(self):
        """The small receiver names no operator, and the screen says so before and during a search."""
        for name, env, args in [('rtl-empty', {}, ()), ('rtl-run', {'CELL_BOOK': 'rtl', 'CELL_LTE_SCAN': 'run'}, ()),
                                ('rtl-run-l', {'CELL_BOOK': 'rtl', 'CELL_LTE_SCAN': 'run'}, ('-l',))]:
            self.assertRegex(self.render(name, env, args), '[Nn]ames: HIGH RATE', name)   # shorter while it searches
        # An empty book: the bands a search walks, in every shape, no block of colour.
        for name, turn in [('none-p', ()), ('none-l', ('-l',)), ('none-sq', ('--corep4x',))]:
            text = self.render(name, {}, turn)
            self.assertIn('Bands SEARCH will listen to', text, name)
            for band in ('B71', 'B12', 'B13', 'B5', 'B8'):
                self.assertRegex(text, band + r' +\d+-\d+ .*', name)
            self.assertRegex(text, r'B28 +758-783 +wait\b' if name == 'none-sq' else 'not searched yet', name)
        half = self.render('none-half', {'CELL_STATE': 'half'})
        self.assertIn('No cells heard', half)
        self.assertEqual(half.count('no cell heard'), 4)
        self.assertIn('not searched yet', half)
        # Under NAMED the book's own cells are counted by band, with the best level and its age.
        named = self.render('none-named', {'CELL_BOOK': 'rtl', 'CELL_STATE': 'done'}, ('-k', '2'))
        self.assertIn('No names read yet', named)
        self.assertRegex(named, r'B13 +\d+-\d+ +2 cells, best -91 dBm, ')
        self.assertIn('searched', named)
        run = self.render('rtl-run-text', {'CELL_BOOK': 'rtl', 'CELL_LTE_SCAN': 'run'})
        for part in ('NAMED 0', 'Finding cells', 'B5 2525/B26 8915', ' 140 ', '10 MHz  4 antennas'):
            self.assertIn(part, run)
        # Motion only from real data: advancing the clock changes nothing.
        moved = self.render('rtl-run-later', {'CELL_BOOK': 'rtl', 'CELL_LTE_SCAN': 'run'}, ('-A', '160', '-f', '9'))
        self.assertEqual(run.splitlines()[:-1], moved.splitlines()[:-1])
        # Overload names where the gain is.
        self.assertIn('LIST ORDER', self.render('rtl-options', {'CELL_BOOK': 'rtl'}, ('-k', 'o')))

    def test_search_on_the_lr2021(self):
        """The same screen on the board's own radio: its name, levels in dBm, the bands it adds."""
        lr = {'CELL_LR': '1', 'CELL_BOOK': 'rtl'}
        for name, turn in [('lr-run', ()), ('lr-run-l', ('-l',))]:
            run = self.render(name, {**lr, 'CELL_LTE_SCAN': 'run'}, turn)
            self.assertRegex(run, '[Nn]ames: HIGH RATE', name)
            self.assertNotIn('RTL-SDR', run, name)
        self.assertIn('by LR2021', self.render('lr-page', lr, ('-x', '@enter')))
        survey = self.render('lr-survey', {**lr, 'CELL_LTE_SCAN': 'done'}, ('-k', 'v'))
        self.assertIn('POWER dBm', survey)
        self.assertIn('LR2021 +9.6 ppm', survey)
        self.assertNotIn('dBFS', survey)
        where = self.render('lr-where', {'CELL_LR': '1'}, ('-k', 'b'))
        for text in ('All bands', '600 DL / B71', '1900 DL / B2', 'AWS DL / B4'):
            self.assertIn(text, where)
        options = self.render('lr-options', lr, ('-k', 'o'))
        self.assertEqual(options.count('RTL-SDR only'), 2)

    def test_where_to_search(self):
        """All bands, one band, and on HIGH RATE the presets and one channel."""
        rtl = self.render('where-rtl', {}, ('-k', 'b'))
        for text in ('All bands', '600 DL / B71', 'EARFCN 68586-68935', '700 DL / B14', '850 DL / B26', '700 DL / B17', 'EARFCN 2400-2649'):
            self.assertIn(text, rtl)
        self.assertNotIn('B66', rtl)               # HackRF-only bands are not offered to the RTL search
        self.assertIn('EARFCN 2400-2649', self.render('where-high', {'CELL_HIGH': '1'}, ('-k', 'b')))
        band = self.render('where-b8', {}, ('-x', '+b,@down,@down,@enter'))
        self.assertIn('B8', band)
        options = self.render('high-options', {'CELL_HIGH': '1'}, ('-k', 'o'))
        self.assertIn('SEARCH WHERE', options)
        self.assertNotIn('LORA REPORTS', options)

    def test_survey_chart_floor_b28_overload_and_gain(self):
        """A survey pass draws against its floor; B28, the clip warning and the gain show."""
        self.preview()
        out = ROOT/'bench/out/cell'
        exe = out/'lssim-cell.exe'
        def render(name, env_extra, args=()):
            env = os.environ.copy()
            for k in ('CELL_HIGH', 'CELL_LTE_HISTORY', 'CELL_LTE_SCAN', 'CELL_SURVEY', 'CELL_COMPARED',
                      'CELL_OVERLOAD', 'CELL_GAIN_TENTHS'):
                env.pop(k, None)
            env.update(env_extra)
            result = subprocess.run([str(exe), 'cell', '-F', '2', '-f', '3', '-d',
                '-o', str(out/(name+'.bmp')), *args], env=env, text=True, capture_output=True, check=True)
            (out/(name+'.txt')).write_text(result.stdout)
            return result.stdout
        pick = lambda index: ('-x', ','.join(['+v', '+b'] + ['@down']*index + ['@enter']))
        bands = render('survey-bands', {}, args=('-k', 'b'))
        for text in ['800 DL / B20 EU', '700 DL / B28 lo', 'EARFCN 9210-9459', '700 DL / B28 hi',
                     '778-803 MHz EARFCN 9410-9659']:
            self.assertIn(text, bands)
        # B28 hi, Claro's 15 MHz carrier on the receiver's floor.
        hi = render('survey-b28hi', {'CELL_SURVEY': '10'}, args=pick(10))
        self.assertIn('700 DL / B28 hi', hi)
        self.assertIn('= carrier', hi)
        self.assertRegex(hi, r'floor -6\d dBFS')
        self.assertNotIn('-110..-30', hi)
        self.assertIn('EARFCN 9576', hi)             # 794.6 MHz by the window, not B20's 6186
        self.assertNotIn('overloaded', hi)
        compared = render('survey-b28hi-compared', {'CELL_SURVEY': '10', 'CELL_COMPARED': '1'}, args=pick(10))
        self.assertIn('- baseline', compared)
        clipped = render('survey-overload', {'CELL_SURVEY': '10', 'CELL_OVERLOAD': '1'}, args=pick(10))
        self.assertIn('RTL overloaded at 786 MHz: O, lower RTL GAIN', clipped)   # where the gain is
        gain = render('survey-gain', {'CELL_SURVEY': '9', 'CELL_COMPARED': '1', 'CELL_GAIN_TENTHS': '197'}, args=pick(9))
        self.assertIn('| 19.7 dB', gain)
        self.assertNotIn('29.7 dB', render('survey-b28lo', {'CELL_SURVEY': '9'}, args=pick(9)))
        options = render('survey-options', {}, args=('-k', 'o'))
        self.assertIn('RTL GAIN', options)
        self.assertIn('29.7 dB', options)
        lower = render('survey-options-gain', {'CELL_GAIN_TENTHS': '144'}, args=('-k', 'o'))
        self.assertIn('LEARN at this', lower)

    def test_busy_receiver_offers_radios(self):
        """A pass that failed on a busy RTL says where to free it: RADIOS, by tap or x."""
        self.preview()
        out = ROOT/'bench/out/cell'
        exe = out/'lssim-cell.exe'
        def render(name, message, args=()):
            env = {k: v for k, v in os.environ.items() if not k.startswith('CELL_')}
            if message: env['CELL_MESSAGE'] = message
            result = subprocess.run([str(exe), 'cell', '-f', '4', '-d', '-o', str(out/(name+'.bmp')), *args],
                                    env=env, text=True, capture_output=True, check=True)
            return result.stdout.splitlines()
        busy = 'Sweep failed: busy; no comparison'
        rows = render('busy-p', busy)
        y = next(i for i, l in enumerate(rows) if 'RTL-SDR' in l and 'tap here or X' in l)
        row = int(rows[y][:4]); col = rows[y].index('tap here') - 4
        self.assertIn('RADIOS', render('busy-tap', busy, ('-x', '%d:%d,~2' % (col, row)))[2])
        self.assertIn('RADIOS', render('busy-x', busy, ('-k', 'x'))[2])
        self.assertTrue(any('tap here or X' in l for l in render('busy-l', 'LTE receiver: busy', ('-l',))))
        self.assertTrue(any('RADIOS: who has the RTL' in l for l in render('busy-survey', busy, ('-k', 'v'))))
        self.assertFalse(any('tap here' in l for l in render('idle', None)))
        self.assertIn('CELL WATCH', render('idle-x', None, ('-k', 'x'))[2])

    def test_full_iq_and_sweep_compile(self):
        compiler = shutil.which('gcc') or shutil.which('cc')
        with tempfile.TemporaryDirectory() as tmp:
            prelude = pathlib.Path(tmp) / 'host.h'
            prelude.write_text(r"""
#include <stdint.h>
#include <stddef.h>
#include <unistd.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <direct.h>
#define mkdir(path,mode) _mkdir(path)
#define fsync(fd) _commit(fd)
#endif
void *heap_caps_aligned_alloc(size_t alignment,size_t n,unsigned caps);
void vTaskPrioritySet(void *task,unsigned priority);
uint32_t esp_rom_crc32_le(uint32_t crc,const uint8_t *p,uint32_t n);
""")
            (pathlib.Path(tmp)/'esp_rom_crc.h').write_text('')
            dirs = [pathlib.Path(tmp), CELL, ROOT/'components/lakeshark/board',
                    ROOT/'components/lakeshark/radio', ROOT/'components/lakeshark/dsp', ROOT/'bench/shims',
                    ROOT/'components/ls_textpack/include']
            for src in [CELL/'cell_iq.c', ROOT/'components/lakeshark/dsp/ls_sweep.c']:
                subprocess.run([compiler,'-std=gnu11','-Werror=implicit-function-declaration',
                    *['-I'+str(p) for p in dirs], '-include',str(prelude),'-fsyntax-only',str(src)],check=True)

    def test_high_rate_actions_and_values(self):
        source = UI.read_text()
        funcs = '\n'.join(function(source, s) for s in [
            'static bool value_busy(', 'static bool value_changed(', 'static bool value_frequency(',
            'static ls_act_status_t start(', 'static ls_act_status_t stop('])
        run(PREFIX + r'''
typedef struct {int kind,i;float f;} ls_val_t;
typedef int ls_args_t;
typedef int ls_act_status_t;
enum {LS_VAL_BOOL,LS_VAL_INT,LS_VAL_FLOAT,LS_ACT_OK,LS_ACT_BUSY};
static bool high,opened=true,survey_view=true,search_all;
static cell_plan_t hrf_plan;
static unsigned band;
static uint32_t hrf_frequency=740000000;
static cell_iq_status_t iq;
static cell_status_t survey;
static int survey_starts,iq_starts;
static bool cell_performance_active(void){return high;}
void cell_monitor_get(cell_status_t *s){*s=survey;}
void cell_iq_get_status(cell_iq_status_t *s){*s=iq;}
bool cell_iq_auto_begin(cell_plan_t plan,unsigned b,uint32_t hz){(void)plan;(void)b;iq_starts++;iq.busy=true;iq.active_hz=hz;return true;}
static int asked;
static bool request(int cmd){asked=cmd;survey_starts++;survey.busy=true;return true;}
void cell_monitor_stop(void){survey.busy=false;}
void cell_iq_stop(void){iq.busy=false;}
''' + funcs + r'''
int main(void){
    ls_val_t out;high=true;assert(start(NULL,NULL)==LS_ACT_OK);
    assert(iq_starts==1 && !survey_starts);assert(value_busy(&out) && out.i);
    assert(value_frequency(&out) && out.f>739 && out.f<741);assert(!value_changed(&out));
    survey.busy=true;assert(stop(NULL,NULL)==LS_ACT_OK);assert(!iq.busy && !survey.busy);
    high=false;assert(start(NULL,NULL)==LS_ACT_OK && survey_starts==1 && asked==CELL_WATCH);
    assert(value_busy(&out) && out.i);stop(NULL,NULL);assert(!survey.busy);
    survey_view=false;start(NULL,NULL);assert(asked==CELL_LTE);search_all=true;start(NULL,NULL);assert(asked==CELL_LTE_ALL && survey_starts==3);
    opened=false;assert(start(NULL,NULL)==LS_ACT_BUSY && survey_starts==3);
    return 0;
}
''')

    def test_acquire_retains_unavailable_busy_and_timing_causes(self):
        source = (CELL/'cell_iq.c').read_text()
        run(PREFIX + r"""
#include <stdlib.h>
#define MALLOC_CAP_SPIRAM 1
#define MALLOC_CAP_8BIT 2
static uint8_t *capture;
static size_t captured,replay_expected;
static uint32_t frequency,rate,duration_us,crc;
static int gain_db=64;
static int cell_gain_setting(int db){return db*5;}
static uint64_t dropped;
static bool complete,replay,timing_rejected,device_loss,capture_config_valid;
static const char *capture_source;
static ls_radio_iq_health_t radio_health;
static ls_radio_iq_config_t capture_config;
static ls_radio_err_t radio_health_result,stop_result,acquire_result;
static ls_radio_err_t acquire_error,configure_error;
static int64_t now,step=100;
static int64_t esp_timer_get_time(void){now+=step;return now;}
static void status(void){}
const char *ls_radio_err_name(ls_radio_err_t e){(void)e;return "fake";}
ls_radio_err_t ls_radio_acquire(const char *owner,const ls_radio_requirements_t *r,ls_radio_session_t **s)
{(void)owner;assert(!strcmp(r->preferred_endpoint_id,LS_RADIO_ENDPOINT_HACKRF_USB));*s=(void*)1;return acquire_error;}
static void *heap_caps_aligned_alloc(size_t alignment,size_t n,unsigned caps){(void)alignment;(void)caps;return malloc(n);}
ls_radio_err_t ls_radio_iq_configure(ls_radio_session_t *s,const ls_radio_iq_config_t *c,ls_radio_iq_config_t *a)
{(void)s;*a=*c;return configure_error;}
ls_radio_err_t ls_radio_iq_start(ls_radio_session_t *s){(void)s;return LS_RADIO_OK;}
ls_radio_err_t ls_radio_iq_stop(ls_radio_session_t *s){(void)s;return LS_RADIO_OK;}
ls_radio_err_t ls_radio_iq_get_health(ls_radio_session_t *s,ls_radio_iq_health_t *h)
{(void)s;(void)h;return LS_RADIO_ERR_UNSUPPORTED;}
ls_radio_err_t ls_radio_iq_read(ls_radio_session_t *s,void *b,size_t n,uint32_t timeout,size_t *got)
{(void)s;(void)timeout;memset(b,128,n);*got=n;return LS_RADIO_OK;}
void ls_radio_release(ls_radio_session_t *s){(void)s;}
static uint64_t rtlsdr_stream_dropped(void){return 0;}
static uint32_t esp_rom_crc32_le(uint32_t v,const uint8_t *b,size_t n){(void)b;(void)n;return v;}
""" + function(source,'static void acquire(') + r"""
int main(void){
    acquire_error=LS_RADIO_ERR_UNAVAILABLE;acquire(740000000,8000000,80,true);
    assert(!complete && acquire_result==LS_RADIO_ERR_UNAVAILABLE);
    acquire_error=LS_RADIO_ERR_BUSY;acquire(740000000,8000000,80,true);
    assert(!complete && acquire_result==LS_RADIO_ERR_BUSY);
    acquire_error=LS_RADIO_OK;configure_error=LS_RADIO_ERR_IO;acquire(740000000,8000000,80,true);
    assert(!complete && acquire_result==LS_RADIO_ERR_IO);
    configure_error=LS_RADIO_OK;step=100000;acquire(740000000,8000000,80,true);
    assert(!complete && timing_rejected && acquire_result==LS_RADIO_ERR_TIMEOUT);
    free(capture);return 0;
}
""")

    def test_help_describes_power_and_separate_lte_evidence(self):
        source = (ROOT/'components/apps/tui/ls_app_docs.c').read_text()
        doc = source.split('const ls_app_doc_t ls_doc_cell = {',1)[1].split('.records',1)[0]
        self.assertIn('downlink power',doc)
        self.assertIn('separately checks MIB',doc)
        self.assertIn('claims (SIB1)',doc)
        self.assertIn('identify a simulator',doc)
        self.assertNotIn('they broadcast about themselves',doc)

    def test_recent_sd_history_keeps_latest_eight_observations(self):
        source = UI.read_text()
        run(PREFIX + r"""
typedef int ls_opt_t;
static bool mounted;
static FILE *journal;
static char names[8][80];
static unsigned count;
static bool ls_sdcard_mounted(void){return mounted;}
static FILE *open_journal(const char *path,const char *mode)
{assert(!strcmp(path,"/sdcard/cell/lte.jsonl") && !strcmp(mode,"rb"));return journal;}
#define fopen open_journal
static void history_choose(int i){(void)i;}
static void ls_picker_open(const char *title,void (*choose)(int)){(void)choose;assert(strstr(title,"PCI ONLY"));count=0;}
static void ls_picker_add(const char *title,const char *hint)
{(void)hint;assert(count<8);snprintf(names[count++],80,"%s",title);}
""" + function(source,'static void o_history(') + r"""
int main(void){
    journal=tmpfile();assert(journal);
    for(int i=0;i<10;i++)fprintf(journal,"{\"kind\":\"LTE_CELL\",\"hz\":881500000,\"pci\":%d,\"sinr_db\":4.5}\n",i);
    fputs("{\"kind\":\"LTE_COVERAGE\"}\n",journal);fflush(journal);mounted=true;
    o_history(NULL);assert(count==8 && strstr(names[0],"PCI 9") && strstr(names[7],"PCI 2"));
    mounted=false;o_history(NULL);assert(count==1 && strstr(names[0],"No saved"));
    return 0;
}
""")

    def test_reports_off_applies_without_sd(self):
        source = (CELL/'cell_report.c').read_text()
        run(PREFIX + r'''
#include <sys/stat.h>
#include <unistd.h>
#ifdef _WIN32
#include <direct.h>
#define mkdir(path,mode) _mkdir(path)
#define fsync(fd) _commit(fd)
#endif
static int lock;
static char target[17],last_text[49];
static bool queued,persist_failed;
static int64_t last_attempt;
static unsigned last_pass;
static char last_kind;
static uint32_t last_lte_hz;
static int last_lte_pci;
static bool mounted;
static int no_mkdir(const char *path){(void)path;return 0;}
static FILE *no_open(const char *path,const char *mode){(void)path;(void)mode;return NULL;}
#undef mkdir
#define mkdir(path,mode) no_mkdir(path)
#define fopen no_open
static bool valid_peer(const char *p){return strlen(p)==16;}
static bool cell_report_transport_known(const char *p){(void)p;return true;}
static void cell_report_init(void){}
static bool ls_sdcard_mounted(void){return mounted;}
''' + function(source, 'bool cell_report_target(') + r'''
int main(void){
    strcpy(target,"0123456789abcdef");queued=true;
    assert(!cell_report_target(""));assert(!target[0] && !queued && persist_failed);
    assert(!cell_report_target("fedcba9876543210"));assert(!strcmp(target,"fedcba9876543210"));
    assert(!cell_report_target("bad"));assert(!strcmp(target,"fedcba9876543210"));
    mounted=true;assert(!cell_report_target(""));assert(!target[0] && persist_failed);
    return 0;
}
''')

    def test_metadata_has_null_invalid_coordinates(self):
        source = (CELL/'cell_iq.c').read_text()
        run(PREFIX + r'''
static uint32_t crc;
static uint64_t dropped;
const char *ls_radio_err_name(ls_radio_err_t e){(void)e;return "unavailable";}
''' + function(source, 'static bool write_metadata(') + r'''
int main(void){
    cell_iq_status_t s={0};s.latitude=NAN;s.longitude=999;s.end_latitude=91;s.end_longitude=NAN;
    s.acquire_result=LS_RADIO_ERR_UNAVAILABLE;
    FILE *f=tmpfile();assert(f && write_metadata(f,&s));rewind(f);
    char text[4096];size_t n=fread(text,1,sizeof(text)-1,f);text[n]=0;fclose(f);
    assert(strstr(text,"\"latitude\":null") && strstr(text,"\"longitude\":null"));
    assert(strstr(text,"\"end_latitude\":null") && strstr(text,"\"end_longitude\":null"));
    assert(strstr(text,"\"acquire_result\":\"unavailable\""));
    s.gps_valid=true;s.latitude=28;s.longitude=-81;
    f=tmpfile();assert(write_metadata(f,&s));rewind(f);n=fread(text,1,sizeof(text)-1,f);text[n]=0;fclose(f);
    assert(strstr(text,"\"latitude\":28.0000000") && strstr(text,"\"end_latitude\":null"));
    return 0;
}
''')

    def test_metadata_carries_what_the_cell_claims_only_when_decoded(self):
        source = (CELL/'cell_iq.c').read_text()
        run(PREFIX + r'''
static uint32_t crc;
static uint64_t dropped;
const char *ls_radio_err_name(ls_radio_err_t e){(void)e;return "ok";}
''' + function(source, 'static bool write_metadata(') + r'''
int main(int argc,char **argv){
    (void)argc;(void)argv;
    cell_iq_status_t s={0};s.lte_found=s.mib_found=s.sib1_checked=true;s.lte.tdd=true;
    FILE *f=host_tmpfile();assert(f && write_metadata(f,&s));
    s.sib1_found=true;s.sib1=(lte_sib1_result_t){.sfn=242,.message_bytes=2,.message={0x68,0x0c},.info={.plmns=2,
        .plmn={{310,410,3,false},{1,7,2,true}},.tac=4120,.cell_id=17946383,.band=17,.barred=true,.tdd_config=2,.sib_mask=0x3c}};
    assert(write_metadata(f,&s));
    rewind(f);
    static char text[16384];size_t n=fread(text,1,sizeof(text)-1,f);text[n]=0;fclose(f);
    fputs(text,stdout);
    return 0;
}
''', check=self.check_sib1_lines)

    def check_sib1_lines(self, text):
        missing, found = [json.loads(line)['lte'] for line in text.splitlines()]
        self.assertFalse(missing['identity_decoded'])
        self.assertEqual(missing['duplex'], 'TDD')
        self.assertEqual({k: missing['sib1'][k] for k in ('checked', 'found', 'plmns')}, {'checked': True, 'found': False, 'plmns': []})
        self.assertIsNone(missing['sib1']['tac'])
        self.assertTrue(found['identity_decoded'])
        self.assertEqual(found['sib1']['plmns'], ['310-410', '001-07'])
        for key, value in dict(tac=4120, eci=17946383, band=17, barred=True, sfn=242, sib_mask=60, message='680c').items():
            self.assertEqual(found['sib1'][key], value, key)


if __name__ == '__main__':
    unittest.main()
