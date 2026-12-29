"""Real MAP draw and touch, including a selected member of a tight cluster."""
from pathlib import Path
import os
import re
import subprocess
import sys
import tempfile

exe = Path(sys.argv[1]).resolve()
with tempfile.TemporaryDirectory() as tmp:
    for grid in ('52x70', '118x31', '120x45'):
        tap = ''
        def replay(scene, select=False, extra=''):
            env = {k:v for k,v in os.environ.items() if not k.startswith('LSSIM_')}
            env.update(LSSIM_MAP_CLASSIC='1', LSSIM_OBSERVATIONS=str(scene), LSSIM_MAP_ZOOM='12', LSSIM_MAP_ENTRY_ZOOM='12',
                       LSSIM_MAP_VIEW='0', LSSIM_MAP_AT='40.9047,-73.7567', LSSIM_GRID=grid)
            # names still find their places for a second after the keys go: tap when
            # the picture is the one `where` read, 30 frames on
            keys = '~20,+x,~10' + (',~30,'+tap+',~20' if select else '') + extra
            view = subprocess.check_output([exe, 'map', '-A','40','-f','30','-d','-x',keys,
                                            '-o',Path(tmp)/'view.bmp'], env=env, text=True, cwd=tmp,
                                           stderr=subprocess.STDOUT)
            assert '0 overlaps' in view and 'NO FIX' not in view
            return view
        # the name's own cell: where it stands depends on what else is on the map
        def where(scene, word, select=False):
            for line in replay(scene, select).splitlines():
                m = re.match(r'\s*(\d+) (.*)', line)
                at = m and re.search(r'(?<!-)'+re.escape(word)+'(?!-)', m[2])    # not the card's title
                if at: return f"{at.start()+1}:{m[1]}"
            raise AssertionError((grid, scene, word))
        tap = where(1, 'T-BEAM')
        card = replay(1, True)
        assert 'BLE 17B1' in card and 'WiFi dBm -71.00' in card and 'Error 59 ft' in card
        assert 'Unverified' in card and 'DONE' in card and 'SQ7700' in card
        tap = where(2, '+3 NODES')
        assert 'reports here' in replay(2, True)
        tap = where(3, 'T-BEAM')
        assert 'STALE' in replay(3, True)

        tap = where(2, '+3 NODES')
        second = where(2, 'reports here', True)    # on the card: the next report
        assert 'RIDGE MC' in replay(2, True, ','+second+',~10')
