"""A pretend LakeShark network console (ls_netcon) for testing Link and the
hub without a board: TCP sign-in, console lines with echo and prompt, a few
commands, and the screen as 'term serial ... ack z' frames (deflated VT
text, CRC-16, acks). Answers LSFIND on UDP like a board.

  python fake_board.py [--port 2324] [--password secret1]
"""

import argparse
import socket
import threading
import time
import zlib

PROMPT = b"lakeshark> "
COLS, ROWS = 52, 20


def crc16(b):
    c = 0xFFFF
    for x in b:
        c ^= x << 8
        for _ in range(8):
            c = ((c << 1) ^ 0x1021) & 0xFFFF if c & 0x8000 else (c << 1) & 0xFFFF
    return c


def frame(payload, z):
    return bytes([0x1C if z else 0x1E]) + b"%04X" % len(payload) + payload + b"\x1f" + b"%04X" % crc16(payload)


def update(n):
    """One screen update as the board sends it with 'z': deflated pieces, then an empty frame."""
    e = "\x1b"
    text = f"{e}[2J{e}[H{e}[38;2;70;214;224m LAKESHARK FAKE BOARD  frame {n}\r\n"
    for y in range(ROWS - 2):
        text += f"{e}[38;5;{16 + (y * 7 + n) % 200}m" + "".join(chr(0x2800 + ((x * 13 + y * 7 + n) % 255)) for x in range(COLS - 2)) + "\r\n"
    c = zlib.compressobj(6, zlib.DEFLATED, -15)
    raw = c.compress(text.encode()) + c.flush()
    out = b""
    for i in range(0, len(raw), 3000):
        out += frame(raw[i:i + 3000], True)
    return out + frame(b"", False)


class Client:
    def __init__(self, sock, password, log, still=False):
        self.s, self.password, self.log = sock, password, log
        # still: a screen that is not changing, like a home screen. The board
        # sends one update when the feed begins (after its 300 ms hold-off)
        # and then only when a key changes something.
        self.still, self.dirty, self.start = still, False, 0.0
        self.lock = threading.Lock()
        self.term = False
        self.unacked = 0
        self.n = 0
        self.keys = []
        self.alive = True

    def send(self, b):
        with self.lock:
            try:
                self.s.sendall(b)
            except OSError:
                self.alive = False

    def feeder(self):
        while self.alive:
            if self.term and self.unacked < 2 and time.monotonic() >= self.start and (self.dirty or not self.still):
                self.dirty = False
                self.n += 1
                self.unacked += 1
                self.send(update(self.n))
            time.sleep(0.05)

    def run_line(self, line):
        quiet = line.startswith(("term in ", "term ev ", "term lat ")) or line in ("term ack", "term ping")
        if not quiet:
            self.send(line.encode() + b"\n")
        out = ""
        if line == "version":
            out = "LakeShark 3.3.0-fake  board=FAKE-P4  built Nov 30 2026 12:00:00  IDF v5.5.4\n"
        elif line.startswith("term serial"):
            if self.term:
                out = "term: serial is already on\n"
            else:
                out = f"term: serial begin cols {COLS} rows {ROWS} baud 115200\n"
                self.unacked = 0
                self.start = time.monotonic() + 0.3
                self.dirty = True
                self.term = True
        elif line == "term off":
            if self.term:
                self.term = False
                out = "\nterm: serial end\n"
        elif line == "term ack":
            self.unacked = max(0, self.unacked - 1)
        elif line.startswith("term in "):
            self.keys.append(bytes.fromhex(line[8:]))
            self.dirty = True
            self.log(f"key {self.keys[-1]!r}")
        elif line == "term ping":
            pass
        elif line == "app list":
            out = "".join(f"APP OK app id=fake{i} name=Fake%20app%20{i} version=1.{i}.0 size={4096 + i} signed=yes\n"
                          for i in range(30)) + "APP OK list end\n"
        elif line.startswith("sd ls"):
            out = "".join(f"  dir{i:02d}    <dir>\n" if i < 8 else f"  file{i:02d}.txt    {1000 + i}\n"
                          for i in range(50)) + "sd: 50 entries\n"
        else:
            out = "Unrecognized command\n"
        if out:
            self.send(out.encode())
        if not quiet:
            self.send(PROMPT)

    def serve(self):
        self.send(b"LakeShark console\n")
        f = self.s.makefile("rb")
        first = f.readline().decode(errors="replace").strip()
        if first != "auth " + self.password:
            time.sleep(0.3)
            self.send(b"auth: wrong password\n")
            self.log("wrong password")
            return
        self.send(b"auth: ok\n")
        self.log("signed in")
        threading.Thread(target=self.feeder, daemon=True).start()
        buf = b""
        while self.alive:
            try:
                data = self.s.recv(4096)
            except OSError:
                break
            if not data:
                break
            buf += data.replace(b"\r", b"\n")
            while b"\n" in buf:
                line, buf = buf.split(b"\n", 1)
                if line.strip():
                    self.run_line(line.decode(errors="replace").strip())
        self.alive = False
        self.log("client left")


def udp_find(port, log, legacy):
    u = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    u.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    u.bind(("0.0.0.0", port))
    while True:
        data, addr = u.recvfrom(64)
        if data.startswith(b"LSFIND"):
            # As one board on a cable and on Wi-Fi: loopback plays the cable.
            via = b"eth" if addr[0].startswith("127.") else b"wifi"
            more = b"" if legacy else b" via=%s id=fa4e0b0a0d01" % via
            u.sendto(b"LSHERE 1 port=%d board=FAKE-P4 version=3.3.0-fake busy=0%s\n" % (port, more), addr)
            log(f"LSFIND from {addr[0]}")


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--port", type=int, default=2324)
    p.add_argument("--password", default="secret1")
    p.add_argument("--legacy", action="store_true", help="answer LSFIND as a board from before via= and id=")
    p.add_argument("--still", action="store_true", help="a screen that does not change: one update at the start, then on keys")
    a = p.parse_args()

    def log(m):
        print("fake board: " + m, flush=True)

    threading.Thread(target=udp_find, args=(a.port, log, a.legacy), daemon=True).start()
    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind(("127.0.0.1", a.port))
    srv.listen(1)
    log(f"listening on 127.0.0.1:{a.port}")
    while True:
        c, addr = srv.accept()
        c.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        try:
            Client(c, a.password, log, a.still).serve()
        except OSError:
            log("connection reset")
        try:
            c.close()
        except OSError:
            pass


if __name__ == "__main__":
    main()
