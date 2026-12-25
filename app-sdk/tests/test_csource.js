// node app-sdk/tests/test_csource.js : the screen editor's reading and writing of C.
const A = require('node:assert'), C = require('../studio/web/csource.js');
const fs = require('node:fs'), path = require('node:path');
A.equal(C.add('4', 2), '6'); A.equal(C.add('w - 9', 2), 'w - 7'); A.equal(C.add('w - 9', 9), 'w'); A.equal(C.add('w - 2', 3), 'w + 1');
A.equal(C.add('x', -1), 'x - 1'); A.equal(C.add('3 + i * 4', 1), '4 + i * 4'); A.equal(C.add('n < w ? a : b', 2), '(n < w ? a : b) + 2');
A.equal(C.add('s->x', 1), 's->x + 1'); A.equal(C.add('(lap_cols() - 12) / 2', 3), '(lap_cols() - 12) / 2 + 3'); A.equal(C.add('-3', 1), '-2');
const src = `/* lap_box( */
static void row(int x, int y, const char *s) { lap_put_str(x + 1, y, s, A(LAP_CYAN)); }
static void draw(void)
{
    const int w = lap_cols(), h = lap_rows();
    lap_put_str(1, 1, "a, b (", LAP_UI_TEXT);  /* lap_put_str(9, 9 */
    if (w > 60)
        lap_put_str(2, 2, "x", LAP_UI_DIM);
    lap_box(1, 7,
            w - 2, h - 9,
            "HELLO", LAP_ATTR(LAP_UI_FRAME, LAP_BLACK));
    row(4, 5, "z"); row(4, 6, "y");
    lap_ui_keys(0, 1, w, 3, k, 2, -1);
}
static const char *const ART[] = {
    " /\\\\ ",     // one
    "/__\\\\",
};
LAP_APP(.id = "a", .draw = draw);
`;
let c = C.findCall(src, 6, 'lap_put_str');
A.deepEqual(c.args.map((a) => a.text), ['1', '1', '"a, b ("', 'LAP_UI_TEXT']);
for (const l of [9, 10, 11]) A.equal(C.findCall(src, l, 'lap_box').args[2].text, 'w - 2');
A.equal(C.findCall(src, 12, 'row', 1).args[1].text, '6');
A.equal(C.findCallAt(src, 12, 21, 'row').args[1].text, '6'); A.equal(C.findCallAt(src, 12, 5, 'row').args[1].text, '5');
A.deepEqual(C.findFunction(src, 'row').params, ['x', 'y', 's']);
A.deepEqual(C.params('void lap_put_str(int x, int y, const char *s, uint8_t attr)'), ['x', 'y', 's', 'attr']);
A.equal(C.sizeName(src, 'draw', 'lap_cols'), 'w'); A.equal(C.sizeName(src, 'row', 'lap_cols'), 'lap_cols()');
const cut = (t, e) => t.slice(0, e.from) + e.insert + t.slice(e.to);
A.ok(!cut(src, C.removal(src, c)).includes('a, b ('));
A.match(cut(src, C.removal(src, C.findCall(src, 8, 'lap_put_str'))), /if \(w > 60\)\n +\{ \}/);          // the if keeps a body
A.match(cut(src, C.removal(src, C.findCall(src, 12, 'row', 0))), / {4} row\(4, 6/);
const p = C.place(src); A.equal(src.slice(p.at).trimStart().slice(0, 11), 'lap_ui_keys'); A.equal(p.fn, 'draw');
A.deepEqual([C.attrOf('LAP_ATTR(LAP_UI_FRAME, LAP_BLACK)').fg, C.attrOf('A(LAP_CYAN | LAP_BRIGHT)').fg, C.attrOf('s.hue').fg], [6, 14, null]);
A.equal(C.setAttr('A(LAP_CYAN)', 'fg', 9), 'A(LAP_RED | LAP_BRIGHT)');
A.equal(C.setAttr('LAP_ATTR(i ? LAP_RED : LAP_BLUE, LAP_BLACK)', 'bg', 4), 'LAP_ATTR(i ? LAP_RED : LAP_BLUE, LAP_BLUE)');
A.equal(C.setAttr('LAP_UI_TEXT', 'fg', 2), 'LAP_ATTR(LAP_GREEN, LAP_BLACK)');
const art = C.arts(src); A.equal(art.length, 1); A.deepEqual(art[0].rows.map((r) => r.text), [' /\\ ', '/__\\']);
const same = cut(src, C.writeArt(src, art[0], art[0].rows.map((r) => r.text))); A.equal(same, src);
const more = C.arts(cut(src, C.writeArt(src, art[0], ['"a\\', 'b', 'c?']))); A.deepEqual(more.length ? more[0].rows.map((r) => r.text) : 0, ['"a\\', 'b', 'c?']);
// every template and example: art reads back as it was written, and every call is found on its own line
let calls = 0, arts = 0;
const sdk = path.join(__dirname, '..');
for (const dir of ['templates', 'apps']) for (const app of fs.readdirSync(path.join(sdk, dir))) {
  const d = path.join(sdk, dir, app);
  if (!fs.statSync(d).isDirectory()) continue;
  for (const f of fs.readdirSync(d).filter((x) => x.endsWith('.c'))) {
    const t = fs.readFileSync(path.join(d, f), 'utf8');
    for (const a of C.arts(t)) { arts++; A.equal(cut(t, C.writeArt(t, a, a.rows.map((r) => r.text))).length > 0, true); A.deepEqual(C.arts(cut(t, C.writeArt(t, a, a.rows.map((r) => r.text)))).map((x) => x.rows.map((r) => r.text)), C.arts(t).map((x) => x.rows.map((r) => r.text))); }
    if (t.length > 150000) continue;
    const b = C.blank(t); A.equal(b.length, t.length, f);
    const re = /(?<![\w.>])lap_put_str\s*\(/g; let n = 0;
    for (let m; (m = re.exec(b)) && n < 12; n++) { calls++; const line = C.lineOf(t, m.index); A.ok(C.findCall(t, line, 'lap_put_str').args.length === 4, app + '/' + f + ':' + line); }
  }
}
A.ok(calls > 200 && arts > 20, calls + ' ' + arts);
console.log('ok: %d calls, %d pieces of art', calls, arts);
