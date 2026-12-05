"""BLE EXPLORER (store app): quality-of-life checks (lssim). The names line
counts once, NOTIFY headings sit over their columns, save messages keep the
file name whole, the security word shows on narrow headers, keys that cannot
act say why."""
import os
from pathlib import Path
import subprocess
import sys

exe = str(Path(sys.argv[1]).resolve())
bench = Path(__file__).resolve().parents[1]
out = Path(os.environ.get('LSSIM_TEST_OUT', bench / "build-blocks/ble-explorer-qol"))
out.mkdir(parents=True, exist_ok=True)
base = {k: v for k, v in os.environ.items() if not k.startswith(("LSSIM_", "LAPSIM"))}


def grid(name, script, frames, *args, **env):
    return subprocess.check_output([exe, "lap", "-A", "40", "-f", str(frames), "-d", *args, "-o", str(out / (name + ".bmp"))],
                                   env={**base, "LAPSIM": "ble_explorer", "LAPSIM_SCRIPT": script, **env},
                                   text=True, cwd=out, stderr=subprocess.DEVNULL)


def rows(g):
    return [line[4:] for line in g.splitlines()[2:] if line[:4].strip().isdigit()]


# FLOWS: lap_ids_state already ends with the counts; they appear once.
g = grid("flows", "10:key=c;80:key=f", 140)
assert g.count("yours") == 1 and "0 de," not in g, g
print("PASS the names line counts once")

# NOTIFY: '#' over the slot digit, HANDLE ending over the handle; the empty line fits.
r = rows(grid("notify", "10:key=c;80:key=@down;85:key=n;300:key=@right", 340))
head = next(l for l in r if "TIME" in l and "HANDLE" in l)
data = next(l for l in r if "Battery Level" in l and l.lstrip("|").strip()[:1].isdigit())
assert head.index("#") == data.index(" 1 ") + 1, (head, data)
assert head.index("HANDLE") + len("HANDLE") == data.index(" 3 ") + 2, (head, data)
g = grid("notify-empty", "10:key=c", 120)
assert "None yet: pick a value in GATT, press NOTIFY." in g, g
print("PASS NOTIFY columns line up")

# Saving and saved keep the whole file name, portrait and landscape.
name = "gatt-060504030201-20261023-120000.json"
assert "Saving " + name in grid("saving", "10:key=c;80:key=@right;81:key=s", 82)
assert "Saved " + name in grid("saved", "10:key=c;80:key=@right;81:key=s", 140)
assert "Saved " + name + " (573 bytes)" in grid("saved-land", "10:key=c;80:key=@right;81:key=s", 140, "-l")
print("PASS save names the file whole")

# The security word leads the link: handheld header and landscape GATT line.
g = grid("open", "10:key=c", 120)
assert "table complete  open  mtu" in g, g
pair = "10:key=c;80:key=p;90:dialogpick=0;150:dialogpick=1"
assert "locked+checked+kept" in grid("paired", pair, 260)
assert "locked+checked+kept|" in grid("paired-land", pair, 260, "-l")
print("PASS pairing shows on narrow headers")

# Keys with nothing to act on say why.
assert "Slot 1 is not connected" in grid("x-none", "10:key=x", 40)
assert "Bluetooth not fitted on this board" in grid("noble", "10:key=c", 40, LAPSIM_HW="wifi,imu,sd")
assert "Not paired" in grid("pair-cancel", "10:key=c;80:key=p;90:dialogcancel", 100)
print("PASS silent keys say why")
