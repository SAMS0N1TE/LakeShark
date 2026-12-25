'use strict';
/* AIR: a recording on the simulator's receiver (airfile.py, bench/shims/ls_lap_air.c).
   The picture is the file itself, frequency across and time down; over it, where it
   plays now and the piece of it the app listens to. */

const AIR = { app: null, files: [], on: null, follow: false, pic: null, picOf: '', at: null, timer: 0, want: 0 };
const airOn = () => AIR.files.find((f) => f.name === AIR.on) || null;
const airSeen = () => { const n = $('air-pic'); return !!(n && n.offsetParent); };
const mhz = (hz) => (hz / 1e6).toFixed(hz % 1000 ? 6 : 3).replace(/(\.\d{3}\d*?)0+$/, '$1');
const sps = (r) => r >= 1e6 ? +(r / 1e6).toFixed(3) + ' MS/s' : +(r / 1e3).toFixed(3) + ' kS/s';

async function airLoad() {
  if (!P) { Object.assign(AIR, { app: null, files: [], on: null, pic: null, picOf: '' }); return drawAir(); }
  airTake(await api('air?' + pq(P.path)));
}
function airTake(r) {
  AIR.app = P.path; AIR.files = r.files; AIR.on = r.on; AIR.follow = r.follow;
  drawAir();
  airPicture().catch((e) => status(e.message, 'bad'));
}
let airTurn = Promise.resolve();
function airSet(what) {                               // one after the other: none is lost while the last is still being set
  const p = P, next = airTurn.then(() => airSend(p, what));
  airTurn = next.catch(() => {});
  return next.catch((e) => status(e.message, 'bad'));
}
async function airSend(p, what) {
  const r = await api('air?' + pq(p.path), what);
  if (p !== P) return;
  airTake(r);
  const f = airOn();
  if (f && f.rate) status(`${f.name} is on the air for ${P.name}`, 'good');
}
async function airOpen(files) {
  await needProject();
  let last = null;
  for (const f of files) {
    status(`Copying ${f.name} (${(f.size / 1e6).toFixed(1)} MB) to ${P.name}/air ...`);
    const r = await api('air/keep?' + pq(P.path) + '&name=' + encodeURIComponent(f.name), f, 'POST', true);
    if (!/\.(sigmf-meta|txt)$/i.test(r.name)) last = r.name;
  }
  await airLoad(); reloadTree();
  if (!last) return;
  const f = AIR.files.find((x) => x.name === last);
  if (f && f.error) { status(f.error, 'bad'); return; }
  AIR.picOf = '';
  if (f.rate) { await airSet({ on: last }); return; }
  AIR.want = last; drawAir(); airPicture().catch(() => {}); $('air-rate').focus();
  status(`${last} does not say how many samples a second it has`, 'bad');
}

/* ---- the picture ---- */

