"""Studio's page as somebody uses it, in headless Edge: the start page, a first
app, a piece dragged on three screens, a recorded test, the check and a stuck
app, a recording on the air. No board, no window, everything on 127.0.0.1.

    python app-sdk/tests/test_studio_page.py [FOLDER for pictures]

Needs Windows, Edge, and the simulator (`lsdk sim` builds it).
"""
import base64
import json
import os
import shutil
import subprocess
import sys
import tempfile
import threading
import time
import unittest
import urllib.request
from pathlib import Path

SDK = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(SDK), str(SDK / "tests"), str(SDK / "studio"), str(SDK.parent / "bench" / "tools")]
import lsdk  # noqa: E402
import studio_shots  # noqa: E402

SHOTS = Path(sys.argv.pop()) if len(sys.argv) > 1 and not sys.argv[-1].startswith(("-", "Page")) else None
TMP = Path(tempfile.mkdtemp(prefix="lspage-"))
os.environ["LSDK_STUDIO_SETTINGS"] = str(TMP / "settings.json")


def no_board():
    """Studio looks for the desk bridge, then for a board on USB. A test reaches neither."""
    raise RuntimeError("no board in a test")


@unittest.skipUnless(lsdk.sim_is_dll() and Path(studio_shots.EDGE).is_file(), "Windows, Edge and the simulator")
class Page(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        import server
        cls.srv = server.serve(0, TMP / "apps")
        server.STUDIO.board.provider = no_board
        cls.url = "http://127.0.0.1:%d/" % cls.srv.server_address[1]
        threading.Thread(target=cls.srv.serve_forever, daemon=True).start()
        profile = TMP / "edge"
        profile.mkdir()
        studio_shots.end_with_me()
        cls.edge = subprocess.Popen([studio_shots.EDGE, "--headless=new", "--disable-gpu", "--no-first-run", "--mute-audio", "--remote-debugging-port=0",
                                     "--remote-allow-origins=*", "--user-data-dir=" + str(profile), "--window-size=1600,900", "--disable-renderer-backgrounding",
                                     "--disable-background-timer-throttling", cls.url], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        end = time.time() + 40
        page = None
        while not page and time.time() < end:
            time.sleep(0.4)
            try:
                port = (profile / "DevToolsActivePort").read_text().split()[0]
                page = next((t for t in json.load(urllib.request.urlopen("http://127.0.0.1:%s/json/list" % port, timeout=3))
                             if t["type"] == "page" and t["url"].startswith(cls.url)), None)
            except (OSError, ValueError, IndexError):
                pass
        cls.c = studio_shots.CDP(page["webSocketDebuggerUrl"])
        cls.c.call("Page.bringToFront")
        cls.c.call("Emulation.setFocusEmulationEnabled", enabled=True)
        cls.c.call("Emulation.setDeviceMetricsOverride", width=1600, height=900, deviceScaleFactor=1, mobile=False)
        cls.until("S.api && document.querySelectorAll('.card .pic').length")
        cls.js("window.errs = []; addEventListener('error', (e) => errs.push(e.message)); addEventListener('unhandledrejection', (e) => errs.push(String(e.reason && e.reason.stack || e.reason)));")

    @classmethod
    def tearDownClass(cls):
        try:
            cls.c.call("Browser.close")                          # Edge hands itself to another process: ending the one started here leaves it running
            cls.edge.wait(10)
        except Exception:                                        # noqa: BLE001 - it closed the line before it answered
            pass
        subprocess.run(["taskkill", "/T", "/F", "/PID", str(cls.edge.pid)], capture_output=True)
        import server
        server.STUDIO.stop_sides()
        server.STUDIO.sim.stop()
        cls.srv.shutdown()
        cls.srv.server_close()
        time.sleep(1)
        shutil.rmtree(TMP, ignore_errors=True)

    @classmethod
    def js(cls, code):
        return cls.c.js("(async () => {%s})()" % code)

    @classmethod
    def until(cls, what, wait=60):
        end = time.time() + wait
        while time.time() < end:
            got = cls.c.js("(() => { try { return (%s); } catch (e) { return null; } })()" % what)
            if got:
                return got
            time.sleep(0.25)
        raise AssertionError("never came: " + what)

    def shot(self, name):
        if SHOTS:
            SHOTS.mkdir(parents=True, exist_ok=True)
            self.c.shot(SHOTS / (name + ".png"))

    def source(self):
        return (TMP / "apps" / "first" / "main.c").read_text(encoding="utf-8")

    def mouse(self, kind, x, y, down=1):
        self.c.call("Input.dispatchMouseEvent", type=kind, x=x, y=y, button="left", buttons=down, clickCount=1)

    def edit(self, old, new):
        self.js("const v = panes.find((p) => p.view && p.path === 'main.c').view, d = v.state.doc.toString(), i = d.indexOf(%s);"
                "if (i < 0) throw new Error('not in the file'); v.dispatch({ changes: { from: i, to: i + %d, insert: %s } }); await saveAll(); await LIVE.swapping;"
                % (json.dumps(old), len(old), json.dumps(new)))

    def test_1_the_start_page_shows_every_template_running(self):
        self.assertEqual(self.js("return document.querySelectorAll('.card').length"), len(lsdk.TEMPLATE_INFO))
        self.until("[...document.querySelectorAll('.card .pic')].every((i) => i.complete && i.naturalWidth > 100)")
        self.assertEqual(self.js("return document.querySelectorAll('[title]').length"), 0)      # no hover hints
        self.assertEqual(self.until("$('chip-board') && $('chip-board').textContent"), "BOARD none")
        self.shot("start")

    def test_2_a_first_app_runs(self):
        self.js("await createApp('first', 'blank', true)")
        self.until("S.sim.running && S.sim.app === 'first'")
        self.assertEqual(self.js("return document.querySelectorAll('[title]').length"), 0)

    def test_3_a_word_dragged_on_one_screen_moves_in_the_c_and_on_all_three(self):
        self.js("setLayout(PRESETS.Screens, 'Screens'); return 1")
        self.assertTrue(self.js("""return [...document.querySelectorAll('.ttab, .ds-views, #ds-bar button')].filter((n) => n.offsetParent).every((n) => {
            const r = n.getBoundingClientRect(), t = document.elementFromPoint(r.left + r.width / 2, r.top + r.height / 2); return n === t || n.contains(t); })"""))
        self.js("run('design.open')")
        self.until("D.on && D.views.length === 3 && D.views.every((v) => v.area && v.calls.length > 4) && !D.busy")
        word = lambda: self.js("const v = D.views[0], b = v.over.getBoundingClientRect(), s = scaleOf(v);"              # noqa: E731
                               "return [b.left + s.l + (s.ax + 15.5) * s.cw, b.top + s.t + (s.ay + 2.5) * s.ch, s.cw]")
        x, y, cw = word()
        self.mouse("mousePressed", x, y)
        self.mouse("mouseReleased", x, y, 0)
        self.until("D.pick && D.pick.c.call === 'lap_put_str'")
        time.sleep(0.6)                                          # the piece's own row has opened: the screens are a little smaller
        self.assertEqual(self.js("return D.busy ? 1 : 0"), 0)
        self.assertIn('lap_put_str(13, 2, "my first app"', self.source())
        x, y, cw = word()
        self.mouse("mousePressed", x, y)
        for i in range(1, 7):
            self.mouse("mouseMoved", x + cw * 5 * i / 6, y)
            time.sleep(0.03)
        self.shot("drag")
        self.mouse("mouseReleased", x + cw * 5, y, 0)
        end = time.time() + 30
        while "lap_put_str(18, 2, \"my first app\"" not in self.source() and time.time() < end:
            time.sleep(0.2)
        self.assertIn("lap_put_str(18, 2, \"my first app\"", self.source())
        self.until("D.views.every((v) => v.calls.some((c) => c.rects.some((r) => r[0] === 18 && r[1] === 2)))")

        self.edit("    lap_hline(0, 6,", '    lap_printf(2, 21, LAP_UI_TEXT, "%d wide", w);\n    lap_hline(0, 6,')      # a header's own call is a piece too
        self.until("!D.busy && D.views.every((v) => v.calls.some((c) => c.call === 'lap_printf' && c.rects[0][0] === 2))")
        self.js("const c = D.views[0].calls.find((c) => c.call === 'lap_printf'); pickCall(c); await movePiece(['x', 'y'], 3, 1)")
        self.until("!D.busy && D.views.every((v) => v.calls.some((c) => c.call === 'lap_printf' && c.rects[0][0] === 5 && c.rects[0][1] === 22))")
        self.assertIn('lap_printf(5, 22, LAP_UI_TEXT, "%d wide", w);', self.source())

    def test_4_what_was_done_is_a_test_from_then_on(self):
        self.js("setLayout(PRESETS.Default, 'Default'); await recStart(); return 1")
        self.until("S.sim.running")
        time.sleep(1.5)
        for _ in range(2):
            self.js("await api('sim', { step: 'key=h' })")
            time.sleep(0.4)
        self.js("$('rec-name').value = 'two hellos'; await recKeep()")
        self.assertEqual(self.js("return [...PF.results.values()].map((r) => [r.name, r.ok])"), [["two hellos", True]])
        self.edit('"last one %us ago"', '"latest %us ago"')
        self.until("!PF.busy && PF.results.get('two hellos') && !PF.results.get('two hellos').ok")
        self.js("showPanel('tests'); PF.pick = 'two hellos'; drawTests()")
        self.assertTrue(self.js("return document.querySelectorAll('#test-diff mark').length > 1"))
        self.shot("test")
        self.edit('"latest %us ago"', '"last one %us ago"')
        self.until("!PF.busy && PF.results.get('two hellos').ok")

    def test_5_the_check_has_nothing_to_fix(self):
        self.js("await runCheck()")
        rows = self.js("return PF.rows")
        self.assertFalse([r for r in rows if r["level"] == "bad"], rows)
        api = next(r for r in rows if r["id"] == "api")          # a build asks for the lowest API that will do
        self.assertEqual((api["level"], api.get("fix")), ("ok", None), api)
        self.shot("check")

    def test_6_a_stuck_app_opens_on_its_line(self):
        self.js("runSim(); return 1")
        self.until("S.sim.running")
        time.sleep(2)
        self.edit("= lap_millis();", "= lap_millis();\n    for (volatile int spin = 1; spin; ) {}")
        self.js("step('key=h').catch(() => {}); return 1")
        self.until("/^stuck at main.c:/.test($('live-note').textContent)", 30)
        self.shot("stuck")
        self.edit("\n    for (volatile int spin = 1; spin; ) {}", "")
        self.until("S.sim.running && /new code|started/.test($('live-note').textContent)")
        self.assertEqual(self.js("return errs"), [])

    def test_7_a_recording_is_what_a_radio_app_hears(self):
        import test_air
        app = Path(lsdk.new_app("hears", "blank", TMP / "apps"))
        (app / "main.c").write_text(test_air.APP, encoding="utf-8")
        made = app.parent / "roof.cs16"
        test_air.tones(made, (30000, 8000))
        data = base64.b64encode(made.read_bytes()).decode()
        self.js("await openProject(%s); showPanel('air'); runSim(); return 1" % json.dumps(str(app)))
        self.until("S.sim.running && S.sim.path === P.path")
        self.js("const b = Uint8Array.from(atob('%s'), (c) => c.charCodeAt(0)); await airOpen([new File([b], 'roof.cs16')])" % data)
        self.assertIn("how many samples a second", self.js("return document.body.innerText"))
        self.js("const r = $('air-rate'), m = $('air-mhz'); r.value = '250'; r.dispatchEvent(new Event('change')); await new Promise((d) => setTimeout(d, 800));"
                "m.value = '100'; m.dispatchEvent(new Event('change'))")
        self.until("/listens at 100.024 MHz, 48 kS\\/s$/.test($('air-say').textContent)")
        self.assertTrue(self.js("return !!AIR.pic"))
        self.shot("air")
        self.js("const m = $('air-mhz'); for (const v of ['99', '433.92']) { m.value = v; m.dispatchEvent(new Event('change')); }")      # the second while the first is being set
        self.until("/outside the recording$/.test($('air-say').textContent)")
        self.assertEqual(self.js("return errs"), [])

    def test_9_a_calls_page_has_its_program_and_opens_it_as_an_app(self):
        have = self.js("await loadApi(); return Object.keys(apiData.programs)")
        self.assertIn("lap_heard", have)
        self.js("await showDoc('lap_map_draw')")
        self.assertIn("lap_map_draw(", self.js("return $('doc-view').querySelector('pre').textContent"))
        self.shot("program")
        self.js("$('doc-try').click()")
        self.until("S.sim.running && S.sim.app === 'try_map_draw'", 90)
        self.assertIn("lap_map_draw(", (TMP / "apps" / "try_map_draw" / "main.c").read_text(encoding="utf-8"))

    def test_8_of_several_boards_somebody_picks_one(self):
        import server
        side = server.STUDIO.board
        side.boards = lambda: {"port": side.port, "boards": [{"port": "COM901", "name": "one"}, {"port": "COM902", "name": "two"}]}
        side.describe = lambda: {"ok": True, "kind": "serial", "text": "USB serial " + side.port} if side.port else {"ok": False, "text": "2 boards on USB: name one"}
        self.js("await pollBoard()")
        self.assertEqual(self.js("return $('chip-board').textContent"), "BOARD pick one")
        x, y = self.js("const r = $('chip-board').getBoundingClientRect(); return [r.left + 20, r.top + 8]")
        self.mouse("mousePressed", x, y)
        self.mouse("mouseReleased", x, y, 0)
        self.until("[...document.querySelectorAll('.drop, .menu-drop, body > div')].some((n) => /COM902/.test(n.textContent))", 10)
        self.shot("boards")
        x, y = self.js("const n = [...document.querySelectorAll('body *')].filter((n) => /COM902/.test(n.textContent)).pop(), r = n.getBoundingClientRect(); return [r.left + 20, r.top + r.height / 2]")
        self.mouse("mousePressed", x, y)
        self.mouse("mouseReleased", x, y, 0)
        self.until("$('chip-board').textContent === 'BOARD USB COM902'", 10)
        self.assertEqual(self.js("return errs"), [])
        side.port = None


if __name__ == "__main__":
    unittest.main()
