"""Regression cases for the touch menu checks in check_layout.py."""
import contextlib
import io
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from check_layout import check_menu, check_tray_values


class MenuChecks(unittest.TestCase):
    def check(self, lines, count=0):
        errors = []
        with contextlib.redirect_stdout(io.StringIO()):
            check_menu(lines, [5, 10, 10, 17], 480, [{"kind": "sheet"}]*count, errors)
        return errors

    def test_value_uses_complete_source(self):
        errors = []
        lines = ["layout-value 11\tLayers\twhat is drawn over the map\twhat is",
                 "layout-value 11\tSTYLE\tcolours and fill\tcolours and",
                 "layout-value 10\tMARK\tpoint by point\tpoint by",
                 "layout-value 10\tDIAL\t123.4567891\t123.45678~",
                 "layout-value 10\tSOUND\tOFF\t"]
        self.assertEqual(check_tray_values(lines, errors), len(lines))
        self.assertEqual(len(errors), len(lines))
        errors = []
        check_tray_values(["layout-value 10\tLAYERS\t5 on\t5 on",
                           "layout-value 9\tFIX\t30 seconds\t30 s",
                           "layout-value 10\tDRAW LINE\t\t"], errors)
        self.assertEqual(errors, [])

    def test_compare_painted_value(self):
        errors = []
        lines = ["layout-frame 0,0,10,17", "layout-value 10\tSOUND\tOFF\tOFF",
                 'layout-key {"kind":"sheet","labels":[[10,0,50,17],[20,17,30,17]]}',
                 "  1   OF "]
        check_tray_values(lines, errors)
        self.assertEqual(errors, ["tray glyphs SOUND: 'OFF' became 'OF '"])

    def test_two_entry_windows(self):
        for name, count, pages in [("SEARCH WHERE", 39, 20), ("CELL OPTIONS", 21, 11)]:
            errors = self.check([f" 14 = {name} ====== 3-4 of {count} ="])
            self.assertIn("only 2 menu entries visible", errors)
            self.assertIn(f"{pages} pages for {count} menu entries", errors)

    def test_live_counter_is_not_a_menu_title(self):
        self.assertEqual(self.check([" 12 = 1-5 of 7 ===================== 0 messages/s ="]), [])
        errors = self.check([" 49 +-NFM OPTIONS / RTL-SDR----------------- 1-3 of 7 -+"])
        self.assertIn("only 3 menu entries visible", errors)

    def test_count_paths_and_distinct_hits(self):
        keys = ["layout-menu keys 21 8 3 1 14 1 8"]
        keys.extend(f"layout-hit {i}" for i in range(8, 16))
        self.assertEqual(self.check(keys, 8), [])
        self.assertIn("duplicate menu target", self.check(keys[:-1]+["layout-hit 13"], 8))
        self.assertIn("menu takes 4 taps", self.check(keys+["layout-option 4 0 2\\tGAIN"], 8))
        deep = ["layout-menu keys 8 8 1 3 14 0 0", "layout-route choice", *keys[1:]]
        self.assertIn("menu takes 4 taps", self.check(deep, 8))

    def test_last_page_starts_after_two_full_pages(self):
        last = ["layout-menu keys 21 5 3 1 14 2 16"] + [f"layout-hit {i}" for i in range(16,21)]
        self.assertEqual(self.check(last, 5), [])
        repeated = ["layout-menu keys 21 8 3 1 14 2 13"] + [f"layout-hit {i}" for i in range(13,21)]
        self.assertIn("overlapping or skipped menu page", self.check(repeated, 8))

    def test_page_key_under_tray_edge(self):
        lines = ["layout-menu keys 1 1 1 1 14 0 0", "layout-hit 0"]
        keys = [{"kind": "page", "box": [5, 214, 230, 60]}, {"kind": "sheet"}]
        for extra, expected in [([], ["menu cuts through page key"]), (["layout-trim 210,248"], [])]:
            errors = []
            with contextlib.redirect_stdout(io.StringIO()):
                check_menu(lines + extra, [5, 10, 10, 17], 480, keys, errors)
            self.assertEqual(errors, expected)

    def test_six_band_rows_preserve_picture(self):
        rows = [f"layout-hit {i}" for i in range(6)]
        self.assertEqual(self.check(["layout-menu rows 12 6 2 2 14 0 0", *rows], 6), [])
        errors = self.check(["layout-menu rows 12 6 2 2 11 0 0", *rows], 6)
        self.assertIn("menu covers upper half", errors)


if __name__ == "__main__":
    unittest.main()
