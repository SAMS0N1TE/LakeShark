"""LAN SCAN, NET DIAG, THROUGHPUT (store apps): quality-of-life checks (lssim).
No network names where to join; the interface in use is named; a cut port
scan says stopped; PULSE's key follows PAUSE; INFO reads dBm and Wi-Fi apart
from the active port; DISCOVER stopped by hand says so; a THROUGHPUT failure
keeps its reason; START with no server asks for one.

Every run drops UDP sends (udpdrop=1) and opens no listener: THROUGHPUT's
failures come from no network or a .invalid name, which lssim answers
without touching the host's network."""
import os
from pathlib import Path
import shutil
import subprocess
import sys

exe = str(Path(sys.argv[1]).resolve())
bench = Path(__file__).resolve().parents[1]
out = Path(os.environ.get('LSSIM_TEST_OUT', bench / "build-blocks/net-apps-qol"))
base = {k: v for k, v in os.environ.items() if not k.startswith(("LSSIM_", "LAPSIM"))}
NOWIFI = "sd"          # LAPSIM_HW: no Wi-Fi fitted


def grid(app, name, script, frames, *args, **env):
    d = out / name                                  # a fresh card each run: THROUGHPUT keeps settings
    shutil.rmtree(d, ignore_errors=True)
    d.mkdir(parents=True)
    return subprocess.check_output([exe, "lap", "-A", "40", "-f", str(frames), "-d", *args, "-o", str(d / "shot.bmp")],
                                   env={**base, "LAPSIM": app, "LAPSIM_SCRIPT": "0:udpdrop=1;" + script, **env},
                                   text=True, cwd=d, stderr=subprocess.DEVNULL)


# ---- LAN SCAN -------------------------------------------------------------
g = grid("lan_scan", "ls-nowifi", "", 120, LAPSIM_HW=NOWIFI)    # the first scan waits 3 s for a link
assert "No network: join Wi-Fi in LINK (W)" in g and "Join Wi-Fi in LINK (W), then SCAN." in g, g
assert "PING 0/0" in g and "0/-1" not in g and "NO NET" in g and "READY" not in g, g
g = grid("lan_scan", "ls-nowifi-late", "", 300, LAPSIM_HW=NOWIFI)
assert " NO NETWORK " in g.splitlines()[2 + 6], g           # the title, once the note has gone
assert "Nothing to save yet: SCAN first" in grid("lan_scan", "ls-save-none", "50:key=w", 60, LAPSIM_HW=NOWIFI)
print("PASS LAN SCAN with no network names LINK, counts 0/0")

assert "MAP  6 hosts  via Wi-Fi" in grid("lan_scan", "ls-via", "", 700)
print("PASS LAN SCAN names the port it swept")

cut = "700:key=@down;702:key=@down;704:key=p;730:key=@esc;735:key=@down;737:key=p;1400:key=@esc;1402:key=@up;1404:key=h"
g = grid("lan_scan", "ls-ports-cut", cut, 1420)
assert "HOST 192.0.2.3" in g and "stopped: PORTS again" in g and "30/30 scanning" not in g, g
print("PASS LAN SCAN: a port scan cut short says stopped")

# ---- NET DIAG -------------------------------------------------------------
g = grid("net_diag", "nd-down", "1:netdown=1", 60)
assert "PULSE  NO NETWORK" in g and "PAUSE" in g and "No network: join Wi-Fi in LINK (W)" in g, g
assert "PULSE  HELD" not in g, g
g = grid("net_diag", "nd-held", "20:key=s", 60)
assert "PULSE  HELD" in g and " RUN " in g, g
assert "PULSE  LIVE" in grid("net_diag", "nd-live", "", 60)
print("PASS NET DIAG: PULSE's key and title follow PAUSE")

g = grid("net_diag", "nd-info", "5:key=8", 40)
assert "Using     Wi-Fi" in g and "Wi-Fi     SIM WLAN" in g and "-42 dBm |" in g and "-42 dB |" not in g, g
g = grid("net_diag", "nd-info-nowifi", "5:key=8", 40, LAPSIM_HW=NOWIFI)
assert "Using     -" in g and "Wi-Fi     not fitted" in g, g
print("PASS NET DIAG: INFO names the port in use, Wi-Fi apart, dBm")

assert "Stopped after 0 s: 1 device" in grid("net_diag", "nd-disc-stop", "5:key=5;10:key=s", 40)
assert "1 device answered in" in grid("net_diag", "nd-disc-done", "5:key=5", 400)
print("PASS NET DIAG: DISCOVER stopped by hand says so")

# ---- THROUGHPUT -----------------------------------------------------------
g = grid("throughput", "tp-idle", "", 30)
assert "iperf2 server  via Wi-Fi" in g and "(tap to set, port 5001)" in g and "no samples yet" in g, g
assert "iperf2 server (host or host:port)" in grid("throughput", "tp-start-empty", "5:key=s", 20)
print("PASS THROUGHPUT names the port; START with no server asks for one")

g = grid("throughput", "tp-nonet", "1:netdown=1;5:key=e;8:dialogtext=127.0.0.1:5001;15:key=s", 300)
assert "iperf2 server  no network" in g and "FAILED" in g and "No network: join Wi-Fi in LINK (W)" in g, g
g = grid("throughput", "tp-name", "5:key=e;8:dialogtext=nowhere.invalid;10:key=u;15:key=s", 400)
rows = g.splitlines()
assert "FAILED" in g and any(r[4:].strip() == "Name not found" for r in rows), g     # under the graph, after 8 s
print("PASS THROUGHPUT keeps why it failed")
