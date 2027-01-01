"""Exercise the DISSECT app on headless dual SIM radios only."""
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest

SDK = Path(__file__).resolve().parents[1]
BENCH = SDK.parent / "bench"
sys.path.insert(0, str(SDK))
import lsdk


# name, the frame, copies in all, zero chips between them, copies in the first send
CASES = (
    ("one frame heard", "one", 5, 33, 5),
    ("three in the capture", "inside", 3, 18, 3),
    ("button held", "held", 3, 171, 3),       # 3 frames of 40 ms less the 51.6 ms copy
    ("7 copies, 20 ms", "one", 7, 50, 7),
    ("40 copies", "one", 40, 33, 12),
    ("a gap too short to split", "one", 3, 3, 3),
    ("one copy", "one", 1, 0, 1),
)


def remote(code):
    """A light remote's frame at 2500 Bd: 32 bits of 400/1200 us and a closing pulse, 129 chips."""
    return "".join("1110" if code >> (31 - i) & 1 else "1000" for i in range(32)) + "1"


def burst(chips):
    chips += "0" * (-len(chips) % 8)
    return f"burst=ook,433.93,2500,0,{int(chips, 2):0{len(chips) // 4}X}"


class DissectSim(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.build = Path(os.environ.get("LS_BENCH_BUILD", BENCH / "build-lsdk")).resolve()
        cls.host = lsdk.host_env()
        cache_path = cls.build / "CMakeCache.txt"
        cache = cache_path.read_text(encoding="utf-8") if cache_path.exists() else ""
        flags = re.search(r"^CMAKE_C_FLAGS:STRING=(.*)$", cache, re.M)
        cls.original = flags[1] if flags else ""
        cls.configure = ["cmake", "-S", str(BENCH), "-B", str(cls.build)]
        if not cache:
            cls.configure += ["-G", "Ninja", "-DLS_SANITIZE=OFF"]
        cls.addClassCleanup(cls.restore)
        subprocess.run(cls.configure + ["-DCMAKE_C_FLAGS=" + (cls.original + " -DDISSECT_SIM_TEST").strip()],
                       env=cls.host, check=True, stdout=subprocess.DEVNULL)
        subprocess.run(["cmake", "--build", str(cls.build), "--target", "lssim", "-j", "3"],
                       env=cls.host, check=True, stdout=subprocess.DEVNULL)
        cls.exe = cls.build / ("lssim.exe" if os.name == "nt" else "lssim")

    @classmethod
    def restore(cls):
        subprocess.run(cls.configure + ["-DCMAKE_C_FLAGS=" + cls.original], env=cls.host,
                       check=True, stdout=subprocess.DEVNULL)

    def run_app(self, cwd, frames, **extra):
        env = dict(self.host, LAPSIM="dissect", LAPSIM_DUAL="1", LAPSIM_CONSENT="grant", **extra)
        for name in ("LAPSIM_DLL", "LAPSIM_RADIO", "LAPSIM_BURST", "LSSIM_FRAMES"):
            env.pop(name, None)
        return subprocess.run([str(self.exe), "lap", "-A", "40", "-f", str(frames)], cwd=cwd, env=env,
                              timeout=90, capture_output=True, text=True, errors="replace",
                              creationflags=subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0)

    def test_group_edit_send_and_check(self):
        ook = "burst=ook,433.92,1200,0,AAAAD5B35AD7"
        fsk = "burst=fsk,433.92,2400,10000,AAAAD5B35AD7"
        with tempfile.TemporaryDirectory(dir=self.build) as tmp:
            result = self.run_app(tmp, 120, LAPSIM_SCRIPT=f"6:{ook};20:{fsk};38:{ook}")
            stored = Path(tmp) / "sdcard/apps_data/dissect/files"
            sidecars = list((stored / "caps").glob("*.txt"))
            iq_files = list((stored / "caps").glob("*.iq"))
            exports = list(stored.glob("protocol-*.txt"))
            tables = [path.read_text(encoding="utf-8") for path in exports]
            restored = self.run_app(tmp, 70)

        log = result.stdout + result.stderr
        self.assertEqual(result.returncode, 0, log)
        groups = re.search(r"dissect group captures 2 protocols 2 ook (\d+) fsk (\d+)", log)
        self.assertIsNotNone(groups, log)
        self.assertNotEqual(groups[1], groups[2], log)
        rows = re.search(r"dissect rows 2 align (\d+) (\d+) diff 0", log)
        self.assertIsNotNone(rows, log)
        self.assertEqual(rows[1], rows[2], log)
        self.assertIn("dissect edit/send 0 dirty 1 radio 1", log)
        self.assertRegex(log, r"dissect check 1 state 4 verdict 1 errors 0 bits [1-9]\d* heard 5 ")
        self.assertIn("dissect check 2 state 4 verdict 4 errors 0 bits 0 heard 0", log)
        self.assertRegex(log, r"dissect blocked longer than SIM[^\n]* sends \(4080 bits\)")
        self.assertEqual(len(sidecars), 1, log)
        self.assertEqual(len(iq_files), 1, log)
        self.assertEqual(len(tables), 1, log)
        self.assertIn("Aligned at", tables[0])
        self.assertIn("edited data", tables[0])
        reopened = restored.stdout + restored.stderr
        self.assertEqual(restored.returncode, 0, reopened)
        self.assertIn("dissect restored saved OOK rows 1 field edited data", reopened)

    @staticmethod
    def copies_script():
        one, inside, held = remote(0x33A5C70E), remote(0x73A5C70E), remote(0xB3A5C70E)
        pause = "0" * 18
        return (f"10:{burst(one)};60:{burst(inside + pause + inside + pause + inside)};"
                f"110:{burst(held)};113:{burst(held)};116:{burst(held)}")

    def test_remote_copies(self):
        one, inside, held = remote(0x33A5C70E), remote(0x73A5C70E), remote(0xB3A5C70E)
        with tempfile.TemporaryDirectory(dir=self.build) as tmp:
            result = self.run_app(tmp, 900, LAPSIM_SCRIPT=self.copies_script(), DISSECT_SIM_CASE="copies")
        log = result.stdout + result.stderr
        self.assertEqual(result.returncode, 0, log)
        sent = []
        for line in log.splitlines():
            head = re.search(r"dissect sent nbits (\d+) repeat (\d+) rest (\d+) bitrate 2498", line)
            more = re.search(r"dissect chips ([0-9A-F]+)", line)
            if head:
                sent.append([int(head[1]), int(head[2]), int(head[3]), ""])
            elif more:
                sent[-1][3] += "".join(f"{int(digit, 16):04b}" for digit in more[1])
        done = re.findall(r"dissect copies \d+ state (\d) verdict (\d) errors (\d+) bits \d+ heard (\d+) of (\d+)", log)
        self.assertEqual(len(sent), len(CASES), log)
        for (name, frame, copies, gap, joined), (nbits, repeat, rest, chips), check in zip(CASES, sent, done):
            with self.subTest(name):
                frame = {"one": one, "inside": inside, "held": held}[frame]
                self.assertEqual(chips[nbits:].strip("0"), "")
                chips = chips[:nbits]
                self.assertEqual(chips, ("0" * gap).join([frame] * joined))
                self.assertEqual(nbits, len(chips))
                self.assertEqual(joined * repeat + rest, copies)
                self.assertLessEqual(nbits, 2040)                   # the LR2021's bits
                self.assertLessEqual((nbits + 7) // 8 * 8 * 1_000_000 // 2498, 900_000)   # and its air time, us
                self.assertEqual(check, ("4", "1", "0", str(copies), str(copies)), log)
        self.assertEqual(len(done), len(CASES), log)
        # the check gain: by power, up after silence, down after clipping, kept when it was right
        self.assertIn("dissect gain 150 150 75 0 by power, 150 up 300 450 -1 down 350 stays -1 350, silent 400 450, loud 0 -1", log)

    def test_check_overloaded(self):
        """A check beside a loud sender: marks flattened at -3 dBFS, leftover carrier in the spaces."""
        with tempfile.TemporaryDirectory(dir=self.build) as tmp:
            result = self.run_app(tmp, 900, LAPSIM_SCRIPT=self.copies_script(), DISSECT_SIM_CASE="loud")
        log = result.stdout + result.stderr
        self.assertEqual(result.returncode, 0, log)
        done = re.findall(r"dissect copies \d+ state (\d) verdict (\d) errors (\d+) bits \d+ heard (\d+) of (\d+)", log)
        heard = re.findall(r"dissect heard baud (\d+) sent (\d+) level (-?\d+)", log)
        self.assertEqual(len(done), len(CASES), log)
        self.assertEqual(len(heard), len(CASES), log)
        for (name, _, copies, _, _), check, (baud, sent, level) in zip(CASES, done, heard):
            with self.subTest(name):
                self.assertEqual(level, "-30", log)
                self.assertEqual(check, ("4", "1", "0", str(copies), str(copies)), log)
                self.assertLess(abs(int(baud) - int(sent)), 0.02 * int(sent), log)

    def test_long_pauses_stay_in(self):
        """Copies 11 ms apart, as many remotes send them, are kept as one capture."""
        frame = remote(0x33A5C70E)
        with tempfile.TemporaryDirectory(dir=self.build) as tmp:
            result = self.run_app(tmp, 120, LAPSIM_SCRIPT=f"10:{burst((frame + '0' * 27) * 3 + frame)}")
        log = result.stdout + result.stderr
        self.assertEqual(result.returncode, 0, log)
        cut = re.search(r"dissect trim id \d+ pairs \d+ loud (\d+)\.\.(\d+) of", log)
        self.assertIsNotNone(cut, log)
        # four frames of 51.6 ms and three pauses of 10.8 ms, in blocks of half a millisecond
        self.assertGreater(int(cut[2]) - int(cut[1]), 2 * (4 * 51.6 + 3 * 10.8 - 3), log)


if __name__ == "__main__":
    unittest.main()
