'use strict';
/* SCREENS: the running app on all three shapes at once, and every piece of a
   screen a thing to pick up. The pieces are the app's own drawing calls, traced
   for one frame (server.py design(), sim/trace), so there is no second format:
   moving a piece changes the numbers in its call in main.c, the save swaps the
   code in, and the app has not lost its place. csource.js reads and writes C. */

const D = { on: false, views: [], pick: null, tool: null, drag: null, calls: new Map(), undo: [], redo: [], busy: false, timer: 0, use: false, art: null, ink: 15, glyph: '#', brush: 'draw' };
const SHAPE_NAME = { tall: 'TALL', wide: 'SIDEWAYS', square: 'SQUARE' };
const TOOLS = {
  text: { name: 'text', needs: null, code: (r) => `lap_put_str(${r.x}, ${r.y}, "TEXT", LAP_ATTR(LAP_WHITE | LAP_BRIGHT, LAP_BLACK));` },
  box: { name: 'box', code: (r) => `lap_box(${r.x}, ${r.y}, ${r.w}, ${r.h}, "BOX", LAP_ATTR(LAP_CYAN, LAP_BLACK));` },
  fill: { name: 'fill', code: (r) => `lap_fill(${r.x}, ${r.y}, ${r.w}, ${r.h}, ' ', LAP_ATTR(LAP_WHITE, LAP_BLUE));` },
  line: { name: 'line', code: (r) => r.tall ? `lap_vline(${r.x}, ${r.y}, ${r.h}, LAP_ATTR(LAP_CYAN, LAP_BLACK));` : `lap_hline(${r.x}, ${r.y}, ${r.w}, LAP_ATTR(LAP_CYAN, LAP_BLACK));` },
  meter: { name: 'meter', needs: 'lakeshark_ui.h', code: (r) => `lap_ui_meter(${r.x}, ${r.y}, ${r.w}, 0.5f, LAP_GREEN);` },
  chip: { name: 'chip', needs: 'lakeshark_ui.h', code: (r) => `lap_ui_chip(${r.x}, ${r.y}, "CHIP", true, LAP_GREEN);` },
  digit: { name: 'big digit', code: (r) => `lap_big_char(${r.x}, ${r.y}, '0', LAP_ATTR(LAP_YELLOW | LAP_BRIGHT, LAP_BLACK));` },
};

// ---------------------------------------------------------------- the source behind the pieces

async function bufOf(path) {
  if (!P.files.has(path)) {
    const j = await api('file?' + pq(P.path) + '&path=' + encodeURIComponent(path));
    P.files.set(path, { path, kind: 'text', state: CM.EditorState.create({ doc: j.text, extensions: extensions() }), saved: j.text });
  }
  return P.files.get(path);
}
const textOf = (path) => { const b = P.files.get(path); return b ? docOf(P, b).toString() : ''; };
function dispatchTo(path, spec) {
  const b = P.files.get(path), pn = panes.find((x) => x.path === path && x.view);
  if (pn) pn.view.dispatch(spec); else b.state = b.state.update(spec).state;
}
/* One edit to the source: undoable here and in the editor, saved, and swapped into the running app. */
async function applyEdit(path, change, what) {
  await bufOf(path);
  dispatchTo(path, { changes: change, userEvent: 'input.design' });
  D.undo.push(path); D.redo = [];
  status(what, 'good');
  await settle();
}
async function settle() {
  D.busy = true; drawDesignBar();
  try { await saveAll(); await LIVE.swapping; await retrace(); } finally { D.busy = false; D.drag = null; drawDesignBar(); drawOverlays(); }
}
async function designStep(back) {
  const path = (back ? D.undo : D.redo).pop();
  if (!path) return;
  (back ? D.redo : D.undo).push(path);
  const b = P.files.get(path), pn = panes.find((x) => x.path === path && x.view), f = back ? CM.undo : CM.redo;
  if (pn) f(pn.view); else f({ state: b.state, dispatch: (tr) => { b.state = tr.state; } });
  status((back ? 'Undid' : 'Did again') + ' the last change to ' + path);
  await settle();
}

/* What the call's arguments are called: from the API, or from the app's own function. */
function argNames(call, path) {
  if (!D.sigs) { D.sigs = new Map(); for (const e of (apiData ? apiData.entries : [])) if (e.signature) D.sigs.set(e.name, CSRC.params(e.signature)); }
  if (D.sigs.has(call)) return D.sigs.get(call);
  const f = CSRC.findFunction(textOf(path), call);
  return f ? f.params : [];
}
/* The nth step out of a traced call: 0 is the drawing call itself, 1 the app function it stands in, called from there. */
function levelOf(c, k) {
  const at = c.at[k];
  if (!at) return null;
  const name = k ? c.at[k - 1].fn : c.call, text = textOf(at.path);
  const call = CSRC.findCallAt(text, at.line, at.col, name);
  return call && { ...at, name, call, names: argNames(name, at.path), key: at.path + ':' + call.start };
}
const POS = { x: ['x', 'col', 'left', 'cx'], y: ['y', 'row', 'top', 'cy'], w: ['w', 'width', 'len', 'wide'], h: ['h', 'height', 'rows', 'high'] };
function argOf(l, what) { for (const n of POS[what]) { const i = l.names.indexOf(n); if (i >= 0 && l.call.args[i]) return i; } return -1; }
/* Follow an argument out to where its number stands: row(4, 9) for the `y` that row() was given. */
function rootOf(c, k, what) {
  const l = levelOf(c, k);
  if (!l) return null;
  const i = argOf(l, what);
  if (i < 0) return null;
  const word = l.call.args[i].text, f = CSRC.findFunction(textOf(l.path), l.fn), n = f ? f.params.indexOf(word) : -1;
  if (n >= 0 && c.at[k + 1]) {
    const up = levelOf(c, k + 1);
    if (up && up.call.args[n]) { const j = POS_OF(up.names[n]) || what; const r = rootOf(c, k + 1, j); return r && r.arg.from === up.call.args[n].from ? r : rootAt(c, k + 1, up, n); }
  }
  return { l, arg: l.call.args[i] };
}
const POS_OF = (n) => Object.keys(POS).find((k) => POS[k].includes(n));
function rootAt(c, k, l, i) {
  const f = CSRC.findFunction(textOf(l.path), l.fn), n = f ? f.params.indexOf(l.call.args[i].text) : -1;
  const up = n >= 0 && c.at[k + 1] ? levelOf(c, k + 1) : null;
  return up && up.call.args[n] ? rootAt(c, k + 1, up, n) : { l, arg: l.call.args[i] };
}

