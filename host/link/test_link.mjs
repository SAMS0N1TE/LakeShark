// Link end to end without a board: fake_board.py <-> lakeshark_link.py <->
// the hub's own transport (terminalbay theme/lakeshark-link.js), in Node 22+.
//
//   node host/link/test_link.mjs <path to theme/lakeshark-link.js> [LakeShark-Link.exe | lakeshark-link.pyz]
//
// With a built Link (build_link.py) it tests that instead of the source.

import { spawn, spawnSync } from 'node:child_process';
import net from 'node:net';
import path from 'node:path';
import { pathToFileURL, fileURLToPath } from 'node:url';
import zlib from 'node:zlib';

const here = path.dirname(fileURLToPath(import.meta.url));
const linkJs = process.argv[2];
if (!linkJs) { console.error('usage: node test_link.mjs <theme/lakeshark-link.js>'); process.exit(2); }
const { NetPort, linkHello, linkFind, LINK_PORT } = await import(pathToFileURL(path.resolve(linkJs)).href);

const BOARD_PORT = 2324, PASSWORD = 'secret1';
const sleep = (ms) => new Promise(r => setTimeout(r, ms));
let failed = 0;
const check = (ok, what) => { console.log((ok ? 'PASS ' : 'FAIL ') + what); if (!ok) failed++; };

const procs = [];
const logs = { board: '', link: '' };
const built = process.argv[3] ? path.resolve(process.argv[3]) : null;
function start(name, args) {
  const exe = name === 'link' && built && built.endsWith('.exe');
  if (name === 'link' && built) args = [...(exe ? [] : [built]), ...args.slice(1)];
  const p = exe ? spawn(built, args, { cwd: here }) : spawn('python', ['-u', ...args], { cwd: here });
  p.stdout.on('data', d => { logs[name] += d; });
  p.stderr.on('data', d => { logs[name] += d; });
  procs.push(p);
}
async function waitPort(port) {
  for (let i = 0; i < 100; i++) {
    const ok = await new Promise(r => { const s = net.connect(port, '127.0.0.1', () => { s.destroy(); r(true); }); s.on('error', () => r(false)); });
    if (ok) return;
    await sleep(100);
  }
  throw new Error('nothing on port ' + port);
}

// A raw handshake, to see what Link says to a page it must refuse.
function handshake(headers) {
  return new Promise((resolve) => {
    const s = net.connect(LINK_PORT, '127.0.0.1', () => {
      s.write('GET / HTTP/1.1\r\n' + Object.entries(headers).map(([k, v]) => `${k}: ${v}\r\n`).join('') +
        'Upgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Version: 13\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n\r\n');
    });
    let got = '';
    s.on('data', d => { got += d; if (got.includes('\r\n\r\n')) { s.destroy(); resolve(got.split('\r\n')[0]); } });
    s.on('error', () => resolve('error'));
  });
}

// The board's frames: 0x1C/0x1E, 4 hex length, payload, 0x1F, 4 hex CRC-16.
function crc16(b) {
  let c = 0xffff;
  for (const x of b) { c ^= x << 8; for (let k = 0; k < 8; k++) c = c & 0x8000 ? ((c << 1) ^ 0x1021) & 0xffff : (c << 1) & 0xffff; }
  return c;
}
class Parser {
  constructor() { this.buf = Buffer.alloc(0); this.text = ''; this.parts = []; this.updates = []; this.badCrc = 0; }
  push(bytes) {
    this.buf = Buffer.concat([this.buf, Buffer.from(bytes)]);
    for (;;) {
      const i = this.buf.findIndex(b => b === 0x1c || b === 0x1e);
      if (i < 0) { this.text += this.buf.toString('latin1'); this.buf = Buffer.alloc(0); return; }
      this.text += this.buf.subarray(0, i).toString('latin1');
      this.buf = this.buf.subarray(i);
      if (this.buf.length < 5) return;
      const n = parseInt(this.buf.subarray(1, 5).toString(), 16);
      if (this.buf.length < 5 + n + 5) return;
      const body = this.buf.subarray(5, 5 + n), crc = parseInt(this.buf.subarray(6 + n, 10 + n).toString(), 16);
      const z = this.buf[0] === 0x1c;
      if (crc !== crc16(body)) this.badCrc++;
      this.buf = this.buf.subarray(10 + n);
      if (z) this.parts.push(Buffer.from(body));
      else if (!n) { this.updates.push(zlib.inflateRawSync(Buffer.concat(this.parts)).toString()); this.parts = []; }
    }
  }
}

