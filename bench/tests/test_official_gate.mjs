// Official-build gate (bench/workers/official_gate.js) and the hub Worker that uses it.
// The fixed signatures are the ones bench/tests/test_ls_official_core.c checks on the board side
// (computed with Python's hmac), so the board and the Workers agree on every byte.
// Run: node bench/tests/test_official_gate.mjs
import { register } from "node:module";
import { createHmac, createHash } from "node:crypto";

// The Workers are ES modules whatever package.json sits above the checkout: one with
// "type": "commonjs" in a parent folder (npm init in the home folder) made node load them as CJS.
register("data:text/javascript," + encodeURIComponent(
  'export async function resolve(s, c, n) { if (s === "cloudflare:workers") return { url: "data:text/javascript,' +
  encodeURIComponent("export class DurableObject { constructor(s, e) { this.ctx = s; this.env = e; } }") +
  '", shortCircuit: true }; const r = await n(s, c);' +
  ' if (/\\/bench\\/(workers|hub_worker)\\/[^/]+\\.js$/.test(r.url)) return { ...r, format: "module" };' +
  ' return r; }'));

const gate = await import(new URL("../workers/official_gate.js", import.meta.url));
const hub = (await import(new URL("../hub_worker/worker.js", import.meta.url))).default;

let fails = 0, runs = 0;
function check(name, ok, extra) {
  runs++;
  if (!ok) { fails++; console.log("FAIL " + name + (extra !== undefined ? " -> " + JSON.stringify(extra) : "")); }
}

const KEYHEX = [...Array(32).keys()].map((i) => i.toString(16).padStart(2, "0")).join("");
const KEY = Buffer.from(KEYHEX, "hex");
const ENV0 = { BUILD_KEYS: JSON.stringify({ k1: KEYHEX }) };
const hmac = (t) => createHmac("sha256", KEY).update(t).digest("hex");
const sha = (b) => createHash("sha256").update(b).digest("hex");
const sigFor = (method, path, did, ver, body) => "k1." + hmac(`LS1\n${method}\n${path}\n${did || "-"}\n${ver}\n${body ? sha(body) : "-"}`);
const signBundle = (obj) => { const t = JSON.stringify(obj); const pre = t.slice(0, -1); return pre + ',"lssig":"k1.' + hmac("LS1B\n" + pre) + '"}'; };

// ---- the board's own vectors
{
  const r = new Request("https://tiles.terminalbay.com/v1/1/2/3.mvt?x=1", { headers: {
    "x-ls-ver": "3.4.0-gabc", "x-ls-sig": "k1.6b7ec6e8436c404b63e2ee2e75e6d1daf29a1fedebae785bd099de3c7322aa66" } });
  check("tile vector verifies", (await gate.verifyRequest(r, ENV0)).state === "signed");
  check("retired key id is bad", (await gate.verifyRequest(r, { BUILD_KEYS: "{}" })).state === "bad");
  const body = '{"v":1,"note":"hi"}';
  check("body hash vector", (await gate.sha256hex(new TextEncoder().encode(body))) === "9fbc5ff74bf59e0884e82214bbf657f89d3f72f067da16c642f554760b046b17");
  const c = new Request("https://hub.terminalbay.com/v1/chat/global?fmt=t", { method: "POST", body, headers: {
    "x-ls-ver": "3.4.0-gabc", "x-ls-sig": "k1.3cbe66c4d1387c4c64a89fb81841758047e3e739f2372508c791db23898603c8" } });
  check("chat vector verifies", (await gate.verifyRequest(c, ENV0, { did: "3f9a0c12b7e4d581", bodyHex: sha(body) })).state === "signed");
  check("chat vector bound to the device id", (await gate.verifyRequest(c, ENV0, { did: "0000000000000000", bodyHex: sha(body) })).state === "bad");
  check("chat vector bound to the body", (await gate.verifyRequest(c, ENV0, { did: "3f9a0c12b7e4d581", bodyHex: sha("x") })).state === "bad");
  const b = '{"v":1,"end":1,"lssig":"k1.6694f318a2a208d2dfa4094556b4a08488b50e665f9515baddf2b89cbed99d5e"}';
  check("bundle vector verifies", (await gate.verifyBundle(b, ENV0)).state === "signed");
  check("bundle vector with a trailing newline", (await gate.verifyBundle(b + "\n", ENV0)).state === "signed");
  check("edited bundle is bad", (await gate.verifyBundle(b.replace('"v":1', '"v":2'), ENV0)).state === "bad");
  check("unsigned bundle is none", (await gate.verifyBundle('{"v":1,"end":1}', ENV0)).state === "none");
  check("no headers is none", (await gate.verifyRequest(new Request("https://x/v1/a"), ENV0)).state === "none");
  check("version without sig is bad", (await gate.verifyRequest(new Request("https://x/v1/a", { headers: { "x-ls-ver": "1" } }), ENV0)).state === "bad");
}