// ---------------------------------------------------------------- the three screens

function makeDesignPanel() {
  panel('design', 'Screens', `<div class="bar ds-bar" id="ds-bar"></div><div class="ds-views" id="ds-views"><pre class="idle">\n   Run (F5), and the app stands here\n   tall, sideways and square\n</pre></div><div class="ds-look" id="ds-look"></div>`);
  PRESETS.Screens = { type: 'split', dir: 'row', sizes: [66, 34], children: [tabsNode(['design', 'run'], 'design'),
    { type: 'split', dir: 'col', sizes: [72, 28], children: [tabsNode(['editor']), tabsNode(['problems', 'tests', 'check', 'vars', 'air', 'explorer', 'simlog'])] }] };
  drawDesignBar();
}
const designSeen = () => { const n = PANELS.design && PANELS.design.el; return !!(n && n.offsetParent !== null); };

async function designOpen(on) {
  D.on = on;
  if (!on) { D.views = []; $('ds-views').innerHTML = ''; await api('design', { on: false }).catch(() => {}); if (S.sim.running && !popped) loadSim(); return; }
  if (!S.sim.running || !P || S.sim.path !== P.path) { D.on = false; return; }
  const r = await api('design', { on: true });
  $('sim').src = 'about:blank';
  idle('\n   the app is on the Screens panel\n');
  $('ds-views').innerHTML = r.views.map((v) => `<figure class="ds-view" data-shape="${v.shape}"><figcaption><b>${SHAPE_NAME[v.shape]}</b><span></span></figcaption>` +
    `<div class="ds-glass"><iframe src="screen/screen.html?fit=0&amp;sim=${v.sim}&amp;t=${Date.now()}" tabindex="-1"></iframe><canvas></canvas></div></figure>`).join('');
  D.views = r.views.map((v) => { const n = $('ds-views').querySelector(`[data-shape=${v.shape}]`); return { ...v, node: n, frame: n.querySelector('iframe'), over: n.querySelector('canvas'), cap: n.querySelector('figcaption span'), calls: [], area: null }; });
  for (const w of D.views) wireView(w);
  sizeViews();
  await sleep(700);
  await retrace();
}
/* Same cell size on all three, as big as the room allows. */
const CELLS = { tall: [48, 50], wide: [100, 25], square: [48, 24] };
function sizeViews() {
  const box = $('ds-views');
  if (!D.views.length || !box.clientWidth) return;
  const px = (v) => { const c = glassOf(v); return c && c.width ? [c.width, c.height] : v.shape === 'wide' ? [1232, 568] : v.shape === 'square' ? [480, 480] : [568, 1232]; };
  const s = D.views.map((v) => px(v)), W = box.clientWidth - 40, H = box.clientHeight - 30;
  // tall on the left at full height; sideways and square stacked beside it when that shows them larger
  const t = s[D.views.findIndex((v) => v.shape === 'tall')], w = s[D.views.findIndex((v) => v.shape === 'wide')], q = s[D.views.findIndex((v) => v.shape === 'square')];
  const row = Math.min(W / (t[0] + w[0] + q[0]), H / Math.max(t[1], w[1], q[1]));
  const stack = Math.min(W / (t[0] + Math.max(w[0], q[0])), H / t[1], (H - 30) / (w[1] + q[1]));
  const k = Math.max(row, stack);
  box.classList.toggle('stack', stack > row);
  D.views.forEach((v, i) => { const g = v.node.querySelector('.ds-glass'); g.style.width = Math.floor(s[i][0] * k) + 'px'; g.style.height = Math.floor(s[i][1] * k) + 'px'; });
  requestAnimationFrame(drawOverlays);
}
function glassOf(v) { try { return v.frame.contentDocument.getElementById('screen'); } catch (e) { return null; } }
/* Where the app's cells are on this view: the size of one, and where the app's own area starts. */
function scaleOf(v) {
  const c = glassOf(v);
  if (!c || !v.area || !v.area[4]) return null;
  const r = c.getBoundingClientRect();
  return { l: r.left, t: r.top, cw: r.width / v.area[4], ch: r.height / v.area[5], ax: v.area[0], ay: v.area[1], w: r.width, h: r.height };
}
async function retrace() {
  if (!D.on || !D.views.length) return;
  const got = await Promise.all(D.views.map((v) => api('sim/trace', { sim: v.sim }).catch(() => ({ calls: [], area: null }))));
  const files = new Set(got.flatMap((r) => r.calls.flatMap((c) => c.at.map((a) => a.path))));
  for (const f of files) await bufOf(f);
  D.views.forEach((v, i) => {
    v.calls = got[i].calls; if (got[i].area) v.area = got[i].area;
    for (const c of v.calls) { const l = levelOf(c, 0); c.key = l ? l.key : c.at[0].path + ':' + c.at[0].line; c.keys = c.at.map((_, k) => (levelOf(c, k) || {}).key); }
    const cut = cutOff(v);
    setHtml(v.cap, v.area ? `${v.area[2]} x ${v.area[3]}` + (cut.length ? ` <button class="key tiny bad" data-cut="${esc(v.shape)}">${cut.length} cut off</button>` : '') : '');
  });
  if (D.pick) { const c = same(D.pick.key); if (c) D.pick = { ...D.pick, ...c }; }
  drawOverlays();
  if (!D.art && !(document.activeElement && document.activeElement.dataset.arg !== undefined)) drawLook();
}
/* Words that run past the edge of a screen: what goes wrong when an app is only tried on one shape. */
function cutOff(v) {
  if (!v.area) return [];
  return v.calls.filter((c) => /put_str|put_glass|ui_chip/.test(c.call) && c.rects.some(([x, y, w]) => (x + w > v.area[2] || x < 0) && y >= 0 && y < v.area[3]));
}
function same(key) {
  for (const v of D.views) for (const c of v.calls) { const k = (c.keys || []).indexOf(key); if (k >= 0) return { c, k }; }
  return null;
}
/* All the places on one view that the picked call covers (a helper covers what it draws). */
function rectsOf(v, key) { return v.calls.filter((c) => (c.keys || []).includes(key)).flatMap((c) => c.rects); }
function around(rs) {
  if (!rs.length) return null;
  const x = Math.min(...rs.map((r) => r[0])), y = Math.min(...rs.map((r) => r[1]));
  return [x, y, Math.max(...rs.map((r) => r[0] + r[2])) - x, Math.max(...rs.map((r) => r[1] + r[3])) - y];
}

