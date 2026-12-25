'use strict';
/* The running app and its source, joined: a save swaps the new code in and the
   app goes on (server.py live()), a crash or a hang lands on its line, a click
   on the screen finds the line that drew there, and VARIABLES shows what the
   app holds, to read and to turn. */

const LIVE = { mode: store.get('studio-live', 'save'), picking: false, fault: 0, open: new Set(), hist: new Map(), edit: null, drag: null, timer: 0, saved: 0 };

// ---------------------------------------------------------------- new code into the running app

let liveBusy = false, liveAgain = false;
function liveSwap() { return LIVE.swapping = swapNow(); }        // whoever waits for the new code waits for this
async function swapNow() {
  if (LIVE.mode === 'off' || !P || !S.sim.live) return;
  const fault = S.sim.fault && S.sim.fault.app === P.path;
  if (S.sim.path !== P.path || !(S.sim.running || fault)) return;
  if (liveBusy) { liveAgain = true; return; }
  liveBusy = true;
  liveMark('busy', 'building');
  try {
    const r = await api('live?' + pq(P.path), {});
    if (r.how === 'off') { liveMark(''); return; }
    const errors = showProblems(r.problems, r.output);
    if (r.how === 'errors') {
      liveMark('bad', errors + (errors === 1 ? ' error' : ' errors') + ', still running the last good code');
      status('The simulator keeps running the last code that built', 'bad');
      return;
    }
    if (r.how === 'fresh') { loadSim(); liveMark('warn', 'started again: ' + r.why); }
    else if (r.how === 'kept') liveMark('good', 'new code in ' + r.seconds.toFixed(1) + ' s, state kept' + (r.why ? '; ' + r.why : ''));
    else liveMark('');
    if (r.how !== 'same') { LIVE.saved = Date.now(); setTimeout(saveThumb, 1500); }
    LIVE.fault = 0;
    if (r.how !== 'same' && PF.list.length) testsRun();
    pollState();
  } catch (e) { liveMark('bad', e.message); }
  finally { liveBusy = false; if (liveAgain) { liveAgain = false; await liveSwap(); } }
}
function liveMark(kind, text) {
  const n = $('live-note'); if (!n) return;
  n.className = 'live-note ' + kind;
  n.textContent = text || '';
  n.hidden = !text;
}
function setLiveMode(mode) {
  LIVE.mode = mode; store.set('studio-live', mode);
  document.querySelectorAll('[data-live]').forEach((b) => b.classList.toggle('on', b.dataset.live === mode));
}
/* AS YOU TYPE: a pause in typing is a save. */
let typeT = 0;
function liveTyped() {
  clearTimeout(typeT);
  if (LIVE.mode !== 'type' || !P || !S.sim.running || S.sim.path !== P.path) return;
  typeT = setTimeout(() => saveAll().catch((e) => status(e.message, 'bad')), 600);
}

// ---------------------------------------------------------------- where it stopped

function liveFault() {
  const f = S.sim && S.sim.fault;
  if (!f || f.serial === LIVE.fault) return;
  LIVE.fault = f.serial;
  if (!P || f.app !== P.path) return;
  const calls = f.stack.filter((p) => p.path && p !== f.at);
  const list = [];
  if (f.at) list.push({ path: f.at.path, file: f.at.file, line: f.at.line, col: 1, severity: 'error', message: `the app ${f.message}, in ${f.at.fn}()` });
  const seen = new Set(f.at ? [f.at.path + f.at.line] : []);
  for (const c of calls) if (!seen.has(c.path + c.line)) { seen.add(c.path + c.line); list.push({ path: c.path, file: c.file, line: c.line, col: 1, severity: 'note', message: `called from ${c.fn}()` }); }
  if (!list.length) list.push({ path: null, file: P.name, line: 1, col: 1, severity: 'error', message: 'the app ' + f.message + ', outside its own files' });
  showProblems(list);
  showPanel('problems');
  if (f.at) openFile(f.at.path, f.at.line, 1);
  const where = f.at ? `${f.at.path}:${f.at.line}` : '';
  if (f.kind === 'crash') { $('sim').src = 'about:blank'; idle(`\n  .-- STOPPED ${'-'.repeat(20)}.\n    ${f.message}\n    ${where}\n  '${'-'.repeat(32)}'\n`); }
  liveMark('bad', (f.kind === 'crash' ? 'stopped at ' : 'stuck at ') + where + ': save a fix and it runs again');
  status(`The app ${f.message}: ${where}`, 'bad');
}

// ---------------------------------------------------------------- which line drew this

