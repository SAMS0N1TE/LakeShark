"""LINK: the worker's message stays on its own tab, and a board without
Bluetooth says so instead of offering SCAN."""
import os
from pathlib import Path
import subprocess
import sys

exe = str(Path(sys.argv[1]).resolve())
out = Path(os.environ.get('LSSIM_TEST_OUT', Path(__file__).resolve().parents[1] / "build-blocks/link-qol"))
out.mkdir(parents=True, exist_ok=True)
base = {k: v for k, v in os.environ.items() if not k.startswith("LSSIM_")}


def grid(name, *args):
    return subprocess.check_output([exe, "link", "-d", "-f", "6", *args,
                                    "-o", str(out / (name + ".bmp"))], env=base, text=True)


# The fixture's message is about Wi-Fi: it shows on WI-FI, not on REMOTE
# or BLUETOOTH, in either orientation.
TIP = "2 networks saved"
for land in ([], ["-l"]):
    sfx = "-land" if land else ""
    assert TIP in grid("wifi" + sfx, *land)
    for tab in "eb":
        g = grid("tab-" + tab + sfx, *land, "-k", tab)
        assert TIP not in g, g
print("PASS the Wi-Fi message stays on the WI-FI tab")

# The simulator has no Bluetooth: the header and the head panel say it is
# not in this build, rather than offering a SCAN that is dimmed.
for land in ([], ["-l"]):
    g = grid("bt" + ("-land" if land else ""), *land, "-k", "b")
    assert "not in this build" in g and "No Bluetooth in this build" in g, g
    assert "SCAN searches" not in g, g
g = grid("bt-opts", "-k", "bo")
tray = g.split("BLUETOOTH OPTIONS", 1)[1]
assert "No Bluetooth in this build" in g and "Bluetooth unavailable" not in g, g
assert tray.count("not built") == 4 and "not in this" not in tray, g
print("PASS a board without Bluetooth says so")
