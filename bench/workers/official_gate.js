// Official-build gate for the LakeShark Workers (hub.terminalbay.com, tiles.terminalbay.com).
// The signing rules are in components/lakeshark/core/ls_official_core.h, and
// bench/tests/test_official_gate.mjs checks this file against the board's own vectors.
//
// Settings (wrangler secret / [vars]; the keys are never in this repository):
//   BUILD_KEYS       secret, JSON {"k1":"<64 hex>"}: the build keys official builds carry. Removing a
//                    key id retires every build that carries it.
//   LEGACY_UNSIGNED  "1" (the default) serves requests that carry no signature at all, which is what
//                    every official board made before builds signed (3.3.0 and older) sends. "0" refuses
//                    them: set it once the boards in the field have updated.
//   LEGACY_MAX_VERSION  highest x.y.z an unsigned report may claim (default "3.3.0"); a build of the
//                    newer public source says a newer version and signs nothing.
//   WEB_ORIGINS      the site origins whose pages may use the open web paths
//                    (default https://terminalbay.com,https://www.terminalbay.com).
const enc = new TextEncoder();
const hexOf = (u8) => [...u8].map((x) => x.toString(16).padStart(2, "0")).join("");

export const OFFICIAL_ONLY = "official builds only";

let cache = { src: null, keys: new Map() };
export async function buildKeys(env) {
  const src = (env && env.BUILD_KEYS) || "";
  if (cache.src === src) return cache.keys;
  const keys = new Map();
  try {
    for (const [kid, hx] of Object.entries(JSON.parse(src || "{}"))) {
      if (!/^[a-z0-9]{1,8}$/.test(kid) || !/^[0-9a-fA-F]{64}$/.test(String(hx))) continue;
      const raw = new Uint8Array(String(hx).match(/../g).map((h) => parseInt(h, 16)));
      keys.set(kid, await crypto.subtle.importKey("raw", raw, { name: "HMAC", hash: "SHA-256" }, false, ["sign", "verify"]));
    }
  } catch {}
  cache = { src, keys };
  return keys;
}

export async function sha256hex(bytes) {
  return hexOf(new Uint8Array(await crypto.subtle.digest("SHA-256", bytes)));
}

export function canon(method, path, did, ver, bodyHex) {
  return `LS1\n${method}\n${path}\n${did || "-"}\n${ver}\n${bodyHex || "-"}`;
}

function splitSig(s) {
  const m = /^([a-z0-9]{1,8})\.([0-9a-f]{64})$/.exec(String(s || ""));
  return m ? { kid: m[1], mac: new Uint8Array(m[2].match(/../g).map((h) => parseInt(h, 16))) } : null;
}

// "ok" | "bad" (unknown or retired key id, or a wrong MAC)
async function check(env, sig, text) {
  const s = splitSig(sig);
  if (!s) return { ok: false, kid: "" };
  const k = (await buildKeys(env)).get(s.kid);
  if (!k) return { ok: false, kid: s.kid };
  return { ok: await crypto.subtle.verify("HMAC", k, s.mac, enc.encode(text)), kid: s.kid };
}

// A board request. bodyHex: hex SHA-256 of the body, or "-" for none / streamed. did: the hub device
// id the board signed ("-" for tiles). Returns { state: "signed" | "bad" | "none", ver, kid }.
export async function verifyRequest(req, env, { did = "-", bodyHex = "-" } = {}) {
  const sig = req.headers.get("x-ls-sig") || "";
  const ver = req.headers.get("x-ls-ver") || "";
  if (!sig && !ver) return { state: "none", ver: "", kid: "" };
  if (!sig || !ver || ver.length > 64) return { state: "bad", ver, kid: "" };
  const path = new URL(req.url).pathname;
  const r = await check(env, sig, canon(req.method, path, did, ver, bodyHex));
  return { state: r.ok ? "signed" : "bad", ver, kid: r.kid };
}

// A signed bundle (a report body, or the board bundle a person attached on the website): JSON that
// ends with ,"lssig":"<kid>.<hex>"}. Returns { state: "signed" | "bad" | "none", kid }.
const TAG = ',"lssig":"';
export async function verifyBundle(text, env) {
  if (typeof text !== "string") return { state: "none", kid: "" };
  const t = text.replace(/\s+$/, "");
  const at = t.lastIndexOf(TAG);
  if (at < 0) return { state: "none", kid: "" };
  const tail = t.slice(at + TAG.length);
  if (!tail.endsWith('"}')) return { state: "bad", kid: "" };
  const r = await check(env, tail.slice(0, -2), "LS1B\n" + t.slice(0, at));
  return { state: r.ok ? "signed" : "bad", kid: r.kid };
}

export const legacyOpen = (env) => String((env && env.LEGACY_UNSIGNED) ?? "1") !== "0";

export function webOrigin(req, env) {
  const o = req.headers.get("origin") || "";
  const list = String((env && env.WEB_ORIGINS) || "https://terminalbay.com,https://www.terminalbay.com")
    .split(",").map((s) => s.trim()).filter(Boolean);
  return !!o && list.includes(o);
}

// An unsigned report may come from an official board made before builds signed: a clean release
// version no newer than LEGACY_MAX_VERSION. Forks of the newer public source say a newer version.
export function legacyVersionOk(ver, env) {
  const m = /^v?(\d+)\.(\d+)\.(\d+)(?:-g[0-9a-f]{7,40})?$/.exec(String(ver || "").trim());
  if (!m) return false;
  const mx = /^(\d+)\.(\d+)\.(\d+)$/.exec(String((env && env.LEGACY_MAX_VERSION) || "3.3.0"));
  if (!mx) return false;
  for (let i = 1; i <= 3; i++) {
    const a = Number(m[i]), b = Number(mx[i]);
    if (a !== b) return a < b;
  }
  return true;
}