function fftDb(re, im) {
  const n = re.length;
  for (let i = 1, j = 0; i < n; i++) {
    let b = n >> 1;
    for (; j & b; b >>= 1) j ^= b;
    j ^= b;
    if (i < j) { let t = re[i]; re[i] = re[j]; re[j] = t; t = im[i]; im[i] = im[j]; im[j] = t; }
  }
  for (let len = 2; len <= n; len <<= 1) {
    const a = -2 * Math.PI / len, half = len >> 1;
    for (let k = 0; k < half; k++) {
      const c = Math.cos(a * k), s = Math.sin(a * k);
      for (let i = k; i < n; i += len) {
        const x = re[i + half] * c - im[i + half] * s, y = re[i + half] * s + im[i + half] * c;
        re[i + half] = re[i] - x; im[i + half] = im[i] - y; re[i] += x; im[i] += y;
      }
    }
  }
}
const HEAT = [[0, 0, 0], [8, 20, 60], [16, 70, 130], [30, 150, 160], [90, 200, 110], [240, 200, 60], [251, 100, 43], [255, 244, 230]];
function heat(v) {
  const x = Math.max(0, Math.min(0.9999, v)) * (HEAT.length - 1), i = x | 0, f = x - i, a = HEAT[i], b = HEAT[i + 1];
  return [a[0] + (b[0] - a[0]) * f, a[1] + (b[1] - a[1]) * f, a[2] + (b[2] - a[2]) * f];
}
async function airPicture() {
  const f = airOn() || AIR.files.find((x) => x.name === AIR.want);
  const key = f && !f.error ? AIR.app + '/' + f.name + '/' + f.bytes : '';
  if (key === AIR.picOf) return;
  AIR.picOf = key; AIR.pic = null;
  if (!key) return airPaint();
  const W = f.pairs >= 1024 * 40 ? 1024 : 256;
  const r = await api('air/rows?' + pq(P.path) + '&name=' + encodeURIComponent(f.name) + '&count=360&width=' + W);
  if (AIR.picOf !== key) return;
  const raw = Uint8Array.from(atob(r.data), (c) => c.charCodeAt(0)), D = new DataView(raw.buffer);
  const one = { u8: [2, (i) => raw[i] - 127.5], s8: [2, (i) => D.getInt8(i)], s16: [4, (i) => D.getInt16(i, true)], f32: [8, (i) => D.getFloat32(i, true)] }[r.format];
  const H = Math.floor(raw.length / one[0] / W), db = new Float32Array(W * H);
  const re = new Float32Array(W), im = new Float32Array(W), step = one[0] / 2;
  for (let y = 0; y < H; y++) {
    for (let x = 0; x < W; x++) { const i = (y * W + x) * one[0], w = 0.5 - 0.5 * Math.cos(2 * Math.PI * x / W); re[x] = one[1](i) * w; im[x] = one[1](i + step) * w; }
    fftDb(re, im);
    for (let x = 0; x < W; x++) { const k = (x + W / 2) % W; db[y * W + x] = 10 * Math.log10(re[k] * re[k] + im[k] * im[k] + 1e-12); }
  }
  const some = Float32Array.from({ length: 4000 }, (_, i) => db[Math.floor(i / 4000 * db.length)]).sort();
  const lo = some[1600], hi = Math.max(lo + 25, some[3990] + 3);
  const c = document.createElement('canvas'); c.width = W; c.height = H;
  const img = c.getContext('2d').createImageData(W, H);
  for (let i = 0; i < W * H; i++) { const p = heat((db[i] - lo) / (hi - lo)); img.data.set([p[0], p[1], p[2], 255], i * 4); }
  c.getContext('2d').putImageData(img, 0, 0);
  AIR.pic = c;
  airPaint();
}
function airPaint() {
  const n = $('air-pic'); if (!n || !n.offsetParent) return;
  const f = airOn() || AIR.files.find((x) => x.name === AIR.want), dpr = devicePixelRatio || 1;
  const w = n.clientWidth, h = n.clientHeight, L = 52, T = 18;
  if (n.width !== Math.round(w * dpr) || n.height !== Math.round(h * dpr)) { n.width = Math.round(w * dpr); n.height = Math.round(h * dpr); }
  const g = n.getContext('2d'), css = getComputedStyle(document.documentElement), col = (k) => css.getPropertyValue(k).trim();
  g.setTransform(dpr, 0, 0, dpr, 0, 0);
  g.fillStyle = '#000'; g.fillRect(0, 0, w, h);
  g.font = '13px ' + getComputedStyle(document.body).fontFamily; g.textBaseline = 'top';
  if (!f || !AIR.pic) return;
  const pw = w - L, ph = h - T;
  g.imageSmoothingEnabled = true;
  g.drawImage(AIR.pic, L, T, pw, ph);
  g.fillStyle = '#a8b0b8';
  const c0 = f.center || 0, rate = f.rate || 1;
  if (f.rate) {
    const steps = [1e3, 2e3, 5e3, 1e4, 2e4, 2.5e4, 5e4, 1e5, 2e5, 2.5e5, 5e5, 1e6, 2e6, 5e6], st = steps.find((s) => rate / s <= pw / 110) || 1e7;
    for (let hz = Math.ceil((c0 - rate / 2) / st) * st; hz < c0 + rate / 2; hz += st) {
      const x = L + (hz - c0 + rate / 2) / rate * pw, t = c0 ? mhz(hz) : (hz > 0 ? '+' : '') + hz / 1e3 + 'k', tw = g.measureText(t).width;
      if (x - tw / 2 > L && x + tw / 2 < w) { g.fillText(t, x - tw / 2, 1); g.fillRect(x, T - 3, 1, 3); }
    }
    const sec = f.seconds, ts = [0.001, 0.002, 0.005, 0.01, 0.02, 0.05, 0.1, 0.2, 0.5, 1, 2, 5, 10, 20, 30, 60, 120, 300].find((s) => sec / s <= ph / 26) || 600;
    for (let t = 0; t < sec; t += ts) { const y = T + t / sec * ph; if (y + 14 < h) { g.fillText(+t.toFixed(3) + ' s', 2, y); g.fillRect(L - 4, y, 4, 1); } }
    const a = S.sim.running && S.sim.path === AIR.app && AIR.on ? AIR.at : null;
    if (a) {
      const y = T + (a[0] % sec) / sec * ph;
      g.fillStyle = '#f4f1ea'; g.fillRect(L, y, pw, 1);
      if (a[2]) {
        const mid = AIR.follow || !c0 ? c0 : a[1], x0 = L + (mid - a[2] / 2 - c0 + rate / 2) / rate * pw, x1 = L + (mid + a[2] / 2 - c0 + rate / 2) / rate * pw;
        if (x1 > L && x0 < w) {
          g.fillStyle = 'rgba(0,0,0,.55)';
          if (x0 > L) g.fillRect(L, T, x0 - L, ph);
          if (x1 < w) g.fillRect(x1, T, w - x1, ph);
        }
        g.fillStyle = col('--accel') || '#fb642b';
        if (x0 >= L && x0 < w) g.fillRect(x0, T, 2, ph);
        if (x1 > L && x1 <= w) g.fillRect(x1 - 2, T, 2, ph);
      }
    }
  }
}

