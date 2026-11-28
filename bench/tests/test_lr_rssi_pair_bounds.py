from itertools import permutations, product
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from lr_rssi_pair_bounds import BOARDS, CENTERS, analyze, separation


def recording():
    def boundary(kind, n):
        return [dict(kind=kind, board=b, counters=dict(loaded="0", points=n, sweep_passes=n)) for b in BOARDS]
    rows = boundary("start", 0)
    clock = 1_000_000_000
    for block, order in enumerate(permutations(CENTERS)):
        for slot, hz in enumerate(order):
            modes = ("parallel", "separated") if (block+slot) % 2 == 0 else ("separated", "parallel")
            for mode in modes:
                boards = BOARDS if (block+slot) % 2 == 0 else BOARDS[::-1]
                for i, board in enumerate(boards):
                    start = clock + (i*100_000_000 if mode == "separated" else 0)
                    rows.append(dict(kind="point", block=block, slot=slot, board=board, mode=mode, hz=hz,
                                     sent_ns=start, point_ns=start+10_000_000, end_ns=start+15_000_000,
                                     points=1, result="ESP_OK", recovery="ESP_OK", dbm=-75 if board==BOARDS[0] else -70))
                clock += 200_000_000
    return rows + boundary("end", 36)


class RssiPairTest(unittest.TestCase):
    def test_bounds_match_brute_force(self):
        for a, b, c, d in product(range(4), repeat=4):
            if a <= b and c <= d:
                possible = [abs(x-y) for x in range(a, b+1) for y in range(c, d+1)]
                self.assertEqual(separation((a,b),(c,d)), (min(possible), max(possible)))

    def test_inclusive_threshold_and_separated_control(self):
        rows = recording()
        for limit, parallel, separated in ((9, "uncertain", "outside"), (10, "within", "outside"),
                                            (90, "within", "uncertain"), (110, "within", "within")):
            pairs = analyze(rows, limit)
            self.assertEqual(len(pairs), 36)
            self.assertTrue(all(p["category"] == (parallel if p["mode"] == "parallel" else separated) for p in pairs))
            self.assertTrue(all(p["desktop_minus_handheld_db"] == 5 for p in pairs))
        rows[-1]["counters"]["points"] -= 1
        with self.assertRaisesRegex(ValueError, "counter mismatch"):
            analyze(rows, 75)


if __name__ == "__main__":
    unittest.main()
