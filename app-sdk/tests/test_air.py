"""Recordings on the simulator's receiver: what a file is (airfile.py), what an
app then hears (bench/shims/ls_lap_air.c, called straight), and a test on one."""
import array
import cmath
import ctypes
import json
import math
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

SDK = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(SDK))
import airfile  # noqa: E402
import lsdk  # noqa: E402
import simtest  # noqa: E402

RATE, CENTER = 250000, 100_000_000


def tones(path, *which, seconds=0.4):
    """cs16 of (offset Hz, amplitude), whole turns in it so the end meets the start."""
    n = int(RATE * seconds)
    out = array.array("h")
    turns = [(2j * math.pi * hz / RATE, a) for hz, a in which]
    for i in range(n):
        v = sum(a * cmath.exp(w * i) for w, a in turns)
        out.extend((round(v.real), round(v.imag)))
    path.write_bytes(out.tobytes())


def level(iq, hz, rate):
    """The strength of one frequency in what was heard, dB against full scale."""
    n = len(iq) // 2
    w = [0.42 - 0.5 * math.cos(2 * math.pi * i / n) + 0.08 * math.cos(4 * math.pi * i / n) for i in range(n)]
    s = sum(complex(iq[2 * i], iq[2 * i + 1]) * w[i] * cmath.exp(-2j * math.pi * hz * i / rate) for i in range(n))
    return 20 * math.log10(abs(s) / sum(w) / 32768 + 1e-12)


class Files(unittest.TestCase):
    def setUp(self):
        self.app = Path(tempfile.mkdtemp(prefix="air-"))
        self.addCleanup(shutil.rmtree, self.app, ignore_errors=True)
        (self.app / "air").mkdir()

    def test_names_as_the_programs_write_them(self):
        for name, want in {"g001_433.92M_250k": (433920000, 250000), "gqrx_20200101_101500_162550000_2400000_fc": (162550000, 2400000),
                           "SDRSharp_20200101_101500Z_433920000Hz_IQ": (433920000, None), "HDSDR_20200101_101500Z_7100kHz_RF": (7100000, None),
                           "vhf_155000kHz_8Msps": (155000000, 8000000), "roof": (None, None)}.items():
            self.assertEqual(airfile.from_name(name), want, name)

    def test_a_wav_says_its_rate_and_centre(self):
        aux = bytes(32) + struct.pack("<I", 7_100_000) + bytes(28)
        chunks = b"fmt " + struct.pack("<IHHIIHH", 16, 1, 2, 192000, 768000, 4, 16) + b"auxi" + struct.pack("<I", len(aux)) + aux + b"data" + struct.pack("<I", 4000) + bytes(4000)
        (self.app / "air/a.wav").write_bytes(b"RIFF" + struct.pack("<I", 4 + len(chunks)) + b"WAVE" + chunks)
        a = airfile.about(self.app, "a.wav")
        self.assertEqual((a["format"], a["rate"], a["center"], a["pairs"]), ("s16", 192000, 7100000, 1000))
        mono = b"fmt " + struct.pack("<IHHIIHH", 16, 1, 1, 48000, 96000, 2, 16) + b"data" + struct.pack("<I", 4) + bytes(4)
        (self.app / "air/b.wav").write_bytes(b"RIFF" + struct.pack("<I", 4 + len(mono)) + b"WAVE" + mono)
        self.assertIn("sound, not I/Q", next(f for f in airfile.every(self.app) if f["name"] == "b.wav")["error"])

    def test_sigmf_and_portapack_say_theirs_beside_them(self):
        (self.app / "air/x.sigmf-data").write_bytes(bytes(800))
        (self.app / "air/x.sigmf-meta").write_text(json.dumps({"global": {"core:datatype": "ci16_le", "core:sample_rate": 1e6}, "captures": [{"core:frequency": 915e6}]}))
        (self.app / "air/BBD_0001.C16").write_bytes(bytes(800))
        (self.app / "air/BBD_0001.TXT").write_text("sample_rate=500000\ncenter_frequency=315000000\n")
        got = {a["name"]: (a["format"], a["rate"], a["center"]) for a in airfile.every(self.app)}
        self.assertEqual(got, {"x.sigmf-data": ("s16", 1000000, 915000000), "BBD_0001.C16": ("s16", 500000, 315000000)})

    def test_what_somebody_says_is_kept_and_a_rate_is_needed(self):
        (self.app / "air/roof.cu8").write_bytes(bytes(1000))
        airfile.write(self.app, {"on": "roof.cu8", "follow": False, "files": {}})
        with self.assertRaisesRegex(airfile.AirError, "how many samples a second"):
            airfile.spec(self.app)
        airfile.write(self.app, {"on": "roof.cu8", "follow": False, "files": {"roof.cu8": {"rate": 240000, "center": 155000000}}})
        self.assertTrue(airfile.spec(self.app).startswith("u8,240000,155000000,0,500,"))
        self.assertTrue(airfile.spec(self.app, "roof.cu8").endswith("roof.cu8"))
        with self.assertRaises(airfile.AirError):
            airfile.about(self.app, "../air/roof.cu8")


