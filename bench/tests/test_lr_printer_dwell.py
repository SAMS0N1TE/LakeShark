from pathlib import Path
import sys
import unittest

sys.path.insert(0,str(Path(__file__).resolve().parents[1]/"tools"))
from lr_printer_dwell import analyze_visit, queue_delta, timestamp_masks, VISIT_US, WRAP_MS
from lr_rssi_pair_bounds import separation


def visit(start):
    end=start+VISIT_US
    lo=start-50
    rows=[]
    while lo<end:
        hi=lo+11700
        rows.append([lo,hi,37+len(rows)%3,4,-855])
        lo=hi
    ms=start//1000
    ads=[[(ms+i)%WRAP_MS,-65,1] for i in (0,1,1,2999,3000)]
    summary=dict(start=start,last=end+450000,state=2,ble=1,order=0,steps=len(rows),ads=len(ads),bad=0,full=0)
    return dict(summary=summary,steps=rows,adverts=ads,
                queues=["0,1,0,0 ble=0,1,0,25,40","0,1,-4,0 ble=0,1,0,26,61"])


class PrinterDwellTest(unittest.TestCase):
    def test_integer_windows_match_exhaustive_interval_comparisons(self):
        steps=[[0,1001,37,3,-550],[1001,9182,38,5,-810],[9182,16000,39,4,-780],
               [16000,16181,37,1,-1080]]
        for budget in (0,998,999,1000,1001,8000,10000,25000):
            near,inside=timestamp_masks(steps,0,20,budget)
            for i in range(20):
                t=(i*1000,i*1000+999)
                possible=contained=0
                for l,u,c,_,_ in steps:
                    if separation((l,u),t)[1]<=budget:
                        possible|=1<<(c-37)
                    if l<=t[0] and t[1]<=u:
                        contained|=1<<(c-37)
                self.assertEqual((near[i],inside[i]),(possible,contained))

    def test_wrap_edges_duplicates_and_queue_accounting(self):
        for start in ((WRAP_MS-2)*1000+237, 803000237):
            v=analyze_visit(visit(start),25000)
            self.assertEqual((v["eligible"],v["edge_excluded"],v["reference_ms"]),(3,2,2999))
            self.assertEqual(v["reports"][0],v["reports"][1])
            self.assertEqual(v["queue_delta"],[0,1,21])
        v=analyze_visit(visit(800000000),25000)
        self.assertEqual((v["eligible"],v["edge_excluded"],v["reference_ms"]),(4,1,3000))

    def test_gap_and_partial_export(self):
        v=visit(40237621)
        v["steps"][1][0]+=1
        with self.assertRaisesRegex(ValueError,"nonconsecutive"):
            analyze_visit(v,25000)
        v=visit(40237621)
        v["summary"]["full"]=1
        self.assertIn("unavailable",analyze_visit(v,25000))

    def test_unavailable_queue_is_unknown(self):
        self.assertEqual(queue_delta(["-8,0,0,0 ble=0,1,0,1,7","0,2,0,0 ble=-8,0,0,0,0"]),
                         [None,None,None])
        with self.assertRaisesRegex(ValueError,"reversed"):
            queue_delta(["0,2,0,1 ble=0,1,0,1,7","0,2,0,0 ble=0,1,0,1,7"])


if __name__=="__main__":
    unittest.main()
