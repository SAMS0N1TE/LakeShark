"""A view CartoCore cannot draw: said once, shown on the screen, retried slowly."""
from pathlib import Path
import os, subprocess, sys, tempfile
from map_seen import seen
root=Path(__file__).resolve().parents[2]
exe=Path(sys.argv[1]).resolve();cells=Path(sys.argv[2]).resolve()
if not cells.is_dir(): sys.exit(f'no map cells in {cells}: test_cartocore_cells_fixture makes them (ctest does it first)')
env={k:v for k,v in os.environ.items() if not k.startswith('LSSIM_')}
env.update(LSSIM_CELLS=str(cells),LSSIM_CARTOCORE='picture',LSSIM_CARTO_CENTER='40.8055,-73.8061',
           LSSIM_CARTO_ZOOM='14',LSSIM_CARTO_FAIL_ZOOM='13')
def run(script):
    with tempfile.TemporaryDirectory(prefix='map-failed-') as tmp:
        p=subprocess.run([str(exe),'map','-d','-f','10','-o',str(Path(tmp)/'out.bmp'),'-x',script],
                         cwd=root/'bench',env=env,text=True,capture_output=True,check=True)
    return seen(p.stdout+p.stderr)

zoom_out = 'S25:69>25:47,19:55,32:67'  # Open the tray, ZOOM-, HIDE.
zoom_in = 'S25:69>25:47,6:55,32:67'
# z14 draws; ZOOM- to z13, which never does. Over 50 s: one line on the console
# (it was one every 5 s for as long as MAP stayed open) and a notice over the
# old picture, which used to sit there frozen and unexplained.
text=run(zoom_out+',=3000,~4,=20000,~4,=27000,~4')
assert text.count('carto MAP: failed step=picture')==1,text
assert ' z13 ' in next(line for line in text.splitlines() if 'failed step=picture' in line),text
assert 'TOO MUCH MAP TO DRAW AT THIS ZOOM: ZOOM IN' in text,text
# zooming back in is a new request: it draws and the notice goes
text=run(zoom_out+',=3000,~4,'+zoom_in+',=3000,~6')
assert text.count('carto MAP: failed step=picture')==1 and 'TOO MUCH MAP' not in text,text
print('PASS: a failed view is reported once, explained on screen and cleared by the next view')
