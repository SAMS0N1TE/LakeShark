"""FM VFO touch/keyboard journeys on AMOLED and cutout TFT in both orientations."""
from pathlib import Path
import re
import subprocess
import sys
from PIL import Image

sim = Path(sys.argv[1]).resolve()
out = sim.parent / 'fm-ui'
out.mkdir(exist_ok=True)

tft = True

def render(name, wide, *args):
    result = subprocess.run([str(sim), 'fm', *(['--tft'] if tft else []), *(['-l'] if wide else []),
        '-f', '2', '-d', '-o', str(out / (name + '.bmp')), *args],
        capture_output=True, text=True, check=True)
    (out / (name + '.txt')).write_text(result.stdout, encoding='utf-8')
    Image.open(out / (name + '.bmp')).save(out / (name + '.png'))
    cells = {}
    for line in result.stdout.splitlines():
        if line[:4].strip().isdigit():
            cells[int(line[:4])] = line[4:]
    return result.stdout, cells

def card(cells, label):
    """Upright a level is a framed card: its name and value on the first row,
    under them a key at each end and the bar between, all as tall."""
    row = re.compile(r'\| ' + re.escape(label) + r' .*?(\[[^]]+\]) \|')
    y, m = next((y, m) for y, line in cells.items() for m in [row.search(line)] if m)
    keys = list(re.finditer('=+', cells[y + 1]))
    assert len(keys) == 2, (label, cells[y + 1])
    bottom = next(yy for yy in range(y + 2, y + 8) if cells[yy][keys[0].start():keys[0].end()] == keys[0].group())
    bar = [i for i in range(keys[0].end(), keys[1].start()) if cells[y + 1][i] != ' ']
    value = re.compile(r'\[[^]]+\]').match(cells[y], m.start(1))
    return y, y, value, y + 1, bottom, keys[0], keys[1], bar[0], bar[-1]

STEPS = {'VOLUME': ('70%', '80%'), 'GAIN dB': ('25.4', '29.7'), 'SQUELCH': ('11% OPEN', '13% OPEN')}

def shared_slider(cells, suffix):
    """Sideways a level is a key with its name and value, and the picked one
    has the long slider and the - and + beside the keys."""
    ly = next(y for y, line in cells.items() if all(label in line for label in STEPS))
    edge = [(r.start(), r.end()) for r in re.finditer(r'={6,}', cells[ly - 1])]
    end = next(y for y in range(ly + 1, ly + 7) if cells[y][edge[0][0]:edge[0][1]] == '=' * (edge[0][1] - edge[0][0]))
    minus = next((a, b) for a, b in edge if cells[ly + 1][a:b].strip(' .:*') == '-')
    plus = next((a, b) for a, b in edge if cells[ly + 1][a:b].strip(' .:*') == '+')
    assert plus[0] - minus[1] >= 40, (suffix, minus, plus)     # long enough for a finger
    for n, label in enumerate(STEPS):
        x = cells[ly].index(label)
        a, b = next(k for k in edge if k[0] <= x < k[1])
        assert end - ly >= 2 and b - a >= 12, (suffix, label)
        value = lambda grid: grid[ly + 1][a:b].strip(' .:*')
        pick = f'{(a + b) // 2}:{ly + 1}'
        before = pick + ',' if n else ''                        # VOLUME is picked on opening
        for cx in (a + 1, b - 2):
            for cy in range(ly, end):
                exact, _ = render('exact-' + str(n) + '-' + suffix, True, '-x', f'{before}{cx}:{cy}')
                assert 'CANCEL' in exact and 'OK' in exact, (suffix, label, cx, cy)
        if n:
            _, picked = render('pick-' + str(n) + '-' + suffix, True, '-x', pick)
            assert value(picked) == value(cells), (suffix, label)        # picking changes nothing
        ends = []
        for cx in (minus[1] + 2, plus[0] - 3):
            for cy in range(ly, end):
                slid, grid = render('slide-' + str(n) + '-' + suffix, True, '-x', f'{before}{cx}:{cy}')
                assert 'CANCEL' not in slid, (suffix, label, cx, cy)
            ends.append(value(grid))
        assert ends[0] != ends[1], (suffix, label, ends)
        for (ka, kb), want in zip((minus, plus), STEPS[label]):
            stepped, grid = render('step-' + str(n) + '-' + suffix, True, '-x', f'{before}{(ka + kb) // 2}:{ly + 1}')
            assert 'CANCEL' not in stepped and value(grid) == want, (suffix, label, want, value(grid))

