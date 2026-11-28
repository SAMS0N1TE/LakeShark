from itertools import permutations
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from lr_timed_peak import CENTERS, audit
from lr_console_clock import clock_probe


class TimedPeakTest(unittest.TestCase):
    def test_paired_order_quantization_and_loss(self):
        status = dict(board="COM19", screen="dice", stats="unchanged", correction="+0")
        rows = [dict(status, kind="start", usb="5B91081095", version="board=T-Display-P4 test",
                     caps="chip LR2021, caps")]
        stamp = 0
        for block, order in enumerate(permutations(CENTERS)):
            for slot, hz in enumerate(order):
                for version in ((3, 2) if block % 2 else (2, 3)):
                    steps = []
                    for i in range(40):
                        stamp += 1000
                        steps.append([stamp, 120 if version == 3 else 0, 10, -930])
                    rows.append(dict(kind="series", board="COM19", block=block, slot=slot, hz=hz,
                                     version=version, ordinal=len(rows), delivery_ms=39, drops=0, steps=steps))
        rows.append(dict(status, kind="end", absent=True))
        report = audit(rows)
        self.assertEqual(report["timed_steps"], 720)
        self.assertEqual(report["read_width_us"]["p95"], 121)
        self.assertEqual(report["median_delivery_change_percent"], 0)
        self.assertEqual(report["median_reads_change_percent"], 0)
        self.assertNotIn("host_timing", report)
        for r in rows[1:-1]:
            r["sent_ns"] = r["steps"][0][0]*1000 - 30_000
            r["ready_ns"] = r["steps"][-1][0]*1000 + 50_000
        mapped = audit(rows)["host_timing"]
        self.assertEqual(mapped["reads"], 18*39)
        self.assertEqual(mapped["within_2ms"], mapped["reads"])
        self.assertGreater(mapped["min_ms"], .12)
        cookie = 0
        for row in rows[1:-1]:
            for key, base in (("clock_before", row["sent_ns"]-80_000),
                              ("clock_after", row["ready_ns"])):
                group = []
                for i in range(4):
                    stamp = base + i*12_000
                    group.append(dict(id=cookie, sampled_us=stamp//1000 + 4, sent_ns=stamp,
                                      commit_ns=stamp+1000, first_ns=stamp+7000, line_ns=stamp+10000))
                    cookie += 1
                row[key] = group
        probed = audit(rows)["clock_probes"]
        self.assertEqual((probed["calibration"], probed["held_out"]), (216, 72))
        self.assertLessEqual(probed["terminator_to_reply"]["median_ms"], probed["full_line"]["median_ms"])
        self.assertLess(probed["terminator_to_reply"]["median_ms"], mapped["median_ms"])
        rows[1]["clock_before"][0]["id"] = 1
        with self.assertRaisesRegex(ValueError, "probe order"):
            audit(rows)
        rows[1]["clock_before"][0]["id"] = 0
        rows[-2]["drops"] = 1
        with self.assertRaisesRegex(ValueError, "dropped"):
            audit(rows)


class ClockProbeTest(unittest.TestCase):
    def test_timestamp_from_first_matching_reply_chunk(self):
        class Port:
            def __init__(self):
                self.writes = []
                self.chunks = [b"date mono 00000032\r\nM00000031=111\r\n",
                               b"lakeshark> M00", b"000032=123", b"456\r\n"]
            def write(self, data):
                self.writes.append(data)
                return len(data)
            def flush(self):
                pass
            @property
            def in_waiting(self):
                return len(self.chunks[0])
            def read(self, n):
                return self.chunks.pop(0)
        from unittest.mock import patch
        for after_echo in (False, True):
            port = Port()
            if after_echo:
                port.chunks[:0] = [b"lakeshark> date mono ", b"00000032"]
            with patch("lr_console_clock.time.perf_counter_ns", side_effect=[10, 20, 30, 40, 50, 60]):
                p = clock_probe(port, 50, wait_for_echo=after_echo)
            self.assertEqual(port.writes, [b"date mono 00000032", b"\r"])
            expected = dict(id=50, sampled_us=123456, sent_ns=10, commit_ns=20, first_ns=40, line_ns=60)
            if after_echo:
                expected["echo_seen"] = True
            self.assertEqual(p, expected)