function setPicking(on) {
  LIVE.picking = on;
  document.querySelectorAll('[data-a=pick]').forEach((b) => b.classList.toggle('on', on));
  try { $('sim').contentWindow.studioPicking = on; $('sim').contentWindow.studioCursor(); } catch (e) { /* nothing running */ }
}
window.studioPicked = async (col, row) => {
  setPicking(false);
  if (!S.sim.running) return;
  const project = P && S.sim.path === P.path;
  const r = await api('sim/who', { col, row }).catch((e) => ({ lines: [], error: e.message }));
  if (!r.lines.length) { status(r.error || 'Nothing in the app draws there: the board drew that itself', 'bad'); return; }
  if (!project) await openProject(S.sim.path, { quiet: true });
  const at = r.lines[0];
  await openFile(at.path, at.line, 1);
  flashLine(at.line);
  const other = r.lines.slice(1).map((l) => `${l.path}:${l.line}`);
  status(`Column ${col}, row ${row}: ${at.path}:${at.line} in ${at.fn}()` + (other.length ? '   also drawn by ' + other.slice(0, 4).join(', ') : ''), 'good');
  LIVE.last = { col, row, lines: r.lines };
};
function flashLine(n) {
  const view = panes[0].view && focusPane.view ? focusPane.view : panes[0].view;
  if (!view) return;
  requestAnimationFrame(() => {
    const l = view.state.doc.line(Math.min(n, view.state.doc.lines));
    const at = view.domAtPos(l.from).node;
    const row = (at.nodeType === 1 ? at : at.parentElement).closest('.cm-line');
    if (!row) return;
    row.classList.add('found');
    setTimeout(() => row.classList.remove('found'), 1200);
  });
}

// ---------------------------------------------------------------- variables

