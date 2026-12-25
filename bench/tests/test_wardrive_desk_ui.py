"""WARDRIVE in a desk window: one pick for the road, the list and the drives.

Stopped, the window is the drives on the card: an arrow or a click picks one
and its own route and figures stand beside it. Running, a click on the road
picks the find that was strongest there and the list moves to it, and a target
alert keeps off the menu bar. Reads the cells lssim prints.

  python bench/tests/test_wardrive_desk_ui.py <lssim>
"""
import math, os, subprocess, sys, tempfile
from pathlib import Path


def drives(out):
    """Three made-up drives: folders, tracks and summaries as the card holds them."""
    for stem, utc, mins, km, finds, targets in (('WD_20261221_080500', 1797840300, 18, 11.1, 233, 0),
                                                ('WD_20261222_071320', 1797923600, 47, 27.5, 812, 2),
                                                ('WD_20261220_101500', 1797761700, 96, 56.7, 2140, 5)):
        d = out / stem
        d.mkdir(parents=True)
        pts = ''.join(f'<trkpt lat="{28.5355 + i / 9000:.7f}" lon="{-81.3822 + math.sin(i / 20) / 50:.7f}"></trkpt>\n' for i in range(200))
        (d / f'{stem}.gpx').write_text(f'<gpx><trk><trkseg>\n{pts}</trkseg></trk></gpx>\n')
        (d / f'{stem}.csv').write_text('WigleWifi-1.4\nMAC\n')
        (d / 'drive.txt').write_text(f'start_utc={utc}\nsecs={mins * 60}\nkm={km}\nfinds={finds}\ntargets={targets}\n')


def run(exe, tmp, mode, keys, size='MAX'):
    env = dict(os.environ, TEMP=str(tmp), LSSIM_DESK_OPEN='wardrive', LSSIM_GRID='148x50', LSSIM_WD=mode)
    env.update({'LSSIM_DESK_MAX': '1'} if size == 'MAX' else {'LSSIM_DESK_SIZE': size})
    r = subprocess.run([exe, 'desk', '-f', '40', '-d', '-o', str(tmp / 'x.bmp'), '-x', keys], cwd=tmp, env=env,
                       capture_output=True, text=True, errors='replace', timeout=120)
    assert r.returncode == 0, r.stderr[-400:]
    return [ln[4:] for ln in r.stdout.splitlines() if ln[:3].strip().isdigit()]


def has(rows, *words):
    text = '\n'.join(rows)
    for w in words:
        assert w in text, f'{w!r} is not on the screen:\n{text}'


def main():
    exe = str(Path(sys.argv[1]).resolve())
    with tempfile.TemporaryDirectory() as t:
        tmp = Path(t)
        # no drives: the page says what is logged, and no table
        assert not any('FOLDER' in r for r in run(exe, tmp, 'idle', '~5'))
        drives(tmp / 'lssim_wardrive')
        for size in 'MAX', '100x34':
            rows = run(exe, tmp, 'idle', '~10', size)
            has(rows, 'FOLDER', 'WD_20261222_071320', 'START', 'END', 'Replay in 3D', '47 min')
            rows = run(exe, tmp, 'idle', '~5,@down,~10', size)     # the picked drive's own figures
            assert sum('18 min' in r for r in rows) == 2, 'the second drive, in the table and beside its route'
        y = next(i for i, r in enumerate(run(exe, tmp, 'idle', '~5')) if 'WD_20261220_101500' in r)
        rows = run(exe, tmp, 'idle', f'~5,C70:{y},~10')
        assert sum('1:36 h' in r for r in rows) == 2, 'a click picks the third drive'
        rows = run(exe, tmp, 'idle', '~5,@enter,~10')
        assert any('End replay' in r for r in rows), 'Enter replays the picked drive'
        # running: the drone hovers off the road, on its own; a click there picks it
        rows = run(exe, tmp, 'run', '~5,C108:10,~3')
        assert sum('1581F5FJD239C00DW22E' in r for r in rows) >= 2, 'the drone, on the road and in the list'
        has(rows[1:2], 'Drive', 'View', 'Window')                 # the alert is up, the menu bar is not under it
        has(rows, 'HUNT ')
    print('WARDRIVE desk window: drives, routes, one pick, alert clear of the menu')


if __name__ == '__main__':
    main()
