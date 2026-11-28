from fractions import Fraction
from itertools import permutations
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from lr_peak_pair_bounds import audit, elapsed_ns, envelope, BOARDS, CENTERS


def capture():
    handheld, desktop = BOARDS
    def boundary(kind, board, n):
        return dict(board=board, kind=kind, stats=f"fail=0 points={n} loaded=0 sweep_passes={n}",
                    screen=board, absent=True, correction="0")
    rows = [boundary("start", board, 0) for board in BOARDS]
    i = 0
    modes = list(permutations(("immediate", "centered", "separated")))
    for block, order in enumerate(permutations(CENTERS)):
        for slot, hz in enumerate(order):
            rows.append(dict(kind="tune", board=handheld, block=block, slot=slot, hz=hz))
            for mode in modes[(block+slot) % 6]:
                i += 1
                base = 1_000_000_000 * i
                hs = ds = base
                if mode == "centered":
                    hs += 60_000_000
                elif mode == "separated":
                    if (block+slot) % 2: ds += 150_000_000
                    else: hs += 300_000_000
                p = dict(block=block, slot=slot, hz=hz, mode=mode, delay_ms=60)
                t = hs//1000 + 900_000
                rows.append(dict(**p, kind="peak", board=handheld, ordinal=i, sent_ns=hs, end_ns=hs+50_000_000,
                                 t1_us=t+10_000, t2_us=t+20_000, t3_us=t+22_000, reads=8, db10=-90))
                rows.append(dict(**p, kind="stock", board=desktop, sent_ns=ds, point_ns=ds+190_000_000,
                                 end_ns=ds+195_000_000, reply="result=ESP_OK recovery=ESP_OK"))
    return rows + [boundary("end", board, 54 if board==desktop else 0) for board in BOARDS]


class PeakBoundsTest(unittest.TestCase):
    def test_outward_for_both_clock_directions(self):
        for delta in (-30_000_000, -1, 0, 1, 30_000_000):
            for rate in (999000, 999900, 1000000, 1001000):
                actual = Fraction(delta * 10**9, rate)
                self.assertLessEqual(elapsed_ns(delta, 1000, True), actual)
                self.assertGreaterEqual(elapsed_ns(delta, 1000, False), actual)

    def test_jittered_anchors_enclose_known_dwell(self):
        for drift in (-1000, 0, 1000):
            rows = []
            for i in range(10):
                t = 100000*i + 31230
                device = lambda us: (us*(1000000+drift))//1000000
                rows.append(dict(t2_us=device(t), t3_us=device(t+3800),
                                 sent_ns=(t-i*410)*1000, end_ns=(t+3800+(9-i)*650)*1000))
            for i, row in enumerate(rows):
                low, high = envelope(row, rows, 1000)
                true = (100000*i + 31230)*1000
                self.assertLessEqual(low,true)
                self.assertGreaterEqual(high,true+3800000)
                self.assertLessEqual(high,row["end_ns"])
                self.assertGreaterEqual(low,row["sent_ns"])
            rows[-1]["t2_us"] += 1000000
            rows[-1]["t3_us"] += 1000000
            with self.assertRaisesRegex(ValueError,"clock anchors"):
                envelope(rows[0],rows,1000)

    def test_schedule_receipts_and_counter_verification(self):
        rows = capture()
        result = audit(rows,1000)
        self.assertEqual(len(result),54)
        for r in result:
            lo, hi = r["bounded_ns"]
            self.assertGreaterEqual(lo,r["host_ns"][0])
            self.assertLessEqual(hi,r["host_ns"][1])
            if r["mode"]=="separated": self.assertGreaterEqual(lo,75000000)
        rows[-1]["stats"]="fail=0 points=55 loaded=0 sweep_passes=54"
        with self.assertRaisesRegex(ValueError,"counter mismatch"): audit(rows,1000)
        rows=capture()
        next(r for r in rows if r["kind"]=="peak")["ordinal"]=99
        with self.assertRaisesRegex(ValueError,"evidence"): audit(rows,1000)


if __name__=="__main__":
    unittest.main()
