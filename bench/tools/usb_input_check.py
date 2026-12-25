"""usb_input_check.py PORT MODULE_DIR [--wait] [--runs N] [--module ID]: nothing sent to a board may get lost while it prints.

Sends one of the firmware's own modules with `mod put`. The board echoes every character, so it
prints for as long as it receives, and at the end compares the SHA-256 of all of it. Its answer to each line is counted, so the other direction is tested too. On a board
whose USB-C port is the P4's own USB the lines go out without a pause (USB holds the host back).
--wait is for a console behind a UART chip, which has no such brake: one line, then its answer.
MODULE_DIR is ls_modules of the build that runs on the board. The module must not be open."""
import argparse
import base64
import os
import re
import sys
import threading
import time

import serial

a = argparse.ArgumentParser()
a.add_argument('port')
a.add_argument('dir')
a.add_argument('--wait', action='store_true')
a.add_argument('--runs', type=int, default=3)
a.add_argument('--module', default='experiments')
o = a.parse_args()
data = open(os.path.join(o.dir, o.module, o.module + '.lsm'), 'rb').read()
s = serial.Serial()
s.port, s.baudrate, s.timeout, s.dtr, s.rts = o.port, 115200, .02, False, False
s.open()


def until(want, sec, buf=''):
    end = time.time() + sec
    while time.time() < end:
        buf += s.read(s.in_waiting or 1).decode('utf-8', 'replace')
        m = re.search(want, buf)
        if m:
            return m[0], buf
    return None, buf


def one():
    s.write(b'\r\n')
    until('$^', .5)
    s.write(('mod put %s\r\n' % o.module).encode())
    m, b = until(r'mod: put \w+ \d+ bytes[^\n]*\n|mod: put: [^\n]*\n', 6)
    if not m or 'bytes' not in m:
        return False, m or 'no answer to mod put: %r' % b[-120:]
    lines = [b'mod data ' + base64.b64encode(data[k:k + 180]) + b'\r\n' for k in range(0, len(data), 180)]
    t = time.time()
    got = ''
    if o.wait:
        for k, line in enumerate(lines):
            s.write(line)
            n = min(len(data), (k + 1) * 180)
            m, b = until(r'mod: %d\r?\n|mod: data[^\n]*\n|mod: no put[^\n]*\n' % n, 6)
            if not m or not re.match(r'mod: \d', m):
                return False, 'stopped at %d of %d bytes: %s' % (n, len(data), m or 'no answer')
    else:
        w = threading.Thread(target=lambda: [s.write(x) for x in lines], daemon=True)
        w.start()
        while w.is_alive():
            got += s.read(s.in_waiting or 1).decode('utf-8', 'replace')
            if 'mod: data:' in got[-400:] or 'no put' in got[-400:]:
                w.join(20)
                return False, 'stopped at ' + (re.search(r'mod: (?:data|no put)[^\n]*', got) or ['?'])[0]
            if time.time() - t > 180:
                return False, 'the board stopped taking characters'
        m, got = until(r'mod: %d\r?\n' % len(data), 20, got)
        if not m:
            return False, 'the last bytes did not arrive'
    sec = time.time() - t
    lost = 0 if o.wait else sum(1 for k in range(len(lines)) if not re.search(r'mod: %d\r?\n' % min(len(data), (k + 1) * 180), got))
    s.write(b'mod end\r\n')
    m, b = until(r'mod: \w+ stored|mod: end: [^\n]*|mod: \w+ write failed|mod: no put[^\n]*', 60)
    return bool(m and m.endswith('stored') and not lost), '%s, %d bytes in %.1f s, %d of %d answers missing' % (
        m or 'no answer to mod end', len(data), sec, lost, len(lines))


good = 0
for run in range(o.runs):
    ok, what = one()
    good += ok
    print('%s run %d: %s' % ('PASS' if ok else 'FAIL', run + 1, what), flush=True)
    if not ok:
        time.sleep(2)
        s.reset_input_buffer()
s.close()
print('%d of %d' % (good, o.runs))
sys.exit(good != o.runs)
