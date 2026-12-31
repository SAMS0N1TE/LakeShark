"""A menu of every app's desktop window takes the arrow keys.

An app that draws its own bar gives the open menu its keys itself. Eleven of
them asked ls_dui_desk() first, which is true only while a frame is being
drawn, so with a menu down the arrows, Enter and Esc went to the page behind
it, and Alt+letter never opened one. Nothing on the screen showed it.

  python bench/tests/test_desk_menus.py <lssim> [app ...]
"""
import os, re, subprocess, sys, tempfile
from pathlib import Path

APPS = ('p25 fm adsb freqs diag terminal store files chat update packs set gps map tiles falls mesh radios labs '
        'lorasniff zigbee dect experiments notes compass rfsurvey fox subghz music mixrf pins link drones wardrive party '
        'rtltcp tv meters sweep digi tmach radio').split()


def shot(exe, tmp, app, keys):
    out = Path(tmp) / f'{app}.bmp'
    env = dict(os.environ, LSSIM_DESK_OPEN=app, LSSIM_GRID='148x50', LSSIM_DESK_MAX='1', LSSIM_DESK_THEME='classic')
    r = subprocess.run([exe, 'desk', '-f', '3', '-o', str(out), '-x', keys], cwd=tmp, env=env,
                       capture_output=True, text=True, errors='replace', timeout=60)
    assert r.returncode == 0 and out.exists(), f'{app}: {(r.stdout + r.stderr)[-300:]}'
    return out.read_bytes()


def rows(bmp):
    """The window's rows under its menu bar, without the taskbar's clock."""
    from io import BytesIO
    from PIL import Image
    im = Image.open(BytesIO(bmp)).convert('RGB')
    cell = im.height // 50
    return im.crop((0, 2 * cell, im.width, 12 * cell))


def skipped_ends():
    """ls_dui_desk() is false inside desk art, so an end that asks it never runs and every later
    window loses its black ground."""
    tui = Path(__file__).resolve().parents[2] / 'components' / 'apps' / 'tui'
    return [f.name for f in tui.rglob('*.c')
            if re.search(r'if\s*\(\s*ls_dui_desk\(\)\s*\)\s*\{?\s*ls_dui_art_end', f.read_text(encoding='utf-8', errors='replace'))]


def main():
    exe = str(Path(sys.argv[1]).resolve())
    bad = []
    with tempfile.TemporaryDirectory() as tmp:
        for app in sys.argv[2:] or APPS:
            for at in 'C4:1', 'C11:1':          # the second menu, for one whose first is all greyed out
                down = rows(shot(exe, tmp, app, f'~2,{at},~2,~1'))
                moved = rows(shot(exe, tmp, app, f'~2,{at},~2,@down'))
                if down.tobytes() != moved.tobytes():
                    break
            else:
                bad.append(app)
    ends = skipped_ends()
    print('Art ended behind ls_dui_desk():', ' '.join(ends) or 'none')
    print('Menus by keyboard:', 'none dead' if not bad else 'dead in ' + ' '.join(bad))
    return bool(bad or ends)


if __name__ == '__main__':
    sys.exit(main())