for tft in (False, True):
    for wide in (False, True):
        suffix = ('tft-' if tft else 'amoled-') + ('landscape' if wide else 'portrait')
        text, cells = render('vfo-' + suffix, wide)
        title = next(y for y, line in cells.items() if 'TUNE  STEP' in line)
        # Landscape TUNE keeps a third of the width with MODE and FILTER on its
        # right (cf94c4c67): five-cell keys, which still fit the step.
        tune_end = cells[title].find(' MODE ') if wide else -1
        if tune_end < 0:
            tune_end = len(cells[title + 1])
        min_key = 5 if wide else 8
        runs = [r for r in re.finditer('={%d,}' % min_key, cells[title + 1]) if r.end() <= tune_end]
        assert len(runs) == 5
        assert '12.5k' in cells[title + (2 if wide else 3)][runs[0].start():runs[0].end()]
        keys = []
        for run in runs:
            assert run.end() - run.start() >= min_key
            assert cells[title + (3 if wide else 5)][run.start():run.end()] == run.group()
            # Portrait has three painted interior rows, all of them tappable.
            if not wide:
                for dy in (2,3,4):
                    assert '.' in cells[title + dy][run.start():run.end()]
            keys.append(f'{(run.start() + run.end()) // 2}:{title + (2 if wide else 3)}')
        assert '12.5k' in cells[title + (2 if wide else 3)]
        if not wide:
            assert 'STEP' in cells[title + 2]
            # Lower controls are filled tap keys too, two rows or more tall.
            for label in ('VOLUME', 'SQUELCH'):
                _, _, _, top, bottom, down, up, _, _ = card(cells, label)
                for r in (down, up):
                    assert cells[bottom][r.start():r.end()] == r.group(), (suffix, label)
                    assert all('.' in cells[yy][r.start():r.end()] or ':' in cells[yy][r.start():r.end()]
                               for yy in range(top + 1, bottom)), (suffix, label)
        assert '100%' in text  # the meter's value must clear the camera hole
        # Derive targets from HEAD paint: bracketed title value and bar left of -/+.
        if wide:
            shared_slider(cells, suffix)
        gain_card = any("GAIN dB" in line for line in cells.values())
        levels = ('VOLUME', 'SQUELCH', 'GAIN dB') if gain_card else ('VOLUME', 'SQUELCH')
        for label in () if wide else levels:
            y, vy, value, top, bottom, down, up, left, right = card(cells, label)
            vx = value.start()
            # Every title character opens exact entry.
            for cx, cy in [(cx, vy) for cx in range(vx, vx + len(value.group()))]:
                exact, _ = render('exact-' + label.split()[0] + f'-{cx}-{cy}-' + suffix,
                                  wide, '-x', f'{cx}:{cy}')
                assert 'CANCEL' in exact and 'OK' in exact, (suffix, label, cx, cy)
            # The bar is a slider: its ends never open the editor, and its
            # right end sets a different value than its left end.
            ends = {}
            for cx in (left, right):
                for cy in (top, bottom):
                    slid, slid_cells = render('slide-' + label.split()[0] + f'-{cx}-{cy}-' + suffix,
                                              wide, '-x', f'{cx}:{cy}')
                    assert 'CANCEL' not in slid, (suffix, label, cx, cy)
                    ends[cx] = slid_cells[vy][vx:vx + 8]
            assert ends[left] != ends[right], (suffix, label, ends)
            expected = STEPS[label]
            for direction, key in enumerate((down, up)):
                stepped, stepped_cells = render('step-' + str(direction) + '-' + label.split()[0] + '-' + suffix,
                                    wide, '-x', f'{key.start()}:{top}')
                assert 'CANCEL' not in stepped
                assert '[' + expected[direction] + ']' in stepped_cells[vy][vx:vx + len(value.group())]
        if not wide and gain_card:
            # Without the top tabs, the third level fits on the page.
            y, _, value, *_ = card(cells, 'GAIN dB')
            assert value.group() == '[28.0]'
            gain, _ = render('gain-options-' + suffix, wide, '-k', 'o')
            assert 'OPTIONS' in gain and 'GAIN' in gain and '28.0' in gain, (suffix, gain)
        elif not wide:
            # Two levels a fingertip apart fill the page: the gain is a key
            # with its value, and opens the list it is set in.
            y, x = next((y, line.index('GAIN 28.0')) for y, line in cells.items() if 'GAIN 28.0' in line)
            gain, _ = render('gain-' + suffix, wide, '-x', f'{x + 3}:{y}')
            assert 'OPTIONS' in gain and 'GAIN' in gain and '28.0' in gain, (suffix, gain)
        entry, _ = render('entry-ten-' + suffix, wide, '-k', 't155.000000')
        assert '155.000000' in entry
        # NFM's own / list (7de419f6e): 1M belongs to WFM's list now.
        for presses, label in enumerate(('25k','100k','5k','6.25k','10k','12.5k'), 1):
            cycle, _ = render('cycle-' + str(presses) + '-' + suffix, wide, '-k', '/' * presses)
            assert 'STEP ' + label in cycle
        changed, _ = render('step-size-' + suffix, wide, '-x', keys[0])
        assert 'STEP 25k' in changed
        stepped, _ = render('manual-up-' + suffix, wide, '-x', keys[3])
        assert '162.5625' in stepped
        for idx, direction in ((1, '<'), (4, '>')):
            seek, _ = render('seek-' + str(idx) + '-' + suffix, wide, '-x', keys[idx])
            assert 'SCAN  ' in seek and 'NEXT' in seek and 'SKIP' in seek
            stop, _ = render('cancel-' + str(idx) + '-' + suffix, wide,
                             '-x', keys[idx] + ',' + keys[4])
            assert 'SCAN  ' not in stop and 'TUNE  STEP' in stop
        keyboard, _ = render('keyboard-step-' + suffix, wide, '-k', '/', '-x', '@right')
        assert 'STEP 25k' in keyboard and '162.5750' in keyboard
        seek, _ = render('keyboard-seek-' + suffix, wide, '-k', '.')
        assert 'SCAN  ' in seek and 'NEXT' in seek
        # All active controls use the idle card's same five filled hit rectangles.
        for tap, shortcut in ((keys[1], 'N'), (keys[2], 'K')):
            moved, _ = render('scan-' + shortcut + '-' + suffix, wide,
                              '-k', '.', '-x', tap)
            assert 'SCAN  ' in moved and 'HELD' not in moved
        for how, args in (('tap', ('-x', keys[3])), ('key', ('-k', '.H'))):
            held, held_cells = render('held-' + how + '-' + suffix, wide,
                                      *(['-k', '.'] if how == 'tap' else []), *args)
            assert 'SCAN  HELD' in held and 'RESUME' in held
            assert all(word in held for word in ('NEXT','SKIP','STOP'))
        resumed, _ = render('resume-' + suffix, wide, '-k', '.HH')
        assert 'SCAN  ' in resumed and 'HELD' not in resumed
        for shortcut in ('N', 'K'):
            moved, _ = render('held-' + shortcut + '-' + suffix, wide, '-k', '.H' + shortcut)
            assert 'SCAN  ' in moved and 'HELD' not in moved
        stopped, _ = render('stop-' + suffix, wide, '-k', '.HX')
        assert 'SCAN  HELD' not in stopped and 'TUNE  STEP' in stopped
        band, _ = render('band-scan-' + suffix, wide, '-k', '0SBSM1')
        assert 'SCAN  ' in band and 'NEXT' in band and 'SKIP' in band
        band_held, _ = render('band-held-' + suffix, wide, '-k', '0SBSM1H')
        assert 'SCAN  HELD' in band_held and 'RESUME' in band_held
        # The existing spectrum/scanner tabs remain reachable by tap.
        for label in ('SPECTRUM', 'SCANNER'):
            row = max(y for y, line in cells.items() if label in line)
            col = cells[row].index(label) + len(label) // 2
            page, _ = render(label.lower() + '-' + suffix, wide, '-x', f'{col}:{row}')
            assert 'TUNE  / STEP' not in page and 'TUNE  STEP' not in page
            assert (label in page) if label == "SPECTRUM" else ("CHANNELS" in page)
print('PASS: AMOLED/TFT portrait/landscape, filled TUNE keys, step/manual tune, seek, NEXT/SKIP/HOLD/RESUME/STOP touch and shortcuts, tabs')
