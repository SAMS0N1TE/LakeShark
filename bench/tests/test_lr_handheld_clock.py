from itertools import permutations
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from lr_handheld_clock import CENTERS, measure


class HandheldClockTest(unittest.TestCase):
    def test_held_out_peak_contains_known_host_read_time(self):
        status = dict(board="COM19", stats="loaded=0", screen="doc: dice DICE", correction="+0")
        rows = [dict(status, kind="start", usb="5B91081095", version="board=T-Display-P4 test",
                     caps="chip LR2021, caps")]
        known = []
        ordinal = 0
        for block, order in enumerate(permutations(CENTERS)):
            for slot, hz in enumerate(order):
                visit = dict(board="COM19", block=block, slot=slot, hz=hz)
                rows.append(dict(visit, kind="tune"))
                for repeat in range(3):
                    ordinal += 1
                    local = 1000 * ordinal
                    offset_ns = 421_000_000
                    host = offset_ns + 1000 * local
                    rows.append(dict(visit, kind="peak", repeat=repeat, ordinal=ordinal,
                                     sent_ns=host-100_000, end_ns=host+700_000, t1_us=local,
                                     t2_us=local+10, t3_us=local+100, reads=20, db10=-884, replayed=False))
                    if repeat == 1:
                        known.append((host+50_000, host+100_000))
        rows.append(dict(status, kind="end", absent=True))
        visits = measure(rows, 1000)
        self.assertEqual(len(visits), len(known))
        for visit, (read, close) in zip(visits, known):
            for field, timestamp in (("predicted_close_ns", close), ("predicted_peak_ns", read),
                                     ("close_ns", close), ("peak_ns", read)):
                low, high = visit[field]
                self.assertLessEqual(low, timestamp)
                self.assertGreaterEqual(high, timestamp)
        rows[3]["ordinal"] = 9
        with self.assertRaisesRegex(ValueError, "invalid RSSI"):
            measure(rows, 1000)
