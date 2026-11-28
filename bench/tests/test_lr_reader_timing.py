from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]/"tools"))
from lr_reader_timing import cost_estimate, fit_budget, visit


def trial():
    # One burst offers eleven reports while the queue has eight free slots.
    checkpoints = [[0, 2, 17, 1, 0, 2, 17, 2, 3],
                   [40, 10, 20, 2, 40, 10, 20, 10, 3]]
    for ms in range(80, 4001, 40):
        checkpoints.append([ms, 10, 20, 10, ms, 10, 20, 10, 3])
    return dict(rows=checkpoints, missed=0, mode="idle", commands=[])


class ReaderTimingTest(unittest.TestCase):
    def test_known_capacity_loss_and_initial_backlog(self):
        counts, gaps, elapsed = visit(trial())
        self.assertEqual(elapsed, 0)
        self.assertEqual(gaps[0], (40, 11, 3))
        self.assertEqual(counts["beyond_free_slots"], 3)
        self.assertEqual(counts["unlocated_losses"], 0)
        self.assertEqual(counts["lost"], 3)

    def test_unavailable_counter_keeps_draw_time(self):
        r = trial()
        r["rows"][1] = [40, 0, 0, 2, 40, 10, 20, 10, 2]
        r["missed"] = 1
        counts, gaps, _ = visit(r)
        self.assertEqual(gaps[0], (40, None, None))
        self.assertEqual(counts["unlocated_losses"], 3)
        self.assertEqual(counts["beyond_free_slots"], 0)

    def test_missing_reads_and_invalid_workload_rejected(self):
        for name in ("outside_read", "over_capacity", "wrong_work", "missing_count"):
            r = trial()
            if name == "outside_read":
                r["rows"][1][3] += 1
            elif name == "over_capacity":
                r["rows"][1][1] += 1
            elif name == "wrong_work":
                r["mode"] = "sustained"
            else:
                r["missed"] = 1
            with self.subTest(name=name), self.assertRaises(ValueError):
                visit(r)

    def test_cost_fit_uses_only_training_medians(self):
        timing = {"sustained": {"median_command_ms": 1380}, "burst": {"median_command_ms": 1680}}
        state = dict(loaded="0", last="ESP_OK", frames=0, sessions=0, uploads=0, fail=0)
        records = [dict(phase="initial", board="COM19", usb="5B91081095", version="board=T-Display-P4",
                        caps="lora: chip LR2021, caps 0xFFB", stats=state)]
        for i in (0,1):
            for hz in (2402,2480):
                for n in (16,64,192,256):
                    elapsed = 105+10*n
                    records.append(dict(phase="sample", cycle=i, center_mhz=hz, frames=n, lease=4,
                                        segments=4, host_ms=elapsed, elapsed_ns=elapsed*1000000, fps=100))
        records.append(dict(phase="final", dice=True, stats=dict(state, frames=2112, sessions=16, uploads=16)))
        result = cost_estimate(timing, records)
        self.assertEqual(result["fixed_ms_per_command"], 100)
        self.assertEqual(result["ms_per_frame"], 10)
        self.assertEqual(result["median_abs_error_ms"], 5)
        self.assertIsNone(fit_budget(result, 264)["largest_tested_count_that_fit"])
        self.assertEqual(fit_budget(result, 745)["largest_tested_count_that_fit"], 64)
        self.assertEqual(fit_budget(dict(result, pre_command_wait_ms=120), 745)["largest_tested_count_that_fit"], 16)
        records[1]["segments"] = 1
        with self.assertRaises(ValueError):
            cost_estimate(timing, records)


if __name__ == "__main__":
    unittest.main()
