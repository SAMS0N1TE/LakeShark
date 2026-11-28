"""Regression checks for coverage and conservative timing in dual-radio trials."""
from pathlib import Path
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from lr_pair_report import load, summarize


class PairReport(unittest.TestCase):
    def test_overlap_excludes_uncertain_edges(self):
        w = dict(sent=8.00, first_result=9.04, ms=1000, levels={2402000000: -65})
        events = [("printer", x) for x in (7.5, 8.00, 8.50, 9.02)]
        # The two tightest references constrain host minus device time near zero.
        clocks = [(1.99, 2.01, 1), (10.00, 10.01, 10)]
        stats = summarize([w], events, clocks)
        self.assertEqual(stats["timed_overlap"]["reports"], {"printer": 1})
        self.assertEqual(stats["observer_reports"]["printer"], 4)
        self.assertEqual(stats["center_samples_dbm"]["BLE 37"]["n"], 1)
        self.assertNotIn("Wi-Fi 6", stats["center_samples_dbm"])
        self.assertIsNone(summarize([w], events, [])["timed_overlap"])

    def test_rejects_missing_bins_and_failed_restore(self):
        start = "0.0 >>> lora lrchip sweep 2402000000 2404000000 2000000 1000\n"
        points = "0.5 lrchip: 2402000000 -92.5\n0.6 lrchip: 2404000000 -86.5\n"
        end = "0.7 lrchip sweep: points=2 ms=450 strongest=2404000000 Hz -86.5 dBm result=ESP_OK recovery=ESP_OK\n"
        with tempfile.TemporaryDirectory() as root:
            path = Path(root) / "test.log"
            path.write_text(start + points + end)
            windows, _, _ = load(path)
            self.assertEqual(len(windows), 1)
            path.write_text(start + points.splitlines(keepends=True)[0] + end)
            with self.assertRaisesRegex(ValueError, "incomplete RSSI grid"):
                load(path)
            path.write_text(start + points + end.replace("recovery=ESP_OK", "recovery=ESP_FAIL"))
            with self.assertRaisesRegex(ValueError, "recovery"):
                load(path)


if __name__ == "__main__":
    unittest.main()
