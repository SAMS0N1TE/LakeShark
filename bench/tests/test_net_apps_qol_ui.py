"""LAN SCAN, NET DIAG, THROUGHPUT (store apps): quality-of-life checks (lssim).
No network names where to join; a network is known again on the next visit; a
cut port scan says stopped; PULSE's key follows PAUSE; INFO reads dBm and Wi-Fi apart
from the active port; DROPS keeps what broke; SITE blames the right one; a THROUGHPUT failure
keeps its reason; START with no server asks for one.

Every run drops UDP sends (udpdrop=1) and opens no listener: THROUGHPUT's
failures come from no network or a .invalid name, which lssim answers
without touching the host's network."""
import os
from pathlib import Path
import shutil
import socket
import subprocess
import sys

exe = str(Path(sys.argv[1]).resolve())
bench = Path(__file__).resolve().parents[1]
out = Path(os.environ.get('LSSIM_TEST_OUT', bench / "build-blocks/net-apps-qol"))
base = {k: v for k, v in os.environ.items() if not k.startswith(("LSSIM_", "LAPSIM"))}
NOWIFI = "sd"          # LAPSIM_HW: no Wi-Fi fitted


def grid(app, name, script, frames, *args, fresh=True, **env):
    d = out / name                                  # a fresh card each run: THROUGHPUT keeps settings
    if fresh:
        shutil.rmtree(d, ignore_errors=True)
    d.mkdir(parents=True, exist_ok=True)
    return subprocess.check_output([exe, "lap", "-A", "40", "-f", str(frames), "-d", *args, "-o", str(d / "shot.bmp")],
                                   env={**base, "LAPSIM": app, "LAPSIM_SCRIPT": "0:udpdrop=1;" + script, **env},
                                   text=True, cwd=d, stderr=subprocess.DEVNULL)


# ---- LAN SCAN -------------------------------------------------------------
g = grid("lan_scan", "ls-nowifi", "", 200, LAPSIM_HW=NOWIFI)    # three seconds are left for a link to come up
assert "NO NETWORK" in g and "Join Wi-Fi in LINK" in g and "0 HERE" not in g, g
assert "Nothing to save yet" in grid("lan_scan", "ls-save-none", "150:key=x", 160, LAPSIM_HW=NOWIFI)
print("PASS LAN SCAN with no network names LINK and lists nobody")

g = grid("lan_scan", "ls-learn", "", 1500)
assert "LEARNING THIS NETWORK, LOOK 1 OF 3" in g and "5 HERE, 0 AWAY" in g and "Raspberry Pi" in g and "NEW" not in g, g
print("PASS LAN SCAN takes a strange network down and calls nobody new")

# the network is known again on the next visit, by its router: the name given is still there, the looks count on
name = "1500:key=n;1520:dialogtext=GATE;1560:key=s"
g = grid("lan_scan", "ls-again", name, 3000)
assert "LOOK 2 OF 3" in g and "GATE" in g, g
g = grid("lan_scan", "ls-again", "", 1500, fresh=False)
assert "NOBODY NEW, 5 HERE, 0 AWAY" in g and "GATE" in g, g
print("PASS LAN SCAN knows the network and its names on the next visit")

cut = "1400:key=@down;1402:key=@down;1404:key=p;1430:key=@esc;1435:key=@up;1437:key=p;1440:key=@esc;1442:key=@down;1444:key=@enter"
g = grid("lan_scan", "ls-ports-cut", cut, 1460)
assert "192.0.2.10" in g and "stopped" in g and "ITS WEEK" in g, g
print("PASS LAN SCAN: a port scan cut short says stopped")

# ---- NET DIAG -------------------------------------------------------------
g = grid("net_diag", "nd-down", "1:netdown=1;5:key=3", 60)
assert "PULSE  NO NETWORK" in g and "PAUSE" in g and "No network: join Wi-Fi in LINK (W)" in g, g
assert "PULSE  HELD" not in g, g
g = grid("net_diag", "nd-held", "5:key=3;20:key=s", 60)
assert "PULSE  HELD" in g and " RUN " in g, g
assert "PULSE  LIVE" in grid("net_diag", "nd-live", "5:key=3", 60)
print("PASS NET DIAG: PULSE's key and title follow PAUSE")

