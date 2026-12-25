"""Loaded by every Python test CTest starts (bench/skips.cmake puts this folder on PYTHONPATH).

A test left out because a file, tool or simulator is missing says so on its own line, and a script where
nothing at all was checked ends with 77 instead of 0, the same as the C harness (LS_SKIP_EXIT).
"""
import sys


def _patch(unittest):
    result, program = unittest.TextTestResult, unittest.TestProgram
    add_skip, add_success, run_tests = result.addSkip, result.addSuccess, program.runTests

    def addSkip(self, test, reason):
        add_skip(self, test, reason)
        self.stream.write(f"\nSKIP: {test.id().removeprefix('__main__.')}: {reason}\n")
        self.stream.flush()

    def addSuccess(self, test):
        add_success(self, test)
        self.ls_checked = True

    def runTests(self):
        try:
            run_tests(self)
        except SystemExit as e:
            r = getattr(self, "result", None)
            if e.code in (0, False, None) and r is not None and r.skipped \
                    and not getattr(r, "ls_checked", False) and not r.expectedFailures:
                raise SystemExit(77) from None
            raise

    result.addSkip, result.addSuccess, program.runTests = addSkip, addSuccess, runTests


class _Hook:
    """Patches unittest when a script imports it, so a script that does not pays nothing."""

    def find_spec(self, name, path=None, target=None):
        if name != "unittest.main":
            return None
        sys.meta_path.remove(self)
        import importlib.util
        spec = importlib.util.find_spec(name)
        load = spec.loader.exec_module

        def exec_module(module):
            load(module)
            import unittest.runner
            _patch(type("u", (), {"TextTestResult": unittest.runner.TextTestResult, "TestProgram": module.TestProgram}))

        spec.loader.exec_module = exec_module
        return spec


sys.meta_path.insert(0, _Hook())
