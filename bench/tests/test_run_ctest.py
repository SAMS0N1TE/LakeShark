"""The runner's own counts: passing, failing, skipping and partly skipping tests, in C and in Python."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

BENCH = Path(__file__).resolve().parents[1]
CMAKE = """cmake_minimum_required(VERSION 3.22)
project(counts C)
enable_testing()
find_package(Python3 REQUIRED COMPONENTS Interpreter)
include({bench}/skips.cmake)
foreach(t good bad none part)
    add_executable(c_${{t}} c_${{t}}.c {bench}/harness/ls_test.c)
    target_include_directories(c_${{t}} PRIVATE {bench}/harness {bench}/shims)
    target_compile_definitions(c_${{t}} PRIVATE ls_diag_clear=ls_no_diag)
    add_test(NAME c_${{t}} COMMAND c_${{t}})
    add_test(NAME py_${{t}} COMMAND "${{Python3_EXECUTABLE}}" -B "${{CMAKE_CURRENT_SOURCE_DIR}}/py_${{t}}.py")
endforeach()
add_test(NAME py_class COMMAND "${{Python3_EXECUTABLE}}" -B "${{CMAKE_CURRENT_SOURCE_DIR}}/py_class.py")
add_test(NAME c_input COMMAND c_part)
add_test(NAME not_built COMMAND "${{CMAKE_CURRENT_BINARY_DIR}}/not_there.exe")
set_tests_properties(py_none PROPERTIES ENVIRONMENT "LS_BENCH_BUILD=${{CMAKE_CURRENT_BINARY_DIR}}")
ls_left_out(folder no folder here)
ls_left_out(c_good never, the test is there)
ls_count_skips()
"""
C = {"good": "LS_CASE(a) { LS_CHECK(1); }",
     "bad": 'LS_CASE(a) { LS_CHECK(0); }\nLS_CASE(b) { LS_SKIP("no disk"); }',
     "none": 'LS_CASE(a) { LS_SKIP("no %s", "tape"); }\nLS_CASE(b) { LS_SKIP("no tape"); }',
     "part": 'LS_CASE(a) { LS_CHECK(1); }\nLS_CASE(b) { if (!getenv("LS_COUNT_FILE")) LS_SKIP("no file"); }'}
PY = {"good": "def test_a(self): pass",
      "bad": "def test_a(self): self.fail()",
      "none": "@unittest.skip('no tool')\n    def test_a(self): pass",
      "part": "def test_a(self): pass\n    def test_b(self): self.skipTest('no sim')"}


def main():
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        src, build, inputs = root / "src", root / "build", root / "inputs.txt"
        src.mkdir()
        (src / "CMakeLists.txt").write_text(CMAKE.format(bench=BENCH.as_posix()))
        for t, body in C.items():
            (src / f"c_{t}.c").write_text('#include "ls_test.h"\n#include <stdlib.h>\nvoid ls_no_diag(void) {}\n' + body + "\n")
        for t, body in PY.items():
            (src / f"py_{t}.py").write_text(f"import unittest\nclass T(unittest.TestCase):\n    {body}\nunittest.main()\n")
        (src / "py_class.py").write_text("import unittest\n@unittest.skipIf(True, 'no Windows')\nclass T(unittest.TestCase):\n"
                                         "    def test_a(self): pass\nunittest.main()\n")
        inputs.write_text(f"# this PC\nLS_COUNT_FILE={root.as_posix()}/nowhere\n")
        env = {**os.environ, "LS_TEST_INPUTS": str(inputs)}
        env.pop("LS_COUNT_FILE", None)

        def configure():
            subprocess.run(["cmake", "-G", "Ninja", "-S", str(src), "-B", str(build)], check=True, capture_output=True, env=env)

        def run(*args):
            r = subprocess.run([sys.executable, str(BENCH / "run_ctest.py"), "--test-dir", str(build),
                                "--json", str(root / "c.json"), *args], capture_output=True, text=True, env=env)
            return r.returncode, r.stdout.splitlines(), json.loads((root / "c.json").read_text())

        configure()
        subprocess.run(["cmake", "--build", str(build)], check=True, capture_output=True)
        rc, out, c = run()
        assert out[-1] == "5 passed (3 with a part skipped), 2 failed, 1 not built, 4 skipped", "\n".join(out)
        assert rc == 1
        assert sorted(c["failed"]) == ["c_bad", "py_bad"], c
        assert c["not_built"] == {"not_built": ["its program is not there"]}, c
        assert c["skipped"] == {"c_none": ["no tape"], "py_none": ["T.test_a: no tool"], "py_class": ["T.test_a: no Windows"],
                                "folder": ["no folder here"]}, c
        assert c["partly"] == {"c_part": ["no file"], "c_input": ["no file"], "py_part": ["T.test_b: no sim"]}, c
        assert "  c_none: no tape" in out and "  py_class: T.test_a: no Windows" in out, out

        rc, out, _ = run("-R", "good|none|folder")
        assert (rc, out[-1]) == (0, "2 passed, 3 skipped"), out
        rc, out, _ = run("-R", "good")
        assert (rc, out[-1]) == (0, "2 passed, 0 skipped"), out

        # A file this PC has is found, and nothing is skipped for it any more.
        inputs.write_text(f"LS_COUNT_FILE={inputs.as_posix()}\n")
        configure()
        rc, out, _ = run("-R", "c_part|c_input")
        assert (rc, out[-1]) == (0, "2 passed, 0 skipped"), out

        # A program that no longer compiles does not pass on the strength of its last good build.
        with open(src / "c_good.c", "a") as f:
            f.write("void broken(\n")
        (src / "py_none.py").write_text("print('SKIP: no simulator, c_good is missing')\nraise SystemExit(77)\n")
        assert subprocess.run(["cmake", "--build", str(build), "--", "-k", "0"], capture_output=True).returncode
        rc, out, c = run("-R", "good|py_none")
        name = next(iter(c["not_built"].values()))[0].split()[0]
        assert name.startswith("c_good") and set(c["not_built"]) == {"c_good", "py_none"}, c
        assert (rc, out[-1]) == (1, "1 passed, 2 not built, 0 skipped"), out
    print("runner counts: passed, failed, skipped and partly skipped told apart")


if __name__ == "__main__":
    main()
