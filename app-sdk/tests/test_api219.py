"""API 2.19: the app's menus in its desktop window's bar, and JPEG pictures.
Exports, guides and the version they came with."""
from pathlib import Path
import sys
import unittest
sys.path.insert(0,str(Path(__file__).resolve().parent))
from test_api217 import SDK
import api_registry

CALLS={'MENUS.md':['lap_menu_bar','lap_menu_is_open'],'JPEG.md':['lap_jpeg_info','lap_jpeg_decode','lap_jpeg_encode']}


class Api219(unittest.TestCase):
    def test_exported_declared_and_documented(self):
        exports=(SDK/'exports.txt').read_text().split()
        table=(SDK.parent/'components/apps/tui/ls_lap_exports.inc').read_text()
        for guide,names in CALLS.items():
            text=(SDK/'docs'/guide).read_text(encoding='utf-8')
            for name in names:
                self.assertIn(name,exports)
                self.assertIn('EXPORT("%s", %s)'%(name,name),table)
                self.assertIn('`'+name+'(',text)
                self.assertEqual(api_registry.since({'name':name,'header':'lakeshark_app.h'},SDK),'2.19')
        older=(SDK/'include/lakeshark_app.h').read_text(encoding='utf-8').split('#elif defined(LAP_TARGET_API_218)',1)[1].split('\n#e',1)[0]
        self.assertIn('#define LAP_API_MINOR 18',older)
        self.assertNotIn('LAP_API_219',older)


if __name__=='__main__': unittest.main()
