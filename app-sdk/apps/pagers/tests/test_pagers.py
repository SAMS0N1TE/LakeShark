"""Run with python app-sdk/apps/pagers/tests/test_pagers.py (host C compiler required)."""
import gzip
import os
from pathlib import Path
import random
import subprocess
import tempfile
import unittest

import make_fixtures as gen

APP = Path(__file__).resolve().parents[1]
LIB = APP.parents[1] / "lib"

class Decodes(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory()
        cls.exe = Path(cls.temp.name)/("decode.exe" if os.name == "nt" else "decode")
        subprocess.run([os.environ.get("CC","gcc"),"-std=c11","-O2","-Wall","-Werror",
                        "-Wframe-larger-than=6144", *(str(APP/f) for f in
                        ("tests/decode.c","iq.c","pocsag.c","flex.c")), "-lm","-o",str(cls.exe)],check=True)

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    def decode(self, iq, mode=0, rate=gen.RATE, seam=-1):
        result = subprocess.run([str(self.exe),str(rate),str(mode),str(seam)],
                                input=iq,capture_output=True,check=True)
        return result.stdout.decode().splitlines()

    def test_committed_iq(self):
        for name,fn,expected in [
            ("pocsag",gen.pocsag,"0|1200|2|123456|3|A|TABLE READY"),
            ("flex",gen.flex,"1|6400|4|123456|5|A|GATE OPEN")]:
            with self.subTest(name=name):
                iq = gzip.decompress((gen.HERE/(name+".iq16.gz")).read_bytes())
                self.assertEqual(iq,fn())
                self.assertEqual(self.decode(iq),[expected])

    def test_pocsag_modes(self):
        for mode,baud in enumerate((512,1200,2400),1):
            with self.subTest(baud=baud):
                iq = gen.pocsag(baud,"52719",numeric=True,rate=256000,invert=True)
                expected = [f"0|{baud}|2|123456|0|N|52719"]
                self.assertEqual(self.decode(iq,rate=256000),expected)
                self.assertEqual(self.decode(iq,mode,256000),expected)
                self.assertEqual(self.decode(iq,4,256000),[])

    def test_flex_modes(self):
        for mode,(_,baud,levels) in gen.MODES.items():
            for phase in range(baud//1600 * (levels//2)):
                with self.subTest(mode=mode,phase=phase):
                    iq = gen.flex(mode,"52719",numeric=True,phase=phase,invert=True)
                    expected = [f"1|{baud*levels//2}|{levels}|123456|3|N|52719"]
                    self.assertEqual(self.decode(iq,mode),expected)
                    self.assertEqual(self.decode(iq),expected)
                    self.assertEqual(self.decode(iq,4 if mode != 4 else 5),[])

    def test_discontinuities(self):
        iq = gen.pocsag()
        self.assertEqual(self.decode(iq,seam=gen.RATE*(576+48)//1200),[])
        self.assertEqual(self.decode(gen.flex(),seam=gen.RATE//5),[])
        self.assertEqual(self.decode(gen.flex(bad_fiw=True)),[])

    def test_flex_multiblock_and_long_address(self):
        message = "A LONGER PAGE EXTENDS INTO THE NEXT INTERLEAVED BLOCK"
        for cap in (2101249,1075843072,2800000000,4297068542):
            with self.subTest(cap=cap):
                iq = gen.flex(4,message,cap=cap)
                self.assertEqual(self.decode(iq),[f"1|1600|2|{cap}|5|A|{message}"])

    def test_quiet(self):
        self.assertEqual(self.decode(bytes(4*gen.RATE)),[])
        self.assertEqual(self.decode(random.Random(4).randbytes(4*gen.RATE)),[])

    def test_auto_dwell(self):
        exe = Path(self.temp.name)/("scan.exe" if os.name == "nt" else "scan")
        fixture = Path(self.temp.name)/"scan.iq16"
        fixture.write_bytes(bytes(4*(gen.RATE*18//10)) + 2*gen.pocsag())
        subprocess.run([os.environ.get("CC","gcc"),"-std=gnu11","-O2","-Werror=frame-larger-than=6144",
                        "-I",str(APP.parents[1]/"include"),"-I",str(LIB),str(LIB/"lap_fft.c"),str(LIB/"lap_pager.c"),
                        *(str(APP/f) for f in ("tests/scan.c","channels.c","receiver.c")),
                        "-lm","-o",str(exe)],check=True)
        subprocess.run([str(exe),str(fixture)],check=True)

    def test_lora_chip_source(self):
        exe = Path(self.temp.name)/("chip.exe" if os.name == "nt" else "chip")
        words = [gen.bch(((gen.CAP >> 3) << 2) | 3)]
        data = []
        for c in "TABLE READY":
            data.extend(gen.bits(ord(c), 7)[::-1])
        data += [0] * (-len(data) % 20)
        for start in range(0, len(data), 20):
            words.append(gen.bch((1 << 20) | int("".join(map(str, data[start:start+20])), 2)))
        words += [0x7A89C197] * (16-len(words))
        batch = Path(self.temp.name)/"batch.bin"
        batch.write_bytes(bytes(~b & 255 for w in words for b in w.to_bytes(4, "big")))
        subprocess.run([os.environ.get("CC","gcc"),"-std=gnu11","-O2","-Werror=frame-larger-than=6144",
                        "-I",str(APP.parents[1]/"include"),"-I",str(LIB),str(LIB/"lap_fft.c"),str(LIB/"lap_pager.c"),
                        *(str(APP/f) for f in ("tests/chip.c","channels.c","receiver.c")),
                        "-lm","-o",str(exe)],check=True)
        subprocess.run([str(exe),str(batch)],check=True)

if __name__ == "__main__":
    unittest.main(verbosity=2)

