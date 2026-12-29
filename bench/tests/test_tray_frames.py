"""Replay raw touch strokes and inspect pixels delivered to the panel."""
import argparse
from collections import defaultdict
import json
import os
from pathlib import Path
import re
import struct
import subprocess

import numpy as np
from PIL import Image

HEADER=struct.Struct("<5I")
PERF=struct.Struct("<4sHHII")
STROKES={
    "slow":[(16667,460-i*8,1) for i in range(21)],
    "flick":[(10000,460-i*13,1) for i in range(3)],
    "cross":[(50000,y,1) for y in (460,444,430,415,409,414,403,417,408,416,403,412,391,325)],
    "half":[(16667,460-i*8,1) for i in range(9)]+[(50000,396,1)]*3,
}
APPS={"fm":"3","map":"","music":""}


def panel_frames(trace, count):
    """Apply the batches in scan order, including any intermediate update."""
    data=memoryview(trace.read_bytes())
    transfers=defaultdict(list)
    canvas=None
    cursor=0
    while cursor<len(data):
        tick,w,h,y0,y1=HEADER.unpack_from(data,cursor)
        cursor+=HEADER.size
        assert 0<=y0<y1<=h and (w,h)==(480,480)
        length=w*(y1-y0)*2
        row=np.frombuffer(data[cursor:cursor+length],dtype="<u2").reshape(y1-y0,w)
        transfers[tick].append((y0,y1,row))
        cursor+=length
        if canvas is None:canvas=np.zeros((h,w),dtype="<u2")
    frames=[]
    for i in range(count+1):
        for y0,y1,row in transfers[i]:
            canvas[y0:y1]=row
        if i: frames.append(canvas.copy())
    return np.array(frames),[len(transfers[i]) for i in range(1,count+1)]


def timings(path,count):
    data=path.read_bytes()
    times=[]
    cursor=0
    while True:
        cursor=data.find(b"LSPF",cursor)
        if cursor<0:break
        _,cols,rows,draw,present=PERF.unpack_from(data,cursor)
        if 20<=cols<=144 and 12<=rows<=120:
            times.append((draw+present)/1000)
            cursor+=93+cols*rows*4
        else:cursor+=4
    assert len(times)>=count, len(times)
    return times[-count:]


def intermittent_lights(plane, mask):
    """A dark pixel between two frames that illuminate the same pixel."""
    return int((plane[:-2]&~plane[1:-1]&plane[2:]&mask).sum())


def fringe_pixels(light, amber, points, samples, cw, ch, ox, oy, app, stage):
    """Register each frame on the moving edge before testing its pixels.

    A reversal can uncover a black part of the app where a bar was drawn.
    That is app content motion. The same point on a bar should stay lit
    through the reversal if it is lit on both sides of that frame.
    """
    result=[]
    phase=(np.arange(light.shape[2])-ox)%cw
    bars=(phase>=2)&(phase<cw-2)
    for i,(_,finger,down) in enumerate(points):
        if not down or i<3: continue
        distance=points[1][1]-finger
        if distance<14: continue
        if app=="music":
            edge=480-distance+(12 if stage=="scan" else 25)
        else:
            bottom,height=samples[i][6],samples[i][5]
            edge=oy+bottom*ch-min(distance,height*ch)
        if not 10<=edge<=480:continue
        result.append((i,light[i,edge-8:edge-2],amber[i,edge-8:edge-2]))
    flashes=0
    for a,b,c in zip(result,result[1:],result[2:]):
        if a[0]+1==b[0] and b[0]+1==c[0]:
            flashes+=intermittent_lights(np.stack((a[1],b[1],c[1])),a[2]&c[2]&bars)
    return flashes


