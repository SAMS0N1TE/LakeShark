'use strict';
/* TESTS and CHECK. A test is what somebody did, recorded: the app starts clean,
   you use it, KEEP writes tests/NAME.test, and from then on every save plays it
   again on all three shapes (simtest.py). CHECK looks at everything that goes
   wrong after publishing: size, stack, API level, screens, the store's rules. */

const PF = { list: [], results: new Map(), pick: null, rec: null, busy: false, again: false, rows: null, checking: '' };
const MARK = { tall: 'TALL', wide: 'SIDE', square: 'SQR' };

async function testsLoad() {
  if (!P) { PF.list = []; drawTests(); return; }
  if (PF.app !== P.path) { PF.app = P.path; PF.results.clear(); PF.pick = null; PF.rows = null; drawCheck(); }
  PF.list = (await api('tests?' + pq(P.path))).tests;
  drawTests();
}
/* All of them, or one; again when a save came meanwhile. */
async function testsRun(name) {
  if (!P || PF.rec) return;
  if (PF.busy) { PF.again = true; return; }
  PF.busy = true; drawTests();
  const app = P.path;
  try {
    for (const t of PF.list.filter((x) => !name || x.name === name)) {
      PF.now = t.name; drawTests();
      const r = await api('tests/run?' + pq(app), { name: t.name });
      if (P && P.path === app) PF.results.set(t.name, r);
    }
  } catch (e) { status(e.message, 'bad'); }
  finally {
    PF.busy = false; PF.now = null; drawTests();
    const bad = [...PF.results.values()].filter((r) => !r.ok);
    if (bad.length) status(`Test ${bad[0].name}: ${words(bad[0])}`, 'bad'); else if (name || PF.said) status(`${PF.results.size} of ${PF.list.length} tests pass`, 'good');
    PF.said = bad.length > 0;
    if (PF.again) { PF.again = false; testsRun(); }
  }
}
const tally = (pass, bad) => [bad && `${bad} fail`, pass && `${pass} pass`, PF.list.length - pass - bad && `${PF.list.length - pass - bad} not played`].filter(Boolean).join(', ');
const words = (r) => { const s = r.shapes.find((x) => !x.ok); return s ? `${MARK[s.shape]} at frame ${s.frame}, ${s.why}` : 'passes'; };

async function recStart() {
  await needProject(); await saveAll();
  status('Starting clean...');
  const r = await api('rec/start?' + pq(P.path), { shape, no_radio: noRadio });
  if (!r.ok) { showProblems(r.problems, r.output); showPanel('problems'); return; }
  PF.rec = { t0: Date.now(), looks: 0, app: P.path };
  if (D.on) { D.on = false; D.views = []; $('ds-views').innerHTML = ''; }
  showPanel('run'); loadSim(); showPanel('tests');
  PF.recT = setInterval(drawRec, 500);
  drawTests(); pollState();
  status('Recording: use the app, then keep it', 'good');
  setTimeout(() => { try { $('sim').focus(); } catch (e) { /* popped out */ } }, 900);
}
async function recKeep() {
  const name = $('rec-name').value.trim() || 'test ' + (PF.list.length + 1);
  clearInterval(PF.recT); PF.rec.keeping = true; drawTests();
  try {
    const r = await api('rec/keep?' + pq(PF.rec.app), { name, about: $('rec-about') ? $('rec-about').value.trim() : '' });
    PF.rec = null; PF.results.set(r.name, r); PF.pick = r.name;
    await testsLoad(); reloadTree();
    status(r.ok ? `Kept ${r.name}: it plays on ${r.shapes.map((s) => MARK[s.shape]).join(', ')}` : `Kept ${r.name}, but ${words(r)}`, r.ok ? 'good' : 'bad');
  } catch (e) { PF.rec = null; drawTests(); status(e.message, 'bad'); }
}
async function recDrop() { clearInterval(PF.recT); PF.rec = null; await api('rec/drop', {}); drawTests(); status('Threw the recording away'); }
async function recLook() { await api('rec/look', {}); PF.rec.looks++; drawRec(); try { $('sim').focus(); } catch (e) { /* popped out */ } }