class Heard(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = Path(tempfile.mkdtemp(prefix="airc-"))
        dll = cls.tmp / ("air.dll" if os.name == "nt" else "air.so")
        gcc = shutil.which("gcc", path=lsdk.host_env()["PATH"])
        if not gcc:
            raise unittest.SkipTest("no gcc for the PC")
        subprocess.run([gcc, "-O2", "-shared", "-static", "-D_USE_MATH_DEFINES", "-o", str(dll), str(SDK.parent / "bench/shims/ls_lap_air.c"), "-lm"],
                       check=True, env=lsdk.host_env())
        cls.c = ctypes.CDLL(str(dll))
        cls.c.ls_lap_air_open.restype = ctypes.c_bool
        cls.c.ls_lap_air_fill.argtypes = [ctypes.c_void_p, ctypes.c_uint64, ctypes.c_uint32, ctypes.c_uint32]
        cls.c.ls_lap_air_seek.argtypes = [ctypes.c_double]
        cls.file = cls.tmp / "two tones, one path.cs16"
        tones(cls.file, (30000, 8000), (-90000, 8000))

    @classmethod
    def tearDownClass(cls):
        cls.c.ls_lap_air_open(b"")

    def open(self, center=CENTER, kind="s16"):
        self.assertTrue(self.c.ls_lap_air_open(("%s,%d,%d,0,0,%s" % (kind, RATE, center, self.file)).encode()))

    def hear(self, center, rate, frames=3):
        out, n = array.array("h"), rate // 25
        self.again = []
        for _ in range(frames):
            buf = (ctypes.c_int16 * (2 * n))()
            self.again.append(self.c.ls_lap_air_fill(buf, center, rate, n))
            out.extend(buf)
        return out

    def test_a_signal_is_where_it_was_at_any_rate(self):
        full = 20 * math.log10(8000 / 32768)
        for center, rate in ((CENTER, 250000), (CENTER + 25000, 48000), (CENTER + 30000, 96000), (CENTER, 1000000)):
            self.open()
            iq = self.hear(center, rate)
            self.assertAlmostEqual(level(iq, CENTER + 30000 - center, rate), full, delta=0.3, msg="%d at %d" % (center, rate))

    def test_what_is_beside_the_piece_an_app_hears_stays_out(self):
        self.open()
        iq = self.hear(CENTER + 25000, 48000)                    # the other tone is 115 kHz off: folded it would stand at -19 kHz
        self.assertLess(max(level(iq, hz, 48000) for hz in (-19000, 19000, 0)), -65)

    def test_tuned_away_it_is_quiet_and_follow_brings_it_along(self):
        self.open()
        self.assertLess(max(abs(v) for v in self.hear(CENTER + 5_000_000, 250000)), 10)
        self.open(center=0)
        self.assertGreater(level(self.hear(433_920_000, 250000), 30000, 250000), -14)

    def test_frames_join_and_the_end_meets_the_start(self):
        self.open()
        iq = self.hear(CENTER + 30000, 50000, frames=25)         # one second of 0.4: around twice
        self.assertEqual(sum(self.again), 2)
        v = [complex(iq[i], iq[i + 1]) for i in range(0, len(iq), 2)]
        self.assertLess(max(abs(b - a) for a, b in zip(v, v[1:])), 60)            # a steady tone at zero never jumps

    def test_the_same_every_time(self):
        self.open()
        one = self.hear(CENTER + 10000, 48000)
        self.open()
        self.assertEqual(one, self.hear(CENTER + 10000, 48000))
        self.assertFalse(self.c.ls_lap_air_open(b"s16,250000,0,0,0,no such file.cs16"))
        self.assertEqual(self.c.ls_lap_air_fill(None, CENTER, 48000, 10), -1)

    def test_forty_milliseconds_a_frame(self):
        self.open()
        ask = lambda: self.c.ls_lap_air_fill(None, CENTER, 48000, 0)      # noqa: E731
        self.assertEqual(ask(), -2)
        self.c.ls_lap_air_frame()
        self.assertEqual((ask(), ask()), (0, -2))


APP = r"""
#include "lakeshark_app.h"
#include "lakeshark_ui.h"
#include <stdio.h>
LAP_ICON_PX("....................", "....................", "....................", "....................", "....................", "....................",
            "....................", "....................", "....................", "....................", "....................", "....................",
            "....................", "....................", "....................", "....................", "....................", "....................");
static int h; static float db[64]; static uint32_t seq; static char line[60] = "nothing yet";
static void enter(void) { h = 0; }
static void draw(void)
{
    if (h <= 0 && lap_frame() > 2) { lap_rx_config_t c = { 100024000, 48000, LAP_GAIN_AUTO, 0 }; h = lap_rx_open(0, &c); }
    if (h > 0 && lap_rx_spectrum(h, db, 64, &seq) == 64) {
        int top = 0;
        for (int i = 1; i < 64; i++) if (db[i] > db[top]) top = i;
        snprintf(line, sizeof(line), "PEAK %d kHz%s", (top - 32) * 750 / 1000, db[top] > -60 ? "" : " WEAK");
    }
    lap_clear(LAP_UI_TEXT);
    lap_put_str(1, 1, line, LAP_UI_TEXT);
}
LAP_APP(.id = "hears", .name = "HEARS", .sub = "a tone", .version = "0.1", .author = "test", .color = LAP_CYAN, .flags = LAP_CAP_RADIO_RX, .enter = enter, .draw = draw);
"""

PAGER = APP.split("static int h;")[0] + r"""
static int h, on; static char line[180] = "nothing yet";
static void enter(void) { h = on = 0; }
static void draw(void)
{
    if (h <= 0 && lap_frame() > 2) { lap_rx_config_t c = { 152240000, 256000, LAP_GAIN_AUTO, 0 }; h = lap_rx_open(0, &c); }
    if (h > 0 && !on && lap_rx_state(h) == LAP_RX_RUNNING) {
        lap_decoder_config_t d = { sizeof(d), 1, LAP_DEC_POCSAG, 0 };
        on = lap_rx_decoder_attach(h, &d);
    }
    lap_event_header_t e; lap_page_event_t p;
    if (on > 0 && lap_rx_decoder_next(on, &e, sizeof(e), &p, sizeof(p)) == 1) snprintf(line, sizeof(line), "%u %u %s", (unsigned)p.address, p.baud, p.text);
    lap_clear(LAP_UI_TEXT);
    lap_put_str(1, 1, line, LAP_UI_TEXT);
}
""" + APP[APP.index("LAP_APP("):]


def page(path, text, ric, rate=500000, offset=80000, baud=1200):
    """A pager's transmission as cs16: preamble, sync, one address and its letters."""
    def word(v21):
        r = v21 << 10
        for b in range(30, 9, -1):
            if r >> b & 1:
                r ^= 0x769 << (b - 10)
        w = (v21 << 10 | r) << 1
        return w | (bin(w).count("1") & 1)
    bits = "".join("{:07b}".format(ord(c))[::-1] for c in text + "\x04")
    bits += "0" * (-len(bits) % 20)
    words = [0x7A89C197] * (2 * (ric & 7)) + [word((ric >> 3) << 2 | 3)] + [word(1 << 20 | int(bits[i:i + 20], 2)) for i in range(0, len(bits), 20)]
    words += [0x7A89C197] * (-len(words) % 16)
    air = "10" * 288
    for i in range(0, len(words), 16):
        air += "".join("{:032b}".format(w) for w in [0x7CD215D8] + words[i:i + 16])
    out, ph = array.array("h", bytes(4 * rate // 10)), 0.0
    for i in range(len(air) * rate // baud):
        ph += 2 * math.pi * (offset + (-4500 if air[i * baud // rate] == "1" else 4500)) / rate
        out.extend((round(9000 * math.cos(ph)), round(9000 * math.sin(ph))))
    out.extend(array.array("h", bytes(4 * rate // 5)))
    path.write_bytes(out.tobytes())


@unittest.skipUnless(lsdk.sim_is_dll(), "the Windows simulator")
class InTheSimulator(unittest.TestCase):
    def test_a_kept_test_plays_on_its_recording(self):
        tmp = Path(tempfile.mkdtemp(prefix="airapp-"))
        self.addCleanup(shutil.rmtree, tmp, ignore_errors=True)
        app = Path(lsdk.new_app("hears", "blank", tmp / "hears") or tmp / "hears")
        (app / "main.c").write_text(APP, encoding="utf-8")
        res = lsdk.sim_build(app, quick=True)
        self.assertTrue(res.ok, res.output)
        (app / "air").mkdir()
        tones(app / "air/tone_100000kHz_250ksps.cs16", (30000, 8000), seconds=0.2)
        self.assertEqual(airfile.about(app, "tone_100000kHz_250ksps.cs16")["rate"], RATE)
        t = simtest.parse('air tone_100000kHz_250ksps.cs16\n40 see "PEAK 6 kHz"\n41 look\n')
        self.assertEqual(simtest.parse(simtest.write(t))["air"], "tone_100000kHz_250ksps.cs16")
        simtest.save(app, "hears it", t)
        got = simtest.run(app, "hears it", accept=True)
        self.assertTrue(all(r["ok"] for r in got["shapes"]), got)
        self.assertTrue(all(r["ok"] for r in simtest.run(app, "hears it")["shapes"]))
        t["air"] = None                                     # the made-up carrier instead: not that tone
        simtest.save(app, "without", dict(t, looks={}))
        self.assertFalse(any(r["ok"] for r in simtest.run(app, "without")["shapes"]))

    def test_the_boards_own_decoder_reads_a_recorded_page(self):
        tmp = Path(tempfile.mkdtemp(prefix="airpage-"))
        self.addCleanup(shutil.rmtree, tmp, ignore_errors=True)
        app = Path(lsdk.new_app("hears", "blank", tmp / "hears") or tmp / "hears")
        (app / "main.c").write_text(PAGER, encoding="utf-8")
        res = lsdk.sim_build(app, quick=True)
        self.assertTrue(res.ok, res.output)
        (app / "air").mkdir()
        page(app / "air/page_152160kHz_500ksps.cs16", "PUMP 4 RUNNING", 1234562)          # made 80 kHz under the pager's channel
        simtest.save(app, "a page", simtest.parse('shapes tall\nair page_152160kHz_500ksps.cs16\n70 see "1234562 1200 PUMP 4 RUNNING"\n'))
        got = simtest.run(app, "a page")
        self.assertTrue(got["ok"], got)


if __name__ == "__main__":
    unittest.main()
