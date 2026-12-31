"""Receiver frequency taps and OPTIONS return on the five lssim shapes.

Pass the square lssim and the LSSIM_SWIPE=ON lssim. An optional third
argument keeps the captures for the layout checker.
"""
import argparse
import json
import os
from pathlib import Path
import re
import subprocess
import tempfile


class Frame:
    def __init__(self, output):
        lines = output.rsplit("layout-frame ", 1)[1].splitlines()
        self.ox, self.oy, self.cw, self.ch = map(int, lines[0].split(","))
        self.rows = dict((int(row), text) for row, text in
                         re.findall(r"(?m)^ *(\d{1,3}) (.*)$", output))
        self.tray = next((tuple(map(int, line.split()[1].split(","))) for line in lines
                          if line.startswith("layout-tray ")), ())
        self.keys = [json.loads(line[11:]) for line in lines if line.startswith("layout-key ")]
        self.live = next((line.split()[1] for line in lines if line.startswith("layout-live ")), None)
        self.picker = any(key["kind"] == "sheet" for key in self.keys)
        self.options = any(line.startswith("layout-entry ") for line in lines)

    def tap(self, x, y):
        return f"`p{x}:{y}"

    def named_key(self, word, kinds):
        for key in self.keys:
            if key["kind"] not in kinds:
                continue
            for x, y, w, h in key["labels"]:
                col = (x - self.ox + self.cw // 2) // self.cw
                row = (y - self.oy + h // 2) // self.ch
                cells = w // self.cw
                if cells == len(word) and any(self.rows.get(r, "")[c:c + cells] == word
                                               for r in (row, row - 1) for c in (col, col - 1)):
                    bx, by, bw, bh = key["box"]
                    return self.tap(bx + bw // 2, by + bh // 2)
        return None

    def frequency_tap(self, dy):
        for row, text in self.rows.items():
            dial = re.match(r" *\d+\.\d{3} +(\d+\.\d{6}) \S+ +[|.]+ +\d+\.\d{3} *$", text)
            if dial:
                col = (dial.start(1) + dial.end(1)) // 2
                return self.tap(self.ox + col * self.cw + self.cw // 2, self.oy + row * self.ch + dy)
        raise AssertionError("one-row waterfall header missing")

    def next_page(self):
        left, top, width, pitch, gap, head, _, cols, *_ = self.tray
        x = (left + width // 2 - self.ox) // self.cw
        far = x + (width + gap) * (cols - 1) // self.cw
        y = (top + head + pitch // 2 - self.oy) // self.ch
        return f"S{far}:{y}>{x}:{y}"


def check_shape(exe, flags, name, folder):
    folder.mkdir(parents=True, exist_ok=True)
    env = {k: v for k, v in os.environ.items() if not k.startswith("LSSIM_")}
    env.update(LSSIM_LAYOUT="1", LSSIM_RECEIVER="1")

    def run(app, page, script, label):
        args = [exe, app, *flags, "--no-tabs", "-d", "-A", "77", "-f", "6",
                "-x", script + ",=260", "-o", folder / f"{app}-{label}.bmp"]
        if page:
            args += ["-k", page]
        out = subprocess.check_output(args, cwd=folder, env=env, encoding="utf-8",
                                      errors="replace", timeout=20)
        (folder / f"{app}-{label}.txt").write_text(out, encoding="utf-8")
        return Frame(out)

    def check_pad(page, label, dy):
        view = run("fm", page, "~4", label + "-closed")
        tap = view.frequency_tap(dy)
        pad = run("fm", page, tap, label + "-pad")
        assert {"CLEAR", "CANCEL", "TUNE"} <= set(re.findall(r"\b[A-Z]+\b", " ".join(pad.rows.values()))), name
        cancel = run("fm", page, tap + ",=260,@esc", label + "-cancel")
        assert not cancel.tray and not cancel.options, name
        assert "CANCEL" not in " ".join(cancel.rows.values()).split(), name

    check_pad("3", "spectrum", 43)
    if name == "m5":
        check_pad("1", "vfo", 8)

    for app, page in (("radio", ""), ("fm", "3"), ("p25", ""), ("falls", "")):
        route = "+;,=260"
        first = run(app, page, route, "first")
        assert first.tray and first.tray[-3] >= 2, (name, app, "one-row tray")
        # FALLS is a picture first: HOLD and ZOOM come before the receiver's own keys.
        early = "HOLD" if app == "falls" else "VOLUME"
        assert first.named_key(early, {"tray"}), (name, app, early + " off first page")
        assert any(key["kind"] == "gain" for key in first.keys), (name, app, "gain off first page")
        if app == "radio":
            continue
        if app == "falls" and (name == "m5" or "-l" in flags):
            tight = run(app, page, "+s,+s," + route, "tight-split")
            assert tight.tray[-3] == 1, (name, app, "75% split needs the shallow tray")
        if app == "fm":
            closed = run(app, page, "~4", "closed")
            assert closed.live and first.live == closed.live, (name, app, "plot moved")
            if name == "m5":
                assert re.search(r"RECEIVER / \S+", closed.rows[0]), "radio name missing from M5 title"

        # FALLS has every setting in its tray; what still opens a list there is the front end.
        opens = "FRONT END" if app == "falls" else "OPTIONS"
        current = first
        for index in range(1, first.tray[-1]):
            route += "," + current.next_page() + ",=260"
            current = run(app, page, route, f"page-{index + 1}")
            assert current.tray[-2] == index, (name, app, "swipe stayed on page")
            tap = current.named_key(opens, {"tray"})
            if tap:
                break
        else:
            route, current = "+;,=260", first
            tap = current.named_key(opens, {"tray"})
        assert tap, (name, app, "OPTIONS missing")

        options_route = route + "," + tap + ",=260"
        options = run(app, page, options_route, "options")
        assert options.options, (name, app, "OPTIONS touch")
        back = run(app, page, options_route + ",@esc", "back")
        assert not back.tray and not back.options, (name, app, "OPTIONS closes to the page")
        assert not options.named_key("BACK", {"navigation", "sheet"}), (name, app, "BACK on the first list")

        dismiss = options.tap(options.ox + 4 * options.cw, options.tray[1] - 2 * options.ch)
        other_picker = "+;,=260,+r,=260"
        assert run(app, page, other_picker, "radio-picker").picker, (name, app, "radio picker missing")
        for script, label in ((options_route + ",@esc,@esc", "back-twice"),
                              ("+o,=260,@esc", "options-from-closed"),
                              (other_picker + ",@esc", "other-picker"),
                              (options_route + "," + dismiss + ",=260,+r,=260,@esc", "dismiss-then-picker"),
                              (options_route + ",!radio,!" + app, "switch"),
                              ("@esc", "back-on-closed")):
            result = run(app, page, script, label)
            assert not result.tray and not result.options, (name, app, label)

        if app == "fm":
            tone = options.named_key("TONE", {"sheet"})
            assert tone, (name, "TONE action missing")
            nested = run(app, page, options_route + "," + tone + ",=260,@esc", "child-back")
            assert nested.options and nested.named_key("TONE", {"sheet"}), (name, "child BACK skipped OPTIONS")
    print("PASS", name, "frequency, levels, OPTIONS return and closed-tray paths", flush=True)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("sim", type=Path)
    parser.add_argument("tall", type=Path, nargs="?")
    parser.add_argument("output", type=Path, nargs="?")
    parser.add_argument("--build", choices=("square", "tall"))
    args = parser.parse_args()
    square = args.sim.resolve()
    tall = (args.tall or args.sim).resolve()
    with tempfile.TemporaryDirectory() as temp:
        output = (args.output or Path(temp)).resolve()
        for exe, flags, name in ((square, ["--corep4x"], "m5"),
                                 (tall, [], "amoled-up"), (tall, ["-l"], "amoled-wide"),
                                 (tall, ["--tft"], "tft-up"), (tall, ["--tft", "-l"], "tft-wide")):
            posture = "square" if name == "m5" else "tall"
            if args.build and posture != args.build:
                continue
            check_shape(exe, flags, name, output / name)


if __name__ == "__main__":
    main()
