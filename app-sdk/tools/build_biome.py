"""Rebuild the Studio Biome preview with Zig 0.14.1."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
with tempfile.TemporaryDirectory() as tmp:
    wasm = Path(tmp) / "engine.wasm"
    functions = "inputs edit valid reset render width height ticks".split()
    subprocess.run(["zig", "cc", "-target", "wasm32-freestanding", "-Oz", "-nostdlib",
                    "-Wl,--no-entry", *["-Wl,--export=" + f for f in functions],
                    "-s", "-o", str(wasm), str(root / "templates/biome/engine.c")], check=True)
    (root / "studio/web/biome.wasm").write_bytes(wasm.read_bytes())
