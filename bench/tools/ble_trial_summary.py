"""Summarize paired LR and SX printer trial logs. Reads local files only."""
import argparse
import csv
from pathlib import Path
import re
import sys


FIELDS = ("file", "adv_channel", "connect_request", "data_events", "data_packets",
          "discovery_ops", "max_retune_us", "result", "restore", "sx_outcome")
ARM = re.compile(r"^LR lrbleconn: armed printer ch=(37|38|39)$")
DATA = re.compile(r"^LR lrbleconn: data events=(\d+) packets=(\d+) discovery=(\d+) max_retune_us=(\d+) result=(\S+)$")
END = re.compile(r"^LR lrbleconn: printer_adverts=\d+ connect=([01]) result=(\S+) restore=(\S+)$")
SLOT = re.compile(r"\+(READY|WALKING|CLOSED)\+\s+e0:6e:41:00:10:62\b", re.I)


def sessions(path):
    row = None
    for line in path.read_text(encoding="utf-8-sig").splitlines():
        arm = ARM.fullmatch(line)
        if arm:
            if row:
                yield row
            row = dict.fromkeys(FIELDS, "")
            row.update(file=path.name, adv_channel=arm[1], result="unfinished", sx_outcome="unknown")
        elif row:
            if row["result"] == "unfinished":
                data = DATA.fullmatch(line)
                end = END.fullmatch(line)
                if data:
                    row.update(data_events=int(data[1]), data_packets=int(data[2]),
                               discovery_ops=int(data[3]), max_retune_us=int(data[4]))
                elif end:
                    row.update(connect_request=int(end[1]), result=end[2], restore=end[3])
            if line.startswith("SX "):
                slot = SLOT.search(line)
                if slot:
                    state = slot[1].lower()
                    # A deliberate disconnect follows the READY snapshot in the
                    # harness. Preserve the highest confirmed discovery state.
                    if row["sx_outcome"] != "ready" and row["sx_outcome"] != "link lost":
                        row["sx_outcome"] = state
                elif "link lost" in line.lower() and row["sx_outcome"] != "ready":
                    row["sx_outcome"] = "link lost"
    if row:
        yield row


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path, help="directory containing run-*.log files")
    parser.add_argument("--csv", action="store_true", help="write one row per armed session")
    args = parser.parse_args()
    if not args.directory.is_dir():
        parser.error("trial directory does not exist")
    rows = [row for path in sorted(args.directory.glob("run-*.log")) for row in sessions(path)]
    if not rows:
        parser.exit(2, "No armed LR printer sessions found.\n")
    if args.csv:
        writer = csv.DictWriter(sys.stdout, fieldnames=FIELDS, lineterminator="\n")
        writer.writeheader()
        writer.writerows(rows)
        return
    print(f"Armed sessions: {len(rows)}")
    for channel in ("37", "38", "39"):
        closed = [r for r in rows if r["adv_channel"] == channel and r["result"] != "unfinished"]
        print(f"Channel {channel}: {sum(r['connect_request'] for r in closed)}/{len(closed)} "
              "completed windows observed CONNECT_IND")
    followed = [r for r in rows if r["data_events"] != ""]
    print(f"Sessions with a data-window report: {len(followed)}")
    print(f"Decoded discovery operations: {sum(r['discovery_ops'] for r in followed)}")
    print(f"SX reached READY in {sum(r['sx_outcome'] == 'ready' for r in rows)} armed sessions")
    print(f"Unfinished LR windows: {sum(r['result'] == 'unfinished' for r in rows)}")


if __name__ == "__main__":
    main()
