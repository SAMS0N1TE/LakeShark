"""FOX HUNT: quality-of-life checks (lssim). Key height, the RADIOS key on
a held receiver, the RADIO picker's SIMULATED FOX row."""
import os
from pathlib import Path
import subprocess
import sys

exe = str(Path(sys.argv[1]).resolve())
bench = Path(__file__).resolve().parents[1]
out = Path(os.environ.get('LSSIM_TEST_OUT', bench / "build-blocks/fox-qol"))
out.mkdir(parents=True, exist_ok=True)
base = {k: v for k, v in os.environ.items() if not k.startswith("LSSIM_")}


def grid(name, *args, **env):
    return subprocess.check_output([exe, "fox", "-d", "-f", "6", *args, "-o", str(out / (name + ".bmp"))],
                                   env={**base, **env}, text=True, cwd=bench)


# Portrait: five-row keys; TUNE's frequency whole on its own line.
lines = grid("keys").splitlines()
assert any(" TUNE " in lines[i] and "146.565" in lines[i + 1] for i in range(len(lines) - 1)), "\n".join(lines[-14:])
assert "TUNE 146.56|" not in "\n".join(lines)
print("PASS portrait keys are five rows")

# RF SURVEY holds the SX1262: the scope names it and offers RADIOS.
key = "RADIOS: STOP RF SURVEY  x"
pick_sx = "+r,~3,20:19,~3"
g = grid("rfs-busy", "-x", pick_sx, LSSIM_RFS="live")
assert key in g, g
g = grid("rfs-busy-land", "-l", "-x", "+r,~3,@down,@enter,~3", LSSIM_RFS="live")
assert key in g, g
g = grid("rfs-busy-x", "-x", pick_sx + ",+x,~3", LSSIM_RFS="live")
assert "LAKESHARK  RADIOS" in g, g
print("PASS a survey on the receiver gets a RADIOS key")

# An SDR another app holds: the DF slot's words, as a key.
g = grid("sdr-held", "-x", "+r,~3,20:11,~3", LSSIM_DFS_HELD="FM")
assert "RADIOS: STOP FM  x" in g, g
print("PASS a held SDR gets a RADIOS key")

# Nothing held: no key, and x does nothing.
g = grid("free", "-x", "+x,~2")
assert "RADIOS: STOP" not in g and "LAKESHARK  FOX HUNT" in g, g
print("PASS no key when the receiver is free")

# The SIMULATED FOX row of the RADIO picker is whole.
g = grid("radio", "-x", "+r,~3")
assert "a pretend TX (console: rfsim) ||" in g, g
print("PASS RADIO picker row fits")
