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

# The player's key row lists the pulse keys it answers.
g = grid("player-land", "-l", "-r", SUB)
assert "< > pulse" in g, g
assert "#3 HIGH" in grid("player-right", "-l", "-r", SUB, "-K", "right,right")
print("PASS the player's key row lists < > for the pulse")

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
assert f"< {299 // page * page + 1}-300 / 300 >" in end and "#300 LOW" in end, end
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
tx_view = "+5," + "@down," * 6
air = tx_view + "@right,@esc,"
assert re.search(r"TX view .*TRACE", grid("tx-view-trace", "-x", tx_view.rstrip(",")))
assert re.search(r"TX view .*AIR", grid("tx-view-air", "-x", tx_view + "@right"))
for land in ([], ["-l"]):
    for kind, repeats, facts in (("packet", 1, ("SYNC 4B", "D391D391", "04 00 01", "D071 OK", "2400 bd")),
                                 ("raw", 2, ("100 pulses", "Shortest 300 us", "longest 9300 us", "76.80 ms"))):
        base["LSSIM_SUBGHZ_AIR"] = kind
        send = air + "+1,+c,+t,"
        live = grid(kind + "-on-air", *land, "-A", "5", "-x", send + "~1")
        assert f"REPEAT 1/{repeats}" in live and "SENT x" not in live, live
        assert re.search(r"-\^-", live), live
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
assert "ON THE AIR" not in grid("trace-send", "-A", "5", "-x", "+1,+c,+t,~30")
file_air = "+5," + "@down," * 5 + "@right,@esc,+t,~30"
assert "SENT x1" in grid("file-air", "-A", "5", "-r", SUB, "-x", file_air)
base["LSSIM_SUBGHZ_AIR"] = "failure"
failed = grid("air-failure", "-A", "5", "-x", air + "+1,+c,+t,~30")
assert "NOT SENT" in failed and "Replay timed out" in failed and "SENT x1" not in failed, failed
print("PASS TX view, fixture airtime, persistent SEND, dismissal, BACK, resend and failure")
