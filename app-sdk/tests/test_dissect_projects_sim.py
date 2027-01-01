"""DISSECT's projects and files, driven by keys and a finger in the simulator.

Simulated radios and a card in a temporary folder only. Every step goes in
where the board's keyboard and glass do (lssim -x), and what it did is read
from the card.
"""
import hashlib
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest

SDK = Path(__file__).resolve().parents[1]
BENCH = SDK.parent / "bench"
sys.path.insert(0, str(SDK))
import lsdk

FILES = "sdcard/apps_data/dissect/files"
BURSTS = ("2:key=1;3:key=s;6:burst=ook,433.92,1200,0,AAAAD5B35AD7;20:burst=fsk,433.92,2400,10000,AAAAD5B35AD7;"
          "38:burst=ook,433.92,1200,0,AAAAD5B35AD7;56:burst=ook,433.92,1200,0,AAAAD5B35ADF")
KEEP3 = "+5,~3,+*,~25,@down,+*,~25,@down,+*,~25,@up,@up"


def project(folder):
    """The newer of a project's two files, as (kind, rest) lines."""
    best = []
    for name in ("project.a", "project.b"):
        path = folder / name
        if not path.exists():
            continue
        text = path.read_text(encoding="utf-8")
        generation = int(text.split("\n", 1)[0].split()[1])
        if text.rstrip().rsplit("\n", 1)[-1].startswith("end ") and (not best or generation > best[0]):
            best = [generation, [line.partition(" ")[::2] for line in text.splitlines()]]
    return best[1] if best else []


def lines(folder, kind):
    return [rest for what, rest in project(folder) if what == kind]


def captures(folder):
    """id: (flags, group, name)"""
    found = {}
    for rest in lines(folder, "capture"):
        part = rest.split(" ", 11)
        found[int(part[0])] = (int(part[1]), int(part[2]), part[11])
    return found


def sums(folder):
    return {p.name: hashlib.sha256(p.read_bytes()).hexdigest() for p in folder.iterdir()
            if p.is_file() and not p.name.startswith("project.")}


