"""SUB-GHZ: quality-of-life checks (lssim)."""
import os
from pathlib import Path
import re
import subprocess
import sys

exe = str(Path(sys.argv[1]).resolve())
bench = Path(__file__).resolve().parents[1]
out = Path(os.environ.get('LSSIM_TEST_OUT', bench / "build-blocks/subghz-qol"))
out.mkdir(parents=True, exist_ok=True)
base = {k: v for k, v in os.environ.items() if not k.startswith("LSSIM_")}
SUB = str(bench / "fixtures" / "cc1101-fsk-ch2-t99.sub")


def grid(name, *args):
    return subprocess.check_output([exe, "subghz", "-d", *args, "-o", str(out / (name + ".bmp"))],
                                   env=base, text=True, cwd=bench)


# A refusal names the key that clears it: F during a sweep says N stops it.
for land in ([], ["-l"]):
    g = grid("refusal" + ("-land" if land else ""), *land, "-k", "4nf")
    assert "Stop SCAN before retuning" in g and "(N)" not in g, g
    # and N does stop it
    assert "START" in grid("refusal-n", *land, "-k", "4nfn"), "N did not stop the sweep"
print("PASS a refusal names the key that clears it")

# The player steps through the pulses with < and >.
assert "#3 ON" in grid("player-right", "-l", "-r", SUB, "-K", "right,right")
print("PASS the player steps through the pulses")

base["LSSIM_SUBGHZ_CARD"] = "1"
g = grid("capture-wrapped", "-k", "6")
assert "< 1-61 / 61 >" in g and "61 edges" in g, g
assert "4800 bd" in g and "RSSI -78 dBm" in g, g
del base["LSSIM_SUBGHZ_CARD"]

long_sub = out / "wrapped-file.sub"
long_sub.write_text("Filetype: Flipper SubGhz RAW File\nVersion: 1\nFrequency: 433920000\n"
                    "Preset: FuriHalSubGhzPresetOok650Async\nProtocol: RAW\n"
                    "RAW_Data: " + "350 -1050 " * 150 + "\n")
start = grid("wrapped-file-start", "-r", str(long_sub))
match = re.search(r"< 1-(\d+) / 300 >", start)
assert match, start
page = int(match[1])
end = grid("wrapped-file-end", "-r", str(long_sub), "-k", ">" * 6)
assert f"< {299 // page * page + 1}-300 / 300 >" in end and "#300 OFF" in end, end
back = grid("wrapped-file-back", "-r", str(long_sub), "-k", ">" * 6 + "<" * 6)
assert match[0] in back, back
print("PASS portrait trace shows all 61 capture edges and pages to the last file edge")

# One arrival opens the card. Back reaches READ and Last Capture opens the
# same card again. No modal menu is needed for the five main actions.
base["LSSIM_SUBGHZ_ARRIVAL"] = "1"
for land in ([], ["-l"]):
    g = grid("read-arrival", *land, "-k", "1w")
    assert "CAPTURE #1" in g, g
    for key in ("BACK", "SEND", "SAVE", "RENAME", "INFO"):
        assert key in g, (key, g)
    assert "READ /" in grid("return-read", *land, "-x", "+1,+w,@esc")
    assert "CAPTURE #1" in grid("last-capture", *land, "-x", "+1,+w,@esc,@esc,+6")
print("PASS READ arrival opens the card and Last Capture reopens it")
del base["LSSIM_SUBGHZ_ARRIVAL"]

# Drive OPTIONS and SEND through their normal key path. Use a short, known
# radio fixture and move the simulator clock independently of key presses.
tx_view = "+5," + "@down," * 7
air = tx_view + "@right,@esc,"
def tx_face(output):
    lines = output.splitlines()
    row = next(i for i, line in enumerate(lines) if "SEND VIEW" in line.upper() and "|" in line)
    x = lines[row].upper().index("SEND VIEW")
    left, right = lines[row].rindex("|", 0, x), lines[row].index("|", x)
    return lines[row + 1][left + 1:right].strip().upper()