/* ---- the panel ---- */

function drawAir() {
  const n = $('air-file'); if (!n) return;
  const f = airOn() || AIR.files.find((x) => x.name === AIR.want) || null;
  const list = AIR.files.map((x) => `<option value="${esc(x.name)}"${f && x.name === f.name ? ' selected' : ''}>${esc(x.name)}</option>`).join('');
  setHtml(n, `<option value="">${AIR.files.length ? 'none' : 'no recordings'}</option>` + list);
  for (const [id, v] of [['air-mhz', f && f.center ? mhz(f.center) : ''], ['air-rate', f && f.rate ? +(f.rate / 1e3).toFixed(3) : '']]) {
    const e = $(id); if (document.activeElement !== e) e.value = v;
    e.disabled = !f || !!f.error;
  }
  document.querySelectorAll('[data-air=here],[data-air=there]').forEach((b) => { b.disabled = !airOn(); b.classList.toggle('on', !!airOn() && (b.dataset.air === 'there') === AIR.follow); });
  $('air-none').hidden = !!f;
  airWords();
  airPaint();
}
function airWords() {
  const n = $('air-say'); if (!n) return;
  const f = airOn(), a = S.sim.running && P && S.sim.path === P.path ? AIR.at : null;
  let t = '', bad = false;
  if (f && f.error) { t = f.error; bad = true; }
  else if (f && !a) t = `${P.name} is not running`;
  else if (f && !a[2]) t = 'the app listens to nothing';
  else if (f) {
    const out = !AIR.follow && f.center && Math.abs(a[1] - f.center) >= (f.rate + a[2]) / 2;
    t = `the app listens at ${mhz(a[1])} MHz, ${sps(a[2])}` + (out ? ', outside the recording' : '');
    bad = !!out;
  }
  if (n.textContent !== t) n.textContent = t;
  n.className = bad ? 'dlg-bad' : 'dlg-note';
}
async function airPoll() {
  try {
    if (airSeen() && AIR.on && S.sim.running) { AIR.at = (await api('air/at')).at; airWords(); airPaint(); }
    else if (AIR.at) { AIR.at = null; airWords(); airPaint(); }
  } catch (e) { /* next time */ }
  setTimeout(airPoll, airSeen() && AIR.on ? 250 : 900);
}
function airPanel() {
  panel('air', 'Radio', `<div class="bar air"><button class="key tiny" data-air="open">open</button><input id="air-open" type="file" multiple hidden accept=".cu8,.cs8,.cs16,.cf32,.cfile,.fc32,.c16,.c8,.u8,.s8,.s16,.iq,.raw,.bin,.wav,.sigmf-data,.sigmf-meta,.txt">` +
    `<select id="air-file"></select><label><input id="air-mhz" type="text" inputmode="decimal" spellcheck="false"> MHz</label><label><input id="air-rate" type="text" inputmode="decimal" spellcheck="false"> kS/s</label>` +
    `<span class="seg"><button class="key tiny" data-air="here">in its place</button><button class="key tiny" data-air="there">under the app</button></span><span id="air-say" class="dlg-note"></span></div>` +
    `<div class="airbox"><canvas id="air-pic"></canvas><pre class="blank" id="air-none">\n   I/Q from an RTL-SDR, a HackRF, SDR++, SDR#, gqrx, rtl_433\n   or a SigMF set, on the simulator's receiver\n</pre></div>`);
}
function airWire() {
  document.addEventListener('click', (e) => {
    const b = e.target.closest('[data-air]'); if (!b) return;
    if (b.dataset.air === 'open') return needProject().then(() => $('air-open').click(), () => {});
    airSet({ follow: b.dataset.air === 'there' });
  });
  $('air-open').onchange = (e) => { const f = [...e.target.files]; e.target.value = ''; if (f.length) guarded('air.open', () => airOpen(f)); };
  $('air-file').onchange = (e) => {
    const f = AIR.files.find((x) => x.name === e.target.value);
    AIR.want = 0;
    if (f && !f.error && !f.rate) { AIR.want = f.name; drawAir(); airPicture(); $('air-rate').focus(); return; }
    airSet({ on: e.target.value });
  };
  for (const [id, key, by] of [['air-mhz', 'center', 1e6], ['air-rate', 'rate', 1e3]]) $(id).onchange = (e) => {
    const f = airOn() || AIR.files.find((x) => x.name === AIR.want), v = Math.round(parseFloat(e.target.value.replace(',', '.')) * by);
    if (!f || !(v > 0)) return drawAir();
    airSet({ name: f.name, [key]: v, ...(key === 'rate' ? { on: f.name } : {}) });
  };
  $('air-pic').addEventListener('click', (e) => {
    const f = airOn(); if (!f || !f.seconds) return;
    const y = (e.offsetY - 18) / (e.target.clientHeight - 18);
    if (y >= 0) api('air/go', { seconds: Math.min(0.999, y) * f.seconds }).catch((x) => status(x.message, 'bad'));
  });
  new ResizeObserver(airPaint).observe($('air-pic'));
  airPoll();
}
