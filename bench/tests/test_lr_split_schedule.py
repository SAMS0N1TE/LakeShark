from itertools import permutations, product
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from lr_split_schedule import (
    CENTERS,
    analyze,
    desktop_span,
    host_ns,
    min_overlap,
    owner_inside_desktop,
    timeline_bar,
)


def fixture(design="baseline"):
    def counters(n, frames):
        return dict(sessions=n, uploads=n, frames=frames, fail=0, loaded="0")

    rows = [dict(kind="board", board=b, counters=counters(0, 0)) for b in ("COM19", "COM20")]
    queue = dict(ms=0, lease=1, accepted=0, read=0, held=0, full=0, lost=0)
    rows.append(dict(kind="start", queue=queue.copy(), design=design))
    clock = 1_000_000_000
    for block, order in enumerate(permutations(CENTERS)):
        modes = ("solo", "split") if block % 2 == 0 else ("split", "solo")
        if design == "screen":
            modes = list(permutations(("delay272", "midshot", "endshot")))[block]
        if design == "status":
            modes = list(permutations(("delay272", "midqueue", "midshot")))[block]
        for mode in modes:
            start = clock
            seq = order * 2 if mode == "solo" else order[:2] * 3
            for i, f in enumerate(seq):
                rows.append(
                    dict(
                        kind="hand",
                        block=block,
                        mode=mode,
                        slot=i,
                        hz=f,
                        frames=32,
                        sent_ns=clock,
                        end_ns=clock + 30_000_000,
                        result="ESP_OK",
                        recovery="ESP_OK",
                        first_us=clock // 1000 + 3000,
                        last_us=clock // 1000 + 23000,
                    )
                )
                clock += 30_000_000
                if (mode, i) in (("midshot", 2), ("endshot", 5)):
                    rows.append(dict(kind="screen", block=block, mode=mode, after_slot=i,
                                     observer=True, rows=70, cols=52, grid_bytes=3640,
                                     sent_ns=clock, end_ns=clock + 10_000_000))
                    clock += 10_000_000
                if mode == "midqueue" and i == 2:
                    queue.update(ms=clock // 1_000_000, accepted=2*block+1, read=2*block)
                    rows.append(dict(kind="status", block=block, mode=mode, after_slot=i, available=True,
                                     values=queue.copy(), sent_ns=clock, end_ns=clock+2_000_000))
                    clock += 2_000_000
                if design in ("screen", "status") and i == 5:
                    rows.append(dict(kind="desk", block=block, mode=mode, half=0,
                                     hz=order[2], frames=272, requested=272, delay_ms=91,
                                     sent_ns=start + 91_000_000, end_ns=start + 170_000_000,
                                     reply="lrchip: fps=4000.0 ", result="ESP_OK", recovery="ESP_OK"))
                if mode == "split" and i in (2, 5):
                    rows.append(
                        dict(
                            kind="desk",
                            block=block,
                            mode=mode,
                            half=i // 3,
                            hz=order[2],
                            frames=128,
                            reply="lrchip: fps=2000.0 ",
                            sent_ns=clock - 90_000_000,
                            end_ns=clock - 1,
                            result="ESP_OK",
                            recovery="ESP_OK",
                        )
                    )
    return [
        *rows,
        dict(kind="hold", queue=queue.copy(), line="journal hold stored=0 dropped=0"),
        *(dict(kind="end", board=board, counters=counters(
            sum(r["kind"] == kind for r in rows), sum(r["frames"] for r in rows if r["kind"] == kind)
        )) for kind, board in (("hand", "COM19"), ("desk", "COM20"))),
    ]


class SplitScheduleTest(unittest.TestCase):
    def test_queue_depth_and_unavailable_reply(self):
        rows = fixture("status")
        query = next(r for r in rows if r["kind"] == "status")
        status = analyze(rows)["passes"][1]["queue_status"]
        self.assertEqual((status["duration_ms"], status["pending"]), (2, 1))
        query.update(available=False, values=dict(rc=-1, state=0, error=0))
        self.assertNotIn("pending", analyze(rows)["passes"][1]["queue_status"])
        query.update(available=True, values=dict(ms=2, lease=9, accepted=0, lost=0, read=0, held=0, full=0))
        with self.assertRaisesRegex(ValueError, "lease changed"):
            analyze(rows)

    def test_screen_cost_counts_to_last_receipt(self):
        control, mid, end = analyze(fixture("screen"))["passes"][:3]
        self.assertEqual([p["host_elapsed_ms"] for p in (control, mid, end)], [180, 190, 190])
        self.assertEqual([p["radio_elapsed_ms"] for p in (control, mid, end)], [180, 190, 180])
        self.assertEqual([p["screen_ms"] for p in (control, mid, end)], [None, 10, 10])
        r = dict(kind="screen", sent_ns=20, end_ns=50)
        self.assertEqual(timeline_bar([r], 0, 100, 10, 40, 1000), "  ++      ")

    def test_reject_incomplete_duplicate_or_misplaced_screen(self):
        for change in ("missing", "duplicate", "overlap", "next_pass", "short", "wrong_slot"):
            with self.subTest(change=change):
                rows = fixture("screen")
                mode = "endshot" if change == "next_pass" else "midshot"
                r = next(r for r in rows if r["kind"] == "screen" and r["mode"] == mode)
                if change == "missing":
                    rows.remove(r)
                elif change == "duplicate":
                    rows.append(r)
                elif change in ("overlap", "next_pass"):
                    r["end_ns"] += 1
                elif change == "short":
                    r["grid_bytes"] -= 1
                else:
                    r["after_slot"] = 0
                with self.assertRaisesRegex(ValueError, "screen receipt|overlapping schedule"):
                    analyze(rows)

    def test_solo_and_split_fixture(self):
        report = analyze(fixture())
        solo, split = report["passes"][:2]
        self.assertEqual(solo["revisit_ms"], [90, 90])
        self.assertEqual(split["revisit_ms"], [60] * 4)
        self.assertEqual(len(split["minimum_overlap_ms"]), 6)
        self.assertTrue(all(x >= 0 for x in split["minimum_overlap_ms"]))

    def test_reject_mistuned_or_missing_visits(self):
        rows = fixture()
        desk = next(r for r in rows if r["kind"] == "desk")
        desk["hz"] = 2426000000
        with self.assertRaisesRegex(ValueError, "desktop schedule mismatch"):
            analyze(rows)
        rows.remove(desk)
        with self.assertRaisesRegex(ValueError, "incomplete"):
            analyze(rows)

    def test_bound_matches_all_integer_placements(self):
        for a, b, da, db in product(range(3), range(3), range(1, 5), range(1, 5)):
            smallest = min(
                max(0, min(x + da, y + db) - max(x, y))
                for x in range(a, a + 5 - da)
                for y in range(b, b + 5 - db)
            )
            self.assertEqual(min_overlap((a, a + 4, da), (b, b + 4, db)), smallest)

    def test_disjoint_uncertain_and_invalid(self):
        self.assertEqual(min_overlap((1, 10, 4), (1, 10, 4)), 0)
        self.assertEqual(min_overlap((1, 10, 8), (12, 22, 9)), 0)
        with self.assertRaises(ValueError):
            min_overlap((1, 5, 5), (1, 10, 8))

    def test_rounded_rate_and_clock_tolerance(self):
        r = dict(reply="lrchip: frames=128 fps=83.3 chip_us=1", frames=128)
        duration = desktop_span(r, 1000)
        self.assertLess(duration, 127e9 / (83.35 * 1.001))
        self.assertGreater(duration, 127e9 / (83.35 * 1.001) - 2100)
        self.assertLess(duration, desktop_span(r, 0))
        self.assertEqual(host_ns(1, 0), 0)

    def test_replay_only_fills_completed_certain_cells(self):
        visit = dict(kind="hand", result="ESP_OK", sent_ns=0, end_ns=10000, first_us=100, last_us=109)
        self.assertEqual(timeline_bar([visit], 0, 10000, 10, 10000, 0), "..======..")
        self.assertEqual(timeline_bar([visit], 0, 10000, 10, 5200, 0), "..===     ")
        visit["result"] = "ESP_ERR_INVALID_RESPONSE"
        self.assertEqual(timeline_bar([visit], 0, 10000, 10, 10000, 0), "..........")

    def test_owner_requires_full_millisecond_on_both(self):
        h = dict(first_us=10000, last_us=15000, sent_ns=100000, end_ns=6100000)
        d = (100000, 6100000, 5000000)
        self.assertTrue(owner_inside_desktop(12000, h, d, 0))
        self.assertFalse(owner_inside_desktop(10000, h, d, 0))
        self.assertFalse(owner_inside_desktop(14500, h, d, 0))
        self.assertFalse(owner_inside_desktop(12000, h, (100000, 6100000, 2000000), 0))


if __name__ == "__main__":
    unittest.main()
