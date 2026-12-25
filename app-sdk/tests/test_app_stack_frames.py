"""No store app function may have a frame larger than any board could give it.

Apps run on the screen task (8 KB) and nothing checks it at run time. stackuse.py adds up the whole way down when an
app is built for the board; this one needs only a PC compiler and sees single frames:
BLE EXPLORER 2.2 put 64 notification records (~11.5 KB) on it in save_begin, overran it on S (save JSON) and the
board panicked with the PC in text. Every app source is compiled for the host with -fstack-usage; any function
whose frame is over LIMIT bytes fails. Host frames are a little larger than RISC-V ones (64-bit pointers), so
the limit is what draw() has left there.
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

SDK = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(SDK))
import lap  # noqa: E402

LIMIT = 6144


def compiler():
    for name in ("gcc", "x86_64-w64-mingw32-gcc"):
        p = shutil.which(name)
        if p:
            return p
    for p in (r"C:\mingw64\bin\gcc.exe",):
        if os.path.isfile(p):
            return p
    return None


class AppStackFrames(unittest.TestCase):
    def test_no_app_function_takes_half_the_worker_stack(self):
        cc = compiler()
        if not cc:
            self.skipTest("no host gcc")
        big, failed = [], []
        apps = sorted(d for d in (SDK / "apps").iterdir() if (d / "app.json").is_file() or any(d.glob("*.c")))
        with tempfile.TemporaryDirectory() as tmp:
            for app in apps:
                srcs = [Path(s) for s in lap.project_sources(app)]
                for i, src in enumerate(srcs):
                    obj = Path(tmp) / ("%s_%d.o" % (app.name, i))
                    r = subprocess.run([cc, "-std=gnu11", "-O2", "-c", "-fstack-usage", "-include",
                                        str(SDK / "tools" / "sim_alloc.h"), "-I", str(SDK / "include"),
                                        "-I", str(SDK / "lib"), "-I", str(app), str(src), "-o", str(obj)],
                                       capture_output=True, text=True, errors="replace")
                    if r.returncode:
                        failed.append("%s: %s" % (src.relative_to(SDK), r.stderr.strip().splitlines()[-1:]))
                        continue
                    su = obj.with_suffix(".su")
                    for line in su.read_text(errors="replace").splitlines():
                        m = re.match(r"(.*):(\d+):\d+:(\S+)\s+(\d+)\s+(\S+)", line)
                        if m and int(m.group(4)) > LIMIT:
                            big.append("%s %s:%s %s bytes" % (app.name, Path(m.group(1)).name, m.group(2) + " " + m.group(3), m.group(4)))
        self.assertEqual(failed, [], "app sources that do not compile for the host")
        self.assertEqual(big, [], "stack frames over %d bytes (the screen task has 8 KB in all)" % LIMIT)


if __name__ == "__main__":
    unittest.main()
