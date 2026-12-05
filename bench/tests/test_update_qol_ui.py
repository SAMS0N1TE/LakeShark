"""UPDATE: quality-of-life checks (lssim). Labels only; no install logic."""
import os
from pathlib import Path
import subprocess
import sys

exe = str(Path(sys.argv[1]).resolve())
bench = Path(__file__).resolve().parents[1]
out = Path(os.environ.get('LSSIM_TEST_OUT', bench / "build-blocks/update-qol"))
out.mkdir(parents=True, exist_ok=True)
base = {k: v for k, v in os.environ.items() if not k.startswith("LSSIM_")}


def grid(name, *args, **env):
    return subprocess.check_output([exe, "update", "-d", *args, "-o", str(out / (name + ".bmp"))],
                                   env={**base, **env}, text=True, cwd=bench)


# A WiFi failure says where WiFi is joined, whole, in both orientations.
for land in ([], ["-l"]):
    for text in ("join WiFi first", "WiFi did not connect", "WiFi would not start"):
        g = grid("wifi" + ("-land" if land else ""), *land, LSSIM_OTA="8", LSSIM_OTA_FAIL_TEXT=text)
        assert text + ": LINK > Wi-Fi" in g, (text, g)
print("PASS a WiFi failure points at LINK > Wi-Fi")

# Other failures and stages keep their own words.
g = grid("cut", LSSIM_OTA="8")
assert "download cut short" in g and "LINK >" not in g, g
g = grid("wifi-joining", LSSIM_OTA="1")
assert "joining WiFi" in g and "LINK >" not in g, g
print("PASS other states unchanged")
