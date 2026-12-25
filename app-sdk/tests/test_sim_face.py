"""The simulator starts an app on the page a new board gives it: no HOME, MESH,
RADIOS, SET row on an upright one, and miles, feet and F.

    python app-sdk/tests/test_sim_face.py

With LSDK_SIM_AS_IS=1 the simulator in LSDK_SIM_BUILD is used as it is.
"""
import os
import re
import shutil
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

SDK = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(SDK))
import lsdk  # noqa: E402

DRAW = '''static void draw(void)
{
    lap_caps_t c;
    lap_caps(&c, sizeof(c));
    lap_clear(LAP_UI_DIM);
    char t[48];
    snprintf(t, sizeof(t), "ROWS=%d UNITS=%u.", lap_rows(), (unsigned)c.display_flags);
    lap_put_str(1, 1, t, LAP_UI_TEXT);
}
'''


class Face(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = Path(tempfile.mkdtemp(prefix="lsface-"))
        cls.addClassCleanup(shutil.rmtree, cls.tmp, ignore_errors=True)
        os.environ.pop("LAPSIM_UNITS", None)
        lsdk.new_app("face", "blank", cls.tmp, "t")
        cls.app = cls.tmp / "face"
        main = cls.app / "main.c"
        s = main.read_text(encoding="utf-8")
        a, b = s.index("static void draw(void)"), s.index("static bool key(")
        main.write_text(s[:a] + DRAW + "\n" + s[b:], encoding="utf-8")
        r = lsdk.sim_build(cls.app)
        assert r.ok, r.output

    def glass(self, shape):
        text = []
        lsdk.sim_frames(self.app, 10, landscape=shape, text=text)
        return text[0]

    def rows(self, text):
        return int(re.search(r"ROWS=(\d+)", text).group(1))

    def test_no_tab_row(self):
        for shape in lsdk.SHAPES:
            self.assertNotRegex(self.glass(shape), "HOME.*MESH.*RADIOS", shape)

    def test_the_tab_row_took_rows_from_the_app(self):
        new = self.rows(self.glass("tall"))
        with mock.patch.dict(lsdk.SHAPES, tall=[]):
            old = self.glass("tall")
        self.assertRegex(old, "HOME.*MESH.*RADIOS")
        print("\nan upright app has %d rows, %d with the tab row" % (new, self.rows(old)))
        self.assertGreater(new, self.rows(old))

    def test_units(self):
        for shape in lsdk.SHAPES:
            self.assertIn("UNITS=1.", self.glass(shape), shape)
        with mock.patch.dict(os.environ, LAPSIM_UNITS="metric"):
            self.assertIn("UNITS=2.", self.glass("tall"))


if __name__ == "__main__":
    unittest.main()
