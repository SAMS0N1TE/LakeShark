"""Two apps open in Studio keep their own files, in headless Edge.

Studio 2.20.0 to 3.5.3 showed the other app's main.c after going back to an
app, and the next save, F5 or F7 wrote that text over the app's own file.

    python app-sdk/tests/test_studio_two_apps.py

Needs Windows, Edge, and the simulator (`lsdk sim` builds it). With
LSDK_SIM_AS_IS=1 the simulator in LSDK_SIM_BUILD is used as it is. With
LSDK_STUDIO_EXE=LakeShark.exe that packed program is tested instead of this
source; LSDK_TEST_LOCAL names a LOCALAPPDATA that has its two compilers.
"""
import json
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time
import unittest
import urllib.request
from pathlib import Path

SDK = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(SDK), str(SDK / "studio"), str(SDK.parent / "bench" / "tools")]
import lsdk  # noqa: E402
import studio_shots  # noqa: E402

TMP = Path(tempfile.mkdtemp(prefix="lstwo-"))
os.environ["LSDK_STUDIO_SETTINGS"] = str(TMP / "settings.json")
EXE = os.environ.get("LSDK_STUDIO_EXE")
SHOWN = "panes[0].view.state.doc.toString()"


def no_board():
    raise RuntimeError("no board in a test")


