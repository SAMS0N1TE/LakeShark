"""Save-and-see: new code goes into the running simulator and the app keeps
what it had. Drives the real lssim (Windows, needs `lsdk sim` to have built it).

    python app-sdk/tests/test_live_swap.py
"""
import os
import re
import sys
import tempfile
import threading
import time
import unittest
from pathlib import Path

SDK = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(SDK))
import lsdk  # noqa: E402
import simhot  # noqa: E402

APP = r'''
#include "lakeshark_app.h"
#include "lakeshark_ui.h"
#include <stdio.h>
#include <string.h>
typedef struct { int x, y; float speed; char name[8]; } ball_t;
/*EXTRA*/
static struct { int frames, taps; ball_t ball[3]; const char *word; void (*act)(void); } s;
static float gravity = 1.5f;
static int level = 3;
static const char *const WORDS[] = {"one", "two", "three"};
static uint8_t *blob;
static void jump(void) { s.taps += 10; }
static void duck(void) { s.taps += 1; }
static void enter(void) {
    memset(&s, 0, sizeof(s));
    s.word = WORDS[1];
    s.act = jump;
    for (int i = 0; i < 3; i++) { s.ball[i].x = 10 * i; s.ball[i].speed = 2.5f; snprintf(s.ball[i].name, 8, "b%d", i); }
    /*ENTER*/
}
static void draw(void) {
    static int calls;
    char t[96];
    calls++;
    s.frames++;
    s.ball[1].x++;
    lap_fill(0, 0, lap_cols(), lap_rows(), ' ', LAP_ATTR(LAP_WHITE, LAP_BLACK));
    snprintf(t, sizeof(t), "%s F%d C%d T%d B%d", /*TITLE*/"OLD", s.frames, calls, s.taps, s.ball[1].x);
    lap_put_str(1, 1, t, LAP_ATTR(LAP_CYAN, LAP_BLACK));
    snprintf(t, sizeof(t), "G%.2f L%d W%s N%s", (double)gravity, level, s.word, s.ball[2].name);
    lap_put_str(1, 2, t, LAP_ATTR(LAP_CYAN, LAP_BLACK));
    if (s.taps >= 1000) *(volatile int *)16 = 1;
    if (s.taps >= 500 && s.taps < 600) for (;;) lap_millis();
    (void)blob; (void)duck;
}
static bool key(lap_key_t k, char c) {
    if (c == 'a') { s.act(); return true; }
    if (c == 'w') { s.word = "a text"; return true; }
    if (c == 'c') { s.taps = 1000; return true; }
    if (c == 'h') { s.taps = 500; return true; }
    if (c == 'g') { gravity /= 2; return true; }
    (void)k; return false;
}
LAP_APP(.id = "swap_t", .name = "SWAP", .sub = "swap test", .version = "1", .author = "t", .color = LAP_CYAN, .enter = enter, .draw = draw, .key = key);
'''


class Run:
    """lssim --feed as Studio drives it, its screen as text."""

    def __init__(self, app):
        self.app, self.said, self.cells, self.cols = app, [], {}, 0
        self.p = lsdk.sim_feed_process(app)
        threading.Thread(target=self._read, daemon=True).start()
        threading.Thread(target=lambda: [None for _ in self.p.stderr], daemon=True).start()

    def _read(self):
        rec = b""
        while True:
            line = self.p.stdout.read(1)
            if not line:
                return
            if line == b"\x1e":
                n = int(self.p.stdout.read(4), 16)
                body = self.p.stdout.read(n)
                self.p.stdout.read(5)
                if n:
                    rec += body
                else:
                    self._screen(rec)
                    rec = b""
            else:
                self.said.append((line + self.p.stdout.readline()).decode(errors="replace").strip())

    def _screen(self, b):
        i, cells = 0, {}
        while i < len(b):
            c = b[i:i + 1]
            if c == b"G":
                self.cols = int.from_bytes(b[i + 1:i + 3], "little")
                i += 8
            elif c == b"P":
                i += 33
            else:
                at, n = int.from_bytes(b[i + 1:i + 3], "little"), int.from_bytes(b[i + 3:i + 5], "little")
                i += 5
                for k in range(n):
                    cells[at + k] = b[i]
                    i += 3 if c == b"C" else 8
        self.cells = cells

    def say(self, t):
        self.p.stdin.write(t.encode() + b"\n")
        self.p.stdin.flush()

    def text(self):
        c, cols = dict(self.cells), self.cols or 1
        rows = max(c, default=0) // cols + 1
        return "\n".join("".join(chr(c.get(r * cols + x, 32)) for x in range(cols)) for r in range(rows))

    def until(self, pattern, seconds=12, where=None):
        end = time.time() + seconds
        while time.time() < end:
            got = re.search(pattern, (where or self.text)())
            if got:
                return got
            time.sleep(0.03)
        raise AssertionError("no %r in\n%s\n%s" % (pattern, self.text()[:600], self.said[-8:]))

    def heard(self, pattern, seconds=12):
        return self.until(pattern, seconds, lambda: "\n".join(self.said))

    def values(self):
        m = self.until(r"(\w+) F(\d+) C(\d+) T(\d+) B(\d+)\s+G([\d.]+) L(\d+) W(\w+(?: \w+)?) Nb2")
        return dict(zip("title F C T B G L W".split(), m.groups()))

    def close(self):
        self.p.kill()
        self.p.wait()
        for f in (self.p.stdin, self.p.stderr):
            f.close()
        self.p.stdout.close()


