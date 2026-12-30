"""A packed module is raw DEFLATE, which the P4's ROM inflates (ls_mod_unpack.h)."""
from pathlib import Path
import random
import sys
import unittest
import zlib

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'components/apps/modules'))
from module_pack import pack


class ModulePackTest(unittest.TestCase):
    def test_round_trip(self):
        rng = random.Random(782)
        for size in (0, 1, 15, 1024, 65535, 350000):
            for sample in (bytes(size), (b'abcde' * (size // 5 + 1))[:size], rng.randbytes(size)):
                with self.subTest(size=size, sample=sample[:5]):
                    d = zlib.decompressobj(-15)          # raw: no header, no checksum
                    self.assertEqual(d.decompress(pack(sample)), sample)
                    self.assertTrue(d.eof)
                    self.assertEqual(d.unused_data, b'')

    def test_same_input_same_file(self):             # its hash names the file
        self.assertEqual(pack(b'abcd' * 999), pack(bytearray(b'abcd' * 999)))


if __name__ == '__main__':
    unittest.main()
