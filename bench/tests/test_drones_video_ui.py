"""DRONES: a digital video link out of made-up C6 looks (ofdm_scene.h) is a probable link with its reason, a home's Wi-Fi
is nothing, and the source stays off while Wi-Fi is on until it is switched on."""
import os
from pathlib import Path
import re
import subprocess
import sys

exe = str(Path(sys.argv[1]).resolve())
out = Path(os.environ.get("LSSIM_TEST_OUT", Path(__file__).resolve().parents[1] / "build-blocks/drones-video"))
out.mkdir(parents=True, exist_ok=True)
base = {k: v for k, v in os.environ.items() if not k.startswith("LSSIM_")}
SHAPES = {"up": [], "side": ["-l"], "square": ["--corep4x"]}
SOURCES = "~5,104:29,~3,34:28,~3"           # sideways: OPTIONS, SOURCES


def grid(name, shape, steps, **env):
    return subprocess.check_output([exe, "drones", "--no-tabs", *SHAPES[shape], "-d", "-A", "100", "-k", "1", "-x", steps,
                                    "-o", str(out / f"{name}-{shape}.bmp")], env=dict(base, **env), text=True)


for shape in SHAPES:
    g = grid("link", shape, "~150", LSSIM_DW="wide", LSSIM_DV="link")
    probable, unknown = g.split("PROBABLE", 1)[1].split("UNKNOWN", 1)
    assert "2.4 VIDEO  10 MHz at 2414" in probable and re.search(r"15 kHz OFDM, \d+ bursts in \d+ s", probable), g
    assert "2.4 WIDEBAND  10 MHz at 2460" in unknown and "IDENTIFIED" not in g, g
print("PASS a video link is probable, with its width, its place and how many bursts")

g = grid("home", "up", "~150", LSSIM_DW="all", LSSIM_DV="home")
assert "SKY QUIET" in g and "7/7 sources" in g, g
print("PASS a home's Wi-Fi and Bluetooth are nothing")

g = grid("wifi", "side", SOURCES, LSSIM_DW="all", LSSIM_DV="link", LSSIM_WIFI_ON="1")
assert "QUIET, 6 OF 7 LISTENING" in g and "off, it would pause Wi-Fi" in g and "DRONES > SOURCES" in g, g
g = grid("on", "side", SOURCES + ",113:28,~60", LSSIM_DW="all", LSSIM_DV="link", LSSIM_WIFI_ON="1")
assert "2.4 VIDEO  10 MHz at 2414" in g and "off, it would" not in g, g
print("PASS off while Wi-Fi is on, until its key is pressed")
