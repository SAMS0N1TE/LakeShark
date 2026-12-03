"""Package LakeShark Link (lakeshark_link.py).

  python host/link/build_link.py [--out DIR] [--no-exe]

  DIR/LakeShark-Link.exe     Windows: one file, no Python needed (PyInstaller,
                             as LakeShark.exe is built; needs pyinstaller in
                             the Python that runs this). A console window
                             shows what Link is doing; closing it stops Link.
  DIR/lakeshark-link.pyz     Linux and Mac: python3 lakeshark-link.pyz. Only
                             the standard library, so nothing to install.

DIR defaults to <repo>/build_link (ignored by git)."""
import argparse
import os
import shutil
import struct
import subprocess
import sys
import zipapp

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.normpath(os.path.join(HERE, "..", ".."))
ICON_PNG = os.path.join(REPO, "components", "apps", "tui", "web", "icon-192.png")


def icon(work):
    """The LakeShark icon as an ICO (a PNG entry, which Windows Vista and later read)."""
    out = os.path.join(work, "LakeShark-Link.ico")
    with open(ICON_PNG, "rb") as f:
        png = f.read()
    with open(out, "wb") as f:
        f.write(struct.pack("<HHHBBBBHHII", 0, 1, 1, 192, 192, 0, 0, 1, 32, len(png), 22))
        f.write(png)
    return out


def build_pyz(out, work):
    stage = os.path.join(work, "pyz")
    shutil.rmtree(stage, ignore_errors=True)
    os.makedirs(stage)
    shutil.copy2(os.path.join(HERE, "lakeshark_link.py"), stage)
    with open(os.path.join(stage, "__main__.py"), "w", encoding="utf-8") as f:
        f.write("import sys\nimport lakeshark_link\nsys.exit(lakeshark_link.main())\n")
    target = os.path.join(out, "lakeshark-link.pyz")
    zipapp.create_archive(stage, target, interpreter="/usr/bin/env python3", compressed=True)
    return target


def build_exe(out, work):
    cmd = [sys.executable, "-m", "PyInstaller", "--noconfirm", "--clean", "--onefile", "--console",
           "--name", "LakeShark-Link", "--icon", icon(work),
           "--distpath", out, "--workpath", os.path.join(work, "pyinstaller"), "--specpath", work,
           *sum((["--exclude-module", m] for m in ("tkinter", "unittest", "pydoc", "sqlite3", "xml", "email",
                                                    "http", "ssl", "multiprocessing")), []),
           os.path.join(HERE, "lakeshark_link.py")]
    env = dict(os.environ, PYINSTALLER_CONFIG_DIR=os.path.join(work, "pyinstaller-cache"))
    subprocess.run(cmd, check=True, env=env)
    return os.path.join(out, "LakeShark-Link.exe")


def main():
    p = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    p.add_argument("--out", default=os.path.join(REPO, "build_link"))
    p.add_argument("--no-exe", action="store_true", help="only the .pyz")
    a = p.parse_args()
    out = os.path.abspath(a.out)
    work = os.path.join(out, "work")
    os.makedirs(work, exist_ok=True)
    made = [build_pyz(out, work)]
    if not a.no_exe:
        made.append(build_exe(out, work))
    shutil.rmtree(work, ignore_errors=True)
    for m in made:
        print(f"{m}  {os.path.getsize(m):,} bytes")


if __name__ == "__main__":
    main()