const css = (n) => getComputedStyle(document.documentElement).getPropertyValue(n).trim();
function drawOverlays() {
  for (const v of D.views) {
    const s = scaleOf(v), o = v.over, box = o.getBoundingClientRect(), k = devicePixelRatio || 1;
    if (!s || !box.width) continue;
    o.width = Math.round(box.width * k); o.height = Math.round(box.height * k);
    const g = o.getContext('2d'); g.scale(k, k);
    const at = ([x, y, w, h]) => [s.l + (x + s.ax) * s.cw, s.t + (y + s.ay) * s.ch, w * s.cw, h * s.ch];
    if (D.use) continue;
    for (const c of cutOff(v)) for (const [x, y, w] of c.rects) if (x + w > v.area[2]) {
      const [px, py, , ph] = at([v.area[2] - 1, y, 1, 1]);
      g.fillStyle = '#f86868'; g.fillRect(px + s.cw - 4, py, 4, ph);
    }
    if (D.tool && D.drag && D.drag.v === v && D.drag.rect) {
      const [x, y, w, h] = at(D.drag.rect);
      g.strokeStyle = '#fb642b'; g.lineWidth = 2; g.strokeRect(x + 1, y + 1, w - 2, h - 2);
    }
    if (D.hover && D.hover.v === v && !D.drag) { g.strokeStyle = 'rgba(255,255,255,.55)'; g.lineWidth = 1; for (const r of rectsOf(v, D.hover.key)) { const [x, y, w, h] = at(r); g.strokeRect(x + .5, y + .5, w - 1, h - 1); } }
    if (!D.pick) continue;
    const rs = rectsOf(v, D.pick.key), d = D.drag && D.drag.kind !== 'new' ? D.drag : null;
    for (const r of rs) {
      let [x, y, w, h] = at(r);
      if (d && (d.dx || d.dy)) {
        if (d.kind === 'move') {
          const glass = glassOf(v), q = glass.width / s.w;
          g.fillStyle = 'rgba(0,0,0,.72)'; g.fillRect(x, y, w, h);
          g.drawImage(glass, (x - s.l) * q, (y - s.t) * q, w * q, h * q, x + d.dx * s.cw, y + d.dy * s.ch, w, h);
          x += d.dx * s.cw; y += d.dy * s.ch;
        } else { w += d.dx * s.cw; h += d.dy * s.ch; }
      }
      g.strokeStyle = '#fb642b'; g.lineWidth = 2; g.strokeRect(x - 1, y - 1, w + 2, h + 2);
      if (canSize() && rs.length === 1) { g.fillStyle = '#fb642b'; g.fillRect(x + w - 5, y + h - 5, 10, 10); }
    }
  }
}
const canSize = () => D.pick && ['w', 'h'].some((a) => rootOf(D.pick.c, D.pick.k, a));

// ---------------------------------------------------------------- the hand

