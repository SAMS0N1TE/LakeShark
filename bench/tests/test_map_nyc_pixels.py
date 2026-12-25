"""Check the final framebuffer as well as the Midtown MAP character dump."""
from collections import Counter
import os
from pathlib import Path
import re
import struct
import subprocess
import sys
import tempfile
from map_seen import seen


def replay(grid, zoom, look, *, app='map', frames=30, keys='~20,+x,~25', **flags):
    env = {k: v for k, v in os.environ.items() if not k.startswith('LSSIM_')}
    centre = '40.7549,-73.9840'
    env.update(LSSIM_NYC='1', LSSIM_HOME=centre, LSSIM_GPS_AT=centre, LSSIM_MAP_AT=centre,
               LSSIM_MAP_ENTRY_ZOOM=str(zoom), LSSIM_MAP_ZOOM=str(zoom), LSSIM_MAP_FRAMES='1',
               LSSIM_CELLS=str(root), LSSIM_CARTO_DIR=tmp, LSSIM_CARTO_NO_EMBEDDED='1')
    if grid != '52x70':  # Exercise the real portrait panel with its inset.
        env['LSSIM_GRID'] = grid
    if look == 5:
        env['LSSIM_MAP_VIEW'] = '0'
    else:
        env.update(LSSIM_MAP_SOURCE='1', LSSIM_MAP_LOOK=str(look))
    env.update(flags)
    bmp = Path(tmp) / 'frame.bmp'
    cmd = [exe, app, '-m', root/'midtown.pmtiles', '-A', '40', '-f', str(frames), '-d', '-o', bmp]
    if keys:
        cmd.extend(['-x', keys])
    log = subprocess.check_output(cmd, env=env, text=True, stderr=subprocess.STDOUT)
    if look != 5 and frames > 1: seen(log)     # FIELD draws the archive itself; one frame is LOADING MAP
    last = re.findall('^mf .*', log, re.M)[-1]
    assert f' z={zoom} ' in last and (frames == 1 or 'pend=0 ' in last), last
    rows = [line[4:] for line in log.splitlines() if re.match(r'^ *\d{1,3} ', line[:4])]
    cols, lines = map(int, grid.split('x'))
    assert len(rows) == lines and all(len(r) == cols for r in rows)
    raw = bmp.read_bytes()
    offset, _, width, height, _, bits = struct.unpack_from('<IIIIHH', raw, 10)
    assert raw[:2] == b'BM' and bits == 24
    stride = (3 * width + 3) & ~3

    def cell(x, y):
        # Default 10x17 font. BMP stores rows from the bottom up.
        left = (width - cols * 10) // 2 + 10 * x
        top = (height - lines * 17) // 2 + 17 * y
        start = offset + (height - 1 - top) * stride + left * 3
        return Counter(raw[i:i+3] for r in range(17)
                       for i in range(start-r*stride, start-r*stride+30, 3))
    return rows, cell


def plate(rows, cell, text):
    y, x = next((i, row.index(text)) for i, row in enumerate(rows) if text in row)
    # The dump can still spell the entire name while a stale glass mask
    # replaces the background behind individual letters with map ground.
    colors = [cell(x+i, y) for i in range(len(text))]
    grounds = [c.most_common(1)[0][0] for c in colors]
    assert len(set(grounds)) == 1, (text, grounds)
    for ch, pixels in zip(text, colors):
        if ch != ' ':
            assert any(max(abs(a-b) for a, b in zip(rgb, grounds[0])) > 64
                       for rgb in pixels), (text, ch)


exe, root = (Path(arg).resolve() for arg in sys.argv[1:])
with tempfile.TemporaryDirectory() as tmp:
    for grid in ('120x45', '52x70', '118x31'):
        for zoom, heat in [(12, '0'), (13, '2')]:
            rows, cell = replay(grid, zoom, 5, LSSIM_HEAT=heat)
            if heat == '2':
                plate(rows, cell, '7 d')
                assert any(' readings in ' in row for row in rows)
            for tag in ('UAL442', '051-211', 'N55EM', 'SQ7700'):
                plate(rows, cell, tag)
        print(grid, 'FIELD priority labels and selected tab passed')

        for look in range(6):
            rows, _ = replay(grid, 8, look)
            assert any(re.search(r'(?<!West )New York\b', row) for row in rows), (grid, look)
        rows, _ = replay(grid, 12, 1, frames=1, keys=None, LSSIM_CARTO_LAG_MS='500')
        assert any('LOADING MAP' in row for row in rows)
        print(grid, 'regional names and first frame passed')

    rows, cell = replay('52x70', 13, 5, LSSIM_NYC='2', LSSIM_HEAT='2',
                        keys='~20,+x,~25,37:32,~10')
    assert any('mean ' in row for row in rows[:8]) and rows[32][37] == '+'
    assert cell(37, 32).most_common(1)[0][0] != cell(36, 32).most_common(1)[0][0]

    for look, wx in [(0, '0'), (1, '3')]:
        rows, cell = replay('120x45', 10, look, LSSIM_WX=wx)
        if look == 0:
            # Sample the whole SIMPLE viewport. All three road levels
            # remain distinct, well below the bright label foreground.
            pixels = Counter()
            for y in range(4, 44):
                for x in range(120):
                    pixels.update(cell(x, y))
            for rgb in [(41, 40, 41), (90, 89, 98), (131, 133, 139), (74, 97, 123)]:
                assert pixels[bytes(reversed(rgb))] > 10000, rgb
        assert len(re.findall(r'\+\d NODES', '\n'.join(rows))) == 1   # how many share a cell depends on the map's height
    rows, _ = replay('120x45', 12, 0, app='desk', frames=65, keys=None,
                     LSSIM_DESK_OPEN='map', LSSIM_DESK_PRESET='1', LSSIM_WX='1')
    assert any('Harmon Cove' in r for r in rows) and any('61.0 F' in r for r in rows)
    assert not any('Harmon Cove#' in r for r in rows)
    print('Tapped bin, cluster captions and desk weather spacing passed')
