"""BURST on made-up senders in the simulator: python app-sdk/apps/burst/tests/test_sim.py <lssim>

LAPSIM_DLL, when set, is the app to run in place of the one inside the simulator."""
import array
import math
import os
from pathlib import Path
import random
import re
import struct
import subprocess
import sys
import tempfile

SIM = str(Path(sys.argv[1]).resolve())
RATE, CENTER = 250000, 433920000                    # where BURST listens on its first start


def message(hz, amp, pulses):
    """(I, Q) of pulses of 2 ms, 2 ms apart, with their carrier hz beside the centre"""
    out = array.array("b")
    for n in range(pulses * RATE // 250):
        a = amp if n % (RATE // 250) < RATE // 500 else 0
        out.append(round(a * math.cos(2 * math.pi * hz * n / RATE)))
        out.append(round(a * math.sin(2 * math.pi * hz * n / RATE)))
    return out


def air(path, seconds, events):
    rnd = random.Random(3)
    noise = [rnd.choice((-2, -1, -1, 0, 0, 1, 1, 2)) for _ in range(100003)]
    whole = array.array("b", (noise * (2 * seconds * RATE // len(noise) + 1))[:2 * seconds * RATE])
    for t, m in events:
        at = 2 * round(t * RATE)
        for i, v in enumerate(m[:len(whole) - at]):
            whole[at + i] += v
    Path(path).write_bytes(whole.tobytes())
    return seconds * RATE


def run(path, pairs, script, frames, card=None, square=False):
    env = {**os.environ, "LAPSIM": "burst", "LAPSIM_CONSENT": "grant", "LAPSIM_SCRIPT": script,
           "LAPSIM_AIR": f"s8,{RATE},{CENTER},0,{pairs},{path}"}
    if "LAPSIM_DLL" in env: env["LAPSIM_DLL"] = str(Path(env["LAPSIM_DLL"]).resolve())
    with tempfile.TemporaryDirectory() as d:
        r = subprocess.run([SIM, "lap", "-f", str(frames), "-A", "40", "-d", "-o", os.path.join(d, "x.bmp")] + (["--corep4x"] if square else []),
                           cwd=card or d, capture_output=True, text=True, errors="replace", timeout=110, env=env)
    assert r.returncode == 0, r.stderr[-400:]
    return r.stdout


def px(col, row): return f"{col * 8 + 4},{row * 16 + 8}"


def cell(grid, word):
    """The place of a word on the page, as a tap wants it"""
    for l in grid.splitlines():
        m = re.match(r" *(\d+) (.*)", l)
        if m and word in m.group(2): return m.group(2).index(word), int(m.group(1))
    raise AssertionError((word, grid))


with tempfile.TemporaryDirectory() as d:
    # One every 4 s, stops after 40 s; one every 6.5 s; one press of a key at 9 s, between the others.
    a, b, k = message(20000, 24, 6), message(-45000, 14, 3), message(-8000, 50, 40)
    ev = [(1.0 + 4 * i, a) for i in range(10)] + [(2.7 + 6.5 * i, b) for i in range(9)] + [(9.6, k)]
    p = os.path.join(d, "air.s8")
    n = air(p, 60, ev)

    g = run(p, n, "", 75)                       # 3 s
    assert "WHO COMES AGAIN" in g and "came once" in g and "four times are needed" in g and "NEXT ==" not in g, g
    g = run(p, n, "", 175)                      # 7 s
    assert re.search(r"4\.000 s between", g) and "its period is known in" in g, g
    g = run(p, n, "", 900)                      # 36 s
    assert "== NEXT" in g and re.search(r"\+20\.\d kHz .*every 4\.000 s", g) and re.search(r"-45\.\d kHz .*every 6\.500 s", g), g
    assert re.search(r"-8\.\d kHz .*came once", g) and "DUE 3" in g and "0 missed" in g, g
    x, y = cell(g, "+20.0 kHz")
    print("PASS a board of who comes again, from the first time on")

    # A tap on its line opens it; what it says there is what was sent.
    s = run(p, n, "895:tap=%s" % px(x + 3, y), 900)
    assert "LAST TRANSMISSION" in s and "KEEPS TIME" in s and "6 pulses" in s and "433.94 MHz, +20.0 kHz" in s and re.search(r"LENGTH +22\.\dms", s), s
    assert re.search(r"SHAPE +(9\d|100) % like the one before", s), s
    print("PASS SENDER measures it")

    # It stops: said, and at the end of the list.
    g = run(p, n, "", 1420)                     # 57 s
    assert re.search(r"sender \d stopped, \d missed in a row", g) or re.search(r"silent for 2\d s", g), g
    assert re.search(r"\+20\.\d kHz .*silent for", g) and g.index("-45.0 kHz") < g.index("+20.0 kHz"), g
    print("PASS one that stops is said")

    # The square has room for two of the three: a finger brings the last one up.
    g = run(p, n, "", 900, square=True)
    assert "1 to 3 of 3" in g or "DUE 3" in g, g
    many = [(1 + 5 * i + .8 * j, message(-90000 + 40000 * j, 20, 3)) for i in range(5) for j in range(5)]
    q = os.path.join(d, "many.s8")
    m = air(q, 30, many)
    g = run(q, m, "", 700, square=True)
    assert "1 to 3 of 5" in g and "== SENDERS" in g, g
    g = run(q, m, "690:swipe=U", 700, square=True)
    assert "3 to 5 of 5" in g, g
    g = run(q, m, "660:swipe=U;690:tap=%s" % px(10, 19), 700, square=True)
    assert "LAST TRANSMISSION" in g and re.search(r"SENDER .*\[\d\]", g), g
    print("PASS a finger reaches every sender on the square")

    # SAVE writes the transmission as the board records: the same samples come back.
    card = os.path.join(d, "card")
    os.mkdir(card)
    g = run(p, n, "895:key=@enter;900:key=w", 1000, card=card)
    f = list(Path(card).rglob("*.lsr"))
    assert len(f) == 1 and re.search(r"saved burst/s\d-\d{6}\.lsr", g), (f, g)
    raw = f[0].read_bytes()
    assert raw[:4] == b"LSR2" and struct.unpack_from("<HHIIQ", raw, 4)[:3] == (1, 128, 1), raw[:32]
    rate = struct.unpack_from("<I", raw, 12)[0]
    at, power = 128, []
    while at < len(raw):
        size = struct.unpack_from("<I", raw, at)[0]
        iq = struct.unpack_from("<%dh" % (size // 2), raw, at + 48)
        power += [iq[i] ** 2 + iq[i + 1] ** 2 for i in range(0, len(iq), 2)]
        at += 48 + size
    assert at == len(raw)
    ms = rate // 1000
    level = [sum(power[i:i + ms]) for i in range(0, len(power) - ms, ms)]
    on = [i for i, v in enumerate(level) if v > max(level) / 4]
    assert 50 <= len(level) <= 70 and 17 <= on[0] <= 23 and 20 <= on[-1] - on[0] <= 24, (len(level), on)
    print("PASS SAVE keeps the transmission, 20 ms of quiet on both sides")

    # What was set is there next time.
    run(p, n, "10:key=t;12:key=t", 60, card=card)
    assert "5 MIN" in run(p, n, "", 30, card=card)
    print("PASS it remembers")

    # the radio comes after the app was opened: it starts by itself
    late = "0:radio=none;60:radio=sim"
    g = run(p, n, late, 50)
    assert "! " in g and "LIVE" not in g, g[:900]
    g = run(p, n, late, 200)
    assert "! " not in g and "LIVE" in g, g[:900]
    print("PASS a radio that comes later is taken")

    # closed for a while and back: it says what was heard of that time, and the board of senders went on
    g = run(p, n, "10:key=c;300:hide;800:show", 830)
    said = re.search(r"closed for (\d+) s: (LOST <?\d+%|all of it heard)", g)
    assert said and 18 <= int(said.group(1)) <= 22, g[-3000:]
    print("PASS closed and back:", said.group(0))
