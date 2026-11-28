"""Checks for FFT frame integrity, linear-power averaging and common-clock bounds."""
import math
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
import unittest

sys.path.insert(0,str(Path(__file__).resolve().parents[1]/"tools"))
from lr_chip_frames import read, summarize


def fixture():
    first = ((1 << 32)-4)*1000+200
    lines = []
    for i in range(11):
        levels = bytearray(256)
        if i == 0:
            levels[224] = levels[32] = 80
            levels[0] = levels[33] = 255
        for p in range(4):
            lines.append(f"lrchip bins: {i} {first+5000*i} {p} {levels[p*64:p*64+64].hex()}")
    lines.append("lrchip frames: hz=2426000000 segments=1 frames=11 result=ESP_OK recovery=ESP_OK")
    return lines


class ChipFramesTest(unittest.TestCase):
    def load(self, lines):
        with TemporaryDirectory() as d:
            path = Path(d)/"capture.log"
            path.write_text("\n".join(lines))
            return read(path)

    def test_row_and_wrap(self):
        runs,_ = self.load(fixture())
        owners = [("printer", 2**32-4), ("strip",0), ("strip",0), ("flipper",46)]
        r, = summarize(runs,owners,10)
        self.assertEqual((r["rows"],r["bin_rows"],r["trailing_frames"],r["six_db_or_more"]), (1,64,1,2))
        self.assertAlmostEqual(r["max_db"],40-10*math.log10((1e4+9)/10))
        self.assertEqual(r["owner_reports_inside_callback_interval"],{"strip":2})
        self.assertAlmostEqual(r["fps"],200)

    def test_malformed_or_incomplete(self):
        lines = fixture()
        variants = (lines[:-1],lines[:2]+lines[3:],lines[:10]+[lines[0]]+lines[10:],
                    [lines[0][:-1]]+lines[1:], lines[:-1]+[lines[-1].replace("recovery=ESP_OK","recovery=FAIL")])
        for v in variants:
            with self.assertRaises(ValueError):
                self.load(v)


if __name__=="__main__":unittest.main()
