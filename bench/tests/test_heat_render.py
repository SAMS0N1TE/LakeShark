"""Real braille layer in the field renderer, including control and bin taps."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile

exe=Path(sys.argv[1]).resolve()
with tempfile.TemporaryDirectory() as scratch:
    def draw(scene,grid='120x45',tap='',quiet=True):
        env={k:v for k,v in os.environ.items() if not k.startswith("LSSIM_")}
        env.update(LSSIM_MAP_AT="40.9047,-73.7567",LSSIM_MAP_ZOOM="13",
                   LSSIM_MAP_ENTRY_ZOOM="13",LSSIM_MAP_VIEW="0",LSSIM_GRID=grid,
                   LSSIM_HEAT=str(scene),LSSIM_MAP_FRAMES="1")
        if quiet:
            env["LSSIM_MAP_QUIET"]="1"
        bmp=Path(scratch)/"map.bmp"
        log=subprocess.check_output([exe,"map","-A","40","-f","30","-d","-x",
            "~20,+x,~20"+(tap or ',~5'),"-o",bmp],env=env,stderr=subprocess.STDOUT,text=True)
        assert "v=FLD" in log and "z=13" in log and "0 overlaps" in log
        if scene:
            assert all(w in log for w in ("1 h","24 h","7 d","30 d"))
        return log,bmp.read_bytes()

    base,blank=draw(0)
    first,day=draw(1)
    second,week=draw(2)
    assert "Wi-Fi" in first and "-100 ... -40 dBm" in second
    assert "New Rochelle" in second and "Pelham Manor" in second
    assert second.count("#")>first.count("#")>base.count("#")
    assert blank!=day and day!=week and week==draw(2)[1]
    assert "n6  mean -88  max -86" in draw(2,tap=",56:6,~5")[0]
    assert draw(2,tap=",4:3,~5")[0].count("#")<first.count("#")
    assert draw(2,tap=",14:4,~5")[1]==day
    assert draw(2,tap=",37:3,~5")[1]!=week
    air=draw(3)[0]
    assert "ADS-B" in air and " readings in " in air
    assert "LoRa 915" in draw(4)[0]
    for grid in ["52x70","118x31","120x45"]:
        log,bmp=draw(2,grid,quiet=False)
        # Under the legend an aircraft is a mark at its edge with a count.
        assert "SQ7700" in log and ("UAL442" in log or "1 AIR" in log)
