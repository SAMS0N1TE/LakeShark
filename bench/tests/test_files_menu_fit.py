"""FILES: every fixed ACTIONS / OPTIONS row reads whole in the portrait picker.

FILES is a loadable module the host bench does not build, so this reads the
rows from its source. The portrait picker row is 48 cells inside its frame:
a space, the label, at least ' ... ', the detail, a space. Longer details are
cut at a word and lose their end ('Copy where the Flipper app').
"""
from pathlib import Path
import re
import sys

ROW = 48
src = Path(__file__).resolve().parents[2] / "components/apps/tui/screens/ext/scr_files.c"
text = src.read_text(encoding="utf-8")
pat = re.compile(r'menu_add\(\s*\'.\'\s*,\s*LS_PICK_\w+\s*,\s*(?:LS_TEXT\(\w+,\s*)?"([^"]+)"\)?\s*,\s*'
                 r'(?:LS_TEXT\(\w+,\s*)?"([^"]+)"')
rows = pat.findall(text)
assert len(rows) >= 15, rows
bad = [(l, d) for l, d in rows if 1 + len(l) + 5 + len(d) + 1 > ROW]
assert not bad, "rows too long for the portrait picker: %r" % bad
print("PASS %d FILES menu rows fit" % len(rows))
