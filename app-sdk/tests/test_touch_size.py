"""An app may lay out its tabs in touch(): lap_cols and lap_rows answer there too.

    python app-sdk/tests/test_touch_size.py

With LSDK_SIM_AS_IS=1 the simulator in LSDK_SIM_BUILD is used as it is.
"""
import os
import re
import shutil
import sys
import tempfile
import unittest
from pathlib import Path

SDK = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(SDK))
import lsdk  # noqa: E402

APP = '''#include "lakeshark_app.h"
#include "lakeshark_ui.h"
#include <stdio.h>
#define TABS 3
static int before = -1, page, cols, rows, taps, keyed;
static void enter(void) { before = lap_cols() + lap_rows(); }
static void draw(void)
{
    char t[80];
    lap_clear(LAP_UI_DIM);
    for (int i = 0; i < TABS; i++) lap_put_str(i * lap_cols() / TABS, 0, i == page ? "[TAB]" : " TAB ", LAP_UI_TEXT);
    snprintf(t, sizeof(t), "BEFORE=%d DRAWN=%dx%d", before, lap_cols(), lap_rows());
    lap_put_str(1, 2, t, LAP_UI_TEXT);
    snprintf(t, sizeof(t), "TOUCH=%dx%d KEY=%d PAGE=%d TAPS=%d.", cols, rows, keyed, page, taps);
    lap_put_str(1, 3, t, LAP_UI_TEXT);
}
static bool touch(int col, int row)
{
    cols = lap_cols(); rows = lap_rows(); taps++;
    if (row == 0 && cols) page = col * TABS / cols;
    return true;
}
static bool key(lap_key_t k, char ch) { (void)k; (void)ch; keyed = lap_cols(); return true; }
LAP_APP(.id = "tabs", .name = "TABS", .version = "1.0", .author = "t", .color = LAP_CYAN,
        .enter = enter, .draw = draw, .key = key, .touch = touch);
'''


class TouchSize(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = Path(tempfile.mkdtemp(prefix="lstouch-"))
        cls.addClassCleanup(shutil.rmtree, cls.tmp, ignore_errors=True)
        lsdk.new_app("tabs", "blank", cls.tmp, "t")
        cls.app = cls.tmp / "tabs"
        for f in cls.app.glob("*.c"):
            f.unlink()
        (cls.app / "main.c").write_text(APP, encoding="utf-8")
        r = lsdk.sim_build(cls.app)
        assert r.ok, r.output

    def glass(self, shape, script):
        text = []
        lsdk.sim_frames(self.app, 20, landscape=shape, script=script, text=text)
        t = text[0]
        size = re.search(r"DRAWN=(\d+x\d+)", t).group(1)
        got = re.search(r"TOUCH=(\S+) KEY=(\d+) PAGE=(\d) TAPS=(\d)\.", t).groups()
        return size, got, int(re.search(r"BEFORE=(-?\d+)", t).group(1))

    def test_a_tap_finds_its_tab(self):
        for shape in lsdk.SHAPES:
            size, got, before = self.glass(shape, "8:tap=4,4;12:key=k")
            self.assertEqual(before, 0, shape)                  # no picture yet
            self.assertEqual(got, (size, size.split("x")[0], "0", "1"), shape)

    def test_the_last_tab(self):
        size, got, _ = self.glass("tall", "8:tap=500,4")
        self.assertEqual((got[0], got[2]), (size, "2"))


if __name__ == "__main__":
    unittest.main()
