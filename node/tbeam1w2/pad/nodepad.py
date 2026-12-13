"""nodepad: the node's TK21 stick as this PC's mouse, volume knob and remote.

    python nodepad.py COMx                  the node on USB
    python nodepad.py COMx --mode mouse     and put the node in MOUSE first
    python nodepad.py COMx --dry            print what it would do, move nothing
    python nodepad.py COMy --dongle         a LakeShark P4 hears the node over the air
                                            (NODE app, PAD tab, AIR on, PC OUT on)
    python nodepad.py COMx --pair           make the node's pairing key and print it
    python nodepad.py --udp --key HEX --bind 0.0.0.0
                                            the node on Wi-Fi (pad wifi join, pad to wifi):
                                            UDP 47011, only frames tagged with that key count

The node sends PD lines (node/tbeam1w2/PROTOCOL.md):
    PD m <dx> <dy> <buttons> <wheel>   pointer move; buttons 1 left 2 right 4 middle
    PD k <key>                         up down left right enter esc vol+ vol- mute next prev play
    PD d <NAME> <value>                a dial moved
    PD set <NAME> <value>              the stick press set it
    PD mode <mouse|dial NAME|keys|off>

On the node: PAD tab, OK, pick MOUSE, PC VOLUME or REMOTE KEYS; MENU leaves.
With pycaw installed, the PC VOL dial shows the PC's real volume.

Opening the port does not reset the node (DTR and RTS stay low). Windows
uses SendInput; elsewhere pynput, if it is installed. Needs pyserial."""
import argparse
import ipaddress
import socket
import sys
import time

serial = None   # pyserial, for the USB routes only

# ---- the node's 16-byte frame (radio and Wi-Fi), see node/tbeam1w2/PROTOCOL.md ----
M64 = (1 << 64) - 1
KEYS = ["", "up", "down", "left", "right", "enter", "esc", "vol+", "vol-", "mute", "next", "prev", "play"]
DIALS = ["PCVOL", "FREQ", "THRESH", "OLED", "LEVEL"]


def _rotl(x, b):
    return ((x << b) | (x >> (64 - b))) & M64


def siphash24(key, m):
    """SipHash-2-4, 64-bit out (the frame's tag is the low 32 bits)."""
    k0, k1 = int.from_bytes(key[:8], "little"), int.from_bytes(key[8:16], "little")
    v = [0x736F6D6570736575 ^ k0, 0x646F72616E646F6D ^ k1, 0x6C7967656E657261 ^ k0, 0x7465646279746573 ^ k1]

    def rnd():
        v[0] = (v[0] + v[1]) & M64; v[1] = _rotl(v[1], 13); v[1] ^= v[0]; v[0] = _rotl(v[0], 32)
        v[2] = (v[2] + v[3]) & M64; v[3] = _rotl(v[3], 16); v[3] ^= v[2]
        v[0] = (v[0] + v[3]) & M64; v[3] = _rotl(v[3], 21); v[3] ^= v[0]
        v[2] = (v[2] + v[1]) & M64; v[1] = _rotl(v[1], 17); v[1] ^= v[2]; v[2] = _rotl(v[2], 32)
    end = len(m) - len(m) % 8
    for i in range(0, end, 8):
        mi = int.from_bytes(m[i:i + 8], "little")
        v[3] ^= mi; rnd(); rnd(); v[0] ^= mi
    b = (len(m) << 56) & M64
    for i, c in enumerate(m[end:]):
        b |= c << (8 * i)
    v[3] ^= b; rnd(); rnd(); v[0] ^= b
    v[2] ^= 0xFF
    for _ in range(4):
        rnd()
    return v[0] ^ v[1] ^ v[2] ^ v[3]


def frame_make(kind, nid, ctr, a4, body, mode, key=None):
    """A frame as the node builds it, before PN9 (what Wi-Fi carries after "LSP2")."""
    f = bytes([ord(kind), nid, ctr & 0xFF, (ctr >> 8) & 0xFF, a4]) + bytes(body) + bytes([mode, 1 if key else 0])
    t = siphash24(key or bytes(16), f + bytes([(ctr >> 16) & 0xFF, (ctr >> 24) & 0xFF])) & 0xFFFFFFFF
    return f + t.to_bytes(4, "little")


