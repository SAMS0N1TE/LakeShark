"""ADS-B in a desk window, driven as a PC drives it: the aircraft table with
the emergency on top and in the frame, a header clicked to sort, Find, the
right button on a row, the table saved as CSV, and the handheld's own pages
(an aircraft's page, MAP ONLY) still a key away. Reads the cells lssim
prints and the file the click leaves on the card."""
from pathlib import Path
import os
import re
import subprocess
import sys

sim = Path(sys.argv[1]).resolve()
work = sim.parent / 'adsb-desk-ui'
work.mkdir(exist_ok=True)


def run(name, script, grid='160x48', **env):
    e = dict(os.environ, LSSIM_GRID=grid, **env)
    result = subprocess.run([str(sim), 'desk', '-x', script, '-d', '-o', str(work / (name + '.bmp'))],
                            capture_output=True, text=True, check=True, cwd=work, env=e)
    (work / (name + '.txt')).write_text(result.stdout, encoding='utf-8')
    cells = {}
    for line in result.stdout.splitlines():
        if line[:4].strip().isdigit():
            cells[int(line[:4])] = line[4:]
    return cells


def row_of(cells, text, after=0):
    return next(y for y in sorted(cells) if y >= after and text in cells[y])


def has(cells, text):
    return any(text in line for line in cells.values())


OPEN = '!adsb,^,~10'

# The window: menus, one toolbar of raised buttons (their shadow on the row
# under them), filters, the table, the map, this aircraft, traffic.
c = run('open', OPEN)
assert ' Receiver  View  Aircraft' in c[1] and '7 aircraft' in c[1]
assert '| Radio |' in c[2] and '| Follow FIT ALL |' in c[2] and '| + |' in c[2] and '| Save CSV |' in c[2]
assert '[Radio]' not in c[2]                                            # buttons, not bracketed words
assert c[3][c[2].index('| Radio |'):].startswith('---------')            # the shadow under the first button
F = 4                                                                   # the filter row, under the shadow
assert 'Find [' in c[F] and '|x| Emergencies first' in c[F] and '| | Positions only' in c[F] and 'as tracked' in c[F]   # check boxes (11-20)
top = row_of(c, 'AIRCRAFT 7 of 7')
assert '! N55EM EMERGENCY' in c[top] and 'MINI MAP' in c[top]
head = top + 1
assert all(t in c[head] for t in ('CALLSIGN', 'ICAO', 'ALT ft', 'V/S', 'KT', 'HDG', 'NM', 'BRG', 'SQWK', 'SEEN'))
assert '! N55EM' in c[head + 1] and '7700' in c[head + 1]              # the emergency, first
assert 'UAL442' in c[head + 2] and c[head + 2].lstrip('| ').startswith('>')   # the tracker's selection
assert has(c, 'THIS ONE') and has(c, 'A3 large') and has(c, '34000 ft') and has(c, 'HISTORY')
assert '1 emergency' in c[44]
alt_x, call_x = c[head].index('ALT ft'), c[head].index('CALLSIGN')

# A click on a header sorts by it, again turns it round, a third time is the tracker's order.
c = run('sort', OPEN + ',C%d:%d,~2' % (alt_x, head))
assert 'by ALT ft' in c[F]
order = [c[head + 1 + i][call_x:call_x + 8].strip() for i in range(7)]
assert order[0] == 'N55EM' and order[1] == 'LIFE1' and order[-1].startswith('UAL442'), order
c = run('sort2', OPEN + ',C%d:%d,~1,C%d:%d,~2' % (alt_x, head, alt_x, head))
assert 'turned round' in c[F] and 'N55EM' in c[head + 1] and 'UAL442' in c[head + 2]
c = run('sort3', OPEN + ',C%d:%d,~1,C%d:%d,~1,C%d:%d,~2' % (alt_x, head, alt_x, head, alt_x, head))
assert 'as tracked' in c[F]
# With the emergency unpinned it sorts where its column puts it.
pin = c[F].index('Emergencies first')
c = run('unpin', OPEN + ',C%d:%d,~1,C%d:%d,~2' % (pin, F, alt_x, head))
assert 'LIFE1' in c[head + 1] and 'N55EM' in c[head + 3]

# The arrows move the tracker's selection; the details follow.
c = run('down', OPEN + ',@down,~2')
assert c[head + 3].lstrip('| ').startswith('>') and has(c, '5500 ft')

# Find: a squawk, an address or a callsign.
c = run('find', OPEN + ',M4,+f,M0,+7700,~2')
assert 'AIRCRAFT 1 of 7' in c[top] and 'N55EM' in c[head + 1] and not has(c, 'FDX903   ')
c = run('findesc', OPEN + ',M4,+f,M0,+7700,@esc,~2')
assert 'AIRCRAFT 7 of 7' in c[top]

