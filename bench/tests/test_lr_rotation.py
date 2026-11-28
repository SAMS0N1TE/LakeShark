import sys
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from lr_rotation import analyze, classify, event_us, journal, planned_visits, WRAP_MS


class RotationTest(unittest.TestCase):
    def test_report_interval_boundaries(self):
        visits = [dict(first_us=2000, last_us=4500, center_hz=1),
                  dict(first_us=6000, last_us=9000, center_hz=2)]
        self.assertEqual([classify(i * 1000, visits) for i in range(1, 10)],
                         ["outside", "1", "1", "boundary", "gap", "2", "2", "2", "outside"])

    def test_rollover(self):
        self.assertEqual(event_us(0, (WRAP_MS-2)*1000), WRAP_MS*1000)
        self.assertEqual(event_us(WRAP_MS-1, WRAP_MS*1000), (WRAP_MS-1)*1000)
        with self.assertRaises(ValueError):
            event_us(WRAP_MS//2, 0)

    def test_incomplete_journal(self):
        with self.assertRaisesRegex(ValueError, "incomplete journal page"):
            journal(["journal hold stored=2 dropped=0", "journal page end=2 stored=2"])
        with self.assertRaisesRegex(ValueError, "ordinal"):
            journal(["journal hold stored=1 dropped=0", "bench peer=strip event_ms=3 rssi=-70 total=2"])

    def test_rotations_and_host_budget(self):
        rows = []
        for i, (block, n, hz) in enumerate(planned_visits(), 1):
            t = i*10000
            rows.extend([f"lrchip span: hz={hz} segments=4 frames={n} first_us={t} last_us={t+5000} result=ESP_OK recovery=ESP_OK",
                         f"rotation {block} {n} {hz} {1000*t} {1000*(t+9000)}"])
        rows += ["journal hold stored=0 dropped=0", "complete sessions=54 frames=1152 idle=1 dice=1"]
        with TemporaryDirectory() as tmp:
            path = Path(tmp) / "span.log"
            path.write_text("\n".join(rows), encoding="ascii")
            result = analyze(path, 29)
            self.assertEqual(len(result["passes"]), 12)
            self.assertTrue(all(p["within_budget"] == (p["frames_per_visit"] == 32) for p in result["passes"]))
            self.assertEqual(result["passes"][0]["between_visits_us"], 10000)
            retry = ("retry 0 32 2402000000 10000000 12000000 lrchip span: hz=2402000000 segments=4 "
                     "frames=0 first_us=0 last_us=0 result=ESP_ERR_INVALID_RESPONSE recovery=ESP_OK")
            retried = [retry, *rows[:-1], rows[-1].replace("sessions=54", "sessions=55")]
            path.write_text("\n".join(retried), encoding="ascii")
            self.assertTrue(analyze(path)["passes"][0]["visits"][0]["retried"])
            retried[0] = retry.replace("12000000", "20000000")
            path.write_text("\n".join(retried), encoding="ascii")
            with self.assertRaisesRegex(ValueError, "wrong visit"):
                analyze(path)
            broken = rows.copy()
            broken[1], broken[3] = broken[3], broken[1]
            path.write_text("\n".join(broken), encoding="ascii")
            with self.assertRaisesRegex(ValueError, "unexpected visit"):
                analyze(path)
            path.write_text("\n".join(rows[2:]), encoding="ascii")
            with self.assertRaisesRegex(ValueError, "missing visit"):
                analyze(path)


if __name__ == "__main__":
    unittest.main()
