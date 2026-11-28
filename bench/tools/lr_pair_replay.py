"""Build a standalone HTML replay of paired LR2021 sweeps and passive C6 reports."""
import argparse
import base64
import json
from html import escape
from io import BytesIO
from pathlib import Path

from lr_pair_report import clock_bounds, event_bounds, load, sweep_interior


def sweep_image(w, index, events, peers, bounds, freq_limits, level_limits):
    from matplotlib.figure import Figure

    figure = Figure(figsize=(8.4, 4.6), layout="constrained")
    spectrum, timeline = figure.subplots(2, 1, height_ratios=[1.8, 1])
    hz = sorted(w["levels"])
    spectrum.scatter([f / 1e6 for f in hz], [w["levels"][f] for f in hz],
                     s=12, color="#60dfd7")
    spectrum.set(xlim=freq_limits, ylim=level_limits, xlabel="Tuned frequency (MHz)", ylabel="RSSI (dBm)")
    spectrum.set_title("LR2021 sweep", loc="left", weight="bold")
    origin, end = w["sent"], w["first_result"]
    if end <= origin:
        raise ValueError(f"sweep {index} has invalid host timestamps")
    start_inner, end_inner = sweep_interior(w)
    ms = lambda t: (t - origin) * 1000
    if start_inner < end_inner:
        timeline.axvspan(ms(start_inner), ms(end_inner), color="#163e47")
    counts = dict.fromkeys(peers, 0)
    positions = {peer: i for i, peer in enumerate(peers)}
    for peer, event in events:
        a, b = event_bounds(event, *bounds)
        if a > end or b < origin:
            continue
        confirmed = start_inner < a and b < end_inner
        if confirmed:
            counts[peer] += 1
        timeline.plot([ms(a), ms(b)], [positions[peer]] * 2,
                      color="#79ece1" if confirmed else "#ffbd75", linewidth=3,
                      solid_capstyle="butt")
    timeline.set(xlim=(0, ms(end)), ylim=(-0.6, max(len(peers)-1, 0)+0.6),
                 xlabel="Time since sweep command (ms)", yticks=list(positions.values()), yticklabels=peers)
    timeline.set_title("C6 advertisement arrival windows", loc="left", weight="bold")
    figure.patch.set_facecolor("#0a1218")
    for ax in (spectrum, timeline):
        ax.set_facecolor("#0a1218")
        ax.tick_params(colors="#b0c4c8")
        for text in (ax.xaxis.label, ax.yaxis.label):
            text.set_color("#cbeee9")
        ax.set_title(ax.get_title(loc="left"), loc="left", color="#a6e8dc", fontfamily="monospace", weight="bold")
        for spine in ax.spines.values():
            spine.set_color("#405a61")
        ax.spines[["right", "top"]].set_visible(False)
        ax.grid(axis="y", alpha=0.15)
    image = BytesIO()
    figure.savefig(image, format="png", dpi=115)
    return base64.b64encode(image.getvalue()).decode("ascii"), counts


def waterfall_strip(windows, low, high):
    from PIL import Image
    # SMOOTH_DARK / HEAT from components/apps/tui/ls_waterfall.c.
    stops = [(0,0,0,0), (40,8,10,90), (80,10,70,210), (120,0,175,225),
             (155,60,215,90), (195,245,225,40), (230,250,70,30), (255,255,250,245)]
    frequencies = sorted({f for w in windows for f in w["levels"]})
    columns = {hz: i for i, hz in enumerate(frequencies)}
    strip = Image.new("RGB", (len(frequencies), len(windows)))
    pixels = strip.load()
    for row, window in enumerate(reversed(windows)):
        for hz, level in window["levels"].items():
            index = (level - low) * 255 / max(1, high - low)
            for a, b in zip(stops, stops[1:]):
                if index <= b[0]:
                    mix = (index - a[0]) / (b[0] - a[0])
                    pixels[columns[hz], row] = tuple(round(a[k] + mix * (b[k]-a[k])) for k in (1, 2, 3))
                    break
    buf = BytesIO()
    strip.save(buf, format="PNG")
    return base64.b64encode(buf.getvalue()).decode("ascii")