function cellAt(v, e) {
  const s = scaleOf(v), b = v.over.getBoundingClientRect();
  if (!s) return null;
  return [Math.floor((e.clientX - b.left - s.l) / s.cw) - s.ax, Math.floor((e.clientY - b.top - s.t) / s.ch) - s.ay];
}
/* What is under a cell, the smallest first: a word before the box it stands in. */
function under(v, [x, y]) {
  const hit = v.calls.map((c, i) => ({ c, i, r: c.rects.find((r) => x >= r[0] && x < r[0] + r[2] && y >= r[1] && y < r[1] + r[3]) })).filter((h) => h.r);
  hit.sort((a, b) => a.r[2] * a.r[3] - b.r[2] * b.r[3] || b.i - a.i);
  return hit.map((h) => h.c);
}
function pickCall(c, k = 0) { D.pick = c ? { c, k, key: (c.keys || [])[k] || c.key } : null; drawOverlays(); drawLook(); if (c) showSource(); }
function showSource() {
  const at = D.pick.c.at[D.pick.k];
  openFile(at.path, at.line, at.col || 1).then(() => flashLine(at.line)).catch(() => {});
}
function wireView(v) {
  const o = v.over;
  const corner = (e) => {
    if (!D.pick || !canSize()) return false;
    const rs = rectsOf(v, D.pick.key), s = scaleOf(v), b = o.getBoundingClientRect();
    if (rs.length !== 1 || !s) return false;
    const [x, y, w, h] = rs[0];
    return Math.abs(e.clientX - b.left - (s.l + (x + w + s.ax) * s.cw)) < 9 && Math.abs(e.clientY - b.top - (s.t + (y + h + s.ay) * s.ch)) < 9;
  };
  o.addEventListener('pointerdown', (e) => {
    if (e.button || D.busy) return;
    const at = cellAt(v, e); if (!at) return;
    o.setPointerCapture(e.pointerId);
    if (D.tool) { D.drag = { kind: 'new', v, from: at, rect: [at[0], at[1], 1, 1] }; drawOverlays(); return; }
    if (corner(e)) { D.drag = { kind: 'size', v, px: [e.clientX, e.clientY], dx: 0, dy: 0 }; return; }
    const list = under(v, at), on = D.pick && rectsOf(v, D.pick.key).some((r) => at[0] >= r[0] && at[0] < r[0] + r[2] && at[1] >= r[1] && at[1] < r[1] + r[3]);
    if (!list.length) { pickCall(null); return; }
    D.drag = { kind: 'move', v, from: at, px: [e.clientX, e.clientY], dx: 0, dy: 0, again: on };
    if (!on) { D.stack = list; pickCall(list[0]); }
  });
  o.addEventListener('pointermove', (e) => {
    const at = cellAt(v, e), d = D.drag; if (!at || (d && (d.done || d.v !== v))) return;
    if (!d) {
      o.style.cursor = D.tool ? 'crosshair' : corner(e) ? 'nwse-resize' : 'default';
      const c = D.tool ? null : under(v, at)[0], key = c && c.key;
      if (key !== (D.hover && D.hover.key) || (D.hover && D.hover.v !== v)) { D.hover = c ? { v, key } : null; drawOverlays(); }
      return;
    }
    if (d.kind === 'new') { d.rect = [Math.min(d.from[0], at[0]), Math.min(d.from[1], at[1]), Math.abs(at[0] - d.from[0]) + 1, Math.abs(at[1] - d.from[1]) + 1]; drawOverlays(); return; }
    const s = scaleOf(v), dx = Math.round((e.clientX - d.px[0]) / s.cw), dy = Math.round((e.clientY - d.px[1]) / s.ch);  // by the hand's way: the views may have changed size under it
    if (dx !== d.dx || dy !== d.dy) { d.dx = dx; d.dy = dy; drawOverlays(); }
  });
  o.addEventListener('pointerup', async (e) => {
    const d = D.drag; if (!d || d.done || d.v !== v) return;
    d.done = true;
    if (d.kind === 'new') { D.drag = null; await addPiece(v, d.rect); return; }
    if (d.dx || d.dy) { await movePiece(d.kind === 'size' ? ['w', 'h'] : ['x', 'y'], d.dx, d.dy); return; }
    D.drag = null;
    if (d.again) {                                     // a second click on the same spot: what is behind it
      const list = under(v, d.from), i = list.findIndex((c) => (c.keys || []).includes(D.pick.key));
      pickCall(list[(i + 1) % list.length]);
    }
  });
  o.addEventListener('pointerleave', () => { if (D.hover) { D.hover = null; drawOverlays(); } });
  v.frame.addEventListener('load', () => {              // the screen in a frame settles after the frame does: the marks follow the screen
    const c = glassOf(v); if (!c) return;
    new v.frame.contentWindow.ResizeObserver(() => drawOverlays()).observe(c);
  });
  v.frame.addEventListener('load', () => { let n = 0; const t = setInterval(() => { const c = glassOf(v); if ((c && c.width > 300) || ++n > 40) { clearInterval(t); sizeViews(); if (D.views.every((x) => (glassOf(x) || {}).width > 300)) retrace(); } }, 150); });
}
async function movePiece([a, b], dx, dy) {
  const edits = [], miss = [];
  for (const [what, d] of [[a, dx], [b, dy]]) {
    if (!d) continue;
    const r = rootOf(D.pick.c, D.pick.k, what);
    if (!r) { miss.push(what); continue; }
    edits.push({ path: r.l.path, from: r.arg.from, to: r.arg.to, insert: CSRC.add(r.arg.text, d), was: r.arg.text });
  }
  if (!edits.length) { D.drag = null; drawOverlays(); status(miss.length ? `This call takes no ${miss.join(' or ')}` : 'Nothing to change', 'bad'); return; }
  const path = edits[0].path;
  await bufOf(path);
  const mine = edits.filter((e) => e.path === path).sort((p, q) => p.from - q.from);
  await applyEdit(path, mine.map(({ from, to, insert }) => ({ from, to, insert })), mine.map((e) => `${e.was} is now ${e.insert}`).join(', ') + '  in ' + path);
}
async function addPiece(v, [x, y, w, h]) {
  const t = TOOLS[D.tool]; if (!t) return;
  const path = (P.tree || []).some((f) => f.path === 'main.c') ? 'main.c' : (D.views[0].calls[0] || { at: [{ path: curPath() }] }).at[0].path;
  await bufOf(path);
  let text = textOf(path);
  const at = CSRC.place(text);
  if (!at) { status('No draw() in ' + path + ' to put it in', 'bad'); D.tool = null; drawDesignBar(); return; }
  if (w === 1 && h === 1) { w = D.tool === 'box' || D.tool === 'fill' ? 16 : 20; h = D.tool === 'box' || D.tool === 'fill' ? 5 : 1; }
  const tall = h > w, W = v.area[2], H = v.area[3], r = { x, y, w: Math.max(w, 2), h: Math.max(h, D.tool === 'box' ? 2 : 1), tall };
  // edge to edge on this shape is edge to edge on every shape; near the far edge stays near it
  const cols = CSRC.sizeName(text, at.fn, 'lap_cols'), rows = CSRC.sizeName(text, at.fn, 'lap_rows');
  if (x <= 4 && Math.abs(W - x - r.w - x) <= 2 && w > W / 2) r.w = `${cols} - ${W - r.w}`.replace(/ - 0$/, '');
  else if (x > W / 2 && x + r.w >= W - 2) r.x = `${cols} - ${W - x}`;
  if (y > H * 2 / 3 && y + r.h >= H - 6) r.y = `${rows} - ${H - y}`;
  const lines = `${at.indent}${t.code(r)}\n`, changes = [{ from: at.at, to: at.at, insert: lines }];
  if (t.needs && !text.includes(t.needs)) { const i = text.indexOf('#include'); changes.unshift({ from: i, to: i, insert: `#include "${t.needs}"\n` }); }
  D.tool = null; D.pick = null;
  await applyEdit(path, changes, `A ${t.name} in ${at.fn}()`);
  const line = CSRC.lineOf(textOf(path), at.at + (changes.length > 1 ? changes[0].insert.length : 0));
  for (const view of D.views) { const c = view.calls.find((k) => k.at[0].path === path && k.at[0].line === line); if (c) { pickCall(c); break; } }
}
async function removePiece() {
  const l = D.pick && levelOf(D.pick.c, D.pick.k); if (!l) return;
  const cut = CSRC.removal(textOf(l.path), l.call);
  if (!cut) { status('This call is part of a longer expression: change it in the editor', 'bad'); return; }
  D.pick = null;
  await applyEdit(l.path, cut, `Took ${l.name}() out of ${l.path}:${l.line}`);
}
async function setArg(i, value) {
  const l = D.pick && levelOf(D.pick.c, D.pick.k); if (!l || !l.call.args[i] || l.call.args[i].text === value || !value.trim()) return;
  const a = l.call.args[i];
  await applyEdit(l.path, { from: a.from, to: a.to, insert: value }, `${l.names[i] || 'argument'}: ${a.text} is now ${value}`);
}
/* Hold a piece to an edge: the number is written from lap_cols() or lap_rows(), so every shape keeps it. */
async function anchor(side) {
  const across = 'LCR'.includes(side), what = across ? 'x' : 'y', r = rootOf(D.pick.c, D.pick.k, what);
  const v = D.views.find((w) => rectsOf(w, D.pick.key).length) || D.views[0], box = around(rectsOf(v, D.pick.key));
  if (!r || !box) { status(`This call takes no ${what}`, 'bad'); return; }
  const text = textOf(r.l.path), size = CSRC.sizeName(text, r.l.fn, across ? 'lap_cols' : 'lap_rows');
  const total = v.area[across ? 2 : 3], pos = box[across ? 0 : 1], len = box[across ? 2 : 3];
  const insert = 'LT'.includes(side) ? String(pos > total / 2 ? 1 : Math.max(0, pos)) : side === 'C' || side === 'M' ? `(${size} - ${len}) / 2` : `${size} - ${pos + len > total / 2 && pos + len <= total ? total - pos : len + 1}`;
  await applyEdit(r.l.path, { from: r.arg.from, to: r.arg.to, insert }, `${what}: ${r.arg.text} is now ${insert}`);
}

