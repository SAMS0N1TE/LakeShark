import sys
from PIL import Image, ImageDraw, ImageFont
out = sys.argv[1]
W, H = 1600, 1180
S = 2                                   # supersample
im = Image.new("RGB", (W*S, H*S), "#0b0f14")
d = ImageDraw.Draw(im)
F = lambda n, b=False: ImageFont.truetype("C:/Windows/Fonts/consolab.ttf" if b else "C:/Windows/Fonts/consola.ttf", n*S)
f_t, f_h, f_l, f_s = F(34, True), F(25, True), F(22), F(18)
def T(x, y, s, f, c, anchor="la"): d.text((x*S, y*S), s, font=f, fill=c, anchor=anchor)
def R(x0, y0, x1, y1, c, w=2, fill=None): d.rectangle((x0*S, y0*S, x1*S, y1*S), outline=c, width=w*S, fill=fill)
def L(pts, c, w): d.line([(x*S, y*S) for x, y in pts], fill=c, width=w*S, joint="curve")
def dot(x, y, r, c, o=None): d.ellipse(((x-r)*S, (y-r)*S, (x+r)*S, (y+r)*S), fill=c, outline=o, width=2*S if o else 0)

RED, GND, SCL, SDA, KEY, BTN, XC, YC = "#ff4d4d", "#a8b3c2", "#ffd23f", "#4d8dff", "#b388ff", "#ff9f43", "#2ee6a8", "#ff6fb5"
DIM, TXT, WARN, EDGE = "#4a5566", "#e6edf3", "#ff5c5c", "#2c3a4a"

T(60, 30, "TK21 + ADS1115  ->  T-Beam 1W2 header P5  (soldered)", f_t, TXT)
T(60, 66, "jumper-test first, solder after.  pin numbers from LilyGO's T-Beam_1W_V1.1 schematic", f_s, "#7d8b9c")

# ---- P5
py = lambda n: 160 + 44 * (n - 1)
R(50, 130, 400, 800, EDGE, 2, "#111821")
T(60, 122, "", f_h, TXT)
P5 = [(1, "VBUS", "NO", WARN), (2, "VBAT", "NO", WARN), (3, "GND", "", TXT), (4, "IO9  SCL", "OLED bus", TXT),
      (5, "IO8  SDA", "OLED bus", TXT), (6, "IO47", "", TXT), (7, "IO48", "", DIM), (8, "IO45", "NO strap", WARN),
      (9, "IO39", "", DIM), (10, "IO42", "", DIM), (11, "3V3", "", TXT), (12, "GND", "", DIM),
      (13, "IO44 RX", "NO", WARN), (14, "IO43 TX", "NO", WARN), (15, "IO2  ADC", "", TXT)]
used = {3, 4, 5, 6, 11, 15}
T(225, 100, "P5  (2.54 mm, 15 pin)", f_h, TXT, "ma")
for n, name, note, c in P5:
    y = py(n)
    T(66, y, f"{n:>2}", f_l, "#7d8b9c", "lm")
    T(110, y, name, f_l, c if n in used or c == WARN else DIM, "lm")
    if note: T(250, y, note, f_s, WARN if note.startswith("NO") else "#7d8b9c", "lm")
    dot(380, y, 9, "#c9a227" if n in used else "#3a4656", "#0b0f14")

# ---- ADS1115
ay = lambda i: 160 + 44 * i
R(1060, 130, 1540, 606, EDGE, 2, "#0f1a14")
T(1300, 100, "ADS1115  (Lonely Binary)", f_h, TXT, "ma")
ADS = [("VCC", "", TXT), ("GND", "", TXT), ("SCL", "", TXT), ("SDA", "", TXT),
       ("ADDR", "pad open = 0x48 as shipped", DIM), ("ALERT", "-", DIM), ("A0", "stick X", TXT), ("A1", "stick Y", TXT),
       ("A2", "-", DIM), ("A3", "-", DIM)]
for i, (name, note, c) in enumerate(ADS):
    y = ay(i)
    dot(1080, y, 9, "#c9a227" if c == TXT else "#3a4656", "#0b0f14")
    T(1105, y, name, f_l, c, "lm")
    if note: T(1210, y, note, f_s, "#7d8b9c", "lm")