g = grid("net_diag", "nd-info", "5:key=0", 40)
assert "Using     Wi-Fi" in g and "Wi-Fi     SIM WLAN" in g and "-42 dBm |" in g and "-42 dB |" not in g, g
g = grid("net_diag", "nd-info-nowifi", "5:key=0", 40, LAPSIM_HW=NOWIFI)
assert "Using     -" in g and "Wi-Fi     not fitted" in g, g
print("PASS NET DIAG: INFO names the port in use, Wi-Fi apart, dBm")

# a drop is written down with its length and the part that broke, and is still there on the next visit
g = grid("net_diag", "nd-drop", "300:netdown=1;600:netdown=0", 700)
assert "1 DROP TODAY, 12 s: THE WI-FI" in g and "the board lost the link itself" in g, g
g = grid("net_diag", "nd-drop", "", 100, fresh=False)
assert "1 DROP TODAY, 12 s: THE WI-FI" in g, g
g = grid("net_diag", "nd-drop", "20:key=c;30:key=c", 60, fresh=False)
assert "NO DROP TODAY" in g and "none so far" in g, g
g = grid("net_diag", "nd-now", "300:netdown=1", 500)
assert "DOWN NOW: THE WI-FI" in g, g
g = grid("net_diag", "nd-blip", "300:netdown=1;340:netdown=0", 600)
assert "NO DROP TODAY" in g, g
g = grid("net_diag", "nd-nowifi", "", 200, LAPSIM_HW=NOWIFI)
assert "NO NETWORK" in g and "none so far" in g, g            # never joined: nothing dropped
g = grid("net_diag", "nd-names", "100:dnsfail=1", 1500)
assert "DOWN NOW: THE NAMES" in g and "the internet answered, names did not" in g, g
print("PASS NET DIAG: DROPS keeps what broke, how long, and forgets only when told twice")

g = grid("net_diag", "nd-site", "5:key=2;6:key=r;60:key=a;65:dialogtext=nowhere.invalid", 300)
assert "IT IS THE SITE: NO SUCH NAME" in g and "example.org" not in g and "WHERE THE TIME GOES" in g, g
g = grid("net_diag", "nd-site", "5:key=2", 60, fresh=False)
assert "nowhere.invalid" in g, g
with socket.socket() as srv:                                # the call is a real one, to a listener of this test
    srv.bind(("127.0.0.1", 0))
    srv.listen(8)
    here = "127.0.0.1:%d" % srv.getsockname()[1]
    g = grid("net_diag", "nd-site", "5:key=2;6:key=r;60:key=a;65:dialogtext=" + here, 1500, fresh=False)
assert here + " ANSWERS, " in g and "nothing is wrong with it from here" in g, g
print("PASS NET DIAG: SITE tells a wrong name from a broken line and keeps its list")

# ---- THROUGHPUT -----------------------------------------------------------
g = grid("throughput", "tp-idle", "", 30)
assert "NO PLACE MEASURED YET" in g and "a phone on this network" in g and "channel 6" in g, g
assert "iperf2 server (host or host:port)" in grid("throughput", "tp-start-empty", "5:key=u;8:key=s", 20)
g = grid("throughput", "tp-phone", "5:key=s;12:dialogpick=1", 40)
assert "SCAN THIS WITH THE PHONE" in g and "http://192.0.2.2:808" in g, g
assert "The board was not allowed to open its page" in grid("throughput", "tp-no", "5:key=s;12:dialogpick=0", 40)
print("PASS THROUGHPUT shows the level here and a code for the phone; iperf2 with no server asks for one")

g = grid("throughput", "tp-nonet", "1:netdown=1;5:key=e;8:dialogtext=127.0.0.1:5001;15:key=s", 300)
assert "no network" in g and "FAILED" in g and "No network: join Wi-Fi in LINK (W)" in g, g
g = grid("throughput", "tp-name", "5:key=e;8:dialogtext=nowhere.invalid;10:key=u;15:key=s", 400)
rows = g.splitlines()
assert "FAILED" in g and any(r[4:].strip() == "Name not found" for r in rows), g     # under the graph, after 8 s
print("PASS THROUGHPUT keeps why it failed")
