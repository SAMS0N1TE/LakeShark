"""The help Studio, VS Code and the MCP server show, read from the headers."""
import shutil
import sys
import tempfile
import unittest
from pathlib import Path

SDK = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(SDK))
import api_registry  # noqa: E402
import apidoc  # noqa: E402


class Help(unittest.TestCase):
    def test_every_call_has_words_and_none_is_private(self):
        calls = [e for e in apidoc.entries() if e["kind"] == "function"]
        self.assertGreater(len(calls), 500)
        self.assertEqual([e["name"] for e in calls if not e["about"].strip()], [])
        self.assertFalse([e["name"] for e in calls if "_private" in e["header"]])

    def test_the_words_are_the_right_ones(self):
        by = {e["name"]: e["about"] for e in apidoc.entries()}
        self.assertTrue(by["lap_cell_start"].startswith("lap_cell_start: a band by its index"))
        self.assertTrue(by["lap_put_str"].startswith("words from cell x, y"))
        self.assertIn("free header pins", by["lap_pin_write"])          # what stands over its group
        self.assertNotIn("Pointer contract", by["lap_cell_bands"])

    def test_the_next_api_shows_up_by_itself(self):
        tmp = Path(tempfile.mkdtemp(prefix="nextapi-"))
        self.addCleanup(shutil.rmtree, tmp, ignore_errors=True)
        shutil.copytree(SDK / "include", tmp / "include")
        shutil.copy(SDK / "exports.txt", tmp)
        header = tmp / "include" / "lakeshark_app.h"
        header.write_text(header.read_text(encoding="utf-8") + "\n#if defined(LAP_API_242)\nint lap_brand_new(int x); /* something new */\n#endif\n", encoding="utf-8")
        with (tmp / "exports.txt").open("a") as f:
            f.write("\nlap_brand_new\n")
        e = next(e for e in api_registry.enrich(apidoc.parse(header), tmp) if e["name"] == "lap_brand_new")
        self.assertEqual((e["since"], e["about"]), ("2.42", "something new"))


if __name__ == "__main__":
    unittest.main()