try {
  start('board', ['fake_board.py', '--port', String(BOARD_PORT), '--password', PASSWORD]);
  start('link', ['lakeshark_link.py', '--find-at', '127.0.0.1']);
  await waitPort(BOARD_PORT);
  await waitPort(LINK_PORT);

  const hello = await linkHello();
  check(hello && hello.name === 'LakeShark Link', 'hello: ' + JSON.stringify(hello));

  const boards = await linkFind();
  check(boards.some(b => b.host === '127.0.0.1' && b.board === 'FAKE-P4'), 'find: ' + JSON.stringify(boards));
  // Link 1.0.0 dropped these; the hub groups a board's paths by id and labels them by via.
  check(boards.some(b => b.host === '127.0.0.1' && b.via === 'eth' && b.id === 'fa4e0b0a0d01'),
        'find passes via and id through: ' + JSON.stringify(boards));

  let err = null;
  try { await NetPort.open({ host: '127.0.0.1', password: 'nope' }); } catch (e) { err = e; }
  check(err && /wrong password/.test(err.message), 'wrong password refused: ' + (err && err.message));

  err = null;
  try { await NetPort.open({ host: '8.8.8.8', password: PASSWORD }); } catch (e) { err = e; }
  check(err && /not on your own network/.test(err.message), 'public address refused: ' + (err && err.message));

  check((await handshake({ Host: `127.0.0.1:${LINK_PORT}`, Origin: 'https://evil.example' })).includes('403'), 'other site refused (403)');
  check((await handshake({ Host: `evil.example:${LINK_PORT}`, Origin: 'https://terminalbay.com' })).includes('421'), 'rebound host refused (421)');
  check((await handshake({ Host: `127.0.0.1:${LINK_PORT}`, Origin: 'https://terminalbay.com' })).includes('101'), 'terminalbay.com accepted (101)');

  // As the hub: the Board's reader and writer on the port.
  const port = await NetPort.open({ host: '127.0.0.1', port: BOARD_PORT, password: PASSWORD });
  check(port.host === '127.0.0.1', 'signed in');
  const reader = port.readable.getReader(), writer = port.writable.getWriter();
  const p = new Parser();
  let ended = false;
  (async () => { for (;;) { const { value, done } = await reader.read(); if (done) { ended = true; return; } p.push(value); } })();
  const enc = new TextEncoder();
  const until = async (fn, ms = 4000) => { const t = Date.now() + ms; while (!fn() && Date.now() < t) await sleep(20); return fn(); };

  await writer.write(enc.encode('version\n'));
  check(await until(() => /LakeShark 3\.3\.0-fake\s+board=FAKE-P4/.test(p.text) && /lakeshark> $/.test(p.text)), 'version answered with a prompt');

  const asked = Date.now();
  await writer.write(enc.encode('term serial 115200 ack z\n'));
  check(await until(() => /term: serial begin cols 52 rows 20/.test(p.text)), 'screen feed began');
  // A board once sat black for three minutes before its first frame; through
  // Link the first update should follow the begin line within the board's hold-off.
  check(await until(() => p.updates.length > 0, 2000), `first update ${p.updates.length ? Date.now() - asked : '>2000'} ms after asking`);
  // Ack each update as soon as it arrives (as startLive does now).
  let acked = 0;
  const t0 = Date.now();
  while (p.updates.length < 20 && Date.now() - t0 < 8000) {
    while (acked < p.updates.length) { acked++; await writer.write(enc.encode('term ack\n')); }
    await sleep(5);
  }
  const fps = p.updates.length / ((Date.now() - t0) / 1000);
  check(p.updates.length >= 20 && p.badCrc === 0, `20 updates, CRCs good (${fps.toFixed(0)} updates/s through Link)`);
  check(p.updates.at(-1).includes('LAKESHARK FAKE BOARD'), 'update inflates to the screen text');

  await writer.write(enc.encode('term in 1b5b41\n'));
  check(await until(() => logs.board.includes("key b'\\x1b[A'")), 'a key reached the board');

  await writer.write(enc.encode('term off\n'));
  check(await until(() => /term: serial end/.test(p.text)), 'screen feed ended');

  await port.close();
  check(await until(() => ended && logs.board.includes('client left')), 'closing the port closes the board connection');
} catch (e) {
  console.log('FAIL ' + (e.stack || e));
  failed++;
} finally {
  // A one-file exe runs Link in a child of its own: end the whole tree.
  for (const pr of procs) process.platform === 'win32' ? spawnSync('taskkill', ['/pid', String(pr.pid), '/T', '/F']) : pr.kill();
}
if (failed) { console.log('\n--- link log\n' + logs.link + '\n--- board log\n' + logs.board); }
console.log(failed ? `${failed} FAILED` : 'ALL PASS');
process.exit(failed ? 1 : 0);
