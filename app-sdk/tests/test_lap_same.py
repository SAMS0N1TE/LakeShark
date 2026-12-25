"""lap_same: a signed file is recognised as the program that was tried, another one is not."""
import sys
import tempfile
import unittest
from pathlib import Path

SDK = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(SDK), str(SDK / 'tools')]
import lap        # noqa: E402
import lap_same   # noqa: E402


class Same(unittest.TestCase):
    def test_signing_keeps_the_program(self):
        with tempfile.TemporaryDirectory() as tmp:
            tmp = Path(tmp)
            tried, out = tmp / 'tried' / 'dice-1.lap', tmp / 'dice-1.lap'
            tried.parent.mkdir()
            lap.build(str(SDK / 'apps/dice'), str(tried))
            digest, signed = lap_same.program(tried)
            self.assertFalse(signed)
            sums = tmp / 'SHA256SUMS'
            sums.write_text('%s  dice-1.lap\n' % digest)
            lap.build(str(SDK / 'apps/dice'), str(out))      # built again and signed, as the store step does
            lap.keygen(str(tmp / 'throwaway.pem'))
            lap.sign(str(out), str(tmp / 'throwaway.pem'))
            self.assertEqual(lap_same.program(out), (digest, True))
            self.assertEqual(lap_same.main(['--list', str(sums), str(out)]), 0)
            data = bytearray(out.read_bytes())
            data[200] ^= 1
            out.write_bytes(data)
            self.assertEqual(lap_same.main(['--list', str(sums), str(out)]), 1)
            other = tmp / 'other.lap'
            other.write_bytes(tried.read_bytes())
            self.assertEqual(lap_same.main(['--list', str(sums), str(other)]), 1)


if __name__ == '__main__':
    unittest.main()
