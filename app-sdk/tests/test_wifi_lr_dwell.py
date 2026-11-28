"""Offline shared-clock fixture. Call write_fixture(directory) to replay it."""
import copy
from decimal import Decimal
import json
import os
from pathlib import Path
import sys
import tempfile
import unittest

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(HERE.parents[1] / "bench/tools"))
from pcapng_gen import Pcapng, beacon, mac, qos_data
from wifi_lr_dwell import analyze, digest, finish_retry_window, join, retry_window


def write_fixture(directory):
    capture = Path(directory) / "beacons.pcapng"
    p = Pcapng()
    bssid = mac("02:00:00:00:00:01")
    events = [(0, 1), (999_999, 1), (1_000_000, 1), (2_000_000, 1),
              (3_000_000, 1), (4_000_000, 1)]
    for seq, (stamp, channel) in enumerate(events):
        p.wifi(stamp, beacon(bssid, "TEST-dwell", channel, seq=seq), ch=channel)
    p.save(capture)
    windows = [(0, 1_000_000, 2412), (1_000_000, 2_000_000, 2437),
               (3_000_000, 4_000_000, 2412), (4_000_000, 5_000_000, 2462)]
    readings = {"handheld": [(800, 2412, -90), (1_000_000, 2437, -75),
                             (2_500_000, 2412, -40), (3_500_000, 2437, -50)],
                "desktop": [(300, 2412, -82), (1_500_000, 2437, -60),
                            (3_100_000, 2412, -61)]}
    trace = {"clock": "synthetic-pcap-epoch-us", "capture_sha256": digest(capture),
             "centers_mhz": [2412, 2437, 2462, 2484],
             "dwells": [dict(start_us=start, end_us=end, mhz=f) for start, end, f in windows],
             "receivers": {name: [dict(at_us=t, mhz=f, dbm=d) for t, f, d in samples]
                           for name, samples in readings.items()}}
    sidecar = Path(directory) / "schedule.json"
    sidecar.write_text(json.dumps(trace, indent=2) + "\n", encoding="utf-8")
    return capture, trace


def write_retry_fixture(directory):
    """Synthetic data retries on both sides of a retune boundary and an empty visit."""
    capture = Path(directory) / "retry-windows.pcapng"
    ap, sta = mac("02:00:00:00:00:01"), mac("02:00:00:00:00:02")
    frames = Pcapng()
    events = [(50_000,6,False), (55_000,6,True), (60_000,6,False), (99_500,6,True),
              (100_500,6,False), (150_000,6,False), (160_000,6,True), (170_000,6,True),
              (199_800,6,False), (245_000,11,False), (360_000,1,None), (399_800,6,True)]
    for seq, (at, ch, retry) in enumerate(events):
        if retry is None:
            frame = bytearray(beacon(ap, "TEST-window", ch, seq=seq))
        else:
            frame = bytearray(qos_data(sta, ap, ap, n=60, seq=seq))
        if retry is not False:
            frame[1] |= 8
        if seq == 1:
            frame[1] |= 0x40
        frames.wifi(at,bytes(frame),ch=ch,rssi=-55)
    frames.save(capture)
    windows = [(0, 100_000, 2437), (100_000, 200_000, 2437), (220_000, 300_000, 2462),
               (320_000, 380_000, 2412), (400_000, 460_000, 2437)]
    samples = [(54_000, 2437, -71), (58_000, 2437, -85), (160_000, 2437, -72),
               (245_000, 2462, -90), (358_000, 2412, -85)]
    trace = {
        "clock": "synthetic-pcap-epoch-us", "capture_sha256": digest(capture),
        "centers_mhz": [2412, 2437, 2462],
        "dwells": [dict(start_us=start, end_us=end, mhz=freq) for start, end, freq in windows],
        "receivers": {"handheld": [dict(at_us=t, mhz=f, dbm=dbm) for t, f, dbm in samples]},
    }
    (Path(directory) / "schedule.json").write_text(json.dumps(trace, indent=2) + "\n", encoding="utf-8")
    return capture, trace


