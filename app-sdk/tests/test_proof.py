"""Recorded tests (simtest.py), the check (checkapp.py) and the kept library objects (lap.library).

    python app-sdk/tests/test_proof.py
"""
import http.client
import os
import shutil
import sys
import tempfile
import threading
import unittest
from pathlib import Path

SDK = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(SDK), str(SDK / "studio")]
import checkapp  # noqa: E402
import lap  # noqa: E402
import lsdk  # noqa: E402
import simtest  # noqa: E402

TMP = Path(tempfile.mkdtemp(prefix="lsproof-"))


def tearDownModule():
    shutil.rmtree(TMP, ignore_errors=True)


def app(name, change=lambda s: s):
    a = lsdk.new_app(name, "blank", TMP / name)
    a = Path(a or TMP / name)
    main = a / "main.c"
    main.write_text(change(main.read_text(encoding="utf-8")), encoding="utf-8", newline="\n")
    return a


def built(a):
    r = lsdk.sim_build(a, quick=True)
    assert r.ok, r.output
    return a


def tap(a, word):
    """What Studio's page sends for a finger on a word, on the tall screen."""
    with simtest.Stage(a) as st:
        st.run(2)
        col, row = simtest.find(st.text(), word)
        _, _, cw, ch = st.size
    return "%d %d" % (col * cw + cw // 2, row * ch + ch // 2)


class Words(unittest.TestCase):
    GLASS = ["  HELLO", " +- HELLOS -+", " | press HELLO |", "", " | HELLO | | OPTIONS |"]

    def test_the_lowest_first_and_whole_words_before_parts(self):
        self.assertEqual(simtest.find(self.GLASS, "HELLO")[1], 4)
        self.assertEqual(simtest.find(self.GLASS, "HELLO", 2)[1], 2)
        self.assertEqual(simtest.find(self.GLASS, "HELLOS")[1], 1)
        self.assertIsNone(simtest.find(self.GLASS, "GONE"))

    def test_a_file_reads_back_as_it_was_written(self):
        text = '# about it\nshapes tall square\nno radio\n12 tap "SAVE AS" 2\n14 key enter\n20 see "a \\"b\\""\n30 look\n\n[tall 30]\n| a |\n|\n[square 30]\n|b\n'
        t = simtest.parse(text)
        self.assertEqual((t["about"], t["shapes"], t["radio"], len(t["steps"])), ("about it", ["tall", "square"], False, 4))
        again = simtest.parse(simtest.write(t))
        strip = lambda t: {**t, "steps": [s[:3] for s in t["steps"]]}
        self.assertEqual(strip(t), strip(again))

    def test_a_bad_line_says_which(self):
        for bad in ("tap HELLO", "10 fly", "10 key nothing-like-it"):
            with self.assertRaisesRegex(simtest.TestError, r"\b1\b"):
                simtest.parse(bad)


@unittest.skipUnless(lsdk.sim_is_dll(), "the Windows simulator")
class Played(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.app = built(app("played"))
        cls.name = "HELLO"

    def test_a_recording_becomes_words_and_plays_the_same_on_every_shape(self):
        at = tap(self.app, self.name)
        raw = [(0, "step release"), (40, "step release"), (400, "touch down " + at), (480, "touch up " + at),
               (900, "in 68"), (1300, "in 6F")]
        t = simtest.from_recording(self.app, raw, "tall")
        self.assertEqual([s[1:3] for s in t["steps"]], [("tap", '"%s"' % self.name), ("key", "h"), ("key", "o"), ("look", "")])
        self.assertEqual(t["shapes"], ["tall", "wide", "square"])
        simtest.save(self.app, "two then options", t)
        self.assertTrue(simtest.run(self.app, "two then options", accept=True)["ok"])
        self.assertIn("RESET COUNT", (self.app / "tests" / "two then options.test").read_text(encoding="utf-8"))
        for _ in range(3):
            r = simtest.run(self.app, "two then options")
            self.assertTrue(r["ok"], r)

    def test_a_change_on_the_screen_is_found_and_can_be_kept(self):
        a = built(app("changed"))
        simtest.save(a, "one", simtest.parse('10 tap "HELLO"\n20 look\n'))
        self.assertTrue(simtest.run(a, "one", accept=True)["ok"])
        self.assertIn("last one", (a / "tests" / "one.test").read_text(encoding="utf-8"))
        main = a / "main.c"
        main.write_text(main.read_text(encoding="utf-8").replace("last one", "the last"), encoding="utf-8", newline="\n")
        built(a)
        r = simtest.run(a, "one")
        self.assertEqual([s["ok"] for s in r["shapes"]], [False] * 3)
        self.assertIn("1 row changed", r["shapes"][0]["why"])
        self.assertTrue(simtest.run(a, "one", accept=True)["ok"])
        self.assertTrue(simtest.run(a, "one")["ok"])

    def test_a_crash_fails_and_names_its_line(self):
        a = built(app("falls", lambda s: s.replace("    s.hellos++;", "    if (++s.hellos == 2) *(volatile int *)0 = 1;")))
        simtest.save(a, "twice", simtest.parse('10 key h\n20 key h\n30 see "x"\n'))
        r = simtest.run(a, "twice")
        self.assertFalse(r["ok"])
        self.assertEqual(r["shapes"][0]["fault"]["stack"][0]["path"], "main.c")

    def test_a_key_that_never_returns_is_a_hang_with_its_line(self):
        a = built(app("stuck", lambda s: s.replace("    s.hellos++;", "    s.hellos++;\n    for (volatile int spin = 1; spin; ) {}")))
        line = next(i for i, l in enumerate((a / "main.c").read_text(encoding="utf-8").splitlines(), 1) if "spin" in l)
        simtest.save(a, "once", simtest.parse("shapes tall\n10 key h\n20 look\n"))
        r = simtest.run(a, "once")["shapes"][0]
        self.assertEqual((r["ok"], r["fault"]["kind"], r["fault"]["stack"][0]["line"]), (False, "hang", line))

    def test_the_check_reads_what_is_there(self):
        rows = checkapp.check(self.app)
        by = {r["id"]: r for r in rows}
        self.assertFalse([r for r in rows if r["level"] == "bad"], rows)
        self.assertEqual(by["api"]["fix"], "target:LAP_TARGET_API_21")
        self.assertLess(by["stack"]["part"], by["stack"]["of"])
        self.assertEqual({"screen-tall", "screen-wide", "screen-square"} - set(by), set())

    def test_the_check_finds_words_past_the_edge_on_one_shape(self):
        a = app("wide1", lambda s: s.replace("    /* what is happening now", '    lap_put_str(0, 5, "%s", LAP_UI_TEXT);\n    /* what is happening now' % ("wide " * 12)))
        rows = [r for r in checkapp.check(a) if r["id"].startswith("cut-")]
        self.assertTrue(rows)
        line = next(i for i, l in enumerate((a / "main.c").read_text(encoding="utf-8").splitlines(), 1) if "wide wide" in l)
        self.assertEqual({(r["path"], r["line"]) for r in rows}, {("main.c", line)})


class Board(unittest.TestCase):
    def test_asking_for_less_builds_an_app_that_asks_for_less(self):
        a = app("older")
        self.assertIn("LAP_TARGET_API_21", checkapp.fix(a, "target:LAP_TARGET_API_21"))
        r = lsdk.build(a)
        self.assertTrue(r.ok, r.output)
        self.assertEqual((r.manifest["api_major"], r.manifest["api_minor"]), (2, 1))
        with self.assertRaises(ValueError):
            checkapp.fix(a, "target:SOMETHING")

    def test_a_deep_stack_is_said_with_its_line(self):
        a = app("deep", lambda s: s.replace("static void draw(void)\n{", "static void draw(void)\n{\n    volatile char big[9000]; big[lap_millis() % 9000] = 1;"))
        self.assertIn("big[9000]", (a / "main.c").read_text(encoding="utf-8"))
        row = checkapp.check_stack(a)[0]
        self.assertEqual((row["level"], row["path"]), ("bad", "main.c"))
        self.assertGreater(row["part"], 9000)

    def test_the_kept_library_makes_the_same_file(self):
        a = app("same")
        first = Path(lap.build(a, TMP / "one.lap", [])).read_bytes()
        objects = lap.library(lap.compiler())
        shutil.rmtree(objects[0].parent)
        self.assertEqual(first, Path(lap.build(a, TMP / "two.lap", [])).read_bytes())
        self.assertTrue(all(o.with_suffix(".ci").is_file() for o in lap.library(lap.compiler())))


class Server(unittest.TestCase):
    def test_a_body_nobody_read_does_not_spoil_the_next_request(self):
        import server
        os.environ["LSDK_STUDIO_SETTINGS"] = str(TMP / "settings.json")
        srv = server.serve(0, TMP)
        threading.Thread(target=srv.serve_forever, daemon=True).start()
        try:
            port = srv.server_address[1]
            c = http.client.HTTPConnection("127.0.0.1", port, timeout=10)
            for _ in range(2):
                c.request("POST", "/api/rec/drop", '{"a": 1}', {"X-Studio": "1", "Origin": "http://127.0.0.1:%d" % port})
                r = c.getresponse()
                r.read()
                self.assertEqual(r.status, 200)
        finally:
            srv.shutdown()
            srv.server_close()


if __name__ == "__main__":
    unittest.main()
