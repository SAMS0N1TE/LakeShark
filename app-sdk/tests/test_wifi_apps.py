"""WIFI WATCH and WIFI SURVEY over headless lssim (build lssim first; set
LS_BENCH_BUILD to its build folder). Every capture is generated here by
pcapng_gen: synthetic 802.11 with radiotap, nothing from the air."""
import os
from pathlib import Path
import re
import struct
import subprocess
import sys
import tempfile
import unittest
SDK = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(SDK))
sys.path.insert(0, str(Path(__file__).resolve().parent))
import lsdk
sys.path.insert(0, str(SDK / "tools"))
from wifi_survey_diff import compare as survey_diff, compare_channels
from pcapng_gen import Pcapng, mac, BCAST, beacon, probe_req, deauth, assoc_req, eapol_key, qos_data, hdr
BUILD = Path(os.environ.get('LS_BENCH_BUILD') or SDK.parent / 'bench/build')

AP = mac('02:aa:00:00:00:01')       # TEST-LakeNet, WPA2
TWIN = mac('02:ee:00:00:00:66')     # TEST-LakeNet again, open
HIDDEN = mac('02:aa:00:00:00:03')
CAFE = mac('02:aa:00:00:00:02')     # TEST-OpenCafe, open, channel 1
STA = mac('02:bb:00:00:00:10')
PHONE = mac('da:a1:19:00:00:01')    # locally administered: randomised
LAPTOP = mac('00:1b:63:00:00:02')   # global


