"""API 2.8 network diagnostics: the LAN SCAN, NET DIAG and THROUGHPUT apps over
headless lssim (build lssim first; LS_BENCH_BUILD names the build folder).

lssim answers lap_ping/lap_dns/lap_arp/lap_net_info from its fixed LAN
(192.0.2.0/24). lap_tcp and lap_udp stay real host sockets, so the WoL and
iperf2 checks talk to listeners this test opens on 127.0.0.1."""
import os
from pathlib import Path
import re
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
import unittest
SDK=Path(__file__).resolve().parents[1]
sys.path.insert(0,str(SDK))
import lsdk
BUILD=Path(os.environ.get('LS_BENCH_BUILD') or SDK.parent/'bench/build')
LSSIM=BUILD/('lssim.exe' if os.name=='nt' else 'lssim')
NAMES=['lap_net_info','lap_ping_start','lap_ping_next','lap_ping_stop','lap_dns_resolve','lap_dns_result',
       'lap_arp_probe','lap_arp_table']


def run(app,script,frames,grid=None,folder=None,hw=None):
    env=lsdk.host_env()
    env.update(LAPSIM=app,LAPSIM_SCRIPT=script,LAPSIM_CONSENT='grant',LAPSIM_RADIO='none')
    for k in ('LAPSIM_DLL','LSSIM_FRAMES','LAPSIM_HW','LSSIM_GRID'): env.pop(k,None)
    if grid: env['LSSIM_GRID']=grid
    if hw: env['LAPSIM_HW']=hw
    r=subprocess.run([str(LSSIM),'lap','-A','40','-d','-f',str(frames)],cwd=folder,env=env,capture_output=True,
                     text=True,errors='replace',timeout=120,
                     creationflags=subprocess.CREATE_NO_WINDOW if os.name=='nt' else 0)
    text=r.stdout+r.stderr
    assert r.returncode==0,text[-3000:]
    assert 'simulator contract:' not in text,text[-3000:]
    return text


