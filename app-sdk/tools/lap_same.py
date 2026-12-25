"""Does a signed .lap hold the program that was tried unsigned?

    lap_same.py FILE.lap...                     the checksum of each file without its signature
    lap_same.py --list SHA256SUMS FILE.lap...   and compare it with the list, by file name; exit 1 if one differs

Signing puts a signature behind the file and changes nothing before it, so the
part in front keeps the checksum the unsigned file had.
"""
import argparse
import hashlib
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import lap  # noqa: E402


def program(path):
    """(checksum of the file without its signature, is it signed)"""
    body, sig = lap.signature_parts(Path(path).read_bytes())
    return hashlib.sha256(body).hexdigest(), sig is not None


def main(argv=None):
    a = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    a.add_argument('--list')
    a.add_argument('files', nargs='+')
    a = a.parse_args(argv)
    want = {}
    if a.list:
        for line in Path(a.list).read_text(encoding='utf-8').splitlines():
            if line.strip():
                digest, name = line.split(None, 1)
                want[name.strip().lstrip('*')] = digest.lower()
    bad = 0
    for f in map(Path, a.files):
        digest, signed = program(f)
        note = 'signed' if signed else 'not signed'
        if a.list:
            same = want.get(f.name) == digest
            bad += not same
            note += ', the same program' if same else ', NOT IN THE LIST' if f.name not in want else ', ANOTHER PROGRAM'
        print('%s  %s  %s' % (digest, f.name, note))
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
