"""Exercise PAGERS in headless lssim. Pass a source-built host or a Studio host + DLL."""
import argparse
import gzip
import json
import os
from pathlib import Path
import subprocess
import tempfile

import make_fixtures as gen

def run(exe, dll, cwd, script, frames, landscape=False):
    env = dict(os.environ,LAPSIM="pagers",LAPSIM_SCRIPT=script,LAPSIM_CONSENT="grant")
    for key in ("LAPSIM_DLL","LSSIM_FRAMES","LAPSIM_RADIO"):
        env.pop(key,None)
    if dll:
        env["LAPSIM_DLL"] = str(dll.resolve())
    flags = ["-l"] if landscape else []
    result = subprocess.run([str(exe.resolve()),"lap","-A","40","-f",str(frames),"-d",*flags],
                            cwd=cwd,env=env,capture_output=True,text=True,errors="replace",check=True)
    return result.stdout

def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("exe",type=Path)
    p.add_argument("--dll",type=Path)
    args = p.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        d = Path(tmp)
        target = d/"sdcard/apps_data/pagers/fixture.lsr"
        log = d/"sdcard/pagers/messages.jsonl"
        # Two messages addressed to the same pager. Include JSON punctuation.
        g = gen.pocsag(message='TABLE "8" \\ OK')
        gen.replay(target, g + gzip.decompress((gen.HERE/"pocsag.iq16.gz").read_bytes()))
        grid = run(args.exe,args.dll,d,"3:key=r;600:key=v",680)
        assert "Replay complete" in grid and "TABLE READY" in grid, grid
        assert grid.index("TABLE READY") < grid.index('TABLE "8"'), grid
        rows = [json.loads(s) for s in log.read_text().splitlines()]
        assert [r["text"] for r in rows] == ['TABLE "8" \\ OK',"TABLE READY"], rows
        assert all(r["capcode"] == gen.CAP and r["hz"] == gen.FREQ and
                   r["bps"] == 1200 and r["function"] == 3 and r["type"] == "A" and
                   r["source"] == "synthetic" and r["time"] for r in rows), rows
        # Reopen with an existing log and folder. Check the FLEX result appends.
        gen.replay(target, gzip.decompress((gen.HERE/"flex.iq16.gz").read_bytes()))
        grid = run(args.exe,args.dll,d,"3:key=r;600:key=v;610:key=v",680,landscape=True)
        assert "Capcode" in grid and "123456" in grid and "FLEX" in grid, grid
        all_rows = [json.loads(s) for s in log.read_text().splitlines()]
        assert all_rows[:2] == rows and len(all_rows) == 3
        f = all_rows[-1]
        assert (f["text"],f["protocol"],f["bps"],f["levels"],f["function"],f["capcode"]) == (
            "GATE OPEN","FLEX",6400,4,5,gen.CAP), f
        # Live simulator tone: advance through quiet channels with zero pages.
        grid = run(args.exe,args.dll,d,"1:radio=sim",260)
        assert "AUTO" in grid and "Pages 0" in grid, grid
        assert ">929.6125" not in grid, grid
        # MANUAL holds the starting frequency through the same quiet input.
        grid = run(args.exe,args.dll,d,"5:key=m",260)
        assert "MANUAL" in grid and ">929.6125" in grid, grid
        print("PASS: replay, JSONL append/escaping, newest-first messages, capcodes, AUTO and MANUAL")

if __name__ == "__main__":
    main()

