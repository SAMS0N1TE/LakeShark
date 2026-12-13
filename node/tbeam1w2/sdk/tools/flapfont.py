"""Make the CLOCK app's split-flap digits: Bahnschrift Bold Condensed (Windows'
DIN-like face, as flap boards use), rendered at the cell height and cut to
1 bit at half grey, with no lone pixels left. Writes a C header.

    python sdk/tools/flapfont.py OUT.h [height] [preview.png]
"""
import sys
from PIL import Image, ImageDraw, ImageFont

CHARS = "0123456789-"


def render(ch, h, font):
    W = h  # wide enough
    img = Image.new("L", (W * 2, h * 2), 0)
    d = ImageDraw.Draw(img)
    d.text((W // 2, h), ch, font=font, fill=255, anchor="mm")
    px = img.load()
    on = [[px[x, y] >= 128 for x in range(img.width)] for y in range(img.height)]
    return on


def clean(on):
    """drop lone pixels and fill lone holes (4-neighbour)"""
    h, w = len(on), len(on[0])
    for _ in range(2):
        out = [r[:] for r in on]
        for y in range(h):
            for x in range(w):
                n = [on[y + dy][x + dx] for dx, dy in ((1, 0), (-1, 0), (0, 1), (0, -1)) if 0 <= x + dx < w and 0 <= y + dy < h]
                same = sum(1 for v in n if v == on[y][x])
                if same == 0:
                    out[y][x] = not on[y][x]
        on = out
    return on


def main():
    out = sys.argv[1]
    gh = int(sys.argv[2]) if len(sys.argv) > 2 else 30
    font = ImageFont.truetype("C:/Windows/Fonts/bahnschrift.ttf", 10)
    # find the size whose digit '8' is gh pixels tall
    size = gh
    for s in range(gh, gh * 2):
        font = ImageFont.truetype("C:/Windows/Fonts/bahnschrift.ttf", s)
        font.set_variation_by_name("Bold Condensed")
        on = render("8", gh, font)
        ys = [y for y, r in enumerate(on) if any(r)]
        if ys[-1] - ys[0] + 1 >= gh:
            size = s
            break
    font = ImageFont.truetype("C:/Windows/Fonts/bahnschrift.ttf", size)
    font.set_variation_by_name("Bold Condensed")
    ref = render("8", gh, font)
    ys = [y for y, r in enumerate(ref) if any(r)]
    top = ys[0]
    glyphs = {}
    maxw = 0
    for ch in CHARS:
        on = clean(render(ch, gh, font))
        rows = on[top:top + gh]
        xs = [x for r in on for x, v in enumerate(r) if v]
        glyphs[ch] = (rows, min(xs), max(xs))
    x0 = min(g[1] for c, g in glyphs.items() if c.isdigit())
    x1 = max(g[2] for c, g in glyphs.items() if c.isdigit())
    gw = x1 - x0 + 1
    lines = [f"/* made by sdk/tools/flapfont.py: Bahnschrift Bold Condensed, {gw} x {gh}, bit 0 = left */",
             f"#define FLAP_GW {gw}", f"#define FLAP_GH {gh}", f'static const char FLAP_CHARS[] = "{CHARS}";',
             f"static const uint32_t FLAP_GLYPH[{len(CHARS)}][{gh}] = {{"]
    prev = Image.new("1", ((gw + 2) * len(CHARS), gh + 2), 0)
    pp = prev.load()
    for i, ch in enumerate(CHARS):
        rows, a, b = glyphs[ch]
        vals = []
        for y, r in enumerate(rows):
            v = 0
            for x in range(gw):
                if r[x0 + x]:
                    v |= 1 << x
                    pp[i * (gw + 2) + 1 + x, y + 1] = 1
            vals.append(f"0x{v:06x}")
        lines.append("    {" + ", ".join(vals) + "},")
    lines.append("};")
    open(out, "w").write("\n".join(lines) + "\n")
    if len(sys.argv) > 3:
        prev.convert("RGB").resize((prev.width * 6, prev.height * 6), Image.NEAREST).save(sys.argv[3])
    print("wrote", out, gw, "x", gh, "size", size)


main()