// ---- settings
check("legacy open by default", gate.legacyOpen({}) && !gate.legacyOpen({ LEGACY_UNSIGNED: "0" }));
for (const [v, want] of [["3.3.0-g5207415af478", true], ["3.3.0", true], ["2.23.2", true], ["v3.2.1-g0123456", true],
  ["3.3.1", false], ["3.4.0-g0123456", false], ["3.3.0-g5207415af478-dirty", false], ["3.3.0-rc1", false], ["", false], ["x", false]])
  check("legacy version " + v, gate.legacyVersionOk(v, {}) === want);
check("web origin", gate.webOrigin(new Request("https://h/", { headers: { origin: "https://terminalbay.com" } }), {})
  && !gate.webOrigin(new Request("https://h/", { headers: { origin: "https://evil.example" } }), {})
  && !gate.webOrigin(new Request("https://h/"), {}));

// ---- the hub Worker, with its storage stubbed
const J = (o) => new Response(JSON.stringify(o), { headers: { "content-type": "application/json" } });
function env(extra) {
  const e = { ...ENV0, ...extra, puts: [], lops: [] };
  e.REGISTRY = { idFromName: () => "r", get: () => ({ fetch: async (u) => J(String(u).endsWith("/code") ? { code: "123456" } : { ok: true }) }) };
  e.LOCKER_DO = { idFromName: (x) => x, get: () => ({ fetch: async (u) => { const op = new URL(u).pathname.slice(1); e.lops.push(op);
    return J(op === "auth" ? { role: "dev", official: false } : op === "list" ? { files: [] } : { ok: true }); } }) };
  e.CHAT = { idFromName: (x) => x, get: () => ({ fetch: async () => J({ ok: true, id: 1 }) }) };
  e.REPORTS = { put: async (k, b, o) => { e.puts.push(o.customMetadata); } };
  return e;
}
const ctx = { waitUntil() {} };
const DID = "3f9a0c12b7e4d581";
const report = (body, headers) => new Request("https://hub.terminalbay.com/v1/report", { method: "POST", body,
  headers: { "content-type": "application/json", "content-length": String(Buffer.byteLength(body)), "x-dev": DID, ...headers } });
async function call(r, e) { const res = await hub.fetch(r, e, ctx); let j = null; try { j = await res.json(); } catch {} return { s: res.status, j }; }

{
  const bundle = JSON.stringify({ v: 1, board: "T-Display-P4", version: "3.4.0-g0123456789ab", end: 1 });
  let e = env();
  let r = await call(report(bundle, { "x-ls-ver": "3.4.0-g0123456789ab", "x-ls-sig": sigFor("POST", "/v1/report", DID, "3.4.0-g0123456789ab", bundle) }), e);
  check("signed board report accepted", r.s === 200 && e.puts[0]?.build === "official:k1", [r, e.puts]);

  e = env();
  r = await call(report(signBundle(JSON.parse(bundle))), e);
  check("signed bundle accepted without headers", r.s === 200 && e.puts[0]?.build === "official:k1", r);

  e = env();
  r = await call(report(bundle), e);
  check("fork of the newer source refused", r.s === 403 && r.j?.code === "official_only" && e.puts.length === 0, r);

  e = env();
  r = await call(report(bundle, { "x-ls-ver": "3.4.0", "x-ls-sig": "k1." + "0".repeat(64) }), e);
  check("bad signature refused", r.s === 403 && /signature/.test(r.j?.error), r);

  const old = JSON.stringify({ v: 1, board: "T-Display-P4", version: "3.3.0-g5207415af478", end: 1 });
  e = env();
  r = await call(report(old), e);
  check("3.3.0 board report accepted in the legacy window", r.s === 200 && e.puts[0]?.build === "legacy", r);
  e = env({ LEGACY_UNSIGNED: "0" });
  r = await call(report(old), e);
  check("3.3.0 board report refused once the window closes", r.s === 403, r);

  const web = (att) => JSON.stringify({ board: "T-Display-P4", version: "x", note: "n", text: "it broke", from: "terminalbay.com/?m=lakeshark-cloud",
    ...(att ? { attachment: { name: "b.json", size: att.length, type: "", encoding: "text", data: att } } : {}) });
  e = env();
  r = await call(report(web(null), { origin: "https://terminalbay.com" }), e);
  check("website report without a bundle refused", r.s === 403 && /bundle/.test(r.j?.error), r);
  e = env({ LEGACY_UNSIGNED: "0" });
  r = await call(report(web(signBundle(JSON.parse(bundle)))), e);
  check("website report with a signed bundle accepted", r.s === 200 && e.puts[0]?.build === "official-web:k1", r);
  e = env();
  r = await call(report(web(old)), e);
  check("website report with a 3.3.0 bundle accepted in the window", r.s === 200 && e.puts[0]?.build === "legacy-web", r);
  e = env({ LEGACY_UNSIGNED: "0" });
  r = await call(report(web(old)), e);
  check("website report with a 3.3.0 bundle refused after", r.s === 403, r);
}

