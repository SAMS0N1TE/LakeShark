"""Regression checks for frequency boundaries, threshold equality, and receiver separation."""
import json
from pathlib import Path
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from lr_energy_persistence import BOARDS, GRID, summarize


def paired_fixture():
    rows = []
    for i in range(4):
        receivers = []
        for board in BOARDS:
            points = [[f, -100] for f in GRID]
            if board == "COM19":
                if i < 2:
                    points[19][1] = -75  # 2421 MHz, upper included bin in the first window
                points[20][1] = -50      # 2422 MHz, immediately outside the window
            receivers.append(dict(board=board, start_ns=i*12, end_ns=i*12+10, points=points))
        rows.append(dict(phase="sample", mode="full-pair", pair=i, receivers=receivers))
    rows.extend(dict(phase="final", board=b, stats="loaded=0 scan=chip last=ESP_OK") for b in BOARDS)
    return rows


class PersistenceTest(unittest.TestCase):
    def report(self, rows, row_sweeps=None):
        with tempfile.TemporaryDirectory() as d:
            path = Path(d)/"fixture.jsonl"
            path.write_text("\n".join(map(json.dumps, rows)))
            return summarize(path, -75, row_sweeps)

    def test_threshold_window_and_denominator(self):
        result = self.report(paired_fixture())
        handheld = result["receivers"]["COM19"]["wifi_reference_windows"][0]
        self.assertEqual((handheld["hits"], handheld["samples"], handheld["bins_at_least_half"],
                          handheld["peak_dbm"]), (2, 80, 1, -75))
        self.assertEqual(result["receivers"]["COM20"]["wifi_reference_windows"][0]["hits"], 0)

    def test_row_peak_mean_excludes_trailing_sweep(self):
        rows = paired_fixture()
        # A single -71 dBm reading in three clears -75 dBm at the peak only.
        rows[0]["receivers"][0]["points"][0][1] = -71
        # A power mean of -69 dBm (approximately) clears the threshold.
        # Averaging the three dBm numbers directly would fail this case.
        rows[1]["receivers"][0]["points"][1][1] = -64
        rows[3]["receivers"][0]["points"][2][1] = -50
        report = self.report(rows, 3)["receivers"]
        r = report["COM19"]["row_comparison"]
        self.assertEqual((r["unused_sweeps"], r["bin_rows"], r["peak_hits"], r["mean_hits"]), (1, 79, 4, 2))
        self.assertEqual(report["COM20"]["row_comparison"]["peak_hits"], 0)
        single = self.report(rows, 1)["receivers"]["COM19"]["row_comparison"]
        self.assertEqual(single["peak_hits"], single["mean_hits"])
        for n in (0, 5):
            with self.assertRaises(ValueError):
                self.report(rows, n)

    def test_incomplete_grid_and_recovery(self):
        rows = paired_fixture()
        with self.assertRaises(ValueError):
            self.report(rows[:-1])
        rows[0]["receivers"][1]["points"].pop()
        with self.assertRaises(ValueError):
            self.report(rows)

    def test_duplicate_receiver_and_round(self):
        rows = paired_fixture()
        with self.assertRaises(ValueError):
            self.report(rows[:1] + rows)
        rows[0]["receivers"][1]["board"] = "COM19"
        with self.assertRaises(ValueError):
            self.report(rows)


if __name__ == "__main__":
    unittest.main()