class FrameRx:
    """Checks frames the way the NODE app does: the tag, then a counter newer than the last."""

    def __init__(self, key=None, node=None):
        self.key, self.node = key, node
        self.ctr = {}                 # node id -> the newest counter taken
        self.n = {"ok": 0, "bad": 0, "replay": 0, "dup": 0, "wait": 0, "locked": 0, "other": 0}

    def take(self, f):
        """A PD line for the frame, "" for one that moves nothing, None for one refused."""
        if len(f) != 16 or chr(f[0]) not in "MKDH":
            self.n["bad"] += 1
            return None
        nid, keyed = f[1], bool(f[11] & 1)
        if self.node is not None and nid != self.node:
            self.n["other"] += 1
            return None
        if keyed != bool(self.key):
            self.n["locked"] += 1     # keyed and we have no key, or open and we want keyed
            return None
        lo = f[2] | f[3] << 8
        last = self.ctr.get(nid)
        if f[0] == ord("H"):
            c = int.from_bytes(f[5:9], "little")
            if c & 0xFFFF != lo:
                self.n["bad"] += 1
                return None
        elif last is not None:
            c = (last & 0xFFFF0000) | lo
            if last - c > 0x8000:
                c += 0x10000
            elif c - last > 0x8000 and c >= 0x10000:
                c -= 0x10000
        else:
            self.n["wait"] += 1       # the next hello (1 s) puts us in step
            return None
        tag = siphash24(self.key or bytes(16), f[:12] + bytes([(c >> 16) & 0xFF, (c >> 24) & 0xFF])) & 0xFFFFFFFF
        if tag != int.from_bytes(f[12:16], "little"):
            self.n["bad"] += 1
            return None
        if last is not None:
            if c == last:
                self.n["dup"] += 1
                return ""
            if c < last:
                self.n["replay"] += 1
                return None
        self.ctr[nid] = c
        self.n["ok"] += 1
        k = chr(f[0])
        if k == "M":
            dx, dy = int.from_bytes(f[5:7], "little", signed=True), int.from_bytes(f[7:9], "little", signed=True)
            return f"PD m {dx} {dy} {f[4] & 7} {int.from_bytes(f[9:10], 'little', signed=True)}"
        if k == "K":
            return f"PD k {KEYS[f[4]]}" if 0 < f[4] < len(KEYS) else ""
        if k == "D" and f[4] < len(DIALS):
            v = int.from_bytes(f[5:9], "little", signed=True)
            return f"PD d {DIALS[f[4]]} {v / 1e6:.3f}" if f[4] == 1 else f"PD d {DIALS[f[4]]} {v}"
        return ""

VK = {"up": 0x26, "down": 0x28, "left": 0x25, "right": 0x27, "enter": 0x0D, "esc": 0x1B,
      "vol+": 0xAF, "vol-": 0xAE, "mute": 0xAD, "next": 0xB0, "prev": 0xB1, "play": 0xB3}
EXTENDED = {"up", "down", "left", "right", "vol+", "vol-", "mute", "next", "prev", "play"}