{
  const send = (body, headers) => new Request("https://hub.terminalbay.com/v1/chat/global?fmt=t", { method: "POST", body,
    headers: { "content-type": "text/plain", "x-dev": DID, ...headers } });
  const ver = "3.4.0-g0123456789ab";
  let r = await call(send("hello there", { "x-ls-ver": ver, "x-ls-sig": sigFor("POST", "/v1/chat/global", DID, ver, "hello there") }), env({ LEGACY_UNSIGNED: "0" }));
  check("signed chat send accepted", r.s === 200, r);
  r = await call(send("hello there", { "x-ls-ver": ver, "x-ls-sig": sigFor("POST", "/v1/chat/global", DID, ver, "other text") }), env());
  check("chat send with a reused signature refused", r.s === 403, r);
  r = await call(send("hello there"), env({ LEGACY_UNSIGNED: "0" }));
  check("unsigned board chat refused after the window", r.s === 403 && r.j?.code === "official_only", r);
  r = await call(send("hello there"), env());
  check("unsigned board chat served in the window", r.s === 200, r);
  r = await call(send("hello there", { origin: "https://terminalbay.com" }), env({ LEGACY_UNSIGNED: "0" }));
  check("website chat stays open", r.s === 200, r);
  r = await call(send("hello there", { origin: "https://terminalbay.com" }), env({ LEGACY_UNSIGNED: "0", WEB_CHAT: "0" }));
  check("WEB_CHAT 0 closes website chat", r.s === 403, r);
  r = await call(new Request("https://hub.terminalbay.com/v1/chat/global?fmt=t&n=30"), env({ LEGACY_UNSIGNED: "0" }));
  check("reading a room stays open", r.s === 200, r);
}

{
  const sec = "0123456789abcdef0123456789abcdef";
  const pair = (headers) => new Request("https://hub.terminalbay.com/v1/locker/pair", { method: "POST",
    headers: { authorization: "Bearer " + DID + "." + sec, "x-dev": DID, ...headers } });
  const ver = "3.4.0-g0123456789ab";
  let e = env({ LEGACY_UNSIGNED: "0" });
  let r = await call(pair({ "x-ls-ver": ver, "x-ls-sig": sigFor("POST", "/v1/locker/pair", DID, ver, null) }), e);
  check("signed locker pair accepted", r.s === 200 && r.j?.code === "123456" && e.lops.includes("init"), r);
  e = env({ LEGACY_UNSIGNED: "0" });
  r = await call(pair({}), e);
  check("unsigned locker pair refused after the window", r.s === 403 && e.lops.length === 0, r);
  e = env();
  r = await call(pair({}), e);
  check("unsigned locker pair served in the window", r.s === 200, r);
  e = env({ LEGACY_UNSIGNED: "0" });
  const list = new Request("https://hub.terminalbay.com/v1/locker/files?fmt=t", { headers: { authorization: "Bearer " + DID + "." + sec,
    "x-ls-ver": ver, "x-ls-sig": sigFor("GET", "/v1/locker/files", DID, ver, null) } });
  r = await call(list, e);
  check("signed locker list marks the locker official", e.lops.includes("official"), [r, e.lops]);
}

console.log(`${runs} run, ${runs - fails} passed, ${fails} failed`);
process.exit(fails ? 1 : 0);
