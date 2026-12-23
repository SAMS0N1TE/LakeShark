'use strict';
/* C source as the screen editor needs it: find a drawing call on a line, its
   arguments and where they stand, and change one so that a person would have
   written it that way. Text in, text out; no page here (tested with node). */
const CSRC = (() => {
  /* Comments, strings and characters blanked to spaces of the same length, so brackets and commas can be counted. */
  function blank(text) {
    let out = '', i = 0;
    const n = text.length, sp = (s) => s.replace(/[^\n]/g, ' ');
    while (i < n) {
      const two = text.substr(i, 2), c = text[i];
      if (two === '/*') { let e = text.indexOf('*/', i + 2); e = e < 0 ? n : e + 2; out += sp(text.slice(i, e)); i = e; }
      else if (two === '//') { let e = text.indexOf('\n', i); if (e < 0) e = n; out += sp(text.slice(i, e)); i = e; }
      else if (c === '"' || c === "'") {
        let e = i + 1;
        while (e < n && text[e] !== c && text[e] !== '\n') e += text[e] === '\\' ? 2 : 1;
        e = Math.min(n, e + 1);
        out += c + sp(text.slice(i + 1, e - 1)) + (e - 1 > i ? c : ''); i = e;
      } else { out += c; i++; }
    }
    return out;
  }
  const PAIR = { '(': ')', '[': ']', '{': '}' };
  function close(b, open) {
    let d = 0;
    for (let i = open; i < b.length; i++) {
      if ('([{'.includes(b[i])) d++;
      else if (')]}'.includes(b[i]) && --d === 0) return i;
    }
    return -1;
  }
  function split(b, from, to) {                              // the ranges between top-level commas
    const out = [];
    let d = 0, s = from;
    for (let i = from; i <= to; i++) {
      if (i === to || (b[i] === ',' && d === 0)) { out.push([s, i]); s = i + 1; continue; }
      if ('([{'.includes(b[i])) d++; else if (')]}'.includes(b[i])) d--;
    }
    return out.length === 1 && !b.slice(from, to).trim() ? [] : out;
  }
  function lineStart(text, line) { let i = 0; for (let k = 1; k < line; k++) { const e = text.indexOf('\n', i); if (e < 0) return i; i = e + 1; } return i; }
  function lineOf(text, at) { let n = 1; for (let i = text.indexOf('\n'); i >= 0 && i < at; i = text.indexOf('\n', i + 1)) n++; return n; }

  /* The nth call of `name` on that line. The compiler may name any line of a
     call that is written over several, so one that covers the line counts. */
  function findCall(text, line, name, nth = 0) {
    const b = blank(text), at = lineStart(text, line), end = (text.indexOf('\n', at) + 1 || text.length + 1) - 1;
    const re = new RegExp('(?<![\\w.>])' + name + '\\s*\\(', 'g'), all = [];
    re.lastIndex = lineStart(text, Math.max(1, line - 12));
    for (let m; (m = re.exec(b)) && m.index <= end + 200;) {
      const open = b.indexOf('(', m.index), shut = close(b, open);
      if (shut < 0) continue;
      all.push({ start: m.index, open, shut, args: split(b, open + 1, shut).map(([f, t]) => {
        while (f < t && /\s/.test(text[f])) f++;
        while (t > f && /\s/.test(text[t - 1])) t--;
        return { from: f, to: t, text: text.slice(f, t) };
      }) });
    }
    const on = all.filter((c) => c.start >= at && c.start <= end);
    const got = on.length ? on[Math.min(nth, on.length - 1)] : all.filter((c) => c.start < at && c.shut >= at).pop() || all.find((c) => c.start > end) || null;
    return got && { ...got, name };
  }
  /* The call the debug data points at: its line and its column (from 1), else the first on the line. */
  function findCallAt(text, line, col, name) {
    const b = blank(text), re = new RegExp('(?<![\\w.>])' + name + '\\s*\\(', 'g');
    const at = lineStart(text, line) + (col ? col - 1 : 0);
    if (col) {
      const word = /^\w+/.exec(b.slice(at));
      if (word && word[0] === name) { let n = 0; re.lastIndex = lineStart(text, line); for (let m; (m = re.exec(b)) && m.index < at;) n++; return findCall(text, line, name, n); }
    }
    return findCall(text, line, name);
  }
  /* The function `name`: its parameters' names and its body. */
  function findFunction(text, name) {
    const b = blank(text), re = new RegExp('(?<![\\w.>])' + name + '\\s*\\(', 'g');
    for (let m; (m = re.exec(b));) {
      const open = b.indexOf('(', m.index), shut = close(b, open);
      if (shut < 0) break;
      const after = /^\s*\{/.exec(b.slice(shut + 1));
      if (!after) continue;
      const body = shut + after[0].length, end = close(b, body);
      return { params: split(b, open + 1, shut).map(([f, t]) => (/(\w+)\s*(\[[^\]]*\])?$/.exec(text.slice(f, t).trim()) || [])[1]),
        body, end, start: m.index };
    }
    return null;
  }
  const params = (sig) => { const f = sig.indexOf('('); return split(blank(sig), f + 1, sig.lastIndexOf(')')).map(([a, b]) => (/(\w+)\s*(\[[^\]]*\])?$/.exec(sig.slice(a, b).trim()) || [])[1]); };

  /* expr plus d, folded into the number that is already there: 4 -> 6, w - 9 -> w - 7, x -> x + 2 */
  function add(expr, d) {
    if (!d) return expr;
    const e = expr.trim();
    if (/^-?\d+$/.test(e)) return String(+e + d);
    const b = blank(e);
    let depth = 0, cut = -1, low = false;
    for (let i = 0; i < b.length; i++) {
      if ('([{'.includes(b[i])) depth++; else if (')]}'.includes(b[i])) depth--;
      else if (!depth) {
        if ((b[i] === '+' || b[i] === '-') && /[\w)\]]\s*$/.test(b.slice(0, i))) cut = i;
        else if (/[?:<>=&|^]/.test(b[i]) && b.substr(i, 2) !== '->' && b.substr(i - 1, 2) !== '->') low = true;
      }
    }
    if (low) return `(${e}) ${d < 0 ? '-' : '+'} ${Math.abs(d)}`;
    if (cut > 0 && /^\s*\d+\s*$/.test(e.slice(cut + 1))) {
      const v = (e[cut] === '-' ? -1 : 1) * +e.slice(cut + 1) + d, head = e.slice(0, cut).trim();
      if (!v) return head;
      return /^\d+$/.test(head) ? String(+head + v) : `${head} ${v < 0 ? '-' : '+'} ${Math.abs(v)}`;
    }
    const lead = /^(\d+)(\s*[+-])/.exec(e);                  // 3 + i * 4 -> 5 + i * 4
    if (lead && +lead[1] + d >= 0) return `${+lead[1] + d}${e.slice(lead[1].length)}`;
    return `${e} ${d < 0 ? '-' : '+'} ${Math.abs(d)}`;
  }

  /* What the function calls the screen's width or height, if it named them. */
  function sizeName(text, fn, call) {
    const f = findFunction(text, fn);
    const m = f && new RegExp('(\\w+)\\s*=\\s*' + call + '\\s*\\(\\s*\\)').exec(blank(text).slice(f.body, f.end));
    return m ? m[1] : call + '()';
  }
  const COLOURS = ['LAP_BLACK', 'LAP_RED', 'LAP_GREEN', 'LAP_YELLOW', 'LAP_BLUE', 'LAP_MAGENTA', 'LAP_CYAN', 'LAP_WHITE'];
  const colour = (n) => COLOURS[n & 7] + (n & 8 ? ' | LAP_BRIGHT' : '');
  function colourOf(t) {
    const m = /^\(?\s*(?:(LAP_BRIGHT)\s*\|\s*)?(LAP_[A-Z]+)\s*(?:\|\s*(LAP_BRIGHT))?\s*\)?$/.exec(t.trim());
    const n = m ? COLOURS.indexOf(m[2]) : -1;
    return n < 0 ? { LAP_UI_FRAME: 6, LAP_UI_LIVE: 10, LAP_UI_VALUE: 11, LAP_UI_WARN: 11, LAP_UI_ALARM: 9 }[t.trim()] ?? null : n + (m[1] || m[3] ? 8 : 0);
  }
  /* An attribute argument's ink and ground as numbers (null: worked out at run time). */
  function attrOf(t) {
    const words = { LAP_UI_TEXT: [15, 0], LAP_UI_DIM: [7, 0], LAP_UI_FAINT: [8, 0] }[t.trim()];
    if (words) return { fg: words[0], bg: words[1] };
    const b = blank(t), open = b.indexOf('(');
    if (open < 0 || !/^\w+$/.test(t.slice(0, open).trim()) || close(b, open) !== t.trimEnd().length - 1) return { fg: null, bg: null };
    const a = split(b, open + 1, t.lastIndexOf(')')).map(([f, e]) => t.slice(f, e));
    return { fg: colourOf(a[0] || ''), bg: a.length > 1 ? colourOf(a[1]) : 0, wrap: t.slice(0, open).trim(), parts: a };
  }
  function setAttr(t, which, n) {
    const a = attrOf(t);
    if (a.wrap && a.parts.length === 1 && which === 'fg') return `${a.wrap}(${colour(n)})`;
    const fg = which === 'fg' ? colour(n) : a.wrap === 'LAP_ATTR' ? a.parts[0].trim() : a.fg === null ? 'LAP_WHITE' : colour(a.fg);
    const bg = which === 'bg' ? colour(n) : a.wrap === 'LAP_ATTR' ? a.parts[1].trim() : colour(a.bg || 0);
    return `LAP_ATTR(${fg}, ${bg})`;
  }

  /* The change that takes a call out: its whole statement when it is one, else just the call. */
  function removal(text, c) {
    const b = blank(text);
    let e = c.shut + 1;
    while (/\s/.test(b[e] || '') && b[e] !== '\n') e++;
    if (b[e] !== ';') return null;
    let s = c.start;
    while (s > 0 && b[s - 1] !== '\n') s--;
    const before = b.slice(s, c.start).trim();
    let eol = text.indexOf('\n', e); if (eol < 0) eol = text.length;
    const after = b.slice(e + 1, eol).trim();
    let p = c.start - 1;                                     // "else", "if (...)" or "for (...)" before it needs a statement
    while (p > 0 && /\s/.test(b[p])) p--;
    if (!';{}:'.includes(b[p])) return { from: c.start, to: e + 1, insert: '{ }' };
    if (!before && !after) return { from: s, to: Math.min(text.length, eol + 1), insert: '' };
    return { from: c.start, to: e + 1, insert: '' };
  }
  /* Where a new drawing line goes: the end of the app's draw(), before its keys. */
  function place(text) {
    const b = blank(text), m = /\.draw\s*=\s*(\w+)/.exec(b);
    const fn = m ? m[1] : 'draw', f = findFunction(text, fn);
    if (!f) return null;
    let at = f.end;
    const body = b.slice(f.body, f.end), keys = body.lastIndexOf('lap_ui_keys(');
    if (keys >= 0 && !body.slice(keys).slice(body.slice(keys).indexOf(';') + 1).trim()) at = f.body + keys;
    let s = at; while (s > 0 && text[s - 1] !== '\n') s--;
    if (b.slice(s, at).trim()) s = at;
    return { at: s, fn, indent: '    ' };
  }

  /* ---- character art: arrays of strings, and the tile's colour icon ---- */
  function strings(text, from, to) {
    const b = blank(text), out = [];
    for (let i = from; i < to; i++) if (b[i] === '"') { const e = b.indexOf('"', i + 1); out.push({ from: i, to: e + 1, text: unquote(text.slice(i + 1, e)) }); i = e; }
    return out;
  }
  const unquote = (s) => s.replace(/\\(x[0-9a-fA-F]{1,2}|[0-7]{1,3}|.)/g, (_, c) => c[0] === 'x' ? String.fromCharCode(parseInt(c.slice(1), 16)) :
    /[0-7]/.test(c[0]) ? String.fromCharCode(parseInt(c, 8)) : { n: '\n', t: '\t' }[c] ?? c);
  const quote = (s) => '"' + [...s].map((c) => { const n = c.charCodeAt(0); return c === '"' || c === '\\' ? '\\' + c : n < 32 || n > 126 ? '\\' + (n & 255).toString(8).padStart(3, '0') : c; }).join('') + '"';
  function arts(text) {
    const b = blank(text), out = [];
    let m, re = /\bLAP_ICON_PX\s*\(/g;
    while ((m = re.exec(b))) {
      if (/#define\s*$/.test(b.slice(Math.max(0, m.index - 12), m.index))) continue;
      const open = b.indexOf('(', m.index), shut = close(b, open);
      if (shut > 0) out.push({ name: 'tile icon', kind: 'icon', open, shut, rows: strings(text, open + 1, shut) });
    }
    re = /\b(\w+)\s*((?:\[[^\]]*\]\s*)+)=\s*\{/g;
    while ((m = re.exec(b))) {
      const open = b.indexOf('{', m.index), shut = close(b, open);
      if (shut < 0 || /[^\s,"]/.test(b.slice(open + 1, shut))) continue;
      const rows = strings(text, open + 1, shut);
      const wide = Math.max(0, ...rows.map((r) => r.text.length));
      if (rows.length > 1 && wide > 1 && rows.every((r) => r.text.length === wide) || rows.length > 2 && rows.some((r) => /[^\w ,.!?'-]/.test(r.text)))
        out.push({ name: m[1], kind: 'text', open, shut, rows });
    }
    return out;
  }
  /* The change that writes the rows back, keeping how the list was laid out. */
  function writeArt(text, a, rows) {
    if (rows.length === a.rows.length) {
      const f = a.rows[0].from, t = a.rows[a.rows.length - 1].to;
      let s = '', at = f;
      a.rows.forEach((r, i) => { s += text.slice(at, r.from) + quote(rows[i]); at = r.to; });
      return { from: f, to: t, insert: s };
    }
    const f = a.rows[0].from, first = text.lastIndexOf('\n', f) + 1, pad = /^\s*$/.test(text.slice(first, f)) ? text.slice(first, f) : ' '.repeat(f - first);
    return { from: f, to: a.rows[a.rows.length - 1].to, insert: rows.map(quote).join(',\n' + pad) };
  }
  return { blank, findCall, findCallAt, findFunction, params, add, sizeName, colour, attrOf, colourOf, setAttr, removal, place, arts, writeArt, quote, unquote, lineOf, lineStart, COLOURS };
})();
if (typeof module !== 'undefined') module.exports = CSRC;
