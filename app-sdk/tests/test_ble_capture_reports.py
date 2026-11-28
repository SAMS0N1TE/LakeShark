"""Offline regression cases for the BLE service and receiver reports."""
import contextlib
from io import BytesIO, StringIO
import struct
import json
from pathlib import Path
import sys
import tempfile
import unittest
from uuid import UUID

SDK = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(SDK / "tools"))
sys.path.insert(0, str(SDK.parent / "bench" / "tools"))
sys.path.insert(0, str(SDK / "apps" / "bughunt" / "tools"))
from ble_channel_compare import compare, read_windows
from gatt_diff import inventory
from tap_pcapng import packets
from ble_service_coverage import report, services_in_ad
from ble_trial_summary import sessions
from pcapng_gen import Pcapng, _block


class ReportsTest(unittest.TestCase):
    def test_uuid_lists_and_service_data(self):
        wide = UUID("19535343-fe7d-4ae5-8fa9-9fafd205e455")
        ad = bytes.fromhex("0303f0180303e7fe050478563412") + bytes([17, 7]) + wide.bytes[::-1]
        ad += bytes.fromhex("0516f018aabb")
        self.assertEqual(services_in_ad(ad), {"18f0", "fee7", "12345678", str(wide)})
        with self.assertRaises(ValueError):
            services_in_ad(bytes.fromhex("0203f0"))

    def test_capture_joins_only_the_selected_peer_and_address_type(self):
        with tempfile.TemporaryDirectory() as d:
            capture, snapshot = Path(d)/"capture.pcapng", Path(d)/"gatt.json"
            p = Pcapng([256])
            addr = bytes.fromhex("621000416ee0")
            p.ble_adv(100, addr, bytes.fromhex("0303f018"))
            p.ble_adv(120, b"\x00"*6, bytes.fromhex("0303ffff"))
            p.ble_adv(150, addr, bytes.fromhex("0203f0"))
            doc = dict(tool="LakeShark BLE EXPLORER", address="e0:6e:41:00:10:62",
                       address_type="random", complete=True, scope="services",
                       services=[dict(uuid="18f0", start=1, end=4)])
            capture.write_bytes(p.out)
            snapshot.write_text(json.dumps(doc))
            output = StringIO()
            with contextlib.redirect_stdout(output):
                report(capture, snapshot)
            self.assertIn("1 usable reports | 1 malformed", output.getvalue())
            self.assertNotIn("ffff", output.getvalue())
            doc["address_type"] = "public"
            snapshot.write_text(json.dumps(doc))
            with self.assertRaisesRegex(ValueError, "no usable"):
                report(capture, snapshot)
            capture.write_bytes(p.out[:-1])
            with self.assertRaisesRegex(ValueError, "incomplete"):
                report(capture, snapshot)

    def test_report_metrics(self):
        with tempfile.TemporaryDirectory() as d:
            path = Path(d)
            p = Pcapng(ble=True)
            for stamp in (100, 1100, 1050):
                p.ble_adv(stamp, bytes.fromhex("621000416ee0"), b"", rssi=-70)
            capture = path / "data.pcapng"
            capture.write_bytes(p.bytes())
            doc = dict(tool="LakeShark BLE EXPLORER", address="e0:6e:41:00:10:62",
                       address_type="random", complete=True, scope="services", services=[])
            snapshot = path / "gatt.json"
            snapshot.write_text(json.dumps(doc))
            output = StringIO()
            with contextlib.redirect_stdout(output):
                report(capture, snapshot, quality=True)
            self.assertIn("n=1 min=1.00", output.getvalue())
            self.assertIn("n=3 min=-70.00", output.getvalue())
            self.assertIn("Backwards timestamp steps: 1", output.getvalue())

    def test_interface_clock_options(self):
        section = Pcapng().bytes()[:28]
        options = struct.pack("<HHB3xHHq", 9, 1, 0x83, 14, 8, -2)
        idb = _block(1, struct.pack("<HHI", 256, 0, 65535) + options)
        epb = _block(6, struct.pack("<5I", 0, 0, 24, 0, 0))
        single = section + idb + epb
        self.assertEqual(list(packets(BytesIO(single + single), 256)),
                         [((1, 0), 1, b""), ((2, 0), 1, b"")])

    def test_scope_and_overlaps(self):
        doc = dict(tool="LakeShark BLE EXPLORER", address="00:00:00:00:00:00",
                   address_type="public", complete=False, scope="services", service_count=2,
                   services=[dict(uuid="180f", start=1, end=5)])
        with tempfile.TemporaryDirectory() as d:
            path = Path(d) / "map.json"
            path.write_text(json.dumps(doc))
            self.assertFalse(inventory(path)[1])
            doc["complete"] = True
            path.write_text(json.dumps(doc))
            with self.assertRaisesRegex(ValueError, "service_count"):
                inventory(path)
            doc["services"].append(dict(uuid="1810", start=5, end=9))
            path.write_text(json.dumps(doc))
            with self.assertRaisesRegex(ValueError, "overlapping service"):
                inventory(path)
            ch = dict(uuid="2a19", declaration=2, value_handle=3, end=5, properties_raw=2, descriptors=[])
            doc.update(scope="attributes", service_count=1)
            doc["services"] = [dict(uuid="180f", start=1, end=8, characteristics=[
                ch, dict(ch, declaration=4, value_handle=5, end=6)])]
            path.write_text(json.dumps(doc))
            with self.assertRaisesRegex(ValueError, "overlapping characteristic"):
                inventory(path)

    def test_survey_rates_missing_and_zero(self):
        addr = "02:00:00:00:00:01"
        with tempfile.TemporaryDirectory() as d:
            path = Path(d) / "survey.csv"
            header = "address,channel,MHz,seconds,advertisements,median_dBm\n"
            row = f"{addr},37,2402,10,5,-55\n"
            path.write_text(header + row + f"{addr},38,2426,10,0,\n")
            first = read_windows(path)
            path.write_text(header + f"{addr},37,2402,2,3,-56\n")
            second = read_windows(path)
            rows = list(compare(first, second))
            self.assertEqual(rows[0][-2:], ("+1.000", "-1.00"))
            self.assertEqual(rows[1][2:], ("0/10s", "missing", "", ""))
            self.assertEqual(rows[2][2:], ("missing", "missing", "", ""))
            path.write_text(header + row * 2)
            with self.assertRaisesRegex(ValueError, "duplicate"):
                read_windows(path)

    def test_trials_ignore_stale_trailer_and_preserve_ready(self):
        with tempfile.TemporaryDirectory() as d:
            path = Path(d) / "run-example.log"
            path.write_text(
                "LR lrbleconn: printer_adverts=11 connect=0 result=ESP_OK restore=ESP_OK\n"
                "LR lrbleconn: armed printer ch=38\n"
                "LR lrbleconn: printer_adverts=2 connect=1 result=ESP_OK restore=ESP_OK\n"
                "SX +READY+ e0:6e:41:00:10:62\nSX +CLOSED+ e0:6e:41:00:10:62\n"
                "LR lrbleconn: armed printer ch=37\n")
            first, second = sessions(path)
            self.assertEqual((first["connect_request"], first["sx_outcome"]), (1, "ready"))
            self.assertEqual(second["result"], "unfinished")
            self.assertEqual(first["data_packets"], "")


if __name__ == "__main__":
    unittest.main()
