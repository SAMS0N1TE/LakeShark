"""Runs the registered tests and counts them: passed, failed, skipped.

    python bench/run_ctest.py --test-dir bench/build [-R regex] [--json counts.json] [ctest options]

A skipped test (exit code 77: its recording, tool or simulator is not here) is named with its reason and
never turns the run red. A test that passed while part of it was skipped is named too. A test whose program
is missing, or older than its sources because they no longer compile, is "not built", whatever an old copy
of the program says. Ends with 1 when something failed or was not built.
"""
import argparse
import json
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ET


def reasons(text):
    """The SKIP lines of one test, each once, in order."""
    return list(dict.fromkeys(m.strip() for m in re.findall(r"^\s*SKIP:?\s+(.*)$", text or "", re.M)))


def out_of_date(build):
    """The programs ninja would still link here: their sources changed since, or do not compile."""
    rules, cache = build / "build.ninja", build / "CMakeCache.txt"
    if not rules.exists():
        return set()
    ninja = re.search(r"^CMAKE_MAKE_PROGRAM:\w+=(.+)$", cache.read_text(encoding="utf-8", errors="replace"), re.M)
    # Under another name ninja has no rule to make the rule file, so it does not stop at asking CMake again.
    copy = build / "run_ctest.ninja"
    copy.write_bytes(rules.read_bytes())
    try:
        r = subprocess.run([ninja.group(1).strip(), "-C", str(build), "-f", copy.name, "-n"],
                           capture_output=True, text=True, errors="replace")
    finally:
        copy.unlink()
    if r.returncode:
        raise SystemExit("ninja cannot say what is built:\n" + r.stdout + r.stderr)
    return {Path(p).name for p in re.findall(r"Linking \w+ executable (\S+)", r.stdout)}


def programs(test_dir, old):
    """What each registered test starts, as far as it is in `old`: from its command, or named in its script."""
    if not old:
        return {}
    out = subprocess.run(["ctest", "--test-dir", test_dir, "--show-only=json-v1"], capture_output=True, text=True,
                         errors="replace", check=True).stdout
    uses = {}
    for t in json.loads(out)["tests"]:
        command = [str(a) for a in t.get("command") or []]
        names = {Path(a.replace("\\", "/")).name for a in command}
        env = next((p["value"] for p in t.get("properties", []) if p["name"] == "ENVIRONMENT"), [])
        if any(e.startswith(("LS_BENCH_BUILD=", "LSSIM=")) for e in env):
            for a in command[1:]:
                if a.endswith(".py") and Path(a).is_file():
                    text = Path(a).read_text(encoding="utf-8", errors="replace")
                    names |= {n for n in old if re.search(r"\b%s\b" % re.escape(Path(n).stem), text)}
        if names & old:
            uses[t["name"]] = sorted(names & old)
    return uses


def count(junit, old=None):
    c = {"passed": [], "failed": [], "not_built": {}, "skipped": {}, "partly": {}}
    for t in ET.parse(junit).getroot().iter("testcase"):
        name, why = t.get("name"), reasons(t.findtext("system-out"))
        skip = t.find("skipped")
        if old and name in old:
            c["not_built"][name] = [f"{p} is older than its sources, or missing" for p in old[name]]
        elif "Unable to find executable" in ET.tostring(t, "unicode"):
            c["not_built"][name] = ["its program is not there"]
        elif t.get("status") == "run":
            c["passed"].append(name)
            if why:
                c["partly"][name] = why
        elif skip is not None and "SKIP_RETURN_CODE" in (skip.get("message") or ""):
            c["skipped"][name] = why or ["it gives no reason"]
        else:
            c["failed"].append(name)
    return c


def line(c):
    failed = f"{len(c['failed'])} failed, " if c["failed"] else ""
    failed += f"{len(c['not_built'])} not built, " if c["not_built"] else ""
    partly = f" ({len(c['partly'])} with a part skipped)" if c["partly"] else ""
    return f"{len(c['passed'])} passed{partly}, {failed}{len(c['skipped'])} skipped"


def listing(c):
    out = []
    for title, names in (("skipped", c["skipped"]), ("passed, with a part skipped", c["partly"]), ("not built", c["not_built"])):
        if names:
            out.append(f"{title}:")
            for name in sorted(names):
                out += [f"  {name}: {why}" for why in names[name]]
    if c["failed"]:
        out.append("failed:")
        out += [f"  {name}" for name in sorted(c["failed"])]
    return out


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--test-dir", required=True)
    ap.add_argument("--json", type=Path, help="write the counts here")
    a, rest = ap.parse_known_args(argv)
    old = programs(a.test_dir, out_of_date(Path(a.test_dir)))
    with tempfile.TemporaryDirectory() as tmp:
        junit = Path(tmp) / "tests.xml"
        big = "100000000"
        rc = subprocess.run(["ctest", "--test-dir", a.test_dir, "--output-on-failure", "--no-tests=error",
                             "--test-output-size-passed", big, "--test-output-size-failed", big,
                             "--output-junit", str(junit)] + rest).returncode
        if not junit.exists():
            print("no test was run")
            return rc or 1
        c = count(junit, old)
    if a.json:
        a.json.write_text(json.dumps(c, indent=1), encoding="utf-8")
    print("\n" + "\n".join(listing(c) + [line(c)]), flush=True)
    return 1 if rc or c["failed"] or c["not_built"] else 0


if __name__ == "__main__":
    sys.exit(main())