// ---------------------------------------------------------------- the bar, and what is picked

function drawDesignBar() {
  const n = $('ds-bar'); if (!n) return;
  setHtml(n, `<b>PUT</b>` + Object.entries(TOOLS).map(([k, t]) => `<button class="key small${D.tool === k ? ' on' : ''}" data-tool="${k}">${t.name}</button>`).join('') +
    `<span class="grow"></span><span class="ds-busy">${D.busy ? 'writing' : ''}</span><button class="key small" data-d="undo"${D.undo.length ? '' : ' disabled'}>undo</button><button class="key small" data-d="redo"${D.redo.length ? '' : ' disabled'}>redo</button>` +
    `<button class="key small${D.use ? ' on' : ''}" data-d="use">use the app</button><button class="key small" data-d="art">art</button>`);
}
const swatch = (n, on, what) => `<button class="sw${on ? ' on' : ''}" data-${what}="${n}" style="background:${PALETTE[n]}" aria-label="${CSRC.colour(n)}"></button>`;
const PALETTE = ['#000000', '#b04848', '#488c58', '#b08838', '#386ca0', '#8858a0', '#388c98', '#a8b0b8', '#606870', '#f86868', '#68e078', '#f8c850', '#68b4f8', '#d888f8', '#58e0e0', '#f0f4f8'];
/* Written only when it changed: a button being pressed must stay the same button. */
function setHtml(n, html) { if (n.lastHtml !== html) { n.lastHtml = html; n.innerHTML = html; } }
function drawLook() {
  const n = $('ds-look'); if (!n) return;
  if (D.art) { drawArt(); return; }
  n.classList.remove('art');
  if (!D.pick) {
    const cuts = D.views.flatMap((v) => cutOff(v).map((c) => ({ v, c })));
    setHtml(n, cuts.length ? `<div class="ds-cuts">` + cuts.slice(0, 8).map(({ v, c }, i) => { const r = c.rects.find(([x, , w]) => x + w > v.area[2]) || c.rects[0];
      return `<button class="ds-cut" data-cutpick="${i}"><b>${SHAPE_NAME[v.shape]}</b> ${esc(c.at[0].path)}:${c.at[0].line} runs ${Math.max(1, r[0] + r[2] - v.area[2])} past the edge</button>`; }).join('') + '</div>' : '');
    D.cuts = cuts;
    return;
  }
  const c = D.pick.c, l = levelOf(c, D.pick.k);
  const path = c.at.map((a, k) => ({ k, name: k ? c.at[k - 1].fn : c.call })).reverse();
  let html = `<div class="ds-path"><button class="ds-where" data-d="source">${esc(c.at[D.pick.k].path)}:${c.at[D.pick.k].line}</button>` +
    path.map((s) => `<button class="ds-lv${s.k === D.pick.k ? ' on' : ''}" data-level="${s.k}">${esc(s.name)}</button>`).join('<i>&gt;</i>') +
    `<span class="grow"></span><span class="ds-hold"><i>HOLD</i>${[...'LCR'].map((s) => `<button class="key small" data-hold="${s}">${{ L: 'left', C: 'center', R: 'right' }[s]}</button>`).join('')}` +
    `${[...'TMB'].map((s) => `<button class="key small" data-hold="${s}">${{ T: 'top', M: 'middle', B: 'bottom' }[s]}</button>`).join('')}</span><button class="key small" data-d="remove">delete</button></div>`;
  if (!l) html += `<div class="ds-none">This call comes out of a macro: change it in the editor</div>`;
  else {
    html += '<div class="ds-args">' + l.call.args.map((a, i) => {
      const lit = /^"(?:[^"\\]|\\.)*"$/.test(a.text);
      return `<label><span>${esc(l.names[i] || i + 1)}</span><input type="text" spellcheck="false" data-arg="${i}"${lit ? ' data-lit' : ''} value="${esc(lit ? CSRC.unquote(a.text.slice(1, -1)) : a.text)}" size="${Math.min(40, Math.max(4, a.text.length + 1))}"></label>`;
    }).join('') + '</div>';
    const i = l.names.findIndex((x) => x === 'attr' || x === 'a'), j = l.names.indexOf('hue');
    if (i >= 0 && l.call.args[i]) {
      const a = CSRC.attrOf(l.call.args[i].text);
      html += `<div class="ds-ink"><i>INK</i>${PALETTE.map((_, k) => swatch(k, a.fg === k, 'fg')).join('')}<i>GROUND</i>${PALETTE.map((_, k) => swatch(k, a.bg === k, 'bg')).join('')}</div>`;
    } else if (j >= 0 && l.call.args[j]) html += `<div class="ds-ink"><i>COLOR</i>${PALETTE.map((_, k) => swatch(k, CSRC.colourOf(l.call.args[j].text) === k, 'hue')).join('')}</div>`;
  }
  setHtml(n, html);
}