const SPARK = 24;
function spark(h) {
  /* 12 cells of braille, two samples a cell, four levels: what the value did while you watched */
  const lo = Math.min(...h), hi = Math.max(...h);
  if (hi === lo) return '';
  const lv = h.map((x) => Math.min(3, Math.floor((x - lo) / (hi - lo) * 4)));
  while (lv.length < SPARK) lv.unshift(-1);
  const L = [0x40, 0x04, 0x02, 0x01], R = [0x80, 0x20, 0x10, 0x08];
  let s = '';
  for (let i = 0; i < SPARK; i += 2) s += String.fromCharCode(0x2800 + (lv[i] < 0 ? 0 : L[lv[i]]) + (lv[i + 1] < 0 ? 0 : R[lv[i + 1]]));
  return s;
}
const isNumber = (v) => 'iuf'.includes(v.kind) && typeof v.value === 'number';
function showValue(v) {
  if (v.kind === 'f' && typeof v.value === 'number') return String(+v.value.toPrecision(6));
  if (v.kind === 's') return '"' + v.value + '"';
  if (v.kind === 'bool') return v.value ? 'true' : 'false';
  if (v.word) return v.word;
  return String(v.value ?? '');
}
function varRow(v, depth, out) {
  const last = LIVE.hist.get(v.path) || { shown: null, h: [], hot: 0 };
  const shown = showValue(v);
  if (last.shown !== null && last.shown !== shown) last.hot = 4; else if (last.hot) last.hot--;
  last.shown = shown;
  if (isNumber(v)) { last.h.push(v.value); if (last.h.length > SPARK) last.h.shift(); }
  LIVE.hist.set(v.path, last);
  const group = v.kind === '{', open = LIVE.open.has(v.path);
  const can = isNumber(v) || v.kind === 'bool' || v.kind === 's';
  out.push(`<div class="vr${last.hot ? ' hot' : ''}" data-path="${esc(v.path)}" data-rva="${v.rva}" data-kind="${v.kind}" data-size="${v.size}"${can ? ' data-can' : ''}>` +
    `<span class="vn" style="padding-left:${depth * 2}ch">${group ? (open ? '- ' : '+ ') : '  '}${esc(v.name)}</span>` +
    `<span class="vv">${esc(shown)}</span><span class="vs">${isNumber(v) ? spark(last.h) : ''}</span><span class="vt">${esc(v.type.replace(/\b_Bool\b/, 'bool'))}</span></div>`);
  for (const k of v.items || []) varRow(k, depth + 1, out);
}
async function pollVars() {
  clearTimeout(LIVE.timer);
  const el_ = $('vars');
  const seen = el_ && el_.offsetParent !== null;
  if (seen && !LIVE.edit) {
    try {
      const r = await api('sim/vars', { open: [...LIVE.open] });
      if (!LIVE.edit) drawVars(r);
    } catch (e) { /* next time */ }
  }
  LIVE.timer = setTimeout(pollVars, seen ? 300 : 1000);
}
function drawVars(r) {
  const box = $('vars');
  if (!r.running || !r.vars.length) {
    box.innerHTML = `<div class="none-dim">${r.running ? 'This app keeps no variables of its own.' : S.sim.live === false ? 'The simulator reads variables on Windows.' : 'Nothing is running.'}</div>`;
    return;
  }
  if (!LIVE.first && LIVE.open.size === 0) {                     // the app's one big struct, open from the start
    LIVE.first = true;
    const big = r.vars.filter((v) => v.kind === '{' && v.type.startsWith('struct')).sort((a, b) => b.size - a.size)[0];
    if (big) LIVE.open.add(big.path);
  }
  const q = $('vars-q').value.trim().toLowerCase(), out = [];
  let unit = '';
  const units = new Set(r.vars.map((v) => v.unit)).size > 1;
  for (const v of r.vars) {
    if (q && !JSON.stringify(v).toLowerCase().includes(q)) continue;
    if (units && v.unit !== unit) { unit = v.unit; out.push(`<div class="vu">${esc(unit)}</div>`); }
    varRow(v.scope ? { ...v, name: `${v.name}  in ${v.scope}()` } : v, 0, out);
  }
  const top = box.parentElement.scrollTop;
  box.innerHTML = out.join('');
  box.parentElement.scrollTop = top;
}
async function pokeVar(d, value) {
  await api('sim/poke', { rva: +d.rva, kind: d.kind, size: +d.size, value }).catch((e) => status(e.message, 'bad'));
}
function wireVars() {
  const box = $('vars');
  const row = (e) => e.target.closest('.vr');
  box.addEventListener('pointerdown', (e) => {
    const r = row(e);
    if (!r || e.button || LIVE.edit) return;
    if (r.dataset.kind === '{') {
      const p = r.dataset.path;
      if (LIVE.open.has(p)) LIVE.open.delete(p); else LIVE.open.add(p);
      pollVars();
      return;
    }
    if (!e.target.classList.contains('vv') || r.dataset.can === undefined) return;
    e.preventDefault();
    if (r.dataset.kind === 'bool') { pokeVar(r.dataset, e.target.textContent !== 'true'); return; }
    LIVE.drag = { d: { ...r.dataset }, x: e.clientX, from: parseFloat(e.target.textContent), moved: false, id: e.pointerId, text: e.target.textContent };
    box.setPointerCapture(e.pointerId);
  });
  box.addEventListener('pointermove', (e) => {
    const g = LIVE.drag;
    if (!g || g.d.kind === 's') return;
    const dx = Math.trunc((e.clientX - g.x) / 4);
    if (!g.moved && Math.abs(e.clientX - g.x) < 5) return;
    g.moved = true;
    const step = g.d.kind === 'f' ? Math.max(1e-3, Math.abs(g.from) / 100) : Math.max(1, Math.round(Math.abs(g.from) / 100));
    pokeVar(g.d, g.d.kind === 'f' ? g.from + dx * step : Math.round(g.from + dx * step));
  });
  box.addEventListener('pointerup', () => {
    const g = LIVE.drag; LIVE.drag = null;
    if (!g || g.moved) { if (g) pollVars(); return; }
    const cell = box.querySelector(`.vr[data-path="${CSS.escape(g.d.path)}"] .vv`);
    if (!cell) return;
    LIVE.edit = g.d;
    cell.innerHTML = '<input type="text" spellcheck="false">';
    const i = cell.firstChild;
    i.value = g.d.kind === 's' ? g.text.slice(1, -1) : g.text;
    i.select(); i.focus();
    let done = false;
    const end = async (keep) => { if (done) return; done = true; const t = i.value; if (keep) await pokeVar(g.d, t); LIVE.edit = null; pollVars(); };
    i.addEventListener('keydown', (e) => { e.stopPropagation(); if (e.key === 'Enter') end(true); else if (e.key === 'Escape') end(false); });
    i.addEventListener('blur', () => end(true));
  });
  $('vars-q').addEventListener('input', pollVars);
  pollVars();
}
function liveWire() {
  document.addEventListener('click', (e) => {
    const b = e.target.closest('[data-live], [data-a=pick]');
    if (!b) return;
    if (b.dataset.live) setLiveMode(b.dataset.live);
    else if (!S.sim.running) status('Run the app first', 'bad');
    else setPicking(!LIVE.picking);
  });
  setLiveMode(LIVE.mode);
  wireVars();
}
