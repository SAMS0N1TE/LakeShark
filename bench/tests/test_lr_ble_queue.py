from itertools import permutations
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from lr_ble_queue import change, pauses, workloads


def snap(ms, accepted, read, lost):
    return dict(ms=ms, lease=4, accepted=accepted, lost=lost, read=read, held=0, full=0)


class QueueTests(unittest.TestCase):
    def test_boundary_backlog_and_denominator(self):
        rows = []
        for block, order in enumerate(permutations(("idle", "summary", "bins"))):
            for mode in order:
                a, b = snap(100, 12, 10, 100), snap(4100, 38, 35, 102)
                result = {"summary": dict(frames=32, fps=83),
                          "bins": dict(frames=32, chunks=128, callback_span_us=375000), "idle": {}}[mode]
                rows.append(dict(block=block, mode=mode, before=a, after=b, mhz=2426, work_ms=0, result=result))
        report = workloads(rows)
        self.assertEqual(report["idle"]["read"], 25*6)
        self.assertEqual(report["idle"]["accounted"], 28*6)
        self.assertAlmostEqual(report["idle"]["loss_percent"], 100*2/28)
        with self.assertRaises(ValueError):
            workloads(rows[1:])

    def test_reject_reset_replaced_lease_and_impossible_depth(self):
        a, b = snap(123, 12, 10, 8), snap(200, 14, 13, 9)
        for bad in (dict(b, lease=5), dict(b, lost=0), dict(b, read=4), dict(b, held=7)):
            with self.assertRaises(ValueError):
                change(a, bad)

    def test_pause_keeps_existing_queue_contents(self):
        rows = []
        for duration in (250, 500)*6:
            a = snap(1000, 24, 20, 5)
            b = snap(1000 + duration, 28, 20, 20)
            c = snap(2000, 40, 40, 20)
            rows.append(dict(requested_ms=duration, before=a, after=b, recovered=c))
        report = pauses(rows)
        self.assertEqual(report[250]["accepted"], 24)
        self.assertEqual(report[500]["full_at_resume"], 6)
        rows[0]["after"]["read"] += 1
        with self.assertRaises(ValueError):
            pauses(rows)


if __name__ == "__main__":
    unittest.main()
