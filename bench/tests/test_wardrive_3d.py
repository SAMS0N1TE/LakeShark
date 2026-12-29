"""WARDRIVE 3D using an invented drive and generated CartoCore tiles."""
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
from wardrive_fixture import write


def run(exe, root, scene, shape=(), inputs=(), frames=150):
    env = {k: v for k, v in os.environ.items() if not k.startswith('LSSIM_')}
    env.update(TEMP=str(root), TMP=str(root), LSSIM_WD_SYNTHETIC='1', LSSIM_ATLAS='empty',
               LSSIM_CARTO_NO_EMBEDDED='1', LSSIM_CARTO_DIR=str(root / 'empty'))
    if scene != 'empty':
        env['LSSIM_CTILE'] = str(root / ('uncovered.ctile' if scene == 'uncovered' else 'streets.ctile'))
    if scene == 'short':
        env.update(LSSIM_CARTO_PSRAM_FREE='2300000', LSSIM_CARTO_PSRAM_LARGEST='700000')
    if frames == 12000:
        env['LSSIM_WD_TIMING'] = '1'
    return subprocess.check_output([exe, 'wardrive', '--no-tabs', *shape, '-k', '2', '-A', '50',
                                    *inputs, '-T', str(frames), '-d', '-o', str(root / 'scene.bmp')],
                                   env=env, cwd=root, text=True, errors='replace', timeout=55)


def replay_entry(exe, root, shape=()):
    root = root / ('replay-square' if shape else 'replay-tall')
    stem = 'WD_20000101_100000'
    drive = root / 'lssim_wardrive' / stem
    drive.mkdir(parents=True)
    (drive / (stem + '.csv')).write_text(
        'WigleWifi-1.4\n'
        'MAC,SSID,AuthMode,FirstSeen,Channel,RSSI,CurrentLatitude,CurrentLongitude,AltitudeMeters,AccuracyMeters,Type\n'
        + f'02:00:00:00:00:00,0,[ESS],2000-01-01 10:00:00,6,-64,{2/100},{-2/100},11,5,WIFI\n' * 1700
        + f'02:00:00:00:00:00,0,[ESS],2000-01-01 10:00:30,6,-64,{3/100},{-2/100},11,5,WIFI\n',
        encoding='ascii',
    )
    env = {k: v for k, v in os.environ.items() if not k.startswith('LSSIM_')}
    env.update(TEMP=str(root), TMP=str(root), LSSIM_WD='idle', LSSIM_ATLAS='empty')

    def picker(inputs):
        return subprocess.check_output([exe, 'wardrive', *shape, '-f', '1', '-x', inputs,
                                        '-o', str(root / 'replay.bmp')], cwd=root, env=env,
                                       text=True, errors='replace', timeout=30)

    # Two worker turns publish the entries and start reading the legacy summary.
    loading = '+d,#dump,~2,#dump'
    # Match the picker heading without matching the idle page's replay chip.
    title = re.compile(r'^\s*\d+\s+REPLAY A DRIVE\s*$', re.M)
    if shape:
        title = re.compile(r'SAVED DRIVES')
    early = picker('+d,#dump,@esc,~5,#dump')
    opening, closed = early.split('tui: ')[1:]
    assert 'Loading saved drives...' in opening and not title.search(closed), early
    assert not (drive / 'drive.txt').exists(), early

    cancelled = picker(f'{loading},!home,~5,#dump')
    opening, listed, outside = cancelled.split('tui: ')[1:]
    assert 'Loading saved drives...' in opening and 'Loading saved drives...' not in listed, cancelled
    if shape:
        assert title.search(opening), cancelled
    assert title.search(listed) and not title.search(outside), cancelled
    date = 'Nov 22, 10:00a' if shape else 'SUN NOV 22'
    assert date in listed and date not in outside, cancelled
    assert not (drive / 'drive.txt').exists(), cancelled

    select = '23:3' if shape else '@enter'
    result = picker(f'{loading},@esc,~4,#dump,{loading},{select},#dump,~30,#dump')
    assert result.count('Loading saved drives...') == 2, result
    assert 'Reading the drive' in result and 'REPLAY WD_20000101' in result, result
    assert result.index('Reading the drive') < result.index('REPLAY WD_20000101'), result


def main():
    exe = str(Path(sys.argv[1]).resolve())
    with tempfile.TemporaryDirectory() as folder:
        root = Path(folder)
        if '--square-picker' in sys.argv:
            replay_entry(exe, root, ('--corep4x',))
            print('PASS square WARDRIVE picker loading, cancellation and replay')
            return
        (root / 'empty').mkdir()
        write(root / 'streets.ctile')
        write(root / 'uncovered.ctile', distant=True)
        if '--replay' in sys.argv:
            for scene in ('streets', 'short', 'empty', 'uncovered'):
                result = run(exe, root, scene, frames=12000)
                print(scene)
                for line in result.splitlines():
                    if line.startswith('WD '):
                        print(line)
                assert int(re.search(r'WD targets=(\d+)', result)[1]) >= 200, result[-600:]
            return
        for shape in ((), ('-l',), ('--corep4x',)):
            ground = run(exe, root, 'streets', shape)
            assert 'NO MAP TILES' not in ground and 'MAP MEMORY LOW' not in ground, (shape, ground)
            assert re.search(r'\+-+\+ \d+ (m|ft)\b', ground), (shape, ground)
            assert re.search(r'\d{3}T', ground) and 'Fixture ' in ground, (shape, ground)
            if not shape:
                assert 'Feature 00' in ground and 'Feature 02' in ground, ground
        for scene in ('empty', 'uncovered', 'short'):
            ground = run(exe, root, scene)
            status = 'MAP MEMORY LOW' if scene == 'short' else 'NO MAP TILES ON CARD HERE'
            assert ground.count(status) == 1 and 'Fixture ' in ground, (scene, ground)
        card = run(exe, root, 'streets', inputs=('-x', '~99,~51,29:31,~4'), frames=1)
        assert re.search(r'Fixture (AP|BT) \d+', card) and re.search(r'-\d+ dBm\s+\d+ (m|ft)', card), card
        assert re.search(r'(HISTORY --|NEW HERE|KNOWN)', card) and re.search(r'Heard \d+x', card), card
        assert re.search(r'\b[\da-f]{2}(?::[\da-f]{2}){5}\b', card), card
        assert re.search(r'-?\d+\.\d+, -?\d+\.\d+', card), card
        replay_entry(exe, root)
        print('PASS WARDRIVE picture, missing tiles, short memory, selected marker and replay entry')


if __name__ == '__main__':
    main()
