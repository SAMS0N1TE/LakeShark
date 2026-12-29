"""FALLS: waiting for a source, live settings, and the square tray."""
import os
from pathlib import Path
import re
import subprocess
import sys

exe = str(Path(sys.argv[1]).resolve())
out = Path(os.environ.get('LSSIM_TEST_OUT', Path(__file__).resolve().parents[1] / "build-blocks/falls-qol"))
out.mkdir(parents=True, exist_ok=True)
base = {k: v for k, v in os.environ.items() if not k.startswith("LSSIM_")}
chip = dict(LSSIM_LORA="lr2021", LSSIM_LRIQ="1", LSSIM_LR_CHIP="1")


def grid(name, *args, **env):
    e = dict(base, **env)
    return subprocess.check_output([exe, "falls", "-d", "-A", "100", "-f", "6", *args,
                                    "-o", str(out / (name + ".bmp"))], env=e, text=True,
                                   timeout=25)


def button(output, label):
    rows = [(int(line[:4]), line[4:]) for line in output.splitlines()
            if line[:4].strip().isdigit()]
    for i in range(len(rows) - 2, 0, -1):
        row, text = rows[i]
        match = re.search(r"\b" + label + r"\b", text)
        if match and ("=" in rows[i - 1][1] or text.startswith("|")):
            col = match.start() + len(label) // 2
            value = re.match(r"[A-Za-z0-9+./-]+", rows[i + 1][1][match.start():].lstrip(" .*"))
            return col, row, value[0].strip(".") if value else ""
    raise AssertionError((label, output))


def chip_retry(flags, name):
    env = dict(chip, LSSIM_LR_CHIP_CRC="1")
    output = grid(name, *flags, "-x", "~50", **env)
    assert "Radio program did not respond" in output, output
    face = next(line for line in output.splitlines() if "RETRY" in line and line[:4].strip().isdigit())
    col, row = face[4:].index("RETRY") + 2, int(face[:4])
    live = grid(name + "-live", *flags, "-x", f"~50,{col}:{row},~20", **env)
    # The live sweep scale shows the full tuned frequency between its endpoints.
    assert re.search(r"(?m)^ *\d+ +433\.795 +433\.920000 SWEEP .* +434\.045 *$", live) and "RETRY" not in live, live
    assert live.count("lssim: LR chip center") == 2, live


def square():
    flags = ["--corep4x"]
    chip_retry(flags, "square-retry")
    first = "~60,S21:26>21:16"
    second = first + ",S40:23>8:23"
    closed = grid("square-face", *flags, "-x", "~60,`j")
    assert all(k in closed for k in ("TUNE", "ZOOM", "COLOR", "HOLD")), closed
    controls = grid("square-controls", *flags, "-x", first)
    for label in ("GAIN", "AUTO", "VOLUME", "RADIO", "MODE"):
        assert label in controls, (label, controls)
    third = second + ",S40:23>8:23"
    for path, values in ((second, {"ZOOM": "2x", "HOLD": "HELD", "COLOURS": "ICE", "SPEED": "1/2",
                                   "PEAKS": "ON", "DETAIL": "ascii", "CONTRAST": "norm"}),
                         (third, {"RANGE": "12", "REF": "+2", "AVG": "x2", "SPLIT": "1/2"})):
        output = grid("square-page", *flags, "-x", path)
        for label, expected in values.items():
            col, row, _ = button(output, label)
            changed = grid("square-"+label, *flags, "-x", f"{path},{col}:{row}")
            assert button(changed, label)[2] == expected, (label, expected, changed)
    band = grid("square-band", *flags, "-x", first, **chip)
    button(band, "BAND")
    assert "250 kHz" in band, band
    marked = grid("square-mark", *flags, "-x", "~60,35:11", **chip)
    assert "TUNE" in marked and marked.count("LR chip center") == 1, marked
    tuned = grid("square-tune", *flags, "-x", "~60,35:11,39:3", **chip)
    assert "Tune requested" in tuned and "LR chip center 433986250" in tuned, tuned
    print("PASS square settings with and without BAND, marker and receiver")


if sys.argv[2:] == ["square"]:
    square()
    sys.exit(0)


# No first row yet: the notice says to wait or change RADIO, and a tap on
# RADIO opens the radio list.
for land in ([], ["-l"]):
    sfx = "-land" if land else ""
    chip_retry(land, "retry" + sfx)
    rows = grid("wait" + sfx, *land, "-e").splitlines()
    g = "\n".join(rows)
    assert "Waiting for first row" in g and "Wait, or tap RADIO to change" in g, g
    assert "First row after acquisition" not in g
    y = next(i for i, l in enumerate(rows) if "RADIO" in l and "BAND" in l)
    col = rows[y].index("RADIO")
    g = grid("wait-radio" + sfx, *land, "-e", "-x", "%d:%d,~3" % (col, int(rows[y][:4])))
    assert "RADIO" in g and "RTL-SDR" in g and "selected" in g, g
print("PASS waiting notice names RADIO")

for posture, flags, keypad in (("upright", [], "0"), ("sideways", ["-l"], "0"),
                               ("keypad", ["-l"], "1")):
    face = grid(posture, *flags, "-x", "~50", LSSIM_KEYPAD=keypad)
    expected = {"ZOOM": "2x", "HOLD": "HELD", "COLOR": "ICE", "DETAIL": "ascii",
                "SPEED": "1/2", "SPLIT": "1/2", "CNTRST": "norm", "REF": "+2",
                "RANGE": "12", "AVG": "x2", "PEAK": "ON"}
    for label, value in expected.items():
        col, row, _ = button(face, label)
        changed = grid(f"{posture}-{label}", *flags, "-x", f"~50,{col}:{row}",
                       LSSIM_KEYPAD=keypad)
        assert button(changed, label)[2] == value, (label, value, changed)
    col, row, _ = button(face, "TUNE")
    tuned = grid(f"{posture}-tune", *flags, "-x", f"~50,{col}:{row}", LSSIM_KEYPAD=keypad)
    assert "Tune requested" in tuned, tuned
    if keypad == "0":
        # Tap off center in the plot, then TUNE. Check the receiver restart,
        # since a successful button press alone does not prove a retune.
        plot = "76:10" if flags else "33:15"
        moved = grid(f"{posture}-chip", *flags, "-x", f"~50,{plot},{col}:{row},~2", **chip)
        centers = [int(hz) for hz in re.findall(r"LR chip center (\d+)", moved)]
        row = next(line for line in moved.splitlines() if "| " in line and "BAND" in line)
        width = len(next(key for key in row.split("|") if "BAND" in key))
        band = "LR CHIP 250k" if width >= len("LR CHIP 250k") else "250 kHz"
        assert "Tune requested" in moved and "LR2021" in moved and band in moved, moved
        assert len(centers) == 2 and centers[0] == 433920000 < centers[1] < 434045000, moved
    if flags:
        hidden = grid(f"{posture}-full", *flags, "-x", "~50,+b", LSSIM_KEYPAD=keypad)
        assert "CNTRST" not in hidden and "ZOOM" not in hidden, hidden
        restored = grid(f"{posture}-restore", *flags, "-x", "~50,+b,58:12",
                        LSSIM_KEYPAD=keypad)
        assert button(restored, "ZOOM")[2] == "1x", restored
    print(f"PASS {posture} settings and tune")
