"""The build counts how deep an app goes on the board's stack: what is in the sum, what is only named, when it stops."""
import json
import re
import sys
import tempfile
import unittest
from pathlib import Path

SDK = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(SDK))
import lap  # noqa: E402
import lsdk  # noqa: E402
import stackuse  # noqa: E402

HEAD = '#include "lakeshark_app.h"\n#include "lakeshark_ui.h"\n#include <stdio.h>\n#include <stdlib.h>\n#include <string.h>\n'
FOOT = '\nLAP_APP(.id = "try", .name = "TRY", .sub = "try", .version = "0.1", .draw = draw%s);\n'


def build(body, more=""):
    with tempfile.TemporaryDirectory() as tmp:
        d = Path(tmp) / "ntry"             # \\n in its path, as the compiler writes it
        d.mkdir()
        (d / "main.c").write_text(HEAD + body + FOOT % more, encoding="utf-8")
        return lsdk.build(d)


def use(r, kind="draw"):
    return next(u for u in r.stack[0] if u.kind == kind)


class Stack(unittest.TestCase):
    def test_it_says_one_line(self):
        r = build('static void draw(void) { lap_put_str(0, 0, "HI", LAP_UI_TEXT); }')
        self.assertTrue(r.ok, r.output)
        self.assertRegex(r.output, r"(?m)^stack: draw \d+ B of 6\.\d KB$")

    def test_a_large_frame_stops_the_build_at_its_line(self):
        r = build('static void draw(void)\n{\n    volatile char big[7000]; big[lap_millis() % 7000] = 1;\n}')
        self.assertFalse(r.ok)
        p = r.problems[0]
        self.assertEqual((p["severity"], p["line"]), ("error", 6))
        self.assertIn("draw() alone takes", p["message"])

    def test_the_same_buffer_as_a_static_costs_nothing(self):
        r = build('static void draw(void) { static volatile char big[7000]; big[lap_millis() % 7000] = 1; }')
        self.assertTrue(r.ok, r.output)
        self.assertLess(use(r).bytes, 200)

    def test_the_boards_calls_are_in_the_sum(self):
        """The crash this is for: a middling buffer above lap_map_draw."""
        b = stackuse.board()["calls"]["lap_map_draw"]
        body = 'static void draw(void) { volatile char t[%d]; t[lap_millis() %% %d] = 1; lap_map_draw(0, 0, 9, 9, 43, -71, 9, 0, 0); }'
        n = stackuse.room("draw") - b
        self.assertFalse(build(body % (n + 64, n)).ok)
        r = build(body % (max(n - 200, 16), max(n - 200, 16)))
        self.assertTrue(r.ok, r.output)
        self.assertEqual([p["severity"] for p in r.problems], ["warning"], r.output)

    def test_a_decimal_costs_more(self):
        body = 'static void draw(void) { char t[32]; snprintf(t, sizeof t, "%s", %s); lap_put_str(0, 0, t, LAP_UI_TEXT); }'
        put = lambda f, v: body.replace('"%s", %s', '"%s", %s' % (f, v))
        plain, dec, both = (build(put(*x)) for x in (("%u 100%%", "(unsigned)lap_millis()"), ("%.1f", "lap_millis() * .1"), ("%%f %d", "(int)lap_millis()")))
        b = stackuse.board()
        more = b["calls"]["snprintf"] - b["without_decimals"]["snprintf"]
        self.assertGreater(more, 300)
        self.assertGreaterEqual(use(dec).bytes - use(plain).bytes, more - 32)
        self.assertLess(abs(use(both).bytes - use(plain).bytes), 64)

    def test_every_way_in_is_looked_at(self):
        r = build('static void draw(void) {}\nstatic bool key(lap_key_t k, char c) { volatile char big[5000]; big[lap_millis() % 5000] = c; return k == LAP_KEY_CHAR; }', ", .key = key")
        self.assertEqual(r.stack[0][0].kind, "key")
        self.assertGreater(stackuse.room("key"), stackuse.room("draw"))

    def test_a_services_tick_is_looked_at(self):
        r = build('static void work(void) { volatile char big[4000]; big[lap_millis() % 4000] = 1; }\nstatic void draw(void) { lap_service_start(&(lap_service_t){ work, 0, 100 }); }')
        self.assertTrue(r.ok, r.output)
        self.assertGreater(use(r, "tick").bytes, 4000)

    def test_what_cannot_be_followed_is_named(self):
        r = build('static int __attribute__((noinline)) down(int n) { volatile char t[32]; t[n & 31] = 1; return n ? down(n - 1) * 3 + t[0] : 1; }\n'
                  'static void (*volatile hook)(void);\nstatic void draw(void) { if (hook) hook(); lap_log("%d", down((int)lap_millis() & 7)); lap_clear(0); }')
        self.assertTrue(r.ok, r.output)
        line = next(x for x in r.output.splitlines() if "stack: " in x)
        self.assertIn("down calls itself", line)
        self.assertIn("draw calls through a pointer", line)

    def test_the_library_is_followed(self):
        r = build('#include "lap_crypt.h"\nstatic void draw(void) { static uint8_t out[32]; lap_hmac_sha256(out, 32, out, 32, out); }')
        self.assertTrue(r.ok, r.output)
        self.assertIn("lap_hmac_sha256", [c[0] for c in use(r).chain])
        self.assertGreater(use(r).bytes, 200)

    def test_the_librarys_c_functions_are_found(self):
        r = build('#include "lap_c.h"\nstatic void draw(void) { int n = 0; static char t[8]; sscanf(t, "%d", &n); lap_clear(n); }')
        self.assertTrue(r.ok, r.output)
        self.assertNotIn("newer", r.output)
        self.assertIn("sscanf", [c[0] for c in use(r).chain])

    def test_stopping_capture_counts_the_wifi_rpc_path(self):
        # The universal image can format an RPC diagnostic as it stops capture.
        self.assertGreaterEqual(stackuse.board()["calls"]["lap_capture_stop"], 1872)
        body = ('static void draw(void) { volatile char t[%d]; '
                'lap_capture_stop(LAP_CAPTURE_WIFI); t[lap_millis() %% sizeof t] = 1; }')
        small = build(body % 32)
        self.assertTrue(small.ok, small.output)
        self.assertIn("lap_capture_stop", [call[0] for call in use(small).chain])
        big = build(body % (stackuse.room("draw") - 1872 + 64))
        self.assertFalse(big.ok, big.output)
        self.assertIn("stack overflow", big.output)

    def test_the_table_knows_every_call(self):
        b = stackuse.board()
        names = set(re.findall(r"^(\w+)", (SDK / "exports.txt").read_text(encoding="utf-8"), re.M))
        self.assertEqual(sorted(names - set(b["calls"]) - set(b["absent"])), [], "run tools/fwstack.py on a new image")
        self.assertGreater(b["calls"]["lap_map_draw"], b["calls"]["lap_cols"])
        self.assertLess(max(b["entry"].values()) + b["system"], b["stack"] / 3)
        json.dumps(b)


if __name__ == "__main__":
    unittest.main()
