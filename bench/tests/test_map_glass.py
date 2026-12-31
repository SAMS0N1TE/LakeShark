"""NYC panel regressions. LSP2 contains the actual RGB565 scanout after present."""

import os
from pathlib import Path
import re
import struct
import subprocess
import sys
import tempfile


class Panel:
    def __init__(self, data, log):
        assert data[:4] == b'LSP2'
        self.log = log
        self.data = data
        self.palette = struct.unpack_from('<16H', data, 64)
        (cols, rows, _, cw, ch, x, y, w, h, sw, sh, _, _, _, count) = struct.unpack_from(
            '<15I', data, 4
        )
        self.rect = x, y, w, h
        self.stride = cols * cw
        self.cell = cw, ch
        self.src = sw, sh
        self.cols = cols
        n = cols * rows
        self.start = 96 + n * 4 + (n + 7) // 8
        self.masks = self.start + sw * sh * 2
        self.count = count
        end = self.masks + count * (5 + cw * ch)
        (self.ring,) = struct.unpack_from('<I', data, end)
        self.fb = memoryview(data)[end + 16 :].cast('H')
        assert len(self.fb) == n * cw * ch

    def check_ground(self):
        """Check terrain under text and the closed tray drawn over the bottom edge."""
        assert self.count and not self.ring
        x0, y0, w, h = self.rect
        sw, sh = self.src
        cw, ch = self.cell
        image = memoryview(self.data)[self.start : self.masks].cast('H')
        # The shell paints its handle last. Check the entire handle, including
        # cells without a label, before checking the terrain between its bars.
        height = len(self.fb) // self.stride
        handle = (y0 + h) * ch == height
        if handle:
            for dy in range(8):
                ink = self.palette[7 if dy < 2 else 8]
                for left in range(0, self.stride, cw):
                    start = (height - 8 + dy) * self.stride + left
                    assert all(self.fb[start + x] == ink for x in range(2, cw - 2)), (left, dy)
        checked = 0
        for k in range(self.count):
            off = self.masks + k * (5 + cw * ch)
            i, glyph, halo = struct.unpack_from('<HHB', self.data, off)
            mask = self.data[off + 5 : off + 5 + cw * ch]
            col, row = i % self.cols, i // self.cols
            assert x0 <= col < x0 + w and y0 <= row < y0 + h
            for y in range(ch):
                for x in range(cw):
                    if any(
                        mask[r * cw + c]
                        for r in range(max(0, y - halo), min(ch, y + halo + 1))
                        for c in range(max(0, x - halo), min(cw, x + halo + 1))
                    ):
                        continue
                    sx = ((col - x0) * cw + x) * sw // (w * cw)
                    sy = ((row - y0) * ch + y) * sh // (h * ch)
                    pixel = (row * ch + y) * self.stride + col * cw + x
                    expected = image[sy * sw + sx]
                    if handle and row * ch + y >= height - 8 and 2 <= x < cw - 2:
                        expected = self.palette[7 if row * ch + y < height - 6 else 8]
                    assert self.fb[pixel] == expected, (col, row, glyph, x, y)
                    checked += 1
        return checked


def render(app, keys='', look=0, frames=15, **flags):
    env = {k: v for k, v in os.environ.items() if not k.startswith('LSSIM_')}
    xy = '40.7549,-73.9840'
    snap = Path(tmp) / 'panel.bin'
    env.update(
        TEMP=tmp,
        LSSIM_NYC='2',
        LSSIM_HOME=xy,
        LSSIM_GPS_AT=xy,
        LSSIM_MAP_AT=xy,
        LSSIM_MAP_ZOOM='8',
        LSSIM_MAP_ENTRY_ZOOM='8',
        LSSIM_GRID='120x45',
        LSSIM_CELLS=str(root),
        LSSIM_CARTO_DIR=tmp,
        LSSIM_CARTO_NO_EMBEDDED='1',
        LSSIM_ATLAS='empty',
        LSSIM_LAYER_TRACE='1',
        LSSIM_VISUAL_OUT=str(snap),
    )
    if look == 5:
        env['LSSIM_MAP_VIEW'] = '0'
    else:
        env.update(LSSIM_MAP_SOURCE='1', LSSIM_MAP_LOOK=str(look))
    if app == 'notes' or '!notes' in keys:
        # Use the fixture centre instead of the field shim's fixed sample.
        env['LSSIM_RID_NOFIX'] = '1'
    env.update(flags)
    cmd = [
        exe,
        app,
        '-m',
        root / 'midtown.pmtiles',
        '-A',
        '40',
        '-f',
        str(frames),
        '-d',
        '-o',
        Path(tmp) / 'frame.bmp',
    ]
    if keys:
        cmd.extend(['-x', keys])
    log = subprocess.check_output(
        cmd,
        cwd=Path(__file__).resolve().parents[1],
        env=env,
        text=True,
        stderr=subprocess.STDOUT,
        timeout=60,
    )
    return Panel(snap.read_bytes(), log)


NOTE_MAP = '+n,@f1,@down,@down,@down,@enter'