@unittest.skipUnless(os.name == "nt" and Path(studio_shots.EDGE).is_file(), "Windows and Edge")
class TwoApps(unittest.TestCase):
    port = 0

    def open_studio(self):
        """Studio's server and a browser with the profile it had before."""
        if EXE:
            return self.open_page(self.start_program())
        import server
        self.server = server
        self.srv = server.serve(self.port, TMP / "apps")
        type(self).port = self.srv.server_address[1]
        server.STUDIO.board.provider = no_board
        threading.Thread(target=self.srv.serve_forever, daemon=True).start()
        self.open_page("http://127.0.0.1:%d/" % self.port)

    def start_program(self):
        if not self.port:
            with socket.socket() as s:
                s.bind(("127.0.0.1", 0))
                type(self).port = s.getsockname()[1]
        env = dict(os.environ, USERPROFILE=str(TMP), LOCALAPPDATA=os.environ.get("LSDK_TEST_LOCAL") or str(TMP / "local"))
        studio_shots.end_with_me()
        self.program = subprocess.Popen([EXE, "--studio-only", "--port", str(self.port)], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        url, end = "http://127.0.0.1:%d/" % self.port, time.time() + 60
        while True:
            try:
                urllib.request.urlopen(url + "api/state", timeout=3).close()
                return url
            except OSError:
                self.assertLess(time.time(), end, "the program never answered")
                time.sleep(0.3)

    def open_page(self, url):
        profile = TMP / "edge"
        profile.mkdir(exist_ok=True)
        (profile / "DevToolsActivePort").unlink(missing_ok=True)
        studio_shots.end_with_me()
        self.edge = subprocess.Popen([studio_shots.EDGE, "--headless=new", "--disable-gpu", "--no-first-run", "--mute-audio", "--remote-debugging-port=0",
                                      "--remote-allow-origins=*", "--user-data-dir=" + str(profile), "--window-size=1600,900", url],
                                     stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        end, page = time.time() + 40, None
        while not page and time.time() < end:
            time.sleep(0.4)
            try:
                dev = (profile / "DevToolsActivePort").read_text().split()[0]
                page = next((t for t in json.load(urllib.request.urlopen("http://127.0.0.1:%s/json/list" % dev, timeout=3))
                             if t["type"] == "page" and t["url"].startswith(url)), None)
            except (OSError, ValueError, IndexError):
                pass
        self.assertIsNotNone(page, "the browser never opened Studio")
        self.c = studio_shots.CDP(page["webSocketDebuggerUrl"])
        self.c.call("Page.bringToFront")
        self.c.call("Emulation.setFocusEmulationEnabled", enabled=True)
        self.until("P || !$('start').hidden && document.querySelectorAll('.card').length")

    def close_studio(self):
        try:
            self.c.call("Browser.close")
            self.edge.wait(10)
        except Exception:                                        # noqa: BLE001 - it closed the line before it answered
            pass
        subprocess.run(["taskkill", "/T", "/F", "/PID", str(self.edge.pid)], capture_output=True)
        if EXE:
            subprocess.run(["taskkill", "/T", "/F", "/PID", str(self.program.pid)], capture_output=True)
            time.sleep(1)
            return
        self.server.STUDIO.sim.stop()
        self.srv.shutdown()
        self.srv.server_close()
        time.sleep(1)

    def setUp(self):
        self.apps = TMP / "Documents" / "LakeShark Apps" if EXE else TMP / "apps"
        self.apps.mkdir(parents=True, exist_ok=True)
        for name in ("one", "two"):
            shutil.rmtree(self.apps / name, ignore_errors=True)
            lsdk.new_app(name, "blank", self.apps, "t")
        shutil.rmtree(TMP / "edge", ignore_errors=True)          # nobody has been here before
        (TMP / "settings.json").unlink(missing_ok=True)
        self.text = self.disk()
        self.assertNotEqual(self.text["one"], self.text["two"])
        self.addCleanup(self.close_studio)
        self.open_studio()

    @classmethod
    def tearDownClass(cls):
        shutil.rmtree(TMP, ignore_errors=True)

    def js(self, code):
        return self.c.js("(async () => {%s})()" % code)

    def until(self, what, wait=60):
        end = time.time() + wait
        while time.time() < end:
            if self.c.js("(() => { try { return !!(%s); } catch (e) { return false; } })()" % what):
                return
            time.sleep(0.25)
        self.fail("never came: " + what)

    def disk(self):
        return {name: (self.apps / name / "main.c").read_text(encoding="utf-8") for name in ("one", "two")}

    def go(self, name):
        self.js("await openProject(%s); await new Promise((r) => setTimeout(r, 300));" % json.dumps(str(self.apps / name)))

    def key(self, name, code):
        for kind in ("rawKeyDown", "keyUp"):
            self.c.call("Input.dispatchKeyEvent", type=kind, key=name, code=name, windowsVirtualKeyCode=code)

    def same(self, name=None):
        front = self.js("return P.name")
        self.assertIn(front, (name, front if name is None else name))
        name = name or front
        self.assertTrue(self.js("return " + SHOWN) == self.text[name], "%s shows another app's text" % name)
        self.assertTrue(self.disk() == self.text, "a main.c on the disk changed")

    def test_each_app_shows_its_own_file(self):
        for name in ("one", "two", "one", "two"):
            self.go(name)
            self.same(name)

    def back_and_press(self, key, code, done):
        self.go("one")
        self.go("two")
        self.go("one")
        self.key(key, code)
        self.until(done, 120)
        self.assertTrue(self.disk() == self.text, key + " changed a main.c on the disk")

    def test_f7_after_coming_back(self):
        self.back_and_press("F7", 118, "P.built")

    def test_f5_after_coming_back(self):
        self.back_and_press("F5", 116, "S.sim.running && S.sim.app === 'one'")

    def test_studio_closed_with_both_open_and_opened_again(self):
        self.go("one")
        self.go("two")
        self.close_studio()
        self.assertTrue(self.disk() == self.text)
        self.open_studio()
        self.until("P && P.name === 'two' && projects.length === 2 && panes[0].view")
        time.sleep(0.5)
        for name in ("two", "one", "two", "one"):
            self.go(name)
            self.js("await saveAll();")
            self.same(name)

    def test_an_unsaved_change_stays_with_its_app(self):
        self.go("one")
        self.go("two")
        self.js("panes[0].view.dispatch({changes: {from: 0, insert: '/* mine */\\n'}}); openSplit('main.c'); await new Promise((r) => setTimeout(r, 300));")
        self.go("one")
        self.js("await saveAll();")
        self.same("one")
        self.go("two")
        self.js("await saveAll();")
        self.assertTrue(self.disk() == {"one": self.text["one"], "two": "/* mine */\n" + self.text["two"]})

    def test_a_failed_build_stays_with_its_app(self):
        self.go("one")
        self.js("panes[0].view.dispatch({changes: {from: 0, insert: 'nonsense;\\n'}}); window.done = 0; build().then(() => { window.done = 1; });")
        self.go("two")                                  # while one is still being built
        self.until("window.done")
        self.assertEqual(self.js("return [P.name, P.problems.length, !!P.built, $('st-problems').textContent, $('st-text').textContent];"),
                         ["two", 0, False, "x 0  ! 0", "one: build failed, 1 error(s)"])
        self.go("one")
        self.assertEqual(self.js("return [P.name, P.problems.length > 0, P.built.ok, $('st-text').textContent];"), ["one", True, False, ""])

    def test_two_quick_clicks(self):
        self.js("openProject(%s); await openProject(%s); await new Promise((r) => setTimeout(r, 800));"
                % (json.dumps(str(self.apps / "one")), json.dumps(str(self.apps / "two"))))
        self.js("await saveAll();")
        self.same()                                              # whichever came last
        for name in ("one", "two"):
            self.go(name)
            self.same(name)


if __name__ == "__main__":
    if os.environ.get("LSDK_SIM_AS_IS"):
        lsdk.sim_host = lambda app, say=print: None
    unittest.main()
