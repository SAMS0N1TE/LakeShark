"""lap_edit: the text box in the library, over a made-up screen."""
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
sys.path.insert(0,str(Path(__file__).resolve().parent))
from test_api217 import SDK
import lsdk


class LapEdit(unittest.TestCase):
    def test_the_box(self):
        with tempfile.TemporaryDirectory() as tmp:
            exe=Path(tmp)/'edit.exe'
            subprocess.run(['gcc','-O1','-std=gnu11','-Wall','-Wextra','-Werror','-fsanitize=bounds,object-size','-fsanitize-undefined-trap-on-error',
                            '-I'+str(SDK/'include'),'-I'+str(SDK/'lib'),str(SDK/'tests/test_edit_ui.c'),'-o',str(exe)],check=True,env=lsdk.host_env())
            r=subprocess.run([str(exe)],capture_output=True,text=True)
        self.assertEqual(r.returncode,0,r.stdout+r.stderr)


if __name__=='__main__': unittest.main()
