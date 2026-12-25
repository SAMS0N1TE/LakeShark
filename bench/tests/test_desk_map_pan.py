"""MAP in a desk window pans steadily: lssim opens MAP in a 100x30 window on the desk, drags its map back and
forth with a slow CartoCore worker that is now and then publishing (LSSIM_CARTO_FRAME_BUSY), and reads the
frame trace (LSSIM_MAP_FRAMES, 'carto frames' on a board).
  - a frame CartoCore repeats while its worker publishes shows the map that was on show, not a blank body
    (the desk's live surface keeps what the window showed last)
  - the engine never changes, outlines never cover a pending edge, detail never goes back, nothing redraws
    after the view settles
usage: test_desk_map_pan.py LSSIM CELLS_FIXTURE"""
from pathlib import Path
import os, re, subprocess, sys, tempfile
from map_seen import seen
root = Path(__file__).resolve().parents[2]
exe = Path(sys.argv[1]).resolve(); cells = Path(sys.argv[2]).resolve()
MF = re.compile(r"^mf (\d+) v=(\w+) lk=(\w) z=(\d+) x=(-?\d+) y=(-?\d+) pic=(\d+) off=(-?\d+) pend=(-?\d+) "
                r"fill=(-?\d+) lost=(-?\d+) lab=(-?\d+) wait=(-?\d+) under=(-?\d+) sw=(.) fl=(\d+)")
KEYS = ("t", "v", "lk", "z", "x", "y", "pic", "off", "pend", "fill", "lost", "lab", "wait", "under", "sw", "fl")
LOST_PM = 150


def run(script, **env_extra):
    env = {k: v for k, v in os.environ.items() if not k.startswith('LSSIM_')}
    env.update(LSSIM_MAP_FRAMES='1', LSSIM_CARTO_SLOW_WORKER='1', LSSIM_CARTO_FRAME_BUSY='1', LSSIM_CELLS=str(cells),
               LSSIM_GRID='148x50', LSSIM_DESK_OPEN='map', LSSIM_DESK_SIZE='100x30', LSSIM_DESK_THEME='classic')
    env.update({k: str(v) for k, v in env_extra.items()})
    with tempfile.TemporaryDirectory(prefix='desk-map-pan-') as tmp:
        args = [str(exe), 'desk', '-f', '6', '-A', '40', '-o', str(Path(tmp) / 'out.bmp'), '-x', script]
        p = subprocess.run(args, cwd=root / 'bench', env=env, text=True, capture_output=True, check=True)
    out = seen(p.stdout + p.stderr, every=True)
    win = re.search(r"lssim: window \d+ at \d+,\d+ \d+x\d+ client (\d+),(\d+) (\d+)x(\d+)", out)
    assert win and (int(win[3]), int(win[4])) == (100, 30), out[-2000:]
    frames = []
    for line in out.splitlines():
        m = MF.match(line)
        if m:
            d = dict(zip(KEYS, m.groups()))
            for k in KEYS:
                if k not in ('v', 'lk', 'sw'):
                    d[k] = int(d[k])
            frames.append(d)
    assert frames, out[-2000:]
    return frames


def judge(frames, what):
    start = next(i for i, f in enumerate(frames) if f['off'] == 0 and f['pend'] == 0)
    seq = frames[start + 1:]
    repeated = [f for f in seq if f['fl'] & 4]
    flips = [f for f in seq if f['sw'] != '-' or f['v'] != frames[start]['v']]
    edge = [f for f in seq if f['fill'] > 0 and (f['pend'] > 0 or f['off'] > 0)]
    lost = [f for f in seq if f['lost'] >= LOST_PM]
    late, settled = [], None
    for f in seq:
        if f['fl'] & 3:
            settled = None
            continue
        if settled is None:
            if f['off'] == 0 and f['pend'] == 0 and f['wait'] == 0:
                settled = f
            continue
        if f['pic'] != settled['pic'] or f['fill'] != settled['fill']:
            late.append(f)
            settled = f
    assert repeated, (what, 'no frame met a publishing worker: the test drives nothing')
    assert not lost, (what, 'detail lost (a blank or other map shown)', lost[:3])
    assert not flips, (what, 'engine changed during pans', flips[:3])
    assert not edge, (what, 'outlines over a pending edge', edge[:3])
    assert not late, (what, 'redrawn after the view settled', late[:3])
    return len(seq), len(repeated)


# The window's client is at 3,3 (100x30): drag across its middle rows, back and forth.
drag = 'D70:20>30:20,~45,D30:20>70:20,~45'
pans = '~30,' + ','.join([drag] * 3) + ',~30'
for style in ('smooth', 'braille'):
    n, held = judge(run(pans, LSSIM_CARTOCORE=style, LSSIM_CARTO_ZOOM=12), style)
    print('%s: %d frames, %d repeated while the worker published' % (style, n, held))
print('PASS: MAP in a desk window pans without blank frames, engine changes, edge outlines, lost detail or late redraws')
