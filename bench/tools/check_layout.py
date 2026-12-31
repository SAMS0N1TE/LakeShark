"""Check a logical (upright) panel image. All rectangles are x,y,width,height.

LSSIM_LAYOUT=1 lssim ... >frame.txt
python check_layout.py frame.bmp --trace frame.txt
For a board use --band y0,y1 for each strip of frame colours (exclusive
bottom), --edge x,y,w,h for a single right-hand key, --live x,y,w,h for
the populated waterfall. Use --grid ox,oy,cw,ch for a different font.
Use --menu-only with a trace to check just the keys over a live app.
--compare-menus BEFORE AFTER compares matching board/app.txt inventories.
"""
from collections import Counter
import argparse
import itertools
import json
import re
import sys
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw


def runs(mask, bridge=0):
    xs = np.flatnonzero(mask)
    if len(xs):
        for part in np.split(xs, np.where(np.diff(xs) > bridge + 1)[0] + 1):
            yield int(part[0]), int(part[-1] + 1)


def bounds(mask):
    y, x = np.where(mask)
    if not x.size:
        return [0]*4
    return [int(x.min()), int(y.min()), int(x.max()-x.min()+1), int(y.max()-y.min()+1)]


def frame_rects(rgb, band, grid):
    """Group ASCII rules by colour across glyph gaps. Include the corner cells."""
    ox, oy, cw, ch = grid
    y0, y1 = band
    strip = rgb[y0:y1]
    bright = strip.max(2) >= 65
    # Anti-aliased edge colours vary. Project the top rule onto the
    # cell grid before grouping, so a plus and a dash share a frame.
    count = (len(strip[0])-2*ox)//cw
    cells = bright[:ch, ox:ox+count*cw].reshape(ch,count,cw)
    for a,b in runs(cells.any(axis=(0,2))):
        if b-a>=3:
            yield [ox+a*cw,y0,(b-a)*cw,y1-y0]