// ---------------------------------------------------------------- character art

/* What a cell of the board's font can hold in a string: ASCII, the sixteen quarter blocks (0x80 + TL 1, TR 2, BL 4,
   BR 8) and the shades 0x90..0x93. The quarters are drawn here as they stand on the glass. */
const run_ = (a, b) => Array.from({ length: b - a + 1 }, (_, i) => String.fromCharCode(a + i)).join('');
const GLYPHS = [' .:-=+*#%@', '/\\|_()<>[]{}', "'`,\"^~oOvVxX", run_(0x90, 0x93) + run_(0x81, 0x8e), '0123456789', run_(65, 90)];
function inkCell(g, c, x, y, w, h) {
  const n = c.charCodeAt(0), fill = g.fillStyle;
  if (n < 0x80) { if (c !== ' ') g.fillText(c, x + w / 2, y + h / 2); return; }
  if (n >= 0x90 && n <= 0x93) { g.globalAlpha = [.25, .5, .75, 1][n - 0x90]; g.fillRect(x, y, w, h); g.globalAlpha = 1; return; }
  for (let b = 0; b < 4; b++) if (n & (1 << b)) g.fillRect(x + (b & 1) * w / 2, y + (b >> 1) * h / 2, w / 2, h / 2);
  g.fillStyle = fill;
}
const faceOf = (c) => {
  const n = c.charCodeAt(0);
  if (n < 0x80) return c === ' ' ? '&nbsp;' : esc(c);
  if (n >= 0x90) return `<i class="q" style="opacity:${[.25, .5, .75, 1][n - 0x90]};background:currentColor"></i>`;
  return `<i class="q">${[0, 1, 2, 3].map((b) => `<s${n & (1 << b) ? ' class="f"' : ''}></s>`).join('')}</i>`;
};
async function openArt(at) {
  const files = (function walk(l) { return l.flatMap((f) => f.dir ? walk(f.children || f.items || []) : /\.(c|h|inc)$/.test(f.path) ? [f.path] : []); })(P.tree || []);
  const all = [];
  for (const f of files) { await bufOf(f).catch(() => {}); CSRC.arts(textOf(f)).forEach((a, i) => all.push({ path: f, i, name: a.name, kind: a.kind })); }
  if (!all.length) { status('No character art here yet: an array of strings, or the tile icon, opens as a drawing', 'bad'); return; }
  D.art = { all, at: Math.min(at || 0, all.length - 1) };
  loadArt();
}
function loadArt() {
  const s = D.art.all[D.art.at], a = CSRC.arts(textOf(s.path))[s.i];
  if (!a) { D.art = null; drawLook(); return; }
  const w = Math.max(...a.rows.map((r) => r.text.length));
  Object.assign(D.art, { kind: a.kind, w, rows: a.rows.map((r) => [...r.text.padEnd(w)]), was: a.rows.map((r) => r.text), steps: [] });
  D.glyph = a.kind === 'icon' ? 'f' : D.glyph;
  drawLook();
}
function drawArt() {
  const n = $('ds-look'), A = D.art, icon = A.kind === 'icon';
  n.classList.add('art');
  const pal = icon ? `<div class="ds-ink"><button class="sw none${D.glyph === '.' ? ' on' : ''}" data-glyph="." aria-label="clear"></button>${PALETTE.map((c, k) => `<button class="sw${D.glyph === k.toString(16) ? ' on' : ''}" data-glyph="${k.toString(16)}" style="background:${c}" aria-label="${CSRC.colour(k)}"></button>`).join('')}</div>`
    : `<div class="ds-glyphs">${GLYPHS.map((g) => '<span>' + [...g].map((c) => `<button class="gl${D.glyph === c ? ' on' : ''}" data-glyph="${esc(c)}">${faceOf(c)}</button>`).join('') + '</span>').join('')}</div>`;
  n.lastHtml = null;
  n.innerHTML = `<div class="ds-path"><select id="ds-arts" aria-label="Drawing">${A.all.map((s, i) => `<option value="${i}"${i === A.at ? ' selected' : ''}>${esc(s.name)}  ${esc(s.path)}</option>`).join('')}</select>` +
    `<span>${A.w} x ${A.rows.length}</span>${['draw', 'line', 'box', 'fill', 'type'].filter((b) => !icon || b !== 'type').map((b) => `<button class="key small${D.brush === b ? ' on' : ''}" data-brush="${b}">${b}</button>`).join('')}` +
    `${icon ? '' : `<button class="key small" data-grow="w+">+ col</button><button class="key small" data-grow="w-">- col</button><button class="key small" data-grow="h+">+ row</button><button class="key small" data-grow="h-">- row</button>`}` +
    `<button class="key small" data-grow="flip">mirror</button><span class="grow"></span><button class="key small" data-d="artback"${A.steps.length ? '' : ' disabled'}>undo</button><button class="key small primary" data-d="artsave">write it</button><button class="key small" data-d="artclose">close</button></div>` +
    `<div class="ds-artrow"><canvas id="ds-art"></canvas>${pal}</div>`;
  paintArt();
}
function artCell() {
  const A = D.art, room = $('ds-look').clientWidth * .6, tall = 210;
  if (A.kind === 'icon') { const k = Math.max(8, Math.min(18, Math.floor(tall / A.rows.length))); return [k, k]; }
  const w = Math.max(9, Math.min(18, Math.floor(room / A.w)));
  return [w, Math.round(w * 1.8)];
}
function paintArt(over) {
  const A = D.art, cv = $('ds-art'); if (!cv) return;
  const [cw, ch] = artCell(), k = devicePixelRatio || 1;
  cv.style.width = A.w * cw + 'px'; cv.style.height = A.rows.length * ch + 'px';
  cv.width = A.w * cw * k; cv.height = A.rows.length * ch * k;
  const g = cv.getContext('2d'); g.scale(k, k);
  g.fillStyle = '#000'; g.fillRect(0, 0, A.w * cw, A.rows.length * ch);
  g.font = `${Math.round(ch * .82)}px "LS Mono", "DejaVu Sans Mono", Consolas, monospace`; g.textAlign = 'center'; g.textBaseline = 'middle';
  const put = new Map((over || []).map(([x, y]) => [x + ',' + y, 1]));
  A.rows.forEach((r, y) => r.forEach((c0, x) => {
    const c = put.has(x + ',' + y) ? D.glyph : c0;
    if (A.kind === 'icon') {
      if (/[0-9a-f]/i.test(c)) { g.fillStyle = PALETTE[parseInt(c, 16)]; g.fillRect(x * cw, y * ch, cw, ch); }
    } else { g.fillStyle = put.has(x + ',' + y) ? '#fb642b' : '#f0f4f8'; inkCell(g, c, x * cw, y * ch, cw, ch); }
  }));
  g.strokeStyle = 'rgba(168,176,184,.22)'; g.lineWidth = 1; g.beginPath();
  for (let x = 0; x <= A.w; x++) { g.moveTo(x * cw + .5, 0); g.lineTo(x * cw + .5, A.rows.length * ch); }
  for (let y = 0; y <= A.rows.length; y++) { g.moveTo(0, y * ch + .5); g.lineTo(A.w * cw, y * ch + .5); }
  g.stroke();
  if (A.cur) { g.strokeStyle = '#fb642b'; g.lineWidth = 2; g.strokeRect(A.cur[0] * cw + 1, A.cur[1] * ch + 1, cw - 2, ch - 2); }
}
function artStroke(a, b) {
  const out = [], [x0, y0] = a, [x1, y1] = b;
  if (D.brush === 'box') { const l = Math.min(x0, x1), r = Math.max(x0, x1), t = Math.min(y0, y1), d = Math.max(y0, y1); for (let x = l; x <= r; x++) out.push([x, t], [x, d]); for (let y = t; y <= d; y++) out.push([l, y], [r, y]); return out; }
  const n = Math.max(Math.abs(x1 - x0), Math.abs(y1 - y0)) || 1;
  for (let i = 0; i <= n; i++) out.push([Math.round(x0 + (x1 - x0) * i / n), Math.round(y0 + (y1 - y0) * i / n)]);
  return out;
}
function artFill([x, y]) {
  const A = D.art, was = A.rows[y][x], out = [], q = [[x, y]], done = new Set();
  while (q.length) { const [a, b] = q.pop(), k = a + ',' + b; if (a < 0 || b < 0 || a >= A.w || b >= A.rows.length || done.has(k) || A.rows[b][a] !== was) continue; done.add(k); out.push([a, b]); q.push([a + 1, b], [a - 1, b], [a, b + 1], [a, b - 1]); }
  return out;
}
const artKeep = () => { D.art.steps.push(D.art.rows.map((r) => [...r])); if (D.art.steps.length > 60) D.art.steps.shift(); };
function artPut(cells) { for (const [x, y] of cells) if (D.art.rows[y] && x >= 0 && x < D.art.w) D.art.rows[y][x] = D.glyph; }
function artSize(how) {
  const A = D.art; artKeep();
  if (how === 'w+') { A.w++; A.rows.forEach((r) => r.push(' ')); }
  if (how === 'w-' && A.w > 1) { A.w--; A.rows.forEach((r) => r.pop()); }
  if (how === 'h+') A.rows.push(Array(A.w).fill(' '));
  if (how === 'h-' && A.rows.length > 1) A.rows.pop();
  if (how === 'flip') { const F = { '/': '\\', '\\': '/', '(': ')', ')': '(', '<': '>', '>': '<', '[': ']', ']': '[', '{': '}', '}': '{' }, turn = (c) => { const n = c.charCodeAt(0); return n >= 0x80 && n < 0x90 ? String.fromCharCode(0x80 | (n & 5) << 1 | (n & 10) >> 1) : F[c] || c; }; A.rows = A.rows.map((r) => r.reverse().map((c) => A.kind === 'icon' ? c : turn(c))); }
  drawArt();
}
async function artSave() {
  const s = D.art.all[D.art.at], text = textOf(s.path), a = CSRC.arts(text)[s.i];
  // a row that had no spaces at its end gets none now
  const rows = D.art.rows.map((r, i) => { const t = r.join(''), was = D.art.was[i]; return was !== undefined && was.length < D.art.w || (was === undefined && D.art.was.some((w) => w.length < D.art.w)) ? t.replace(/ +$/, '').padEnd(Math.min(D.art.w, (was || '').length)) : t; });
  await applyEdit(s.path, CSRC.writeArt(text, a, rows), `Wrote ${s.name} into ${s.path}`);
  if (D.art) loadArt();
}
function wireArt(e) {
  if (e.target.id !== 'ds-art' || e.button) return;
  const cv = e.target, A = D.art, [cw, ch] = artCell(), b = cv.getBoundingClientRect();
  const at = (ev) => [Math.max(0, Math.min(A.w - 1, Math.floor((ev.clientX - b.left) / cw))), Math.max(0, Math.min(A.rows.length - 1, Math.floor((ev.clientY - b.top) / ch)))];
  const from = at(e); let last = from;
  if (D.brush === 'type') { A.cur = from; paintArt(); cv.tabIndex = 0; cv.focus(); return; }
  artKeep();
  if (D.brush === 'fill') { artPut(artFill(from)); drawArt(); return; }
  cv.setPointerCapture(e.pointerId);
  const free = D.brush === 'draw';
  if (free) { artPut([from]); paintArt(); } else paintArt(artStroke(from, from));
  cv.onpointermove = (ev) => { const p = at(ev); if (free) { artPut(artStroke(last, p)); last = p; paintArt(); } else { last = p; paintArt(artStroke(from, p)); } };
  cv.onpointerup = () => { cv.onpointermove = cv.onpointerup = null; if (!free) artPut(artStroke(from, last)); drawArt(); };
}
function artKey(e) {
  const A = D.art; if (!A || !A.cur || e.target.id !== 'ds-art' || e.ctrlKey || e.metaKey) return;
  const [x, y] = A.cur, go = { ArrowLeft: [-1, 0], ArrowRight: [1, 0], ArrowUp: [0, -1], ArrowDown: [0, 1], Backspace: [-1, 0] }[e.key];
  if (e.key.length === 1) { artKeep(); A.rows[y][x] = e.key; A.cur = [Math.min(A.w - 1, x + 1), y]; }
  else if (go) { A.cur = [Math.max(0, Math.min(A.w - 1, x + go[0])), Math.max(0, Math.min(A.rows.length - 1, y + go[1]))]; if (e.key === 'Backspace') { artKeep(); A.rows[A.cur[1]][A.cur[0]] = ' '; } }
  else return;
  e.preventDefault(); e.stopPropagation(); paintArt();
}

