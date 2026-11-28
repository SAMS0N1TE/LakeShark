from pathlib import Path
import sys
import unittest

sys.path.insert(0,str(Path(__file__).resolve().parents[1]/"tools"))
from lr_printer_dwell_compare import CHANNELS, block_visits, compare, minimum_budgets, p95
from test_lr_printer_dwell import visit


def recording(block):
    rows = [dict(kind="start",block=block,board="COM19",usb="fixture",version="sim",caps="sim",screen="dice",
                 correction="0",app_sha="fixture",stats="loaded=0 ")]
    orders = range(6) if block == 0 else reversed(range(6))
    for order in orders:
        for dwell in ((2,20) if (order+block)%2 == 0 else (20,2)):
            row = visit(4000000000*block+5000000*len(rows))
            row.update(kind="visit",in_run_polls=0)
            row["summary"].update(order=order,dwell=dwell)
            rows.append(row)
    rows.append(dict(kind="end",board="COM19",absent=True,screen="dice",correction="0",stats="loaded=0 "))
    return rows


class CompareDwellTest(unittest.TestCase):
    def test_exact_minima_against_every_step(self):
        edges=[300,714,1133,9900,13460,13900,14520,14900,21631,39000,41010]
        steps=[(lo,hi,CHANNELS[i%3],4,-710) for i,(lo,hi) in enumerate(zip(edges,edges[1:]))]
        any_us,all_us=minimum_budgets(steps,0,48)
        for ms in range(48):
            lo=1000*ms
            costs=[min(max(b-lo,lo+999-a) for a,b,ch,_,_ in steps if ch==c) for c in CHANNELS]
            self.assertEqual((any_us[ms],all_us[ms]),(min(costs),max(costs)))
        self.assertIsNone(p95([]))
        self.assertEqual(p95(list(range(1,101))),95)

    def test_matched_exclusions_reach_both_denominators(self):
        a,b=recording(0),recording(1)
        a[1]["in_run_polls"]=1
        b[1]["summary"]["full"]=1
        r=compare([b,a],25000)
        self.assertEqual(len(r["pairs"]),12)
        self.assertEqual(sum("excluded" in p for p in r["pairs"]),2)
        for d in (2,20):
            self.assertEqual(r["totals"][d]["visits"],10)
            self.assertEqual(r["totals"][d]["queue_deltas"],[0,10,210])
        self.assertEqual(r["totals"][2],r["totals"][20])

    def test_reject_invalid_order_and_mixed_builds(self):
        a,b=recording(0),recording(1)
        a[1],a[2]=a[2],a[1]
        with self.assertRaisesRegex(ValueError,"order mismatch"):
            block_visits(a,25000)
        b[0]["app_sha"]="other"
        with self.assertRaisesRegex(ValueError,"configuration changed"):
            compare([a,b],25000)


if __name__=="__main__":
    unittest.main()
