from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from lr_fft_health import analyze, paired


def fixture():
    centers = [2426, 2479.75, 2479.95, 2480, 2480.05, 2480.25]
    pattern = [0, 1, 5, 2, 4, 3]
    initial = dict(sessions="80", uploads="81", fail="1", frames="1280", loaded="0")
    rows = [dict(repeats=1, centers=centers, pattern=pattern, initial=initial, board="fixture",
                 version="test", usb="test", frames=16, segments=4, fault=True),
            dict(initial_fault="lrchip fault: none")]
    for i in range(36):
        f = centers[(pattern[i%6]+i//6)%6]
        rows.append(dict(repeat=0, block=i//6, mhz=f, frames=16, result="ESP_OK", recovery="ESP_OK",
                         sent_ns=i*1000, end_ns=i*1000+800, diagnostics=[]))
    rows[2].update(frames=0, result="ESP_ERR_INVALID_RESPONSE",
                   fault="lrchip fault: session=81 hz=2426000000 segments=4 frames=0 stage=rx-setup chip_errors=0 returned_segments=-1 pointer=-1 trace=0100>0101,0201>0401 result=ESP_ERR_INVALID_RESPONSE recovery=ESP_OK")
    rows.append(dict(final=dict(sessions="116", uploads="117", fail="1", frames="1840", loaded="0")))
    return rows


class FFTHealthTest(unittest.TestCase):
    def test_charge_failed_visit_and_keep_zero_error_register(self):
        report = analyze(fixture())
        self.assertEqual([r["failed"] for r in report["centers"]], [1, 0, 0, 0, 0, 0])
        self.assertEqual(report["centers"][0]["frames"], 80)
        self.assertEqual(report["faults"][0]["chip_errors_hex"], "0x0000")

    def test_stale_receipt_rejected(self):
        rows = fixture()
        rows[2]["fault"] = rows[2]["fault"].replace("session=81 ", "session=80 ")
        with self.assertRaisesRegex(ValueError, "different acquisition"):
            analyze(rows)

    def test_upload_readback_failure_has_independent_accounting(self):
        rows = fixture()
        row = rows[2]
        row["result"] = "ESP_ERR_INVALID_CRC"
        row["diagnostics"] = ["chip program upload: ESP_ERR_INVALID_CRC"]
        row["fault"] = row["fault"].replace("rx-setup", "upload").replace("ESP_ERR_INVALID_RESPONSE", row["result"]).replace("chip_errors=0 ", "chip_errors=-1 ")
        rows[-1]["final"]["fail"] = "2"
        fault = analyze(rows)["faults"][0]
        self.assertEqual(fault["stage"], "upload")
        self.assertIsNone(fault["chip_errors_hex"])
        row["fault"] = row["fault"].split(",")[0]
        with self.assertRaisesRegex(ValueError, "incomplete FFT fault receipt"):
            analyze(rows)

    def test_truncated_or_reordered_trial_rejected(self):
        rows = fixture()
        with self.assertRaisesRegex(ValueError, "incomplete"):
            analyze(rows[:-1])
        rows[3], rows[4] = rows[4], rows[3]
        with self.assertRaisesRegex(ValueError, "visit order"):
            analyze(rows)

    def test_counters_and_recovery_checked(self):
        rows = fixture()
        rows[-1]["final"]["frames"] = "1856"
        with self.assertRaisesRegex(ValueError, "frames counter"):
            analyze(rows)
        rows[2]["recovery"] = "ESP_FAIL"
        with self.assertRaisesRegex(ValueError, "recovery"):
            analyze(rows)

    def test_recalibration_counted_inside_original_visit(self):
        rows = fixture()
        rows[0]["calibration"] = dict(attempts=2, recovered=2)
        rows[-1]["calibration"] = dict(attempts=3, recovered=3)
        rows[3]["diagnostics"] = ["FFT input recalibration at 2479750000 Hz, errors 0x4000"]
        report = analyze(rows)
        self.assertEqual(report["calibration"], dict(attempts=1, recovered=1))
        self.assertEqual(report["recalibrated"][0]["session"], 82)
        rows[-1]["calibration"]["recovered"] = 2
        with self.assertRaisesRegex(ValueError, "counters disagree"):
            analyze(rows)

    def test_paired_host_timing_and_identity(self):
        a, b = fixture(), fixture()
        a[0].update(paired_run="fixture", board="left", usb="a")
        b[0].update(paired_run="fixture", board="right", usb="b")
        for r in b:
            if "sent_ns" in r:
                r["sent_ns"] += 50
        audit = paired(a, b)
        self.assertEqual(audit["overlapping_host_commands"], 36)
        self.assertEqual(audit["max_host_start_skew_ms"], .00005)
        self.assertEqual(audit["failed_boards"], {"left,right": 1, "neither": 35})
        b[2]["end_ns"] = 1040
        with self.assertRaisesRegex(ValueError, "preceding commands"):
            paired(a, b)
        b[0]["paired_run"] = "different"
        with self.assertRaisesRegex(ValueError, "paired trial"):
            paired(a, b)


if __name__ == "__main__":
    unittest.main()
