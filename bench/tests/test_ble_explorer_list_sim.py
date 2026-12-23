"""BLE EXPLORER's SCAN list in a busy room (lssim `bleflood`): phones and tags
that change address every advert collapse to a row a kind with a count, the
order holds while the cursor moves, HOLD freezes the list, the filter shows
one kind, and from a row one key reaches CONNECT, FLOWS, WRITE and ADVERTISE.

    python bench/tests/test_ble_explorer_list_sim.py path/to/lssim
"""
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

EXE = str(Path(sys.argv[1]).resolve())
failures = []


def check(what, ok, detail=''):
    print(('PASS ' if ok else 'FAIL ') + what)
    if not ok:
        failures.append(what)
        if detail:
            print(detail[:6000])


def flood(start, end, each=6):
    return ';'.join('%d:bleflood=%d' % (f, each) for f in range(start, end))


def grid(folder, script, frames, *args):
    base = {k: v for k, v in os.environ.items() if not k.startswith(('LSSIM_', 'LAPSIM'))}
    env = {**base, 'LAPSIM': 'ble_explorer', 'LAPSIM_SCRIPT': script, 'LAPSIM_CONSENT': 'grant',
           'LAPSIM_HW': 'wifi,ble,imu,sd'}
    r = subprocess.run([EXE, 'lap', '-A', '40', '-f', str(frames), '-d', *args, '-o', str(folder / 'out.bmp')],
                       env=env, cwd=folder, capture_output=True, text=True, errors='replace', timeout=120)
    text = r.stdout + r.stderr
    check('runs cleanly to frame %d %s' % (frames, ' '.join(args)), r.returncode == 0 and 'simulator contract:' not in text, text)
    return text


def device_rows(g):
    """The SCAN rows: (kind letter, label) top to bottom."""
    out = []
    for line in g.splitlines():
        m = re.match(r'^ *\d+ \|([A-Z?1-3]) (.+?) {2,}', line)
        if m and ('dBm' not in line) and ('SEEN' not in line):
            out.append((m.group(1), m.group(2).strip()))
    return out


with tempfile.TemporaryDirectory() as tmp:
    d = Path(tmp)
    busy = flood(5, 400)                     # about 150 adverts a second from 17 radios

    # One row a device kind: 12 rotating phones and tags never fill the list.
    g = grid(d, busy, 200)
    rows = device_rows(g)
    check('a busy room lists a handful of rows', 4 <= len(rows) <= 10, g)
    check('rotating addresses fold into a counted row', any(re.search(r' x\d+$', r[1]) for r in rows), g)
    check('named devices keep their own rows', all(any(n in r[1] for r in rows) for n in ('Desk Lamp', 'Pixel Buds', 'Polar H10')), g)
    check('kinds are lettered', {'T', 'P', 'W', 'B'} <= {r[0] for r in rows}, g)
    check('the header counts adverts a second', re.search(r'\d+ adverts/s', g) is not None, g)

    # The order holds while the cursor moves, whatever the levels do.
    moving = ';'.join('%d:key=@%s' % (f, 'down' if (f // 20) % 2 else 'up') for f in range(120, 400, 20))
    a = device_rows(grid(d, busy + ';' + moving, 141))
    b = device_rows(grid(d, busy + ';' + moving, 299))
    c = device_rows(grid(d, busy + ';' + moving, 381))
    strip = lambda rows: [(k, re.sub(r' x\d+$', '', t)) for k, t in rows]
    check('rows do not jump while the cursor moves', strip(a) == strip(b) == strip(c) and len(a) >= 4, '%s\n%s\n%s' % (a, b, c))

    # HOLD: the chip, and nothing new joins.
    g = grid(d, busy + ';120:key=h', 300)
    check('HOLD shows on the list', ' HELD ' in g, g)
    check('HOLD keeps its key lit as RESUME', 'RESUME' in g, g)

    # FILTER > trackers: only the tag row is left, the header says how many hide.
    g = grid(d, busy + ';120:key=v;122:dialogpick=4', 200)
    rows = device_rows(g)
    check('the tracker filter shows only trackers', rows and all(r[0] == 'T' for r in rows), g)
    check('the header says how many are shown', re.search(r'\d+ of \d+ shown', g) is not None, g)

    # SORT by name: a key, its word on the button.
    g = grid(d, busy + ';120:key=t;121:key=t', 200)
    check('SORT cycles to NAME', 'Sorted by NAME' in g, g)

    # ACTIONS from the picked row: the list of what it can do.
    g = grid(d, busy + ';120:key=k', 130)
    for word in ('Connect', 'Flows (', 'Read every value', 'Write bytes to it', 'Advertise like it', 'Name it'):
        check('ACTIONS offers ' + word, word in g, g)

    # FLOWS for the pick before connecting: ENTER connects, walks, then runs it.
    g = grid(d, busy + ';120:key=k;122:dialogpick=1', 140)
    check('FLOWS lists what fits the pick first', 'fits the pick' in g and '+ Battery level' in g, g)
    g = grid(d, busy + ';120:key=k;122:dialogpick=1;125:key=@enter', 280)
    check('a fitting flow runs on the picked device', 'Battery level: done' in g and '*DONE*' in g, g)

    # WRITE: connects, then asks for hex bytes and sends them.
    g = grid(d, busy + ';120:key=k;122:dialogpick=3;210:dialogtext=01 02 ff', 240)
    check('WRITE sends the typed bytes', 'Wrote 3 bytes to handle 3' in g, g)
    g = grid(d, busy + ';120:key=k;122:dialogpick=3;210:dialogtext=0x1', 240)
    check('WRITE refuses what is not hex', 'Not hex bytes' in g, g)

    # ADVERTISE like it: the scan pauses, STOP TX starts it again.
    g = grid(d, busy + ';120:key=k;122:dialogpick=4', 160)
    check('ADVERTISE sends the device\'s advert', 'TX ADVERTISING' in g and 'STOP TX' in g, g)
    g = grid(d, busy + ';120:key=k;122:dialogpick=4;150:key=b', 200)
    check('STOP TX listens again', 'Stopped advertising: listening again' in g, g)

    # Landscape: the level column, the pick's address over the panes.
    g = grid(d, busy, 200, '-l')
    check('landscape shows levels and the pick\'s address', 'LEVEL' in g and re.search(r'pick ([0-9a-f]{2}:){5}[0-9a-f]{2}', g), g)

print('%d failure(s)' % len(failures))
sys.exit(1 if failures else 0)
