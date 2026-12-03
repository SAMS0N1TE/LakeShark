#!/usr/bin/env python3
"""The official build key: make it, check it, hand it to the Workers. Standard library only.

The key file is a private build input. It never goes in this repository, and this tool never
prints the key. Default place: ~/.lakeshark/build_key.txt (or LAKESHARK_BUILD_KEY_FILE), the same
file main/ls_official_key.cmake reads at build time.

  python bench/tools/official_key.py new [--kid k1] [--file PATH]
      make a new key file (refuses to overwrite one)
  python bench/tools/official_key.py status [--file PATH]
      key id and a short fingerprint (sha256 of the key, first 12 hex), never the key
  python bench/tools/official_key.py worker-secret [--file PATH ...]
      the BUILD_KEYS JSON on stdout, for a pipe straight into wrangler:
        python bench/tools/official_key.py worker-secret | npx wrangler secret put BUILD_KEYS
      Give --file more than once to keep an older key id valid while a new one rolls out.
"""
import argparse
import hashlib
import json
import os
import re
import secrets
import sys
from pathlib import Path


def default_file():
    env = os.environ.get("LAKESHARK_BUILD_KEY_FILE")
    return Path(env) if env else Path.home() / ".lakeshark" / "build_key.txt"


def read_key(path):
    kid = key = None
    for line in Path(path).read_text(encoding="utf-8").splitlines():
        m = re.fullmatch(r"\s*(kid|key)\s*=\s*([0-9A-Za-z]+)\s*", line)
        if m and m.group(1) == "kid":
            kid = m.group(2)
        elif m:
            key = m.group(2).lower()
    if not kid or not re.fullmatch(r"[a-z0-9]{1,8}", kid) or not key or not re.fullmatch(r"[0-9a-f]{64}", key):
        sys.exit(f"{path}: need kid=<1-8 of a-z0-9> and key=<64 hex>")
    return kid, key


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("cmd", choices=["new", "status", "worker-secret"])
    ap.add_argument("--kid", default="k1")
    ap.add_argument("--file", action="append")
    a = ap.parse_args()
    files = [Path(f) for f in (a.file or [default_file()])]
    if a.cmd == "new":
        if not re.fullmatch(r"[a-z0-9]{1,8}", a.kid):
            sys.exit("--kid: 1-8 of a-z0-9")
        f = files[0]
        if f.exists():
            sys.exit(f"{f} is already there; give a new --file for a new key id")
        f.parent.mkdir(parents=True, exist_ok=True)
        f.write_text(f"kid={a.kid}\nkey={secrets.token_hex(32)}\n", encoding="utf-8")
        try:
            os.chmod(f, 0o600)
        except OSError:
            pass
        print(f"made {f} (key id {a.kid}); keep it out of every repository and back it up privately")
    elif a.cmd == "status":
        for f in files:
            kid, key = read_key(f)
            print(f"{f}: key id {kid}, fingerprint {hashlib.sha256(bytes.fromhex(key)).hexdigest()[:12]}")
    else:
        keys = {}
        for f in files:
            kid, key = read_key(f)
            if kid in keys and keys[kid] != key:
                sys.exit(f"two different keys share the id {kid}")
            keys[kid] = key
        if sys.stdout.isatty():
            sys.exit("refusing to print the keys to a terminal: pipe this into 'npx wrangler secret put BUILD_KEYS'")
        sys.stdout.write(json.dumps(keys))


if __name__ == "__main__":
    main()
