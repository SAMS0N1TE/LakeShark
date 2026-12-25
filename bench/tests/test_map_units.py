"""MAP on a new board shows miles, feet and F, and metric once it is chosen:
the width of the view, the rings, a picked thing's distance, the weather.
Usage: test_map_units.py LSSIM NYC-DATA"""
import os, re, subprocess, sys, tempfile
from pathlib import Path

exe, root = (Path(x).resolve() for x in sys.argv[1:3])
bench = Path(__file__).resolve().parents[1]
out = Path(os.environ.get('LSSIM_TEST_OUT', bench / 'build-blocks/map-units'))
out.mkdir(parents=True, exist_ok=True)
at = '40.7549,-73.9840'


def shot(name, zoom, keys, unit, **more):
    env = {k: v for k, v in os.environ.items() if not k.startswith('LSSIM_')}
    env.update(LSSIM_NYC='1', LSSIM_MAP_SOURCE='1', LSSIM_MAP_LOOK='1', LSSIM_CELLS=str(root), LSSIM_CARTO_NO_EMBEDDED='1',
               LSSIM_MAP_ZOOM=str(zoom), LSSIM_MAP_ENTRY_ZOOM=str(zoom), LSSIM_GPS_AT=at, LSSIM_HOME=at, LSSIM_MAP_AT=at, **more)
    if unit: env['LSSIM_UNITS'] = unit
    with tempfile.TemporaryDirectory() as d:
        env['LSSIM_CARTO_DIR'] = d
        log = subprocess.run([exe, 'map', '-m', root / 'midtown.pmtiles', '-A', '60', '-f', '30', '-d', '-x', keys,
                              '-o', out / f'{name}-{unit or "new"}.bmp'], cwd=bench, env=env, text=True, errors='replace',
                             stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=120).stdout
    return '\n'.join(l[4:] for l in log.splitlines() if re.match(r'^ *\d{1,3} ', l[:4]))


CASES = [
    ('width', 11, '~40', {}, r'\d mi wide', r'\d km wide'),
    ('rings', 11, '~40', {}, r'\b\d+ mi\b(?! wide)', r'\b\d+ km\b(?! wide)'),
    ('received', 12, '~40', dict(LSSIM_MAP_RECEIVED='1'), r'\d (mi|ft) (N|E|S|W)', r'\d (km|m) (N|E|S|W)'),
    ('weather', 9, '~40', dict(LSSIM_WX='1'), r'\d F\b', r'\d C\b'),
]
if __name__ == '__main__':
    for name, zoom, keys, more, us, metric in CASES:
        new, m = shot(name, zoom, keys, None, **more), shot(name, zoom, keys, 'm', **more)
        assert re.search(us, new), (name, new)
        assert not re.search(r'\d (km|km/h|hPa)\b', new), (name, new)
        assert re.search(metric, m), (name, m)
        assert not re.search(r'\d (mi|mph|inHg)\b', m), (name, m)
    print('PASS: a new board shows miles, feet and F on MAP; metric when it is chosen')
