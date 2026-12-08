"""SUB-GHZ: the sweep result handlers run on the UI task and keep the bin
table off its stack. Reads GCC's -fstack-usage report for scr_subghz.c, which
bench/CMakeLists.txt asks for."""
from pathlib import Path
import sys

su = sorted(Path(sys.argv[1]).glob("CMakeFiles/lssim.dir/**/scr_subghz.c.su"))
assert su, "no scr_subghz.c.su: is -fstack-usage still set for it?"
frames = {}
for line in su[0].read_text().splitlines():
    where, size, _ = line.split("\t")
    frames[where.rsplit(":", 1)[1]] = int(size)
assert "scan_result_done" in frames, sorted(frames)    # the picker's callback: never inlined away
for fn in ("scan_results_open", "scan_result_done"):   # small enough to inline is small enough
    assert frames.get(fn, 0) < 512, (fn, frames[fn])
print("PASS the sweep result handlers take under 512 B of stack each")
