"""API 2.17: the board's map, TCP servers and the keyboard chips' registers are
exported and documented."""
from pathlib import Path
import sys
import unittest
SDK=Path(__file__).resolve().parents[1]
sys.path.insert(0,str(SDK))
import api_registry
CALLS={'MAPS.md':['lap_map_draw','lap_map_cell','lap_map_at','lap_map_path','lap_map_ring','lap_map_last','lap_geo_range'],
       'SERVER.md':['lap_tcp_listen','lap_tcp_accept','lap_tcp_finish','lap_tcp_unsent'],
       'CHIPS.md':['lap_mixrf_spi','lap_mixrf_spi_result']}


class Api217(unittest.TestCase):
    def test_exported_declared_and_documented(self):
        exports=(SDK/'exports.txt').read_text().split()
        table=(SDK.parent/'components/apps/tui/ls_lap_exports.inc').read_text()
        self.assertGreaterEqual(api_registry.version(SDK),(2,17))
        board=(SDK.parent/'components/apps/tui/ls_lap_manifest.h').read_text()
        self.assertIn('#define LS_LAP_API2_MINOR %du'%api_registry.version(SDK)[1],board)
        for guide,names in CALLS.items():
            text=(SDK/'docs'/guide).read_text(encoding='utf-8')
            for name in names:
                self.assertIn(name,exports)
                self.assertIn('EXPORT("%s", %s)'%(name,name),table)
                self.assertIn('`'+name+'(',text)
                self.assertEqual(api_registry.since({'name':name,'header':'lakeshark_app.h'},SDK),'2.17')

    def test_an_app_for_2_16_does_not_see_them(self):
        header=(SDK/'include/lakeshark_app.h').read_text(encoding='utf-8')
        older=header.split('#elif defined(LAP_TARGET_API_216)',1)[1].split('\n#e',1)[0]
        self.assertIn('#define LAP_API_MINOR 16',older)
        self.assertNotIn('LAP_API_217',older)


if __name__=='__main__': unittest.main()