@unittest.skipUnless(lsdk.sim_is_dll(), "apps are DLLs on Windows only")
class LiveSwap(unittest.TestCase):
    built = False                       # lssim itself is looked at once

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
        self.app = Path(self.tmp.name) / "swap_t"
        self.app.mkdir()
        self.dll = self.save(APP, quick=LiveSwap.built)
        LiveSwap.built = True
        self.run_ = Run(self.app)
        self.run_.until("OLD F")

    def tearDown(self):
        self.run_.close()
        self.tmp.cleanup()

    def save(self, text, quick=True):
        (self.app / "main.c").write_text(text, encoding="utf-8")
        r = lsdk.sim_build(self.app, say=lambda t: None, quick=quick)
        self.assertTrue(r.ok, r.output)
        return r.lap

    def swap(self, *edits):
        text = (self.app / "main.c").read_text()
        for a, b in edits:
            self.assertIn(a, text)
            text = text.replace(a, b)
        new = self.save(text)
        self.assertNotEqual(new, self.dll)
        plan = simhot.plan(self.dll, new)
        f = new.with_suffix(".plan")
        f.write_text(plan.words())
        n = len(self.run_.said)
        self.run_.say("swap %s\t%s" % (f, new))
        said = self.run_.until(r"hot: .*", where=lambda: "\n".join(self.run_.said[n:]))[0]
        if said.startswith("hot: ok"):
            self.dll = new
        return plan, said

    def test_code_changes_and_the_app_goes_on(self):
        self.run_.say("step key=a")
        self.run_.until("T10")
        before = self.run_.values()
        _, said = self.swap(('/*TITLE*/"OLD"', '"NEW"'), ("+= 10", "+= 100"))
        self.assertTrue(said.startswith("hot: ok"), said)
        self.run_.until("NEW F")
        now = self.run_.values()
        self.assertGreater(int(now["F"]), int(before["F"]))
        self.assertGreater(int(now["C"]), int(before["C"]))      # a static inside a function
        self.assertEqual(int(now["B"]) - int(before["B"]), int(now["F"]) - int(before["F"]))
        self.assertEqual((now["T"], now["W"]), ("10", "two"))
        self.run_.say("step key=a")                              # the function pointer goes to the new jump()
        self.run_.until("T110")

    def test_a_changed_starting_value_takes_effect_and_nothing_else_moves(self):
        self.run_.say("step key=a")
        self.run_.until("T10")
        plan, _ = self.swap(("gravity = 1.5f", "gravity = 9.25f"))
        self.assertEqual(plan.edited, ["gravity = 9.25"])
        self.run_.until("G9.25")
        plan, _ = self.swap(('"OLD"', '"NEW"'))                  # changed at run time: kept from now on
        self.assertEqual(plan.edited, [])
        self.assertEqual(self.run_.values()["T"], "10")

    def test_a_struct_grows_and_keeps_its_members(self):
        self.run_.say("step key=a")
        self.run_.until("T10")
        before = self.run_.values()
        self.swap(("int x, y; float speed;", "int hp; int x; double speed; int y;"), ("int frames, taps;", "int lives, frames; int64_t taps;"),
                  ("ball[3]", "ball[5]"), ("T%d", "T%lld"), ("calls, s.taps,", "calls, (long long)s.taps,"), ('"OLD"', '"BIG"'))
        self.run_.until("BIG F")
        now = self.run_.values()
        self.assertEqual((now["T"], now["W"]), ("10", "two"))
        self.assertEqual(int(now["B"]) - int(before["B"]), int(now["F"]) - int(before["F"]))

    def test_memory_of_a_changed_shape_starts_over(self):
        mem = ("/*EXTRA*/", "typedef struct { int a, b; } heap_t; static heap_t *mine;")
        ent = ("/*ENTER*/", "mine = malloc(sizeof(*mine)); mine->a = 4;")
        self.run_.close()
        self.dll = self.save(APP.replace(*mem).replace(*ent).replace("#include <stdio.h>", "#include <stdio.h>\n#include <stdlib.h>"))
        self.run_ = Run(self.app)
        self.run_.until("OLD F")
        _, said = self.swap(('"OLD"', '"TWO"'))
        self.assertTrue(said.startswith("hot: ok"), said)
        _, said = self.swap(("int a, b; } heap_t", "int a, b, c; } heap_t"))
        self.assertRegex(said, "^hot: fresh heap_t changed")

    def test_a_crash_names_its_line(self):
        self.run_.say("step key=c")
        m = self.run_.heard(r"crash: ([^|]+)\|([0-9a-f]+)\|([0-9a-f,]+)")
        at = simhot.Image(self.dll).line_of(int(m[3].split(",")[0], 16))
        line = (self.app / "main.c").read_text().splitlines()[at[1] - 1]
        self.assertIn("(volatile int *)16", line)
        self.assertEqual((m[1], at[2]), ("wrote to memory that is not there", "draw"))

    def test_a_loop_without_end_names_its_line(self):
        self.run_.say("step key=h")
        m = self.run_.heard(r"hang: ([0-9a-f,]+)")
        at = simhot.Image(self.dll).line_of(int(m[1].split(",")[0], 16))
        self.assertIn("for (;;)", (self.app / "main.c").read_text().splitlines()[at[1] - 1])

    def test_a_cell_names_the_line_that_drew_it(self):
        row = next(i for i, t in enumerate(self.run_.text().splitlines()) if "OLD F" in t)
        col = self.run_.text().splitlines()[row].index("OLD F")
        self.run_.say("who %d %d" % (col + 1, row))
        m = self.run_.heard(r"who: \d+ \d+\|(.+)")
        img, src = simhot.Image(self.dll), (self.app / "main.c").read_text().splitlines()
        lines = [src[img.line_of(int(h.split(",")[0], 16))[1] - 1].strip() for h in m[1].split("|")]
        self.assertTrue(lines[-1].startswith("lap_put_str(1, 1, t"), lines)
        self.assertTrue(any(t.startswith("lap_fill(") for t in lines), lines)

    def test_variables_read_and_written(self):
        img = simhot.Image(self.dll)
        rva, size, t = next((v[3], v[4], v[5]) for v in simhot.variables(img, self.app) if v[2] == "s")
        self.run_.say("mem 3 %x %d" % (rva, size))
        m = self.run_.heard(r"mem: 3 ([0-9a-f]+) ([0-9a-f]+)")
        tree = simhot.look(img, t, bytes.fromhex(m[2]), rva, "s", {"s", "s.ball", "s.ball[2]"}, base=int(m[1], 16))
        got = {i["name"]: i for i in tree["items"]}
        self.assertEqual((got["word"]["value"], got["act"]["value"], got["taps"]["value"]), ('"two"', "jump()", 0))
        two = {i["name"]: i for i in got["ball"]["items"][2]["items"]}
        self.assertEqual((two["speed"]["value"], two["name"]["value"], two["x"]["value"]), (2.5, "b2", 20))
        self.run_.say("poke %x %s" % (got["taps"]["rva"], simhot.poke("i", 4, "77")))
        self.run_.until("T77")


if __name__ == "__main__":
    unittest.main()
