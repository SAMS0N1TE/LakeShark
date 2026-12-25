"""Bare ground over a downloaded cell is open country, not "NO TILES HERE"."""
from pathlib import Path
import os, subprocess, sys, tempfile
from map_seen import seen
root=Path(__file__).resolve().parents[2]
exe=Path(sys.argv[1]).resolve();cells=Path(sys.argv[2]).resolve()
if not cells.is_dir(): sys.exit(f'no map cells in {cells}: test_cartocore_cells_fixture makes them (ctest does it first)')
def run(centre):
    env={k:v for k,v in os.environ.items() if not k.startswith('LSSIM_')}
    env.update(LSSIM_CELLS=str(cells),LSSIM_CARTOCORE='picture',LSSIM_CARTO_CENTER=centre,LSSIM_CARTO_ZOOM='15')
    with tempfile.TemporaryDirectory(prefix='map-country-') as tmp:
        p=subprocess.run([str(exe),'map','-d','-f','14','-o',str(Path(tmp)/'out.bmp')],
                         cwd=root/'bench',env=env,text=True,capture_output=True,check=True)
    return p.stdout+p.stderr
# the same cell has roads further north, so the reader works and the ground below is really bare
seen(run('40.8055,-73.8061'))
# inside cell 8-75-96 of the fixture, where it has nothing to draw at z15
text=run('40.3633,-73.8117')
assert ', 0 with something in them' in text,text
assert 'carto open /sdcard/maps/cells/' in text and '40.36330, -73.81170' in text,text
assert 'NO TILES HERE' not in text,text
# one cell south, which the fixture does not hold: still a missing map
text=run('39.3131,-73.8117')
assert 'NO TILES HERE' in text,text
print('PASS: empty ground in a downloaded cell is not reported as a missing map')