T(1105, 586, "shorting ADDR = 0x49: the node finds either", f_s, "#7d8b9c", "lm")

# ---- TK21
ty = lambda i: 700 + 44 * i
R(1060, 652, 1540, 958, EDGE, 2, "#16111f")
T(1300, 638 - 6, "TK21 joystick  (header KEY Y X BTNS 3V3 GND)", f_s, TXT, "ma")
TK = [("KEY", "stick press"), ("Y", "stick"), ("X", "stick"), ("BTNS", "A B X Y MENU ALT ladder"), ("3V3", ""), ("GND", "")]
for i, (name, note) in enumerate(TK):
    y = ty(i)
    dot(1080, y, 9, "#c9a227", "#0b0f14")
    T(1105, y, name, f_l, TXT, "lm")
    if note: T(1200, y, note, f_s, "#7d8b9c", "lm")

# ---- wires: (color, points); drawn over a dark outline so crossings read
A = {"VCC": ay(0), "GND": ay(1), "SCL": ay(2), "SDA": ay(3), "A0": ay(6), "A1": ay(7)}
K = {"KEY": ty(0), "Y": ty(1), "X": ty(2), "BTNS": ty(3), "3V3": ty(4), "GND": ty(5)}
P0, B0 = 380, 1080
wires = [
    (GND, [(P0, py(3)), (780, py(3))]),
    (GND, [(B0, A["GND"]), (780, A["GND"]), (780, K["GND"]), (B0, K["GND"])]),
    (RED, [(P0, py(11)), (820, py(11))]),
    (RED, [(B0, A["VCC"]), (820, A["VCC"]), (820, K["3V3"]), (B0, K["3V3"])]),
    (SCL, [(P0, py(4)), (860, py(4)), (860, A["SCL"]), (B0, A["SCL"])]),
    (SDA, [(P0, py(5)), (900, py(5)), (900, A["SDA"]), (B0, A["SDA"])]),
    (YC,  [(B0, K["Y"]), (940, K["Y"]), (940, A["A1"]), (B0, A["A1"])]),
    (XC,  [(B0, K["X"]), (980, K["X"]), (980, A["A0"]), (B0, A["A0"])]),
    (KEY, [(P0, py(6)), (580, py(6)), (580, K["KEY"]), (B0, K["KEY"])]),
    (BTN, [(P0, py(15)), (700, py(15)), (700, K["BTNS"]), (B0, K["BTNS"])]),
]
for c, pts in wires:
    L(pts, "#0b0f14", 12)
    L(pts, c, 5)
for x, y, c in [(780, py(3), GND), (820, py(11), RED)]: dot(x, y, 8, c)
for _, pts in wires:
    for x, y in (pts[0], pts[-1]):
        if x in (P0, B0): dot(x, y, 6, "#f5d76e")

# wire tags at the lanes
tags = [(640, py(4), "SCL", SCL), (640, py(5), "SDA", SDA), (580, 540, "KEY", KEY), (700, 805, "BTNS", BTN),
        (780, 470, "GND", GND), (820, 520, "3V3", RED), (940, 600, "Y", YC), (980, 650, "X", XC)]
for x, y, s, c in tags:
    w = len(s) * 11 + 12
    d.rectangle(((x - w/2)*S, (y - 13)*S, (x + w/2)*S, (y + 13)*S), fill="#0b0f14", outline=c, width=2*S)
    T(x, y, s, f_s, c, "mm")

# ---- notes
ny = 990
notes = [(WARN, "Never VBUS or VBAT (P5-1, P5-2): over 3.3 V on IO2 kills it."),
         (TXT, "P5 takes six wires: GND 3, SCL 4, SDA 5, KEY 6, 3V3 11, BTNS 15. The TK21's 3V3 / GND hop from the ADS1115."),
         (TXT, "ADS1115: header off, wires soldered flat (no room for Dupont in the case). Qwiic CN2 is the same bus, for tests."),
         (TXT, "Test on the USB console:  keys 15   (button mV, stick press, stick X/Y mV, 10 times a second)")]
for i, (c, s) in enumerate(notes):
    T(60, ny + 36 * i, ("! " if c == WARN else "- ") + s, f_s, c)

im = im.resize((W, H), Image.LANCZOS)
im.save(out)
print(out, im.size)