# The right button on a row: its menu; Copy ICAO says what it copied.
c = run('menu', OPEN + ',R%d:%d,~2' % (call_x + 2, head + 3))
assert all(has(c, t) for t in ('Its own page', 'Show on MAP', 'Copy callsign', 'Copy ICAO address', 'Copy the row as CSV'))
y = row_of(c, 'Copy ICAO address')
c = run('copy', OPEN + ',R%d:%d,~2,C%d:%d,~2' % (call_x + 2, head + 3, c[y].index('Copy ICAO'), y))
assert 'Copied A4C5D6' in c[44]

# The table goes to the card as CSV, in the order shown.
c = run('save', OPEN + ',M4,+e,M0,~2')
assert 'Saved 7 aircraft to aircraft-' in c[44] and '.csv' in c[44]   # the whole name, after the counts
csv = sorted((work / 'build' / 'lssim_adsb').glob('aircraft-*.csv'))[-1].read_text(encoding='utf-8').splitlines()
assert csv[0].startswith('icao,callsign,altitude_ft') and len(csv) == 8
assert csv[1].startswith('A77000,N55EM,3500,-900,120,140,') and ',7700,EMERGENCY,' in csv[1]

# Enter is the aircraft's own page, Esc comes back; V is MAP ONLY and back; Ctrl+L the handheld layout.
c = run('page', OPEN + ',@enter,~3')
assert ' File  View  Window  Help' in c[1]          # the desk's bar, where the app's own was
assert 'A1B2C3' in c[3] and 'CALLSIGN' in c[4] and 'RX CRC' in c[row_of(c, 'RX CRC')]
assert has(c, 'SIGNAL') and has(c, 'TRUST') and has(c, 'MINI MAP')
# Only the links that heard it, as ages; never "-1s". The chart carries its ft scale.
assert re.search(r'1090 \d+s ago', c[row_of(c, 'SOURCE')]) and not has(c, '-1s')
assert has(c, '33600 ft') and has(c, '34375 ft')
c = run('pageback', OPEN + ',@enter,~2,@esc,~2')
assert ' Receiver  View  Aircraft' in c[1]
c = run('maponly', OPEN + ',+v,~3')
# The keys are the handheld's caps, drawn as the merged kit draws a key: [LIST] or | LIST |.
assert ' File  View  Window  Help' in c[1] and 'MAP ONLY' not in c[2] and ('[LIST]' in c[2] or '| LIST |' in c[2])
c = run('maponly2', OPEN + ',+v,~2,+v,~2')
assert ' Receiver  View  Aircraft' in c[1]
c = run('classic', OPEN + ',M4,+l,M0,~3')
assert ' File  View  Window  Help' in c[1] and 'AIRCRAFT (* stale)' in c[3]
c = run('classic2', OPEN + ',M4,+l,+l,M0,~3')
assert ' Receiver  View  Aircraft' in c[1]

# A narrower window drops the map and puts the details in a strip under the table.
c = run('narrow', '!adsb,~10', grid='100x34')   # opens maximized at this size (11-20 presets); no ^
assert 'Maximized 98x28' in c[30]
assert 'MINI MAP' not in c[4] and has(c, 'THIS ONE') and has(c, 'from here')

# The handheld list, waiting on a radio another app has: the busy line gets a
# key to RADIOS (tap or x), where that app's STOP is; idle, x does nothing.
def hand(name, args, **env):
    e = dict(os.environ, **env)
    out = subprocess.run([str(sim), 'adsb', '-e', *args, '-d', '-o', str(work / (name + '.bmp'))],
                         capture_output=True, text=True, check=True, cwd=work, env=e).stdout
    return {int(l[:4]): l[4:] for l in out.splitlines() if l[:4].strip().isdigit()}
BUSY = {'LSSIM_ADSB_STATUS': 'radio busy: retrying'}
c = hand('busy', [], **BUSY)
y = row_of(c, 'RADIOS: who has it  x')
assert has(c, 'radio busy: retrying')
assert 'RADIOS' in hand('busytap', ['-x', '%d:%d,~2' % (c[y].index('RADIOS') + 1, y)], **BUSY)[0]
assert 'RADIOS' in hand('busyx', ['-k', 'x', '-f', '4'], **BUSY)[0]
assert 'ADSB' in hand('idlex', ['-k', 'x', '-f', '4'])[0] and not has(hand('idle', []), 'RADIOS:')
print('ADS-B desk: ok')
