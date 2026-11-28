"""Two tuned receivers can report different RF centers for a stable peak."""
import json
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
import unittest
sys.path.insert(0,str(Path(__file__).resolve().parents[1]/"tools"))
from lr_peak_alignment import BOARDS, BIN_HZ, summarize


def records():
    before = dict(loaded="0",last="ESP_OK",sessions="2",uploads="2",frames="96",fail="0")
    rows=[dict(phase="initial",board=name,stats=before) for name in BOARDS]
    for i in range(2):
        for j,off in enumerate((0,7812)):
            for b,name in enumerate(BOARDS):
                tick=(i*4+j*2+b)*1000
                rows.append(dict(phase="peak",hz=2480000000+off,cycle=i,board=name,bin=16-8*j-5*b,
                    frames=48,segments=4,start_ns=tick,end_ns=tick+100,
                    reply=f"lrchip: frames=48 fps=83.2 peak={(16-8*j-5*b)*BIN_HZ/1000:+.1f} kHz 80.0 dB result=ESP_OK recovery=ESP_OK"))
    rows.extend(dict(phase="final",board=name,stats=dict(before,sessions="6",uploads="6",frames="288"))
                for name in BOARDS)
    return rows


class PeakAlignmentTest(unittest.TestCase):
    def report(self,rows):
        with TemporaryDirectory() as d:
            p=Path(d)/"trial.jsonl"
            p.write_text("\n".join(map(json.dumps,rows)))
            return summarize(p)

    def test_receiver_and_tuning_offsets(self):
        r=self.report(records())
        self.assertEqual(r["pairs"],4)
        self.assertEqual(r["median_handheld_minus_desktop_hz"],5*BIN_HZ)
        for v in r["receivers"].values():
            self.assertEqual(v["within_one_bin_of_median"],4)
            self.assertAlmostEqual(abs(v["tunings"][0]["median_rf_hz"]-v["tunings"][1]["median_rf_hz"]),0.5)

    def test_incomplete_session(self):
        rows=records()
        for v in (rows[:-1],rows[:2]+rows[3:],rows[:2]+rows[2:4]+rows[2:]):
            with self.assertRaises(ValueError):
                self.report(v)


if __name__=="__main__":unittest.main()
