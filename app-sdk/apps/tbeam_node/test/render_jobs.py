"""Render NODE's four live pages through the lssim BLE producer.

Build lssim with `python app-sdk/lsdk.py sim app-sdk/apps/tbeam_node --frames 1`,
then run this script with the lssim executable and an output directory.
The WATCH and SUB-GHZ samples are from the node's bench recordings. PAGERS
and METERS use synthetic data in the formats specified by PROTOCOL.md.
"""

import base64
import os
from pathlib import Path
import re
import subprocess
import sys

from PIL import Image


HELLO = "HI node=tbeam1w2 name=LS-NODE-D8BE fw=0.15.0 radio=ok lr=1.24"
ADVERT = "0201060d094c532d4e4f44452d4438424508ffffff4c53070151"
DEMO_PAGE = "LakeShark bench drill. Bring two spare batteries to the north dock. End of test."


def page(capcode, rate, func, kind, message):
    payload = base64.b64encode(message.encode("ascii")).decode("ascii") if message else "-"
    return f"PG {capcode} {rate} {len(message)} 152600000 {func} 1200 20240229 38000 {kind} {payload}"


PAGES = {
    "watch": ("8", ["ST up=540 job=survey wd=0", "OK wd watch",
                    "WA flock ble 11:b1:bb:3f:0d:ea flock-penguin first=35 last=35 n=1 best=-51",
                    "WA police ble 1e:e3:0a:c5:e9:3e axon first=338 last=338 n=1 best=-54"],
              ("WARDRIVE / CATEGORY ALERTS", "HEARD / MIN", "POLICE  -54 dBm", "FIRST", "LAST", "STOP")),
    "pagers": ("9", ["OK pagers start", page(404056, 2400, 0, "T", ""),
                    page(50192, 512, 0, "N", "81421-5550"), page(1234567, 1200, 3, "A", DEMO_PAGE)],
               ("POCSAG / US PRIORITY CHANNELS", "PAGES / MIN", "Capcode 1234567", "LakeShark bench drill.",
                "81421-5550", "RECEIVED", "STOP")),
    "meters": ("0", ["OK meters start", "EM SCM 12345 72394 46000 -", "EM SCM 12345 72398 112000 218.18",
                     "EM SCM 12345 72405 173000 324.00", "EM SCM 12345 72410 234000 309.76",
                     "EM SCM+ 12345 826091 112001 -", "EM IDM 00123456 1099511627775 113000 -"],
               ("ERT / SCM, SCM+, IDM", "DELTA / SCM 12345", "ID 00123456", "Consumption --", "STOP")),
    "subghz": ("g", ["ST up=92 job=census wd=0 bat=4.05", "SG heard 2 433892606 ook 152433 0 1396 OOK -",
                     "SG heard 54 433961769 ook 4897 0 358 Acu-Tower 4.9C",
                     "XT 1.1 433961769 41769 0 -40 4500 14 13 17 100 fp=54 mod=ook dev=0 baud=4897",
                     "SG saved 54 00000001-Acu-Tower.sub 433961769 Acu-Tower 358",
                     "SG stat armed=0 hot=0 dbm=-9 sending=0 repeat=0/0"],
               ("SUB-GHZ / DECODED CAPTURES", "DECODER HITS / MIN", "433.92 MHz / BURSTS PER MIN",
                "Acu-Tower", "358 edges", "4.9C", "STOP")),
}


def run(exe, out):
    out.mkdir(parents=True, exist_ok=True)
    scenes = [(name, key, events, words, []) for name, (key, events, words) in PAGES.items()]
    sub_options = ["+o", *["@down"] * 7, "@enter"]
    scenes.append(("subghz-options", "g", PAGES["subghz"][1],
                   ("NODE > SUB-GHZ", "CAPTURE FREQ", "433.921", "SAVE CAPTURE", "ARM REPLAY TX", "BACK"),
                   sub_options + ["@right"]))
    scenes.append(("node-options", "g", PAGES["subghz"][1], ("NODE OPTIONS", "SUB-GHZ", "BACK"),
                   sub_options + ["@esc"]))
    dense = ["OK pagers start", *[f"PG {404000 + i} {rate} {i}" for i, rate in
              enumerate((512, 1200, 2400) * 6)]]
    scenes.append(("pagers-paged", "9", dense, ("PAGES / MIN", "Capcode 404002", "/16"),
                   ["@down"] * 16))
    for shape, flags in (("portrait", []), ("landscape", ["-l"])):
        for name, key, events, words, last in scenes:
            # Split lines into ATT-sized chunks to take the same join path as the board.
            script = [f"4:blead=-55,{ADVERT}", "8:key=c", f"30:key={key}"]
            for frame, line in enumerate([HELLO, *events], 40):
                data = ("\n" + line + "\n").encode("ascii")
                script.extend(f"{frame}:blenotify={data[i:i + 20].hex()}" for i in range(0, len(data), 20))
            env = dict(os.environ, LAPSIM="tbeam_node", LAPSIM_HW="wifi,ble,sd,gps",
                       LAPSIM_CONSENT="grant", LAPSIM_SCRIPT=";".join(script))
            stem = out / f"{name}-{shape}"
            bmp = stem.with_suffix(".bmp")
            navigation = ["-x", ",".join(last)] if last else []
            result = subprocess.run([str(exe), "lap", "-A", "40", "-f", "260", "-d", "-o", str(bmp),
                                     *flags, *navigation],
                                    cwd=out, env=env, capture_output=True, text=True, errors="replace", timeout=90)
            stem.with_suffix(".txt").write_text(result.stdout + result.stderr, encoding="utf-8")
            missing = [word for word in words if word not in result.stdout]
            if result.returncode or missing or "simulator contract:" in result.stderr:
                raise SystemExit(f"{stem.name}: missing {missing}. See {stem.with_suffix('.txt')}")
            if name in PAGES:
                # The rendered pair should span the viewport, including in the wide layout.
                edge = 23 if shape == "portrait" else 55
                if not re.search(rf"\+[-=]{{{edge},}}\+\s+\+[-=]{{{edge},}}\+", result.stdout):
                    raise SystemExit(f"{stem.name}: expected two half-width keys")
            with Image.open(bmp) as frame:
                # lssim keeps panel-native pixel order when its logical layout is rotated.
                if shape == "landscape" and frame.height > frame.width:
                    frame.transpose(Image.Transpose.ROTATE_270).save(stem.with_suffix(".png"))
                else:
                    frame.save(stem.with_suffix(".png"))
            bmp.unlink()
            print(stem.with_suffix(".png"))


if __name__ == "__main__":
    run(Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve())