function drawRec() {
  const n = $('rec-time'); if (!n || !PF.rec) return;
  const s = Math.floor((Date.now() - PF.rec.t0) / 1000);
  n.textContent = `REC ${Math.floor(s / 60)}:${String(s % 60).padStart(2, '0')}` + (PF.rec.looks ? `  ${PF.rec.looks + 1} screens` : '');
}
function drawTests() {
  const n = $('tests'); if (!n) return;
  const pass = [...PF.results.values()].filter((r) => r.ok).length, bad = PF.results.size - pass;
  setHtml($('tests-bar'), PF.rec ? (PF.rec.keeping ? '<span class="rec">keeping it: playing it on the three shapes</span>'
    : `<span class="rec" id="rec-time">REC 0:00</span><button class="key small" data-t="look">this screen matters</button><span class="grow"></span>` +
      `<input id="rec-name" type="text" spellcheck="false" placeholder="its name" size="18"><button class="key small primary" data-t="keep">keep</button><button class="key small" data-t="drop">throw away</button>`)
    : `<button class="key small" data-t="rec">record</button><button class="key small" data-t="run"${PF.list.length && !PF.busy ? '' : ' disabled'}>play all</button><span class="grow"></span>` +
      `<span class="${bad ? 'bad' : 'good'}">${PF.busy ? 'playing ' + esc(PF.now || '') : PF.results.size ? tally(pass, bad) : ''}</span>`);
  const row = (t) => {
    const r = PF.results.get(t.name), at = (s) => { const g = r && r.shapes.find((x) => x.shape === s); return t.shapes.includes(s) ? `<i class="${!g ? '' : g.ok ? 'good' : 'bad'}">${MARK[s]}</i>` : `<i class="none">${'-'.repeat(MARK[s].length)}</i>`; };
    return `<div class="tr${PF.pick === t.name ? ' sel' : ''}${PF.now === t.name ? ' now' : ''}" data-test="${esc(t.name)}"><b>${esc(t.name)}</b>${['tall', 'wide', 'square'].map(at).join('')}<span>${esc(t.error || (r && !r.ok ? words(r) : t.about || t.steps + ' steps'))}</span></div>`;
  };
  setHtml(n, PF.list.length ? PF.list.map(row).join('') : '<pre class="blank">\n   Record what you do, and every save\n   from then on does it again, on all\n   three screens\n</pre>');
  drawDiff();
  const tab = $('n-tests'); if (tab) { tab.textContent = bad ? `${bad} FAIL` : pass ? String(pass) : ''; tab.className = bad ? 'bad' : 'good'; }
}
/* What was kept and what is there now, side by side, the cells that differ lit. */
function drawDiff() {
  const r = PF.pick && PF.results.get(PF.pick), n = $('test-diff');
  const s = r && r.shapes.find((x) => !x.ok);
  if (!r) { setHtml(n, ''); return; }
  let html = `<div class="ds-path"><button class="key small" data-t="open">${esc('tests/' + PF.pick + '.test')}</button><button class="key small" data-t="one">play</button>` +
    `<span class="${s ? 'bad' : 'good'}">${esc(s ? words(r) : r.shapes.map((x) => MARK[x.shape] + ' ' + x.seconds + ' s').join('   '))}</span><span class="grow"></span>` +
    (s && s.got && (s.want !== undefined) ? '<button class="key small" data-t="accept">the new screens are right</button>' : '') + '</div>';
  if (s && s.got) {
    const want = s.want || [], got = s.got, rows = Math.max(want.length, got.length);
    let last = 0, first = 0; for (let i = 0; i < rows; i++) if ((want[i] || '') || (got[i] || '')) last = i;
    if (s.want) {                                        // the rows round what changed
      const d = []; for (let i = 0; i <= last; i++) if ((want[i] || '') !== (got[i] || '')) d.push(i);
      if (d.length) { first = Math.max(0, d[0] - 4); last = Math.min(last, d[d.length - 1] + 4); }
    }
    const side = (a, b) => { const out = []; for (let i = first; i <= last; i++) { const x = (a[i] || ''), y = (b[i] || ''); if (x === y) { out.push(esc(x)); continue; }
      const w = Math.max(x.length, y.length); let l = '', on = false; for (let k = 0; k < w; k++) { const d = (x[k] || ' ') !== (y[k] || ' '); if (d !== on) { l += d ? '<mark>' : '</mark>'; on = d; } l += esc(x[k] || ' '); } out.push(l + (on ? '</mark>' : '')); } return out.join('\n'); };
    html += `<div class="diff">${s.want ? `<figure><figcaption>KEPT</figcaption><pre>${side(want, got)}</pre></figure>` : ''}<figure><figcaption>NOW, ${MARK[s.shape]} FRAME ${s.frame}</figcaption><pre>${side(got, s.want ? want : got)}</pre></figure></div>`;
  }
  setHtml(n, html);
}

// ---------------------------------------------------------------- the check

