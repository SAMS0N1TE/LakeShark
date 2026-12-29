"""Exercise production CELL callbacks and metadata with host failure fakes."""
import os
import json
import pathlib
import re
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
CELL = ROOT / 'components/lakeshark/apps/cell'
UI = ROOT / 'components/apps/tui/screens/ext/scr_cell.c'


def picker_pages(render, name, env, key='b', *, opening=None, paths=None):
    """Follow actual hit boxes, including a short final page."""
    opening = opening or ('+'+key,)
    seen = {}
    expected = {}

    def visit(steps, first=0):
        script = ',~8,'.join([*opening, *steps]) + ',~8'
        page = render(name + '-' + str(len(seen)) + '-' + str(len(steps)),
                      dict(env, LSSIM_LAYOUT='1'), ('-x', script))
        frame = page.rsplit('layout-frame ', 1)[-1]
        ox, oy, cw, ch = map(int, frame.splitlines()[0].split(','))
        entries = re.findall(r'(?m)^layout-entry (\d+)\t[^\t]*\t(.*)$', frame)
        expected.update(entries)
        _, total, visible, pages, depth, _, position, start = re.search(r'layout-menu (.*)', frame)[1].split()
        total, visible, pages, depth, position, start = map(int, (total, visible, pages, depth, position, start))
        assert pages <= 3 and depth <= 3, frame
        assert start == first and 0 < visible <= total - start, frame
        boxes = [json.loads(line[11:])['box'] for line in frame.splitlines()
                 if line.startswith('layout-key {"kind":"sheet"')]
        hits = re.findall(r'layout-hit (\d+)\nlayout-route (\w+)', frame)
        assert len(hits) == len(boxes) == visible, frame
        for (index, route), (x, y, w, h) in zip(hits, boxes):
            tap = f'{(x+w//2-ox)//cw}:{(y+h//2-oy)//ch}'
            if route == 'group':
                visit([*steps, tap])
            else:
                assert index not in seen, (index, frame)
                seen[index] = expected[index]
                if paths is not None:
                    paths[expected[index].split('\t', 1)[0]] = [*opening, *steps, tap]
        if position + 1 < pages:
            assert len(steps)<5, steps
            visit([*steps, '@pgdn'], start + visible)
        else:
            assert start + visible == total, frame

    visit([])
    assert seen==expected and seen, (name, expected.keys()-seen.keys())
    return '\n'.join(seen.values())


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
        result = subprocess.run([sys.executable, str(ROOT/'bench/tests/cell_preview.py')],
                                text=True, capture_output=True)
        if result.returncode:
            cls._preview_failed = 'cell_preview.py failed before'
            raise AssertionError('cell_preview.py exited %d\n%s' % (
                result.returncode, (result.stdout + result.stderr)[-4000:]))
        cls._preview_built = True

    def render(self, name, env_extra=(), args=(), daylight=True):
        """One picture and its text, with only the CELL_ switches given."""
        self.preview()
        out = ROOT/os.environ.get('LS_CELL_OUT', 'bench/out/cell')
        env = {k: v for k, v in os.environ.items() if not k.startswith('CELL_')}
        env.update(env_extra)
        result = subprocess.run([str(out/'lssim-cell.exe'), 'cell', *(['-D'] if daylight else []), '-F', '2', '-f', '3', '-d',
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

    def test_landscape_chart_survives_drag(self):
        high = {'CELL_HIGH': '1', 'CELL_BOOK': 'why'}
        for name, turn in [('wide', ('-l',)), ('tft', ('--tft', '-l'))]:
            text = self.render('chart-' + name, high, (*turn, '--no-tabs', '-x', '+s,S16:19>16:9'))
            self.assertIn('FOUND SO FAR', text, name)
            self.assertRegex(text, r'B71 +B12 +B13 +B14 +B5 +B2\b', name)
            self.assertIn('ALL 14', text, name)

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
        picked = self.render('sites-tap', {**sites, 'CELL_STATE': 'done'}, ('-x', '10:16'))
        self.assertIn('B12 740.0 MHz', picked)
        half = self.render('sites-half', {'CELL_LR': '1', 'CELL_BOOK': 'rtl', 'CELL_STATE': 'half'})
        self.assertRegex(half, r'\bnot yet\b')

    def test_empty_bands_share_a_strip(self):
        """Width goes to bands with cells. The others are names at the right, by state, and one grows once a cell is heard."""
        us = {'CELL_LR': '1', 'CELL_BOOK': 'sites', 'CELL_REGION': '1'}
        def pieces(text):
            """The labels under the ground, and the row of MHz below them."""
            rows = text.splitlines()
            y = next(i for i, l in enumerate(rows) if re.search(r'\b617\b', l))
            return rows[y-1], rows[y]
        for name, turn in [('p', ()), ('l', ('-l',)), ('sq', ('--corep4x',))]:
            done = self.render('strip-done-'+name, {**us, 'CELL_STATE': 'done'}, turn)
            words, mhz = pieces(done)
            self.assertEqual(words.count('empty'), 1, name)
            self.assertNotRegex(done, r'not yet|\bwait\b', name)
            for band in ('B12', 'B13', 'B14'):              # a tower each, not one piece for the three
                self.assertIn(band, words, name)
            for low in ('2110', '2350', '2496'):
                self.assertNotIn(low, mhz, name)
            for band in ('B66', 'B30', 'B41'):
                self.assertRegex(done, r'\b'+band+r'\b', name)
                self.assertNotIn(band, words, name)
            half = self.render('strip-half-'+name, {**us, 'CELL_STATE': 'half'}, turn)
            self.assertRegex(pieces(half)[0], r'(not yet|wait)', name)
            one = self.render('strip-one-'+name, {**us, 'CELL_STATE': 'done', 'CELL_MORE': '1'}, turn)
            self.assertRegex(pieces(one)[0], r'B4\b', name)  # heard: it has a place of its own, named as the list names it
            self.assertIn('2110', pieces(one)[1], name)
            self.assertIn('empty', pieces(one)[0], name)
            every = self.render('strip-every-'+name, {**us, 'CELL_STATE': 'done', 'CELL_MORE': '6'}, turn)
            self.assertNotIn('empty', every, name)
            for low in ('2110', '2350', '2496'):
                self.assertIn(low, pieces(every)[1], name)

    def test_automatic_names_and_marked_level_alignment(self):
        fixture = {'CELL_BOOK': 'followup'}
        for shape, flags in [('portrait', ()), ('wide', ('-l',)), ('square', ('--corep4x',))]:
            for receiver in ('rtl', 'c6'):
                reading = self.render(f'names-{receiver}-{shape}', {**fixture, 'CELL_NAMES': receiver}, flags, daylight=False)
                self.assertIn('READING NAME 2 of 5', reading)
                self.assertIn('STOP', reading)
                self.assertNotRegex(reading, r'[Nn]ames: HIGH RATE')
                self.assertNotIn('TOO WEAK FOR A NAME', reading)
                self.assertRegex(reading, r'(?s)\b47\s+B4\s+2123\.7\b.*HEARD EARLIER\s+1'
                                          r'.*901-98.*\b73\s+B4\s+2135\.8\b')
            done = self.render(f'names-weak-{shape}', {**fixture, 'CELL_NAMES': 'weak'}, flags, daylight=False)
            self.assertIn('TOO WEAK FOR A NAME (-1.6 dB)', done)
            self.assertIn('NAMED 2', done)
            rows = done.splitlines()
            marked = next(i for i, row in enumerate(rows) if re.search(r'\b47\s+B\d+\s+2123\.7\b', row))
            col = rows[marked].index('2123.7')
            level = re.search(r'\[[^\]]*\]\s+-69\b', rows[marked + 1])
            self.assertIsNotNone(level)
            self.assertLess(level.start(), col)
            self.assertGreater(level.end(), col + len('2123.7'))
        stopped = self.render('names-rtl-stop', {**fixture, 'CELL_NAMES': 'rtl'}, ('-k', 's'), daylight=False)
        self.assertNotIn('READING NAME', stopped)
        self.assertIn('SEARCH', stopped)
        self.assertIn('NAMED 2', stopped)
        self.assertIn('HEARD EARLIER', stopped)

    def test_rtl_name_targets_are_ranked_and_gated_on_measured_margin(self):
        source = (CELL/'cell_rtl_names.inc').read_text()
        declarations = source[source.index('#define RTL_NAME_MAX'):source.index('static void rtl_names_offer')]
        run(r'''
#include <assert.h>
#include <math.h>
#include <string.h>
#include "cell_look.h"
#include "cell_monitor.h"
static int applied_ppm;
static unsigned weak, shortfall;
static void scan_progress(unsigned phase,unsigned tune,unsigned tunes,uint32_t hz){
    assert(phase==CELL_PH_NAME_WEAK && !tunes && !hz);
    weak++;shortfall=tune;
}
''' + declarations + function(source, 'static void rtl_names_offer(') + r'''
int main(void){
    cell_look_t look={.count=1};
    cell_seen_t *row=&look.cell[0];
    row->mib.n_rb=25;row->sinr_db=1;row->level_dbfs=-49;
    rtl_collect=true;
    rtl_names_offer(2123700000u,&look);
    assert(!rtl_target_count);
    row->mib_sure=true;row->sinr_db=-3.6f;
    rtl_names_offer(2123700000u,&look);
    assert(!rtl_target_count && weak==1 && shortfall==16);
    row->sinr_db=1;
    for(int i=1;i<=7;i++){
        row->pci=i;row->level_dbfs=-60+i;
        rtl_names_offer(2123700000u,&look);
    }
    assert(rtl_target_count==5 && rtl_targets[0].pci==7 && rtl_targets[4].pci==3);
    row->pci=4;row->level_dbfs=-40;
    rtl_names_offer(2123700000u,&look);
    assert(rtl_target_count==5 && rtl_targets[0].pci==4 && rtl_targets[1].pci==7);
    assert(rtl_targets[4].pci==3);
    row->tdd=true;row->pci=30;row->sinr_db=NAN;
    rtl_names_offer(2123700000u,&look);
    assert(weak==1 && rtl_target_count==5 && isnan(rtl_targets[1].sinr));
    return 0;
}
''')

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
        """The radio sheet lists each receiver's naming capabilities and counts decoded names."""
        lr = {'CELL_LR': '1', 'CELL_BOOK': 'sites', 'CELL_STATE': 'done'}
        for name, turn in [('reads-p', ()), ('reads-l', ('-l',)), ('reads-sq', ('--corep4x',))]:
            text = self.render(name, lr, (*turn, '-k', 'i'))
            self.assertIn('WHAT EACH RADIO READS', text, name)
            self.assertRegex(text, r'LR2021 +RTL-SDR +HACKRF', name)
            self.assertRegex(text, r'CARRIER +no +if strong +(yes, )?at 8 MS/s', name)
            self.assertRegex(text, r'AREA, CELL +no +if strong +(yes, )?at 8 MS/s', name)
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
        rtl = {'CELL_BOOK': 'rtl', 'CELL_REGION': '1'}
        unnamed = self.render('page-rtl', rtl, ('-x', '@enter'))
        self.assertRegex(unnamed, r'NETWORK\s+SIB1 not read')
        guess = self.render('page-rtl-guess', rtl, ('-x', '@down,@down,@down,@enter'))
        self.assertIn('PCI 266', guess)
        self.assertRegex(guess, r'NETWORK\s+AT&T likely by frequency')
        self.assertNotRegex(guess, r'\|\s+(AREA|CELL)\s+\d')

    def test_rtl_search_shows_discovery_before_automatic_names(self):
        """RTL discovery shows confirmed cells before a separate automatic name pass."""
        for name, env, args in [('rtl-empty', {}, ()), ('rtl-run', {'CELL_BOOK': 'rtl', 'CELL_LTE_SCAN': 'run'}, ()),
                                ('rtl-run-l', {'CELL_BOOK': 'rtl', 'CELL_LTE_SCAN': 'run'}, ('-l',))]:
            text = self.render(name, env, args)
            self.assertIn('RTL-SDR', text, name)
            self.assertNotRegex(text, r'[Nn]ames: HIGH RATE', name)
            if env:
                self.assertIn('Finding cells', text, name)
                self.assertIn('STOP', text, name)
        # An empty book: the bands a search walks, in every shape, no block of colour.
        for name, turn in [('none-p', ()), ('none-l', ('-l',)), ('none-sq', ('--corep4x',))]:
            text = self.render(name, {}, turn)
            self.assertIn('Bands SEARCH will listen to', text, name)
            for band in ('B71', 'B12', 'B13', 'B26', 'B8'):
                self.assertRegex(text, band + r' +\d+-\d+ .*', name)
            # What lies whole inside a wider band is searched with it, and named there.
            self.assertRegex(text, r'B26 +859-894 .*\bB5\b' if name != 'none-sq' else r'B26 +859-894 +wait +\+B5\b', name)
            self.assertRegex(text, r'B28 +758-783 +wait\b' if name == 'none-sq' else 'not searched yet', name)
        half = self.render('none-half', {'CELL_STATE': 'half'})
        self.assertIn('No cells heard', half)
        self.assertEqual(half.count('no cell heard'), 4)
        self.assertIn('not searched yet', half)
        # Under NAMED the book's own cells are counted by band, with the best level and its age.
        named = self.render('none-named', {'CELL_BOOK': 'rtl', 'CELL_STATE': 'done', 'CELL_REGION': '1'}, ('-k', '2'))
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
        self.assertIn('LIST ORDER', picker_pages(self.render, 'rtl-options', {'CELL_BOOK': 'rtl'}, 'o'))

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
        where = picker_pages(self.render, 'lr-where', {'CELL_LR': '1'})
        for text in ('All bands', '600 DL / B71', '1900 DL / B25', 'AWS DL / B66', 'MHz CH 38650-39649'):
            self.assertIn(text, where)
        options = picker_pages(self.render, 'lr-options', lr, 'o')
        self.assertEqual(options.count('RTL-SDR only'), 2)

    def test_where_to_search(self):
        """All bands, one band, and on HIGH RATE the presets and one channel."""
        paths = {}
        rtl = picker_pages(self.render, 'where-rtl', {}, paths=paths)
        for text in ('All bands', '600 DL / B71', 'EARFCN 68586-68935', '700 DL / B14', '850 DL / B26', '700 DL / B17', 'EARFCN 2400-2649'):
            self.assertIn(text, rtl)
        self.assertNotIn('B66', rtl)               # HackRF-only bands are not offered to the RTL search
        self.assertIn('EARFCN 8690-9039', picker_pages(self.render, 'where-high', {'CELL_HIGH': '1'}))
        band = self.render('where-b8', {}, ('-x', ',~8,'.join(paths['900 DL / B8'])))
        self.assertRegex(band, r'\| +cells +\|+ +900 +\|+ +power +\|')
        options = picker_pages(self.render, 'high-options', {'CELL_HIGH': '1'}, 'o')
        self.assertIn('SEARCH WHERE', options)
        self.assertNotIn('LORA REPORTS', options)

    def test_a_region_gives_its_own_bands(self):
        """REGION decides which bands are offered; the report leaves the place out until told otherwise."""
        for number, there, away in [('1', ('B71', 'B13'), ('B20', 'B28')), ('4', ('B20', 'B8'), ('B71', 'B13')),
                                    ('3', ('B28', 'B5'), ('B71', 'B20'))]:
            text = picker_pages(self.render, 'region-'+number, {'CELL_REGION': number})
            for band in there:
                self.assertRegex(text, r'\b'+band+r'\b', number)
            for band in away:
                self.assertNotRegex(text, r'\b'+band+r'\b', number)
        for name, env in [('region-options', {}), ('region-options-high', {'CELL_HIGH': '1'})]:
            options = self.render(name, {'CELL_REGION': '4', **env}, ('-k', 'o'))
            for part in ('REGION', 'europe'):
                self.assertIn(part, options, name)
            rest = picker_pages(self.render, name+'-pages', {'CELL_REGION': '4', **env}, 'o')
            for part in ('SURVEY REPORT', 'PLACE IN REPORT', 'LEFT OUT'):
                self.assertIn(part, rest, name)

    def test_survey_chart_floor_b28_overload_and_gain(self):
        """A survey pass draws against its floor; B28, the clip warning and the gain show."""
        def render(name, env_extra, args=()):
            return self.render(name, env_extra, args, daylight=False)

        paths = {}
        # The picker opens on the tuned band, so start on its first page.
        bands = picker_pages(render, 'survey-bands', {}, opening=('+v', '+b', '@pgup'), paths=paths)
        def pick(label):
            return '-x', ',~8,'.join(paths[label])
        for text in ['800 DL / B20 EU', '700 DL / B28 lo', 'EARFCN 9210-9459', '700 DL / B28 hi',
                     '778-803 MHz EARFCN 9410-9659']:
            self.assertIn(text, bands)
        # A synthetic 15 MHz carrier on the receiver's floor.
        hi = render('survey-b28hi', {'CELL_SURVEY': '10'}, args=pick('700 DL / B28 hi'))
        self.assertIn('700 DL / B28 hi', hi)
        self.assertIn('= carrier', hi)
        self.assertRegex(hi, r'floor -6\d dBFS')
        self.assertNotIn('-110..-30', hi)
        self.assertIn('EARFCN 9576', hi)             # 794.6 MHz by the window, not B20's 6186
        self.assertNotIn('overloaded', hi)
        compared = render('survey-b28hi-compared', {'CELL_SURVEY': '10', 'CELL_COMPARED': '1'}, args=pick('700 DL / B28 hi'))
        self.assertIn('- baseline', compared)
        clipped = render('survey-overload', {'CELL_SURVEY': '10', 'CELL_OVERLOAD': '1'}, args=pick('700 DL / B28 hi'))
        self.assertIn('RTL overloaded at 786 MHz: O, lower RTL GAIN', clipped)   # where the gain is
        gain = render('survey-gain', {'CELL_SURVEY': '9', 'CELL_COMPARED': '1', 'CELL_GAIN_TENTHS': '197'}, args=pick('700 DL / B28 lo'))
        self.assertIn('| 19.7 dB', gain)
        self.assertNotIn('29.7 dB', render('survey-b28lo', {'CELL_SURVEY': '9'}, args=pick('700 DL / B28 lo')))
        options = picker_pages(render, 'survey-options', {}, 'o')
        self.assertIn('RTL GAIN', options)
        self.assertIn('29.7 dB', options)
        lower = picker_pages(render, 'survey-options-gain', {'CELL_GAIN_TENTHS': '144'}, 'o')
        self.assertIn('LEARN at this', lower)

    def test_busy_receiver_offers_radios(self):
        """A pass that failed on a busy RTL says where to free it: RADIOS, by tap or x."""
        self.preview()
        out = ROOT/os.environ.get('LS_CELL_OUT', 'bench/out/cell')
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
        survey = render('busy-survey', busy, ('-k', 'v'))
        self.assertTrue(any('RADIOS' in name and 'who has the RTL' in value
                            for name, value in zip(survey, survey[1:])))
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
            'bool ls_cell_value_busy(', 'bool ls_cell_value_changed(', 'bool ls_cell_value_frequency(',
            'ls_act_status_t ls_cell_action_start(', 'ls_act_status_t ls_cell_action_stop('])
        run(PREFIX + r'''
typedef struct {int kind,i;float f;} ls_val_t;
typedef int ls_args_t;
typedef int ls_act_status_t;
enum {LS_VAL_BOOL,LS_VAL_INT,LS_VAL_FLOAT,LS_ACT_OK,LS_ACT_BUSY};
static bool high,opened=true,survey_view=true,search_all,closing;
static cell_plan_t hrf_plan;
static unsigned band;
static uint32_t hrf_frequency=740000000;
static cell_iq_status_t iq;
static cell_status_t survey;
static int survey_starts,iq_starts;
static bool cell_performance_active(void){return high;}
bool cell_monitor_receiver_closing(void){return closing;}
void cell_monitor_get(cell_status_t *s){*s=survey;}
void cell_iq_get_status(cell_iq_status_t *s){*s=iq;}
bool cell_iq_auto_begin(cell_plan_t plan,unsigned b,uint32_t hz){(void)plan;(void)b;iq_starts++;iq.busy=true;iq.active_hz=hz;return true;}
static int asked;
static bool request(int cmd){asked=cmd;survey_starts++;survey.busy=true;return true;}
void cell_monitor_stop(void){survey.busy=false;}
void cell_iq_stop(void){iq.busy=false;}
''' + funcs + r'''
int main(void){
    ls_val_t out;
    high=true;
    assert(ls_cell_action_start(NULL,NULL)==LS_ACT_OK);
    assert(iq_starts==1 && !survey_starts);
    assert(ls_cell_value_busy(&out) && out.i);
    assert(ls_cell_value_frequency(&out) && out.f>739 && out.f<741);
    assert(!ls_cell_value_changed(&out));
    survey.busy=true;
    assert(ls_cell_action_stop(NULL,NULL)==LS_ACT_OK);
    assert(!iq.busy && !survey.busy);
    high=false;
    assert(ls_cell_action_start(NULL,NULL)==LS_ACT_OK && survey_starts==1 && asked==CELL_WATCH);
    assert(ls_cell_value_busy(&out) && out.i);
    assert(ls_cell_action_stop(NULL,NULL)==LS_ACT_OK && !survey.busy);
    survey_view=false;
    assert(ls_cell_action_start(NULL,NULL)==LS_ACT_OK && asked==CELL_LTE);
    search_all=true;
    assert(ls_cell_action_start(NULL,NULL)==LS_ACT_OK && asked==CELL_LTE_ALL && survey_starts==3);
    closing=true;
    assert(ls_cell_action_start(NULL,NULL)==LS_ACT_BUSY && survey_starts==3);
    closing=false;
    opened=false;
    assert(ls_cell_action_start(NULL,NULL)==LS_ACT_BUSY && survey_starts==3);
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
static bool stopping(void *unused){(void)unused;return false;}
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
