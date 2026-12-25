"""Drawings held as rows of text in the sources: rows of unequal width, corners that do not
stand over their walls, and walls that slide a column.

    python bench/tools/art_check.py             new crooked drawings, exit 1 when there are any
    python bench/tools/art_check.py --list      every drawing the check would name, known ones too
    python bench/tools/art_check.py --know      the ones found now go on the list of the known, after you looked at them

A drawing is three or more strings in one initialiser, mostly of line characters. Many are meant to be uneven: an open
roof, a ragged edge. Those stand in art_known.txt with a checksum of their rows, so a changed one is asked about again.
What a loop draws cannot be seen here: look at the page.
"""
import hashlib, re, sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
KNOWN = Path(__file__).with_name("art_known.txt")
LINES = set("|/\\_-=+.'()[]<>^:~#`")
TOKEN = re.compile(r'"((?:[^"\\\n]|\\.)*)"|/\*.*?\*/|//[^\n]*|\'(?:[^\'\\\n]|\\.)+\'|[^\s"\'/,]+|\S', re.S)
ESCAPE = re.compile(r"\\(x[0-9a-fA-F]+|[0-7]{1,3}|.)")


def plain(s):
    def one(m):
        e = m.group(1)
        if e[0] == "x": return chr(int(e[1:], 16) & 0xFF)
        if e[0] in "01234567": return chr(int(e, 8) & 0xFF)
        return {"n": "\n", "t": "\t", "r": "\r"}.get(e, e)
    return ESCAPE.sub(one, s)


def runs(text):
    """(line, rows) of every initialiser part made of strings with commas between them and nothing else."""
    rows, at, comma = [], 0, True
    for m in TOKEN.finditer(text):
        t = m.group(0)
        if m.group(1) is not None:
            if comma or not rows:
                if not rows: at = m.start()
                rows.append(plain(m.group(1)))
            else: rows[-1] += plain(m.group(1))         # "a" "b" is one string
            comma = False
        elif t == ",": comma = True
        elif not (t.startswith(("/*", "//"))):
            if len(rows) >= 3: yield text.count("\n", 0, at) + 1, rows
            rows, comma = [], True
    if len(rows) >= 3: yield text.count("\n", 0, at) + 1, rows


def is_drawing(rows):
    s = "".join(rows)
    ink = s.replace(" ", "")
    return bool(ink) and "\n" not in s and max(map(len, rows)) <= 80 and max(map(len, rows)) >= 5 and sum(c in LINES for c in ink) >= 0.45 * len(ink)


def faults(rows):
    while rows and not rows[-1].strip(): rows = rows[:-1]       # a closing "" ends the list, it is no row
    out, w = [], [len(r) for r in rows]
    if len(set(w)) > 1: out.append("widths " + " ".join(map(str, w)))
    n = max(w) + 1
    g = [" " + r.ljust(n) for r in rows]
    for y, r in enumerate(g):
        for x in range(1, n):
            c, left, right = r[x], r[x - 1] in "-=", r[x + 1] in "-="
            under, over = g[y + 1][x] if y + 1 < len(g) else None, g[y - 1][x] if y else None
            what = None
            # a round shape goes on beside its corner: / or ( to the left of it, \ or ) to the right
            if c != "+" and (left or right):
                beside = under if c == "." else over
                row = None if beside is None else g[y + 1] if c == "." else g[y - 1]
                if row and ((right and r[x - 1] == " " and set(row[max(0, x - 2):x]) & set("/\\(")) or (left and r[x + 1] == " " and set(row[x + 1:x + 3]) & set("/\\)"))) and beside == " ": continue
            if c in ".+" and right and r[x - 1] == " " and under and under not in "|+/\\(`'.:[!I": what = "upper left"
            elif c in ".+" and left and r[x + 1] == " " and under and under not in "|+/\\)`'.:]!I": what = "upper right"
            elif c in "'`+" and right and r[x - 1] == " " and over and over not in "|+/\\(.:[!I'": what = "lower left"
            elif c in "'+" and left and r[x + 1] == " " and over and over not in "|+/\\).:]!I'": what = "lower right"
            if what: out.append(f"{what} corner, row {y + 1} column {x}")
            # a wall that goes on one column beside itself, with nothing in between
            if c == "|" and under == " ":
                for d in (-1, 1):
                    if x + d >= 1 and g[y + 1][x + d] == "|" and r[x + d] == " " and not (y and g[y - 1][x + d] == "|"): out.append(f"wall slides, row {y + 2} column {x + d}")
    return out


def key(rows): return hashlib.sha256("\n".join(rows).encode()).hexdigest()[:12]


def sources():
    for top in ("components", "main", "app-sdk", "bench/shims"):
        for p in sorted((ROOT / top).rglob("*")):
            if p.suffix in (".c", ".h", ".cpp", ".inc") and not {"managed_components", "web", "node_modules", "build"} & set(p.parts): yield p


def look(files):
    seen, bad = 0, []
    for p in files:
        for line, rows in runs(p.read_text(encoding="utf-8", errors="replace")):
            if not is_drawing(rows): continue
            seen += 1
            f = faults(rows)
            if f: bad.append((p.relative_to(ROOT).as_posix() if ROOT in p.parents else p.name, line, rows, f))
    return seen, bad


# STORE's shop as it was on a photo of the owner's: door and wall stand one column further right in two rows.
CROOKED = [" .-^-.-^-.-^-.-^-.-^-. ", "(_)(_)(_)(_)(_)(_)(_)(_)", " |  .-------.  .---. | ", " |  |[]{}[]<>|  |   | | ", " |  |<>[]{}[]|  | o | | ", " |  '-------'  |   | | "]
STRAIGHT = [" .--------. ", " | (O) ===| ", " '--------' "]


def main(args):
    assert faults(CROOKED) and not faults(STRAIGHT) and list(runs('x = {"a", /* " */ "b" "c",\n "d"};')) == [(1, ["a", "bc", "d"])]
    known = {l.split()[0]: l for l in KNOWN.read_text(encoding="utf-8").splitlines() if l and l[0] != "#"} if KNOWN.exists() else {}
    seen, bad = look([Path(a) for a in args if a[0] != "-"] or sources())
    new = [b for b in bad if key(b[2]) not in known]
    if "--know" in args:
        head = "# Drawings art_check.py would name that are right as they are: checksum of the rows, where it was.\n"
        KNOWN.write_text(head + "".join(sorted({f"{key(r)}  {f}\n" for f, _, r, _ in bad}, key=lambda l: l[14:])), encoding="utf-8", newline="\n")
        print(f"{len(bad)} known now"); return 0
    for f, line, rows, why in bad if "--list" in args else new:
        print(f"\n{f}:{line}  {'; '.join(why[:4])}")
        for r in rows: print("   [" + r + "]")
    print(f"\n{seen} drawings, {len(bad) - len(new)} known to be right, {len(new)} new and crooked")
    return 1 if new else 0


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    sys.exit(main(sys.argv[1:]))
