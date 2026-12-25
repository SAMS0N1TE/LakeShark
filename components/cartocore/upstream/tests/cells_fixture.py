"""Deterministic six-cell fixture with geometry/labels/terrain across a corner.

The cells lie at the corner of z8 tile 75/96, where the host tests and the simulator look. Each tile has
a named road and one through its corners. At z9..z13, and at z14 away from the corner, there are tiles
only round PLACES, and those have streets too. Everything else is bare ground, and tests use it as that."""
import sys
from pathlib import Path
import struct
import zstandard as zstd
sys.path.insert(0,str(Path(__file__).resolve().parents[1]/'tools'))
from build_cells import write_map
root=Path(sys.argv[1]);root.mkdir(parents=True,exist_ok=True)
header=bytearray(64);header[:8]=b'CTILE1\0\0';struct.pack_into('<I',header,8,7)
struct.pack_into('<4i',header,12,-770000000,390000000,-710000000,430000000);struct.pack_into('<I',header,36,21)
# One line crossing both tile edges, with a label that repeats in neighboring tiles, and one from corner to corner.
name=b'Crossing Road'
crossing=(13,1,128,128,[(-8,100),(128,128),(264,100)])
corners=(13,0,128,128,[(-8,-8),(264,264)])
def pack(roads):
    """One tile: (class, named, label x, label y, points) for each road, in class order."""
    roads=sorted(roads,key=lambda r:r[0]);n=len(roads);points=sum(len(r[4]) for r in roads)
    paths=200+8+40*n;head=bytearray(200);head[:4]=b'CT3\0'
    struct.pack_into('<7I',head,4,1,n,n,points,200,208,paths)
    for cls in range(1,22):struct.pack_into('<II',head,32+(cls-1)*8,sum(r[0]<cls for r in roads),sum(r[0]==cls for r in roads))
    features=runs=b'';px=[];py=[];at=0
    for i,(cls,named,lx,ly,pts) in enumerate(roads):
        xs,ys=zip(*pts)
        features+=struct.pack('<BBBBIIIii4hII',cls,2,4,0,named,i,1,lx,ly,min(xs),min(ys),max(xs),max(ys),0,0)
        runs+=struct.pack('<II',at,len(pts));at+=len(pts)
        px+=xs;py+=ys
    coords=struct.pack(f'<{2*points}h',*px,*py)      # all x, then all y
    raw=bytes(head)+struct.pack('<II',paths+len(runs)+len(coords),len(name))+features+runs+coords+name
    shade=b'SH1\0\10\10\0\0'+bytes((0x98,0xba))
    tile=b'CT6\0'+struct.pack('<III',len(raw),0,len(shade))+raw+shade
    frame=zstd.ZstdCompressor(compression_params=zstd.ZstdCompressionParameters.from_level(3,window_log=16,write_checksum=1)).compress(tile)
    return tile,b'CZ7\0'+struct.pack('<I',len(tile))+frame
tile,packed=pack([crossing,corners])
# Bends that differ from road to road, so that a picture moved by a whole block does not match itself.
def bend(i,k):return (i*7+k*5+i*k)%5-2
streets=[(14+i%3,0,x,128,[(x+bend(i,k)*(0<k<4),k*64) for k in range(5)]) for i,x in enumerate(range(16,256,32))]
streets+=[(14+i%3,0,128,y,[(k*64,y+bend(i,k)*(0<k<4)) for k in range(5)]) for i,y in enumerate(range(16,256,32))]
streets=pack([crossing,corners]+streets)[1]
# Where the simulator stands, the renderer's checks, a town, and open sea, in z8 tiles.
PLACES=((75.5508,96.0708),(75.7805,96.1791),(75.5145,96.1655),(76.7891,96.1564))
(root/'tile.cz7').write_bytes(packed);(root/'tile.ct6').write_bytes(tile)
# Oversized-window, concatenated, truncated and checksum failures are rejected.
badraw=tile+bytes(200000)
bad=zstd.ZstdCompressor(compression_params=zstd.ZstdCompressionParameters.from_level(3,window_log=18,write_checksum=1)).compress(badraw)
(root/'window.cz7').write_bytes(b'CZ7\0'+struct.pack('<I',len(badraw))+bad)
cells=[(x,y) for x in (74,75,76) for y in (95,96)]
groups={0:[]}
for z in range(8):
    for x,y in sorted({(x>>(8-z),y>>(8-z)) for x,y in cells}):groups[0].append((z,x,y,packed))
for x,y in cells:
    id=1+x*256+y;groups[id]=[(8,x,y,packed)]
for x in ((75<<6)-1,75<<6):
    for y in ((96<<6)-1,96<<6):groups[1+(x>>6)*256+(y>>6)].append((14,x,y,packed))
seen=set()
for z in range(9,15):
    n=1<<(z-8);corner={(75*n-i,96*n-j) for i in (0,1) for j in (0,1)}
    for px,py in PLACES:
        for x in range(int(px*n)-2,int(px*n)+3):
            for y in range(int(py*n)-2,int(py*n)+3):
                cell=(x//n,y//n)
                if cell in cells and (x,y) not in corner and (z,x,y) not in seen:
                    seen.add((z,x,y));groups[1+cell[0]*256+cell[1]].append((z,x,y,streets))
entries=[];alltiles=[]
for id,tiles in groups.items():
    name='overview.ctile' if not id else f'8-{(id-1)//256}-{(id-1)%256}.ctile'
    h,d=write_map(root/name,header,tiles,0 if not id else 8,7 if not id else 14);alltiles+=tiles
    for i in range(len(d)//24):
        r=bytearray(d[i*24:(i+1)*24]);off=struct.unpack_from('<Q',r,12)[0];struct.pack_into('<Q',r,12,((id+1)<<32)|off);entries.append(r)
entries.sort(key=lambda r:(r[0],struct.unpack_from('<II',r,4)))
header[28:30]=bytes((0,14));struct.pack_into('<I',header,32,len(entries));struct.pack_into('<Q',header,48,65538<<32)
(root/'index.cci').write_bytes(header+b''.join(entries));alltiles.sort(key=lambda t:t[:3]);write_map(root/'mono.ctile',header,alltiles,0,14)
print('six cells, overview, v7 decoder and cross-corner fixtures generated')