// ---------------------------------------------------------------- wiring

function designWire() {
  const n = PANELS.design.el;
  n.addEventListener('click', (e) => {
    const b = e.target.closest('button'); if (!b) return;
    const d = b.dataset, l = D.pick && levelOf(D.pick.c, D.pick.k);
    const go = (p) => Promise.resolve(p).catch((x) => status(x.message, 'bad'));
    if (d.tool) { D.tool = D.tool === d.tool ? null : d.tool; if (D.tool) { D.use = false; markUse(); } drawDesignBar(); }
    else if (d.d === 'undo') go(designStep(true));
    else if (d.d === 'redo') go(designStep(false));
    else if (d.d === 'use') { D.use = !D.use; markUse(); drawDesignBar(); drawOverlays(); if (!D.use) go(retrace()); }
    else if (d.d === 'art') go(D.art ? (D.art = null, drawLook()) : openArt());
    else if (d.d === 'remove') go(removePiece());
    else if (d.d === 'source') showSource();
    else if (d.d === 'artsave') go(artSave());
    else if (d.d === 'artclose') { D.art = null; drawLook(); }
    else if (d.d === 'artback') { const s = D.art.steps.pop(); if (s) { D.art.rows = s; D.art.w = s[0].length; drawArt(); } }
    else if (d.level) pickCall(D.pick.c, +d.level);
    else if (d.hold) go(anchor(d.hold));
    else if (d.fg !== undefined || d.bg !== undefined) { const i = l.names.findIndex((x) => x === 'attr' || x === 'a'); go(setArg(i, CSRC.setAttr(l.call.args[i].text, d.fg !== undefined ? 'fg' : 'bg', +(d.fg ?? d.bg)))); }
    else if (d.hue !== undefined) go(setArg(l.names.indexOf('hue'), CSRC.colour(+d.hue)));
    else if (d.glyph !== undefined) { D.glyph = d.glyph; if (D.brush === 'type') D.brush = 'draw'; drawArt(); }
    else if (d.brush) { D.brush = d.brush; D.art.cur = null; drawArt(); }
    else if (d.grow) artSize(d.grow);
    else if (d.cut) { const v = D.views.find((x) => x.shape === d.cut), c = cutOff(v); if (c.length) pickCall(c[((D.cutAt = (D.cutAt || 0) + 1) - 1) % c.length]); }
    else if (d.cutpick) pickCall(D.cuts[+d.cutpick].c);
  });
  n.addEventListener('change', (e) => {
    if (e.target.id === 'ds-arts') { D.art.at = +e.target.value; loadArt(); return; }
    const i = e.target.dataset.arg; if (i === undefined) return;
    setArg(+i, e.target.dataset.lit !== undefined ? CSRC.quote(e.target.value) : e.target.value).catch((x) => status(x.message, 'bad'));
  });
  n.addEventListener('keydown', (e) => {
    if (e.target.dataset && e.target.dataset.arg !== undefined) { if (e.key === 'Enter') e.target.blur(); return; }
    artKey(e);
  });
  n.addEventListener('pointerdown', wireArt);
  document.addEventListener('keydown', (e) => {
    if (!D.on || !designSeen() || D.art || D.use || !D.pick || D.busy || /INPUT|TEXTAREA|SELECT/.test(document.activeElement.tagName) || document.activeElement.isContentEditable) return;
    const go = { ArrowLeft: [-1, 0], ArrowRight: [1, 0], ArrowUp: [0, -1], ArrowDown: [0, 1] }[e.key];
    if (go) { e.preventDefault(); movePiece(e.shiftKey ? ['w', 'h'] : ['x', 'y'], ...go); }
    else if (e.key === 'Delete') { e.preventDefault(); removePiece(); }
    else if (e.key === 'Escape') pickCall(null);
  });
  new ResizeObserver(() => { sizeViews(); }).observe($('ds-views'));
  setInterval(() => {                                      // the panel coming into view, the app starting: one look a second
    const want = designSeen() && S.sim && S.sim.running && !(S.sim.fault) && P && S.sim.path === P.path;
    if (want !== D.on && !D.turning) { D.turning = true; designOpen(want).catch((x) => status(x.message, 'bad')).finally(() => { D.turning = false; }); }
    else if (D.on && !D.busy && !D.drag && !document.hidden) retrace();
  }, 1200);
}
function markUse() { $('ds-views').classList.toggle('use', D.use); }