async function runCheck() {
  await needProject(); await saveAll(); showPanel('check');
  PF.rows = null; PF.checking = 'building for the board'; drawCheck();
  const t = setInterval(async () => { try { PF.checking = (await api('check/said')).said; drawCheck(); } catch (e) { /* the answer is near */ } }, 500);
  try {
    const r = await api('check?' + pq(P.path), {});
    if (r.error_code) { clearInterval(t); PF.checking = ''; drawCheck(); await getCompiler(() => runCheck(), r.error_code === 'host_compiler_missing'); return; }
    PF.rows = r.rows;
    const bad = r.rows.filter((x) => x.level === 'bad').length, warn = r.rows.filter((x) => x.level === 'warn').length;
    status(bad ? `${bad} to fix before anybody gets this` : warn ? `Nothing broken; ${warn} worth a look` : 'Ready to publish', bad ? 'bad' : 'good');
  } finally { clearInterval(t); PF.checking = ''; drawCheck(); }
}
const gauge = (part, of) => { const w = 24, k = Math.min(w - 1, Math.round(part / of * w)); return '[' + '='.repeat(k) + '>' + '-'.repeat(w - 1 - k) + ']'; };
const FIXES = { target: 'ask for less', form: 'fill it in', shots: 'take them' };
function drawCheck() {
  const n = $('check'); if (!n) return;
  if (PF.checking) { setHtml(n, `<pre class="blank">\n   ${esc(PF.checking)}\n</pre>`); return; }
  if (!PF.rows) { setHtml(n, '<pre class="blank">\n   Size, stack, API level, three screens,\n   the tests and the store\'s rules (F9)\n</pre>'); return; }
  setHtml(n, PF.rows.map((r, i) => `<div class="ck ${r.level}"><i>${{ ok: 'OK', warn: 'LOOK', bad: 'FIX' }[r.level]}</i><b>${esc(r.title)}</b><span>${r.of ? `<code>${gauge(r.part, r.of)}</code> ` : ''}${esc(r.text)}` +
    `${r.path ? ` <button class="ds-where" data-goto="${i}">${esc(r.path)}:${r.line}</button>` : ''}</span>${r.fix ? `<button class="key small" data-fix="${i}">${FIXES[r.fix.split(':')[0]]}</button>` : ''}</div>`).join(''));
}
async function checkFix(r) {
  if (r.fix === 'form') { showPanel('publish'); pubShow('form'); return; }
  const g = await api('check/fix?' + pq(P.path), { fix: r.fix });
  for (const f of [...P.files.keys()]) { const b = P.files.get(f); if (b.kind !== 'text') continue; const j = await api('file?' + pq(P.path) + '&path=' + encodeURIComponent(f)).catch(() => null); if (j && j.text !== b.saved) { replaceDoc(f, j.text); b.saved = j.text; } }
  await reloadTree(); drawFileTabs();
  status(g.did, 'good');
  runCheck();
}

function makeProofPanels() {
  panel('tests', 'Tests', '<div class="bar" id="tests-bar"></div><div class="scroll"><div id="tests" class="tests"></div><div id="test-diff"></div></div>');
  panel('check', 'Check', '<div class="bar"><button class="key small" data-cmd="app.check">check F9</button></div><div class="scroll"><div id="check" class="checks"></div></div>');
}
function proofWire() {
  const go = (p) => Promise.resolve(p).catch((e) => status(e.message, 'bad'));
  PANELS.tests.el.addEventListener('click', (e) => {
    const b = e.target.closest('[data-t]'), r = e.target.closest('[data-test]');
    if (r) { PF.pick = r.dataset.test; drawTests(); return; }
    if (!b) return;
    const t = b.dataset.t;
    if (t === 'rec') go(recStart()); else if (t === 'keep') go(recKeep()); else if (t === 'drop') go(recDrop()); else if (t === 'look') go(recLook());
    else if (t === 'run') { PF.said = true; go(testsRun()); } else if (t === 'one') go(testsRun(PF.pick)); else if (t === 'open') go(openFile('tests/' + PF.pick + '.test'));
    else if (t === 'accept') go(api('tests/run?' + pq(P.path), { name: PF.pick, accept: true }).then((x) => { PF.results.set(PF.pick, x); drawTests(); status('Kept the new screens of ' + PF.pick, 'good'); }));
  });
  PANELS.tests.el.addEventListener('keydown', (e) => { if (e.target.id === 'rec-name' && e.key === 'Enter') go(recKeep()); });
  PANELS.check.el.addEventListener('click', (e) => {
    const g = e.target.closest('[data-goto]'), f = e.target.closest('[data-fix]');
    if (g) { const r = PF.rows[+g.dataset.goto]; go(openFile(r.path, r.line, 1)); }
    if (f) go(checkFix(PF.rows[+f.dataset.fix]));
  });
}
