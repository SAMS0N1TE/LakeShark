"""docs/LIBRARIES.md: every library of lib/ has a row there, its API level and its memory are the ones the board's
compiler finds, and every example builds for the board, runs in lssim and shows the words the page says.

    python app-sdk/tests/test_libraries.py [--write]      --write puts the numbers into the page

The examples need lssim (LS_BENCH_BUILD names its folder), the numbers the board's compiler."""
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
import simapp
BUILD=Path(os.environ.get('LS_BENCH_BUILD') or SDK.parent/'bench/build')
LSSIM=BUILD/('lssim.exe' if os.name=='nt' else 'lssim')
PAGE=SDK/'docs/LIBRARIES.md'
PAGES=[p for p in (PAGE,SDK/'docs/LIBRARIES_NEXT.md') if p.exists()]      # the second one only in our own tree
PROGRAM=re.compile(r'\n### (\w+)\n.*?```c\n(.*?)```\n\n\*\*Shows\*\* `(.*?)`\n',re.S)
HEAD='#include "lakeshark_app.h"\n#include "lakeshark_ui.h"\n#include <stdio.h>\n#include <stdlib.h>\n#include <string.h>\n'
TAIL='''
LAP_APP(.id = "try", .name = "TRY", .version = "0.1", .author = "you", .color = LAP_CYAN,
        .flags = LAP_CAP_RADIO_RX, .draw = draw);
'''
INSIDE={'lap_ids_fmt','lap_sig_private','ls_textbuf','qrcodegen'}      # parts of another library


def levels():
    """{library: the oldest API its own calls need, or '-'}, with the libraries it uses."""
    cc=lap.compiler(); nm=cc.with_name(cc.name.replace('gcc','nm'))
    given,wants={},{}
    for o in lap.library(cc):
        rows=subprocess.run([str(nm),str(o)],capture_output=True,text=True,check=True).stdout.splitlines()
        wants[o.stem]={r.split()[-1] for r in rows if ' U ' in r}
        given.update({r.split()[-1]:o.stem for r in rows if re.search(r' [TDRB] ',r)})
    def since(name):
        for h in ('lakeshark_app.h','lakeshark_ui.h','lap3d.h'):
            try: return tuple(map(int,api_registry.since({'name':name,'header':h},SDK).split('.')))
            except KeyError: pass
    out={}
    for h in SDK.glob('lib/lap_*.h'):
        parts=[s for s in wants if s==h.stem or s.startswith(h.stem+'_')]
        seen,todo,need=set(parts),list(parts),[]
        text=re.sub(r'/\*.*?\*/','',h.read_text(encoding='utf-8'),flags=re.S)
        calls=set().union(*(wants[p] for p in parts)) if parts else set(re.findall(r'\b(lap_\w+)\s*\(',text))   # a header alone
        while calls:
            n=calls.pop()
            if n in given:
                if given[n] not in seen and given[n]!='lap_c': seen.add(given[n]); calls|=wants[given[n]]
            elif n.startswith('lap_') and since(n): need.append(since(n))
        out[h.stem]='%d.%d'%max(need) if need else '-'
    return out


def sizes(types):
    """{type: bytes on the board}, for {type: header}."""
    cc=lap.compiler(); nm=cc.with_name(cc.name.replace('gcc','nm')); out={}
    with tempfile.TemporaryDirectory() as tmp:
        src=Path(tmp)/'s.c'
        src.write_text('#include "lakeshark_app.h"\n'+''.join('#include "%s.h"\n'%h for h in sorted(set(types.values())))+
                       ''.join('char size_%s[sizeof(%s)];\n'%(t,t) for t in types),encoding='utf-8')
        subprocess.run([str(cc),*lap.CFLAGS,'-I'+str(SDK/'include'),'-I'+str(SDK/'lib'),'-c',str(src),'-o',str(Path(tmp)/'s.o')],check=True)
        for r in subprocess.run([str(nm),'--print-size',str(Path(tmp)/'s.o')],capture_output=True,text=True,check=True).stdout.splitlines():
            c=r.split()
            if len(c)==4: out[c[3].removeprefix('size_')]=int(c[1],16)
    return out


def asked(calls):
    """{call: bytes} of the lap_x_bytes() functions, which say the same on a PC."""
    with tempfile.TemporaryDirectory(dir=BUILD,ignore_cleanup_errors=True) as tmp:
        cc=lsdk._which('gcc'); env=lsdk.host_env(); src=Path(tmp)/'b.c'
        src.write_text('#include "lakeshark_app.h"\n#undef printf\n#include <stdio.h>\n'+''.join('#include "%s.h"\n'%c.split('_bytes')[0] for c in calls)+
                       'int main(void)\n{\n'+''.join('    printf("%%u\\n", (unsigned)%s);\n'%c for c in calls)+'}\n',encoding='utf-8')
        kit,said=simapp._library(SDK,Path(cc),env,BUILD/'applib',lambda s:None)
        if not kit: raise RuntimeError(said)
        subprocess.run([str(cc),'-I'+str(SDK/'include'),'-I'+str(SDK/'lib'),str(src),str(kit),str(BUILD/'liblssim.dll.a'),'-lm','-o',str(Path(tmp)/'b.exe')],env=env,check=True)
        env['PATH']=str(BUILD)+os.pathsep+env['PATH']
        return dict(zip(calls,map(int,subprocess.run([str(Path(tmp)/'b.exe')],env=env,capture_output=True,text=True,check=True).stdout.split())))


def words(n):
    return '%d B'%n if n<1024 else '%.1f KB'%(n/1024) if n<10240 else '%d KB'%round(n/1024) if n<1048576 else '%.1f MB'%(n/1048576)


