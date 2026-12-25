"""Independent checks of the raw route, the board preload and traffic."""
from collections import Counter, defaultdict
from pathlib import Path
import csv
import json
import math
import sys


def read_initializer(name):
    return [json.loads('['+line.strip()[1:-2]+']')
            for line in (Path(__file__).resolve().parents[1]/name).read_text().splitlines()
            if line.strip().startswith('{')]


root = Path(sys.argv[1])
scene = json.loads((root/'replay.json').read_text())
air = read_initializer('nyc_air.inc')
assert len(air) == len(scene['air']) == 150 and len({row[0] for row in air}) == 150
assert [sum(row[0].startswith(a) for row in air) for a in ('JFK','LGA','EWR')] == [46]*3
assert sum(row[-1] for row in air) == 10 and [row[0] for row in air[-2:]] == ['N55EM','UAL442']
mesh = read_initializer('nyc_mesh.inc')
assert len(mesh) == 60 and sum(row[3] for row in mesh) == 55
assert any(row[4] for row in mesh) and any(row[5] > 900 for row in mesh)
assert len(scene['reporters']) == 10 and Counter(row[0] for row in scene['weather']) == {
    'WX1':5, 'APRS':6, 'LR433':1, 'LR915':1}
assert '036061' in scene['same'] and scene['radar']['product']==63
counts = Counter()
bins = defaultdict(list)
with (root/'drive.csv').open() as stream:
    rows = csv.reader(stream)
    next(rows)
    for r in rows:
        t,lat,lon,kind,rssi = map(int,r)
        assert 406000000<lat<408500000 and -740500000<lon<-737500000
        counts[(1800000000-t)//86400,kind] += 1
        x = math.floor((lon/1e7+180)/360*131072)
        y = math.floor((.5-math.asinh(math.tan(math.radians(lat/1e7)))/(2*math.pi))*131072)
        bins[x,y,kind,t//3600].append((t,rssi))
assert counts==Counter({(day,kind):7000 for day in range(7) for kind in (1,2,3)})
preload = read_initializer('nyc_drive.inc')
assert len(preload)==len(set(map(tuple,preload))) and len(preload)>=1000
for x,y,kind,last,n,total,peak in preload:
    r = bins[x,y,kind,last//3600]
    assert len(r)==n and r[-1][0]==last and sum(v for t,v in r)==total and max(v for t,v in r)==peak
print('NYC replay verified,',sum(counts.values()),'sightings,',len(preload),'exact hourly aggregates')
