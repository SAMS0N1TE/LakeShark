import os
from pathlib import Path
import subprocess
import sys
import tempfile
with tempfile.TemporaryDirectory() as tmp:
    sd=Path(tmp)/"sdcard"
    (sd/"lakeshark/geo/v1").mkdir(parents=True)
    subprocess.run([sys.argv[1],sd],env=dict(os.environ,GEO_CASE=sys.argv[2]),cwd=tmp,check=True)
