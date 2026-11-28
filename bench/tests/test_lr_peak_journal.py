from itertools import permutations
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from lr_peak_journal import audit, select_dwell, CENTERS, BOARDS


def capture():
    h, d = BOARDS
    def boundary(kind, board):
        n = 36 if board == d and kind == "end" else 0
        return dict(board=board,kind=kind,stats=f"loaded=0 fail=0 sweep_passes={n} points={n}",
                    screen=board,absent=True,correction="0")
    rows = [boundary("start",board) for board in BOARDS]
    for block, order in enumerate(permutations(CENTERS)):
        for slot, hz in enumerate(order):
            i = 3*block+slot
            base = (i+1)*1_000_000_000
            common = dict(block=block,slot=slot,hz=hz)
            def anchor(kind, n, start):
                t = start//1000
                return dict(**common,kind=kind,ordinal=n,board=h,sent_ns=start,end_ns=start+12_000_000,
                            t1_us=t+1000,t2_us=t+2000,t3_us=t+10000,reads=4)
            def sweep(kind, start):
                return dict(**common,kind=kind,board=d,sent_ns=start,point_ns=start+120_000_000,
                            end_ns=start+125_000_000,db10=-820,reply="points=1 result=ESP_OK recovery=ESP_OK")
            rows += [dict(**common,kind="tune",board=h),
                     anchor("open",2*i+1,base),sweep("stock",base+15_000_000),
                     anchor("close",2*i+2,base+141_000_000),
                     sweep("control",base+(-220_000_000 if (block+slot)%2 else 231_000_000))]
            state = dict(rc=0,state=2,error=0,hits=7,dropped=0)
            rows.append(dict(**common,kind="buffer",board=h,
                             steps=[[base//1000+ms*1000,5,-800-j] for j,ms in enumerate((30,60,76,95,125))],
                             before=state,after=state,capacity=160,invalid=0,overflow=0))
    return rows+[boundary("end",board) for board in BOARDS]


class JournalTest(unittest.TestCase):
    def test_worst_case_and_tie_order(self):
        # A broad interval centered on the desktop is worse than a nearby narrow one.
        self.assertEqual(select_dwell([(0, 100), (40, 41), (59, 60)], (0, 100)), 1)

    def test_selection_is_independent_of_signal_level(self):
        rows = capture()
        results = audit(rows, 1000)
        self.assertEqual(len(results), 18)
        self.assertTrue(all(r["selected"] == 2 and r["bounded_ns"][1] >= r["desktop_half_ns"]
                            and r["control_ns"][0] >= 75_000_000 for r in results))
        for row in rows:
            if row["kind"] == "buffer":
                for j,s in enumerate(row["steps"]):
                    s[2] = -1200 if j==2 else -300
        second = audit(rows, 1000)
        self.assertEqual([r["selected"] for r in results], [r["selected"] for r in second])
        self.assertTrue(all(r["handheld_peak_dbm"] == -120 for r in second))

    def test_empty_or_partial_visits_stay_in_denominator(self):
        cases = (([],0,0,"empty"), (None,1,0,"overflow"), (None,0,1,"invalid"))
        for steps, overflow, invalid, reason in cases:
            with self.subTest(reason=reason):
                rows = capture()
                row = next(r for r in rows if r["kind"]=="buffer")
                if steps is not None:
                    row["steps"] = steps
                row.update(overflow=overflow,invalid=invalid)
                results = audit(rows,1000)
                self.assertEqual(len(results),18)
                self.assertEqual(results[0]["unavailable"],reason)
                self.assertNotIn("selected",results[0])

    def test_reject_bad_clock_or_mismatched_receiver(self):
        rows = capture()
        data = next(r for r in rows if r["kind"]=="buffer")
        data["steps"][1][0] = data["steps"][0][0]
        with self.assertRaisesRegex(ValueError,"buffered step"):
            audit(rows,1000)
        rows = capture()
        next(r for r in rows if r["kind"]=="stock")["board"] = BOARDS[0]
        with self.assertRaisesRegex(ValueError,"misassigned"):
            audit(rows,1000)


if __name__ == "__main__":
    unittest.main()