def measure(rgb, key, cw, ch, fault):
    """Measure the face separately from the label cells and slider ends."""
    x, y, w, h = key["box"]
    pad = min(ch, h//4)
    side = cw//2
    if key["kind"] in ("gain", "level"):
        side = min(6*cw, w//4)
    inside = rgb[y+pad:y+h-pad, x+side:x+w-side]
    if not inside.size:
        fault("empty key")
        return [0]*4, 0
    light = inside.max(2)
    # A lit key has dark lettering on a bright field. A flat, tinted
    # field with white lettering must never count as an active key.
    lit = np.median(light) >= 100 and light.max() <= np.median(light)+12
    black = light <= 6
    tint = (light > 6) & (light < 95)
    ink = black if lit else light >= 95
    u, v, a, b = bounds(ink)
    if key["kind"] in ("gain","level"):
        if lit:
            fault(f"solid slider at {x},{y}")
        line = rgb[y+h//2-1,x:x+w].max(1)
        blocks = [(i,j) for i,j in runs(line>=95) if j-i>=3*cw]
        if len(blocks)!=2 or any(abs((j-i)-5*cw)>cw for i,j in blocks):
            fault(f"slider end widths at {x},{y}: {blocks}")
        elif key.get("labels"):
            for lx,ly,lw,lh in key["labels"]:
                if min(lx-x-blocks[0][1], x+blocks[1][0]-lx-lw)<cw//2:
                    fault(f"slider text touches block at {x},{y}")
    if not lit:
        if tint.mean() < .015:
            fault(f"missing tinted ground at {x},{y}")
        regions = key.get("labels")
        if not regions:
            # Board captures have no trace. Sample the line around the
            # ink, staying inside the frame and clear of the end blocks.
            regions = []
            for first, last in runs(ink.any(axis=1), 1):
                cols = np.flatnonzero(ink[first:last].any(axis=0))
                regions.append([x+side+cols[0], y+pad+first, cols[-1]-cols[0]+1, last-first])
        for lx, ly, lw, lh in regions:
            label = rgb[ly:ly+lh, lx:lx+lw].max(2)
            # Enlarged reference captures can interpolate dark cells into
            # the glyph edges. Native board and simulator pixels are exact.
            minimum = .08 if cw >= 20 and ch >= 34 else .35
            if not label.size or (label<=6).mean() < minimum:
                fault(f"missing black text cells at {lx},{ly}")
            elif label.max() < 70:
                fault(f"missing lettering at {lx},{ly}")
    return [x+side+u, y+pad+v, a, b], round(float((~black if lit else tint).mean()), 3)


def check(rgb, keys, grid, live, margin, square, errors, hole):
    width = rgb.shape[1]
    cw, ch = grid[2:]
    def fault(msg):
        errors.append(msg)
    previous = None
    for y, group in itertools.groupby(sorted(keys, key=lambda k:(k["box"][1], k["box"][0])),
                                      lambda k:k["box"][1]):
        row = list(group)
        boxes = [k["box"] for k in row]
        left, right = boxes[0][0], boxes[-1][0]+boxes[-1][2]
        widths = [b[2] for b in boxes]
        gaps = [b[0]-a[0]-a[2] for a,b in zip(boxes, boxes[1:])]
        print(f"y={y} edges={left},{right} centre={(left+right)/2:g}/{width/2:g} widths={widths} gaps={gaps}")
        if row[0]["kind"] == "zoom":
            # Floating map controls are anchored to the plot's right edge.
            if right > width-margin or len(row)>2 or any(g<cw for g in gaps):
                fault("map zoom outside plot or missing gap")
        elif row[0]["kind"] == "edge":
            end = width-margin
            if square and live and y<live[0][1]:
                end = sum(live[0][::2])
            below = {}
            for k in keys:
                if k["box"][1] > y:
                    below[k["box"][1]] = max(below.get(k["box"][1],0), k["box"][0]+k["box"][2])
            if hole and hole[0]>width//2 and (previous and previous[1]==hole[0] or hole[0] in below.values()):
                # A full block inset around the camera also owns its TUNE key.
                end = hole[0]
            elif hole and hole[0]>width//2 and y<hole[1]+hole[3] and y+boxes[0][3]>hole[1]:
                end = hole[0]-cw
                print("  camera limits right edge to",end)
            if right != end:
                fault(f"action ends at {right}, expected {end}")
        else:
            pane=row[0].get("pane", [0,width])
            if left+right != sum(pane):
                fault("row off centre")
            columns = widths
            if any(k["kind"] in ("gain", "level") for k in row):
                # The same tray has four columns in portrait and eight in
                # landscape. Derive the column edges from the whole row,
                # independently of the observed slider widths.
                count = 8 if right-left >= 90*cw else 4
                pitch, spare = divmod(right-left+cw, count)
                if spare:
                    fault("slider pitch is fractional")
                columns = [pitch-cw]*count
                if row[0]["kind"]=="gain":
                    spans = [count-1, 1]
                elif all(k["kind"]=="level" for k in row) and not count%len(row):
                    spans = [count//len(row)]*len(row)
                else:
                    spans = [2 if k["kind"]=="level" else 1 for k in row]
                expected = []
                start = 0
                for n in spans:
                    expected.append(sum(columns[start:start+n])+(n-1)*cw)
                    start += n
                if start!=count or widths!=expected:
                    fault(f"slider widths {widths}, expected {expected}")
            elif row[0]["kind"]=="pager":
                if len(widths)!=4 or widths[0]<48 or widths[:2]!=[widths[0]]*2 or widths[2:]!=[widths[0]*2+cw]*2:
                    fault("voice page halves do not share a column")
                columns = [widths[-1]]*3
            elif row[0]["kind"]=="sheet" and previous and previous[-1] is True:
                cols = previous[3]
                if cols[:len(widths)] != widths:
                    fault("tray columns differ")
            elif len(set(widths)) != 1:
                fault("unequal widths")
            if len(set(b[3] for b in boxes)) != 1:
                fault("unequal heights")
            if row[0]["kind"]=="navigation" and len(row) in (2,4):
                mid=len(row)//2-1
                if gaps[mid]!=widths[0]+2*cw:
                    fault("navigation grip is not one column wide")
                gaps.pop(mid)
            gap = cw+(cw&1) if row[0]["kind"]=="sheet" else cw
            if any(g != gap or g<8 for g in gaps):
                fault("uneven gap")
            # Navigation belongs to the grip, between the application and
            # the sheet. Compare its clearance with both neighbours, not
            # its number of columns with the live application behind it.
            nav = row[0]["kind"]=="navigation"
            if previous and (nav or previous[-1]=="grip"):
                if y-previous[2] < 8:
                    fault("touch targets too close")
            elif previous and prior_pane == pane and previous[-1]==(row[0]["kind"]=="sheet"):
                l,r,bottom,cols,_ = previous
                if y-bottom < 8:
                    fault("touch targets too close")
                # Integer pitches leave fewer than two pixels per
                # column to divide between opposite outside margins.
                rounding=max(len(cols),len(columns))-1
                # A level occupies two slots even in a partial last row.
                half_levels = (row[0]["kind"]=="level" and len(columns)<len(cols)
                               and columns==cols[:len(columns)])
                single_aux = (row[0]["kind"]=="tray" and len(widths)==1
                              and len(cols)==4 and widths[0]==((r-l+cw)//8)-cw)
                short = row[0]["kind"]=="corner" or half_levels or single_aux or (
                    row[0]["kind"] in ("sheet","tray") and len(widths)<len(cols)
                    and widths==cols[:len(widths)])
                if max(abs(l-left),abs(r-right)) > rounding and not (short and left>l and right<r):
                    fault(f"edges differ from {l},{r}")
                if len(cols)==len(columns) and columns!=cols and (l,r)==(left,right):
                    fault("columns differ")
            previous = left,right,y+boxes[0][3],columns,"grip" if nav else row[0]["kind"]=="sheet"
            prior_pane = pane
        for key in row:
            x,y,w,h = key["box"]
            if hole and x<hole[0]+hole[2] and x+w>hole[0] and y<hole[1]+hole[3] and y+h>hole[1]:
                fault(f"camera intersects {key['box']}")
            label, coverage = measure(rgb,key,cw,ch,fault)
            labels = key.get("labels") or [label]
            print(" ",key["box"],"labels",labels,"ground",coverage)
            hit_height = key.get("hit_height",h)
            if hit_height < (48 if square else 44) or w < 44:
                fault("small target")
            if x<0 or y<0 or x+w>width or y+h>len(rgb):
                fault("clipped frame")
            # Optical glyph bounds may differ by a pixel on either side.
            tol = 1 if key.get("labels") else 4
            for u,v,a,b in labels:
                if not a or not b or min(u-x,x+w-u-a)<cw//2 or v<=y or v+b>=y+h:
                    fault("missing label or touches frame")
                if abs(2*u+a-2*x-w)>tol:
                    fault("label off centre horizontally")
            if abs(labels[0][1]+sum(labels[-1][1::2])-2*y-h)>tol:
                fault("label block off centre vertically")
    for x,y,w,h in live:
        roi = rgb[y:y+h,x:x+w]
        if roi.shape[:2] != (h,w) or h<=0 or w<=0:
            fault("invalid live rectangle")
            continue
        for a,b in runs(~roi.any(axis=(0,2))):
            fault(f"black live columns {x+a}..{x+b-1}")


def check_tray(rgb, keys, grid, info, errors, hole):
    x, y, keyw, pitch_y, gap, head, height, cols, rows, page, pages = info
    h, w = rgb.shape[:2]
    square = h == w
    if cols not in ((3, 4) if w <= h else (6, 7, 8)) or rows > (3 if square else 4):
        errors.append("tray grid dimensions")
    if y < 0 or y + height > h or (square and height > h // 2):
        errors.append("tray height")
    if not 0 <= page < pages:
        errors.append("tray page count")
    pitch_x = keyw + gap
    if abs(2*x+cols*pitch_x-gap-w) > 1 or gap < 8:
        errors.append("tray grid margins or gaps")
    occupied = {}
    for key in keys:
        left, top, width, size = key["box"]
        col, rem = divmod(left-x, pitch_x)
        row, inset = divmod(top-y-head, pitch_y)
        span, spare = divmod(width+gap, pitch_x)
        approved_gain = square and key["kind"] == "gain" and page == 0 and row == col == 0 and span == 3
        if rem or inset >= grid[3] or spare or (span not in (1, 2, 3) and not approved_gain) or col < 0 or col+span > cols:
            errors.append(f"key outside tray columns {key['box']}")
        if row < 0 or row >= rows or size < (48 if square else 44):
            errors.append(f"key outside tray rows {key['box']}")
        used = occupied.setdefault(row,set())
        for slot in range(col,col+span):
            if slot in used:
                errors.append(f"overlapping tray keys {key['box']}")
            used.add(slot)
        if key["kind"]=="navigation" and (row or col or span!=1):
            errors.append("BACK must be the first tray key")
        if hole and left<hole[0]+hole[2] and left+width>hole[0] and top<hole[1]+hole[3] and top+size>hole[1]:
            errors.append(f"camera intersects {key['box']}")
        for lx, ly, lw, lh in key.get("labels", []):
            if lx-left < grid[2]//2 or left+width-lx-lw < grid[2]//2 or ly<top or ly+lh>top+size:
                errors.append(f"tray label crosses its frame {key['box']}")
        print(" ",key["box"],"tray",row,col,span)
    for used in occupied.values():
        if used and used != set(range(max(used)+1)):
            errors.append("empty tray column between keys")


def value_forms(label, source, width):
    """Only complete spellings are valid. Do not accept arbitrary prefixes."""
    yield source
    if source.startswith(("[ON]", "[off]")):
        yield "on" if source.startswith("[ON]") else "off"
    if label.startswith("A point every"):
        unit = label.partition(", ")[2] or source.partition(" ")[2]
        if unit in ("seconds", "feet", "metres"):
            yield source.split()[0] + " " + {"seconds":"s", "feet":"ft", "metres":"m"}[unit]
    if len(source) > width and source in SHORT_WORDS:
        yield SHORT_WORDS[source]
    if len(source) > width and re.fullmatch(r"[0-9.]+ MHz", source):
        yield source[:-4]
    band = re.fullmatch(r"(\d+) to (\d+) MHz", source)
    if band:
        limits = "-".join(band.groups())
        yield limits + " MHz" if len(limits) + 4 <= width else limits
    channel = re.fullmatch(r"(\d+-\d+) MHz (?:EARFCN|CH) (\d+-\d+)", source)
    if channel:
        yield channel[1]
        yield channel[2]


# The same explicit vocabulary as the picker, independent of its fitting code.
SHORT_WORDS = dict(re.findall(r'^\s*\{"([^"]+)", "([^"]+)"\},',
                  (Path(__file__).resolve().parents[2] / "components/apps/tui/ls_picker_words.inc")
                  .read_text(encoding="utf8"), re.M))
SHORT_WORDS.update({"DETAILED":"DETAIL", "channels":"list", "VHF land":"VHF LMR", "UHF land":"UHF LMR",
                    "FM bcast":"FM BC", "70 cm ham":"70 cm"})


def check_tray_values(lines, errors):
    """Compare raw values before fitting with the lines passed to the painter.
    With lssim -d, also read the final picker glyphs after the slider ends.
    """
    pending = None
    faces = []
    rows = {}
    count = 0
    for line in lines:
        if line.startswith("layout-frame "):
            ox, oy, cw, ch = numbers(line.split()[1])
            faces.clear()
            rows.clear()
            pending = None
        elif line.startswith("layout-value "):
            size, label, full, shown = line[13:].split("\t", 3)
            width = int(size)
            count += 1
            # A menu arrow or an empty value leaves two rows for the name.
            if full not in ("", ">") and shown.casefold() not in {
                    v.casefold() for v in value_forms(label, full, width)}:
                errors.append(f"tray value {label}: {full!r} became {shown!r} ({width} cells)")
            if len(shown) > width:
                errors.append(f"tray value exceeds {width} cells: {shown!r}")
            pending = label, shown
        elif line.startswith("layout-key ") and pending:
            key = json.loads(line[11:])
            if key["kind"] == "sheet":
                faces.append((*pending, key["labels"]))
            pending = None
        elif (match := re.fullmatch(r" *(\d+) (.*)", line)):
            rows[int(match[1])] = match[2]
    for name, text, boxes in faces:
        shown = ""
        if len(boxes) == 2:
            x, y, w, _ = boxes[1]
            if rows:
                col = (x - ox) // cw
                shown = rows.get((y - oy) // ch, "")[col:col + w // cw]
            elif w == len(text) * cw:
                shown = text
        if text != shown:
            errors.append(f"tray glyphs {name}: {text!r} became {shown!r}")
    return count


def check_menu(lines, grid, height, keys, errors):
    """Check the last displayed menu. Count touch targets after occlusion."""
    menu = None
    hits = []
    deepest = 0
    child = False
    trimmed = []
    for line in lines:
        if line.startswith("layout-frame "):
            menu = None
            hits.clear()
            deepest = 0
            child = False
            trimmed.clear()
        elif line.startswith("layout-trim "):
            trimmed.append(numbers(line.split()[1]))
        elif line.startswith("layout-route "):
            child |= line.split()[1] in ("group", "choice", "menu", "level")
        elif line.startswith("layout-option "):
            deepest = max(deepest, int(line.split()[1]))
        elif line.startswith("layout-menu "):
            _, kind, *fields = line.split()
            menu = kind, *map(int, fields)
        elif line.startswith("layout-hit "):
            hits.append(int(line.split()[1]))
    if menu:
        kind, total, visible, pages, taps, top, page, start = menu
        taps = max(taps + int(child), deepest)
        # A third row of keys on the square glass puts the fringe one line higher.
        if grid[1]+top*grid[3] < height//2-grid[3]:
            errors.append("menu covers upper half")
        edge = grid[1]+top*grid[3]
        for key in keys:
            if key["kind"] == "sheet":
                continue
            _, y, _, h = key["box"]
            if y < edge < y+h and not any(start <= y and end == edge for start, end in trimmed):
                errors.append("menu cuts through page key")
        if visible != sum(k["kind"]=="sheet" for k in keys) or len(hits)!=visible:
            errors.append("menu face / hit count mismatch")
        if kind!="level" and len(set(hits))!=visible:
            errors.append("duplicate menu target")
        if not (0<=page<pages and 0<=start<=total-visible):
            errors.append("invalid menu window")
    else:
        # Older lssim dumps only carry the range on the title rule.
        ranges = re.findall(r"(?m)^ *\d+ [^\n]*?[=-]{2,} (\d+)-(\d+) of (\d+) [=-]", "\n".join(lines))
        if not ranges:
            return None
        first, last, total = map(int, ranges[-1])
        kind, visible, taps = "legacy", last-first+1, 1
        pages = (total+visible-1)//visible
        top = None
    print(f"menu {kind} {visible}/{total} visible, {pages} pages, {taps} taps")
    minimum = 6 if kind=="rows" else 8
    capacity = minimum if menu and kind!="level" else visible
    if menu and kind in ("keys","groups"):
        if start != page*capacity or pages != (total+capacity-1)//capacity:
            errors.append("overlapping or skipped menu page")
    if visible < min(minimum,total-start if menu else total):
        errors.append(f"only {visible} menu entries visible")
    if pages>3 or pages*capacity<total:
        errors.append(f"{pages} pages for {total} menu entries")
    # OPTIONS, a list in it, a list in that, the choice.
    if taps>4:
        errors.append(f"menu takes {taps} taps")
    return grid[1]+top*grid[3] if top is not None else None


def compare_menus(before, after):
    """Match whole option trees, including repeated names and radio variants.
    A raw picker instead reports its original labels in callback order.
    Each directory is a set of board/app.txt simulator traces.
    """
    def inventory(folder):
        result = {}
        for path in folder.glob("*/*.txt"):
            text = path.read_text(encoding="utf-8",errors="replace").rsplit("layout-frame ",1)[-1]
            options = re.findall(r"(?m)^layout-option [^\t]*\t(.*)$",text)
            entries = re.findall(r"(?m)^layout-entry \d+\t[^\t]*\t([^\t]*)\t",text)
            if options or entries:
                result[path.relative_to(folder)] = Counter(options or entries)
        return result

    old, new = inventory(before), inventory(after)
    failed = not old
    for key in sorted(old.keys() | new.keys()):
        left, right = old.get(key,Counter()), new.get(key,Counter())
        if left != right:
            failed = True
            print("FAIL", key, "lost", dict(left-right), "added", dict(right-left))
    print(len(old), "menus,", sum(sum(c.values()) for c in old.values()), "entries")
    return failed


def numbers(arg):
    return list(map(int,arg.split(",")))


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("image",type=Path,nargs="?")
    p.add_argument("--compare-menus",nargs=2,type=Path,metavar=("BEFORE","AFTER"))
    p.add_argument("--trace",type=Path)
    p.add_argument("--menu-only",action="store_true",help="isolate the picker from controls of the app underneath")
    p.add_argument("--rotate",action="store_true",help="read the native sideways frame")
    p.add_argument("--band",type=numbers,action="append",default=[])
    p.add_argument("--gain-row",type=numbers,action="append",default=[],
                   help="y0,y1 for a three-column slider and AUTO")
    p.add_argument("--edge",type=numbers,action="append",default=[])
    p.add_argument("--live",type=numbers,action="append",default=[])
    p.add_argument("--grid",type=numbers,default=[24,38,10,17])
    p.add_argument("--guide",type=Path)
    a = p.parse_args()
    if a.compare_menus:
        return compare_menus(*a.compare_menus)
    if not a.image:
        p.error("supply an image or --compare-menus")
    im = Image.open(a.image).convert("RGB")
    if a.rotate:
        im = im.transpose(Image.Transpose.ROTATE_270)
    rgb = np.asarray(im)
    keys,errors = [],[]
    hole = None
    if a.trace:
        lines = a.trace.read_text(errors="replace").splitlines()
        check_tray_values(lines, errors)
        pane = None
        tray_grid = None
        tray_keys = []
        for line in lines:
            if line.startswith("layout-frame "):
                pane = None
                keys.clear()
                a.live.clear()
                a.grid = numbers(line.split()[1])
                hole = None
                tray_grid = None
                tray_keys.clear()
            elif line.startswith("layout-hole "):
                hole = numbers(line.split()[1])
            elif line.startswith("layout-live "):
                a.live.append(numbers(line.split()[1]))
            elif line.startswith("layout-erase "):
                y,h = numbers(line.split()[1])
                keys = [k for k in keys if k["box"][1]<y or k["box"][1]+k["box"][3]>y+h]
            elif line.startswith("layout-pane "):
                pane = numbers(line.split()[1])
            elif line.startswith("layout-tray "):
                tray_grid = numbers(line.split()[1])
                tray_keys.clear()
            elif line.startswith("layout-key "):
                key=json.loads(line[11:])
                if key["kind"]=="setting" and pane:
                    key["pane"]=pane
                keys.append(key)
                if tray_grid and key["kind"] in ("sheet","navigation","tray","gain","level"):
                    tray_keys.append(key)
        if tray_grid:
            check_tray(rgb,tray_keys,a.grid,tray_grid,errors,hole)
            tray_y=tray_grid[1]
            keys=[key for key in keys if not a.menu_only and
                  key["box"][1]+key["box"][3]<=tray_y]
            a.live=[[x,y,w,min(h,tray_y-y)] for x,y,w,h in a.live if y<tray_y and not a.menu_only]
        for line in lines:
            if line.startswith("layout-overflow "):
                errors.append("caption exceeds key width "+line[16:])
        top = check_menu(lines,a.grid,im.height,keys,errors) if not tray_grid else None
        if top is not None:
            keys=[k for k in keys if k["kind"] in ("sheet","navigation") or sum(k["box"][1::2])<=top]
            a.live=[[x,y,w,min(h,top-y)] for x,y,w,h in a.live if y<top]
        if a.menu_only and not tray_grid:
            if top is None:
                errors.append("no menu trace")
            keys=[k for k in keys if k["kind"]=="sheet"]
            a.live.clear()
        panel = [k["box"][1] for k in keys if k["kind"] in ("level","gain","tray")]
        if panel and top is None:
            edge=min(panel)-4-a.grid[3]
            trims=[numbers(l.split()[1]) for l in lines if l.startswith("layout-trim ")]
            for k in keys:
                _,y,_,h=k["box"]
                if y<edge<y+h and not any(lo<=y and hi==edge for lo,hi in trims):
                    errors.append("tray cuts through page key")
        tray=[k["box"][1] for k in keys if k["kind"] in ("level","gain","tray","pager")]
        if tray and top is None:
            keys=[k for k in keys if k["box"][1]+k["box"][3]<=min(tray)-4 or k["kind"] in ("level","gain","tray","pager")]
        if not keys and not a.live and not tray_grid:
            errors.append("empty simulator trace")
        sheet=[k["box"][1] for k in keys if k["kind"]=="sheet"]
        if sheet:
            keys=[k for k in keys if k["box"][1]<min(sheet) or k["kind"]=="sheet"]
    for band in a.band+a.gain_row:
        found = list(frame_rects(rgb,band,a.grid))
        if not found:
            errors.append(f"missing frames at {band}")
        kind = "corner" if im.height-band[1] <= 2*a.grid[3] else "row"
        if band in a.gain_row:
            if len(found)!=2:
                errors.append(f"missing slider or AUTO at {band}")
            kind = "gain"
        keys.extend(dict(kind="tray" if i and kind=="gain" else kind,box=b) for i,b in enumerate(found))
    for box in a.edge:
        x,y,w,h = box
        # Outer line of a continuous frame.
        u,v,r,s = bounds(rgb[y:y+h,x:x+w].max(2)>110)
        keys.append(dict(kind="edge",box=[x+u,y+v,r,s]))
    if not keys and not a.live and not (a.trace and tray_grid):
        p.error("supply --trace, --band, --edge or --live")
    print(a.image,a.grid)
    check(rgb,keys,a.grid,a.live,a.grid[0],im.width==480,errors,hole)
    if a.guide:
        draw = ImageDraw.Draw(im)
        for x in (a.grid[0],im.width//2,im.width-a.grid[0]):
            draw.line((x,0,x,im.height),fill="magenta")
        im.save(a.guide)
    for error in errors:
        print("  FAIL", error)
    print(len(errors),"findings")
    return bool(errors)


if __name__ == "__main__":
    sys.exit(main())
