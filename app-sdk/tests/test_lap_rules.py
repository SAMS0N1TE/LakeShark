"""An app and the board's ROUTINES (lib/lap_rules.h): TIMER over headless lssim
(build lssim first; LS_BENCH_BUILD names the build folder). The script's
`rules` puts ROUTINES on the simulated board, `rule=start` is a rule asking."""
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest
SDK=Path(__file__).resolve().parents[1]
sys.path.insert(0,str(SDK))
import lsdk
BUILD=Path(os.environ.get('LS_BENCH_BUILD') or SDK.parent/'bench/build')
LSSIM=BUILD/('lssim.exe' if os.name=='nt' else 'lssim')
GRIDS=('52x70','118x31','48x40')


def run(script,frames,grid='52x70',step='100',tap=None):
    env=lsdk.host_env()
    for k in ('LAPSIM_DLL','LSSIM_FRAMES','LAPSIM_HW','LAPSIM_RADIO'): env.pop(k,None)
    env.update(LAPSIM='timer',LAPSIM_SCRIPT=script,LAPSIM_CONSENT='grant',LSSIM_GRID=grid)
    with tempfile.TemporaryDirectory(dir=BUILD) as tmp:
        p=subprocess.run([str(LSSIM),'lap','-A',step,'-d','-f',str(frames),*(['-x',tap] if tap else [])],cwd=tmp,env=env,stdout=subprocess.PIPE,
                         stderr=subprocess.STDOUT,text=True,errors='replace',timeout=120)
    assert p.returncode==0,p.stdout[-3000:]
    assert 'simulator contract:' not in p.stdout,p.stdout[-3000:]
    return p.stdout


class LapRules(unittest.TestCase):
    def test_documented_with_its_calls(self):
        guide=(SDK/'docs/ROUTINES.md').read_text(encoding='utf-8')
        header=(SDK/'lib/lap_rules.h').read_text(encoding='utf-8')
        for name in ('lap_rule_offer','lap_rule_says','lap_rule_listen','lap_rule_next','lap_rule_asks'):
            self.assertIn('`'+name+'(',guide)
            self.assertIn(name+'(',header)

    def test_the_guide_has_every_line_of_the_language(self):
        lang=(SDK.parent/'components/apps/tui/routines/rt_lang.c').read_text(encoding='utf-8')
        guide=(SDK/'docs/ROUTINES.md').read_text(encoding='utf-8')
        lines=re.findall(r'\{ RT_V_\w+,[^"]*"([^"]+)"',lang)
        self.assertGreater(len(lines),40)
        for line in lines:
            self.assertIn('`'+re.split(r' ?[$\[]',line)[0],guide,line)

    def test_a_rule_starts_it(self):
        for grid in GRIDS:
            text=run('5:rules;20:rule=start',60,grid)
            self.assertIn('rule: start for timer: taken',text)
            self.assertIn('rules heard 1 from timer: started 5 min timer started',text)
            for word in ('RUNNING','of 5 min','a rule asked: start'): self.assertIn(word,text)

    def test_a_rule_hears_the_end(self):
        text=run('5:rules;10:key=1;20:rule=start',200,step='1000')
        self.assertIn('rules heard 1 from timer: done The 1 min timer is up',text)
        self.assertIn('TIME IS UP',text)

    def test_a_rule_stops_it(self):
        text=run('5:rules;20:key=s;40:rule=stop',80)
        self.assertIn('STOPPED',text)
        self.assertNotIn('RUNNING',text.split('rule: stop')[1])

    def test_each_key_by_touch(self):
        for grid in GRIDS:
            lines=[l[4:] for l in run('',20,grid).split('\n') if re.match(r' *\d+ ',l)]
            def tapped(word):
                y=max(i for i,l in enumerate(lines) if word in l)
                return run('',30,grid,tap='%d:%d'%(lines[y].index(word)+1,y))
            self.assertIn('of 10 min',tapped('10:00'))
            self.assertIn('of 6 min',tapped('MORE'))
            self.assertIn('of 4 min',tapped('LESS'))
            self.assertIn('RUNNING',tapped('START'))
            for y in range(8,len(lines)-14,5): self.assertIn('STOPPED  of 5 min',run('',20,grid,tap='12:%d'%y))      # beside the keys

    def test_without_routines_it_says_so(self):
        self.assertIn('ROUTINES is not loaded',run('20:key=s',60))


if __name__=='__main__': unittest.main()
