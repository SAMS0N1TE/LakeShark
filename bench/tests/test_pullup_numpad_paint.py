"""Check the pull-up frame and numeric entry through the simulator's UI."""

import argparse
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

from PIL import Image


LAYOUTS = {
    "amoled-upright": (),
    "amoled-cw": ("-l",),
    "amoled-ccw": ("--ccw",),
    "tft-upright": ("--tft",),
    "tft-cw": ("--tft", "-l"),
    "tft-ccw": ("--tft", "--ccw"),
    "tab5-upright": ("--tab5", "-p"),
    "tab5-cw": ("--tab5",),
    "tab5-ccw": ("--tab5", "--ccw"),
    "corep4x": ("--corep4x",),
}


def rows(trace):
    return [(int(line[:3]), line[4:]) for line in trace.splitlines()
            if line[:3].strip().isdigit() and line[3:4] == " "]


def labeled_keys(trace):
    for line, next_line in zip(trace.splitlines(), trace.splitlines()[1:]):
        if line.startswith("layout-value ") and next_line.startswith("layout-key "):
            yield line.split("\t")[1], json.loads(next_line[11:])


def edge_error(image, key, cell_width):
    x, y, _, _ = key["box"]
    lx, ly, _, lh = key["labels"][0]
    cutoff = max(image.getpixel((x, y + 5))) * 0.65
    # The first half cell inside the frame is clear of ink and tint.
    return any(max(image.getpixel((u, v))) > cutoff
               for u in range(x + 1, min(lx, x + cell_width // 2))
               for v in range(ly, ly + lh))


def verify(exe, raw, pictures):
    env = {k: v for k, v in os.environ.items()
           if not k.startswith(("LSSIM_", "LAPSIM"))}
    env.update(LSSIM_EMPTY="1", LSSIM_LAYOUT="1")
    checker = Path(__file__).resolve().parents[1] / "tools" / "check_layout.py"
    errors = []
    wanted_labels = {"SEND ADVERT", "ADD CONTACT"}
    for layout, flags in LAYOUTS.items():
        def capture(name, app, *args, photo=False, check=False):
            stem = f"{layout}-{name}"
            bmp = raw / f"{stem}.bmp"
            result = subprocess.run([str(exe), app, "-e", "--no-tabs", "-d", "-f", "2",
                                     *flags, *args, "-o", str(bmp)], env=env, cwd=raw,
                                    capture_output=True, text=True, errors="replace",
                                    check=True, timeout=30)
            _, _, trace = result.stdout.rpartition("layout-frame ")
            trace = "layout-frame " + trace
            tracefile = raw / f"{stem}.txt"
            tracefile.write_text(trace, encoding="utf-8")
            if result.stderr:
                (raw / f"{stem}.stderr").write_text(result.stderr, encoding="utf-8")
            with Image.open(bmp) as native:
                image = native.convert("RGB")
            if "--ccw" in flags:
                image = image.transpose(Image.Transpose.ROTATE_90)
            elif "-l" in flags or ("--tab5" in flags and "-p" not in flags):
                image = image.transpose(Image.Transpose.ROTATE_270)
            image_file = (pictures if pictures and photo else raw) / f"{stem}.png"
            image.save(image_file)
            if check:
                report = subprocess.run([sys.executable, str(checker), str(image_file),
                                         "--trace", str(tracefile),
                                         *(["--menu-only"] if "layout-tray " in trace else [])],
                                        capture_output=True, text=True, timeout=30)
                (raw / f"{stem}.check").write_text(report.stdout + report.stderr, encoding="utf-8")
            return trace, image

        trace, _ = capture("mesh-closed", "mesh", photo=True, check=True)
        if layout == "corep4x":
            row, text = next((r, t) for r, t in rows(trace) if "NODES 0" in t)
            open_mesh = f"{text.index('NODES 0')}:{row},+o"
        else:
            row, text = next((r, t) for r, t in rows(trace)
                             if all(word in t for word in ("CHAT", "NODES", "OPTIONS")))
            open_mesh = f"{text.index('OPTIONS') + 3}:{row}"
        trace, image = capture("mesh-options-1", "mesh", "-x", open_mesh, photo=True, check=True)
        assert any("MESH OPTIONS" in text for _, text in rows(trace)), layout
        menu = next(line for line in trace.splitlines() if line.startswith("layout-menu keys "))
        pages = int(menu.split()[4])
        long_labels = set()
        for page in range(1, pages + 1):
            if page > 1:
                trace, image = capture(f"mesh-options-{page}", "mesh",
                                       "-x", open_mesh + ",@pgdn" * (page - 1), photo=True, check=True)
            cw = int(trace.splitlines()[0].split(",")[2])
            for label, key in labeled_keys(trace):
                if label not in wanted_labels or key["labels"][0][2] != len(label) * cw:
                    continue
                long_labels.add(label)
                if edge_error(image, key, cw):
                    errors.append(f"{layout} page {page}: stray frame ink beside {label}")
        for label in wanted_labels - long_labels:
            if layout != "corep4x":
                errors.append(f"{layout}: missing full label {label}")

        # Open the list's local editor, without accepting a number or tuning.
        trace, _ = capture("save-picker", "freqs", "-k", "s")
        assert any("SAVE INTO MINE" in text for _, text in rows(trace)), layout
        ox, oy, cw, ch = map(int, trace.splitlines()[0].split()[1].split(","))
        key = next(key for label, key in labeled_keys(trace) if label == "TYPE A FREQUENCY")
        x, y, w, h = key["box"]
        editor = f"{(x + w // 2 - ox) // cw}:{(y + h // 2 - oy) // ch},+1.2"
        trace, _ = capture("pad-typed", "freqs", "-k", "s", "-x", editor)
        assert any("1.2 MHz" in text for _, text in rows(trace)), layout
        trace, image = capture("pad-empty", "freqs", "-k", "s", "-x",
                               editor + ",@backspace" * 3, photo=True)
        fields = [(r, t) for r, t in rows(trace) if "MHz" in t or "M?z" in t]
        if len(fields) != 1 or not re.search(r"\|\s*\? MHz\s*\|", fields[0][1]):
            errors.append(f"{layout}: empty cursor covers the MHz field")
            continue
        row, text = fields[0]
        x, y = ox + text.index("?") * cw, oy + row * ch
        colors = image.crop((x, y, x + cw, y + ch)).getcolors()
        if not colors or len(colors) != 1 or colors[0][1] == (0, 0, 0):
            errors.append(f"{layout}: cursor cell is missing from the keypad image")
    return errors


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("lssim", type=Path)
    parser.add_argument("--raw", type=Path)
    parser.add_argument("--pictures", type=Path)
    args = parser.parse_args()
    pictures = args.pictures.resolve() if args.pictures else None
    if pictures:
        pictures.mkdir(parents=True, exist_ok=True)
    if args.raw:
        raw = args.raw.resolve()
        raw.mkdir(parents=True, exist_ok=True)
        errors = verify(args.lssim.resolve(), raw, pictures)
    else:
        with tempfile.TemporaryDirectory() as tmp:
            errors = verify(args.lssim.resolve(), Path(tmp), pictures)
    for error in errors:
        print(error)
    print(f"{len(LAYOUTS)} layouts, {len(errors)} pull-up and keypad paint findings")
    return bool(errors)


if __name__ == "__main__":
    sys.exit(main())