class TestDwell(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.capture, self.trace = write_fixture(tmp.name)

    @unittest.skipUnless(os.environ.get("TSHARK"), "set TSHARK to run offline PCAP integration")
    def test_tshark_replay(self):
        report = analyze(self.capture, self.trace, os.environ["TSHARK"], -75,
                         compare_rx=("handheld", "desktop"), pair_within_us=1000)
        self.assertEqual([v["lr_pair_summary"]["pairs"] for v in report["visits"]], [1, 0, 0, 0])
        pairs = [v["closest_lr_pair"] for v in report["visits"]]
        self.assertEqual([(p["separation_us"], p["difference_db"]) if p else None for p in pairs],
                         [(500, 8), (500000, 15), None, None])
        self.assertEqual([v["wifi_frames"] for v in report["visits"]], [2, 0, 1, 0])
        self.assertEqual([v["wifi_frames_per_s"] for v in report["centers"]],
                         [1.5, 0., 0., None])
        self.assertEqual(report["unmatched"], {"wifi_frames": 3, "wifi_missing_frequency": 0,
                                               "lr_samples": {"handheld": 2, "desktop": 0}})
        quiet = report["centers"][1]["lr"]
        self.assertEqual(quiet["desktop"], {"samples": 1, "above_or_equal": 1})
        self.assertEqual(quiet["handheld"], quiet["desktop"])
        self.assertEqual(report["visits"][2]["lr"]["handheld"]["samples"], 0)
        self.assertEqual(report["centers"][0]["lr"]["desktop"]["samples"], 2)
        self.assertEqual(report["centers"][2]["lr"]["desktop"]["samples"], 0)

    @unittest.skipUnless(os.environ.get("TSHARK"), "set TSHARK for synthetic retry replay")
    def test_tshark_retries_at_adjacent_dwells(self):
        capture, trace = write_retry_fixture(self.capture.parent)
        report = analyze(capture, trace, os.environ["TSHARK"], -75, 1000, data_retries=True)
        visits = report["visits"]
        retry = [v["wifi_data_retries"] for v in visits]
        self.assertEqual([(w["nominal"]["retry_marked"],w["nominal"]["data_frames"]) for w in retry],
                         [(2,4),(2,5),(0,1),(0,0),(0,0)])
        self.assertEqual([w["percent_range_if_observed"] for w in retry],
                         [[25,50],[40,75],[0,0],None,[100,100]])
        self.assertEqual([w["may_have_no_data"] for w in retry], [False,False,False,True,True])
        self.assertEqual(visits[0]["lr"]["handheld"], {"samples":2,"above_or_equal":1})
        self.assertEqual(visits[-1]["lr"]["handheld"]["samples"],0)
        exact = analyze(capture, trace, os.environ["TSHARK"], -75, data_retries=True)
        self.assertEqual(exact["visits"][0]["wifi_data_retries"]["percent_range_if_observed"],[50,50])

    def test_shared_clock_matches_every_integer_offset(self):
        self.trace["dwells"] = [dict(start_us=a, end_us=b, mhz=f) for a, b, f in
                                [(10, 14, 2437), (14, 18, 2437), (20, 21, 2412), (21, 22, 2462)]]
        events = [(Decimal("9.75"), 2437, "retry"), (13, 2437, "clear"),
                  (Decimal("13.5"), 2437, "retry"), (16, 2437, "retry"),
                  (16, 2437, "clear"), (18, 2437, "clear"), (20, 2412, "clear"),
                  (21, 2412, "other"), (21, 2462, "unreadable"), (12, None, "retry")]
        for budget in (0, 1, 3, 12):
            report = join(self.trace, events, -75, budget, shared_clock=True)
            for visit in report["visits"]:
                shares = []
                empty = 0
                for offset in range(-budget, budget + 1):
                    flags = [state == "retry" for t, f, state in events
                             if f == visit["mhz"] and state in ("retry", "clear")
                             and visit["start_us"] <= t + offset < visit["end_us"]]
                    if flags:
                        shares.append(dict(offset_us=offset, retry_marked=sum(flags),
                                           data_frames=len(flags), percent=100 * sum(flags) / len(flags)))
                    else:
                        empty += 1
                actual = visit["wifi_data_retries"]["shared_offset"]
                for key, extreme in (("minimum", min), ("maximum", max)):
                    self.assertEqual(actual[key], extreme(shares, key=lambda p: p["percent"], default=None))
                self.assertEqual(actual["empty_offsets"], empty)

    def test_conditional_retry_bounds_against_every_optional_subset(self):
        for r in range(3):
            for c in range(3):
                for er in range(3):
                    for ec in range(3):
                        w=retry_window()
                        w["definite"].update(data_frames=r+c,retry_marked=r)
                        w["possible_extra"].update(data_frames=er+ec,retry_marked=er)
                        attainable=[100*(r+i)/(r+c+i+j) for i in range(er+1) for j in range(ec+1) if r+c+i+j]
                        finish_retry_window(w)
                        self.assertEqual(w["may_have_no_data"],r+c==0)
                        self.assertEqual(w["percent_range_if_observed"],
                                         [min(attainable),max(attainable)] if attainable else None)

    def test_partial_headers_do_not_supply_retry_denominators(self):
        events=[(0,2412,"unreadable"), (1,2412,"other"),(2,None,"retry")]
        report=join(self.trace,events,-75,data_retries=True)
        w=report["visits"][0]["wifi_data_retries"]
        self.assertEqual((w["unreadable_data_nominal"],w["nominal"]["data_frames"]),(1,0))
        self.assertEqual(report["unmatched"]["wifi_missing_frequency"],1)
        self.assertIsNone(w["percent_range_if_observed"])

    def test_unlocated_frame_and_zero_dwell(self):
        self.trace["dwells"] = []
        report = join(self.trace, [(23, None), (42, 2437)], -75)
        self.assertEqual(report["unmatched"]["wifi_missing_frequency"], 1)
        self.assertEqual(report["unmatched"]["wifi_frames"], 1)
        self.assertEqual(report["unmatched_by_reason"]["outside_schedule"]["wifi_frames"], 1)
        self.assertTrue(all(r["wifi_frames_per_s"] is None for r in report["centers"]))

    def test_lr_pairing_uses_one_visit_and_ordered_receiver_names(self):
        # Two candidates tied at 100 us, plus an exact-time reading on a different center.
        def sample(t, f, dbm):
            return dict(at_us=t, mhz=f, dbm=dbm)
        self.trace["receivers"] = {
            "handheld": [sample(300,2412,-83), sample(100,2412,-90), sample(100,2412,-70),
                         sample(3000000,2412,-40)],
            "desktop": [sample(200,2412,-85), sample(100,2437,-50), sample(1000000,2412,-30)],
        }
        report = join(self.trace, [], -75, compare_rx=("handheld","desktop"))
        pairs = [v["closest_lr_pair"] for v in report["visits"]]
        self.assertEqual(pairs, [dict(first_us=100, second_us=200, separation_us=100,
                                      first_dbm=-90, second_dbm=-85, difference_db=5), None, None, None])
        reverse = join(self.trace, [], -75, compare_rx=("desktop","handheld"))
        self.assertEqual(reverse["visits"][0]["closest_lr_pair"]["difference_db"], -5)
        for names in (("desktop","desktop"), ("handheld","missing")):
            with self.assertRaisesRegex(ValueError, "distinct receiver"):
                join(self.trace, [], -75, compare_rx=names)

    def test_chronological_pairing_uses_each_sample_once(self):
        receivers = self.trace["receivers"] = {"a": [], "b": []}
        for name, points in (("a", [(12,-95), (4,-75), (20,-90), (100,-80)]),
                             ("b", [(14,-83), (6,-77), (100,-70)])):
            receivers[name] = [dict(at_us=t, mhz=2412, dbm=level) for t, level in points]
        def summary(limit):
            return join(self.trace, [], -75, compare_rx=("a","b"), pair_within_us=limit)["visits"][0]["lr_pair_summary"]
        self.assertEqual(summary(2), dict(pairs=3, unused_first=1, unused_second=0,
                                         median_difference_db=10, max_separation_us=2))
        self.assertEqual(summary(0)["pairs"], 1)
        with self.assertRaisesRegex(ValueError, "pair window"):
            join(self.trace, [], -75, pair_within_us=1)
        with self.assertRaisesRegex(ValueError, "pair window"):
            summary(-1)

    def test_dwell_miss_reasons(self):
        frames = [(-1, 2412), (999_999, 2412), (1_000_000, 2412), (2_000_000, 2412),
                  (3_000_000, 2412), (5_000_000, 2462), (5_000_000, None)]
        report = join(self.trace, frames, -75)
        reasons = report["unmatched_by_reason"]
        self.assertEqual({k: r["wifi_frames"] for k, r in reasons.items()},
                         dict(outside_schedule=2, between_visits=1, other_center=1))
        self.assertEqual([r["lr_samples"]["handheld"] for r in reasons.values()], [0, 1, 1])
        self.assertEqual(sum(r["wifi_frames"] for r in reasons.values()), report["unmatched"]["wifi_frames"])

    def test_reject_mismatched_sources(self):
        for key in ("clock", "capture_sha256"):
            with self.subTest(key=key), self.assertRaises(ValueError):
                analyze(self.capture, dict(self.trace, **{key: "different"}), "", -75)

    def test_timestamp_error_and_half_open_dwells(self):
        frames = [(500_000,2412), (999_999,2412), (1_000_000,2412),
                  (2_000_000,2412), (2_999_000,2412), (2_000_000,5190), (0,None)]
        b = join(self.trace, frames, -75, 1000)["wifi_timestamp_bounds"]
        self.assertEqual(b, dict(max_error_us=1000, definite_visit=1, possible_only=3,
                                 no_matching_visit=2, missing_frequency=1))
        exact = join(self.trace, frames, -75, 0)["wifi_timestamp_bounds"]
        self.assertEqual((exact["definite_visit"],exact["possible_only"]), (2,0))
        with self.assertRaisesRegex(ValueError, "timestamp error"):
            join(self.trace, [], -75, -1)

    def test_timestamp_margins_predict_definite_matches(self):
        # A half microsecond before the exclusive edge permits zero whole us.
        frames = [(Decimal("999999.5"), 2412), (Decimal("3000009.1"), 2412),
                  (1500000, 2437), (2250000, 2412), (4000000, None)]
        for error, expected in ((0, 3), (1, 2), (9, 2), (10, 1), (499999, 1), (500000, 0)):
            report = join(self.trace, frames, -75, error)
            self.assertEqual(report["wifi_timestamp_bounds"]["definite_visit"], expected)
            self.assertEqual([(c["wifi_all_matches_error_us"], c["wifi_any_match_error_us"])
                              for c in report["centers"]],
                             [(0, 9), (499999, 499999), (None, None), (None, None)])

    def test_reject_invalid_dwell_or_sample(self):
        for field, bad in [("start_us", -1), ("end_us", 2_000_000), ("mhz", 2470)]:
            trace = copy.deepcopy(self.trace)
            trace["dwells"][0][field] = bad
            with self.subTest(field=field), self.assertRaises(ValueError):
                join(trace, [], -75)
        self.trace["receivers"]["desktop"][0]["dbm"] = float("nan")
        with self.assertRaises(ValueError):
            join(self.trace, [], -75)


if __name__ == "__main__":
    unittest.main()
