"""DECK (board_gamepad), MESH LANGUAGES and MESHLING (store apps): quality-of-life
checks (lssim). DECK says why a report is refused, never shows a text that is
meant to be dots, and has both sticks sideways; MESH LANGUAGES keeps a failed pack
list's reason and RELOAD, with no stray (0); MESHLING answers P, S and D,
BACK on the DEX goes to the room, and its mesh-off and no-Wi-Fi lines say
what to do."""
import os
from pathlib import Path
import re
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


# DECK: a refused report says why, in the second line.
g = grid("board_gamepad", "gp-joined", "10:periphconnect;20:key=1", 80)
assert "it does not read the keyboard yet" in g, g
g = grid("board_gamepad", "gp-nobond", "10:periphconnect;12:periphsubscribe=6,1;20:key=1", 80)
assert "not sent: accept the pairing there" in g, g
g = grid("board_gamepad", "gp-bonded", "10:periphconnect;12:periphsubscribe=6,1;14:periphbond=1;20:key=1", 80)
assert "not sent" not in g and "COMPUTER CONNECTED" in g and "COPY sent" in g and "CTRL+C" in g, g
print("PASS DECK says why a report is refused")

# A text shown as dots never stands on the screen, and its owner is told where it lies.
g = grid("board_gamepad", "gp-dots", "5:key==;8:dialogpick=2;12:dialogpick=1;16:dialogtext=sesame;20:dialogtext=door", 60)
assert "DOOR" in g and "********" in g and "sesame" not in g, g
g = grid("board_gamepad", "gp-sure", "5:key==;8:dialogpick=2", 30)
assert "Save in clear on the card for anyone to read?" in g and "NO" in g and "YES" in g, g
g = grid("board_gamepad", "gp-land", "3:key=g;40:periphconnect", 80, "-l")
assert "LEFT" in g and "RIGHT" in g and "COMPUTER CONNECTED" in g, g
print("PASS DECK hides a text and pads sideways")

# DECK as a gamepad: the tape has a line for what was used, with the time it was held, and none for the rest.
joined = "3:key=g;30:periphconnect;32:periphsubscribe=6,1;34:periphbond=1;"
g = grid("board_gamepad", "gp-tape", joined + "50:keydown=2;60:keyup=2;64:keydown=@right", 90, LAPSIM_PERIPHERAL="nohat")
assert "PRESSED, THE LAST 5 S" in g and "L RIGHT" in g and "REPORTS" in g, g
tape = g[g.index("PRESSED"):g.index("+- LEFT")]
assert "400 ms" in tape and "1.0 s" in tape and "L UP" not in g and "+127 +0" in g, g
print("PASS DECK shows what was pressed and for how long")

# The arrows are the pad's cross where the firmware has one (above: the left stick where it has none), and a
# computer that did not ask what the pad is since it was paired is told to pair again; one that asked is not.
g = grid("board_gamepad", "gp-cross", joined + "36:periphread=3;64:keydown=@right;66:keydown=@up", 190)
assert "CROSS R" in g and "CROSS U" in g and "L RIGHT" not in g and "+0 +0" in g and "pair once more" not in g, g
g = grid("board_gamepad", "gp-stale", joined, 190)
assert "no cross there? pair once more" in g, g
print("PASS DECK sends a real cross, and says when a computer has to pair again")

# MESH LANGUAGES: an empty pack list says so and keeps RELOAD after the 8 s message.
g = grid("meshlang", "ml-empty", "", 300)
assert "The pack list has no languages yet, RELOAD" in g and "(0)" not in g, g
assert "pack list: no languages" in g and "pack list: not read" not in g, g
g = grid("meshlang", "ml-httperr", "0:httperror=-105", 300)
assert "Could not reach terminalbay.com (-105), RELOAD" in g and "pack list: not read" in g, g
sha = "a" * 64
g = grid("meshlang", "ml-list", f"0:httpbody=pack lang-fr LANG x 180000 {sha} packs/lang-fr.bin 20261119", 300)
assert "MESHTASTIC reads these" in g and "RELOAD," not in g and "176 KB" in row_with(g, "FRENCH"), g
print("PASS MESH LANGUAGES keeps the pack list's reason")

# MESHLING: the keyboard reaches PING, SNIFF and DEX; BACK on the DEX goes to the room.
g = grid("meshling", "mg-dex", "", 60, "-k", "d")
assert "+- DEX ---" in g, g
assert re.search(r"\| +BACK +\|\| +DIARY +\|[^\n]*\n[^\n]*\| +<- room +\|", g), g
assert "WI-FI: NONE YET, SNIFF LOOKS" in g and "LAST SNIFF: 0" not in g, g
g = grid("meshling", "mg-dex-back", "", 60, "-k", "d", "-x", "~3,32:66,~3")
assert "+- DEX ---" not in g and re.search(r"\| +DEX +\|\| +DIARY +\|", g), g
g = grid("meshling", "mg-dex-escape", "", 60, "-k", "d", "-x", "~3,@esc,~3")
assert "LAKESHARK  HOME" in g and "ALL APPS" in g and "<- room" not in g, g
g = grid("meshling", "mg-ping", "20:key=p", 30)
assert "THE MESH IS OFF: START IT IN MESH" in g, g
g = grid("meshling", "mg-sniff", "20:key=s", 30)
assert "SNIFFING THE AIR" in g and "sniffing" in row_with(g, "mesh off"), g
print("PASS MESHLING keys, BACK and its empty lines")
