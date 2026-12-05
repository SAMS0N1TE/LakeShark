"""BOARD GAMEPAD, MESH LANGUAGES and MESHLING (store apps): quality-of-life
checks (lssim). BOARD GAMEPAD says why a report is refused, under the link,
and keeps 3-row D-pad keys in landscape; MESH LANGUAGES keeps a failed pack
list's reason and RELOAD, with no stray (0); MESHLING answers P, S and D,
BACK on the DEX goes to the room, and its mesh-off and no-Wi-Fi lines say
what to do."""
import os
from pathlib import Path
import shutil
import subprocess
import sys

exe = str(Path(sys.argv[1]).resolve())
bench = Path(__file__).resolve().parents[1]
out = Path(os.environ.get('LSSIM_TEST_OUT', bench / "build-blocks/pad-mesh-apps-qol"))
out.mkdir(parents=True, exist_ok=True)
base = {k: v for k, v in os.environ.items() if not k.startswith(("LSSIM_", "LAPSIM"))}


def grid(app, name, script, frames, *args, **env):
    cwd = out / name
    shutil.rmtree(cwd, ignore_errors=True)
    cwd.mkdir(parents=True)
    return subprocess.check_output([exe, "lap", "-A", "40", "-f", str(frames), "-d", *args, "-o", str(out / (name + ".bmp"))],
                                   env={**base, "LAPSIM": app, "LAPSIM_SCRIPT": script, "LAPSIM_CONSENT": "grant",
                                        "LAPSIM_RADIO": "sim", **env},
                                   text=True, cwd=cwd, stderr=subprocess.DEVNULL)


def row_with(g, word):
    return next(l for l in g.splitlines() if word in l)


# BOARD GAMEPAD: a refused report says why under the link, not clipped on the title row.
g = grid("board_gamepad", "gp-joined", "10:periphconnect", 80)
assert "joined, the host is not reading reports yet" in g, g
assert "last send refuse" not in g, g
g = grid("board_gamepad", "gp-nobond", "10:periphconnect;12:periphsubscribe=6,1", 80)
assert "not sent: accept the pairing on the host" in g, g
g = grid("board_gamepad", "gp-bonded", "10:periphconnect;12:periphsubscribe=6,1;14:periphbond=1;20:keydown=@right", 80)
assert "not sent" not in g and "not reading" not in g and "joined, encrypted" in g, g
print("PASS BOARD GAMEPAD says why a report is refused")

# Landscape: each D-pad key is 3 rows, the arrow inside its frame, not on it.
g = grid("board_gamepad", "gp-land", "10:periphconnect", 80, "-l")
assert "|          ^          |" in g and "|          <          |" in g, g
assert "'----------^----------'" not in g, g
print("PASS BOARD GAMEPAD landscape D-pad keys")

# MESH LANGUAGES: an empty pack list says so and keeps RELOAD after the 8 s message.
g = grid("meshlang", "ml-empty", "", 300)
assert "The pack list has no languages yet, RELOAD" in g and "(0)" not in g, g
assert "pack list: no languages" in g and "pack list: not read" not in g, g
g = grid("meshlang", "ml-httperr", "0:httperror=-105", 300)
assert "Could not reach terminalbay.com (-105), RELOAD" in g and "pack list: not read" in g, g
sha = "a" * 64
g = grid("meshlang", "ml-list", f"0:httpbody=pack lang-fr LANG x 180000 {sha} packs/lang-fr.bin 20261119", 300)
assert "Turn them on in MESHTASTIC" in g and "RELOAD," not in g and "176 KB" in row_with(g, "FRENCH"), g
print("PASS MESH LANGUAGES keeps the pack list's reason")

# MESHLING: the keyboard reaches PING, SNIFF and DEX; BACK on the DEX goes to the room.
g = grid("meshling", "mg-dex", "", 60, "-k", "d")
assert "+- DEX ---" in g and "--- BACK ---" in g, g
assert "WI-FI: NONE YET, SNIFF LOOKS" in g and "LAST SNIFF: 0" not in g, g
g = grid("meshling", "mg-dex-back", "", 60, "-k", "d", "-x", "@esc")
assert "+- DEX ---" not in g and "--- DEX ----" in g, g
g = grid("meshling", "mg-ping", "20:key=p", 30)
assert "THE MESH IS OFF: START IT IN MESH" in g, g
g = grid("meshling", "mg-sniff", "20:key=s", 30)
assert "SNIFFING THE AIR" in g and "sniffing" in row_with(g, "mesh off"), g
print("PASS MESHLING keys, BACK and its empty lines")
