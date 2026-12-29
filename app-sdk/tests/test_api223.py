"""Check the voice SDK declarations and API floor without a board or voice data."""
from pathlib import Path
import sys
import unittest

SDK = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(SDK))
import api_registry
from voice.pack_voice import build, STYLES
import struct
import zlib


class VoiceAPI(unittest.TestCase):
    def test_exports(self):
        exports = (SDK / "exports.txt").read_text().split()
        table = (SDK.parent / "components/apps/tui/ls_lap_exports.inc").read_text()
        guide = (SDK / "docs/SPEECH.md").read_text(encoding="utf-8")
        for name in ("lap_say_voice", "lap_say_ranked", "lap_say", "lap_say_stop"):
            self.assertEqual(exports.count(name), 1)
            self.assertIn(f'EXPORT("{name}", {name})', table)
            api = api_registry.since(dict(name=name, header="lakeshark_app.h"), SDK)
            self.assertEqual(api, "1.2" if name in ("lap_say", "lap_say_stop") else "2.23")
            self.assertIn(name + "(", guide)

    def test_card_layout(self):
        sections = (b"LSNV" + bytes(12), b"LSGS" + bytes(4), b"LSWD" + bytes(5))
        for style in STYLES.values():
            data = build(*sections, style)
            self.assertEqual(struct.unpack_from("<4sIII", data), (b"LSV1", 16, 8, 9))
            self.assertEqual(data[16:49], b"".join(sections))
            self.assertEqual(data[49:-4], ("voice=embedded " + style).encode() + bytes(1))
            self.assertEqual(struct.unpack("<I", data[-4:])[0], zlib.crc32(data[:-4]))
        for wrong in (b"LSNV", b"fake" + bytes(12), b"LSNV" + bytes(4 * 1024 * 1024 - 4)):
            with self.assertRaises(ValueError):
                build(wrong, sections[1], sections[2], "")


if __name__ == "__main__":
    unittest.main()
