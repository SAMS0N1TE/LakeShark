"""eth_perf.py against a fake board that speaks main/ls_eth_perf.c's protocol."""
import os
import socket
import sys
import threading
import time
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import eth_perf  # noqa: E402


class FakeBoard(threading.Thread):
    """One client at a time, as the board: 'LP' + U|D + seconds."""

    def __init__(self):
        super().__init__(daemon=True)
        self.ls = socket.socket()
        self.ls.bind(("127.0.0.1", 0))
        self.ls.listen(1)
        self.port = self.ls.getsockname()[1]
        self.requests = []

    def run(self):
        while True:
            try:
                fd, _ = self.ls.accept()
            except OSError:
                return
            with fd:
                h = b""
                while len(h) < 4:
                    d = fd.recv(4 - len(h))
                    if not d:
                        break
                    h += d
                self.requests.append(h)
                if len(h) < 4 or h[:2] != b"LP" or h[2:3] not in (b"U", b"D") or not 1 <= h[3] <= 30:
                    fd.sendall(b"LSPERF bad request\n")
                    continue
                if h[2:3] == b"U":
                    n, first = 0, None
                    while True:
                        d = fd.recv(1 << 16)
                        if not d:
                            break
                        first = first or time.time()
                        n += len(d)
                    us = int((time.time() - first) * 1e6) if first else 0
                    fd.sendall(b"LSPERF rx %d %d\n" % (n, us))
                else:
                    stop = time.time() + h[3]
                    buf = b"\x5a" * 16384
                    while time.time() < stop:
                        fd.sendall(buf)


class EthPerfTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.board = FakeBoard()
        cls.board.start()

    def test_upload_counts_what_arrived(self):
        sent, el, rx, rx_s = eth_perf.upload("127.0.0.1", 1, self.board.port)
        self.assertEqual(rx, sent)
        self.assertGreater(sent, 0)
        self.assertGreater(el, 0.9)
        self.assertGreater(rx_s, 0)
        self.assertEqual(self.board.requests[-1], b"LPU\x01")

    def test_download_runs_for_the_seconds_asked(self):
        got, el = eth_perf.download("127.0.0.1", 1, self.board.port)
        self.assertGreater(got, 0)
        self.assertGreater(el, 0.8)
        self.assertEqual(self.board.requests[-1], b"LPD\x01")

    def test_cli_reports_both_directions(self):
        self.assertEqual(eth_perf.main(["127.0.0.1", "--secs", "1", "--port", str(self.board.port), "--no-ping"]), 0)

    def test_refused_says_to_arm_the_board(self):
        s = socket.socket()
        s.bind(("127.0.0.1", 0))
        port = s.getsockname()[1]
        s.close()
        self.assertEqual(eth_perf.main(["127.0.0.1", "--secs", "1", "--port", str(port), "--no-ping"]), 2)

    def test_secs_out_of_range_is_refused(self):
        with self.assertRaises(SystemExit):
            eth_perf.main(["127.0.0.1", "--secs", "31"])


if __name__ == "__main__":
    unittest.main()
