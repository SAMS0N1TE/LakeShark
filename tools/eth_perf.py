#!/usr/bin/env python3
"""TCP throughput between this PC and a LakeShark board, both ways.

On the board first: `eth perf` (listens on TCP 5201 for 60 s; `eth perf 300`
for longer). Then here:

    python tools/eth_perf.py 169.254.77.3            # 10 s each way
    python tools/eth_perf.py 192.168.16.208 --secs 5 # over Wi-Fi instead

It measures whichever interface reaches that address. Upload is PC to board
(the board counts what arrived and says so), download is board to PC. Ping
round trips are taken while each direction runs, since a link that is fast
but stalls feels slow. Standard library only.

Protocol (main/ls_eth_perf.h): four bytes 'L' 'P' then 'U' or 'D' then the
seconds 1..30. 'U': send, half-close, read "LSPERF rx <bytes> <us>". 'D':
read until the board closes.
"""
import argparse
import re
import socket
import subprocess
import sys
import threading
import time

PORT = 5201
CHUNK = 64 * 1024


def _ping_once(host):
    flag = "-n" if sys.platform.startswith("win") else "-c"
    wait = ["-w", "1000"] if sys.platform.startswith("win") else ["-W", "1"]
    try:
        out = subprocess.run(["ping", flag, "1", *wait, host], capture_output=True, text=True, timeout=3).stdout
    except (OSError, subprocess.TimeoutExpired):
        return None
    m = re.search(r"time[=<]\s*([\d.]+)\s*ms", out)
    return float(m.group(1)) if m else None


class Pinger:
    """Pings in the background while a test runs."""

    def __init__(self, host, enabled=True):
        self.host, self.enabled, self.times = host, enabled, []
        self._stop = threading.Event()
        self._thread = threading.Thread(target=self._run, daemon=True)

    def _run(self):
        while not self._stop.is_set():
            t = _ping_once(self.host)
            if t is not None:
                self.times.append(t)
            self._stop.wait(0.2)

    def __enter__(self):
        if self.enabled:
            self._thread.start()
        return self

    def __exit__(self, *exc):
        self._stop.set()
        if self.enabled:
            self._thread.join()

    def summary(self):
        if not self.times:
            return "no pings"
        v = sorted(self.times)
        return "ping min %.0f median %.0f max %.0f ms (%d)" % (v[0], v[len(v) // 2], v[-1], len(v))


def _connect(host, port, mode, secs):
    s = socket.create_connection((host, port), timeout=10)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 4 << 20)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_SNDBUF, 4 << 20)
    s.sendall(b"LP" + mode + bytes([secs]))
    return s


def upload(host, secs, port=PORT):
    """PC to board. Returns (bytes sent, seconds, board bytes, board seconds)."""
    s = _connect(host, port, b"U", secs)
    data = bytes(CHUNK)
    sent, start = 0, time.time()
    while time.time() - start < secs:
        s.sendall(data)
        sent += len(data)
    el = time.time() - start
    s.shutdown(socket.SHUT_WR)
    reply = b""
    s.settimeout(secs + 10)
    while not reply.endswith(b"\n"):
        d = s.recv(256)
        if not d:
            break
        reply += d
    s.close()
    m = re.match(rb"LSPERF rx (\d+) (\d+)", reply)
    if not m:
        raise RuntimeError("board answered %r" % reply)
    return sent, el, int(m.group(1)), int(m.group(2)) / 1e6


def download(host, secs, port=PORT):
    """Board to PC. Returns (bytes received, seconds from the first byte)."""
    s = _connect(host, port, b"D", secs)
    s.settimeout(secs + 10)
    got, first = 0, None
    while True:
        d = s.recv(1 << 20)
        if not d:
            break
        if first is None:
            first = time.time()
        got += len(d)
    el = time.time() - first if first else 0
    s.close()
    return got, el


def mbit(n, secs):
    return n * 8 / secs / 1e6 if secs > 0 else 0.0


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    p.add_argument("host", help="the board's address (eth or wifi; see 'eth' or 'wifi' on its console)")
    p.add_argument("--secs", type=int, default=10, help="seconds each way, 1..30 (default 10)")
    p.add_argument("--port", type=int, default=PORT)
    p.add_argument("--no-ping", action="store_true", help="skip the ping while loaded")
    a = p.parse_args(argv)
    if not 1 <= a.secs <= 30:
        p.error("--secs must be 1..30")
    try:
        with Pinger(a.host, not a.no_ping) as pu:
            sent, el, rx, rx_s = upload(a.host, a.secs, a.port)
        print("PC -> board: %.1f Mbit/s sent, board counted %.1f Mbit/s (%d of %d bytes)  %s"
              % (mbit(sent, el), mbit(rx, rx_s), rx, sent, pu.summary()))
        with Pinger(a.host, not a.no_ping) as pd:
            got, el = download(a.host, a.secs, a.port)
        print("board -> PC: %.1f Mbit/s (%d bytes in %.1f s)  %s" % (mbit(got, el), got, el, pd.summary()))
    except ConnectionRefusedError:
        print("refused: run 'eth perf' on the board's console first (it listens for 60 s)")
        return 2
    except (OSError, RuntimeError) as e:
        print("failed: %s" % e)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
