"""Checks for nodepad's frame side, no hardware: python test_nodepad.py

The vectors are the ones app-sdk/apps/tbeam_node/test checks the NODE app
against (built by a separate Python), so the node, the P4 and the PC agree.
The last part sends frames to nodepad --udp on 127.0.0.1 and reads what
it would have done (--dry)."""
import os
import socket
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import nodepad  # noqa: E402

fails = 0


def check(ok, what):
    global fails
    if not ok:
        fails += 1
        print("FAIL", what)


def pn9(b):
    s, out = 0x1FF, bytearray(b)
    for i in range(len(out)):
        out[i] ^= s & 0xFF
        for _ in range(8):
            s = (s >> 1) | (((s ^ (s >> 5)) & 1) << 8)
    return bytes(out)


K16 = bytes(range(16))
check(nodepad.siphash24(K16, bytes(range(15))) == 0xA129CA6149BE45E5, "SipHash-2-4 paper vector")

C0 = 0x12345
H1 = bytes([0xB7, 0x5F, 0x58, 0xB9, 0xEC, 0xC0, 0x10, 0x25, 0xEA, 0x7A, 0xD3, 0x39, 0x41, 0xF0, 0xB5, 0x1E])
M1 = bytes([0xB2, 0x5F, 0x5B, 0xB9, 0xEC, 0x8F, 0x33, 0xD2, 0x15, 0x85, 0xD3, 0x39, 0x22, 0xA2, 0x53, 0x4D])
MK = bytes([0xB2, 0x5F, 0x5B, 0xB9, 0xEC, 0x8F, 0x33, 0xD2, 0x15, 0x85, 0xD3, 0x38, 0x7F, 0x10, 0xA6, 0x19])
MOVE = bytes([0x0A, 0x00, 0xF6, 0xFF, 0xFF])   # dx 10, dy -10, wheel -1
hb = C0.to_bytes(4, "little") + b"\0"
check(pn9(nodepad.frame_make("H", 0xBE, C0, 1, hb, 1)) == H1, "hello frame vector")
check(pn9(nodepad.frame_make("M", 0xBE, C0 + 1, 1, MOVE, 1)) == M1, "move frame vector")
check(pn9(nodepad.frame_make("M", 0xBE, C0 + 1, 1, MOVE, 1, K16)) == MK, "keyed move frame vector")

rx = nodepad.FrameRx()
check(rx.take(pn9(M1)) is None and rx.n["wait"] == 1, "nothing before a hello")
check(rx.take(pn9(H1)) == "", "the hello puts it in step")
check(rx.take(pn9(M1)) == "PD m 10 -10 1 -1", "a move")
check(rx.take(pn9(M1)) == "" and rx.n["dup"] == 1, "the same counter twice is a duplicate")
check(rx.take(pn9(H1)) is None and rx.n["replay"] == 1, "an old counter is refused")
check(rx.take(pn9(MK)) is None and rx.n["locked"] == 1, "keyed frames need the key")
k = nodepad.frame_make("K", 0xBE, C0 + 2, 7, bytes(5), 3)
check(rx.take(k) == "PD k vol+", "a key")
d = nodepad.frame_make("D", 0xBE, C0 + 3, 1, (433920000).to_bytes(4, "little") + b"\4", 2)
check(rx.take(d) == "PD d FREQ 433.920", "a dial")
bad = bytearray(nodepad.frame_make("M", 0xBE, C0 + 4, 0, MOVE, 1))
bad[6] ^= 0x10
check(rx.take(bytes(bad)) is None and rx.n["bad"] == 1, "a changed byte fails the tag")

rk = nodepad.FrameRx(K16, 0xBE)
check(rk.take(nodepad.frame_make("H", 0xBE, C0, 1, hb, 1, K16)) == "", "keyed hello")
check(rk.take(pn9(MK)) == "PD m 10 -10 1 -1", "keyed move")
check(rk.take(nodepad.frame_make("M", 0xBE, C0 + 2, 0, MOVE, 1)) is None, "an open frame refused when keyed")
check(rk.take(nodepad.frame_make("M", 0xBF, C0 + 2, 0, MOVE, 1, K16)) is None and rk.n["other"] == 1, "another node")
k2 = bytes([1]) + K16[1:]
check(rk.take(nodepad.frame_make("M", 0xBE, C0 + 2, 0, MOVE, 1, k2)) is None, "the wrong key")

# --udp: a LAN bind without a key is refused; on 127.0.0.1 it moves (dry)
here = os.path.dirname(os.path.abspath(__file__))
r = subprocess.run([sys.executable, os.path.join(here, "nodepad.py"), "--udp", "47999", "--bind", "0.0.0.0",
                    "--dry", "--for", "1"], capture_output=True, text=True)
check(r.returncode != 0 and "--key" in (r.stderr + r.stdout), "LAN listener without a key refused")
p = subprocess.Popen([sys.executable, os.path.join(here, "nodepad.py"), "--udp", "47998", "--key", K16.hex(),
                      "--dry", "--for", "2.5"], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
time.sleep(1.0)
s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
send = [nodepad.frame_make("H", 0xBE, C0, 1, hb, 1, K16),
        nodepad.frame_make("M", 0xBE, C0 + 1, 0, MOVE, 1, K16),
        nodepad.frame_make("M", 0xBE, C0 + 1, 0, MOVE, 1, K16),            # duplicate
        nodepad.frame_make("K", 0xBE, C0 + 2, 5, bytes(5), 3, K16),        # enter
        nodepad.frame_make("M", 0xBE, C0 + 1, 0, MOVE, 1, K16),            # played back
        nodepad.frame_make("M", 0xBE, C0 + 3, 0, MOVE, 1)]                 # no key
for f in send:
    s.sendto(b"LSP2" + f, ("127.0.0.1", 47998))
    time.sleep(0.05)
out = p.communicate(timeout=10)[0]
check(out.count("move +10 -10") == 1, "one move through UDP")
check("key enter" in out, "a key through UDP")
check("replay=1" in out and "dup=1" in out and "locked=1" in out, "UDP counts: " + out.strip().splitlines()[-1])

print(f"{fails} failed")
sys.exit(1 if fails else 0)