ROW=re.compile(r'^\| (\[lap_.*?) \| (.*) \| (\S+) \| (.*) \|$',re.M)
CALL=re.compile(r'`(lap_\w+_bytes\([^)]*\))` (\?|[\d.]+ [KM]?B)')
TYPE=re.compile(r'`(lap_\w+)` (\?|[\d.]+ [KM]?B)')


def measured(text):
    """The page with its numbers as they are."""
    level=levels()
    types={t:names[0] for m in ROW.finditer(text) for names in [re.findall(r'\[(lap_\w+)\]',m[1])] for t,_ in TYPE.findall(m[4])}
    size=dict(sizes(types),**asked(sorted({c for m in ROW.finditer(text) for c,_ in CALL.findall(m[4])})))
    put=lambda t:'`%s` %s'%(t[1],words(size[t[1]]))
    def row(m):
        mine=[level[n] for n in re.findall(r'\[(lap_\w+)\]',m[1])]
        api=max(mine,key=lambda v:(0,0) if v=='-' else tuple(map(int,v.split('.'))))
        return '| %s | %s | %s | %s |'%(m[1],m[2],api,CALL.sub(put,TYPE.sub(put,m[4])))
    return ROW.sub(row,text)


class Libraries(unittest.TestCase):
    def setUp(self): self.page='\n'.join(p.read_text(encoding='utf-8') for p in PAGES)

    def test_every_library_has_a_row(self):
        rows=[n for m in ROW.finditer(self.page) for n in re.findall(r'\[(lap_\w+)\]',m[1])]
        self.assertEqual(sorted(rows),sorted(h.stem for h in SDK.glob('lib/*.h') if h.stem not in INSIDE),
                         'docs/LIBRARIES.md: a row for each library of lib/, and none for one that is gone')

    def test_the_numbers_are_the_boards(self):
        now=measured(self.page).splitlines()
        self.assertEqual([],[(a,b) for a,b in zip(self.page.splitlines(),now) if a!=b],'python app-sdk/tests/test_libraries.py --write')

    def test_every_link_leads_somewhere(self):
        for to in re.findall(r'\]\(([^)#]+)(?:#[^)]*)?\)',self.page): self.assertTrue(to.startswith('https://') or (PAGE.parent/to).exists(),to)
        for to in re.findall(r'\]\(#(\w+)\)',self.page): self.assertIn('\n### %s\n'%to,self.page)

    def test_the_examples_run_and_show_what_the_page_says(self):
        self.assertEqual(len(PROGRAM.findall(self.page)),self.page.count('```c'))
        with tempfile.TemporaryDirectory(dir=BUILD,ignore_cleanup_errors=True) as tmp:
            for name,code,shows in PROGRAM.findall(self.page):
                with self.subTest(name):
                    self.assertIn('#include "%s.h"'%name,code)
                    self.run_it(Path(tmp)/name,HEAD+code+TAIL,shows)

    def test_the_whole_programs_of_the_guide_run(self):
        """README's first app and first radio app as they stand there, and the second with the lines its last step adds."""
        blocks=[b for b in re.findall(r'```c\n(.*?)```',(SDK/'README.md').read_text(encoding='utf-8'),re.S)]
        whole={re.search(r'\.id = "(\w+)"',b)[1]:b for b in blocks if 'LAP_APP(' in b}
        more=next(b for b in blocks if 'lap_quiet_t Q;' in b)
        first=whole['firstrx']
        added=first.replace('#include "lakeshark_app.h"\n','#include "lakeshark_app.h"\n#include "lap_quiet.h"\n#include <stdio.h>\n').replace('/* opening, or no line yet */\n','\n'+more)
        self.assertNotEqual(added,first)
        with tempfile.TemporaryDirectory(dir=BUILD,ignore_cleanup_errors=True) as tmp:
            for name,code,shows in (('hello',whole['hello'],'hello'),('firstrx',first,'*****'),('quiet',added,('nothing new','over the room'))):
                with self.subTest(name): self.run_it(Path(tmp)/name,code,shows)

    def run_it(self,app,code,shows):
        env=lsdk.host_env()
        for k in ('LSSIM_FRAMES','LAPSIM_HW','LAPSIM_RADIO','LAPSIM_AIR','LAPSIM_SCRIPT'): env.pop(k,None)
        app.mkdir(parents=True)
        (app/'main.c').write_text(code,encoding='utf-8')
        lap.build(app,app/'try.lap')
        ok,text,dll,_=simapp.build(SDK,app,lsdk._which('gcc'),BUILD/'liblssim.dll.a',BUILD/'applib',say=lambda s:None)
        self.assertTrue(ok,text)
        self.assertNotIn('warning:',text)
        env.update(LAPSIM_DLL=str(dll),LAPSIM_CONSENT='grant',LAPSIM='try')
        ran=subprocess.run([str(LSSIM),'lap','-A','40','-d','-f','600'],cwd=app,env=env,capture_output=True,text=True,errors='replace',timeout=180)
        self.assertEqual(ran.returncode,0,ran.stdout[-2000:]+ran.stderr[-2000:])
        self.assertNotIn('simulator contract:',ran.stdout+ran.stderr)
        self.assertTrue(any(w in ran.stdout for w in ([shows] if isinstance(shows,str) else shows)),'%r is not on the screen:\n%s'%(shows,ran.stdout[:2500]))


if __name__=='__main__':
    if '--write' in sys.argv:
        for p in PAGES: p.write_text(measured(p.read_text(encoding='utf-8')),encoding='utf-8',newline='\n'); print('wrote',p)
    else: unittest.main()
