"""API 2.17: the board's map, TCP servers and the keyboard chips' registers:
exported and documented. Also how the other tests start an app in headless
lssim (LS_BENCH_BUILD names the build folder)."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
SDK=Path(__file__).resolve().parents[1]
sys.path.insert(0,str(SDK))
import api_registry
import lsdk
BUILD=Path(os.environ.get('LS_BENCH_BUILD') or SDK.parent/'bench/build')
LSSIM=BUILD/('lssim.exe' if os.name=='nt' else 'lssim')
CALLS={'MAPS.md':['lap_map_draw','lap_map_cell','lap_map_at','lap_map_path','lap_map_ring','lap_map_last','lap_geo_range'],
       'SERVER.md':['lap_tcp_listen','lap_tcp_accept','lap_tcp_finish','lap_tcp_unsent'],
       'CHIPS.md':['lap_mixrf_spi','lap_mixrf_spi_result']}


def start(app,script,frames,grid,folder,step='100',empty=False,**more):
    env=lsdk.host_env()
    for k in ('LAPSIM_DLL','LSSIM_FRAMES','LAPSIM_HW','LAPSIM_RADIO','LSSIM_MIXRF'): env.pop(k,None)
    env.update(LAPSIM=app,LAPSIM_SCRIPT=script,LAPSIM_CONSENT='grant',LSSIM_GRID=grid,**more)
    return subprocess.Popen([str(LSSIM),'lap','-A',step,'-d','-f',str(frames)]+['-e']*empty,cwd=folder,env=env,stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT,text=True,errors='replace',
                            creationflags=subprocess.CREATE_NO_WINDOW if os.name=='nt' else 0)


def finish(p,refused=False):
    text=p.communicate(timeout=120)[0]
    assert p.returncode==0,text[-3000:]
    assert refused or 'simulator contract:' not in text,text[-3000:]
    return text


def run(app,script,frames,grid,step='100',**more):
    with tempfile.TemporaryDirectory(dir=BUILD) as tmp: return finish(start(app,script,frames,grid,tmp,step,**more))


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
