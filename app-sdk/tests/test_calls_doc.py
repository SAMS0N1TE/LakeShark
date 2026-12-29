"""docs/CALLS.md: a program for every call of API 2.15 to 2.23. Each one
builds for the board, runs in lssim and shows the words the guide says
(build lssim first; LS_BENCH_BUILD names the build folder)."""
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
GUIDE=(SDK/'docs/CALLS.md').read_text(encoding='utf-8')
PROGRAM=re.compile(r'```c\n(.*?)```\n\n\*\*Shows\*\* `(.*?)`\n',re.S)
HEAD='#include "lakeshark_app.h"\n#include "lakeshark_ui.h"\n#include <stdio.h>\n#include <string.h>\n'
TAIL='''
LAP_APP(.id = "try", .name = "TRY", .version = "0.1", .author = "you", .color = LAP_CYAN,
        .flags = LAP_CAP_RADIO_RX | LAP_CAP_RADIO_TX | LAP_CAP_NETWORK, .draw = draw);
'''
INLINE={'lap_cell_mhz'}


class Calls(unittest.TestCase):
    def programs(self):
        out=[]
        for part in GUIDE.split('\n### ')[1:]:
            names=part.split('\n',1)[0].split(', ')
            found=PROGRAM.findall(part)
            self.assertTrue(found,names)
            self.assertEqual(len(found),part.count('```c'),names)
            out+=[(names,code,shows) for code,shows in found]
        return out

    def test_every_call_has_a_program_that_uses_it(self):
        have={}
        for names,code,_ in self.programs():
            for n in names: have[n]=have.get(n,'')+code
        for n,code in have.items(): self.assertRegex(code,r'\b'+n+r'\(')
        header=(SDK/'include/lakeshark_app.h').read_text(encoding='utf-8')
        for n in (SDK/'exports.txt').read_text().split():
            if n.startswith('lap_') and re.search(r'^[^/*\n]*\b'+n+r'\(',header,re.M) and \
                    api_registry.since({'name':n,'header':'lakeshark_app.h'},SDK) in ('2.15','2.16','2.17','2.18','2.19','2.20','2.21','2.22','2.23'):
                self.assertIn(n,have)

    def test_they_build_and_show_what_the_guide_says(self):
        env=lsdk.host_env()
        for k in ('LSSIM_FRAMES','LAPSIM_HW','LAPSIM_RADIO','LSSIM_MIXRF'): env.pop(k,None)
        env.update(LAPSIM='try',LAPSIM_CONSENT='grant',LSSIM_GRID='52x70',LSSIM_IMMERSIVE='',
                   LAPSIM_SCRIPT='2:gps=42.3601,-71.0589;5:dialogpick=1')
        with tempfile.TemporaryDirectory(dir=BUILD) as tmp:
            for i,(names,code,shows) in enumerate(self.programs()):
                if os.environ.get('CALLS') and os.environ['CALLS'] not in names: continue
                with self.subTest(names[0],i=i):
                    app=Path(tmp)/str(i)/'try'
                    app.mkdir(parents=True)
                    (app/'main.c').write_text(HEAD+code+TAIL,encoding='utf-8')
                    lap.build(app,app/'try.lap')
                    dll=app/'app.dll'
                    made=subprocess.run(['gcc','-shared','-O1','-std=gnu11','-Wall','-Wextra','-Werror','-I'+str(SDK/'include'),
                                         str(app/'main.c'),str(BUILD/'liblssim.dll.a'),'-o',str(dll)],env=env,capture_output=True,text=True)
                    self.assertEqual(made.returncode,0,made.stderr)
                    ran=subprocess.run([str(LSSIM),'lap','-A','40','-d','-f','400'],cwd=app,env=dict(env,LAPSIM_DLL=str(dll)),
                                       capture_output=True,text=True,errors='replace',timeout=120)
                    self.assertEqual(ran.returncode,0,ran.stdout[-2000:]+ran.stderr[-2000:])
                    self.assertNotIn('simulator contract:',ran.stdout+ran.stderr)
                    self.assertIn(shows,ran.stdout,ran.stdout[-2500:])


if __name__=='__main__': unittest.main()
