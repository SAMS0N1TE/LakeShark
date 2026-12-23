"""API 2.16, the LTE cells: exported at 2.16, and the TOWERS app over headless
lssim (build lssim first; LS_BENCH_BUILD names the build folder). The cells are
made up; nothing is received."""
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest
SDK=Path(__file__).resolve().parents[1]
sys.path.insert(0,str(SDK))
import api_registry
import lap
import lsdk
BUILD=Path(os.environ.get('LS_BENCH_BUILD') or SDK.parent/'bench/build')
LSSIM=BUILD/('lssim.exe' if os.name=='nt' else 'lssim')
NAMES=['lap_cell_bands','lap_cell_start','lap_cell_stop','lap_cell_status','lap_cell_serial','lap_cells',
       'lap_cell_levels','lap_cell_check_text','lap_cell_operator']


def run(script,frames,grid,radio=None):
    env=lsdk.host_env()
    env.update(LAPSIM='towers',LAPSIM_SCRIPT=script,LAPSIM_CONSENT='grant',LSSIM_GRID=grid)
    for k in ('LAPSIM_DLL','LSSIM_FRAMES','LAPSIM_HW','LAPSIM_RADIO'): env.pop(k,None)
    if radio: env['LAPSIM_RADIO']=radio
    with tempfile.TemporaryDirectory(dir=BUILD) as tmp:
        r=subprocess.run([str(LSSIM),'lap','-A','100','-d','-f',str(frames)],cwd=tmp,env=env,capture_output=True,
                         text=True,errors='replace',timeout=120,
                         creationflags=subprocess.CREATE_NO_WINDOW if os.name=='nt' else 0)
    text=r.stdout+r.stderr
    assert r.returncode==0,text[-3000:]
    assert 'simulator contract:' not in text,text[-3000:]
    return text


class Cells216(unittest.TestCase):
    def test_exported_declared_and_documented(self):
        exports=(SDK/'exports.txt').read_text().split()
        table=(SDK.parent/'components/apps/tui/ls_lap_exports.inc').read_text()
        guide=(SDK/'docs/CELLS.md').read_text(encoding='utf-8')
        self.assertGreaterEqual(api_registry.version(SDK),(2,16))
        board=(SDK.parent/'components/apps/tui/ls_lap_manifest.h').read_text()
        self.assertIn('#define LS_LAP_API2_MINOR %du'%api_registry.version(SDK)[1],board)   # the board takes what the SDK builds
        for name in NAMES:
            self.assertIn(name,exports)
            self.assertIn('EXPORT("%s", %s)'%(name,name),table)
            self.assertIn('`'+name+'(',guide)
            self.assertEqual(api_registry.since({'name':name,'header':'lakeshark_app.h'},SDK),'2.16')

    def test_an_app_for_2_14_does_not_see_them(self):
        header=(SDK/'include/lakeshark_app.h').read_text(encoding='utf-8')
        older=header.split('#elif defined(LAP_TARGET_API_214)',1)[1].split('#el',1)[0]
        self.assertIn('#define LAP_API_MINOR 14',older)
        self.assertNotIn('LAP_API_216',older)

    def test_towers_lists_every_cell_in_both_layouts(self):
        for grid in ('portrait','landscape'):
            text=run('',160,'52x70' if grid=='portrait' else '118x31')
            for word in ('SKYLINE','OPERATORS','STRONGEST','AT&T','Verizon','US Cellular','PCI 371','7 named'):
                self.assertIn(word,text,grid)

    def test_a_turn_finds_the_tower(self):
        turn=';'.join(['60:key=f']+['%d:heading=%d'%(62+i*10,i*5) for i in range(73)])
        text=run(turn,800,'52x70')
        self.assertIn('739.0 MHz  band 12',text)
        self.assertIn('Area 1792  mast 92612  sector 17',text)
        found=re.search(r'(\d{3}) deg, (\d+)% sure',text)
        self.assertIsNotNone(found,text[-3000:])
        self.assertLess(abs(int(found[1])-40),8)                  # the made-up mast stands at 40

    def test_it_says_so_without_a_receiver(self):
        self.assertIn('No RTL-SDR on the USB port',run('',40,'52x70','none'))


if __name__=='__main__':
    unittest.main()