def write_replay(log, output):
    if output.suffix.lower() != ".html" or output.resolve() == log.resolve():
        raise ValueError("choose a separate .html output file")
    windows, events, clocks = load(log)
    bounds = clock_bounds(windows, clocks)
    peers = sorted({peer for peer, _ in events})
    all_f = [f / 1e6 for w in windows for f in w["levels"]]
    all_levels = [level for w in windows for level in w["levels"].values()]
    freq_limits = min(all_f) - 1, max(all_f) + 1
    level_limits = min(all_levels) - 4, max(all_levels) + 4
    strip = waterfall_strip(windows, *level_limits)
    starts = json.dumps([round((w["sent"] - windows[0]["sent"]) * 1000) for w in windows])
    labels = f"{min(all_f):g}–{max(all_f):g} MHz · sampled frequencies · {level_limits[0]:g} to {level_limits[1]:g} dBm"
    pages = []
    for index, w in enumerate(windows, 1):
        image, counts = sweep_image(w, index, events, peers, bounds, freq_limits, level_limits)
        detail = ", ".join(f"{escape(peer)} {count}" for peer, count in counts.items())
        label = f"Sweep {index} of {len(windows)}"
        pages.append(f'<section id="s{index}" data-pass="{index}"{"" if index == 1 else " hidden"}>'
                     f'<h2>{label}</h2><p>{w["ms"]} ms · {len(w["levels"])} RSSI samples</p>'
                     f'<img alt="Spectrum and report timing for sweep {index}" '
                     f'src="data:image/png;base64,{image}"><p><b>Confirmed reports</b> · {sum(counts.values())}'
                     f'{" · " + detail if detail else ""}</p></section>')
    options = "".join(f'<option value="{i}">{i}</option>' for i in range(1, len(windows)+1))
    page = '''<!doctype html><html lang="en"><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1"><title>Dual-radio bench replay</title>
<style>*{box-sizing:border-box}html{color-scheme:dark}body{max-width:56rem;margin:1.2rem auto;padding:0 1rem;background:#081116;color:#cee3e0;font:15px/1.5 "Cascadia Mono",Consolas,monospace}h1{color:#6ee5d4;font-size:clamp(1.25rem,4vw,2rem)}h1,h2,p{margin:.35rem 0}h2{font-size:1.1rem;color:#b8e9dc}nav{display:flex;align-items:center;gap:.6rem;padding:.8rem 0;flex-wrap:wrap}button,select{font:inherit;padding:.3rem .6rem;color:#b6eee0;background:#10242b;border:1px solid #548087}button:disabled{opacity:.45}section,.water{border-block:1px solid #406069;padding:.8rem 0}img{width:100%;height:auto;display:block}canvas{width:100%;height:105px;background:#000}footer,small{color:#a9bcbf;font-size:.88rem}footer{margin-top:.8rem}small{overflow-wrap:anywhere}</style>
<h1>LR2021 + C6 / REPLAY</h1><small>''' + escape(log.name) + '''</small>
<nav aria-label="Sweep selection"><button id="prev" type="button">[&lt;] Prev</button>
<button id="play" type="button" aria-pressed="false">[&gt;] Play</button>
<label>Sweep <select id="pick">''' + options + '''</select></label>
<button id="next" type="button">Next [&gt;]</button></nav><div class="water"><h2>RF waterfall</h2>
<canvas id="wf" width="940" height="126" aria-label="LR spectrum history, newest pass at the top"></canvas>
<small>''' + labels + ''' · newest at top</small></div><main>''' + "".join(pages) + '''</main>
<footer>Each dot is one narrowband energy reading. The LR visits frequencies in sequence.
Shading marks time guaranteed to fall within the whole sweep operation, including setup and recovery.
Each horizontal mark spans one C6 report's clock uncertainty. Dark marks fall entirely inside the shaded interval.
Amber marks have uncertain overlap. Reports that arrived together can share a mark; the counts include each report.</footer>
<script>
const pages = Array.from(document.querySelectorAll('main section'));
const pick = document.getElementById('pick'), prev = document.getElementById('prev'), next = document.getElementById('next');
const play = document.getElementById('play'), canvas = document.getElementById('wf');
const ctx = canvas.getContext('2d'), strip = new Image(), times = ''' + starts + ''';
const reduced = window.matchMedia('(prefers-reduced-motion: reduce)');
let running = false, anchor = 0, frame = 0;
function paint(i, progress = 1) {
    ctx.clearRect(0, 0, canvas.width, canvas.height);
    if (!strip.naturalWidth) return;
    const row = canvas.height / Math.min(16, pages.length);
    const top = i === 0 ? 0 : (progress - 1) * row;
    ctx.drawImage(strip, 0, pages.length - i - 1, strip.naturalWidth, i + 1,
                  0, top, canvas.width, (i + 1) * row);
}
function show(i) {
    i = Math.max(0, Math.min(pages.length - 1, i));
    pages.forEach((page, j) => {page.hidden = i !== j});
    pick.selectedIndex = i; prev.disabled = i === 0; next.disabled = i === pages.length - 1; paint(i);
}
function playback(on) {
    cancelAnimationFrame(frame); running = on;
    play.setAttribute('aria-pressed', String(on)); play.textContent = on ? '[||] Pause' : '[>] Play';
    if (!on) return;
    if (pick.selectedIndex === pages.length-1) show(0);
    anchor = performance.now() - times[pick.selectedIndex];
    frame = requestAnimationFrame(tick);
}
function tick(now) {
    if (!running) return;
    const elapsed = now - anchor;
    let i = pick.selectedIndex;
    while (i+1 < times.length && elapsed >= times[i+1]) i++;
    if (pick.selectedIndex !== i) show(i);
    if (i+1 === times.length) {playback(false); return;}
    paint(i, reduced.matches ? 1 : Math.min(1, (elapsed-times[i])/Math.max(1,Math.min(250,times[i+1]-times[i]))));
    frame = requestAnimationFrame(tick);
}
function jump(i) {playback(false); show(i);}
pick.onchange = () => jump(pick.selectedIndex);
prev.onclick = () => jump(pick.selectedIndex - 1);
next.onclick = () => jump(pick.selectedIndex + 1);
play.onclick = () => playback(!running);
strip.onload = () => paint(pick.selectedIndex);
strip.src = 'data:image/png;base64,''' + strip + '''';
show(0);
</script></html>'''
    output.write_text(page, encoding="utf-8")


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("log", type=Path)
    p.add_argument("output", type=Path)
    args = p.parse_args()
    try:
        write_replay(args.log, args.output)
    except (OSError, ValueError, ImportError) as exc:
        p.exit(2, f"{p.prog}: {exc}\n")