class WinInput:
    """SendInput through ctypes: relative moves, buttons, wheel, keys."""

    def __init__(self):
        import ctypes
        from ctypes import wintypes
        self.ctypes = ctypes
        ULONG_PTR = ctypes.c_size_t

        class MOUSEINPUT(ctypes.Structure):
            _fields_ = [("dx", wintypes.LONG), ("dy", wintypes.LONG), ("mouseData", wintypes.DWORD),
                        ("dwFlags", wintypes.DWORD), ("time", wintypes.DWORD), ("dwExtraInfo", ULONG_PTR)]

        class KEYBDINPUT(ctypes.Structure):
            _fields_ = [("wVk", wintypes.WORD), ("wScan", wintypes.WORD), ("dwFlags", wintypes.DWORD),
                        ("time", wintypes.DWORD), ("dwExtraInfo", ULONG_PTR)]

        class HARDWAREINPUT(ctypes.Structure):
            _fields_ = [("uMsg", wintypes.DWORD), ("wParamL", wintypes.WORD), ("wParamH", wintypes.WORD)]

        class _U(ctypes.Union):
            _fields_ = [("mi", MOUSEINPUT), ("ki", KEYBDINPUT), ("hi", HARDWAREINPUT)]

        class INPUT(ctypes.Structure):
            _fields_ = [("type", wintypes.DWORD), ("u", _U)]

        self.INPUT, self.MOUSEINPUT, self.KEYBDINPUT = INPUT, MOUSEINPUT, KEYBDINPUT
        self.user32 = ctypes.WinDLL("user32", use_last_error=True)
        self.user32.SendInput.argtypes = (wintypes.UINT, ctypes.POINTER(INPUT), ctypes.c_int)

    def _send(self, *inputs):
        arr = (self.INPUT * len(inputs))(*inputs)
        self.user32.SendInput(len(inputs), arr, self.ctypes.sizeof(self.INPUT))

    def _mouse(self, flags, dx=0, dy=0, data=0):
        i = self.INPUT(type=0)
        i.u.mi = self.MOUSEINPUT(dx, dy, data & 0xFFFFFFFF, flags, 0, 0)
        return i

    def move(self, dx, dy):
        self._send(self._mouse(0x0001, dx, dy))

    def button(self, which, down):
        flags = {1: (0x0002, 0x0004), 2: (0x0008, 0x0010), 4: (0x0020, 0x0040)}[which][0 if down else 1]
        self._send(self._mouse(flags))

    def wheel(self, notches):
        self._send(self._mouse(0x0800, data=120 * notches))

    def key(self, name):
        vk = VK[name]
        ext = 0x1 if name in EXTENDED else 0
        down, up = self.INPUT(type=1), self.INPUT(type=1)
        down.u.ki = self.KEYBDINPUT(vk, 0, ext, 0, 0)
        up.u.ki = self.KEYBDINPUT(vk, 0, ext | 0x2, 0, 0)
        self._send(down, up)


class PynputInput:
    def __init__(self):
        from pynput import keyboard, mouse
        self.m, self.k, self.Button, self.Key = mouse.Controller(), keyboard.Controller(), mouse.Button, keyboard.Key
        self.keys = {"up": self.Key.up, "down": self.Key.down, "left": self.Key.left, "right": self.Key.right,
                     "enter": self.Key.enter, "esc": self.Key.esc, "vol+": self.Key.media_volume_up,
                     "vol-": self.Key.media_volume_down, "mute": self.Key.media_volume_mute,
                     "next": self.Key.media_next, "prev": self.Key.media_previous, "play": self.Key.media_play_pause}

    def move(self, dx, dy):
        self.m.move(dx, dy)

    def button(self, which, down):
        b = {1: self.Button.left, 2: self.Button.right, 4: self.Button.middle}[which]
        (self.m.press if down else self.m.release)(b)

    def wheel(self, notches):
        self.m.scroll(0, notches)

    def key(self, name):
        k = self.keys[name]
        self.k.press(k)
        self.k.release(k)


class DryInput:
    def move(self, dx, dy):
        print(f"move {dx:+d} {dy:+d}")

    def button(self, which, down):
        print(f"button {which} {'down' if down else 'up'}")

    def wheel(self, notches):
        print(f"wheel {notches:+d}")

    def key(self, name):
        print(f"key {name}")


def pc_volume():
    """The master volume 0..100 through pycaw, or None."""
    try:
        from ctypes import POINTER, cast
        from comtypes import CLSCTX_ALL
        from pycaw.pycaw import AudioUtilities, IAudioEndpointVolume
        dev = AudioUtilities.GetSpeakers()
        vol = cast(dev.Activate(IAudioEndpointVolume._iid_, CLSCTX_ALL, None), POINTER(IAudioEndpointVolume))
        return int(round(vol.GetMasterVolumeLevelScalar() * 100))
    except Exception:
        return None