def watch_capture():
    """Ten seconds of a channel with every kind of trouble WIFI WATCH looks for."""
    p = Pcapng()
    t = 1_000_000
    for i in range(10):                               # quiet start: two networks and a hidden one
        p.wifi(t + i * 102_400, beacon(AP, 'TEST-LakeNet', 6, 'wpa2', seq=i), ch=6, rssi=-48)
        p.wifi(t + i * 102_400 + 300, beacon(HIDDEN, 'TEST-Secret', 6, 'wpa2', seq=i, hidden=True), ch=6, rssi=-60)
        p.wifi(t + i * 102_400 + 600, beacon(CAFE, 'TEST-OpenCafe', 1, 'open', seq=i), ch=1, rssi=-70)
    t = 2_200_000
    p.wifi(t, probe_req(PHONE, '', seq=1), ch=6, rssi=-55)
    p.wifi(t + 1000, probe_req(PHONE, 'TEST-HomeNet', seq=2), ch=6, rssi=-55)
    p.wifi(t + 2000, probe_req(LAPTOP, 'TEST-Office', seq=3), ch=6, rssi=-62)
    p.wifi(t + 3000, probe_req(LAPTOP, 'TEST-Office', seq=4), ch=6, rssi=-62)
    # the hidden network answers a probe by name
    p.wifi(t + 10_000, beacon(HIDDEN, 'TEST-Secret', 6, 'wpa2', seq=20, probe_resp_to=LAPTOP), ch=6, rssi=-60)
    # a handshake, message 1 carrying a PMKID (test pattern)
    t = 2_500_000
    for m in (1, 2, 3, 4):
        p.wifi(t + m * 5000, eapol_key(m, AP, STA, pmkid=(m == 1), seq=40 + m), ch=6, rssi=-50)
    # an open twin of TEST-LakeNet
    t = 3_000_000
    for i in range(3):
        p.wifi(t + i * 102_400, beacon(TWIN, 'TEST-LakeNet', 6, 'open', seq=i), ch=6, rssi=-40)
    # a deauthentication burst: 25 frames in half a second, to everyone
    t = 3_500_000
    for i in range(25):
        p.wifi(t + i * 20_000, deauth(AP, BCAST, AP, reason=7, seq=100 + i), ch=6, rssi=-47)
    # a disassociation burst to one station
    t = 4_200_000
    for i in range(12):
        p.wifi(t + i * 30_000, deauth(AP, STA, AP, reason=8, seq=200 + i, disassoc=True), ch=6, rssi=-47)
    # a beacon flood: 60 made-up networks in two seconds
    t = 5_000_000
    for i in range(60):
        b = bytes([0x02, 0xf1, 0x00, 0x00, i // 256, i % 256])
        p.wifi(t + i * 33_000, beacon(b, 'TEST-Flood%02d' % i, 6, 'open', seq=i), ch=6, rssi=-65)
    # ordinary data afterwards
    for i in range(5):
        p.wifi(7_500_000 + i * 10_000, qos_data(STA, AP, AP, seq=300 + i), ch=6, rssi=-50)
    return p


def survey_capture():
    """Beacons on channels 1, 6 and 11 with traffic on 6, as hopping hears them."""
    p = Pcapng()
    t = 1_000_000
    for i in range(30):
        p.wifi(t + i * 100_000, beacon(AP, 'TEST-LakeNet', 6, 'wpa2', seq=i), ch=6, rssi=-48 - (i % 3))
        p.wifi(t + i * 100_000 + 200, beacon(CAFE, 'TEST-OpenCafe', 1, 'open', seq=i), ch=1, rssi=-71)
        p.wifi(t + i * 100_000 + 400, beacon(mac('02:aa:00:00:00:0b'), 'TEST-Library', 11, 'wpa3', seq=i), ch=11, rssi=-63)
        for k in range(4):
            p.wifi(t + i * 100_000 + 1000 + k * 300, qos_data(STA, AP, AP, n=600, seq=i * 4 + k), ch=6, rssi=-52, rate=108)
    return p


# A crowded block of flats: 30 access points over channels 1-13, most on
# 1, 6 and 11, a few on the channels between, from -38 to -90 dBm.
CROWD = [
    ('TEST-Attic', 1, -52), ('TEST-Bakery', 1, -64), ('TEST-Cellar', 1, -77), ('TEST-Dojo', 1, -86),
    ('TEST-Elm', 2, -81), ('TEST-Fern', 3, -70), ('TEST-Garage', 3, -88), ('TEST-Harbor', 4, -74),
    ('TEST-Igloo', 5, -83), ('TEST-Jasmine', 6, -38), ('TEST-Kiosk', 6, -55), ('TEST-Lantern', 6, -61),
    ('TEST-Maple', 6, -69), ('TEST-Nook', 6, -79), ('TEST-Oasis', 6, -90), ('TEST-Pier', 7, -66),
    ('TEST-Quarry', 8, -72), ('TEST-Raven', 8, -85), ('TEST-Studio', 9, -58), ('TEST-Tower', 10, -76),
    ('TEST-Umbra', 11, -44), ('TEST-Vault', 11, -57), ('TEST-Willow', 11, -63), ('TEST-Xylem', 11, -73),
    ('TEST-Yard', 11, -84), ('TEST-Zinc', 12, -68), ('TEST-Alcove', 12, -80), ('TEST-Brook', 13, -60),
    ('TEST-Cabin', 13, -75), ('TEST-Dune', 13, -89),
]


def crowd_capture():
    """CROWD's beacons, each AP a BSSID of its own, as hopping 1-13 hears them."""
    p = Pcapng()
    t = 1_000_000
    for i in range(12):
        for k, (name, ch, rssi) in enumerate(CROWD):
            b = bytes([0x02, 0xcc, 0x00, 0x00, 0x00, k + 1])
            p.wifi(t + i * 100_000 + k * 300, beacon(b, name, ch, ('wpa2', 'wpa3', 'open')[k % 3], seq=i), ch=ch, rssi=rssi - (i % 2))
    return p


def retry_capture(retry_indices=(1, 4, 6)):
    """Synthetic data, protected data and a management retry on two channels."""
    capture = Pcapng()
    for i in range(12):
        ch = 6 if i < 8 else 11
        frame = bytearray(qos_data(STA, AP, AP, n=60, seq=i))
        if i == 6:
            frame[1] |= 0x40
        if i in retry_indices:
            frame[1] |= 8
        capture.wifi(1_000_000+i*100_000,bytes(frame),ch=ch,rssi=-55)
    beacon_retry = bytearray(beacon(AP,"TEST-Retry",6,seq=20))
    beacon_retry[1] |= 8
    capture.wifi(2_200_000,bytes(beacon_retry),ch=6,rssi=-55)
    return capture


class WifiApps(unittest.TestCase):
    def run_app(self, app, script, capture=None, frames=120, grid=None, landscape=False, taps=None, **more):
        with tempfile.TemporaryDirectory(dir=BUILD) as d:
            env = dict(lsdk.host_env(), LAPSIM=app, LAPSIM_SCRIPT=script, LAPSIM_CONSENT='grant', LAPSIM_RADIO='none')
            env.update(more)
            for k in ('LAPSIM_DLL', 'LSSIM_FRAMES', 'LAPSIM_NFC', 'LAPSIM_HW', 'LAPSIM_CAPTURE', 'LSSIM_GRID'):
                if k not in more:
                    env.pop(k, None)
            if grid:
                env['LSSIM_GRID'] = grid
            if capture:
                path = Path(d) / 'capture.pcapng'
                capture.save(path)
                env['LAPSIM_CAPTURE'] = str(path)
            exe = BUILD / ('lssim.exe' if os.name == 'nt' else 'lssim')
            args = [str(exe), 'lap', '-A', '40', '-f', str(frames), '-d'] + (['-l'] if landscape else []) + (['-x', taps] if taps else [])
            run = subprocess.run(args, cwd=d, env=env, capture_output=True, text=True, errors='replace', timeout=120,
                                 creationflags=subprocess.CREATE_NO_WINDOW if os.name == 'nt' else 0)
            text = run.stdout + run.stderr
            self.assertEqual(run.returncode, 0, text)
            logs = {p.name: p.read_bytes().decode('utf-8', 'replace') for p in Path(d).glob('sdcard/**/*.csv')}
            return text, logs

    def test_energy_measures_names_the_free_channel_and_holds(self):
        # A steady carrier on 2437 MHz, 12 dB of jitter elsewhere: 6 is full, 1 or 11 is free.
        signal = '1:iorssi=-1040;2:ionoise=30;3:iorssif=2437,-610;900:key=h'
        for grid in ('52x70', '160x45', '45x32'):
            held, files = self.run_app('wifi_energy', signal, frames=930, grid=grid, LAPSIM_RADIO='sim')
            self.assertIn('HOLD', held)
            self.assertRegex(held, r'FREE: (1|11)\b')
            self.assertIn('CONSTANT', held)
            self.assertNotIn('dBFS', held)
            self.assertFalse(files)
        self.assertIn('CH 6  2437 MHz', self.run_app('wifi_energy', signal, frames=930, grid='52x70', LAPSIM_RADIO='sim')[0])

    def test_energy_tap_selects_a_channel(self):
        text, _ = self.run_app('wifi_energy', '', frames=130, grid='52x70', taps='~90,37:23,~5', LAPSIM_RADIO='sim')
        self.assertRegex(text, r'CH (9|10)  24(52|57) MHz')

    def test_energy_query_reads_last_complete_sweep(self):
        signal = ('3:ioburst=2437,-610,12;200:key=h;205:key=q;210:key=q;215:key=h;290:key=q')
        text, _ = self.run_app('wifi_energy', signal, frames=300, LAPSIM_RADIO='sim')
        records = re.findall(r'wifi_energy src=SIM state=(HOLD|LIVE) sweep=(\d+) drops=(\d+) '
                             r'ch=6 db10=-610 reads=([1-9]\d*) t_us=(\d+) width_us=1', text)
        self.assertEqual([r[0] for r in records], ['HOLD', 'HOLD', 'LIVE'], text)
        self.assertEqual(records[0], records[1])
        self.assertGreater(int(records[2][1]), int(records[0][1]))
        self.assertGreater(int(records[2][4]), int(records[0][4]))

    def test_energy_without_lr_receiver(self):
        text, files = self.run_app('wifi_energy', '65:key=q', grid='52x70')
        self.assertIn('LR2021 unavailable', text)
        self.assertIn('Needs the LR2021 in the LoRa socket.', text)
        self.assertIn('RETRY', text)
        self.assertRegex(text, r'wifi_energy src=LR2021 state=OFF sweep=0 drops=0 ch=6\s')
        self.assertFalse(files)

    # ---- WIFI WATCH ----------------------------------------------------
    def test_watch_requests_network_status_and_honors_denial(self):
        text, _ = self.run_app('wifi_watch', '', frames=3)
        self.assertIn('wifi_watch declared=0x07', text)
        text, files = self.run_app('wifi_watch', '', frames=3, LAPSIM_CONSENT='deny')
        self.assertIn('launch denied for wifi_watch', text)
        self.assertNotIn('[app wifi_watch]', text)
        self.assertFalse(files)

    def test_watch_raises_each_alert_and_logs_them(self):
        text, logs = self.run_app('wifi_watch', '1:key=2', watch_capture(), frames=260)
        self.assertRegex(text, r' ALERTS .*\n.* 2/7 ')           # the handheld's tab strip: name, then i/n
        self.assertNotIn('NOT LISTENING', text)
        self.assertEqual(len(logs), 1, text)
        log = next(iter(logs.values()))
        self.assertTrue(log.startswith('time,severity,kind,channel,source,target,detail\r\n'), log[:80])
        for kind in ('DEAUTH', 'DISASSOC', 'FLOOD', 'TWIN', 'HIDDEN', 'HANDSHAKE', 'PMKID'):
            self.assertIn(',' + kind + ',', log, kind)
        self.assertIn('Deauth burst to broadcast', log)
        self.assertIn('reason 7', log)
        self.assertIn('Evil twin? ""TEST-LakeNet"" open here, WPA2 on 02:aa:00:00:00:01', log)
        self.assertIn('Hidden network is ""TEST-Secret""', log)
        self.assertIn('02:aa:00:00:00:01,02:bb:00:00:00:10', log)   # handshake AP and station
        self.assertNotIn('0102030405060708', log.replace(':', ''))  # the PMKID pattern is never written

    def test_watch_counts_and_probe_table(self):
        text, _ = self.run_app('wifi_watch', '200:key=3', watch_capture(), frames=260)
        self.assertRegex(text, r' COUNTERS .*\n.* 3/7 ')
        self.assertRegex(text, r'Deauthentication +25 ')
        self.assertRegex(text, r'Disassociation +12 ')
        text, _ = self.run_app('wifi_watch', '200:key=6', watch_capture(), frames=260)
        self.assertIn('da:a1:19:00:00:01 R', text)               # randomised address flagged
        self.assertIn('00:1b:63:00:00:02  ', text)
        self.assertIn('"TEST-HomeNet" (any)', text)

    def test_watch_handshake_is_only_marked(self):
        text, _ = self.run_app('wifi_watch', '200:key=7', watch_capture(), frames=260)
        self.assertIn('M1234 PMKID', text)
        self.assertIn('Seen, not kept', text)

    def test_watch_without_transport_says_how(self):
        text, logs = self.run_app('wifi_watch', '', watch_capture(), frames=40, LAPSIM_CAPTURE_NO_TRANSPORT='1')
        self.assertIn('NOT LISTENING', text)
        self.assertIn('C6 monitor firmware', text)
        self.assertIn('SYSTEM > UPDATE > C6 RADIO FW', text)
        self.assertEqual(logs, {})

    def test_watch_on_a_network_falls_back_to_its_channel(self):
        text, _ = self.run_app('wifi_watch', '1:key=2', watch_capture(), frames=60, LAPSIM_CAPTURE_JOINED='1')
        self.assertIn('LINK ch', text)
        self.assertIn('network: watching its', text)

    def test_watch_desktop(self):
        text, _ = self.run_app('wifi_watch', '', watch_capture(), frames=260, grid='160x45')
        self.assertIn(' ALERTS ', text)
        self.assertIn(' HANDSHAKES 1 ', text)

    # ---- WIFI WATCH: alert delivery (LoRa mesh, sound, vibrate) ----------
    def run_watch(self, folder, script, capture, frames=260, taps=None, prefs=None):
        """WIFI WATCH in `folder`, which keeps sdcard/apps_data between runs.
        Returns the cell grid and console, and the mesh notices it handed over."""
        env = dict(lsdk.host_env(), LAPSIM='wifi_watch', LAPSIM_SCRIPT=script, LAPSIM_CONSENT='grant', LAPSIM_RADIO='none')
        for k in ('LAPSIM_DLL', 'LSSIM_FRAMES', 'LAPSIM_NFC', 'LAPSIM_HW', 'LSSIM_GRID'):
            env.pop(k, None)
        path = Path(folder) / 'capture.pcapng'
        capture.save(path)
        env['LAPSIM_CAPTURE'] = str(path)
        if prefs is not None:
            data = Path(folder) / 'sdcard' / 'apps_data' / 'wifi_watch'
            data.mkdir(parents=True, exist_ok=True)
            (data / 'alerts.cfg').write_bytes(prefs)
        exe = BUILD / ('lssim.exe' if os.name == 'nt' else 'lssim')
        args = [str(exe), 'lap', '-A', '40', '-f', str(frames), '-d'] + (['-x', taps] if taps else [])
        run = subprocess.run(args, cwd=folder, env=env, capture_output=True, text=True, errors='replace', timeout=120,
                             creationflags=subprocess.CREATE_NO_WINDOW if os.name == 'nt' else 0)
        text = run.stdout + run.stderr
        self.assertEqual(run.returncode, 0, text)
        return text, re.findall(r'\[app wifi_watch\] mesh ([^:]*): (.*)', text)

    @staticmethod
    def watch_prefs(mesh_to=0, min_sev=2, gap_min=10, per_hour=6, out=(0, 0, 3), speak=0, banner=0):
        """watch_prefs_t as main.c writes it (watch.h): 60 bytes, little endian."""
        b = struct.pack('<IHHBBHB3BBBBBBB17s20s', 0x31505757, 60, 1, mesh_to, min_sev, gap_min, per_hour, *out,
                        speak, banner, 0, 22, 7, 1, b'', b'')
        return b + b'\0' * (60 - len(b))

    def flood_capture(self):
        """Deauthentication bursts from three sources in three seconds, and the
        first source again after its ten seconds: four DEAUTH alerts."""
        p = Pcapng()
        for i in range(10):
            p.wifi(1_000_000 + i * 102_400, beacon(AP, 'TEST-LakeNet', 6, 'wpa2', seq=i), ch=6, rssi=-48)
        for n, (t, src) in enumerate(((2_000_000, AP), (3_000_000, CAFE), (4_000_000, HIDDEN), (15_000_000, AP))):
            for i in range(15):
                p.wifi(t + i * 20_000, deauth(src, BCAST, src, reason=7, seq=n * 100 + i), ch=6, rssi=-47)
        return p

    def test_watch_mesh_off_sends_nothing(self):
        with tempfile.TemporaryDirectory(dir=BUILD) as d:
            text, sent = self.run_watch(d, '0:mesh', watch_capture())        # a mesh, armed: still nothing
            self.assertEqual(sent, [], text)
            self.assertIn('ALERTS', text)
            text, sent = self.run_watch(d, '0:mesh;200:key=t', watch_capture())
            self.assertEqual(sent, [], text)
            self.assertIn('LoRa off', text)                            # TEST says so and sends nothing

    def test_watch_mesh_rate_limit_and_coalesce(self):
        with tempfile.TemporaryDirectory(dir=BUILD) as d:
            # channel 1, alerts only, one per kind a minute: 70 s of a deauthentication flood
            text, sent = self.run_watch(d, '0:mesh', self.flood_capture(), frames=1750, prefs=self.watch_prefs(mesh_to=2, gap_min=1, per_hour=30))
            deauth_sent = [m for dest, m in sent if ' DEAUTH' in m]
            self.assertEqual(len(deauth_sent), 2, sent)                # four alerts, two notices
            self.assertRegex(deauth_sent[0], r'^WIFI WATCH DEAUTH ch6 12:00$')
            self.assertRegex(deauth_sent[1], r'^WIFI WATCH DEAUTH x3 ch6 12:00$')   # the newest stands for three
            self.assertTrue(all(dest == 'CH1 (open)' for dest, _ in sent), sent)
            self.assertTrue(all(len(m) <= 150 for _, m in sent))
            # the hourly cap: one notice an hour in all, whatever the kinds
            text, sent = self.run_watch(d, '0:mesh', watch_capture(), prefs=self.watch_prefs(mesh_to=1, gap_min=1, per_hour=1))
            self.assertEqual(len(sent), 1, sent)
            self.assertEqual(sent[0][0], 'CH0 public')
            self.assertNotRegex(sent[0][1], r'TEST-|(?:[0-9a-fA-F]{2}:){3}')

    def test_watch_mesh_says_why_it_cannot_send(self):
        with tempfile.TemporaryDirectory(dir=BUILD) as d:
            down = ';'.join('%d:key=@down' % f for f in range(201, 251))
            text, sent = self.run_watch(d, '200:key=3;' + down, watch_capture(), frames=270, prefs=self.watch_prefs(mesh_to=2))
            self.assertEqual(sent, [])                                  # no mesh in this simulator run
            self.assertIn('no LoRa mesh', text)
            self.assertIn('held', text)                                # the alerts wait for it

    def test_watch_options_persist(self):
        with tempfile.TemporaryDirectory(dir=BUILD) as d:
            # MORE > ALERT OPTIONS (o), LORA MESH > SEND TO > CH0 PUBLIC
            lora = '~3,5:67,~3'
            text, _ = self.run_watch(d, '0:mesh;200:key=o', watch_capture(), taps=lora + ',31:63,~3,31:63,~3')
            self.assertIn('WIFI WATCH > LORA MESH', text)
            self.assertRegex(text, r'\|\| +SEND TO +\|\|[^\n]*\n *\d+ \|[^|]*\|\| *CH0 PUBLIC *\|')
            cfg = Path(d) / 'sdcard' / 'apps_data' / 'wifi_watch' / 'alerts.cfg'
            self.assertTrue(cfg.exists())
            self.assertEqual(cfg.read_bytes()[8], 1)                   # mesh_to: MESH_CH0
            # a new session reads it back, and sends there
            text, sent = self.run_watch(d, '0:mesh;200:key=o', watch_capture(), taps=lora)
            self.assertIn('WIFI WATCH > LORA MESH', text)
            self.assertRegex(text, r'\|\| +SEND TO +\|\|[^\n]*\n *\d+ \|[^|]*\|\| *CH0 PUBLIC *\|')
            self.assertTrue(sent and all(dest == 'CH0 public' for dest, _ in sent), sent)

    def test_watch_test_alert_runs_each_output(self):
        with tempfile.TemporaryDirectory(dir=BUILD) as d:
            text, sent = self.run_watch(d, '0:mesh;200:key=t', watch_capture(),
                                        prefs=self.watch_prefs(mesh_to=3, min_sev=2, out=(0, 0, 3), speak=1))
            self.assertIn(('CH2 (open)', 'WIFI WATCH TEST ch6 12:00'), sent)
            self.assertIn('lap_say: Wi-Fi watch test alert', text)
            self.assertRegex(text, r'test: sound, no motor, spoken, LoRa: sent to CH2')   # the simulator has no motor
            self.assertIn('{x}', text)                                 # and the header says so

    def test_watch_guards_my_network(self):
        p = Pcapng()
        down = lambda sta, n: hdr(0x88, sta, AP, AP, n, fc1=0x42) + bytes(42)
        for i in range(110):
            p.wifi(1_000_000 + i * 100_000, beacon(AP, 'TEST-LakeNet', 6, 'wpa2', seq=i), ch=6, rssi=-48)
            p.wifi(1_000_200 + i * 100_000, beacon(CAFE, 'TEST-OpenCafe', 1, 'open', seq=i), ch=1, rssi=-70)
            p.wifi(1_000_400 + i * 100_000, down(STA, i), ch=6, rssi=-48)
            if i >= 60:
                p.wifi(1_000_600 + i * 100_000, down(LAPTOP, i), ch=6, rssi=-48)
        with tempfile.TemporaryDirectory(dir=BUILD) as d:
            # With network access the app starts on the connected network.
            # Change it to the strongest name before accepting known devices.
            current, _ = self.run_watch(d, '', p, frames=30)
            self.assertIn('SIM WLAN', current)
            text, _ = self.run_watch(d, '15:key=m;18:dialogpick=0;40:key=k;90:key=m;95:dialogpick=1', p, frames=260)
            self.assertRegex(text, r'TEST-LakeNet +\*1 NOT YOURS\*')
            self.assertRegex(text, r'!00:00:02 ')
            self.assertRegex(text, r'\| 00:00:10 ')
            self.assertNotIn('OpenCafe', text)
            log = ''.join(f.read_text() for f in Path(d).glob('sdcard/wifi_watch/*.csv'))
            self.assertEqual(log.count('NEW DEV'), 1, log)
            self.assertIn('00:1b:63:00:00:02', log)
            # opened again: the same network, and the stranger is still one
            text, _ = self.run_watch(d, '', p, frames=30)
            self.assertRegex(text, r'TEST-LakeNet +\*1 NOT YOURS\*')

    def test_watch_content_taps_never_open_the_menus(self):
        # "Touching in probes opens the settings": a tap in a tab's list must not
        # fall through to the board, which turns an unused tap into ENTER (MORE).
        # -x taps run from the first frame: pick the tab at frame 1, tap once
        # into its list (rows 27-48 are the band the board would make ENTER)
        # after the alerts are in, and look at the very next frames.
        for tab in range(1, 8):
            for at in ('20:40', '8:30', '45:46'):
                with tempfile.TemporaryDirectory(dir=BUILD) as d:
                    text, _ = self.run_watch(d, '1:key=%d' % tab, watch_capture(), frames=160, taps='~150,%s,~3' % at)
                    self.assertNotIn('CHOOSE', text, 'tab %d tap %s' % (tab, at))
                    self.assertNotIn('OPTIONS-', text, 'tab %d tap %s' % (tab, at))
                    self.assertRegex(text, r' %d/7 ' % tab)            # still on its tab

    # ---- WIFI SURVEY ---------------------------------------------------
    def test_survey_lists_scan_and_beacons(self):
        text, _ = self.run_app('wifi_survey', '5:wifi=8', survey_capture(), frames=150)
        self.assertIn('TEST-LakeNet', text)
        self.assertIn('02:aa:00:00:00:01', text)                 # BSSID from its beacons
        self.assertIn('WPA3', text)
        self.assertIn('TEST-Printer', text)                      # from the scan only

    def test_survey_channels_and_traffic(self):
        text, _ = self.run_app('wifi_survey', '5:wifi=8;140:key=3', survey_capture(), frames=150)
        self.assertIn('3/6', text)                               # the < CHANNELS > strip
        self.assertIn('+- CHANNELS -', text)                      # its panel, the name on the rule
        # the plot fills the first page; DOWN pages to the tables under it
        text, _ = self.run_app('wifi_survey', '5:wifi=8;140:key=3', survey_capture(), frames=150, taps='22:66')
        self.assertIn('5 GHz', text)                             # TEST-Home5G on 36
        text, _ = self.run_app('wifi_survey', '5:wifi=8;140:key=4', survey_capture(), frames=150)
        self.assertIn('4/6', text)
        self.assertIn('+- TRAFFIC ', text)
        self.assertRegex(text, r' 6 +1\d\d ')                    # 120 data + beacons heard on channel 6

    def test_survey_data_retries_follow_observed_channel(self):
        import csv
        import io
        capture = retry_capture()
        text, logs = self.run_app('wifi_survey', '85:key=4;100:key=w', capture, frames=140)
        self.assertRegex(text, r'6 +9 +37.5%')
        self.assertRegex(text, r'11 +4 +0%')
        raw = next(v for k,v in logs.items() if k.endswith('-channels.csv'))
        rows = {int(r['channel']):r for r in csv.DictReader(io.StringIO(raw))}
        for ch, expected in ((6,(8,3)), (11,(4,0)), (1,(0,0))):
            self.assertEqual(tuple(int(rows[ch][k]) for k in ('data_frames','data_retries')), expected)

    def test_survey_rooms_before_and_after(self):
        # two access points of one name; the second is moved closer after 20 s
        p = Pcapng()
        for i in range(350):
            p.wifi(1_000_000 + i * 100_000, beacon(AP, 'TEST-LakeNet', 6, 'wpa2', seq=i), ch=6, rssi=-78 + i % 3)
            p.wifi(1_000_300 + i * 100_000, beacon(HIDDEN, 'TEST-LakeNet', 11, 'wpa2', seq=i), ch=11, rssi=-85 + i % 3 if i < 200 else -56 + i % 3)
            p.wifi(1_000_600 + i * 100_000, beacon(CAFE, 'TEST-OpenCafe', 1, 'open', seq=i), ch=1, rssi=-40)
        script = '30:key=2;40:key=m;44:dialogpick=0;48:dialogpick=1;60:key=n;64:dialogpick=2;540:key=n;870:key=w'
        text, logs = self.run_app('wifi_survey', script, p, frames=880)
        self.assertRegex(text, r'\| TEST-LakeNet ')
        self.assertRegex(text, r'BEDROOM +-7[678] +-5[456] +FULL +\+2[123]')      # -77 from one, then -55 from the other
        self.assertRegex(text, r'A 02:aa:00:00:00:01 +ch6 +best in 0 of 1')
        self.assertRegex(text, r'B 02:aa:00:00:00:03 +ch11 +best in 1 of 1')
        self.assertNotRegex(text, r'\| TEST-OpenCafe')
        rooms = logs[[n for n in logs if n.endswith('-rooms.csv')][0]]
        self.assertRegex(rooms, r'TEST-LakeNet,BEDROOM,B,02:aa:00:00:00:03,11,-5\d,-8\d\r\n')

    def test_survey_history_and_csv(self):
        text, logs = self.run_app('wifi_survey', '5:wifi=8;30:wifiwalk=3;60:wifiwalk=3;90:key=5;120:key=w', survey_capture(), frames=150)
        self.assertIn('5/6', text)
        self.assertIn('+- HISTORY -', text)
        names = sorted(logs)
        self.assertEqual(len(names), 2, names)
        aps = logs[[n for n in names if n.endswith('-aps.csv')][0]]
        chans = logs[[n for n in names if n.endswith('-channels.csv')][0]]
        self.assertTrue(aps.startswith('ssid,bssid,channel,band,rssi,rssi_min,rssi_max,security,heard_by,first_s,last_s\r\n'), aps[:100])
        self.assertIn('TEST-LakeNet,02:aa:00:00:00:01,6,2.4,', aps)
        self.assertIn('TEST-Home5G,,36,5,', aps)
        self.assertTrue(chans.startswith('channel,mhz,aps,strongest_dbm,frames,airtime_ms,listened_ms,busy_percent,data_frames,data_retries\r\n'), chans[:100])

    def test_ap_drift_and_light_airtime_from_beacons(self):
        address = "02:aa:00:00:00:01"
        exports = []
        for ch, sec, rssi in ((6, "wpa2", -62), (11, "wpa3", -54)):
            capture = Pcapng()
            for i in range(15):
                capture.wifi(1_000_000 + 102_400 * i, beacon(AP, "TEST-LakeBench", ch, sec, seq=i),
                             ch=ch, rssi=rssi)
            text, logs = self.run_app("wifi_survey", "100:key=4;120:key=w", capture, frames=160)
            if ch == 6:
                self.assertRegex(text, r" 6 +15 +- +[0-9]+ +[0-9]+ +0\.[1-9]%")
            exports.append(next(data for name, data in logs.items() if name.endswith("-aps.csv")))
        with tempfile.TemporaryDirectory() as tmp:
            paths = [Path(tmp) / f"{i}.csv" for i in range(2)]
            for path, data in zip(paths, exports):
                path.write_text(data)
            result = survey_diff(*paths, address)
            self.assertEqual(result["changed_fields"], {"channel": [6, 11], "security": ["WPA2", "WPA3"]})
            self.assertEqual(result["latest_rssi_delta_db"], 8)
            self.assertEqual(survey_diff(*paths, "02:00:00:00:aa:ff")["status"], "missing from both surveys")

    def test_silent_5ghz_window_survives_csv_export(self):
        capture = Pcapng()
        capture.wifi(1_000_000, beacon(AP, "TEST-Quiet", 36), ch=36)
        # Clear after the beacon, then record the silent dwell on the tuned channel.
        text, logs = self.run_app("wifi_survey", "30:key=m;32:dialogpick=5;100:key=w",
                                  capture, frames=140)
        channels = next(data for name, data in logs.items() if name.endswith("-channels.csv"))
        self.assertRegex(channels, r"(?m)^36,5180,0,,0,0,[1-9][0-9]*,0")

    def test_channel_coverage_preserves_missing_and_zero_dwell(self):
        header = "channel,mhz,frames,airtime_ms,listened_ms\n"
        with tempfile.TemporaryDirectory() as tmp:
            a, b = Path(tmp) / "before.csv", Path(tmp) / "after.csv"
            a.write_text(header + "6,2437,10,8,2000\n11,2462,4,2,0\n36,5180,0,0,4000\n")
            b.write_text(header + "6,2437,0,0,500\n11,2462,2,1,1000\n")
            active, untimed, missing = compare_channels(a, b)
            self.assertEqual(active["delta_frames_per_s"], -5)
            self.assertEqual(active["current"]["frames_per_s"], 0)
            self.assertEqual(untimed["baseline"]["frames"], 4)
            self.assertIsNone(untimed["baseline"]["frames_per_s"])
            self.assertIsNone(untimed["delta_frames_per_s"])
            self.assertIsNone(missing["current"])
            self.assertIsNone(missing["delta_frames_per_s"])
            b.write_text(header + "6,2437,0,0,0\n6,2437,0,0,0\n")
            with self.assertRaisesRegex(ValueError, "duplicate"):
                compare_channels(a, b)

    def test_retry_diff_preserves_unmeasured_and_legacy_counts(self):
        with tempfile.TemporaryDirectory() as path:
            a,b = Path(path)/"a.csv",Path(path)/"b.csv"
            header = "channel,mhz,frames,airtime_ms,listened_ms"
            new_header = header+",data_frames,data_retries\n"
            a.write_text(header+"\n6,2437,12,1,3000\n")
            b.write_text(new_header+"6,2437,9,1,2500,8,3\n")
            row, = compare_channels(a,b)
            self.assertIsNone(row["baseline"]["data_frames"])
            self.assertIsNone(row["delta_data_retry_percentage_points"])
            a.write_text(new_header+"6,2437,8,1,3000,8,0\n")
            row, = compare_channels(a,b)
            self.assertEqual(row["delta_data_retry_percentage_points"], 37.5)
            a.write_text(new_header+"6,2437,1,1,3000,0,0\n")
            row, = compare_channels(a,b)
            self.assertIsNone(row["baseline"]["data_retry_percent"])
            self.assertIsNone(row["delta_data_retry_percentage_points"])
            b.write_text(new_header+"6,2437,9,1,2500,2,3\n")
            with self.assertRaisesRegex(ValueError,"inconsistent retry"):
                compare_channels(a,b)

    def test_survey_without_capture_still_scans(self):
        text, _ = self.run_app('wifi_survey', '5:wifi=8;100:key=4', survey_capture(), frames=110, LAPSIM_CAPTURE_NO_TRANSPORT='1')
        self.assertIn('SYSTEM > UPDATE > C6 RADIO FW', text)
        text, _ = self.run_app('wifi_survey', '5:wifi=8', survey_capture(), frames=60, LAPSIM_CAPTURE_NO_TRANSPORT='1')
        self.assertIn('TEST-LakeNet', text)

    def test_survey_desktop(self):
        text, _ = self.run_app('wifi_survey', '5:wifi=8', survey_capture(), frames=150, grid='160x45')
        self.assertIn('BSSID', text)
        self.assertIn('Security', text)

    # ---- WIFI SURVEY: RECORD, the survey recorder that was LINK's ---------
    WIGLE_HEAD = ('MAC,SSID,AuthMode,FirstSeen,Channel,Frequency,RSSI,CurrentLatitude,CurrentLongitude,'
                  'AltitudeMeters,AccuracyMeters,RCOIs,MfgrId,Type\n')

    def sessions(self, logs):
        return {n: v for n, v in logs.items() if re.fullmatch(r'\d{8}_\d{6}(_\d{3})?\.csv', n)}

    def test_record_writes_wigle_rows_and_summary(self):
        script = '2:gpsfix=-34.6,-58.4,25;3:key=6;4:key=r;150:key=r'
        text, logs = self.run_app('wifi_survey', script, crowd_capture(), frames=260, LAPSIM_HW='wifi,ble,gps,sd')
        self.assertIn('6/6', text)
        self.assertIn('Session saved', text)
        found = self.sessions(logs)
        self.assertEqual(len(found), 1, sorted(logs))
        name, rows = next(iter(found.items()))
        self.assertTrue(rows.startswith('WigleWifi-1.6,appRelease=wifi_survey-'), rows[:80])
        self.assertIn('\n' + self.WIGLE_HEAD, rows)
        self.assertRegex(rows, r'\n02:cc:00:00:00:0a,"TEST-Jasmine",\[WPA2-PSK-CCMP\]\[ESS\],2026-10-23 12:00:\d\d,6,2437,-3\d,'
                               r'-34\.6000000,-58\.4000000,25\.0,5\.0,,,WIFI\n')
        self.assertRegex(rows, r'\n02:cc:00:00:00:0b,"TEST-Kiosk",\[WPA3-SAE-CCMP\]\[ESS\],')
        self.assertRegex(rows, r'\n06:05:04:03:02:01,"",\[BLE\],2026-10-23 12:00:\d\d,0,0,-\d+,-34\.6000000,')
        summary = logs[name[:-4] + '_summary.csv']
        self.assertTrue(summary.startswith('MAC,Type,AddressType,SSID,Samples,EstimatedLatitude,EstimatedLongitude,Weight\n'))
        self.assertRegex(summary, r'\n02:cc:00:00:00:0a,WIFI,0,"TEST-Jasmine",\d+,-34\.6000000,-58\.4000000,')
        self.assertIn('\n06:05:04:03:02:01,BLE,0,"",', summary)

    def test_record_needs_a_fix_or_says_why(self):
        text, logs = self.run_app('wifi_survey', '3:key=6;4:key=r', survey_capture(), frames=40)
        self.assertIn('no GPS here: turn ONLY GPS FIX off', text)
        self.assertFalse(self.sessions(logs))
        # ONLY GPS FIX off (MORE on RECORD, its fourth row): rows without a position, a scan alone is not one
        script = '3:key=6;4:key=m;6:dialogpick=3;8:dialogcancel;10:key=r;120:key=r'
        text, logs = self.run_app('wifi_survey', '1:wifi=8;' + script, survey_capture(), frames=200)
        found = self.sessions(logs)
        self.assertEqual(len(found), 1, sorted(logs))
        rows = next(iter(found.values()))
        self.assertRegex(rows, r'\n02:aa:00:00:00:01,"TEST-LakeNet",\[WPA2-PSK-CCMP\]\[ESS\],2026-10-23 12:00:\d\d,6,2437,-\d+,,,,,,,WIFI\n')
        self.assertRegex(rows, r'\n02:aa:00:00:00:0b,"TEST-Library",\[WPA3-SAE-CCMP\]\[ESS\],')
        self.assertNotIn('TEST-Printer', rows)                   # heard by scan only: no BSSID, no row

    def test_record_keeps_going_behind_home(self):
        script = '2:gpsfix=-34.6,-58.4,25;3:key=6;4:key=r;40:hide;100:services;120:show'
        for busy in ({}, {'LAPSIM_STALL': '45'}):               # and on a PC that holds every tick 45 ms
            text, _ = self.run_app('wifi_survey', script, crowd_capture(), frames=160, LAPSIM_HW='wifi,ble,gps,sd', **busy)
            m = re.search(r'service id=wifi_survey shown=0 ticks=(\d+)', text)
            self.assertTrue(m and int(m.group(1)) > 0, text[-2000:])  # the tick ran with the screen closed
            self.assertIn('+- RECORD LIVE', text)                # reopened on RECORD, still recording
            self.assertIn('Keeps recording behind HOME', text)

    def test_record_landscape_and_desk(self):
        script = '2:gpsfix=-34.6,-58.4,25;3:key=6;4:key=r'
        text, _ = self.run_app('wifi_survey', script, crowd_capture(), frames=60, landscape=True, LAPSIM_HW='wifi,ble,gps,sd')
        self.assertIn('WI-FI APs', text)
        self.assertRegex(text, r'REC 00:00:0\d')
        text, _ = self.run_app('wifi_survey', script, crowd_capture(), frames=60, grid='160x45', LAPSIM_HW='wifi,ble,gps,sd')
        self.assertRegex(text, r'NAME +ADDRESS +SECURITY +SIGNAL')
        self.assertRegex(text, r'W TEST-Jasmine +02:cc:00:00:00:0a WPA2 ch6 +-3\d dBm GPS')

    # ---- WIFI SURVEY: the CHANNELS plot with a crowd ---------------------
    # Screen rows in the -d dump: the board's own bar takes the top rows, the
    # app's below; in portrait the plot runs from row 22 to its axis.
    def plot_labels(self, text):
        """The names on the plot: (row, first column, text) for each, from
        the row under the '2.4 GHz' line down to the axis."""
        rows = text.splitlines()
        start = next(i for i, r in enumerate(rows) if '2.4 GHz' in r)
        end = next(i for i in range(start, len(rows)) if re.search(r'-{20,}', rows[i]))
        out = []
        for i in range(start + 1, end):
            body = rows[i][4:] if len(rows[i]) > 4 else ''
            if '>' in body[:4] and ' ch ' in body:
                continue                                          # the picked AP's line
            for m in re.finditer(r'(TEST-[A-Za-z]*)( -\d+)?', body):
                out.append((i, m.start(), m.group(0)))
        return out

    def assert_labels_readable(self, labels, least, most):
        names = [n for n, _, _ in CROWD]
        self.assertGreaterEqual(len(labels), least, labels)
        self.assertLessEqual(len(labels), most, labels)
        for _, _, t in labels:                                   # never one name over another
            self.assertTrue(any(n.startswith(t.split(' ')[0]) for n in names), t)
        for a in labels:
            for b in labels:
                if a is b or abs(a[0] - b[0]) > 1:
                    continue
                apart = a[1] + len(a[2]) < b[1] or b[1] + len(b[2]) < a[1]
                self.assertTrue(apart, (a, b))                   # a column between, a row above or below

    def test_survey_channels_crowded_portrait(self):
        text, _ = self.run_app('wifi_survey', '140:key=3', crowd_capture(), frames=160)
        self.assertIn('3/6', text)
        self.assertIn('+- CHANNELS -', text)
        self.assertRegex(text, r'2\.4 GHz +\.ALL\. ch 1-13')
        self.assertIn('> TEST-Jasmine  ch 6  -', text)            # the AP picked on ACCESS POINTS
        labels = self.plot_labels(text)
        self.assert_labels_readable(labels, 3, 8)
        self.assertTrue(any(t.startswith('TEST-Jasm') for _, _, t in labels), labels)
        rows = text.splitlines()
        top = next(i for i, r in enumerate(rows) if '2.4 GHz' in r)
        axis = next(i for i in range(top, len(rows)) if re.search(r'-{20,}', rows[i]))
        self.assertGreaterEqual(axis - top - 2, 30)              # a tall plot: 30+ rows
        text, _ = self.run_app('wifi_survey', '140:key=3', crowd_capture(), frames=160, taps='22:66')
        self.assertRegex(text, r'\| +6 +6 +\d+ +-[34]\d')       # a page down: the per-channel table is still there

    def test_survey_channels_crowded_landscape(self):
        text, _ = self.run_app('wifi_survey', '140:key=3', crowd_capture(), frames=160, landscape=True)
        self.assertIn('+- CHANNELS -', text)
        labels = self.plot_labels(text)
        self.assert_labels_readable(labels, 5, 12)
        self.assertTrue(any(re.fullmatch(r'TEST-Jasmine -\d+', t) for _, _, t in labels), labels)

    def test_survey_channels_zoom_and_pan(self):
        script = '140:key=3;150:key=z'
        text, _ = self.run_app('wifi_survey', script, crowd_capture(), frames=160)
        self.assertRegex(text, r'\*ZOOM\* x2 ch 3-11')           # centred on the middle of 1-13
        self.assertRegex(text, r'\[=+\]')                       # where the view sits
        self.assert_labels_readable(self.plot_labels(text), 3, 8)
        # a drag right on the plot brings the lower channels in; its swipe is not a tab change
        text, _ = self.run_app('wifi_survey', script, crowd_capture(), frames=160, taps='S15:40>40:40')
        self.assertIn('3/6', text)
        self.assertRegex(text, r'x2 ch 1-[67] ')
        self.assertRegex(text, r'\n +\d+ \| +1 +2 +3 +4 +5 +6 ')     # the numbers follow
        # a drag left, the higher ones
        text, _ = self.run_app('wifi_survey', script, crowd_capture(), frames=160, taps='S40:40>10:40')
        self.assertIn('3/6', text)
        self.assertRegex(text, r'x2 ch 7-13 ')
        # a sideways swipe off the plot still changes tabs, and a vertical drag on it scrolls
        text, _ = self.run_app('wifi_survey', script, crowd_capture(), frames=160, taps='S40:61>10:61')
        self.assertIn('4/6', text)
        text, _ = self.run_app('wifi_survey', script, crowd_capture(), frames=160, taps='S25:50>25:30')
        self.assertIn('3/6', text)
        self.assertNotIn('*ZOOM* x2', text)                      # scrolled past the top of the tab
        # at ALL there is nothing to pan: the swipe changes tabs as anywhere else
        text, _ = self.run_app('wifi_survey', '140:key=3', crowd_capture(), frames=160, taps='S40:40>10:40')
        self.assertIn('4/6', text)

    def test_survey_channels_tap_lists_a_channel(self):
        text, _ = self.run_app('wifi_survey', '140:key=3', crowd_capture(), frames=160, taps='25:40')
        self.assertIn('CH 6  2437 MHz  6 APs on it, 5 over it', text)
        for name in ('TEST-Kiosk', 'TEST-Lantern', 'TEST-Maple', 'TEST-Nook', 'TEST-Oasis'):
            self.assertRegex(text, r'# ' + name + r' +-\d+ ')
        # zoomed and panned, a tap after the drag is a tap again
        text, _ = self.run_app('wifi_survey', '140:key=3;150:key=z', crowd_capture(), frames=160, taps='S40:40>10:40,=400,27:40')
        self.assertRegex(text, r'x2 ch 7-13 ')
        self.assertIn('CH 11  2462 MHz  5 APs on it', text)

    def test_survey_channels_desktop_zoom_keys(self):
        text, _ = self.run_app('wifi_survey', '140:key=3;150:key=z;152:key=z;154:key=.;156:key=.', crowd_capture(), frames=160, grid='160x45')
        self.assertRegex(text, r'\*ZOOM\* x3 ch \d+-\d+')
        self.assertRegex(text, r'\d 24\d\d ')                     # wide channels carry their MHz
        self.assert_labels_readable(self.plot_labels(text), 3, 16)

    # ---- labels fit, stuck states have a way out,
    # keys say what they did, art moves only with what is heard -------------
    BOARD_WHY = 'the C6 needs its monitor firmware: SYSTEM'      # the capture layer's own words

    @staticmethod
    def grid_rows(text):
        """The -d grid's rows by number, without the numbers (the column ruler above is skipped)."""
        rows = {int(m.group(1)): m.group(2) for m in re.finditer(r'^ {0,3}(\d{1,3}) (.*)$', text, re.M)}
        return [rows.get(i, '') for i in range(max(rows) + 1)] if rows else []

    def test_qol_survey_tab_key_fits(self):
        text, _ = self.run_app('wifi_survey', '5:wifi=4', survey_capture(), frames=40)
        self.assertRegex(text, r'NETWORKS\b')

    def test_qol_survey_no_capture_says_why_once(self):
        text, _ = self.run_app('wifi_survey', '5:wifi=8', survey_capture(), frames=30, LAPSIM_CAPTURE_NO_TRANSPORT='1')
        self.assertIn('Scan only: the C6 needs its monitor firmware', text)      # the opening note, whole
        self.assertIn('SYSTEM > UPDATE > C6 RADIO FW > UPDATE', text)
        self.assertNotIn(self.BOARD_WHY, text)
        text, _ = self.run_app('wifi_survey', '5:wifi=4;20:key=h', survey_capture(), frames=30, LAPSIM_CAPTURE_NO_TRANSPORT='1')
        self.assertIn('Scan only: the C6 needs its monitor firmware', text)      # H, failing, fits too

    def test_qol_survey_keys_say_what_they_did(self):
        text, _ = self.run_app('wifi_survey', '5:wifi=4;20:key=s', survey_capture(), frames=25)
        self.assertIn('scanning', self.grid_rows(text)[6])
        text, _ = self.run_app('wifi_survey', '5:wifi=4;20:key=p', survey_capture(), frames=25)
        self.assertIn('paused', self.grid_rows(text)[6])

    def test_qol_survey_art_still_when_nothing_is_heard(self):
        def still(script, cap, a, b):
            ga = [r for r in self.grid_rows(self.run_app('wifi_survey', script, cap, frames=a)[0]) if 'READY' not in r]
            gb = [r for r in self.grid_rows(self.run_app('wifi_survey', script, cap, frames=b)[0]) if 'READY' not in r]
            return ga == gb
        self.assertTrue(still('', None, 60, 67))                  # the radar, the mast: no scans, no frames
        self.assertTrue(still('5:key=6', None, 60, 67))           # RECORD idle: walker and reels stand
        self.assertFalse(still('5:key=6', survey_capture(), 40, 47))   # frames arriving: the walker walks

    def test_qol_watch_not_listening_offers_retry(self):
        text, _ = self.run_app('wifi_watch', '', watch_capture(), frames=40, LAPSIM_CAPTURE_NO_TRANSPORT='1')
        rows = self.grid_rows(text)
        self.assertIn('Not listening: the C6 needs its monitor firmware', rows[6])
        self.assertIn('RETRY to listen', text)
        self.assertIn('ch -', text)
        self.assertNotIn('hopping 1 / 6 / 11', text)
        self.assertNotIn(self.BOARD_WHY, text)
        self.assertRegex(text, r'\| +RETRY +\|')
        self.assertNotIn('PAUSE', text)
        text, _ = self.run_app('wifi_watch', '120:key=r', watch_capture(), frames=125, LAPSIM_CAPTURE_NO_TRANSPORT='1')
        self.assertIn('Not listening: the C6 needs its monitor firmware', self.grid_rows(text)[6])   # RETRY says how it went

    def test_qol_watch_keys_say_what_they_did(self):
        text, _ = self.run_app('wifi_watch', '20:key=l', watch_capture(), frames=25)
        self.assertIn('log to card off', self.grid_rows(text)[6])
        text, _ = self.run_app('wifi_watch', '20:key=p', watch_capture(), frames=25)
        self.assertIn('paused: frames are counted, not judged', self.grid_rows(text)[6])

    def watch_radar_px(self, frames):
        try:
            from PIL import Image
        except ImportError:
            self.skipTest('Pillow is not installed')
        with tempfile.TemporaryDirectory(dir=BUILD) as d:
            env = dict(lsdk.host_env(), LAPSIM='wifi_watch', LAPSIM_SCRIPT='', LAPSIM_CONSENT='grant', LAPSIM_RADIO='none')
            for k in ('LAPSIM_DLL', 'LSSIM_FRAMES', 'LAPSIM_NFC', 'LAPSIM_HW', 'LSSIM_GRID'):
                env.pop(k, None)
            watch_capture().save(Path(d) / 'capture.pcapng')
            env['LAPSIM_CAPTURE'] = str(Path(d) / 'capture.pcapng')
            exe = BUILD / ('lssim.exe' if os.name == 'nt' else 'lssim')
            subprocess.run([str(exe), 'lap', '-A', '40', '-f', str(frames), '-o', 'shot.bmp'], cwd=d, env=env, capture_output=True,
                           timeout=120, creationflags=subprocess.CREATE_NO_WINDOW if os.name == 'nt' else 0)
            with Image.open(Path(d) / 'shot.bmp') as im:
                return im.crop((30, 135, 170, 245)).tobytes()   # the header's radar (braille: text grids print '#')

    def test_qol_watch_radar_turns_only_with_frames(self):
        self.assertGreater(len({self.watch_radar_px(f) for f in (40, 60, 80)}), 1)     # frames arriving
        self.assertEqual(len({self.watch_radar_px(f) for f in (300, 320, 340)}), 1)    # replay over: the air is quiet

    def test_qol_watch_shield_still_when_quiet(self):
        def shield(frames):
            rows = self.grid_rows(self.run_app('wifi_watch', '1:key=2', survey_capture(), frames=frames)[0])   # beacons only: no alerts
            i = next(k for k, r in enumerate(rows) if '.-------.' in r)
            return rows[i:i + 5]
        self.assertEqual(shield(260), shield(267))


if __name__ == '__main__':
    unittest.main()
