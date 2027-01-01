"""Walk the radio picker, DISSECT and Desktop on a card created for lssim."""
import os
from pathlib import Path
import re
import subprocess
import tempfile
import unittest


FREQUENCY = 433_920_000
FIXTURE = "burst=ook,433.92,1200,0,AAAAD5B35AD7"
CARD = Path("sdcard/apps_data/dissect/files/caps")
GRID_ROW = re.compile(r"^\s*(\d+) (.*)$", re.M)


def cell(screen, word):
    for row, text in GRID_ROW.findall(screen):
        match = re.search(r"\b" + re.escape(word) + r"\b", text)
        if match:
            return f"{match.start() + len(word) // 2}:{row}"
    raise AssertionError(f"{word} was absent from the rendered screen")


@unittest.skipUnless(os.environ.get("LS_PATH_SIM"), "set LS_PATH_SIM to the built lssim")
class SignalCapturePath(unittest.TestCase):
    def test_radio_tap_save_and_desktop_reopen(self):
        exe = Path(os.environ["LS_PATH_SIM"]).resolve(strict=True)
        env = {key: val for key, val in os.environ.items()
               if not key.startswith(("LAPSIM_", "LSSIM_"))}
        env.update(LAPSIM="dissect", LAPSIM_DUAL="1", LSSIM_FM_HZ=str(FREQUENCY),
                   LSSIM_DESK_ROOT="sdcard")
        evidence = os.environ.get("LS_PATH_EVIDENCE")

        with tempfile.TemporaryDirectory(prefix="signal-path-", dir=exe.parent) as tmp:
            root = Path(tmp)
            shots = Path(evidence).resolve() if evidence else root
            shots.mkdir(exist_ok=True, parents=True)

            def sim(name, *args, **extra):
                result = subprocess.run(
                    [str(exe), *args, "--no-tabs", "-A", "40", "-d", "-o", str(shots / (name + ".bmp"))],
                    env=dict(env, **extra), cwd=root, encoding="utf-8", errors="replace",
                    capture_output=True, timeout=45,
                )
                log = result.stdout + result.stderr
                if evidence:
                    (shots / (name + ".txt")).write_text(log, encoding="utf-8")
                self.assertEqual(result.returncode, 0, log[-3500:])
                self.assertNotIn("simulator contract:", log)
                self.assertNotRegex(log, r"simulator limit: (?:lap_tx_|lap_bits_send|lap_packet_send)")
                return log

            caps = root / CARD
            caps.mkdir(parents=True)
            # An older, unreadable synthetic signal makes a wrong Desktop selection visible.
            older = (f"DISSECT1\nname 6f6c646572\ncapture {FREQUENCY} 250000 16 16 0 "
                     "125000 -400 -400 0 0\nmark 0\nfacts 0 0 0 0 0 -1\n").encode()
            old_file = caps / "1.lsc"
            old_file.write_bytes(older.ljust(4096, b"\0") + bytes(32))
            old_mtime = old_file.stat().st_mtime_ns

            radio = cell(sim("radio", "fm", "-f", "5"), "RADIO")
            picker = sim("radio-picker", "fm", "-x", f"{radio},~18", "-f", "3", LSSIM_LAYOUT="1")
            capture = cell(picker, "CAPTURE")
            captured = sim("signal-saved", "fm", "-x", f"{radio},~18,{capture},~90,+*,~45", "-f", "4",
                           LAPSIM_SCRIPT=f"26:{FIXTURE};65:{FIXTURE}", LSSIM_LAYOUT="1")
            self.assertIn("capture kept on the card", captured)

            path = caps / "2.lsc"
            self.assertEqual(sorted(p.name for p in caps.iterdir() if p.stem != "project"), ["1.lsc", "2.lsc"])
            saved = path.read_bytes()
            saved_mtime = path.stat().st_mtime_ns
            header = saved[:4096].split(b"\0", 1)[0].decode("ascii")
            self.assertTrue(header.startswith("DISSECT1\n"))
            metadata = re.search(r"^capture (\d+) (\d+) (\d+) ", header, re.M)
            self.assertIsNotNone(metadata, header)
            self.assertEqual(int(metadata[1]), FREQUENCY)
            self.assertEqual(len(saved) - 4096, int(metadata[3]) * 2)
            self.assertTrue(any(saved[4096:]))
            facts = re.search(r"^facts 1 (\d+) -?\d+ ([1-9]\d*) ([1-9]\d*) 0$", header, re.M)
            self.assertIsNotNone(facts, header)
            self.assertAlmostEqual(int(facts[1]) / 1000, 1200, delta=100)

            folder = "!folder,~12,@enter,@enter,@enter,@enter"
            listing = sim("desktop-folder", "desk", "-l", "-x", folder, "-f", "4")
            self.assertIn("2.lsc", listing)
            reopened = sim("desktop-reopened", "desk", "-l", "-x",
                           folder + ",@down,@enter,~16,^,~65", "-f", "4", LSSIM_LAYOUT="1")
            self.assertRegex(reopened, r"433\.92\s+#2")
            self.assertIn("OOK", reopened)
            self.assertNotIn("Nothing on this board opens that file", reopened)
            self.assertNotIn("simulator limit: lap_sd_write:", reopened)
            self.assertEqual(path.stat().st_mtime_ns, saved_mtime)
            self.assertEqual(path.read_bytes(), saved)
            self.assertEqual(old_file.stat().st_mtime_ns, old_mtime)
            self.assertEqual(old_file.read_bytes(), older.ljust(4096, b"\0") + bytes(32))
            if evidence:
                (shots / "2.lsc").write_bytes(saved)


if __name__ == "__main__":
    unittest.main()