class Pad:
    def __init__(self, port, out, quiet):
        self.port, self.out, self.quiet = port, out, quiet
        self.held = 0                 # buttons down on the PC
        self.last = time.monotonic()
        self.vol_due = 0.0            # when to tell the node the PC's volume
        self.dongle = False

    def tell(self, cmd):
        if not self.dongle:           # a dongle's console is the board's, not the node's
            self.port.write((cmd + "\n").encode())

    def release_all(self):
        for b in (1, 2, 4):
            if self.held & b:
                self.out.button(b, False)
        self.held = 0

    def line(self, text):
        i = text.find("PD ")           # a dongle's console puts the app's name first
        if i < 0 or (i and text[i - 1] not in " ]:"):
            return
        p = text[i:].split()
        if len(p) < 2:
            return
        self.last = time.monotonic()
        kind = p[1]
        if kind == "m" and len(p) >= 6:
            dx, dy, b, w = int(p[2]), int(p[3]), int(p[4]), int(p[5])
            if dx or dy:
                self.out.move(dx, dy)
            for bit in (1, 2, 4):
                if (b & bit) != (self.held & bit):
                    self.out.button(bit, bool(b & bit))
            self.held = b
            if w:
                self.out.wheel(w)
        elif kind == "k" and len(p) >= 3 and p[2] in VK:
            self.out.key(p[2])
            if p[2] in ("vol+", "vol-", "mute"):
                self.vol_due = time.monotonic() + 0.4
        elif kind == "mode":
            self.release_all()
            if not self.quiet:
                print("node:", " ".join(p[2:]))
            if len(p) >= 4 and p[3] == "PCVOL":
                self.vol_due = time.monotonic()
        elif kind in ("d", "set") and not self.quiet:
            print("node dial:", " ".join(p[2:]) if kind == "d" else "set " + " ".join(p[2:]))

    def tick(self):
        now = time.monotonic()
        if self.held and now - self.last > 2.0:     # the node went quiet with a button down: let go
            self.release_all()
        if self.vol_due and now >= self.vol_due:
            self.vol_due = 0.0
            v = pc_volume()
            if v is not None:
                self.tell(f"pad val PCVOL {v}")


def main():
    ap = argparse.ArgumentParser(description="the node's stick as this PC's mouse, volume knob and remote")
    ap.add_argument("port", nargs="?", help="the node's serial port, COMx or /dev/ttyACM0 (not with --udp)")
    ap.add_argument("--mode", choices=["mouse", "keys", "vol"], help="put the node in this pad mode first")
    ap.add_argument("--speed", type=int, help="pointer px/s at full lean (node default 1400)")
    ap.add_argument("--dry", action="store_true", help="print what it would do, touch nothing")
    ap.add_argument("--quiet", action="store_true", help="do not print dial and mode lines")
    ap.add_argument("--send", action="append", default=[], help="a node command to send first (repeatable)")
    ap.add_argument("--for", dest="secs", type=float, default=0, help="stop after this many seconds")
    ap.add_argument("--dongle", action="store_true",
                    help="the port is a LakeShark board hearing the node over the air: read only")
    ap.add_argument("--pair", action="store_true", help="make the node's pairing key (pad pair) and print it")
    ap.add_argument("--udp", nargs="?", const=47011, type=int, metavar="PORT",
                    help="the node on Wi-Fi: listen for its frames on UDP (47011)")
    ap.add_argument("--bind", default="127.0.0.1",
                    help="the address to listen on (127.0.0.1); the node's frames come in on the LAN, "
                         "so 0.0.0.0 or this PC's LAN address, and then --key is required")
    ap.add_argument("--key", help="the pairing key, 32 hex digits, as `pad pair` printed it")
    ap.add_argument("--node", help="only this node id (2 hex digits, the end of its MAC)")
    a = ap.parse_args()
    key = bytes.fromhex(a.key) if a.key else None
    if key is not None and len(key) != 16:
        sys.exit("--key is 32 hex digits")
    if a.udp is None and not a.port:
        sys.exit("give the node's serial port, or --udp for Wi-Fi")
    if a.pair:
        return pair(a.port)

    if a.dry:
        out = DryInput()
    elif sys.platform == "win32":
        out = WinInput()
    else:
        try:
            out = PynputInput()
        except ImportError:
            sys.exit("on this system nodepad needs pynput: pip install pynput")

    if a.udp is not None:
        return udp(a, out, key)
    s = open_port(a.port)
    pad = Pad(s, out, a.quiet)
    pad.dongle = a.dongle
    if a.speed:
        pad.tell(f"pad speed {a.speed}")
    if a.mode:
        pad.tell({"mouse": "pad mouse", "keys": "pad keys", "vol": "pad dial PCVOL"}[a.mode])
    for c in a.send:
        for one in c.split(";"):
            pad.tell(one.strip())
            time.sleep(0.15)
    print(f"nodepad on {a.port}{' (dry)' if a.dry else ''}: PAD on the node, MENU leaves. Ctrl+C stops.")
    t_end = time.monotonic() + a.secs if a.secs else None
    buf = b""
    try:
        while t_end is None or time.monotonic() < t_end:
            buf += s.read(512)
            while b"\n" in buf:
                raw, buf = buf.split(b"\n", 1)
                pad.line(raw.decode(errors="replace").strip())
            pad.tick()
    except KeyboardInterrupt:
        pass
    finally:
        pad.release_all()
        s.close()


