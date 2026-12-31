"""Exercise the native RADIO pickers with synthetic receive bursts."""
import os
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

from test_signal_capture_path import CARD, cell


CASES = (
    ("mixrf", "+f,@enter,~10", 433_920_000, "+2"),
    ("labs", "@right,@right,@right,@enter,+d,+p", 910_525_000,
     "@right,@right,@right,@enter,+d"),
    ("rfsurvey", "+b,@down,@down,@down,@down,@enter,@down", 433_158_750, "+2,@down"),
    ("fox", "+t,+433.92,@enter,~10", 433_920_000, ""),
    ("experiments", "@right,@right,@enter", 403_410_000, None),
    ("subghz", "raw", 433_920_000, ""),
)


@unittest.skipUnless(os.environ.get("LS_PATH_SIM"), "set LS_PATH_SIM to the built lssim")
class NativeCaptureRoutes(unittest.TestCase):
    def setUp(self):
        self.exe = Path(os.environ["LS_PATH_SIM"]).resolve(strict=True)
        directory = tempfile.TemporaryDirectory(prefix="native-capture-")
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)
        self.env = {key: val for key, val in os.environ.items()
                    if not key.startswith(("LAPSIM", "LSSIM_"))}
        self.env.update(LAPSIM="dissect", LAPSIM_DUAL="1")

    def sim(self, app, script="", **extra):
        result = subprocess.run(
            [str(self.exe), app, "--no-tabs", "-A", "40", "-f", "5", "-d",
             "-x", script, "-o", str(self.root / "frame.bmp")],
            cwd=self.root, env=dict(self.env, **extra), capture_output=True,
            encoding="utf-8", errors="replace", timeout=30,
        )
        log = result.stdout + result.stderr
        self.assertEqual(result.returncode, 0, log[-3000:])
        self.assertNotIn("simulator contract:", log)
        self.assertNotRegex(log, r"simulator limit: (?:lap_tx_|lap_bits_send|lap_packet_send)")
        return log

    def radio(self, app, setup):
        if setup == "raw":
            setup = cell(self.sim(app), "RECORD RAW") + ",~10"
        return (setup + "," if setup else "") + "+r,~5"

    def test_selected_tunes_reach_dissect(self):
        for app, setup, hz, _ in CASES:
            with self.subTest(app=app):
                radio = self.radio(app, setup)
                first = self.sim(app, radio)
                if app == "rfsurvey":
                    self.assertIn("LORA SWEEP", first)
                    # The picker names the fitted radio. Check both sockets.
                    self.assertIn("SX1262 IQ", first)
                    lr = self.sim(app, radio, LSSIM_LORA="lr2021")
                    self.assertIn("LORA SWEEP", lr)
                    self.assertIn("LR2021 IQ", lr)
                    # Refusing a radio must reopen the same picker, including all extras.
                    radio += "," + cell(first, "Bluetooth") + ",~5"
                    first = self.sim(app, radio)
                    self.assertIn("LORA SWEEP", first)
                    self.assertIn("SX1262 IQ", first)
                if app == "fox":
                    self.assertIn("SIMULATED", first)
                if "DISSECT" not in first:
                    radio += ",@pgdn,~5"
                    first = self.sim(app, radio)
                if app == "rfsurvey":
                    self.assertIn("SIMULATED", first)
                capture = cell(first, "DISSECT")
                fixture = f"burst=ook,{hz / 1e6:.6f},1200,0,AAAAD5B35AD7"
                saved = self.sim(app, f"{radio},{capture},~180,+*,~20",
                                 LAPSIM_SCRIPT=f"80:{fixture};125:{fixture}")
                self.assertIn("capture kept on the card", saved)
                captures = list((self.root / CARD).glob("*.lsc"))
                self.assertEqual(len(captures), 1)
                data = captures[0].read_bytes()
                self.assertRegex(data[:4096], rb"(?m)^capture " + str(hz).encode() + rb" \d+ [1-9]\d* ")
                self.assertGreater(len(data), 4096)
                captures[0].unlink()

    def test_ineligible_views_leave_radio_choices_available(self):
        for app, _, _, setup in CASES:
            if setup is None:
                continue
            with self.subTest(app=app):
                radio = self.radio(app, setup)
                for suffix in ("", ",@pgdn,~5"):
                    screen = self.sim(app, radio + suffix)
                    self.assertRegex(screen, r"(?m)^\s*\d+\s+RADIO\s")
                    self.assertIsNone(re.search(r"(?m)^\s*\d+.*\bDISSECT\b", screen))

    def test_survey_simulated_extra_still_selects_sim(self):
        _, setup, _, _ = next(entry for entry in CASES if entry[0] == "rfsurvey")
        second_page = self.radio("rfsurvey", setup) + ",@pgdn,~5"
        survey = self.sim("rfsurvey", second_page)
        self.assertIn("DISSECT", survey)
        select_sim = cell(survey, "SIMULATED")
        reopened = self.sim("rfsurvey", f"{second_page},{select_sim},~5,+r,~5,@pgdn,~5")
        cell(reopened, "SIMULATED")
        self.assertNotIn("DISSECT", reopened)


if __name__ == "__main__":
    unittest.main()
