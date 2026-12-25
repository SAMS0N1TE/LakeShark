"""Production compositor checks with synthetic map, radio and aircraft data."""
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
from map_seen import seen

exe = Path(sys.argv[1]).resolve()
case = sys.argv[2]
mini = Path(__file__).resolve().parents[2] / 'data/sample_mini.ctile'


def run(grid, look, crisp=False, delay=0, events=None):
    env = {k: v for k, v in os.environ.items() if not k.startswith("LSSIM_")}
    with tempfile.TemporaryDirectory() as tmp:
        tile = shutil.copy(mini, tmp)
        env.update(LSSIM_CTILE=tile, LSSIM_CARTO_DIR=tmp, LSSIM_GRID=grid,
                   LSSIM_MAP_ZOOM='14', LSSIM_MAP_ENTRY_ZOOM='14',
                   LSSIM_MAP_AT='40.9047,-73.7567', LSSIM_MAP_SOURCE='1',
                   LSSIM_MAP_LOOK=str(look), LSSIM_MAP_FRAMES='1', TEMP=tmp)
        if crisp:
            env['LSSIM_MAP_CRISP'] = '1'
        if case == 'priority':
            env.update(LSSIM_MAP_NODES='1', LSSIM_ADSB_FILL='1')
        if delay:
            env['LSSIM_CARTO_LAG_MS'] = str(delay)
        image = Path(tmp) / 'view.bmp'
        cmd = [exe, 'desk' if delay else 'map', '-A', '40', '-f', '30', '-d', '-o', image]
        if events:
            cmd += ['-x', events]
        log = subprocess.check_output(cmd, env=env, text=True, stderr=subprocess.STDOUT)
        seen(log, every=True)
        frames = [dict(re.findall(r"(\w+)=(\S+)", line)) for line in log.splitlines()
                  if line.startswith('mf ')]
        assert grid+' cells' in log and frames and 'sample_mini.ctile' in log, log[-1500:]
        last = frames[-1]
        assert last['v'] == {2: 'CCS', 3: 'CCB'}.get(look, 'CCP'), last
        assert last['z'] == '14' and last['pic'] != '0' and last['pend'] == last['off'] == '0', last
        if not delay:
            assert '0 broken cells/plates' in log and re.search(r'[1-9]\d* labels, 0 overlaps', log), log[-700:]
            assert 'NO MAP ON CARD' not in log
        return frames, image.read_bytes(), log


if case != 'desk_hold':
    subprocess.run([exe, 'atlas-check', case], check=True)

if case == 'wide':
    for w in (159, 160, 161, 320, 321, 384):
        for h in (99, 100, 101, 112):
            run(f'{w}x{h}', 3 if h % 2 else 4)
elif case == 'priority':
    for look in range(5):
        for grid in ('52x70', '118x31', '120x45', '164x45'):
            _, smooth, _ = run(grid, look)
            _, crisp, _ = run(grid, look, True)
            if look in (1, 4) and grid == '120x45':
                assert smooth != crisp, (look, grid)
elif case == 'desk_hold':
    for look in (2, 3, 4):
        for width in (161, 321, 384):
            frames, _, log = run(f'{width}x101', look, delay=500,
                                 events='!map,~35,Kc:f11,Uc,~40,@right,~50')
            shown = frames[next(i for i,f in enumerate(frames) if f['pic'] != '0'):]
            assert all(f['v'] == shown[0]['v'] and f['z'] == '14' and f['pic'] != '0'
                       and int(f['pend']) < 1000 and int(f['lost']) < 150
                       and f['fill'] == '0' for f in shown), shown
            # Two publications after the first: focus, then pan. A pan
            # exposes 1/3 of the viewport, on the previous serial.
            held = [f for f in shown if int(f['fl']) & 1]
            assert held and int(held[0]['pic']) == int(shown[0]['pic'])+1, shown
            assert abs(int(held[0]['off']) - width*(2 if look == 4 else 2/3)) <= 1, shown
            assert int(shown[-1]['pic']) == int(shown[0]['pic'])+2, shown
            assert re.search(r'lag (cells|pixels) \d+ 520 ms z14', log), shown
print(case, 'passed')