class DissectProjects(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.build = Path(os.environ.get("LS_BENCH_BUILD", BENCH / "build-lsdk")).resolve()
        cls.host = lsdk.host_env()
        if not (cls.build / "CMakeCache.txt").exists():
            subprocess.run(["cmake", "-G", "Ninja", "-DLS_SANITIZE=OFF", "-S", str(BENCH), "-B", str(cls.build)],
                           env=cls.host, check=True, stdout=subprocess.DEVNULL)
        subprocess.run(["cmake", "--build", str(cls.build), "--target", "lssim", "-j", "3"],
                       env=cls.host, check=True, stdout=subprocess.DEVNULL)
        cls.exe = cls.build / ("lssim.exe" if os.name == "nt" else "lssim")

    def setUp(self):
        tmp = tempfile.TemporaryDirectory(dir=self.build)
        self.addCleanup(tmp.cleanup)
        self.card = Path(tmp.name)
        self.files = self.card / FILES
        self.caps = self.files / "caps"

    def app(self, steps, script="", frames=80, flags=()):
        env = dict(self.host, LAPSIM="dissect", LAPSIM_DUAL="1", LAPSIM_CONSENT="grant", LAPSIM_SCRIPT=script)
        for name in ("LAPSIM_DLL", "LAPSIM_RADIO", "LAPSIM_BURST", "LSSIM_FRAMES"):
            env.pop(name, None)
        done = subprocess.run([str(self.exe), "lap", "-A", "40", "-f", str(frames), "--no-tabs", *flags, "-x", steps],
                              cwd=self.card, env=env, timeout=120, capture_output=True, text=True, errors="replace",
                              creationflags=subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0)
        self.assertEqual(done.returncode, 0, done.stdout + done.stderr)
        return done.stdout + done.stderr

    def test_old_card_becomes_unsorted(self):
        # two FSK bursts are heard and one is kept: the fields found with both must stay
        self.app(KEEP3 + ",~60", BURSTS + ";74:burst=fsk,433.92,2400,10000,AAAAD5B35AC3", frames=96)
        for name in ("project.a", "project.b"):         # as the version before projects left it
            (self.caps / name).unlink(missing_ok=True)
        old = sums(self.caps)
        self.assertEqual(len(old), 6, old)
        self.app("~60")
        self.assertEqual(sums(self.caps), old)
        self.assertEqual(lines(self.caps, "name"), ["Unsorted"])
        self.assertEqual(sorted(captures(self.caps)), sorted({int(n.split(".")[0]) for n in old}))

    def test_group_name_note_star_copy(self):
        self.app(KEEP3 + ",+g,~5,+Garage_door,@enter,~5,@down,+m,~8,@down,@enter,~8,"
                 "+n,~5,+Left_button,@enter,~5,+t,~5,+worn_key,@enter,~5,+*,~5,"
                 "+a,~2,+_,@down,+_,~2,+c,~8,@down,@down,@down,@enter,~6,+Shed,@enter,~140", BURSTS)
        have = captures(self.caps)
        self.assertEqual(sorted(have), [2, 3, 4])
        self.assertEqual(have[4][1:], (1, "Left button"))
        self.assertEqual(have[4][0] & 1, 1)
        self.assertEqual(lines(self.caps, "group"), ["1 0 Garage door"])
        self.assertIn("worn key", "\n".join(" ".join(p) for p in project(self.caps)))
        shed = self.files / "projects" / "Shed"
        self.assertEqual(sorted(captures(shed)), [3, 4])
        self.assertEqual(captures(shed)[4][2], "Left button")
        here, there = sums(self.caps), sums(shed)
        self.assertEqual(there["4.iq"], here["4.iq"])
        self.assertEqual(there["3.iq"], here["3.iq"])

        # the same name again makes a second project, and the first one stays as it is
        self.app("+5,~3,+p,~3,+n,~5,+Shed,@enter,~60")
        self.assertEqual(sums(shed), there)
        self.assertEqual(len([p for p in (self.files / "projects").iterdir() if p.is_dir()]), 2)

    def test_sorting_naming_and_noting_keep_the_capture(self):
        # nothing was kept first: each of the three must put its capture on the card
        self.app("+5,~3,+m,~8,@down,@enter,~6,+Gate,@enter,~30,@down,@down,+n,~5,+Left,@enter,~30,"
                 "@down,+t,~5,+porch,@enter,~60", BURSTS, frames=96)
        have = captures(self.caps)
        self.assertEqual(len(have), 3, have)
        self.assertEqual([c for c in have.values() if c[1] == 1][0][1], 1)
        self.assertIn("Left", [c[2] for c in have.values()])
        self.assertIn("porch", "\n".join(" ".join(p) for p in project(self.caps)))
        self.assertEqual(len([n for n in sums(self.caps) if n.endswith(".iq")]), 3)

    def test_move_delete_and_rename_project(self):
        self.app(KEEP3 + ",+m,~8,@down,@down,@enter,~6,+Gate,@enter,~140", BURSTS)
        gate = self.files / "projects" / "Gate"
        self.assertEqual(sorted(captures(gate)), [4])
        self.assertEqual(sorted(captures(self.caps)), [2, 3])
        self.assertFalse((self.caps / "4.iq").exists())
        # DELETE asks: the first answer is NO, the second takes the project and its capture
        rename = "+5,~3,+p,~3,@down,+m,~5,+way,@enter,~60"
        self.app(rename)
        self.assertEqual(lines(gate, "name"), ["Gateway"])
        before = sums(gate)
        self.app("+5,~3,+p,~3,@down,+d,~5,@esc,~60")
        self.assertEqual(sums(gate), before)
        log = self.app("+5,~3,+p,~3,@down,+d,~5,@down,@enter,~80")
        self.assertFalse((gate / "4.iq").exists(), log)
        self.assertEqual(sorted(captures(self.caps)), [2, 3])

    def test_save_as_notes_and_last_project_after_a_restart(self):
        self.app(KEEP3 + ",+p,~3,+c,~5" + ",@backspace" * 30 + ",+Copy_of_all,@enter,~140", BURSTS)
        made = [p for p in (self.files / "projects").iterdir() if p.is_dir()]
        self.assertEqual(len(made), 1)
        copy = made[0]
        self.assertEqual(lines(copy, "name"), [lines(copy, "name")[0]])
        mine, theirs = sums(self.caps), sums(copy)
        self.assertEqual({n: h for n, h in mine.items() if n.endswith(".iq")},
                         {n: h for n, h in theirs.items() if n.endswith(".iq")})
        # the copy is open now, after a restart as well: its own frequency goes to its own file
        self.app("~20,+1,~3,+f,~5" + ",@backspace" * 12 + ",+868.3,@enter,~80")
        self.assertTrue(lines(copy, "listen")[0].startswith("868300000 "), lines(copy, "listen"))
        self.assertTrue(lines(self.caps, "listen")[0].startswith("433920000 "), lines(self.caps, "listen"))
        # opening Unsorted brings its frequency back; the one opened last stands first
        self.app("+5,~3,+p,~3,@down,@enter,~80,+p,~3,+t,~5,+Found_at_the_gate,@enter,~60")
        self.assertTrue(lines(self.caps, "listen")[0].startswith("433920000 "), lines(self.caps, "listen"))
        self.assertEqual(lines(self.caps, "note"), ["Found at the gate"])
        self.assertTrue(lines(copy, "listen")[0].startswith("868300000 "), lines(copy, "listen"))

    def test_import_export_and_group_delete(self):
        subghz = self.card / "sdcard" / "subghz"
        subghz.mkdir(parents=True)
        bits = "1010101010101010" + format(0xD5B35AD7, "032b")
        edges = [len(run.group(0)) * 833 * (1 if run.group(0)[0] == "1" else -1) for run in re.finditer("1+|0+", bits)]
        (subghz / "gate.sub").write_text(
            "Filetype: Flipper SubGhz RAW File\nVersion: 1\nFrequency: 433920000\n"
            "Preset: FuriHalSubGhzPresetOok650Async\nProtocol: RAW\nRAW_Data: "
            + " ".join(map(str, (edges + [-9000]) * 3)) + "\n", encoding="ascii")
        self.app("~20,+5,~3,+i,~30,@enter,~30,@enter,~200,+x,~80,"
                 "+g,~5,+Gate,@enter,~5,@down,+m,~8,@down,@enter,~60")
        have = captures(self.caps)
        self.assertEqual(len(have), 1, have)
        self.assertEqual([v[1] for v in have.values()], [1])
        only = next(iter(have))
        out = list((self.files / "exports").iterdir())
        self.assertEqual(len(out), 1)
        self.assertTrue(out[0].name.endswith("kHz-250k.complex16s"), out)
        self.assertEqual(out[0].stat().st_size, (self.caps / f"{only}.iq").stat().st_size)
        # exporting again writes a second file; deleting the group keeps its capture
        self.app("~60,+5,~3,@home,@down,+x,~80,@up,+d,~5,@down,@enter,~60")
        self.assertEqual(len(list((self.files / "exports").iterdir())), 2)
        self.assertEqual(lines(self.caps, "group"), [])
        self.assertEqual([(v[1]) for v in captures(self.caps).values()], [0])

    def test_finger_picks_rows_and_opens_nothing(self):
        # LISTEN upright: the rows are 36.. ; down on the first, moved to the third, lifted
        log = self.app("+1,~3,S10:36>12:38,~8,+n,~5,+Picked,@enter,~5,+*,~60", BURSTS, frames=80)
        names = {k: v[2] for k, v in captures(self.caps).items()}
        self.assertEqual(list(names), [2], log)
        self.assertTrue(names[2].endswith("Picked"), names)


if __name__ == "__main__":
    unittest.main()