assert tx_face(grid("tx-view-trace", "-x", tx_view + "@left")) == "TRACE"
assert tx_face(grid("tx-view-air", "-x", tx_view.rstrip(","))) == "RAINBOW"
assert tx_face(grid("tx-view-both", "-x", tx_view + "@right")) == "TX + READ"
for land in ([], ["-l"]):
    for kind, repeats, facts in (("packet", 1, ("SYNC 4B", "D391D391", "04 00 01", "D071 OK", "2400 bd")),
                                 ("raw", 2, ("100 pulses", "Shortest 300 us", "longest 9300 us", "76.80 ms"))):
        base["LSSIM_SUBGHZ_AIR"] = kind
        send = air + "+1,+c,+t,"
        live = grid(kind + "-on-air", *land, "-A", "5", "-x", send + "~1")
        assert f"REPEAT 1/{repeats}" in live and "SENT x" not in live, live
        assert re.search(r"[=\]-]\^[=\]-]", live), live
        if repeats > 1:
            assert "REPEAT 2/2" in grid(kind + "-second-repeat", *land, "-A", "5", "-x", send + "~8")
        held = grid(kind + "-held", *land, "-A", "500", "-x", send + "~30")
        assert f"SENT x{repeats} at -9 dBm" in held, held
        for fact in facts:
            assert fact in held, (fact, held)
        assert "ON THE AIR" not in grid(kind + "-key", *land, "-A", "5", "-x", send + "~30,+_")
        assert "READ /" in grid(kind + "-back", *land, "-A", "5", "-x", send + "~30,@esc")
        assert f"REPEAT 1/{repeats}" in grid(kind + "-resend", *land, "-A", "5", "-x", send + "~30,+t")

base["LSSIM_SUBGHZ_AIR"] = "packet"
assert "ON THE AIR" not in grid("trace-send", "-A", "5", "-x", tx_view + "@left,@esc,+1,+c,+t,~30")
file_air = "+5," + "@down," * 5 + "@right,@esc,+t,~30"
assert "SENT x1" in grid("file-air", "-A", "5", "-r", SUB, "-x", file_air)
base["LSSIM_SUBGHZ_AIR"] = "failure"
failed = grid("air-failure", "-A", "5", "-x", air + "+1,+c,+t,~30")
assert "NOT SENT" in failed and "Replay timed out" in failed and "SENT x1" not in failed, failed
print("PASS TX view, fixture airtime, persistent SEND, dismissal, BACK, resend and failure")

# SAVED CODES compares the presses kept of one remote: never "rolling" from less than three different codes, and
# what a few changed bits are is not guessed.
def presses(kind, *args):
    env = dict(base, LSSIM_SUBGHZ_PRESSES=kind)
    return subprocess.check_output([exe, "subghz", "-d", *args, "-o", str(out / f"presses-{kind}.bmp")], env=env, text=True, cwd=bench)


SAYS = {"rolling": "ROLLING CODE", "buttons": "A FEW BITS CHANGE", "same": "THE SAME CODE EACH TIME"}
for kind, says in SAYS.items():
    assert says in presses(kind, "-k", "6"), kind       # the card says it in a word
    g = presses(kind, "-k", "6I")                       # and INFO why
    assert says in g and not any(o in g for o in SAYS.values() if o != says), (kind, g)
    assert ("nothing changed" in g) == (kind == "same") and ("none came back" in g) == (kind == "rolling"), (kind, g)
# Two rolling remotes of one kind: the opened one's three presses, and the other one's two are not laid over them.
g = presses("two", "-k", "6I")
assert "ROLLING CODE" in g and "3 CODES" in g and "2 captures from others of the same kind" in g, g
assert "numbered in a row" in g and "numbered in a row" not in presses("two", "-k", "6"), g
assert 34 <= int(re.search(r"(\d+)/66 bits stay", g).group(1)) < 56, g       # 34 fixed, the rest agree by chance
g = presses("two", "--corep4x", "-k", "6I")              # the square still puts two presses under each other
assert "numbered in a row" in g and len(re.findall(r"#\d+ x\d", g)) >= 6, g
assert "BAUD" not in g and "DEVIATION" not in g, g          # on/off keying has neither
print("PASS the presses of one remote are held against each other, another remote's are left out")

# Sideways with the keyboard on, no key stands on the glass and every letter still does what it says on it without.
for keys, title in (("6I", "CAPTURE INFO"), ("6N", "RENAME"), ("6n", "RENAME")):
    for keyboard in ({}, {"LSSIM_KEYPAD": "1"}):
        g = subprocess.check_output([exe, "subghz", "-l", "-d", "-k", keys, "-o", str(out / "keyboard.bmp")],
                                    env=dict(base, LSSIM_SUBGHZ_PRESSES="rolling", **keyboard), text=True, cwd=bench)
        assert title in g, (keys, keyboard, g)
print("PASS the keyboard has every key of a page that draws none")
