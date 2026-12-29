"""Drive the real card picker with test_air_log's made-up three-minute flight."""
from pathlib import Path
import os
import re
import subprocess
import sys
import tempfile


def exercise(sim, recorder, work):
    env = {k: v for k, v in os.environ.items() if not k.startswith(("LSSIM_", "LAPSIM_"))}
    subprocess.run([recorder], check=True, cwd=work, env=dict(env, LS_AIR_FIXTURE="1"))
    card = work / "sdcard/adsb"
    card.mkdir(parents=True)
    for i in range(41):
        (card / f"air_{i:03d}.log").write_text("# air log 1\n")
    (work / "fixture.log").rename(card / "air_099.log")

    def draw(actions, args=()):
        return subprocess.check_output([sim, "adsb", "--no-tabs", *args, "-A", "100", "-d",
                                        "-x", actions, "-o", "view.bmp"], cwd=work, text=True, env=env)

    picker = "+o," + "@down," * 6 + "@enter,~2,@down,@enter,~3"
    play = picker + ",@enter,~60"
    for args in ([], ["-l"], ["--corep4x"]):
        selection = picker
        if "--corep4x" in args:
            # Open the picker from the full aircraft list so all rows fit during replay.
            view = draw("~3", args)
            key = re.search(r"(?m)^ *(\d+) (.*?\| *)LIST *\|", view)
            assert key, view
            selection = f"~3,{len(key[2]) + 1}:{key[1]},~3,{picker}"
        listing = draw(selection, args)
        pages = re.search(r"PLAY AN AIR LOG\s+1/(\d+)", listing)
        assert pages, listing
        page_count = int(pages[1])
        assert page_count > 1, listing
        # The square picker shortens the filenames in its tiles.
        assert re.search(r"air_0(?:99|~)\.log", listing), listing
        last_page = draw(selection + ",@pgdn,~3" * (page_count - 1), args)
        assert re.search(rf"PLAY AN AIR LOG\s+{page_count}/{page_count}\b", last_page), last_page
        assert re.search(r"air_0(?:02|~)\.log", last_page) and "air_001.log" not in last_page, last_page
        start = selection + ",@enter,~60"
        now = draw(start, args)
        assert "REPLAY" in now and "TEST01" in now and "UAL442" not in now, now
        assert "+1 MIN" in now and "LIVE" in now, now
        if "--corep4x" in args:
            assert "3 recorded" in now and "no range" in now and " mi " not in now, now
        live = draw(start + ",+b,~3", args)
        assert "REPLAY" not in live and "TEST01" not in live, live
    full_map = draw(play + ",+m,~65")
    center = re.search(r"MAP\s+([-\d.]+),\s*([-\d.]+)", full_map)
    assert "AIR REPLAY 3" in full_map and center, full_map
    # The UAT position is quantized on the wire.
    assert abs(float(center[1]) - 0.5) < 0.0001 and abs(float(center[2]) - 2.5) < 0.0001, full_map
    end = draw(play + ",+jjj,~5")
    assert "ended" in end and "+1 MIN" not in end, end
    bad = draw(picker + ",@down,@enter,~3")
    assert "no readable frames" in bad and "REPLAY" not in bad and "UAL442" in bad, bad
    print("PASS air log selection, replay, skip, live and unreadable file")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as folder:
        exercise(Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve(), Path(folder))
