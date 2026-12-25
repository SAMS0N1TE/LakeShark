"""Every file named like a test is registered, belongs to one that is, or stands in unlisted.txt with its reason.

    python bench/tests/test_every_test_is_listed.py BUILD_FOLDER
"""
import json
from pathlib import Path
import re
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[2]
FOLDERS = ("bench/tests", "bench/lr2021sdr", "app-sdk", "host", "tools", "node")


def registered(build):
    out = subprocess.run(["ctest", "--test-dir", build, "--show-only=json-v1"], capture_output=True, text=True, check=True).stdout
    tests = json.loads(out)["tests"]
    names = {t["name"] for t in tests}
    args = {Path(str(a).replace("\\", "/")).name for t in tests for a in t.get("command") or []}
    return names, args


def main():
    names, args = registered(sys.argv[1])
    ls = subprocess.run(["git", "ls-files", "--cached", "--others", "--exclude-standard", "--", *FOLDERS],
                        cwd=ROOT, capture_output=True, text=True)
    if ls.returncode:
        print("SKIP: not a git checkout, so there is no list of files")
        return 77
    files = [f for f in ls.stdout.split("\n") if re.search(r"(^|/)(test_[^/]*|[^/]*_test)\.(py|c|cpp|js|mjs|cmake)$", f) and (ROOT / f).exists()]
    unlisted = {}
    for line in (ROOT / "bench/tests/unlisted.txt").read_text(encoding="utf-8").splitlines():
        if line and not line.startswith("#"):
            path, reason = (x.strip() for x in line.split("|", 1))
            unlisted[path] = reason
    cmake = "\n".join((ROOT / "bench" / f).read_text(encoding="utf-8") for f in ("CMakeLists.txt", "private_tests.cmake")
                      if (ROOT / "bench" / f).exists())
    direct = {f for f in files if Path(f).name in args or f.endswith((".c", ".cpp")) and
              (Path(f).stem in names or re.search(r"tests/%s\b" % re.escape(Path(f).name), cmake)
               or re.search(r"\b%s\b" % re.escape(Path(f).stem), cmake))}
    # A listed script may bring its own C file, or left out only for want of something here.
    text = "\n".join((ROOT / f).read_text(encoding="utf-8", errors="replace") for f in direct if not f.endswith((".c", ".cpp")))
    left_out = {f for f in files if re.search(r"/%s\b" % re.escape(Path(f).name), cmake)}
    known = direct | left_out | {f for f in files if Path(f).name in text}
    known |= {f for f in files if f.endswith(".c") and f'"{Path(f).stem}"' in text}
    bad = [f"{f}: in no list; register it in bench/CMakeLists.txt or give the reason in bench/tests/unlisted.txt"
           for f in files if f not in known and f not in unlisted]
    bad += [f"{f}: in unlisted.txt, but it is registered" for f in unlisted if f in direct]
    bad += [f"{f}: in unlisted.txt, but there is no such file" for f in unlisted if not (ROOT / f).exists()]
    print("\n".join(bad) or f"{len(files)} test files: {len(known - set(unlisted))} run, {len(unlisted)} left out with a reason")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
