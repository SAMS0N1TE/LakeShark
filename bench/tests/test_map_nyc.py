"""Targeted MAP acceptance using local NYC files only.

Run with the lssim executable and directory containing catalog.ccm, overview,
8-75-96, its detail file, and midtown.pmtiles from nyc_field.py.
"""
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
from map_seen import seen


def replay(grid, zoom, look, mode=1, heat=0, obs=0, tap=None, events=None, **flags):
    env = {k:v for k,v in os.environ.items() if not k.startswith("LSSIM_")}
    centre = '40.7549,-73.9840'
    env.update(LSSIM_NYC=str(mode), LSSIM_GRID=grid, LSSIM_MAP_FRAMES='1',
               LSSIM_CELLS=str(root), LSSIM_CARTO_DIR=tmp, LSSIM_CARTO_NO_EMBEDDED='1',
               LSSIM_MAP_ZOOM=str(zoom), LSSIM_MAP_ENTRY_ZOOM=str(zoom),
               LSSIM_GPS_AT=centre, LSSIM_HOME=centre, LSSIM_MAP_AT=centre)
    if look == 5:
        env['LSSIM_MAP_VIEW'] = '0'
    else:
        env.update(LSSIM_MAP_SOURCE='1', LSSIM_MAP_LOOK=str(look))
    if heat:
        env['LSSIM_HEAT'] = str(heat)
    if obs:
        env['LSSIM_OBSERVATIONS'] = str(obs)
    keys = '~20,~25' + (','+tap+',~20' if tap else '')
    env.update(flags)
    proc = subprocess.run([exe,'map','-m',root/'midtown.pmtiles','-A','40',
                                   '-f','30','-x',events or keys,'-d','-o',Path(tmp)/'map.bmp'],
                                  text=True,env=env,stdout=subprocess.PIPE,stderr=subprocess.STDOUT)
    log = proc.stdout
    assert proc.returncode == 0, (grid,zoom,look,flags,log[-2000:])
    if look != 5: seen(log)     # FIELD draws the archive itself; pic= below speaks for it
    rows = re.findall('^mf .*',log,re.M)
    assert rows and f' z={zoom} ' in rows[-1] and 'pic=0 ' not in rows[-1]
    assert all(int(v)<150 for v in re.findall(' lost=(-?[0-9]+)',log))
    assert '0 overlaps' in log and 'failed step' not in log
    if look != 5:
        assert 'carto open /sdcard/maps/cells/catalog.ccm' in log
    if mode == 1:
        for tag in ('N55EM','SQ7700','UAL442'):
            assert tag in log, (grid,zoom,look,tag)
    if heat:
        for span in ('1 h','24 h','7 d','30 d'):
            assert span in log
    return log


# Detail against the line before the map revamp (2026-12-23), zoom 8 to 16 at
# Midtown: tiles of the picture drawn from a coarser zoom (1000: all of it) with
# the keys shown and hidden, and the most lost blocks (per mille) on the way.
# A larger map must not bring less detail: none may be above its old number.
# The board's meter reads every second point, and a thin line half a point lower
# then counts as lost; here it reads every point (LSSIM_MF_ALL).
BEFORE = {
    '52x70':  ((0,0,0),(0,0,0),(0,0,0),(0,0,0),(2,2,0),(0,0,0),(0,0,0),(0,0,0),(0,0,0)),
    '118x31': ((0,0,0),(0,0,0),(0,0,0),(0,0,0),(0,2,51),(0,0,0),(0,0,0),(0,0,0),(0,0,0)),
    '120x45': ((0,0,0),(0,0,0),(0,0,0),(0,0,0),(2,6,0),(0,1,34),(0,0,0),(0,0,0),(0,0,0)),
    '164x45': ((0,0,0),(0,1000,244),(1000,1000,0),(0,0,0),(4,1000,11),(0,5,133),(0,0,0),(0,0,0),(0,0,0)),
}


def detail():
    worse = []
    print('grid    zoom  shown hidden lost (before)  memory  tile pool, KB')
    for grid,rows in BEFORE.items():
        for zoom,old in enumerate(rows,8):
            # The recorded pair measures the Classic key rows before and after HIDE.
            # The pull-up keeps one viewport and does not render a second map.
            log = replay(grid,zoom,1,events='~20,+x,~25',LSSIM_MAP_CLASSIC='1',
                         LSSIM_CARTO_COLD='21',LSSIM_CARTO_DECODED='18',LSSIM_MF_ALL='1')
            drawn = re.findall(r'carto host: render z\d+ ok=1 coarse=(\d) degraded=(\d+) arena peak=(\d+) size=\d+ decoded peak=(\d+)',log)
            assert len(drawn) >= 2, (grid,zoom,drawn)
            tiles = [1000 if c=='1' else int(n) for c,n,_,_ in drawn]
            lost = max(0,*map(int,re.findall(' lost=(-?[0-9]+)',log)))
            now = (tiles[0],tiles[-1],lost)
            print(f'{grid:7} z{zoom:<3} {now} {old} {max(int(d[2]) for d in drawn)//1024:6} {max(int(d[3]) for d in drawn)//1024:6}')
            worse += [(grid,zoom,now,old)] if any(a>b for a,b in zip(now,old)) else []
    assert not worse, worse


