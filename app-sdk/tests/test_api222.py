"""API 2.22: how an aircraft is heard: the export, the guide and the version it
came with. What it answers is test_lap_aircraft; its program is in CALLS.md."""
from pathlib import Path
import sys
import unittest
sys.path.insert(0,str(Path(__file__).resolve().parents[1]))
import api_registry
SDK=Path(__file__).resolve().parents[1]


class Api222(unittest.TestCase):
    def test_exported_declared_and_documented(self):
        name='lap_aircraft_heard'
        self.assertIn(name,(SDK/'exports.txt').read_text().split())
        self.assertIn('EXPORT("%s", %s)'%(name,name),(SDK.parent/'components/apps/tui/ls_lap_exports.inc').read_text())
        self.assertIn('`'+name+'(',(SDK/'docs/AIRCRAFT.md').read_text(encoding='utf-8'))
        self.assertEqual(api_registry.since({'name':name,'header':'lakeshark_app.h'},SDK),'2.22')

    def test_an_app_for_2_21_does_not_see_it(self):
        older=(SDK/'include/lakeshark_app.h').read_text(encoding='utf-8').split('#elif defined(LAP_TARGET_API_221)',1)[1].split('\n#e',1)[0]
        self.assertIn('#define LAP_API_MINOR 21',older)
        self.assertNotIn('LAP_API_222',older)


if __name__=='__main__': unittest.main()