def open_port(name):
    global serial
    try:
        import serial as _serial
    except ImportError:
        sys.exit("the USB routes need pyserial: pip install pyserial")
    serial = _serial
    s = serial.Serial()
    s.port, s.baudrate, s.timeout = name, 115200, 0.05
    s.dtr = s.rts = False             # opening must not reset the node
    s.open()
    return s


def pair(port):
    """pad pair on the node; the key it prints is the one --key wants."""
    s = open_port(port)
    s.write(b"pad pair\n")
    t_end, buf = time.monotonic() + 3, b""
    try:
        while time.monotonic() < t_end:
            buf += s.read(256)
            for raw in buf.split(b"\n"):
                p = raw.decode(errors="replace").split()
                if len(p) >= 4 and p[:2] == ["PD", "pair"] and len(p[3]) == 32:
                    print(f"node {p[2]} key {p[3]}")
                    print(f"  python nodepad.py --udp --key {p[3]} --node {p[2]} --bind 0.0.0.0")
                    return
    finally:
        s.close()
    sys.exit("no PD pair line from the node (firmware 0.2.0 or later?)")


def udp(a, out, key):
    """The node's frames over Wi-Fi: "LSP2" and the 16 bytes, one per datagram."""
    try:
        loop = ipaddress.ip_address(a.bind).is_loopback
    except ValueError:
        sys.exit("--bind takes an IP address")
    if not loop and key is None:
        sys.exit("listening on the LAN needs --key: anyone there could send frames "
                 "(nodepad.py COMx --pair prints it)")
    rx = FrameRx(key, int(a.node, 16) if a.node else None)
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    sock.bind((a.bind, a.udp))
    sock.settimeout(0.05)
    where = "this PC only" if loop else "the LAN"
    print(f"nodepad on UDP {a.bind}:{a.udp} ({where}{', dry' if a.dry else ''}); "
          f"{'only frames tagged with the key' if key else 'open frames'} count. Ctrl+C stops.")
    pad = Pad(None, out, a.quiet)
    pad.dongle = True                 # nothing goes back to the node this way
    t_end = time.monotonic() + a.secs if a.secs else None
    try:
        while t_end is None or time.monotonic() < t_end:
            try:
                d, _ = sock.recvfrom(64)
            except socket.timeout:
                d = None
            if d and len(d) == 20 and d[:4] == b"LSP2":
                text = rx.take(d[4:])
                if text:
                    pad.line(text)
            pad.tick()
    except KeyboardInterrupt:
        pass
    finally:
        pad.release_all()
        sock.close()
        print("frames:", " ".join(f"{k}={v}" for k, v in rx.n.items()))


if __name__ == "__main__":
    main()
