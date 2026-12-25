"""A build asks for the lowest API that has what the app uses, and never
changes the level of an app that picks its own (needs the board's compiler)."""
import sys, tempfile, unittest
from pathlib import Path
SDK = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(SDK))
import lap, lapboard  # noqa: E401,E402

HEAD = '#include "lakeshark_app.h"\n'
APP = '''
static void draw(void) { %s }
LAP_APP(.id = "lowapi", .name = "LOW", .version = "0.1", .flags = LAP_CAP_NETWORK, .draw = draw);
'''


class LowApi(unittest.TestCase):
    def level(self, body, head=HEAD):
        with tempfile.TemporaryDirectory() as d:
            (Path(d) / "main.c").write_text(head + APP % body, encoding="utf-8")
            m = lap.Elf(lap.build(d, log=[]).read_bytes()).manifest
            return m["api_major"], m["api_minor"]

    def test_old_calls_only(self):
        self.assertEqual(self.level('lap_put_str(0, 0, "hi", 7);'), (2, 6))

    def test_newest_call_counts(self):
        self.assertEqual(self.level("(void)lap_tcp_listen(80);"), (2, 17))

    def test_level_looked_at_counts(self):
        self.assertEqual(self.level("\n#if defined(LAP_API_214)\nlap_clear(0);\n#endif\n"), (2, 14))

    def test_own_choice_stays(self):
        self.assertEqual(self.level("lap_clear(0);", "#define LAP_TARGET_API_210\n" + HEAD), (2, 10))

    def test_board_too_old_is_said_plainly(self):
        class Board:
            def send(self, line): pass
            def expect(self, rx, t):
                self.n = getattr(self, "n", 0) + 1
                return {1: "APP OK put"}.get(self.n) or ("APP OK data next=%d received=1" % (self.n - 1) if self.n - 1 <= self.parts
                                                        else "APP ERR verify unsupported app API")
        with tempfile.TemporaryDirectory() as d:
            (Path(d) / "main.c").write_text(HEAD + APP % "(void)lap_tcp_listen(80);", encoding="utf-8")
            data = lap.build(d, log=[]).read_bytes()
        b = Board(); b.parts = (len(data) + lapboard.CHUNK - 1) // lapboard.CHUNK
        with self.assertRaisesRegex(lapboard.BoardError, r"too old for this app, which uses API 2\.17"):
            lapboard._upload(b, data, "lowapi.lap", None, 1)


if __name__ == "__main__":
    unittest.main()
