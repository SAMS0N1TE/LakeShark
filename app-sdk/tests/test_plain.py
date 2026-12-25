"""What a beginner gets wrong first, and that each is told in one sentence that says the way out.

    python app-sdk/tests/test_plain.py

Needs the board's compiler, but for the test without one."""
from pathlib import Path
import shutil
import sys
import tempfile
import unittest
from unittest import mock
SDK=Path(__file__).resolve().parents[1]
sys.path.insert(0,str(SDK))
import lap
import lsdk
INC='#include "lakeshark_app.h"\n'
DRAW='static void draw(void)\n{\n    lap_clear(7);\n%s}\n'


def app(more='',**fields):
    f=dict(id='"t"',name='"T"',version='"0.1"',author='"me"',draw='draw'); f.update(fields)
    return INC+DRAW%more+'LAP_APP('+', '.join('.%s = %s'%i for i in f.items() if i[1])+');\n'


class Plain(unittest.TestCase):
    def setUp(self):
        self.home=Path(tempfile.mkdtemp(prefix='plain-')); self.addCleanup(shutil.rmtree,self.home,True)

    def told(self,source,*words,ok=False,line=None):
        """Builds it: one message, at its line, with these words in it."""
        (self.home/'main.c').write_text(source,encoding='utf-8')
        r=lsdk.build(self.home)
        self.assertEqual(r.ok,ok,r.output)
        self.assertEqual(len(r.problems),1,r.problems)
        p=r.problems[0]
        for w in words: self.assertIn(w,p['message'])
        if line: self.assertEqual(p['line'],line,p)
        self.assertEqual(Path(p['file']).name,'main.c')
        self.assertNotRegex(p['message'],r'undefined reference|Traceback|collect2|\.o:')

    # the five most common
    def test_no_compiler_yet(self):
        (self.home/'main.c').write_text(app(),encoding='utf-8')
        with mock.patch.object(lap,'compiler',side_effect=lap.CompilerMissing(lap.GET_COMPILER)):
            r=lsdk.build(self.home)
        self.assertFalse(r.ok)
        self.assertRegex(r.problems[0]['message'],'lsdk setup --get|install.sh')

    def test_no_LAP_APP_or_a_main(self):
        self.told(INC+DRAW%'','LAP_APP(.id = "',line=5)
        self.told('#include <stdio.h>\nint main(void)\n{\n    printf("hello\\n");\n    return 0;\n}\n','does not call main()','draw()',line=2)

    def test_an_id_or_a_name_that_cannot_be(self):
        self.told(app(id='"My App"'),'small letters','"my_app" would do',line=6)
        self.told(app(name='"MY VERY FIRST PROGRAM"'),'21 characters long and 15 fit',line=6)
        self.told(app(id=None),'needs a .id',line=6)

    def test_a_call_that_is_not_there(self):
        self.told(app()[len(INC):],'add #include "lakeshark_app.h"')
        self.told(app('    printf("x");\n').replace(INC,INC+'#include <stdio.h>\n'),'lap_log(...)',line=6)
        self.told(app('    helper();\n').replace(INC,INC+'void helper(void);\n'),'helper','write it',line=6)
        self.told(app().replace(INC,INC+'#include <Arduino.h>\n'),'Arduino.h',line=2)

    def test_a_permission_that_is_missing(self):
        self.told(app('    static lap_radio_info_t r[4]; lap_radio_list(r, 4);\n'),'add .flags = LAP_CAP_RADIO_RX to LAP_APP',ok=True,line=5)

    # and the next ones
    def test_too_much_memory(self):
        self.told(app('    lap_put_str(1, 1, big + lap_random() % 9, 7);\n').replace(INC,INC+'static char big[6*1024*1024];\n'),'4 MB','big','lap_sd_read')

    def test_a_black_screen(self):
        self.told(app(draw=None).replace('static void','void'),'no .draw',ok=True,line=6)

    def test_app_json(self):
        (self.home/'app.json').write_text('{\n  "id": "t",\n}\n',encoding='utf-8')
        (self.home/'main.c').write_text(app(),encoding='utf-8')
        r=lsdk.build(self.home)
        self.assertFalse(r.ok)
        line=2 if sys.version_info>=(3,13) else 3          # the comma; an older Python names the line after it
        self.assertEqual((Path(r.problems[0]['file']).name,r.problems[0]['line']),('app.json',line))

    def test_a_folder_that_is_not_an_app(self):
        for files,want in (((),'no .c file'),(('x.ino',),'written in C')):
            for f in files: (self.home/f).write_text('',encoding='utf-8')
            with self.assertRaisesRegex(lsdk.LsdkError,want): lsdk.build(self.home)


if __name__=='__main__': unittest.main()