class NetDiag28(unittest.TestCase):
    def setUp(self):
        BUILD.mkdir(parents=True,exist_ok=True)
        self.tmp=tempfile.TemporaryDirectory(dir=BUILD)
        self.dir=self.tmp.name

    def tearDown(self):
        self.tmp.cleanup()

    def test_api_is_exported_at_2_8(self):
        exports=(SDK/'exports.txt').read_text().split()
        table=(SDK.parent/'components/apps/tui/ls_lap_exports.inc').read_text()
        header=(SDK/'include/lakeshark_app.h').read_text(encoding='utf-8')
        for name in NAMES:
            self.assertIn(name,exports)
            self.assertIn('EXPORT("%s", %s)'%(name,name),table)
        self.assertIn('#define LAP_API_MINOR 8',header)
        self.assertIn('LAP_NETIF_ETH = 2',header)
        self.assertIn('LAP_CAPTURE_ETH = 3',header)

    def test_lan_scan_finds_the_fixture_lan_and_saves_csv(self):
        # udpdrop keeps the SSDP search off the real network.
        text=run('lan_scan','1:udpdrop=1;1400:key=x',1405,folder=self.dir)
        for ip in ('192.0.2.1','192.0.2.3','192.0.2.10','192.0.2.23','192.0.2.42'):
            self.assertRegex(text,r'%s\s+\d\.\d ms'%ip.replace('.',r'\.'))
        self.assertIn('5 HERE, 0 AWAY',text)
        self.assertRegex(text,r'o sim\s+192\.0\.2\.3 ')        # the mDNS fixture names .3
        files=list(Path(self.dir).glob('sdcard/apps_data/lan_scan/scan_*.csv'))
        self.assertEqual(len(files),1,text[-2000:])
        rows=files[0].read_text().splitlines()
        self.assertEqual(rows[0],'state,name,ip,mac,maker,rtt_ms,own_name,ssdp_server,first_seen,last_seen,looks,open_ports')
        self.assertEqual(len(rows),6)
        self.assertIn('192.0.2.10,dc:a6:32:4c:53:0a,Raspberry Pi,1.',rows[3])
        self.assertNotIn('192.0.2.2,','\n'.join(rows))         # the board itself is not on the list

    def test_lan_scan_wide_has_one_row_per_host(self):
        text=run('lan_scan','1:udpdrop=1',1000,grid='160x45',folder=self.dir)
        self.assertRegex(text,r'192\.0\.2\.10\s+Raspberry Pi\s+1\.\d ms')

    def test_lan_scan_without_network(self):
        text=run('lan_scan','1:udpdrop=1',120,folder=self.dir,hw='sd')     # no Wi-Fi fitted
        self.assertIn('NO NETWORK',text)
        self.assertIn('Join Wi-Fi in LINK',text)
        text=run('net_diag','1:netdown=1;5:key=0',40,folder=self.dir)
        self.assertIn('No network',text)
        self.assertIn('Link      down',text)

    def test_traceroute_dns_and_info(self):
        text=run('net_diag','10:key=6;20:key=s',200,folder=self.dir)
        self.assertRegex(text,r'1\s+192\.0\.2\.1\s+5\.30')
        self.assertRegex(text,r'3\s+203\.0\.113\.9\s')
        self.assertRegex(text,r'4\s+198\.51\.100\.\d+\s')
        self.assertRegex(text,r'@\s+4\s+198\.51\.100\.')           # the chain ends at the destination node
        self.assertNotRegex(text,r'[O@*o.]\s+5\s+\S')               # and stops there
        self.assertIn('TRACEROUTE  4 HOPS',text)
        text=run('net_diag','10:key=7;20:key=s',100,folder=self.dir)        # DNS RACE: five resolvers
        self.assertIn('DNS RACE',text)
        self.assertRegex(text,r'198\.51\.100\.\d+')
        text=run('net_diag','10:key=7;20:key=s;40:key=e;42:dialogtext=nowhere.invalid;250:key=s',400,folder=self.dir)
        self.assertIn('NXDOMAIN',text)
        self.assertIn('No such name',text)
        text=run('net_diag','5:key=5;8:key=s;100:key=0',150,folder=self.dir)
        self.assertIn('Ethernet  not available',text)
        self.assertIn('Gateway   192.0.2.1',text)
        self.assertRegex(text,r'192\.0\.2\.1\s+50:c7:bf:4c:53:01')

    def test_ping_counts_and_timeouts(self):
        text=run('net_diag','10:key=5;20:key=e;22:dialogtext=192.0.2.99;24:key=s',200,folder=self.dir)
        self.assertRegex(text,r'sent \d+\s+received 0\s+lost [1-9]')
        self.assertIn('100%',text)
        self.assertIn('timeout',text)
        text=run('net_diag','10:key=5;20:key=e;22:dialogtext=192.0.2.10;24:key=s',300,folder=self.dir)
        self.assertRegex(text,r'sent (\d+)\s+received \1\s+lost 0 ')
        self.assertRegex(text,r'seq=\d+\s+192\.0\.2\.10\s+ttl=64\s+1\.\d\d ms')

    def test_wake_on_lan_sends_the_magic_packet(self):
        s=socket.socket(socket.AF_INET,socket.SOCK_DGRAM); s.bind(('127.0.0.1',0)); s.settimeout(10)
        port=s.getsockname()[1]
        try:
            text=run('net_diag','10:key=9;20:key=e;22:dialogtext=dc-a6-32-4c-53-0a;30:key=c;32:dialogtext=127.0.0.1:%d;40:key=s'%port,
                     80,folder=self.dir)
            data,_=s.recvfrom(2048)
        finally:
            s.close()
        self.assertEqual(data,b'\xff'*6+bytes.fromhex('dca6324c530a')*16)
        self.assertIn('dc:a6:32:4c:53:0a -> 127.0.0.1:%d'%port,text)

    def test_board_keys_replace_the_softkey_line(self):
        # The board's finger-sized keys (lap_ui_keys), not a row of [KEY] text.
        text=run('net_diag','5:key=5',20,folder=self.dir)       # 5 is PING
        self.assertNotIn('[START]',text)
        self.assertRegex(text,r'\|\W*START\W*\|')
        self.assertRegex(text,r'DROPS\s+SITE\s+PULSE\s+PING')     # the page keys, the open tool on the fourth
        text=run('throughput','',20,folder=self.dir)
        self.assertNotIn('[START]',text)
        self.assertRegex(text,r'\|\W*MEASURE\W*\|')
        text=run('lan_scan','1:udpdrop=1',20,folder=self.dir)
        self.assertNotIn('[SCAN]',text)
        self.assertRegex(text,r'\|\W*STOP\W*\|')              # scanning: SCAN reads STOP

    def test_art_panels(self):
        # Each app draws its picture inside the board's bezel, not bare text.
        text=run('net_diag','10:key=5;20:key=s',100,folder=self.dir)
        self.assertIn('===PING',text)                              # the tab's bezel, title on the rule
        self.assertRegex(text,r'\| LS \|[-.<>o]+\| 192\.0\.2\.1 \|')   # the path to the host
        self.assertIn('RTT ms',text)                               # the framed braille graph
        text=run('lan_scan','1:udpdrop=1',300,folder=self.dir)
        self.assertIn('ROUTER',text)
        self.assertRegex(text,r'[@o:]{6,}')                        # the subnet strip while it looks
        text=run('throughput','',20,folder=self.dir)
        self.assertIn('WI-FI HERE',text)
        self.assertIn('NO PLACE MEASURED YET',text)

    def test_iperf2_tcp(self):
        srv=socket.socket(); srv.bind(('127.0.0.1',0)); srv.listen(1); srv.settimeout(20)
        port=srv.getsockname()[1]; got=bytearray()
        def serve():
            try:
                c,_=srv.accept()
            except OSError:
                return
            c.settimeout(20)
            while True:
                try:
                    b=c.recv(65536)
                except OSError:
                    break
                if not b: break
                got.extend(b)
            c.close()
        t=threading.Thread(target=serve); t.start()
        try:
            text=run('throughput','10:key=e;12:dialogtext=127.0.0.1:%d;20:key=s'%port,300,folder=self.dir)
        finally:
            t.join(30); srv.close()
        self.assertIn(' DONE ',text)
        self.assertGreater(len(got),24)
        self.assertEqual(bytes(got[:24]),bytes(24))                # iperf2 client header, no flags
        self.assertEqual(bytes(got[24:34]),b'0123456789')
        self.assertRegex(text,r'TCP 10\.0 s  [\d.]+ MB  [\d.]+ Mbit/s')

    def test_a_phone_measures_both_ways(self):
        """A stand-in for the phone's page: the stream to it, a block from it that breaks off, the answer."""
        env=lsdk.host_env()
        for k in ('LAPSIM_DLL','LSSIM_FRAMES','LAPSIM_HW'): env.pop(k,None)
        env.update(LAPSIM='throughput',LAPSIM_SCRIPT='2:key=t;3:key=t;4:key=t;5:key=s;12:dialogpick=1',LAPSIM_CONSENT='grant',LAPSIM_RADIO='none',LSSIM_GRID='52x70')
        p=subprocess.Popen([str(LSSIM),'lap','-A','4','-d','-f','9000'],cwd=self.dir,env=env,stdout=subprocess.PIPE,stderr=subprocess.STDOUT,
                           text=True,errors='replace',creationflags=subprocess.CREATE_NO_WINDOW if os.name=='nt' else 0)
        def ask(head,body=b''):
            for _ in range(200):
                try: s=socket.create_connection(('127.0.0.1',8080),20); break
                except OSError: time.sleep(.02)
            s.sendall(head.encode()+b'\r\n\r\n'+body); return s
        def all_of(s):
            got=b''
            while True:
                b=s.recv(65536)
                if not b: s.close(); return got
                got+=b
        try:
            page=all_of(ask('GET / HTTP/1.1'))
            self.assertIn(b'How fast is it here?',page)
            self.assertIn(b'const T=5000',page)
            self.assertIn(b'404',all_of(ask('GET /other HTTP/1.1'))[:20])
            self.assertIn(b'409',all_of(ask('POST /up HTTP/1.1'))[:20])     # nothing to take before the first half
            down=len(all_of(ask('GET /down HTTP/1.1')))
            up=ask('POST /up HTTP/1.1\r\nContent-Length: 99000000'); up.settimeout(.2); t=time.time()
            while time.time()-t<.5:                      # the simulator's clock runs several times faster
                try: up.sendall(b'x'*4096)
                except OSError: pass
            up.close()
            told=all_of(ask('GET /end HTTP/1.1')).decode()
        finally: text=p.communicate(timeout=120)[0]
        self.assertEqual(p.returncode,0,text[-3000:])
        self.assertNotIn('simulator contract:',text)
        self.assertGreater(down,100000)
        to,fro=re.search(r'([\d.]+) Mbit/s to the phone\n([\d.]+) Mbit/s from it',told).groups()
        self.assertIn(' DONE ',text)
        self.assertRegex(text,r'> to the phone\s+%s'%re.escape(to))
        self.assertGreater(float(fro),0)

    def test_iperf2_udp_reads_the_server_report(self):
        s=socket.socket(socket.AF_INET,socket.SOCK_DGRAM); s.bind(('127.0.0.1',0)); s.settimeout(30)
        port=s.getsockname()[1]; seen={'n':0,'flags':None}
        def serve():
            while True:
                try:
                    d,a=s.recvfrom(4096)
                except OSError:
                    return
                seq=struct.unpack_from('>i',d)[0]
                if seen['flags'] is None: seen['flags']=struct.unpack_from('>I',d,12)[0]
                if seq>=0:
                    seen['n']+=1
                    continue
                # iperf2 server report: datagram header, then server_hdr
                rep=d[:12]+struct.pack(">IiiiiiiiII",0x80000000,0,seen["n"]*1470,5,0,2,1,seen["n"],0,250)
                s.sendto(rep,a)
                return
        t=threading.Thread(target=serve); t.start()
        try:
            text=run('throughput','10:key=u;12:key=t;14:key=t;14:key=t;20:key=e;22:dialogtext=127.0.0.1:%d;30:key=s'%port,
                     400,folder=self.dir)
        finally:
            t.join(30); s.close()
        self.assertEqual(seen['flags'],0)
        self.assertGreater(seen['n'],10)
        self.assertIn('SERVER REPORT',text)
        self.assertIn('lost 2/%d'%seen['n'],text)
        self.assertIn('jitter 0.250 ms',text)
        self.assertIn('1 out of order',text)


if __name__=='__main__':
    unittest.main()
