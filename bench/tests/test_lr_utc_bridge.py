import copy
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]/"tools"))
from lr_utc_bridge import bridge, report

NS = 1_000_000_000


def anchors():
    records = []
    for side, offset in (("before", 0), ("after", 10*NS)):
        for i in range(128):
            t = offset + 2*NS + i*17_000_000
            for name, origin in (("up", 0), ("utc", 100*NS + 15_000_000)):
                records.append((side, name, t, t+4_000_000, (t+1_000_000+origin)//NS))
    return records


class ClockBridgeTest(unittest.TestCase):
    def test_bounds_cover_entire_interval(self):
        interval, _, counts = bridge(anchors(), [(5*NS, 11*NS)], 200)
        self.assertLessEqual(interval[0], 100*NS + 15_000_000)
        self.assertGreaterEqual(interval[1], 100*NS + 15_000_000)
        self.assertLess(interval[1]-interval[0], 100_000_000)
        self.assertEqual(counts["up"], {"before": 128, "after": 128})

    def test_missing_anchor_after_acquisition_or_discontinuous_clock(self):
        with self.assertRaises(ValueError):
            bridge(anchors(), [(8*NS, 13*NS)], 200)
        probes = [r for r in anchors() if r[:2] != ("before", "up")]
        with self.assertRaises(ValueError):
            bridge(probes, [(5*NS, 11*NS)], 200)
        probes = [(*r[:4], r[4]+3) if r[:2] == ("after", "utc") else r for r in anchors()]
        with self.assertRaises(ValueError):
            bridge(probes, [(5*NS, 11*NS)], 200)

    def test_journal_pages_and_half_open_millisecond_reports(self):
        # The FFT reader has its own binary integrity tests.
        records = ["anchor %s %s %d %d %d" % r for r in anchors()]
        runs = []
        for i in range(6):
            start = 5_000_000 + i*1_000_000
            runs.append((2402000000, 1, [(start+j*1000, b"") for j in range(128)]))
            records.append("operation %d %d" % ((start-25_000)*1000, (start+160_000)*1000))
        owners = [("strip", 5000), ("strip", 5127)]
        records += ["journal hold stored=2 dropped=0",
                    "[app lr_clock_bench] bench peer=strip event_ms=5000 rssi=-72 total=1",
                    "[app lr_clock_bench] bench peer=strip event_ms=5127 rssi=-71 total=2",
                    "journal page end=2 stored=2", "complete sessions=6 frames=768 idle=1 dice=1"]
        with TemporaryDirectory() as tmp, patch("lr_utc_bridge.read", return_value=(runs, owners)):
            path = Path(tmp)/"trial.log"
            path.write_text("\n".join(records))
            r = report(path, 200)
            self.assertEqual(len(r["owner_reports_inside_callback_intervals"]), 1)
            self.assertEqual(r["journal"]["retained"], 2)
            bad = copy.copy(records)
            bad[-2] = "journal page end=1 stored=2"
            path.write_text("\n".join(bad))
            with self.assertRaises(ValueError):
                report(path, 200)


if __name__ == "__main__":
    unittest.main()