def run(sim, app, name, points, folder, stage):
    folder.mkdir(parents=True,exist_ok=True)
    path=folder/"finger.txt"
    path.write_text("".join(f"{dt} 240 {y} {down}\n" for dt,y,down in points))
    env={k:v for k,v in os.environ.items() if not k.startswith("LSSIM_")}
    env.update(LSSIM_RECEIVER="1",LSSIM_FINGERS=str(path))
    cmd=[str(sim),app,"--corep4x","--no-tabs","-f","20","-o",str(folder/"last.bmp")]
    if APPS[app]:cmd+=["-k",APPS[app]]
    if app=="fm":env.update(LSSIM_TRAY_LIVE="1",LSSIM_LR_IQ="1",LSSIM_FM_LR="1")
    # Measure the frame path without the file writes from the pixel capture.
    perf=folder/"times.bin"
    result=subprocess.run(cmd,cwd=folder,env=dict(env,LSSIM_PERF=str(perf)),encoding="utf-8",errors="replace",capture_output=True,timeout=45,check=True)
    vals=timings(perf,len(points))
    (folder/"finger.log").write_text(result.stdout,encoding="utf-8")
    if stage=="scan":
        trace=folder/"scan.bin"
        subprocess.run(cmd,cwd=folder,env=dict(env,LSSIM_PANEL_TRACE=str(trace)),capture_output=True,timeout=45,check=True)
        frames,transfers=panel_frames(trace,len(points))
        # The pixels that only ever hold the app can change naturally on a
        # live waterfall. The coloured fringe has the shared yellow ink.
        red=(frames>>11)&31
        green=(frames>>5)&63
        blue=frames&31
        amber=(red>=20)&(green>=17)&(blue<=11)
        light=(red>=6)|(green>=13)|(blue>=6)
    else:
        subprocess.run(cmd,cwd=folder,env=dict(env,LSSIM_PULL=str(folder)),capture_output=True,timeout=45,check=True)
        frames=np.array([np.array(Image.open(folder/f"{i:03}.bmp").convert("RGB")) for i in range(len(points))])
        amber=(frames[:,:,:,0]>=164)&(frames[:,:,:,1]>=69)&(frames[:,:,:,2]<=89)
        light=frames.max(3)>=48
        transfers=[]
    samples=[list(map(int,l[7:].split())) for l in result.stdout.splitlines() if l.startswith("sample ")]
    _,_,cw,ch,ox,oy=map(int,re.search(r"(?m)^glass (.*)$",result.stdout)[1].split())
    flashes=fringe_pixels(light,amber,points,samples,cw,ch,ox,oy,app,stage)
    last=next(i for i in range(1,len(points)) if not points[i][2])
    release=[s[4] for s in samples[last:last+10]]
    if app!="music":
        assert abs(release[0]-samples[last-1][4])<=1, (app,name,release)
        assert samples[-1][4] in (0,samples[-1][5]), (app,name,samples[-1])
    else:
        assert any(s[2] for s in samples[1:last]), (app,name,"no edge swipe")
    p95=float(np.percentile(vals,95))
    row=dict(p95_ms=round(p95,3),max_ms=round(max(vals),3),dark_single_frames=flashes,
             most_transfers=max(transfers,default=0),release_depth=release,settled=samples[-1][3:9])
    print(app,name,row,flush=True)
    return row


if __name__=="__main__":
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("sim",type=Path)
    p.add_argument("output",type=Path)
    p.add_argument("--baseline",action="store_true")
    p.add_argument("--assert-clean",action="store_true")
    args=p.parse_args()
    output=args.output.resolve()
    stats={}
    for app in APPS:
        for name,stroke in STROKES.items():
            offset=18 if app=="music" else 0
            points=[(33333,460+offset,0),*((dt,y+offset,n) for dt,y,n in stroke)]
            points.extend([(16667,stroke[-1][1]+offset,0)]*16)
            stats[f"{app}/{name}"]=run(args.sim.resolve(),app,name,points,output/app/name,"bitmap" if args.baseline else "scan")
    (output/"stats.json").write_text(json.dumps(stats,indent=2),encoding="utf-8")
    if args.assert_clean:
        assert not any(row["dark_single_frames"] for row in stats.values()),stats
        assert all(row["most_transfers"]<=1 for row in stats.values()),stats

