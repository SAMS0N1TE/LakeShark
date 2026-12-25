"""Offline NYC weather replay, using the real MAP worker and overlay picker."""
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

exe,root = map(lambda x: Path(x).resolve(),sys.argv[1:])
product=json.loads((root/'replay.json').read_text())['radar']
packed=[]
for line in (Path(__file__).resolve().parents[1]/'nyc_radar.inc').read_text().splitlines()[1:]:
    row=list(map(int,line.strip(' {},').split(',')))
    assert row[0]==len(row)-1
    packed.append(row[1:])
assert packed==product['apdu']
missing=[]
for p in packed:
    assert p[:2]==[0,252] and sum(1+(x>>3) for x in p[7:])==128
    if p[2:4]!=[76,32]:
        missing.append(((p[4]&15)*65536+p[5]*256+p[6])//450)
assert missing==[product['missing_row']]

def replay(scene,grid,full,keys='~30,+x,~40',look=0,imperial=False):
    z=[0,12,11,10,10,11,11][scene]
    env={k:v for k,v in os.environ.items() if not k.startswith('LSSIM_')}
    xy="40.7549,-73.9840"
    env.update(LSSIM_NYC='1' if full else '2',LSSIM_MAP_AT=xy,LSSIM_GPS_AT=xy,LSSIM_HOME=xy,
               LSSIM_GRID=grid,LSSIM_WX=str(scene),LSSIM_CARTO_NO_EMBEDDED='1',LSSIM_MAP_FRAMES='1',
               LSSIM_MAP_ENTRY_ZOOM=str(z),LSSIM_MAP_ZOOM=str(z),LSSIM_CARTO_DIR=tmp,LSSIM_CELLS=str(root))
    if not imperial: env['LSSIM_UNITS']='m'
    if look==5:
        env['LSSIM_MAP_VIEW']='0'
    else:
        env.update(LSSIM_MAP_SOURCE='1',LSSIM_MAP_LOOK=str(look))
    result=subprocess.run([exe,'map','-m',root/'midtown.pmtiles','-A','40','-f','30','-x',keys,
                           '-d','-o',Path(tmp)/'frame.bmp'],env=env,stdout=subprocess.PIPE,
                          stderr=subprocess.STDOUT,text=True,timeout=30)
    s=result.stdout
    rows=re.findall(r'^mf .*',s,re.M)
    assert result.returncode==0 and rows and f' z={z} ' in rows[-1] and 'pend=0 ' in rows[-1]
    assert 'SIM   ' in s and 'Waiting for current view' not in s,(scene,grid,s[-800:])
    assert '0 overlaps' in s and 'failed step' not in s
    if look!=5:
        assert '0 broken cells/plates' in s and 'catalog.ccm' in s
    if full:
        assert all(k in s for k in ('N55EM','SQ7700','UAL442')),(scene,grid,s[-600:])
    return s

expected=[
    ('Weather: 13 stations',),
    ('New York County','036061','Severe thunderstorm warning','19:30 UTC','1/1'),
    ('FIS-B','8m old','not received','not for warnings'),
    ('FIS-B','8m old','5  10  20 km','not for warnings'),
    ('MSL pressure','Spread','NYWX','hPa'),
    ('Temperature','Spread','Centre estimate')]
with tempfile.TemporaryDirectory() as tmp:
    for grid in ('52x70','118x31','120x45'):
        for full in (False,True):
            for scene,words in enumerate(expected,1):
                log=replay(scene,grid,full)
                assert all(word in log for word in words),(scene,grid,words,log[-700:])
    for look in (0,1,2,3,4,5):
        log=replay(3,'120x45',True,keys='~30,+x,~40,@right,~30,@left,~40',look=look)
        assert 'not for warnings' in log
    # a tap on a station, on its dot or on the value beside it, opens its card
    # with what was measured and where it came from; readings are never from the future
    first=replay(1,'52x70',False)
    rows=dict((int(m[1]),m[2]) for m in re.finditer(r'^\s*(\d+) (.*)$',first,re.M))
    y,x=next((y,r.index('15.6 C')) for y,r in rows.items() if y>40 and '15.6 C' in r)
    for at in (x-1,x+4):
        log=replay(1,'52x70',False,keys='~30,+x,~40,%d:%d,~10'%(at,y))
        assert all(word in log for word in ('NYWX05','APRS WEATHER','HUMIDITY','hPa','FROM YOU')),(at,y,log[-3000:])
        assert ' 0 s ago' in log and 'days ago' not in log,log[-3000:]
    miles=[
        ('Weather: 13 stations',' F'),
        ('New York County',),
        ('not received',),
        ('5  10  20 mi','Echo within'),
        ('MSL pressure','inHg MSL'),
        ('Temperature',' F')]
    for scene,words in enumerate(miles,1):
        log=replay(scene,'52x70',False,imperial=True)
        assert all(word in log for word in words),(scene,words,log[-700:])
        assert ' km' not in log.split('FIS-B')[-1][:200] and 'hPa' not in log,(scene,log[-700:])
print('NYC weather passed 36 stationary, 6 moving and 2 station replays')
