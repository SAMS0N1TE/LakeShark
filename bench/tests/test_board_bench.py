"""Scripted console replies exercise the report without attaching hardware."""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from bench import collect, rates


class Console:
    def __init__(self, battery=True, failed=None):
        self.at = 1000000
        self.app = "home"
        self.chip = False
        self.commands = []
        self.battery = battery
        self.failed = failed
        self.z = 8

    def write(self, data):
        cmd = data.decode().strip()
        self.commands.append(cmd)
        if cmd == "mute on":
            self.line = "mute=1"
        elif cmd == "wf cpu 3000":
            self.line = "wf cpu: core0 7% core1 3% busy over 3000 ms"
        else:
            op = cmd.split()[1]
            if op == self.failed:
                self.line = "BENCH error=unavailable"
                return
            if op in ("home", "map", "diag", "falls"):
                self.app = op
            self.chip = op == "narrow" or (op == "sample" and self.chip)
            self.z += (op == "in") - (op == "out")
            self.at += 1000000
            seconds = self.at // 1000000
            self.line = (f"BENCH op={op} app={self.app} us=12500 at={self.at} z={self.z} ram=100 psram=200 "
                         f"drain={120 if self.battery else -1} lora=1 rows={seconds * 10} last={seconds * 1000} "
                         f"visits={seconds * 25} visit_ms={seconds * 1000} chip={int(self.chip)} frames={seconds * 100} pictures={seconds * 20} "
                         "radio=LR2021 version=fixture board=test board")

    def read_until(self, *_):
        return (self.line + "\r\n").encode()


for cold in (True, False):
    port = Console(battery=cold)
    report = collect(port, cold, [0, 2], lambda _: None)
    assert port.commands[0] == "mute on" and port.commands[-1] == "bench home"
    assert "test board | fixture" in report and "7% / 3%" in report
    assert "10.00 rows/s, 40.0 ms/pass" in report
    assert "10.00 rows/s, 100.0 ms" in report and "200.00 FFT/s, 100.00 frames/s, 20.00 pictures/s" in report
    assert ("120.0 mA" in report) == cold
    assert report.count("12.50 ms") == 3 + cold
    assert "100 / 200 B" in report

port = Console(failed="band0")
report = collect(port, False, [0, 2], lambda _: None)
assert "No completed window" in report and "200.00 FFT/s" in report
port = Console(failed="diag")
try:
    collect(port, False, [], lambda _: None)
except Exception as exc:
    assert str(exc) == "diag"
else:
    raise AssertionError("failure went unnoticed")
assert port.commands[-1] == "bench home"

a = dict(at=1000000, rows=3, last=0xfffffff0, visits=0, visit_ms=0, chip=1, lora=1, frames=10, pictures=2)
b = dict(a, at=2000000, rows=4, last=84, frames=11, pictures=3)
assert "100.0 ms" in rates(a, b, True)[0]
for change in (dict(chip=0), dict(lora=0), dict(rows=3), dict(at=0), dict(last=a["last"])):
    assert rates(a, dict(b, **change), True) == ("", "")
print("PASS board report, unavailable paths, cleanup, clock wrap and counter stalls")
