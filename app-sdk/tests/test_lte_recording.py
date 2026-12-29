"""Link an app that uses the in-tree LTE recording reader, with only public imports."""
from pathlib import Path
import sys
import tempfile
import unittest

SDK = Path(__file__).resolve().parents[1]
CELL = SDK.parent / "components/lakeshark/apps/cell"
sys.path.insert(0, str(SDK))
import lap


class Recording(unittest.TestCase):
    def test_reader_links_in_an_unsigned_app(self):
        if not (CELL / "lap_lte.c").is_file():
            self.skipTest("requires the in-tree CELL decoder")
        try:
            lap.compiler()
        except lap.CompilerMissing as exc:
            self.skipTest(str(exc))
        with tempfile.TemporaryDirectory() as tmp:
            app = Path(tmp)
            for name in ("lap_lte", "lte_looks", "lte_sync", "lte_fft", "lte_mib", "lte_resample", "lte_code"):
                (app / (name + ".c")).write_text(
                    f'#include "{CELL.as_posix()}/{name}.c"\n', encoding="utf-8")
            (app / "main.c").write_text("""
#include "lakeshark_app.h"
#include "lap_lte.h"
#include <stdlib.h>

static lte_looks_t result;
static unsigned char samples[9000];
static void enter(void)
{
    size_t bytes = lap_lte_workspace_size();
    void *work = malloc(bytes);
    if (work) lap_lte_recording(&result, samples, sizeof(samples)/2, 1920000, work, bytes, NULL, NULL);
    free(work);
}
static void draw(void) { lap_printf(0, 0, 7, "windows %u", result.looks); }
LAP_APP(.id="ltecheck", .name="LTE CHECK", .version="0.1", .author="test", .enter=enter, .draw=draw);
""", encoding="utf-8")
            dest = app / "check.lap"
            lap.build(app, dest, log=[])
            elf = lap.Elf(dest.read_bytes())
            elf.check(set((SDK / "exports.txt").read_text().splitlines()))
            self.assertFalse(elf.manifest["signature_present"])


if __name__ == "__main__":
    unittest.main()
