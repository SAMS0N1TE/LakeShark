"""Run the board's visible-screen benchmarks over a single USB console."""
import argparse
from pathlib import Path
import re
from statistics import mean, median
import time

BANDS = ("mesh watch", "US915 ISM", "EU868", "433 ISM", "315 remotes", "full range")
COLUMNS = ("Board", "Firmware", "Measurement", "Method", "Result")
FIELDS = "us at z ram psram drain lora rows last visits visit_ms chip frames pictures".split()


class Unsupported(Exception):
    pass


def parse(line, op):
    if line == "BENCH error=unavailable":
        raise Unsupported(op)
    if not line.startswith("BENCH op=") or " board=" not in line:
        raise RuntimeError(line)
    data, board = line[6:].rsplit(" board=", 1)
    data, version = data.rsplit(" version=", 1)
    data, radio = data.rsplit(" radio=", 1)
    row = dict(item.split("=", 1) for item in data.split())
    if row["op"] != op or not board or not version:
        raise RuntimeError("Unexpected bench reply")
    row.update(board=board, version=version, radio=radio)
    for k in FIELDS:
        row[k] = int(row[k])
    return row


def command(port, cmd, pattern):
    port.write((cmd + "\n").encode("ascii"))
    deadline = time.monotonic() + 7
    pending = b""
    while time.monotonic() < deadline:
        pending += port.read_until(b"\n", 1024)
        if len(pending) > 4096:
            raise RuntimeError("Console line overflow")
        if pending.endswith(b"\n"):
            line = pending.decode("utf-8", "replace").strip()
            pending = b""
            if re.fullmatch(pattern, line):
                return line
    raise RuntimeError(f"No complete reply to {cmd}")


def table(board, version, results):
    def cell(s):
        return str(s).replace("|", r"\|").replace("\n", " ")
    rows = [COLUMNS, ["---"] * len(COLUMNS)]
    rows.extend((board, version, *result) for result in results)
    return "".join("| " + " | ".join(map(cell, row)) + " |\n" for row in rows)


def rates(a, b, narrow):
    dt = (b["at"] - a["at"]) / 1e6
    n = b["rows"] - a["rows"]
    elapsed = (b["last"] - a["last"]) & 0xffffffff
    ok = (dt > 0 and a["lora"] and b["lora"] and a["rows"] > 0 and n > 0
          and 0 < elapsed < 60000 and a["chip"] == b["chip"] == narrow)
    visits = b["visits"] - a["visits"]
    visit_ms = (b["visit_ms"] - a["visit_ms"]) & 0xffffffff
    rows = f"{n / dt:.2f} rows/s" if ok else ""
    if ok and narrow:
        rows += f", {elapsed / n:.1f} ms/row"
    elif ok and visits > 0 and 0 < visit_ms < 60000:
        rows += f", {visit_ms / visits:.1f} ms/pass"
    frames = b["frames"] - a["frames"]
    pictures = b["pictures"] - a["pictures"]
    fft = ""
    if ok and narrow and frames > 0 and pictures > 0:
        fft = f"{2 * frames / dt:.2f} FFT/s, {frames / dt:.2f} frames/s, {pictures / dt:.2f} pictures/s"
    return rows, fft


def collect(port, cold, bands, wait=time.sleep):
    def bench(op, expected=None):
        r = parse(command(port, "bench " + op, r"BENCH .*"), op)
        if expected and r["app"] != expected:
            raise RuntimeError(f"Expected {expected}, saw {r['app']}")
        return r

    command(port, "mute on", "mute=1")
    first = bench("sample", "home")
    results = []
    add = lambda name, method, value: results.append((name, method, value))
    try:
        wait(2)
        busy = command(port, "wf cpu 3000", r"wf cpu: core0 -?\d+% core1 -?\d+% busy over 3000 ms")
        loads = [int(x) for x in re.findall(r"(-?\d+)%", busy)]
        add("Idle load", "HOME, busy share per core over 3 s",
            " / ".join(f"{v}%" for v in loads) if all(0 <= v <= 100 for v in loads) else "")
        idle = bench("sample", "home")
        add("Free memory", "HOME, internal / PSRAM, byte-addressable", f"{idle['ram']} / {idle['psram']} B")
        drain = [idle["drain"]]
        for _ in range(2):
            if drain[-1] < 0:
                break
            wait(5.2)
            drain.append(bench("sample", "home")["drain"])
        add("Battery drain", "HOME, mean of 3 discharge readings 5.2 s apart",
            f"{mean(drain):.1f} mA" if min(drain) > 0 else "")

        opened = bench("map", "map")
        add("MAP cold open", "First app frame after a fresh boot",
            f"{opened['us'] / 1000:.2f} ms" if cold else "")
        wait(1)
        z = bench("sample", "map")["z"]
        for label, ops, detail in (("pan", ("east", "west"), "32 px each way"),
                                   ("zoom", ("in", "out"), "one level each way")):
            values = []
            for op in ops * 3:
                try:
                    action = bench(op, "map")
                except Unsupported:
                    break
                values.append(action["us"])
                wait(.35)
            add(f"MAP {label}", f"z{z}, {detail}, median of 6 first frames",
                f"{median(values) / 1000:.2f} ms" if len(values) == 6 else "")
        times = []
        for _ in range(3):
            bench("home", "home")
            wait(.5)
            times.append(bench("diag", "diag")["us"])
        add("App open", "HOME to DIAG, median of 3 first frames", f"{median(times) / 1000:.2f} ms")
        bench("home", "home")
        bench("falls", "falls")
        for index in (*bands, None):
            narrow = index is None
            name = "433.920 MHz narrow" if narrow else BANDS[index]
            rows = fft = ""
            method = "No completed window"
            try:
                bench("narrow" if narrow else f"band{index}", "falls")
                for _ in range(12):
                    wait(.5)
                    a = bench("sample", "falls")
                    if a["lora"] and a["rows"] and a["chip"] == narrow:
                        break
                else:
                    raise Unsupported(name)
                wait(5)
                b = bench("sample", "falls")
                if b["at"] <= a["at"] or b["version"] != first["version"]:
                    raise RuntimeError("Board restarted")
                method = f"{b['radio']}, {(b['at'] - a['at']) / 1e6:.2f} s"
                rows, fft = rates(a, b, narrow)
            except Unsupported:
                pass
            add("FALLS " + name, method + (", accepted rows" if narrow else ", accepted rows and mean sweep revisit"), rows)
            if narrow:
                add("On-chip FFT", method + ", 2 x 256 points per frame", fft)
    finally:
        bench("home", "home")
    return table(first["board"], first["version"], results)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("port")
    p.add_argument("-o", type=Path, default=Path("benchmarks.md"))
    p.add_argument("--cold", action="store_true", help="I just booted to HOME without opening MAP")
    p.add_argument("--bands", nargs="+", type=int, choices=range(len(BANDS)), default=[0, 2, 3])
    args = p.parse_args()
    import serial
    port = serial.Serial(port=None, baudrate=115200, timeout=.25, write_timeout=2)
    port.dtr = port.rts = False
    port.port = args.port
    with port:
        port.reset_input_buffer()
        report = collect(port, args.cold, args.bands)
    args.o.write_text(report, encoding="utf-8")
    print(report, end="")


if __name__ == "__main__":
    main()
