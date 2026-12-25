"""Offline MAP benchmark. Run with python bench/nyc_cost.py LSSIM FIXTURE OUTPUT.

Each run contains the same 120-frame pan without aircraft, with the complete
NYC scene, then with the seven-day Wi-Fi history. Logs go beside the CSV.
"""
import csv
import ctypes
import itertools
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile


def simulate(name, zoom, look, orientation, phase, worker=False):
    env = {k:v for k,v in os.environ.items() if not k.startswith('LSSIM_')}
    centre = '40.7549,-73.984'
    env.update(LSSIM_NYC='1' if phase else '2', LSSIM_HOME=centre,
               LSSIM_GPS_AT=centre, LSSIM_MAP_FRAMES='1', LSSIM_MAP_AT=centre,
               LSSIM_MAP_ENTRY_ZOOM=str(zoom), LSSIM_MAP_ZOOM=str(zoom),
               LSSIM_CELLS=str(root), LSSIM_CARTO_DIR=tmp,
               LSSIM_CARTO_NO_EMBEDDED='1', LSSIM_CELLS_MEMORY='1')
    if look == 5:
        env['LSSIM_MAP_VIEW'] = '0'
    else:
        env.update(LSSIM_MAP_SOURCE='1', LSSIM_MAP_LOOK=str(look))
    if phase == 2:
        env['LSSIM_HEAT'] = '2'
    args = [exe, 'map','-m',root/'midtown.pmtiles','-A','40','-f','30','-o',Path(tmp)/'out.bmp']
    if orientation == 'l':
        args.append('-l')
    if worker:
        env.update(LSSIM_CARTO_CENTER=centre,LSSIM_CARTO_PERF='1',LSSIM_CARTOCORE='picture')
        args.append('-d')
    else:
        env['LSSIM_COSTROW'] = name
        args += ['-P','120']
    proc = subprocess.run(args,cwd=Path(__file__).parent,env=env,stdout=subprocess.PIPE,
                          stderr=subprocess.STDOUT,text=True,errors='replace')
    log = proc.stdout
    (logs/(name+'.log')).write_text(log,encoding='utf-8')
    assert proc.returncode == 0 and 'failed step' not in log
    assert look == 5 or 'catalog.ccm' in log
    last = re.findall('^mf .*',log,re.M)[-1]
    assert f' z={15 if worker else zoom} ' in last and 'pic=0 ' not in last, last
    assert ('v=FLD' if look == 5 else 'v=CC') in last
    return log


exe, root, output = (Path(x).resolve() for x in sys.argv[1:])
logs = output.with_suffix('.logs')
logs.mkdir(exist_ok=True,parents=True)
if os.name == 'nt':
    if not ctypes.windll.kernel32.SetProcessAffinityMask(ctypes.c_void_p(-1), 1 << 4):
        raise OSError('Core 4 unavailable')
cases = list(itertools.product(range(6),(8,10,12,15),('p',))) + [(4,10,'l')]
with tempfile.TemporaryDirectory() as tmp, output.open('w',newline='') as f:
    writer = csv.writer(f)
    writer.writerow('run look z o phase draw present placed dropped mapplaced mapdropped psram maxlost fallback hash'.split())
    for i in range(5):
        for look,z,o in cases:
            for phase in range(3):
                log = simulate(f'{look}-{z}-{o}-{phase}-{i}',z,look,o,phase)
                a,b,c,d = map(int,re.search(r'NYC labels live (\d+)/(\d+) map (\d+)/(\d+)',log).groups())
                draw,present,h = re.search(r'draw_p95 (\d+) .*?pres_p95 (\d+).*?hash (\w+)',log).groups()
                writer.writerow([i,look,z,o,phase,draw,present,a,b-a,c,d-c,re.search(r'PSRAM peak (\d+)',log)[1],
                                 max(map(int,re.findall(r' lost=(-?\d+)',log))),
                                 max(map(int,re.findall(r' under=(\d+)',log))),h])
                f.flush()
        log = simulate(f'worker-{i}',12,4,'p',1,worker=True)
        print(re.search(r'^ z15 .*\(n=16\)',log,re.M)[0],flush=True)
