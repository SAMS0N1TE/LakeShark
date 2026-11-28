import copy
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from lr_wall_clock import BOARDS, NS, measure, offset_bounds


def fixture():
    status = {"loaded": "0", "last": "ESP_OK"}
    rows = [dict(phase="initial", board=b, usb=u, stats=status) for b, u in BOARDS.items()]
    offsets = {"COM19": 20 * NS, "COM20": 20 * NS + 80_000_000}
    for i in range(180):
        for board, offset in offsets.items():
            start = i * 41_000_000
            if board == "COM20":
                start += 4_000_000
            # Unequal USB travel times in the two directions.
            sample = start + (1_000_000 if board == "COM19" else 2_000_000)
            rows.append(dict(board=board, phase="probe", round=i, sent_ns=start,
                             stamp_rx_ns=start+3_000_000, wall_utc_s=(sample+offset)//NS))
    return rows + [dict(board=b, phase="final", stats=status) for b in BOARDS]


class WallClockTest(unittest.TestCase):
    def test_known_relative_offset_asymmetric_transport(self):
        report = measure(fixture(), 100)
        low, high = report["desktop_minus_handheld_at_reference_ms"]
        self.assertLessEqual(low, 80)
        self.assertGreaterEqual(high, 80)
        self.assertLess(high-low, 25)
        self.assertEqual(len(report["observed_rollovers"]), 7)
        for edge in report["observed_rollovers"]:
            low_edge, high_edge = edge["desktop_lead_ms"]
            self.assertLessEqual(low_edge, 80)
            self.assertGreaterEqual(high_edge, 80)
        wider = measure(fixture(), 1000)["desktop_minus_handheld_at_reference_ms"]
        self.assertLessEqual(wider[0], low)
        self.assertGreaterEqual(wider[1], high)

    def test_partial_mismatch_and_backward_step(self):
        records = fixture()
        with self.assertRaises(ValueError):
            measure(records[:-1], 100)
        for index, key, value in [(0, "usb", "unknown"), (4, "round", 0),
                                  (80, "wall_utc_s", 0), (-1, "stats", {})]:
            sample = copy.deepcopy(records)
            sample[index][key] = value
            with self.subTest(key=key), self.assertRaises(ValueError):
                measure(sample, 100)

    def test_incompatible_forward_step(self):
        rows = [dict(sent_ns=0, stamp_rx_ns=1_000, wall_utc_s=100),
                dict(sent_ns=NS, stamp_rx_ns=NS+1_000, wall_utc_s=104)]
        with self.assertRaises(ValueError):
            offset_bounds(rows, NS//2, 100)


if __name__ == "__main__":
    unittest.main()
