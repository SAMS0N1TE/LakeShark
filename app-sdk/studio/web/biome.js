// The Studio preview runs the same engine.c as the Biome app template.
function makeBiomePanel() {
  const root = panel(
    'biome',
    'Biome',
    `<div class="bar">
<select id="bm-scenes" aria-label="Background"><option>Reef</option><option>Afterglow</option><option>Sun Garden</option><option>Soundings</option><option>Blank grid</option></select>
<button id="bm-pause">Pause</button><button id="bm-rotate">Rotate</button><button id="bm-full">Full screen</button>
<label><input id="bm-hud" type="checkbox">Meter</label>
</div>
<div class="scroll">
<div class="bm-main">
<div class="bm-watch">
<div class="bm-display" id="bm-stage"><canvas id="bm-screen" aria-label="RF scene preview"></canvas></div>
<div class="bm-caption"><b>Simulated radio</b><output id="bm-count">0 packets</output></div>
<div id="bm-radio"></div>
<div class="bm-line"><button id="bm-quiet">Quiet</button><button id="bm-busy">Busy</button><button id="bm-mesh">+ Mesh packet</button></div>
<p id="bm-explain"></p>
</div>
<div class="bm-rules">
<div class="bm-caption"><b>Particles</b><button id="bm-reset">Reset</button></div>
<div id="bm-params"></div>
<div class="bm-line">Trail colors <span class="grow"></span><div class="bm-line" id="bm-colors"></div></div>
<div class="bm-caption"><b>Rewrite pattern</b><select id="bm-index" aria-label="Rule number"><option>Rule 1</option><option>Rule 2</option><option>Rule 3</option><option>Rule 4</option></select></div>
<div class="bm-line"><div>Match<div class="bm-grid" id="bm-match"></div></div><b>-&gt;</b><div>Result<div class="bm-grid" id="bm-out"></div></div>
<div class="bm-legend">0 empty<br>1 faint<br>2 trail<br>3 bright</div></div>
<div id="bm-prob"></div><div class="bm-line" id="bm-rot"></div>
<div class="bm-line"><button class="primary" id="bm-apply">Apply</button><span id="bm-state"></span></div>
<p>Click cells to change their state. Chance 0 skips a rule. Choose one or more rotations.</p>
</div>
</div>
<div class="bm-line"><button id="bm-make" class="primary">New scene app...</button><button id="bm-use">Save to app</button><button id="bm-read">Read from app</button></div>
<p id="bm-message" role="status">Create an app or open a Biome project. F7 builds it and F8 installs it.</p>
</div>
<div class="bar"><button id="bm-open">Import .bm</button><button id="bm-save">Export .bm</button><input hidden type="file" id="bm-file" accept=".bm"><span class="grow"></span><span>RF BIOME</span></div>
`,
  );
  const $ = (id) => root.querySelector('#bm-' + id);
  root.querySelectorAll('button').forEach((b) => b.classList.add('key', 'small'));
  const visible = new IntersectionObserver((entries) => {
    if (!entries.some((e) => e.isIntersecting)) return;
    visible.disconnect();
    init().catch((e) => {
      $('message').textContent = 'Preview unavailable. ' + e.message;
    });
  });
  visible.observe(root);
  async function init() {
    const res = await fetch('static/biome.wasm');
    if (!res.ok) throw Error('Missing biome.wasm');
    const m = new WebAssembly.Instance(new WebAssembly.Module(await res.arrayBuffer())).exports;
    const cv = $('screen'),
      ctx = cv.getContext('2d');
    const buf = () => new Uint8Array(m.memory.buffer, m.edit(), 32);
    let portrait = 0,
      paused = matchMedia('(prefers-reduced-motion: reduce)').matches,
      packets = 0,
      total = 0,
      pack,
      idx = 0,
      base,
      frame,
      selected = 1;
    const names = ['a gold star', 'a gold fish', 'a flower', 'a glowing node', 'light to the city'];
    function slider(where, id, text, max, val, action, min = 0) {
      let l = document.createElement('label');
      l.className = 'bm-slider';
      l.textContent = text;
      let el = document.createElement('input'),
        o = document.createElement('output');
      el.type = 'range';
      el.id = 'bm-' + id;
      el.max = max;
      el.min = min;
      el.value = val;
      o.value = val;
      el.oninput = () => {
        o.value = el.value;
        action(+el.value);
      };
      l.append(el, o);
      $(where).append(l);
    }
    function set(id, v) {
      $(id).value = v;
      $(id).nextSibling.value = v;
    }
    function dirty() {
      $('state').textContent = 'Unapplied edits';
    }
    slider('radio', 'ble', 'BLE devices', 24, 7, describe);
    slider('radio', 'strong', 'Signal level', 100, 77, () => {});
    for (let i = 0; i < 3; i++) {
      slider(
        'params',
        's' + i,
        ['Base seeds', 'RF gain', 'Decay'][i],
        100,
        1,
        (v) => {
          pack[13 + i] = v;
          dirty();
        },
        i == 2 ? 1 : 0,
      );
      let c = document.createElement('input');
      c.type = 'color';
      c.id = 'bm-c' + i;
      c.setAttribute('aria-label', ['Faint', 'Trail', 'Bright'][i]);
      c.oninput = () => {
        for (let j = 0; j < 3; j++) pack[4 + i * 3 + j] = parseInt(c.value.substr(1 + j * 2, 2), 16);
        dirty();
        paint();
      };
      $('colors').append(c);
    }
    slider('prob', 'chance', 'Chance %', 100, 0, (v) => {
      pack[18 + idx * 4] = v;
      dirty();
    });
    for (let i = 0; i < 4; i++) {
      let l = document.createElement('label'),
        c = document.createElement('input');
      c.type = 'checkbox';
      c.id = 'bm-r' + i;
      c.onchange = () => {
        pack[19 + idx * 4] ^= 1 << i;
        dirty();
      };
      l.append(c, i * 90 + '°');
      $('rot').append(l);
    }
    function describe() {
      if (pack[3] === 4) {
        $('explain').textContent = 'More BLE activity lights more windows. Signal strength brightens rooftop lights. A mesh packet sends a flash across the skyline.';
        return;
      }
      $('explain').textContent =
        'Each recent BLE device adds ' +
        names[pack[3]] +
        '. Meter shows signal strength. Mesh packets trigger a burst.';
    }
    function paint() {
      let a = 16 + 4 * idx;
      set('chance', pack[a + 2]);
      for (let i = 0; i < 4; i++) $('r' + i).checked = !!(pack[a + 3] & (1 << i));
      for (let z = 0; z < 2; z++) {
        let dest = $(z ? 'out' : 'match');
        dest.replaceChildren();
        for (let i of [0, 1, 3, 2]) {
          let b = document.createElement('button'),
            v = (pack[a + z] >> (2 * i)) & 3;
          b.className = 'key tiny';
          b.textContent = v;
          b.style.background = v ? $('c' + (v - 1)).value : '#070d12';
          b.style.color = v > 1 ? '#08202d' : '#fff';
          b.setAttribute(
            'aria-label',
            dest.id + ' ' + ['top left', 'top right', 'bottom right', 'bottom left'][i] + ' state ' + v,
          );
          b.onclick = () => {
            let next = (v + 1) % 4;
            if (!z && !i && !next) next = 1;
            pack[a + z] = (pack[a + z] & ~(3 << (i * 2))) | (next << (2 * i));
            paint();
            dirty();
          };
          dest.append(b);
        }
      }
    }
    function draw() {
      let n = +$('ble').value;
      m.inputs(n, +$('hud').checked, 1, total);
      let p = m.render(Math.min(100, 8 * n), +$('strong').value, packets);
      packets = 0;
      let rgb = new Uint16Array(m.memory.buffer, p, cv.width * cv.height),
        d = frame.data;
      for (let i = 0; i < rgb.length; i++) {
        let c = rgb[i];
        d[i * 4] = ((c >> 11) * 255) / 31;
        d[i * 4 + 1] = (((c >> 5) & 63) * 255) / 63;
        d[i * 4 + 2] = ((c & 31) * 255) / 31;
        d[i * 4 + 3] = 255;
      }
      ctx.putImageData(frame, 0, 0);
    }
    function check() {
      buf().set(pack);
      let ok = m.valid();
      $('message').textContent = ok
        ? ''
        : 'Invalid rule. Check the top-left tile and rotations for every enabled rule.';
      return ok;
    }
    function apply() {
      if (!check()) {
        $('state').textContent = 'Check rules';
        return false;
      }
      m.reset(portrait, 3);
      cv.width = m.width();
      cv.height = m.height();
      frame = ctx.createImageData(cv.width, cv.height);
      $('stage').classList.toggle('tall', !!portrait);
      m.inputs(+$('ble').value, +$('hud').checked, 1, total);
      for (let j = 0; j < (pack[3] === 2 ? 39 : 15); j++)
        m.render(Math.min(100, 8 * +$('ble').value), +$('strong').value, 0);
      draw();
      $('state').textContent = 'Applied';
      return true;
    }
    function loadScene(id, data) {
      selected = id;
      if (data) pack = data.slice();
      else {
        m.reset(portrait, id === 3 ? 2 : id);
        pack = buf().slice();
        pack[3] = id;
        if (id === 3) {
          pack.set(
            [24, 96, 92, 64, 239, 162, 247, 255, 174, 5, 20, 16, 3, 206, 9, 15, 3, 14, 98, 15, 3, 50, 85, 15],
            4,
          );
        }
      }
      base = pack.slice();
      idx = $('index').selectedIndex = 0;
      $('scenes').selectedIndex = [1, 0, 2, 4, 3].indexOf(selected);
      for (let i = 0; i < 3; i++) {
        set('s' + i, pack[13 + i]);
        $('c' + i).value =
          '#' + [...pack.slice(4 + i * 3, 7 + i * 3)].map((v) => v.toString(16).padStart(2, '0')).join('');
      }
      paint();
      describe();
      apply();
    }
    $('scenes').onchange = () => loadScene([1, 0, 2, 4, 3][$('scenes').selectedIndex]);
    $('reset').onclick = () => loadScene(selected, base);
    $('apply').onclick = apply;
    $('index').onchange = () => {
      idx = $('index').selectedIndex;
      paint();
    };
    $('rotate').onclick = () => {
      if (check()) {
        portrait ^= 1;
        apply();
      }
    };
    $('full').onclick = () => {
      if (document.fullscreenElement) document.exitFullscreen();
      else
        $('stage')
          .requestFullscreen()
          .catch(() => ($('message').textContent = 'Full screen unavailable in this viewer.'));
    };
    $('stage').onclick = () => {
      if (document.fullscreenElement) document.exitFullscreen();
    };
    function playback() {
      $('pause').textContent = paused ? 'Play' : 'Pause';
    }
    $('pause').onclick = () => {
      paused = !paused;
      playback();
    };
    $('hud').onchange = () => draw();
    $('mesh').onclick = () => {
      packets++;
      total = Math.min(99, total + 1);
      $('count').value = total + ' packet' + (total === 1 ? '' : 's');
      draw();
    };
    $('quiet').onclick = () => {
      set('ble', 0);
      set('strong', 0);
      draw();
    };
    $('busy').onclick = () => {
      set('ble', 18);
      set('strong', 95);
      draw();
    };
    $('open').onclick = () => $('file').click();
    $('file').onchange = async () => {
      let f = $('file').files[0];
      if (!f) return;
      $('file').value = '';
      if (f.size === 32) {
        let a = new Uint8Array(await f.arrayBuffer());
        buf().set(a);
        if (m.valid()) {
          loadScene(a[3], a);
          return;
        }
      }
      $('message').textContent = 'Choose a valid 32-byte RF BIOME file.';
    };
    $('save').onclick = () => {
      if (!check()) return;
      let link = document.createElement('a');
      link.href = URL.createObjectURL(new Blob([pack]));
      link.download = 'rfbiome.bm';
      link.click();
      setTimeout(() => URL.revokeObjectURL(link.href), 5000);
      $('message').textContent = 'Exported rfbiome.bm. Copy it to the SD card root.';
    };
    // A project carries the binary scene as a generated C array. The normal
    // Studio build, simulator and install paths consume the very same file.
    const header = 'biome_scene.h';
    const prefix = '/* LakeShark Studio Biome v1 */';
    const encode = () =>
      prefix +
      '\n#pragma once\nstatic const unsigned char biome_scene[32] = {\n    ' +
      Array.from(pack).join(', ') +
      '\n};\n';
    const report = (text) => {
      $('message').textContent = text;
      status(text);
    };
    async function projectScene(mode) {
      if (mode !== 'read' && !check()) return;
      if (mode === 'make') {
        const name = await promptText('New Biome app', 'App name', 'my_garden');
        if (!name) return;
        const before = P;
        await createApp(name, 'biome', false);
        if (!P || P === before) return;
      }
      if (!P || !findEntry(header)) throw Error('Open a Biome project or choose New scene app.');
      const project = P;
      const existing = project.files.get(header);
      const text = existing
        ? docOf(project, existing).toString()
        : (await api('file?' + pq(project.path) + '&path=' + header)).text;
      if (P !== project || !text.startsWith(prefix))
        throw Error('This project does not contain a generated Biome header.');
      if (mode === 'read') {
        const values = text.match(/\{([\s\d,]+)\}/);
        const bytes = values && values[1].split(',').map(Number);
        if (!bytes || bytes.length !== 32 || !bytes.every((x) => Number.isInteger(x) && x >= 0 && x <= 255))
          throw Error('Invalid Biome array.');
        buf().set(bytes);
        if (!m.valid()) throw Error('Invalid Biome rules.');
        loadScene(bytes[3], Uint8Array.from(bytes));
        report('Loaded ' + project.name);
        return;
      }
      if (
        mode === 'use' &&
        (await ask(
          'Save scene',
          '<p>Replace the generated scene in ' + esc(project.name) + '? The editor can undo this change.</p>',
          ['Replace', 'Cancel'],
        )) !== 0
      )
        return;
      if (P !== project) return;
      await openFile(header);
      if (P !== project || docOf(project, project.files.get(header)).toString() !== text)
        throw Error('The header changed. Reopen the panel and try again.');
      replaceDoc(header, encode());
      await save(header);
      showPanel('biome');
      report('Saved ' + project.name + ' / ' + header + '. F7 builds, F8 installs.');
    }
    for (const mode of ['make', 'use', 'read'])
      $(mode).onclick = () =>
        guarded('biome.' + mode, async () => {
          try {
            await projectScene(mode);
          } catch (e) {
            showPanel('biome');
            report(e.message);
          }
        });

    loadScene(4);
    playback();
    setInterval(() => {
      if (!paused && !document.hidden && root.getClientRects().length) draw();
    }, 60);
  }
}