def pulse():
    checked = 0
    for look in range(6):
        # Five phases, no moving traffic. A pulse can change only its dots
        # and their halos. Replacing even one road cell erases unrelated ink.
        frames = [render('adsb', f'={ms}', look) for ms in range(0, 2000, 400)]
        p = frames[0]
        assert 'GPS' in p.log and 'MINI MAP' in p.log
        cyan = p.palette[6]
        changed = {
            i
            for y in range(260, 420)
            for i in range(y * p.stride + 820, y * p.stride + 980)
            if any(f.fb[i] != p.fb[i] for f in frames[1:])
        }
        dots = {i for i in changed if any(f.fb[i] == cyan for f in frames)}
        allowed = {i + r * p.stride + c for i in dots for r in (-1, 0, 1) for c in (-1, 0, 1)}
        assert dots and not changed - allowed, (look, len(dots), len(changed - allowed))
        if look not in (2, 3):
            checked += sum(f.check_ground() for f in frames)
        print('GPS', look, len(dots), 'moving ink pixels')
    for app, flags in [
        ('adsb', dict(LSSIM_NYC_ADSB='1')),
        ('adsb', dict(LSSIM_SWEEP_NO_GPS='1')),
        ('map', dict(LSSIM_NYC='1', LSSIM_WX='3')),
    ]:
        for ms in (0, 480, 960):
            # FIT ALL selects z7 for this fleet. The Midtown archive starts
            # at z8. Use ZOOM+ once so the pulse runs over actual map tiles.
            zoom = '~5,++,~10,' if 'LSSIM_NYC_ADSB' in flags else ''
            p = render(app, f'{zoom}={ms}', **flags)
            if 'LSSIM_SWEEP_NO_GPS' in flags:
                assert re.search(r'[?#]HOME', p.log)
            else:
                assert 'UAL442' in p.log and 'SQ7700' in p.log and 'New York' in p.log
            checked += p.check_ground()
    p = render('notes', '~5,' + NOTE_MAP + ',~30')
    assert 'New York' in p.log
    assert any(
        struct.unpack_from('<H', p.data, p.masks + k * (5 + p.cell[0] * p.cell[1]) + 2)[0] == ord('+')
        for k in range(p.count)
    ), 'the NOTES cursor must be on glass'
    checked += p.check_ground()
    print(checked, 'transparent pixels match the source')
    # -f 0 prevents a second, already settled frame after the last key.
    for app, keys in [('adsb', '~1'), ('notes', '~5,' + NOTE_MAP), ('wardrive', '~5,+2')]:
        # The synthetic HUNT banner covers the loading message in row 2.
        flags = dict(LSSIM_WD_NO_HUNT="1") if app == "wardrive" else {}
        p = render(app, keys, frames=0, **flags)
        assert 'LOADING MAP' in p.log, app


def switches():
    waterfalls = [
        ('fm', '+3,~5'),
        ('falls', '~6'),
        ('subghz', '+nu,~4'),
        ('p25', '+2,~5'),
        ('p25', '+6,~5'),  # DMR strip
        ('radio', '~6'),
        ('music', '+4,~5'),
    ]
    # Equal frame counts keep the clock, dead reckoning and pulse in phase.
    for look in (0, 2, 5):
        baseline = render('home', '~6,!adsb,~30', look, LSSIM_NYC_ADSB='1')
        for app, keys in waterfalls:
            p = render(app, keys + ',!adsb,~30', look, LSSIM_NYC_ADSB='1')
            assert re.search(r'^layer .* ring ', p.log, re.M), app
            mismatch = sum(x != y for x, y in zip(p.fb, baseline.fb))
            assert not mismatch, (app, look, mismatch, 'leftover panel pixels')
            assert 'layer ADSB ring ' not in p.log and 'SQ7700' in p.log
            print(app, keys, 'to ADS-B', look, 'identical scanout')
    # A window uses a different surface and an offset into the shared image.
    p = render('desk', '!adsb,=1000,^,=1000,~30', LSSIM_DESK_OPEN='falls', LSSIM_DESK_MAX='1')
    assert 'layer FALLS ring ' in p.log and 'layer ADSB ring ' not in p.log
    assert p.check_ground()
    # FIT ALL in this window goes wider than the z8 tiles. Do not leave
    # the previous waterfall in place while drawing the outline grid.
    p = render(
        'desk',
        '!adsb,=1000,^,=1000,~30',
        LSSIM_DESK_OPEN='falls',
        LSSIM_DESK_MAX='1',
        LSSIM_NYC_ADSB='1',
    )
    assert 'layer FALLS ring ' in p.log and 'layer ADSB ring ' not in p.log
    assert 'OFFLINE z7' in p.log and 'ON CARD' in p.log and 'No tiles here' not in p.log
    assert 'SQ7700' in p.log and 'UAL442' in p.log
    maps = {'map': '~1', 'adsb': '~1', 'notes': NOTE_MAP, 'wardrive': '+2'}
    names = {'fm': 'RECEIVER', 'subghz': 'SUB-GHZ'}
    for src, enter in [*maps.items(), *waterfalls]:
        for dst, show in maps.items():
            if src == dst or (src not in maps and dst == 'adsb'):
                continue  # waterfall to ADS-B routes already checked above
            # Start the synthetic drive before leaving it in the background.
            initial, first = ('wardrive', '!' + src + ',') if dst == 'wardrive' else (src, '')
            # WARDRIVE's only text on glass is a street name, and the drive goes on: wait for one to be in view.
            for wait in (30, 34, 38, 46) if dst == 'wardrive' else (30,):
                p = render(initial, f'{first}{enter},~20,!{dst},{show},~{wait}', frames=8)
                assert not p.ring, (src, dst, wait)
                if p.count:
                    break
            layer = 'image' if src in maps else 'ring'
            assert f'layer {names.get(src, src.upper())} {layer} ' in p.log, src
            assert f'layer {dst.upper()} ring ' not in p.log
            assert f'layer {dst.upper()} image ' in p.log and p.check_ground(), (src, dst)
            print(src, enter, 'to', dst, 'clean map glass')


exe, root = (Path(arg).resolve() for arg in sys.argv[1:3])
with tempfile.TemporaryDirectory() as tmp:
    {'pulse': pulse, 'switch': switches}[sys.argv[3]]()
