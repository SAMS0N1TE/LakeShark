"""tools/all_apps.py: an app that does not build is on top with its reason, and the end code says so."""
import contextlib
import io
import shutil
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

SDK = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(SDK), str(SDK / "tools")]
import all_apps  # noqa: E402

MAIN = '#include "lakeshark_app.h"\nstatic void draw(void) { %s; }\nLAP_APP(.id = "%s", .name = "TRY", .sub = "try", .version = "0.1", .draw = draw);\n'


class AllApps(unittest.TestCase):
    def run_on(self, **apps):
        tmp = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, tmp, True)
        (tmp / "lib").mkdir()
        for name, body in apps.items():
            (tmp / "apps" / name).mkdir(parents=True)
            (tmp / "apps" / name / "main.c").write_text(MAIN % (body, name), encoding="utf-8")
        out = io.StringIO()
        with mock.patch.object(all_apps, "SDK", tmp), mock.patch.object(sys, "argv", ["all_apps.py"]), contextlib.redirect_stdout(out):
            code = all_apps.main()
        return code, out.getvalue().splitlines()

    def test_all_good(self):
        code, said = self.run_on(one="lap_clear(0)", two="lap_clear((int)(float)lap_millis())")
        self.assertEqual((code, len(said)), (0, 4), said)
        self.assertEqual(said[-1], "2 apps, all build for the board")

    def test_faults_are_on_top_and_end_with_an_error(self):
        code, said = self.run_on(alpha="lap_clear(0)", beta="fopen_it()", gamma="volatile char b[7000]; b[lap_millis() % 7000] = 1")
        self.assertEqual(code, 1)
        self.assertEqual({said[1].split()[0], said[2].split()[0]}, {"beta", "gamma"})
        self.assertTrue(any("stack overflow by" in s for s in said[1:3]), said)
        self.assertRegex(said[-1], "^3 apps, 2 do not build for the board: ")

    def test_a_library_no_app_uses_is_built_too(self):
        """lap_sky: a header that names a function the board cannot give, and no app that would have shown it."""
        tmp = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, tmp, True)
        (tmp / "lib").mkdir()
        (tmp / "lib/lap_good.h").write_text("#pragma once\nint abs(int);\nstatic inline int lap_good_twice(int a) { return abs(a) * 2; }\n")
        (tmp / "lib/lap_bad.h").write_text("#pragma once\ndouble sin(double);\nint lap_bad_one(void);\n")
        (tmp / "lib/lap_torn.h").write_text("#pragma once\nvoid lap_torn(nosuchtype_t *);\n")
        with mock.patch.object(all_apps, "headers", lambda: sorted((tmp / "lib").glob("*.h"))):
            self.assertEqual(all_apps.functions(tmp / "lib/lap_good.h"), ["abs", "lap_good_twice"])
            for name, words in (("lap_bad", "lap_bad_one|sin"), ("lap_torn", "nosuchtype_t")):
                r = all_apps.library(tmp / ("lib/%s.h" % name), tmp)
                self.assertFalse(r["ok"], r)
                self.assertRegex(r["why"], words)

    def test_the_catalog_signs_nothing_when_one_does_not_build(self):
        import catalog
        tmp = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, tmp, True)
        for name, body in (("good", "lap_clear(0)"), ("broken", "fopen_it()")):
            (tmp / name).mkdir()
            (tmp / name / "main.c").write_text(MAIN % (body, name), encoding="utf-8")
        argv = ["catalog.py", "--key", "none.pem", "--site", str(tmp / "site"), str(tmp / "good"), str(tmp / "broken")]
        with mock.patch.object(sys, "argv", argv), contextlib.redirect_stdout(io.StringIO()), self.assertRaises(SystemExit) as e:
            catalog.main()
        self.assertIn("nothing signed", str(e.exception))
        self.assertFalse((tmp / "site").exists())


if __name__ == "__main__":
    unittest.main()