exe,root = (Path(x).resolve() for x in sys.argv[1:])
with tempfile.TemporaryDirectory() as tmp:
    detail()
    for grid,tap in [('52x70','20:28'),('118x31','53:8'),('120x45','54:15')]:
        for look in range(6):
            for z in (8,10,12,15):
                replay(grid,z,look)
        assert 'Unverified' in replay(grid,12,5,2,obs=1,tap=tap)
        assert '+3 NODES' in replay(grid,12,5,2,obs=2)
        assert 'STALE' in replay(grid,12,5,2,obs=3,tap=tap)
        for scene,tag in enumerate(('Wi-Fi','Wi-Fi',' readings in ','LoRa 915'),1):
            assert tag in replay(grid,13,5,2,heat=scene)
        print(grid, '31 NYC replays passed', flush=True)

    for look in range(5):
        for grid in ('52x70', '118x31', '120x45', '164x45'):
            for crisp in ('0','1'):
                log = replay(grid,10,look,LSSIM_STICKY_FULL='1',LSSIM_MAP_CRISP=crisp)
                assert '0 broken cells/plates' in log
    print('40 NYC saturated history replays passed',flush=True)
    wide = replay('120x45',8,4)
    assert 'Montclair' in wide and 'Mount Kisco' in wide
    assert re.search(r'[1-9]\d* low-priority cells masked',wide)
    print('NYC place priority passed',flush=True)
    drag = 'S48:30>2:30,~45,S2:30>48:30,~45'
    for look in range(5):
        log = replay('52x70',12,look,events='~30,'+','.join([drag]*3)+',~30',
                     LSSIM_CARTO_SLOW_WORKER='1')
        frames = [dict(re.findall(r'(\w+)=(\S+)',row)) for row in log.splitlines() if row.startswith('mf ')]
        start = next(i for i,f in enumerate(frames) if f['pic']!='0' and f['pend']=='0')
        moved = frames[start:]
        assert any(f['off']!='0' for f in moved)
        assert all(f['sw']=='-' and f['v']==moved[0]['v'] and f['pic']!='0' and f['fill']=='0' for f in moved)
        assert moved[-1]['pend']=='0' and moved[-1]['off']=='0'
    print('5 NYC slow worker pans passed',flush=True)
    for grid in ('52x70', '118x31', '120x45'):
        assert 'BLE' in replay(grid,13,5,2,heat=5)
        log = replay(grid,12,4,heat=2,LSSIM_CARTO_COLD='10',LSSIM_CARTO_DECODED='6')
        # Memory for half the view: a few coarse tiles, where the whole picture
        # used to go coarse (120x45 still does in one of its two draws).
        draws = re.findall(r'coarse=(\d) degraded=(\d+) arena peak', log)
        assert draws and all(int(d) <= 8 for _,d in draws), draws
        assert grid == '120x45' or all(c == '0' for c,_ in draws), draws
    print('3 BLE and 3 constrained NYC replays passed',flush=True)
    for lag in ('30','50','300','500'):
        for look in (2,3,4):
            log = replay('120x45',12,look,events='~30,@right,~50,@left,~50',
                         LSSIM_CARTO_LAG_MS=lag, LSSIM_CARTO_COLD='13',LSSIM_CARTO_DECODED='6')
            # A dense tile used to force both stationary views of the default
            # layout to the coarser zoom, even though most tiles fit.
            if look == 4:
                coarse = re.findall(r'carto host: render z12 ok=1 coarse=(\d)', log)
                assert len(coarse) >= 3 and set(coarse) == {'0'}, coarse
            shown = [f for f in log.splitlines() if f.startswith('mf ') and 'pic=0 ' not in f]
            assert 'pend=0 ' in shown[-1] and 'off=0 ' in shown[-1]
            assert all('fill=0 ' in f for f in shown)
    print('12 delayed cell and picture publications passed')
    assert 'AIR 150  MESH 55' in replay('120x45',10,4)
    assert 'AIR 0  MESH 0' in replay('120x45',10,4,2)
    print('2 NYC overlay population checks passed',flush=True)
    # Same-length corrupt catalogs must not become active direct sources.
    # Keep originals outside the simulator's scratch tree.
    import shutil
    import struct
    with tempfile.TemporaryDirectory() as bad:
        dest = Path(bad)
        catalog = (root/'catalog.ccm').read_bytes()
        assert catalog[:7] == b'CCMAPS2'
        for file in root.glob('*.ctile'):
            shutil.copyfile(file,dest/file.name)
        for field,value in ((8,0),(128+48,0),(128+4,1),(128+40,24*1024*1024),(128+44,0)):
            buf = bytearray(catalog)
            struct.pack_into('<I',buf,field,value)
            (dest/'catalog.ccm').write_bytes(buf)
            env = {k:v for k,v in os.environ.items() if not k.startswith('LSSIM_')}
            env.update(LSSIM_CELLS=bad,LSSIM_NYC='2',LSSIM_CARTO_DIR=tmp,LSSIM_CARTO_NO_EMBEDDED='1',
                       LSSIM_MAP_SOURCE='1',LSSIM_MAP_LOOK='4',LSSIM_MAP_AT='40.7549,-73.984',
                       LSSIM_MAP_ENTRY_ZOOM='12',LSSIM_MAP_FRAMES='1',LSSIM_HOME='40.7549,-73.984',
                       LSSIM_GPS_AT='40.7549,-73.984')
            proc = subprocess.run([exe,'map','-A','40','-f','30','-x','~35','-o',dest/'out.bmp'],
                                  env=env,stdout=subprocess.PIPE,stderr=subprocess.STDOUT,text=True)
            assert proc.returncode==0 and 'carto open /sdcard/maps/cells/catalog.ccm' not in proc.stdout
            assert 'mf ' in proc.stdout and 'z=12 ' in proc.stdout
        print('5 malformed NYC catalogs rejected',flush=True)
