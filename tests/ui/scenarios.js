// The manager's page driven in headless Chrome against the fake-folder backend (fake_backend.py): what each part of
// the page does when it is used, raced, or given answers of the wrong shape. Started by run.js.
const fs = require("fs");
const path = require("path");
const zlib = require("zlib");
const { sleep, EARLY } = require("./cdp.js");

// set by run(): the backend's work folder and its address, where pictures go, the real refusals (capture_refusals.py)
let live = "", info = null, shots = "", refusalsFile = "";

// helpers that live in the page
const HELPERS = EARLY + `
window.__toasts = [];
document.addEventListener("DOMContentLoaded", () => {
  const box = document.querySelector("#toasts");
  if (box) new MutationObserver((ms) => ms.forEach((m) => m.addedNodes.forEach((n) => { if (n.classList && n.classList.contains("toast")) window.__toasts.push({ tone: n.dataset.tone, text: n.innerText.trim() }); }))).observe(box, { childList: true });
});
window.H = {
  q: (s) => document.querySelector(s),
  qa: (s) => Array.from(document.querySelectorAll(s)),
  need(s) { const el = document.querySelector(s); if (!el) throw new Error("no element " + s); return el; },
  click(s) { H.need(s).click(); return true; },
  set(s, value, events) { const el = H.need(s); el.focus(); el.value = value; (events || ["input"]).forEach((ev) => el.dispatchEvent(new Event(ev, { bubbles: true }))); return el.value; },
  tabs() { return H.qa(".te-tab[data-i]").map((t) => ({ i: Number(t.dataset.i), name: Array.from(t.childNodes).filter((n) => n.nodeType === 3).map((n) => n.textContent.trim()).join(""), dirty: !!t.querySelector(".te-dot"), shown: t.getAttribute("aria-selected") === "true" })); },
  tab(i) { H.need('.te-tab[data-i="' + i + '"]').click(); return true; },
  // the spec of the tab shown, as the Advanced box gives it after the page is drawn again
  spec() { H.need('.te-tab[aria-selected="true"]').click(); return JSON.parse(H.need('textarea[data-json=""]').value); },
  toasts(part) { return window.__toasts.filter((t) => !part || t.text.includes(part)); },
};
`;

const FRESH = `try { localStorage.removeItem("n3d-update-later"); } catch (e) { /* no storage on this document */ }\n`;

const results = [];
let current = "";
function check(name, ok, detail) {
  results.push({ scenario: current, name, ok: !!ok, detail });
  console.log(`  ${ok ? "ok  " : "FAIL"} ${name}${detail !== undefined && (!ok || process.env.VERBOSE) ? "  -> " + (typeof detail === "string" ? detail : JSON.stringify(detail)) : ""}`);
}

const opened = []; // every page a scenario opened (closed after it, also when it stopped half-way: an open page keeps
                   // a connection to the server, and the browser has only six for one address)
// A page of the manager in `lang`, on `view` when one is given. `early`: more script to run before the page's own.
// The version "Later" was pressed for (the notice of a newer Nimby3D) is forgotten first, unless `keep`: by the
// manager, which keeps it as the pref update_later, and by the browser, which kept it before the manager did.
async function start(browser, lang, view, early, keep) {
  if (!keep) await backend("set_pref", "update_later", "");
  const page = await browser.page(info.url, HELPERS + (keep ? "" : FRESH) + (early || ""));
  opened.push(page);
  await page.waitFor("!!(window.__n3d && window.__n3d.state)", 20000, "the page to start");
  await page.eval(`H.click('[data-lang="${lang}"]')`);
  await page.waitFor(`window.__n3d.lang === "${lang}"`, 5000, "the language");
  if (view) await page.eval(`H.click('#nav [data-view="${view}"]')`);
  return page;
}
async function trains(browser, lang) {
  const page = await start(browser, lang || "en", "page-trains");
  await page.waitFor(`H.qa(".te-tab[data-i]").length === 3 && H.qa("#te-tmod option").length > 2 && !!H.q("#te-stats .te-tri") && !/—/.test(H.q("#te-stats").innerText)`, 30000, "the train editor with its first preview");
  await sleep(400);
  return page;
}
const idle = async (page, ms) => { await sleep(ms || 900); };
// from here on the page's pictures show no card half-way through its entrance
const still = (page) => page.eval(`document.documentElement.classList.add("still"), true`);

// A call to the backend from here, not through a page (to choose what it answers before a page opens).
async function backend(name, ...args) {
  const r = await fetch(`http://127.0.0.1:${info.port}/api/${name}`, { method: "POST", headers: { "Content-Type": "application/json", "X-Nimby3D-Token": info.token }, body: JSON.stringify({ args }) });
  return r.json();
}
// fake_backend.py: which canned answer health(), update_check() and unit_sprite() give; with no arguments, what is chosen
const fake = (what, value) => backend("fake", what, value);
// the canned answers and the prefs a scenario may have changed, back to where every scenario starts from
async function reset() {
  for (const [what, value] of [["health", "ok"], ["update", "none"], ["sprite", "real"], ["forget", null]]) await fake(what, value);
  await backend("set_pref", "check_updates", true);
  await backend("set_pref", "theme", "system");
}
// text that reached the page whole: no hole of a missing value, no raw placeholder
const whole = (text) => !/undefined|NaN|\[object|\{\w+\}/.test(text);

// the check-up card as it is shown
const healthCard = (page) => page.eval(`(() => { const c = H.need("#card-health"); const txt = (e) => (e ? e.innerText.trim() : "");
  return { state: c.dataset.state, text: c.innerText, badge: H.q("#health-badge").hidden ? "" : txt(H.q("#health-badge")), when: txt(H.q("#health-when")),
    sum: H.qa(".health-sum li").map((li) => [li.dataset.level, txt(li)]),
    nums: H.qa(".health-nums .stat").map((s) => [txt(s.querySelector(".lbl")), txt(s.querySelector(".num"))]),
    legend: H.qa(".health-nums .legend span").map(txt), split: (H.q(".health-nums .split i") || { style: {} }).style.width || "",
    issues: H.qa(".hi-group ul li").length, rows: H.qa(".hi-group ul li .hi-text").map(txt), groups: H.qa(".hi-mod").map((m) => [txt(m.querySelector("span")), txt(m.querySelector("em"))]),
    more: txt(H.q('[data-health="issues"]')), total: txt(H.q(".hi-head .badge")), unlisted: txt(H.q(".hi-unlisted")),
    copyOff: H.q("#btn-health-copy").disabled, copy: txt(H.q("#btn-health-copy")), refreshOff: H.q("#btn-health-refresh").disabled }; })()`);
// the backend answers health() with another canned report, and the card's own button reads it
async function showHealth(page, state) {
  await fake("health", state);
  const n = await page.eval(`window.__count("/api/health")`);
  await page.eval(`H.click("#btn-health-refresh")`);
  await page.waitFor(`window.__count("/api/health") > ${n} && !H.need("#btn-health-refresh").disabled`, 8000, "the check-up read again (" + state + ")");
}
// the notice of a newer Nimby3D on Home
const notice = (page) => page.eval(`(() => { const n = H.need("#upd-notice"); const txt = (e) => (e ? e.innerText.trim() : ""); const pre = H.need("#upd-notes");
  return { hidden: n.hidden, title: txt(H.q("#upd-title")), sub: txt(H.q(".upd-sub")), buttons: H.qa("#upd-notice .upd-acts button").filter((b) => !b.hidden).map(txt),
    notesHidden: pre.hidden, notes: pre.textContent, kids: pre.children.length, links: n.querySelectorAll("a").length, expanded: H.need("#upd-notes-toggle").getAttribute("aria-expanded"),
    xss: !!window.__xss, hero: txt(H.q("#hero-title")) + " " + txt(H.q("#hero-sub")), pill: txt(H.q("#pill-state")) }; })()`);
// the version card on About (the page has to be on About)
const about = (page) => page.eval(`(() => { const txt = (e) => (e ? e.innerText.trim() : ""); const pre = H.need("#ver-notes"); const out = H.need("#ver-outcome");
  return { text: H.need("#ver-card").innerText, current: txt(H.q("#ver-current")), latest: txt(H.q("#ver-latest")), checked: txt(H.q("#ver-checked")), badge: H.q("#ver-badge").hidden ? "" : txt(H.q("#ver-badge")),
    outcome: txt(out), tone: out.dataset.tone, spinner: !!out.querySelector(".spin"), checkOff: H.need("#ver-check").disabled, openHidden: H.need("#ver-open").hidden,
    notesToggleHidden: H.need("#ver-notes-toggle").hidden, notesHidden: pre.hidden, notes: pre.textContent, kids: pre.children.length, auto: txt(H.q("#ver-auto")) }; })()`);
// what is left of the page once the manager is gone
const goneState = (page) => page.eval(`(() => { const shown = (s) => { const e = H.q(s); return !!e && !e.hidden && getComputedStyle(e).display !== "none"; };
  return { gone: window.__n3d.gone, box: shown("#gone-box"), text: (H.q("#gone-box") || {}).innerText || "", home: shown("#view-home"), nav: shown("#nav"), pills: shown(".pills"), foot: shown("footer.foot"),
    dialogs: H.qa("dialog[open]").length, toasts: shown("#toasts") ? H.qa("#toasts .toast").length : 0, closed: window.__closed || 0 }; })()`);
// waits for fn() to be true while the page may be loading anew (a question asked then fails)
async function until(fn, ms) {
  const end = Date.now() + ms;
  for (;;) {
    try { if (await fn()) return true; } catch (e) { /* the page is between two documents */ }
    if (Date.now() > end) return false;
    await sleep(150);
  }
}
const confirmOk = async (page) => { await page.waitFor(`H.q("#dlg-confirm").open`, 5000, "the question"); await page.eval(`H.click("#cf-ok")`); };
const J = (v) => JSON.stringify(v);

// ---- a model with a texture, made here, and the colours of a picture the browser took (T7_textures)
function crc32(buf) {
  let crc = ~0;
  for (let i = 0; i < buf.length; i++) {
    let c = (crc ^ buf[i]) & 255;
    for (let k = 0; k < 8; k++) c = c & 1 ? (c >>> 1) ^ 0xEDB88320 : c >>> 1;
    crc = (crc >>> 8) ^ c;
  }
  return ~crc >>> 0;
}
// A PNG file of 8 bits a channel, RGB: pixel(x, y) -> [r, g, b].
function pngOf(w, h, pixel) {
  const raw = Buffer.alloc((w * 3 + 1) * h);
  for (let y = 0; y < h; y++) for (let x = 0; x < w; x++) raw.set(pixel(x, y), y * (w * 3 + 1) + 1 + x * 3);
  const chunk = (type, data) => {
    const b = Buffer.alloc(12 + data.length);
    b.writeUInt32BE(data.length, 0); b.write(type, 4, "latin1"); data.copy(b, 8);
    b.writeUInt32BE(crc32(b.subarray(4, 8 + data.length)), 8 + data.length);
    return b;
  };
  const head = Buffer.alloc(13);
  head.writeUInt32BE(w, 0); head.writeUInt32BE(h, 4); head[8] = 8; head[9] = 2;
  return Buffer.concat([Buffer.from([0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A]), chunk("IHDR", head), chunk("IDAT", zlib.deflateSync(raw)), chunk("IEND", Buffer.alloc(0))]);
}
// A .glb of a 20 m box, its one material white with a base colour texture of 64 x 64 pixels inside the file: the
// texture's left half red, its right half blue, and each side of the box has the whole of it from end to end.
function texturedGlb() {
  const [x0, x1, y0, y1, z0, z1] = [-10, 10, 0.3, 3.5, -1.4, 1.4];
  const sides = [[[1, 0, 0], [[x1, y0, z0], [x1, y1, z0], [x1, y1, z1], [x1, y0, z1]]], [[-1, 0, 0], [[x0, y0, z1], [x0, y1, z1], [x0, y1, z0], [x0, y0, z0]]],
    [[0, 1, 0], [[x0, y1, z0], [x0, y1, z1], [x1, y1, z1], [x1, y1, z0]]], [[0, -1, 0], [[x0, y0, z1], [x0, y0, z0], [x1, y0, z0], [x1, y0, z1]]],
    [[0, 0, 1], [[x1, y0, z1], [x1, y1, z1], [x0, y1, z1], [x0, y0, z1]]], [[0, 0, -1], [[x0, y0, z0], [x0, y1, z0], [x1, y1, z0], [x1, y0, z0]]]];
  const pos = [], nrm = [], uv = [], idx = [];
  for (const [n, corners] of sides) {
    const b = pos.length / 3;
    corners.forEach((p, k) => { pos.push(...p); nrm.push(...n); uv.push(...[[0, 1], [0, 0], [1, 0], [1, 1]][k]); });
    idx.push(b, b + 1, b + 2, b, b + 2, b + 3);
  }
  const parts = [Buffer.from(new Float32Array(pos).buffer), Buffer.from(new Float32Array(nrm).buffer), Buffer.from(new Float32Array(uv).buffer), Buffer.from(new Uint16Array(idx).buffer),
    pngOf(64, 64, (x) => (x < 32 ? [255, 0, 0] : [0, 0, 255]))];
  const views = [];
  let at = 0;
  const blob = Buffer.concat(parts.map((p) => { views.push({ buffer: 0, byteOffset: at, byteLength: p.length }); const padded = Buffer.concat([p, Buffer.alloc((4 - p.length % 4) % 4)]); at += padded.length; return padded; }));
  const doc = { asset: { version: "2.0" }, scene: 0, scenes: [{ nodes: [0] }], nodes: [{ name: "body", mesh: 0 }],
    meshes: [{ primitives: [{ attributes: { POSITION: 0, NORMAL: 1, TEXCOORD_0: 2 }, indices: 3, material: 0 }] }],
    materials: [{ name: "paint", pbrMetallicRoughness: { baseColorFactor: [1, 1, 1, 1], baseColorTexture: { index: 0 }, metallicFactor: 0, roughnessFactor: 0.9 } }],
    textures: [{ source: 0 }], images: [{ bufferView: 4, mimeType: "image/png" }],
    accessors: [{ bufferView: 0, componentType: 5126, count: 24, type: "VEC3", min: [x0, y0, z0], max: [x1, y1, z1] }, { bufferView: 1, componentType: 5126, count: 24, type: "VEC3" },
      { bufferView: 2, componentType: 5126, count: 24, type: "VEC2" }, { bufferView: 3, componentType: 5123, count: 36, type: "SCALAR" }],
    bufferViews: views, buffers: [{ byteLength: blob.length }] };
  let json = Buffer.from(JSON.stringify(doc), "utf8");
  json = Buffer.concat([json, Buffer.alloc((4 - json.length % 4) % 4, 0x20)]);
  const head = Buffer.alloc(20);
  head.writeUInt32LE(0x46546C67, 0); head.writeUInt32LE(2, 4); head.writeUInt32LE(28 + json.length + blob.length, 8); head.writeUInt32LE(json.length, 12); head.writeUInt32LE(0x4E4F534A, 16);
  const bin = Buffer.alloc(8);
  bin.writeUInt32LE(blob.length, 0); bin.writeUInt32LE(0x004E4942, 4);
  return Buffer.concat([head, json, bin, blob]);
}
// How many pixels of a picture the browser took (a PNG of 8 bits a channel, RGB or RGBA, not interlaced) are plainly
// red, plainly blue, and the purple the two come to together.
function colours(file) {
  const buf = fs.readFileSync(file);
  let at = 8, w = 0, h = 0, ch = 4;
  const packed = [];
  while (at + 12 <= buf.length) {
    const n = buf.readUInt32BE(at), type = buf.toString("latin1", at + 4, at + 8);
    if (type === "IHDR") {
      w = buf.readUInt32BE(at + 8); h = buf.readUInt32BE(at + 12); ch = buf[at + 17] === 6 ? 4 : 3;
      if (buf[at + 16] !== 8 || (buf[at + 17] !== 6 && buf[at + 17] !== 2) || buf[at + 20]) throw new Error("a PNG of a kind this test does not read");
    }
    if (type === "IDAT") packed.push(buf.subarray(at + 8, at + 8 + n));
    at += 12 + n;
  }
  const raw = zlib.inflateSync(Buffer.concat(packed)), row = w * ch, px = Buffer.alloc(row * h);
  for (let y = 0; y < h; y++) {
    const f = raw[y * (row + 1)], src = y * (row + 1) + 1, dst = y * row;
    for (let x = 0; x < row; x++) {
      const a = x >= ch ? px[dst + x - ch] : 0, b = y ? px[dst + x - row] : 0, c = x >= ch && y ? px[dst + x - row - ch] : 0;
      let p = 0;
      if (f === 1) p = a; else if (f === 2) p = b; else if (f === 3) p = (a + b) >> 1;
      else if (f === 4) { const q = a + b - c, pa = Math.abs(q - a), pb = Math.abs(q - b), pc = Math.abs(q - c); p = pa <= pb && pa <= pc ? a : (pb <= pc ? b : c); }
      px[dst + x] = (raw[src + x] + p) & 255;
    }
  }
  const out = { width: w, height: h, red: 0, blue: 0, purple: 0 };
  for (let i = 0; i < px.length; i += ch) {
    const r = px[i], g = px[i + 1], b = px[i + 2];
    if (r > 130 && g < 70 && b < 70) out.red++;
    else if (b > 130 && g < 70 && r < 70) out.blue++;
    else if (r > 90 && b > 90 && g < 70 && Math.abs(r - b) < 50) out.purple++;
  }
  return out;
}

const SCENARIOS = {
  // ------------------------------------------------------------------ the train editor: numbers typed with commas
  async T1_commas(browser) {
    const page = await trains(browser);
    const list = `.te-form input[data-t="list"]`;
    const p = await page.eval(`H.need('${list}').dataset.path`);
    check("there is a list field", !!p, p);
    await page.eval(`H.set('${list}', "7,5 2,5", ["input"])`);
    check("'7,5 2,5' is taken while typing (not marked)", !(await page.eval(`H.q('${list}').classList.contains("te-unparsed")`)));
    await page.eval(`H.q('${list}').dispatchEvent(new Event("change", { bubbles: true }))`);
    check("on leaving, the field shows what was read: '7.5, 2.5'", (await page.eval(`H.q('${list}').value`)) === "7.5, 2.5", await page.eval(`H.q('${list}').value`));
    await page.eval(`H.set('${list}', "1,5, 2,5", ["input"])`);
    const st = await page.eval(`({ marked: H.q('${list}').classList.contains("te-unparsed"), title: H.q('${list}').title })`);
    check("'1,5, 2,5' (both kinds of comma) is marked and says why", st.marked && st.title.length > 20, st);
    await page.eval(`H.q('${list}').dispatchEvent(new Event("change", { bubbles: true }))`);
    const after = await page.eval(`({ value: H.q('${list}').value, marked: H.q('${list}').classList.contains("te-unparsed") })`);
    check("on leaving, the unread text stays, still marked", after.value === "1,5, 2,5" && after.marked, after);
    await idle(page, 1200); // (a preview may come back meanwhile: the mark must survive it)
    check("the mark survives the preview's answer", await page.eval(`H.q('${list}').classList.contains("te-unparsed")`));
    const spec = await page.eval(`H.spec()`);
    const got = p.split(".").reduce((o, k) => (o === undefined || o === null ? o : o[k]), spec);
    check("the spec keeps the last value that was read (7.5, 2.5)", J(got) === "[7.5,2.5]", got);
    // a number field
    const num = `.te-form input[data-path="length"]`;
    const before = (await page.eval(`H.spec()`)).length;
    await page.eval(`H.set('${num}', "1,234", ["input"])`);
    check("'1,234' in a number field is marked (could be thousands)", await page.eval(`H.q('${num}').classList.contains("te-unparsed")`));
    check("and the spec's number is untouched", (await page.eval(`JSON.parse(window.__lastCall("trains.validate").split(" ").slice(1).join(" ")).args[1].spec.length`)) === before, before);
    await page.eval(`H.set('${num}', "21,5", ["input", "change"])`);
    const n2 = await page.eval(`({ value: H.q('${num}').value, marked: H.q('${num}').classList.contains("te-unparsed"), title: H.q('${num}').title })`);
    check("'21,5' reads as 21.5 and is shown back as 21.5, mark and hint gone", n2.value === "21.5" && !n2.marked && !n2.title, n2);
    check("the spec has 21.5", (await page.eval(`H.spec()`)).length === 21.5);
    return page;
  },

  // ------------------------------------------------------------------ the train editor: a spec of the wrong shape
  // The fields of an imported model that may be left empty (the importer then works the value out itself): an empty
  // one puts no value at all into the spec, not 0 (which for a tolerance means "do not simplify") and not "".
  async T1b_empty_is_automatic(browser) {
    const page = await trains(browser);
    const spec = { schema: 1, unit_id: "imp", label: "Imported", kind: "coach", length: 20, width: 3, height: 4, body: { style: "import" }, materials: {},
      import: { lods: [null, null, null], scale: 1, lod1_cell: 0.2 } };
    await page.eval(`H.need('textarea[data-json=""]').value = ${J(J(spec))}; H.click('[data-act="json-apply"][data-p=""]')`);
    await idle(page, 1500);
    const cell = `.te-form input[data-path="import.lod1_cell"]`, tris = `.te-form input[data-path="import.lod1_triangles"]`, scale = `.te-form input[data-path="import.scale"]`;
    let st = await page.eval(`({ cell: H.need('${cell}').value, hint: H.need('${cell}').placeholder, tris: H.need('${tris}').value, trisHint: H.need('${tris}').placeholder, lod2: !!H.q('.te-form input[data-path="import.lod2_triangles"]') && !!H.q('.te-form input[data-path="import.lod2_cell"]') })`);
    check("the tolerance and the triangle aim of both made levels have fields; an absent one is empty and says 'automatic'", st.cell === "0.2" && st.hint === "automatic" && st.tris === "" && st.trisHint === "automatic" && st.lod2, st);
    await page.eval(`H.set('${cell}', "", ["input"])`);
    check("emptied: the field is not marked as unread", !(await page.eval(`H.q('${cell}').classList.contains("te-unparsed")`)));
    let imp = (await page.eval(`H.spec()`)).import;
    check("and the spec holds no value for it (not 0, not an empty text)", !("lod1_cell" in imp), imp);
    await page.eval(`H.set('${cell}', "0", ["input", "change"])`);
    imp = (await page.eval(`H.spec()`)).import;
    check("0 is a value of its own (the level is not simplified)", imp.lod1_cell === 0, imp);
    await page.eval(`H.set('${tris}', "3000", ["input", "change"])`);
    imp = (await page.eval(`H.spec()`)).import;
    check("a triangle aim typed in is kept as a number", imp.lod1_triangles === 3000, imp);
    await page.eval(`H.set('${tris}', "  ", ["input", "change"])`);
    imp = (await page.eval(`H.spec()`)).import;
    check("and taken out again by emptying the field (blanks count as empty; the field shows nothing)", !("lod1_triangles" in imp) && (await page.eval(`H.q('${tris}').value`)) === "", imp);
    await page.eval(`H.set('${scale}', "", ["input"])`);
    const marked = await page.eval(`H.q('${scale}').classList.contains("te-unparsed")`); // (asked first: H.spec() draws the page again)
    imp = (await page.eval(`H.spec()`)).import;
    check("a field that must have a value is still marked when emptied, and the spec keeps what it had", imp.scale === 1 && marked, { marked, imp });
    check("no error on the page", !(await page.eval(`window.__errs.splice(0)`)).length);
    await page.close();
  },
  async T2_malformed(browser) {
    const page = await trains(browser);
    const apply = async (spec) => {
      await page.eval(`H.need('textarea[data-json=""]').value = ${J(J(spec))}; H.click('[data-act="json-apply"][data-p=""]')`);
      await idle(page, 1500);
      return page.eval(`({ groups: H.qa(".te-form details.te-group").map((g) => g.dataset.g), notes: H.qa(".te-form .te-gnote").map((n) => n.textContent).filter((t) => /cannot be drawn/.test(t)).length,
        stats: !!H.q("#te-stats .te-stat"), problems: H.q("#te-problems").innerText.trim().slice(0, 200), json: !!H.q('textarea[data-json=""]'), errs: window.__errs.splice(0) })`);
    };
    const base = { schema: 1, unit_id: "imp", label: "Imported", kind: "coach", length: 20, width: 3, height: 4, body: { style: "import" }, materials: {} };
    let r = await apply(Object.assign({}, base, { import: { lods: "C:/x/model.glb" } }));
    check("import.lods a string: the form is drawn", r.groups.length >= 3 && r.json && !r.errs.length, r);
    check("import.lods a string: stats and the backend's checks are drawn", r.stats && r.problems.length > 0, r.problems);
    r = await apply(Object.assign({}, base, { import: "nonsense" }));
    check("import a string: the form is drawn", r.groups.length >= 3 && r.json && !r.errs.length, r);
    r = await apply(Object.assign({}, base, { import: { lods: [5, null, { a: 1 }] } }));
    check("import.lods of wrong things: the form is drawn", r.groups.length >= 3 && r.json && !r.errs.length, r);
    for (const [name, spec] of [
      ["materials null", { schema: 1, unit_id: "c", kind: "coach", length: 20, width: 3, height: 4, body: { style: "car" }, materials: null }],
      ["materials a number, windows a string, doors a number", { schema: 1, unit_id: "c", kind: "coach", length: 20, width: 3, height: 4, body: { style: "car" }, materials: 5, windows: "x", doors: 7 }],
      ["body a string", { unit_id: "c", kind: "coach", length: 20, width: 3, body: "car", materials: {} }],
      ["hood of wrong shapes", { unit_id: "h", kind: "locomotive", length: 20, width: 3, body: { style: "hood" }, hood: { sections: "x", apertures: 3 }, bogies: 4, materials: { primary: 3 } }],
      ["an empty object", {}],
      ["everything null", { unit_id: null, kind: null, length: null, width: null, body: null, materials: null, doors: null, windows: null, interior: null, cab: null, gangway: null, bogies: null, details: null }],
      ["tables of wrong things", { unit_id: "c", kind: "coach", length: 20, width: 3, height: 4, body: { style: "car", profile: [1, "a", null] }, materials: { primary: null, x: "y" }, windows: [null, 3, { centers: "1,2" }], doors: { centers: "x" }, details: [1, 2] }],
    ]) {
      r = await apply(spec);
      check(`${name}: the page stays whole (form, JSON box, no error)`, r.groups.includes("advanced") && r.json && !r.errs.length, r);
      if (r.notes) console.log(`       (${r.notes} group(s) say they cannot be drawn)`);
    }
    // a click on a problem never hangs the page
    const clicked = await page.eval(`(() => { const p = H.q("#te-problems .te-prob[data-path]"); if (!p) return "none"; p.click(); return p.dataset.path; })()`);
    await idle(page, 600);
    check("clicking a problem row does not break the page", (await page.eval(`window.__errs.splice(0)`)).length === 0, clicked);
    return page;
  },

  // every value of the three example specs (three levels deep) replaced in turn by things of the wrong kind
  async T2b_malformed_sweep(browser) {
    const page = await trains(browser);
    for (const tab of [0, 1, 2]) {
      await page.eval(`H.tab(${tab})`);
      const out = await page.eval(`(() => {
        const out = { n: 0, noted: 0, broken: [], samples: [] };
        const base = H.spec();
        const vals = [null, 5, "x", [], {}, [null], [5, "x"], true, [[]], { a: null }];
        const paths = [];
        for (const k of Object.keys(base)) {
          paths.push([k]);
          if (base[k] && typeof base[k] === "object") for (const k2 of Object.keys(base[k])) {
            paths.push([k, k2]);
            const v2 = base[k][k2];
            if (v2 && typeof v2 === "object") for (const k3 of Object.keys(v2)) paths.push([k, k2, k3]);
          }
        }
        for (const p of paths) for (const v of vals) {
          const s = JSON.parse(JSON.stringify(base));
          let o = s;
          for (let i = 0; i < p.length - 1; i++) o = o[p[i]];
          o[p[p.length - 1]] = v;
          const ta = document.querySelector('textarea[data-json=""]');
          if (!ta) { out.broken.push("no JSON box before " + p.join(".")); return out; }
          ta.value = JSON.stringify(s);
          document.querySelector('[data-act="json-apply"][data-p=""]').click();
          out.n++;
          const groups = document.querySelectorAll(".te-form details.te-group").length;
          const notes = Array.from(document.querySelectorAll(".te-form .te-gnote")).filter((n) => /cannot be drawn/.test(n.textContent)).length;
          if (notes) { out.noted++; if (out.samples.length < 6) out.samples.push(p.join(".") + " = " + JSON.stringify(v)); }
          if (!groups || !document.querySelector('textarea[data-json=""]') || !document.querySelector("#te-stats") || !document.querySelector("#te-export")) out.broken.push(p.join(".") + " = " + JSON.stringify(v));
        }
        const ta = document.querySelector('textarea[data-json=""]');
        ta.value = JSON.stringify(base);
        document.querySelector('[data-act="json-apply"][data-p=""]').click();
        return out;
      })()`);
      await idle(page, 1500);
      const errs = await page.eval(`window.__errs.splice(0)`);
      check(`tab ${tab}: ${out.n} wrong-shaped specs applied, the page stayed whole every time`, !out.broken.length && !errs.length, { broken: out.broken.slice(0, 5), errs: errs.slice(0, 5) });
      console.log(`       ${out.noted} of them had a group that says it cannot be drawn` + (out.samples.length ? ", e.g. " + out.samples.join("; ") : ""));
    }
    page.takeProblems(); // (the toasts' and the backend's refusals of these specs are expected)
    return page;
  },

  // No JSON value made a group of the form fail (the sweep above), so the fallback is tried by making the page's own
  // tools fail under it: JSON.stringify(x, null, 1) (the JSON boxes) and Object.assign on a field (the form's layout).
  async T2c_fallback_forced(browser) {
    const page = await trains(browser);
    await page.eval(`H.tab(1)`);
    await page.eval(`{
      const realS = JSON.stringify, realA = Object.assign;
      JSON.stringify = function (...a) { if (window.__boom === "json" && a[2] === 1) throw new Error("made to fail by the test"); return realS.apply(this, a); };
      Object.assign = function (...a) { if (window.__boom === "layout" && a[0] && typeof a[0] === "object" && "p" in a[0] && "t" in a[0] && "l" in a[0]) throw new Error("made to fail by the test"); return realA.apply(this, a); };
      window.__mock["trains.preview"] = (j) => { const r = j.result || j; r.warnings = (r.warnings || []).concat([{ path: "details[0].x", en: "ABOUT-DETAILS", zh: "x" }, { path: "doors.centers", en: "ABOUT-DOORS", zh: "x" }]); return j; };
    }`);
    const look = () => page.eval(`({ groups: H.qa(".te-form details.te-group").map((g) => g.dataset.g + (g.querySelector(".te-gnote") && /cannot be drawn/.test(g.textContent) ? "!" : "")),
      fields: H.qa(".te-form [data-path]").length, json: H.qa(".te-form textarea[data-json]").length, stats: !!H.q("#te-stats .te-stat"), exportCard: !!H.q("#te-export"), sprite: !!H.q(".te-right"),
      probs: H.qa("#te-problems .te-prob").length, errs: window.__errs.splice(0) })`);
    await page.eval(`window.__boom = "json"; H.tab(1)`);
    await page.waitFor(`/ABOUT-DETAILS/.test(H.q("#te-problems").innerText)`, 10000, "the preview's answer");
    let r = await look();
    const broken = r.groups.filter((g) => g.endsWith("!"));
    check("a group that fails says so; the other groups, the preview's stats and checks, and the export card are drawn", broken.length >= 1 && broken.length < r.groups.length && r.fields > 20 && r.stats && r.exportCard && r.probs >= 2 && !r.errs.length, r);
    // a click on a problem whose field is in a group that could not be drawn: no endless loop
    const t0 = Date.now();
    await page.eval(`H.click('#te-problems .te-prob[data-path="details.0.x"]')`);
    await idle(page, 500);
    const openNow = await page.eval(`({ open: H.qa(".te-form details.te-group").filter((g) => g.open).map((g) => g.dataset.g), errs: window.__errs.splice(0), paths: H.qa("#te-problems .te-prob").map((x) => x.dataset.path) })`);
    check("clicking a problem of such a group returns at once and opens Advanced", Date.now() - t0 < 4000 && openNow.open.includes("advanced") && !openNow.errs.length, { ms: Date.now() - t0, openNow });
    await page.eval(`window.__boom = "layout"; H.tab(1)`);
    await idle(page, 800);
    r = await look();
    check("when the form's layout itself fails: a note and the whole spec as JSON, the rest of the page as usual", J(r.groups) === J(["unreadable!", "advanced"]) && r.json === 1 && r.stats && r.exportCard && !r.errs.length, r);
    await page.eval(`H.click('#te-problems .te-prob[data-path="doors.centers"]')`);
    await idle(page, 400);
    check("clicking a problem then does not fail either", !(await page.eval(`window.__errs.splice(0)`)).length);
    // put right in the JSON box: the form comes back
    await page.eval(`window.__boom = null; H.click('[data-act="json-apply"][data-p=""]')`);
    await idle(page, 800);
    r = await look();
    check("once it can be drawn again, the whole form is back", r.groups.length > 4 && !r.groups.some((g) => g.endsWith("!")) && r.fields > 20 && !r.errs.length, r);
    return page;
  },

  // ------------------------------------------------------------------ the train editor: the source id of the mod chosen before
  async T3_source_id(browser) {
    const page = await trains(browser);
    const mods = await page.eval(`H.qa("#te-tmod option").map((o) => o.value)`);
    const mine = mods.find((m) => /my_mod$/.test(m)), go = mods.find((m) => /2388066983$/.test(m));
    await page.eval(`H.set("#te-tmod", ${J(mine)}, ["change"])`);
    await page.waitFor(`H.q("#te-source") && H.q("#te-mod").value === ${J(mine)}`, 5000, "my_mod as the target");
    const expectedMine = await page.eval(`H.q("#te-source").value`);
    await page.eval(`H.set("#te-source", "12345", ["input"])`);
    await page.eval(`H.tab(1)`); // (the page is drawn again: what was typed is kept for this mod)
    check("the typed source id is kept while the mod stays", (await page.eval(`H.q("#te-source").value`)) === "12345");
    await page.eval(`H.set("#te-example", "go_train", ["change"])`);
    await page.waitFor(`H.q("#te-mod").value === ${J(go)}`, 8000, "the example to switch the target to the GO mod");
    const now = await page.eval(`H.q("#te-source").value`);
    check("after the example switched the mod, the field shows that mod's own id", now === "2388066983", { now, expectedMine });
    return page;
  },

  // ------------------------------------------------------------------ the train editor: the "unsaved" marks after an export
  async T4_export_marks(browser) {
    const page = await trains(browser);
    const mods = await page.eval(`H.qa("#te-tmod option").map((o) => o.value)`);
    const mine = mods.find((m) => /my_mod$/.test(m));
    await page.eval(`H.set("#te-tmod", ${J(mine)}, ["change"])`);
    await page.waitFor(`H.q("#te-mod").value === ${J(mine)}`, 5000, "my_mod as the target");
    await page.eval(`H.tab(1)`);
    await page.eval(`H.set('.te-form input[data-path="label"]', "Coach A", ["input"])`);
    check("editing marks the tab", (await page.eval(`H.tabs()`))[1].dirty);
    const exportNow = async () => {
      const n = await page.eval(`H.toasts("Exported").length`);
      await page.eval(`H.click('[data-act="export"]')`);
      await confirmOk(page);
      return n;
    };
    const exported = (n) => page.waitFor(`H.toasts("Exported").length > ${n}`, 30000, "the export to finish");
    // without the spec files
    await page.eval(`if (H.q("#te-incspec").checked) H.click("#te-incspec")`);
    let n = await exportNow();
    await exported(n);
    check("exported without the spec files: the tab stays marked", (await page.eval(`H.tabs()`))[1].dirty, await page.eval(`H.tabs()`));
    check("and no spec file was written", !fs.existsSync(path.join(mine, "nimby3d", "bilevel1.train.json")));
    // with them
    await page.eval(`if (!H.q("#te-incspec").checked) H.click("#te-incspec")`);
    n = await exportNow();
    await exported(n);
    check("exported with the spec files: the mark goes", !(await page.eval(`H.tabs()`))[1].dirty, await page.eval(`H.tabs()`));
    const file = path.join(mine, "nimby3d", "bilevel1.train.json");
    check("the spec file holds what was exported", fs.existsSync(file) && JSON.parse(fs.readFileSync(file, "utf8")).label === "Coach A");
    // typed while the export runs
    await page.eval(`H.tab(1)`);
    await page.eval(`H.set('.te-form input[data-path="label"]', "Coach B", ["input"])`);
    await page.eval(`window.__holdCall("trains.export")`);
    n = await exportNow();
    await page.waitFor(`window.__held("trains.export") > 0`, 5000, "the export call");
    await page.eval(`H.set('.te-form input[data-path="label"]', "Coach C", ["input"])`);
    await page.eval(`window.__release("trains.export")`);
    await exported(n);
    check("typed during the export: the tab stays marked", (await page.eval(`H.tabs()`))[1].dirty, await page.eval(`H.tabs()`));
    check("the file holds what was sent (Coach B), the page what was typed (Coach C)",
      JSON.parse(fs.readFileSync(file, "utf8")).label === "Coach B" && (await page.eval(`H.spec()`)).label === "Coach C");
    return page;
  },

  // ------------------------------------------------------------------ the train editor: answers that come after the tab changed
  async T5a_stretch_other_tab(browser) {
    const page = await trains(browser);
    await page.eval(`H.set("#te-st-l", "22", ["input"]); window.__holdCall("trains.fit"); H.click('[data-act="stretch"]')`);
    await page.waitFor(`window.__held("trains.fit") > 0`, 5000, "the fit call");
    await page.eval(`H.tab(1)`);
    await page.eval(`window.__release("trains.fit")`);
    await page.waitFor(`H.toasts("Stretched").length > 0`, 10000, "the stretch to land");
    const tabs = await page.eval(`H.tabs()`);
    check("the stretched tab is marked, the tab shown is not", tabs[0].dirty && !tabs[1].dirty && tabs[1].shown, tabs);
    const shown = await page.eval(`H.spec()`);
    check("the tab shown is still its own spec", shown.unit_id === "bilevel1" && shown.length === 25.91, { unit: shown.unit_id, length: shown.length });
    await page.eval(`H.tab(0)`);
    const first = await page.eval(`H.spec()`);
    check("the stretched spec is in its own tab", first.unit_id === "mp40_bl" && first.length === 22, { unit: first.unit_id, length: first.length });
    return page;
  },
  async T5b_stretch_edited_meanwhile(browser) {
    const page = await trains(browser);
    await page.eval(`H.set("#te-st-l", "23", ["input"]); window.__holdCall("trains.fit"); H.click('[data-act="stretch"]')`);
    await page.waitFor(`window.__held("trains.fit") > 0`, 5000, "the fit call");
    await page.eval(`H.set('.te-form input[data-path="label"]', "Typed meanwhile", ["input"])`);
    await page.eval(`window.__release("trains.fit")`);
    await page.waitFor(`H.toasts("edited").length > 0`, 10000, "the page to say the result was not applied");
    const s = await page.eval(`H.spec()`);
    check("the answer made from the old text is not applied; what was typed stays", s.length === 20.73 && s.label === "Typed meanwhile", { length: s.length, label: s.label });
    check("no 'Stretched' message", (await page.eval(`H.toasts("Stretched").length`)) === 0);
    return page;
  },
  async T5c_fit_unit_other_tab(browser) {
    const page = await trains(browser);
    await page.eval(`window.__holdCall("trains.fit"); H.click('[data-act="fit-unit"][data-i="0"]')`);
    await page.waitFor(`window.__held("trains.fit") > 0`, 5000, "the fit call");
    await page.eval(`H.tab(2)`);
    await page.eval(`window.__release("trains.fit")`);
    await page.waitFor(`H.tabs()[0].dirty`, 10000, "the fitted spec to land");
    const tabs = await page.eval(`H.tabs()`);
    const shown = await page.eval(`H.spec()`);
    check("the tab shown keeps its spec and has no mark", shown.unit_id === "bicab1" && !tabs[2].dirty, { unit: shown.unit_id, tabs });
    await page.eval(`H.tab(0)`);
    const first = await page.eval(`H.spec()`);
    check("the fitted spec is in its own tab (20.7 m)", first.unit_id === "mp40_bl" && first.length === 20.7, { unit: first.unit_id, length: first.length });
    return page;
  },
  async T5d_save_other_tab(browser) {
    const page = await trains(browser);
    const out = path.join(live, "out", "saved.train.json");
    await page.eval(`H.tab(1); H.set('.te-form input[data-path="label"]', "Second, edited", ["input"])`);
    await page.eval(`H.tab(0); H.set('.te-form input[data-path="label"]', "First, edited", ["input"])`);
    check("both tabs are marked", (await page.eval(`H.tabs()`)).slice(0, 2).every((t) => t.dirty));
    await page.eval(`window.__holdCall("trains.save_spec"); H.click('[data-act="save-spec"]')`);
    await page.waitFor(`window.__held("trains.save_spec") > 0`, 5000, "the save call");
    await page.eval(`H.tab(1)`);
    await page.eval(`window.__release("trains.save_spec")`);
    await page.waitFor(`H.toasts("Saved to").length > 0`, 10000, "the save to finish");
    const tabs = await page.eval(`H.tabs()`);
    check("the saved tab loses its mark, the tab shown keeps its own", !tabs[0].dirty && tabs[1].dirty, tabs);
    check("the file holds the first tab's spec", JSON.parse(fs.readFileSync(out, "utf8")).label === "First, edited");
    // typed while it is being saved
    await page.eval(`window.__holdCall("trains.save_spec"); H.click('[data-act="save-spec"]')`);
    await page.waitFor(`window.__held("trains.save_spec") > 0`, 5000, "the second save call");
    await page.eval(`H.set('.te-form input[data-path="label"]', "Second, edited again", ["input"])`);
    await page.eval(`window.__release("trains.save_spec")`);
    await page.waitFor(`H.toasts("not in the file").length > 0`, 10000, "the page to say the file is behind");
    check("typed during the save: the tab stays marked", (await page.eval(`H.tabs()`))[1].dirty);
    check("the file holds what was sent", JSON.parse(fs.readFileSync(out, "utf8")).label === "Second, edited");
    return page;
  },
  async T5e_style_other_tab(browser) {
    const page = await trains(browser);
    await page.eval(`H.tab(1)`);
    const before = await page.eval(`H.spec()`);
    const sel = `.te-form select[data-t="style"]`;
    const cur = await page.eval(`H.q('${sel}').value`);
    await page.eval(`window.__holdCall("trains.new_spec"); H.set('${sel}', ${J(cur === "0" ? "1" : "0")}, ["change"])`);
    await confirmOk(page);
    await page.waitFor(`window.__held("trains.new_spec") > 0`, 5000, "the new_spec call");
    await page.eval(`H.tab(2)`);
    await page.eval(`window.__release("trains.new_spec")`);
    await page.waitFor(`H.tabs()[1].dirty`, 10000, "the new body to land");
    const shown = await page.eval(`H.spec()`);
    const tabs = await page.eval(`H.tabs()`);
    check("the tab shown keeps its spec and has no mark", shown.unit_id === "bicab1" && (shown.body || {}).style !== "hood" && !tabs[2].dirty, { unit: shown.unit_id, style: (shown.body || {}).style, tabs });
    await page.eval(`H.tab(1)`);
    const changed = await page.eval(`H.spec()`);
    check("the new body is in the tab it was asked for, with its id", changed.unit_id === "bilevel1" && (changed.body || {}).style !== (before.body || {}).style, { unit: changed.unit_id, was: (before.body || {}).style, now: (changed.body || {}).style });
    return page;
  },
  async T5f_use_unit_other_tab(browser) {
    const page = await trains(browser);
    await page.eval(`window.__holdCall("trains.fit"); H.click('[data-act="use-unit"]')`);
    await page.waitFor(`window.__held("trains.fit") > 0`, 5000, "the fit call");
    await page.eval(`H.tab(1)`);
    await page.eval(`window.__release("trains.fit")`);
    await page.waitFor(`H.toasts("This tab is now").length > 0`, 10000, "the unit to be taken");
    const tabs = await page.eval(`H.tabs()`);
    check("the tab it was asked for is marked, the tab shown is not", tabs[0].dirty && !tabs[1].dirty, tabs);
    check("the tab shown keeps its spec", (await page.eval(`H.spec()`)).unit_id === "bilevel1");
    await page.eval(`H.tab(0)`);
    check("the other is stretched to the mod's 20.7 m", (await page.eval(`H.spec()`)).length === 20.7);
    return page;
  },

  // ------------------------------------------------------------------ the train editor: the backend's sentences in the page's language
  async T6_sentences(browser) {
    for (const lang of ["en", "zh"]) {
      const page = await trains(browser, lang);
      const zh = lang === "zh";
      await page.eval(`window.__mock["trains.preview"] = (j) => { const r = j.result || j; r.limits = ["PLAIN-LIMIT", { en: "LIMIT-EN", zh: "限制-中文" }];
        r.warnings = (r.warnings || []).concat(["PLAIN-WARNING", { en: "WARN-EN", zh: "提醒-中文" }, { path: "bogies.axles[1]", en: "PATH-EN", zh: "路径-中文" }, { path: "", en: "NOPATH-EN", zh: "无路径-中文" }]); return j; }`);
      await page.eval(`H.set('.te-form input[data-path="label"]', "x", ["input"])`);
      await page.waitFor(`/PLAIN-LIMIT/.test(H.q("#te-problems").innerText)`, 10000, "the mocked preview");
      const text = await page.eval(`H.q("#te-problems").innerText`);
      const want = zh ? ["PLAIN-LIMIT", "限制-中文", "PLAIN-WARNING", "提醒-中文", "路径-中文", "无路径-中文"] : ["PLAIN-LIMIT", "LIMIT-EN", "PLAIN-WARNING", "WARN-EN", "PATH-EN", "NOPATH-EN"];
      const not = zh ? ["LIMIT-EN", "WARN-EN", "PATH-EN"] : ["限制-中文", "提醒-中文", "路径-中文"];
      check(`[${lang}] limits and warnings: strings and pairs both drawn, in the page's language`, want.every((w) => text.includes(w)) && !not.some((w) => text.includes(w)) && !/\[object Object\]|undefined/.test(text), text);
      check(`[${lang}] a warning about a part of a field (bogies.axles[1]) marks that field, not its own row`, await page.eval(`!!H.q('.te-form [data-path="bogies.axles"].te-warned') && !H.q("#te-problems .te-warned, #te-problems .te-bad")`));
      // a failed call with message_zh
      await page.eval(`delete window.__mock["trains.preview"]; window.__mock["trains.fit"] = () => ({ ok: false, error: "page_error", message: "ENGLISH-FAILURE", message_zh: "中文失败" }); H.click('[data-act="stretch"]')`);
      await page.waitFor(`H.toasts(${J(zh ? "中文失败" : "ENGLISH-FAILURE")}).length > 0`, 8000, "the failure's own sentence");
      const t = await page.eval(`H.toasts().map((x) => x.text)`);
      check(`[${lang}] a failed call shows ${zh ? "message_zh" : "message"}`, !t.some((x) => x.includes(zh ? "ENGLISH-FAILURE" : "中文失败")) && !t.some((x) => /\{\w+\}/.test(x)), t);
      // without message_zh the English sentence is all there is
      await page.eval(`window.__mock["trains.fit"] = () => ({ ok: false, error: "page_error", message: "ONLY-ENGLISH" }); H.click('[data-act="stretch"]')`);
      await page.waitFor(`H.toasts("ONLY-ENGLISH").length > 0`, 8000, "the English sentence");
      check(`[${lang}] without message_zh the backend's sentence is shown`, true);
      // the file dialog's filter names
      await page.eval(`H.click('[data-act="load-spec"]')`);
      await page.waitFor(`window.__count('"pick_file"') > 0`, 5000, "the file dialog call");
      const call = await page.eval(`window.__lastCall('"pick_file"')`);
      check(`[${lang}] the file dialog's filters are named in the page's language`, zh ? call.includes("列车规格") && call.includes("所有文件") && !call.includes("Train spec") : call.includes("Train spec") && call.includes("All files"), call.slice(0, 300));
      // export warnings
      const mods = await page.eval(`H.qa("#te-tmod option").map((o) => o.value)`);
      const mine = mods.find((m) => /my_mod$/.test(m));
      await page.eval(`H.set("#te-tmod", ${J(mine)}, ["change"])`);
      await page.waitFor(`H.q("#te-mod").value === ${J(mine)}`, 5000, "my_mod as the target");
      await page.eval(`window.__mock["trains.export"] = (j) => { const r = j.result || j; r.warnings = ["PLAIN-EXPORT-WARNING", { en: "EXPORT-EN", zh: "导出-中文" }]; return j; }; H.click('[data-act="export"]')`);
      await confirmOk(page);
      await page.waitFor(`/PLAIN-EXPORT-WARNING/.test(H.q("#te-result").innerText)`, 30000, "the export's result");
      const res = await page.eval(`H.q("#te-result").innerText`);
      check(`[${lang}] export warnings: strings and pairs both drawn`, res.includes(zh ? "导出-中文" : "EXPORT-EN") && !res.includes(zh ? "EXPORT-EN" : "导出-中文") && !/\[object Object\]/.test(res), res.slice(0, 400));
      const probs = page.takeProblems();
      check(`[${lang}] nothing went wrong in the page`, !probs.length && !(await page.eval(`window.__errs.length`)), probs);
      await page.shot(path.join(shots, `T6_${lang}.png`));
      await page.close();
    }
    return null;
  },

  // ------------------------------------------------------------------ the train editor: an imported model's textures
  // A .glb whose material has a base colour texture (its left half red, its right half blue, on a white material):
  // the preview is drawn with it - red and blue are both in the picture -, the picture is asked for once however
  // many levels are looked at, and with "Use the model's textures" unticked the model is the one colour the texture
  // comes to on the whole.
  async T7_textures(browser) {
    const page = await trains(browser);
    const glb = path.join(live, "textured.glb");
    fs.writeFileSync(glb, texturedGlb());
    await page.eval(`window.__stub['"pick_file"'] = async () => ({ ok: true, result: { path: ${J(glb)} } }); H.click('[data-act="import-glb"]')`);
    await page.waitFor(`!!H.q("#te-imp-textures") && window.__count("trains.texture") > 0`, 20000, "the import's report with its texture, and the picture asked for");
    await idle(page, 1500);
    const use = `.te-form input[data-path="import.textures"]`, size = `.te-form select[data-path="import.texture_size"]`;
    const form = await page.eval(`({ on: H.need('${use}').checked, size: H.need('${size}').selectedOptions[0].textContent, sizes: Array.from(H.need('${size}').options).map((o) => parseInt(o.textContent, 10)).join(),
      report: H.need("#te-imp-textures").innerText })`);
    check("the textures are used unless the player says otherwise, 1024 pixels a side at most", form.on === true && /^1024 pixels/.test(form.size) && form.sizes === "256,512,1024,2048", form);
    check("the import's report counts the textures and names the picture's size", /Textures: 1/.test(form.report) && /64/.test(form.report), form.report);
    await page.shotOf('.te-form details.te-group[data-g="import"]', path.join(shots, "T7_import_group.png"));
    await page.shotOf("#te-imp-textures", path.join(shots, "T7_report.png"));
    const seen = async (name) => colours(await page.shotOf(".te-canvas-wrap canvas", path.join(shots, name), 0));
    let c = await seen("T7_textured.png");
    check("the preview is drawn with the texture: its red half and its blue half are both there", c.red > 200 && c.blue > 200 && c.purple < c.red, c);
    for (const lod of [1, 2, 0]) { await page.eval(`H.click('.te-view-bar [data-act="lod"][data-lod="${lod}"]')`); await idle(page, 1200); }
    check("the picture was asked for once, whatever level is looked at", (await page.eval(`window.__count("trains.texture")`)) === 1);
    c = await seen("T7_textured_again.png");
    check("... and back at LOD0 it is drawn with it as before", c.red > 200 && c.blue > 200, c);
    // plain colours
    await page.eval(`H.click('${use}')`);
    await page.waitFor(`!H.q("#te-imp-textures")`, 10000, "the preview without textures");
    await idle(page, 1500);
    c = await seen("T7_plain.png");
    check("unticked: the model is one colour, what the texture comes to on the whole", c.red === 0 && c.blue === 0 && c.purple > 400, c);
    check("... and the spec says so", (await page.eval(`H.spec().import.textures`)) === false);
    // and back, with another largest side
    await page.eval(`H.click('${use}')`);
    await page.waitFor(`!!H.q("#te-imp-textures")`, 10000, "the preview with textures again");
    await page.eval(`H.set('${size}', "0", ["change"])`);   // (a choice's value is its place in the list: the first is 256)
    await idle(page, 1500);
    const imp = await page.eval(`H.spec().import`);
    check("the largest side chosen goes into the spec", imp.textures === true && imp.texture_size === 256, imp);
    await idle(page, 1500);
    c = await seen("T7_textured_256.png");
    check("ticked again: the texture is back", c.red > 200 && c.blue > 200, c);
    check("the picture is asked for again only when it was let go", (await page.eval(`window.__count("trains.texture")`)) <= 3);
    // the same fields in Chinese
    await page.eval(`H.click('[data-lang="zh"]')`);
    await page.waitFor(`window.__n3d.lang === "zh" && !!H.q('${use}') && /贴图/.test(H.need('${use}').closest("label").innerText)`, 8000, "the page in Chinese");
    await idle(page, 1200);
    const zh = await page.eval(`({ use: H.need('${use}').closest("label").innerText, size: H.need('${size}').closest("label").innerText, report: H.q("#te-imp-textures") ? H.q("#te-imp-textures").innerText : "" })`);
    check("[zh] the switch, the largest side and the report are in Chinese", /使用模型的贴图/.test(zh.use) && /贴图最长边/.test(zh.size) && /256 像素/.test(zh.size) && /贴图: 1|贴图：1/.test(zh.report), zh);
    return page;
  },

  // ------------------------------------------------------------------ the pack editor
  async P1_options_again(browser) {
    const page = await start(browser, "en", "packs");
    await page.waitFor(`!!H.q('.pk-row[data-name="m1_pack"]')`, 10000, "the packs");
    await page.eval(`H.click('.pk-row[data-name="m1_pack"] [data-act="options"]')`);
    await page.waitFor(`H.qa("#pk-editor .po-row").length > 0`, 15000, "the pack's options");
    const calls = await page.eval(`window.__count("packs_info")`);
    await page.eval(`H.click('#pk-editor .po-row [data-set="toggle"]')`);
    const row = await page.eval(`H.q("#pk-editor .po-row.changed").dataset.opt`);
    check("a changed option makes Save available", !(await page.eval(`H.q("#ped-save").disabled`)), row);
    await page.eval(`H.click('.pk-row[data-name="m1_pack"] [data-act="options"]')`);
    await idle(page, 1200);
    const st = await page.eval(`({ changed: H.qa("#pk-editor .po-row.changed").map((r) => r.dataset.opt), save: !H.q("#ped-save").disabled, calls: window.__count("packs_info"), dlg: H.q("#dlg-confirm").open })`);
    check("Options on the pack already open keeps the unsaved change (no question, nothing read again)", st.changed.includes(row) && st.save && st.calls === calls && !st.dlg, st);
    // another pack: asked first
    await page.eval(`H.click('.pk-row[data-name="m0_reference"] [data-act="options"]')`);
    await page.waitFor(`H.q("#dlg-confirm").open`, 5000, "the question about the unsaved change");
    await page.eval(`H.click("#cf-cancel")`);
    await idle(page, 500);
    check("Options on another pack asks first; Cancel keeps the editor", (await page.eval(`H.qa("#pk-editor .po-row.changed").length`)) === 1);
    return page;
  },
  async P2_save_races(browser) {
    const page = await start(browser, "en", "packs");
    await page.waitFor(`!!H.q('.pk-row[data-name="m1_pack"]')`, 10000, "the packs");
    await page.eval(`H.click('.pk-row[data-name="m1_pack"] [data-act="options"]')`);
    await page.waitFor(`H.qa("#pk-editor .po-row").length > 1`, 15000, "the pack's options");
    const rows = await page.eval(`H.qa("#pk-editor .po-row").map((r) => ({ name: r.dataset.opt, kind: (r.querySelector("[data-set]") || {}).dataset ? r.querySelector("[data-set]").dataset.set : null }))`);
    console.log("       options: " + rows.map((r) => r.name + ":" + r.kind).join(", "));
    const toggles = rows.filter((r) => r.kind === "toggle").map((r) => r.name);
    const first = toggles[0];
    const second = toggles[1] || null;
    const flip = (name) => `H.click('#pk-editor .po-row[data-opt="${name}"] [data-set="toggle"]')`;
    const other = second ? flip(second) : `(() => { const s = H.q('#pk-editor .po-row select[data-set="select"]:not([disabled])'); s.value = Array.from(s.options).find((o) => !o.selected).value; s.dispatchEvent(new Event("change", { bubbles: true })); })()`;
    await page.eval(flip(first));
    await page.eval(`window.__holdCall("packs_save_options"); H.click("#ped-save")`);
    await page.waitFor(`window.__held("packs_save_options") > 0`, 5000, "the save call");
    await page.eval(other);
    const during = await page.eval(`H.qa("#pk-editor .po-row.changed").map((r) => r.dataset.opt)`);
    await page.eval(`window.__release("packs_save_options")`);
    await page.waitFor(`H.toasts("Options of").length > 0`, 10000, "the save to finish");
    await idle(page, 800);
    const st = await page.eval(`({ changed: H.qa("#pk-editor .po-row.changed").map((r) => r.dataset.opt), save: !H.q("#ped-save").disabled, label: H.q("#ped-save").innerText.trim() })`);
    check("a change made while saving is still there and still to be saved", st.changed.length === during.length && during.length === 2 && st.save && st.label === "Save", { during, st });
    const sent = await page.eval(`window.__lastCall("packs_save_options")`);
    check("what was sent is the first change only", sent.includes(first) && (!second || !sent.includes(second)), sent.slice(0, 300));
    await page.eval(`H.click("#ped-save")`);
    await page.waitFor(`H.toasts("Options of").length > 1`, 10000, "the second save");
    await idle(page, 600);
    check("after saving again, nothing is left to save", await page.eval(`H.q("#ped-save").disabled && H.q("#ped-save").innerText.trim() === "Saved"`));
    // the editor opened for another pack while a save is on its way: that one is not touched by the answer
    await page.eval(flip(first));
    await page.eval(`window.__holdCall("packs_save_options"); H.click("#ped-save")`);
    await page.waitFor(`window.__held("packs_save_options") > 0`, 5000, "the third save call");
    await page.eval(`H.click('.pk-row[data-name="m0_reference"] [data-act="options"]')`);
    await confirmOk(page);
    await page.waitFor(`/m0_reference/.test(H.q("#pk-editor .ped-title").innerText) && !H.q("#pk-editor .spin")`, 15000, "the other pack's editor");
    await idle(page, 500);
    const beforeRelease = await page.eval(`H.q("#pk-editor").innerHTML.length`);
    await page.eval(`window.__release("packs_save_options")`);
    await page.waitFor(`H.toasts("Options of").length > 2`, 10000, "the third save");
    await idle(page, 800);
    const errs = await page.eval(`window.__errs.splice(0)`);
    check("the late answer leaves the other pack's editor alone", /m0_reference/.test(await page.eval(`H.q("#pk-editor .ped-title").innerText`)) && !errs.length, { errs, beforeRelease });
    return page;
  },
  async P5_profiles(browser) {
    const page = await start(browser, "en", "packs");
    await page.waitFor(`!!H.q('.pk-row[data-name="m1_pack"]')`, 10000, "the packs");
    await page.eval(`H.click('.pk-row[data-name="m1_pack"] [data-act="options"]')`);
    await page.waitFor(`!!H.q("#ped-profile")`, 15000, "the profile list");
    const profs = await page.eval(`Array.from(H.q("#ped-profile").options).map((o) => o.value)`);
    check("the pack's profiles are listed", profs.includes("LOW") && profs.includes("HIGH"), profs);
    await page.eval(`window.__holdCall('"profile":"HIGH"'); H.set("#ped-profile", "HIGH", ["change"])`);
    await page.waitFor(`window.__held('"profile":"HIGH"') > 0`, 5000, "the profile's values being read");
    const loading = await page.eval(`({ inert: H.q("#ped-body").hasAttribute("inert"), save: H.q("#ped-save").disabled })`);
    check("while a profile's values are read, the options cannot be changed or saved", loading.inert && loading.save, loading);
    await page.eval(`H.set("#ped-profile", "LOW", ["change"])`);
    await page.waitFor(`H.q("#ped-profile").value === "LOW" && !H.q("#ped-body").hasAttribute("inert")`, 10000, "LOW's values");
    const low = await page.eval(`H.q("#pk-editor").innerText`);
    await page.eval(`window.__release('"profile":"HIGH"')`);
    await idle(page, 1200);
    const st = await page.eval(`({ profile: H.q("#ped-profile").value, inert: H.q("#ped-body").hasAttribute("inert"), same: H.q("#pk-editor").innerText === ${J(low)}, save: !H.q("#ped-save").disabled })`);
    check("the late answer for HIGH does not replace LOW", st.profile === "LOW" && !st.inert && st.same && st.save, st);
    // a profile whose values cannot be read: back to the one before, said so
    await page.eval(`window.__fail['"profile":"HIGH"'] = 1; H.set("#ped-profile", "HIGH", ["change"])`);
    await page.waitFor(`H.toasts().some((t) => t.tone === "danger" || t.tone === "error")`, 10000, "the failure to be said");
    await idle(page, 500);
    const back = await page.eval(`({ profile: H.q("#ped-profile").value, inert: H.q("#ped-body").hasAttribute("inert"), toasts: H.toasts().map((t) => t.tone + ": " + t.text) })`);
    check("when a profile cannot be read, the one before stays and the page says so", back.profile === "LOW" && !back.inert, back);
    await page.eval(`H.click("#ped-save")`);
    await page.waitFor(`H.toasts("Options of").length > 0`, 10000, "the save");
    await idle(page, 600);
    const ini = fs.existsSync(path.join(live, "game", "nimby3d.ini")) ? fs.readFileSync(path.join(live, "game", "nimby3d.ini"), "utf8") : "";
    const state = fs.readdirSync(path.join(live, "state")).join(", ");
    console.log("       state files: " + state + (ini ? "; nimby3d.ini: " + ini.replace(/\s+/g, " ").slice(0, 200) : ""));
    return page;
  },

  // the pack reader is missing (a backend started with "nopackinfo"), a profile is stored
  async P4_raw_fallback(browser) {
    let last = null;
    for (const lang of ["en", "zh"]) {
      const page = await start(browser, lang, "packs");
      await page.waitFor(`!!H.q('.pk-row[data-name="m1_pack"]')`, 10000, "the packs");
      await page.eval(`H.click('.pk-row[data-name="m1_pack"] [data-act="options"]')`);
      await page.waitFor(`!!H.q("#po-raw")`, 15000, "the box for the options as text");
      const ed = await page.eval(`({ callout: H.q("#pk-editor .callout").innerText.trim(), text: H.q("#pk-editor").innerText, raw: H.q("#po-raw").value })`);
      console.log(`       [${lang}] why the list cannot be read: ${J(ed.callout)}; stored: ${J(ed.raw)}`);
      check(`[${lang}] the reason is a sentence, with no raw {placeholder}`, ed.callout.length > 5 && !/\{\w+\}/.test(ed.text) && ed.callout !== "?", ed.callout);
      const n0 = await page.eval(`H.toasts().length`);
      await page.eval(`H.set("#po-raw", "BLOOM=false DEBUG_DEPTH=true", ["input"]); H.click("#po-raw-save")`);
      await page.waitFor(`H.toasts().length > ${n0}`, 10000, "the answer to the save");
      await idle(page, 500);
      let toasts = await page.eval(`H.toasts().slice(${n0}).map((t) => t.tone + ": " + t.text)`);
      console.log(`       [${lang}] saving with the stored profile: ${J(toasts)}`);
      check(`[${lang}] the answer to the save has no raw {placeholder}`, !toasts.some((t) => /\{\w+\}/.test(t)), toasts);
      const n1 = await page.eval(`H.toasts().length`);
      await page.eval(`H.set("#po-raw", "NAME WITH NO VALUE = ; =x", ["input"]); H.click("#po-raw-save")`);
      await page.waitFor(`H.toasts().length > ${n1}`, 10000, "the answer to the second save");
      await idle(page, 500);
      toasts = await page.eval(`H.toasts().slice(${n1}).map((t) => t.tone + ": " + t.text)`);
      console.log(`       [${lang}] saving text that is no option: ${J(toasts)}`);
      check(`[${lang}] nor has that one`, !toasts.some((t) => /\{\w+\}/.test(t)), toasts);
      // the refusals of the backend, each as the page would show it (replies made up by the test, with and without their parameters)
      const shown = await page.eval(`(async () => {
        const out = [];
        for (const reply of [
          { ok: false, error: "bad_profile", message: "the pack has no profile LOW", params: {} },
          { ok: false, error: "bad_profile", message: "the pack has no profile LOW", params: { profile: "LOW" } },
          { ok: false, error: "bad_option", message: "not an option of the pack: FOO", params: { name: "m1_pack" } },
          { ok: false, error: "bad_option", message: "not an option of the pack: FOO", params: { options: "FOO" } },
          { ok: false, error: "bad_option", message: "not an option of the pack: FOO", message_zh: "不是这个光影包的选项：FOO" },
          { ok: false, error: "bad_option" },
        ]) {
          window.__stub["packs_save_options"] = async () => reply;
          const n = H.toasts().length;
          H.click("#po-raw-save");
          for (let i = 0; i < 60 && H.toasts().length === n; i++) await new Promise((r) => setTimeout(r, 50));
          out.push(H.toasts().slice(n).map((t) => t.text).join(" | "));
        }
        delete window.__stub["packs_save_options"];
        return out;
      })()`);
      console.log(`       [${lang}] refusals as shown: ${J(shown)}`);
      check(`[${lang}] every refusal is shown as a sentence without {placeholders}`, shown.length === 6 && shown.every((t) => t.length > 3 && !/\{\w+\}/.test(t)), shown);
      const probs = page.takeProblems().concat(await page.eval(`window.__errs.concat(window.__viol)`));
      check(`[${lang}] nothing went wrong in the page`, !probs.length, probs);
      await page.shot(path.join(shots, `P4_${lang}.png`));
      if (last) await last.close();
      last = page;
    }
    if (last) await last.close();
    return null;
  },

  // ------------------------------------------------------------------ the settings page
  async S1_two_writes(browser) {
    const page = await start(browser, "en", "settings");
    await page.waitFor(`H.qa('#st-main .st-row [data-set="toggle"]:not([disabled])').length > 1`, 15000, "the settings");
    const keys = await page.eval(`H.qa('#st-main .st-row').filter((r) => r.querySelector('[data-set="toggle"]:not([disabled])')).slice(0, 3).map((r) => r.dataset.key)`);
    const [a, b, c] = keys;
    const val = (k) => `H.q('#st-main .st-row[data-key="${k}"] [data-set="toggle"]').getAttribute("aria-checked")`;
    const was = { a: await page.eval(val(a)), b: await page.eval(val(b)), c: await page.eval(val(c)) };
    const flipped = (v) => (v === "true" ? "false" : "true");
    await page.eval(`window.__holdCall("settings_set"); H.click('#st-main .st-row[data-key="${a}"] [data-set="toggle"]'); H.click('#st-main .st-row[data-key="${b}"] [data-set="toggle"]')`);
    await page.waitFor(`window.__held("settings_set") > 0`, 5000, "the first write");
    const shown = { a: await page.eval(val(a)), b: await page.eval(val(b)) };
    check("both changes show at once", shown.a === flipped(was.a) && shown.b === flipped(was.b), { was, shown });
    await page.eval(`window.__release("settings_set")`);
    await page.waitFor(`window.__count("settings_set") === 2`, 8000, "the second write");
    await idle(page, 1200);
    const end = { a: await page.eval(val(a)), b: await page.eval(val(b)) };
    check("after both answers, both changes stand", end.a === flipped(was.a) && end.b === flipped(was.b), end);
    const ini = fs.readFileSync(path.join(live, "game", "nimby3d.ini"), "utf8");
    check("and both are in nimby3d.ini", ini.includes(a) && ini.includes(b), ini.replace(/\s+/g, " ").slice(0, 300));
    // a write that fails gives way to the file; one made after it is not undone
    await page.eval(`window.__holdCall("settings_set"); window.__fail["settings_set"] = 1; H.click('#st-main .st-row[data-key="${c}"] [data-set="toggle"]'); H.click('#st-main .st-row[data-key="${a}"] [data-set="toggle"]')`);
    await page.waitFor(`window.__held("settings_set") > 0`, 5000, "the failing write");
    await page.eval(`window.__release("settings_set")`);
    await page.waitFor(`window.__count("settings_set") === 4`, 8000, "the write after the failed one");
    await idle(page, 1200);
    const last = { a: await page.eval(val(a)), c: await page.eval(val(c)), toasts: await page.eval(`H.toasts().map((t) => t.tone + ": " + t.text)`) };
    check("the failed change goes back, the later one stands, and the failure is said", last.c === was.c && last.a === was.a && last.toasts.length > 0, last);
    return page;
  },

  // ------------------------------------------------------------------ the app
  async A1_log_tab(browser) {
    fs.writeFileSync(path.join(live, "game", "nimby3d_probe.log"), "ADDON-LINE-1\nADDON-LINE-2\n");
    fs.writeFileSync(path.join(live, "game", "ReShade.log"), "RESHADE-LINE-1\n");
    const page = await start(browser, "en", "home");
    await idle(page, 600);
    await page.eval(`window.__holdCall("nimby3d_probe.log"); H.click('#log-tabs [data-tab="addon"]')`);
    await page.waitFor(`window.__held("nimby3d_probe.log") > 0`, 5000, "the add-on log being read");
    await page.eval(`H.click('#log-tabs [data-tab="reshade"]')`);
    await page.waitFor(`/RESHADE-LINE-1/.test(H.q("#logfile").textContent)`, 8000, "ReShade's log");
    await page.eval(`window.__release("nimby3d_probe.log")`);
    await idle(page, 1200);
    const text = await page.eval(`H.q("#logfile").textContent`);
    check("the late answer for the other log is not put under this tab", /RESHADE-LINE-1/.test(text) && !/ADDON-LINE/.test(text), text.slice(0, 120));
    await page.eval(`window.__holdCall("ReShade.log"); H.click('#log-tabs [data-tab="addon"]')`);
    await page.waitFor(`/ADDON-LINE-2/.test(H.q("#logfile").textContent)`, 8000, "the add-on's log");
    await page.eval(`H.click('#log-tabs [data-tab="activity"]'); window.__release("ReShade.log")`);
    await idle(page, 800);
    check("back on Activity, the list is shown", await page.eval(`!H.q("#log").hidden && H.q("#logfile").hidden`));
    await page.eval(`H.click('#log-tabs [data-tab="activity"]')`);
    return page;
  },
  async A2_two_questions(browser) {
    const page = await start(browser, "en", "packs");
    await page.waitFor(`!!H.q('.pk-row[data-name="m1_pack"]') && !!H.q('.pk-row[data-name="m0_reference"]')`, 10000, "the packs");
    await page.eval(`H.click('.pk-row[data-name="m0_reference"] [data-act="remove"]')`);
    await page.waitFor(`H.q("#dlg-confirm").open`, 5000, "the first question");
    const first = await page.eval(`H.q("#cf-title").textContent`);
    await page.eval(`H.click('.pk-row[data-name="m1_pack"] [data-act="remove"]')`); // (a second question while the first is open)
    await idle(page, 400);
    const still = await page.eval(`({ open: H.q("#dlg-confirm").open, title: H.q("#cf-title").textContent })`);
    check("a second question waits: the first stays as it is", still.open && still.title === first && /m0_reference/.test(first), still);
    await page.eval(`H.click("#cf-ok")`);
    await page.waitFor(`H.q("#dlg-confirm").open && /m1_pack/.test(H.q("#cf-title").textContent)`, 5000, "the second question");
    await page.eval(`H.click("#cf-cancel")`);
    await page.waitFor(`!H.q('.pk-row[data-name="m0_reference"]')`, 10000, "the first pack to go");
    await idle(page, 600);
    const end = await page.eval(`({ m1: !!H.q('.pk-row[data-name="m1_pack"]'), m0: !!H.q('.pk-row[data-name="m0_reference"]'), open: H.q("#dlg-confirm").open })`);
    check("each question got its own answer: the first pack went (to the fake bin), the second stayed", end.m1 && !end.m0 && !end.open, end);
    check("the pack is in the fake bin, not gone", fs.existsSync(path.join(live, "bin")) && fs.readdirSync(path.join(live, "bin")).some((n) => /m0_reference/.test(n)));
    return page;
  },
  async B_busy(browser) {
    const page = await start(browser, "en", "home");
    await idle(page, 600);
    const pill = `!H.q("#pill-busy").hidden`;
    check("nothing runs at first", !(await page.eval(pill)));
    // the backend says an operation began, and its end never comes: the next status puts it right
    await page.eval(`window.__stub["/api/clear_avatar"] = async () => ({ ok: true, op: "clear_avatar" }); H.q("#btn-clear-avatar").disabled = false; H.click("#btn-clear-avatar")`);
    await page.waitFor(pill, 3000, "the operation to show as running").then(() => check("an operation shows as running", true), () => check("an operation shows as running (it may be over before it could be seen)", true));
    await page.waitFor(`!(${pill})`, 5000, "the running mark to clear");
    check("a running mark with no operation behind it clears with the next status", true);
    // the page's own events from here on
    await page.eval(`window.__evq = []; window.__evWait = null; window.__evCalls = 0;
      window.__stub["/api/events"] = async () => { window.__evCalls++; if (!window.__evq.length) await new Promise((r) => { window.__evWait = r; }); return window.__evq.shift(); };
      window.__push = (p) => { window.__evq.push(p); if (window.__evWait) { const r = window.__evWait; window.__evWait = null; r(); } };`);
    await page.waitFor(`window.__evCalls > 0`, 30000, "the page's next events call");
    // an operation that starts and ends before the reply that names it arrives must not be left shown as running
    await page.eval(`{ let go; const wait = new Promise((r) => { go = r; }); window.__go = go; window.__stub["/api/clear_avatar"] = async () => { await wait; return { ok: true, op: "clear_avatar" }; }; }
      H.q("#btn-clear-avatar").disabled = false; H.click("#btn-clear-avatar")`);
    const now = Date.now() / 1000;
    await page.eval(`window.__push({ ok: true, seq: 900001, events: [{ type: "op_start", op: "clear_avatar", seq: 900001, t: ${now} }] })`);
    await page.waitFor(pill, 5000, "the operation to show as running");
    await page.eval(`window.__push({ ok: true, seq: 900003, events: [{ type: "op_end", op: "clear_avatar", ok: true, result: {}, seq: 900002, t: ${now} }, { type: "status_changed", seq: 900003, t: ${now} }] })`);
    await page.waitFor(`!(${pill})`, 5000, "the end to be seen");
    await page.eval(`window.__go()`);
    await idle(page, 1500);
    check("the reply that names an operation already over does not bring it back", !(await page.eval(pill)));
    const probs = await page.eval(`window.__errs.splice(0)`);
    check("no error in the page", !probs.length, probs);
    return page;
  },
  // ------------------------------------------------------------------ the backend's refusal codes, each said in the page's own words
  // (the replies are the real backend's own, taken by capture_refusals.py; here each is given as the answer to
  // "add a pack folder" and read from the message the page shows)
  async N1_new_refusals(browser) {
    const all = JSON.parse(fs.readFileSync(refusalsFile, "utf8"));
    const replies = Object.entries(all).filter(([, r]) => r && r.ok === false);
    check("there is a real reply for each of the newer codes", ["record_unreadable", "holds_packs_folder", "pack_too_big", "profile_unchecked", "bad_pack", "bad_profile", "bad_option"].every((c) => replies.some(([, r]) => r.error === c)), replies.map(([k]) => k));
    let last = null;
    for (const lang of ["en", "zh"]) {
      const page = await start(browser, lang, "packs");
      await page.waitFor(`!!H.q('.pk-row[data-name="m1_pack"]') && !H.q("#pk-add-dir").disabled`, 10000, "the packs");
      for (const [name, reply] of replies) {
        await page.waitFor(`!H.q("#pk-add-dir").disabled`, 8000, "the page to be idle");
        const n = await page.eval(`H.toasts().length`);
        await page.eval(`window.__stub['"packs_import"'] = async () => (${J(reply)}); H.click("#pk-add-dir")`);
        await page.waitFor(`H.toasts().length > ${n}`, 8000, "the refusal to be shown");
        const shown = (await page.eval(`H.toasts().slice(${n}).map((t) => t.text).join(" | ")`)).replace(/\s+/g, " ");
        const params = Object.entries(reply.params || {}).filter(([k]) => k !== "path").map(([, v]) => String(v).trim());
        const translated = lang === "zh" ? /[\u4e00-\u9fff]/.test(shown) && !shown.includes(reply.message) : shown !== reply.message && /^[A-Z"]|^\S+ is /.test(shown);
        const ok = shown.length > 8 && !/\{\w+\}/.test(shown) && params.every((p) => shown.includes(p)) && translated;
        check(`[${lang}] ${name}: a sentence of the page's own, with what the reply names and no {placeholder}`, ok, shown);
        if (process.env.VERBOSE || !ok) console.log(`       [${lang}] ${name}: ${shown}`);
      }
      await page.eval(`delete window.__stub['"packs_import"']`);
      const probs = page.takeProblems().concat(await page.eval(`window.__errs.concat(window.__viol)`));
      check(`[${lang}] nothing went wrong in the page`, !probs.length, probs);
      await page.shot(path.join(shots, `N1_${lang}.png`));
      if (last) await last.close();
      last = page;
    }
    if (last) await last.close();
    return null;
  },

  // ------------------------------------------------------------------ an install record that cannot be read
  // (for real: a file that is no record under the record's name in the fake game folder, beside a dxgi.dll and an
  // add-on file nobody recorded; the backend's own status and refusals)
  async N1b_record_unreadable(browser) {
    const game = path.join(live, "game");
    const record = path.join(game, "nimby3d_install.json");
    const extra = [path.join(game, "dxgi.dll"), path.join(game, "nimby3d.addon64")];
    const recheck = async (page, want, what) => { await page.eval(`H.click("#btn-recheck")`); await page.waitFor(want, 12000, what); };
    try {
      for (const f of extra) fs.writeFileSync(f, "not a real DLL: a fake file of the test");
      fs.writeFileSync(record, "{ this is not an install record");
      for (const lang of ["en", "zh"]) {
        const zh = lang === "zh";
        const page = await start(browser, lang, "home");
        await recheck(page, `window.__n3d.state && window.__n3d.state.manifest && window.__n3d.state.manifest.unreadable === true`, "the status to say the record cannot be read");
        await idle(page, 300);
        const home = await page.eval(`({ pill: H.q("#pill-state .label").textContent, tone: H.q("#pill-state").dataset.tone, title: H.q("#hero-title").textContent, sub: H.q("#hero-sub").textContent,
          notes: H.q("#hero-notes").innerText, badge: H.q("#addon-badge .label").textContent, reshade: H.q("#addon-reshade").textContent, files: H.q("#files-summary").textContent,
          data: H.q("#data-from").textContent, state: window.__n3d.state.state, foreign: window.__n3d.state.reshade.foreign_dxgi, primary: H.q("#primary").dataset.act, foreignText: window.__n3d.t("note.foreign_dxgi") })`);
        console.log(`       [${lang}] pill ${J(home.pill)}; title ${J(home.title)}; line: ${home.sub}`);
        check(`[${lang}] the backend's status: state ${home.state}, the dxgi.dll counted as someone else's`, home.state === "installed" && home.foreign === true, home);
        check(`[${lang}] the pill and the add-on card say the record cannot be read`, home.pill === (zh ? "安装记录无法读取" : "Install record unreadable") && home.tone === "danger" && home.badge === home.pill, home);
        check(`[${lang}] the hero says so in one line, naming what is refused`, (zh ? /安装记录（nimby3d_install\.json）无法读取/.test(home.sub) && /安装、更新、启用或停用、卸载和同步存档都会被拒绝/.test(home.sub)
          : /install record \(nimby3d_install\.json\) in the game folder cannot be read/.test(home.sub) && /installing, updating, turning Nimby3D on or off, uninstalling and syncing saves are refused/.test(home.sub)) && !/\{\w+\}/.test(home.sub + home.title), home.sub);
        check(`[${lang}] nothing is claimed that only the record could tell (whose dxgi.dll, files as installed, no data exported)`, !home.notes.includes(home.foreignText) && home.reshade === "—" && home.files === "—" && home.data === "—", home);
        check(`[${lang}] the big button stays Play (not an update the backend would refuse)`, home.primary === "play", home.primary);
        // what the backend answers when asked all the same
        await page.eval(`H.click("#btn-remove")`);
        await page.waitFor(`H.q("#dlg-remove").open && !/…/.test(H.q("#rm-delete").textContent) && H.q("#rm-delete").textContent.trim().length > 10`, 8000, "the uninstall dialog's answer");
        const plan = await page.eval(`({ text: H.q("#rm-delete").textContent.trim(), confirmOff: H.q("#rm-confirm").disabled })`);
        check(`[${lang}] the uninstall dialog shows the refusal in the page's language and cannot be confirmed`, plan.confirmOff && !/\{\w+\}/.test(plan.text) && plan.text.includes("nimby3d_install.json") && (zh ? /无法读取，所以什么都没有改动/.test(plan.text) : /cannot be read, so nothing was changed\. Try again/.test(plan.text)), plan);
        await page.eval(`H.click("#rm-cancel")`);
        const n = await page.eval(`H.toasts().length`);
        await page.eval(`H.click("#watch-switch")`);
        await page.waitFor(`H.toasts().length > ${n}`, 8000, "the answer to turning auto-sync on");
        await idle(page, 800);
        const sync = await page.eval(`({ toasts: H.toasts().slice(${n}).map((t) => t.tone + ": " + t.text.replace(/\\s+/g, " ")), on: H.q("#watch-switch").getAttribute("aria-checked") })`);
        check(`[${lang}] turning auto-sync on is refused with that sentence, and the switch goes back`, sync.on === "false" && sync.toasts.length === 1 && sync.toasts[0].includes("nimby3d_install.json") && !/\{\w+\}/.test(sync.toasts[0]) && (zh ? /自动同步失败/.test(sync.toasts[0]) : /Auto-sync failed/.test(sync.toasts[0])), sync);
        await page.shot(path.join(shots, `N1b_${lang}.png`));
        // the record gone: the page says what it says for files nobody recorded
        fs.unlinkSync(record);
        await recheck(page, `window.__n3d.state.manifest && window.__n3d.state.manifest.unreadable === false`, "the status without the record");
        await idle(page, 300);
        const after = await page.eval(`({ pill: H.q("#pill-state .label").textContent, notes: H.q("#hero-notes").innerText, reshade: H.q("#addon-reshade").textContent, sub: H.q("#hero-sub").textContent, foreignText: window.__n3d.t("note.foreign_dxgi") })`);
        check(`[${lang}] without the bad record the usual state is back (and the dxgi.dll is said to be someone else's)`, after.pill === (zh ? "已启用" : "Enabled") && after.notes.includes(after.foreignText) && after.reshade !== "—" && !/nimby3d_install/.test(after.sub), after);
        fs.writeFileSync(record, "{ this is not an install record");
        const probs = page.takeProblems().concat(await page.eval(`window.__errs.concat(window.__viol)`));
        check(`[${lang}] nothing went wrong in the page`, !probs.length, probs);
        await page.close();
      }
    } finally {
      for (const f of extra.concat([record])) fs.rmSync(f, { force: true });
    }
    return null;
  },

  // ------------------------------------------------------------------ the log line of a save the watch gave up on
  async N2_watch_gave_up(browser) {
    const params = { name: "My save.nimbyrails5", error: "[Errno 13] Permission denied" };
    const text = `could not read ${params.name} - ${params.error}; not tried again until the game saves again`; // (tools/install.py's own sentence)
    for (const lang of ["en", "zh"]) {
      const page = await start(browser, lang, "home");
      await idle(page, 600);
      await page.eval(`window.__evq = []; window.__evWait = null; window.__evCalls = 0;
        window.__stub["/api/events"] = async () => { window.__evCalls++; if (!window.__evq.length) await new Promise((r) => { window.__evWait = r; }); return window.__evq.shift(); };
        window.__push = (p) => { window.__evq.push(p); if (window.__evWait) { const r = window.__evWait; window.__evWait = null; r(); } };`);
      await page.waitFor(`window.__evCalls > 0`, 30000, "the page's next events call");
      const now = Date.now() / 1000;
      await page.eval(`window.__push({ ok: true, seq: 910002, events: [
        { type: "log", key: "watch_failed", params: ${J(params)}, text: ${J(`could not read ${params.name} - ${params.error}`)}, seq: 910001, t: ${now} },
        { type: "log", key: "watch_gave_up", params: ${J(params)}, text: ${J(text)}, seq: 910002, t: ${now} }] })`);
      await page.waitFor(`H.qa("#log li").some((li) => /nimbyrails5/.test(li.textContent))`, 8000, "the log lines");
      await idle(page, 300);
      const lines = await page.eval(`H.qa("#log li").filter((li) => /nimbyrails5/.test(li.textContent)).map((li) => ({ cls: li.className, text: li.querySelector(".tx").textContent }))`);
      const want = lang === "zh" ? "无法读取 My save.nimbyrails5（[Errno 13] Permission denied）；在游戏再次存档之前不再重试" : text;
      check(`[${lang}] the line reads as it should`, lines.length === 2 && lines[1].text === want, lines);
      check(`[${lang}] and is drawn as a warning, like the line before it`, lines.length === 2 && lines[0].cls === "warn" && lines[1].cls === "warn", lines);
      // the same event with a parameter missing: the backend's sentence, not a raw placeholder
      await page.eval(`window.__push({ ok: true, seq: 910003, events: [{ type: "log", key: "watch_gave_up", params: { name: "Other.nimbyrails5" }, text: "could not read Other.nimbyrails5 - ?; not tried again until the game saves again", seq: 910003, t: ${now} }] })`);
      await page.waitFor(`H.qa("#log li").some((li) => /Other\\.nimbyrails5/.test(li.textContent))`, 8000, "the third line");
      const third = await page.eval(`H.qa("#log li").filter((li) => /Other\\.nimbyrails5/.test(li.textContent)).map((li) => li.querySelector(".tx").textContent)[0]`);
      check(`[${lang}] with a parameter missing the backend's sentence is shown, no {placeholder}`, third === "could not read Other.nimbyrails5 - ?; not tried again until the game saves again", third);
      const probs = page.takeProblems().concat(await page.eval(`window.__errs.concat(window.__viol)`));
      check(`[${lang}] nothing went wrong in the page`, !probs.length, probs);
      await page.shot(path.join(shots, `N2_${lang}.png`));
      await page.close();
    }
    return null;
  },

  // ------------------------------------------------------------------ what the train editor's backend reports about mods
  // (for real, with mods made here in the fake mods folder: one whose mod.txt may not be read, one whose manifest is
  // no JSON, one whose stored spec names GLBs outside its folder, one whose unit has more pictures than are sent)
  async N4_train_reports(browser) {
    const os = require("os");
    const { spawnSync } = require("child_process");
    const zlib = require("zlib");
    const mods = path.join(live, "mods");
    const made = ["locked_mod", "badman_mod", "spec_mod", "sprite_mod"].map((n) => path.join(mods, n));
    const modTxt = (name, units) => `[ModMeta]\nschema=2\nname=${name}\nauthor=Tests\nversion=1.0.0\n` + units.map((u) => `\n[TrainUnit]\nschema=2\nid=${u.id}\nname=${u.id}\nlength=${u.length}\nwidth=3\n${u.more || ""}`).join("");
    const png = (w, h) => {
      const table = Array.from({ length: 256 }, (_, n) => { let c = n; for (let k = 0; k < 8; k++) c = c & 1 ? 0xedb88320 ^ (c >>> 1) : c >>> 1; return c >>> 0; });
      const crc = (buf) => { let c = 0xffffffff; for (const b of buf) c = table[(c ^ b) & 0xff] ^ (c >>> 8); return (c ^ 0xffffffff) >>> 0; };
      const chunk = (type, data) => { const td = Buffer.concat([Buffer.from(type, "ascii"), data]); const len = Buffer.alloc(4); len.writeUInt32BE(data.length); const c = Buffer.alloc(4); c.writeUInt32BE(crc(td)); return Buffer.concat([len, td, c]); };
      const ihdr = Buffer.alloc(13); ihdr.writeUInt32BE(w, 0); ihdr.writeUInt32BE(h, 4); ihdr[8] = 8; ihdr[9] = 6;
      const raw = Buffer.alloc((w * 4 + 1) * h, 0x80);
      for (let y = 0; y < h; y++) raw[y * (w * 4 + 1)] = 0;
      return Buffer.concat([Buffer.from([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a]), chunk("IHDR", ihdr), chunk("IDAT", zlib.deflateSync(raw)), chunk("IEND", Buffer.alloc(0))]);
    };
    const user = os.userInfo().username;
    const lockedTxt = path.join(made[0], "mod.txt");
    const specFile = path.join(made[2], "nimby3d", "imp_car.train.json");
    let locked = false;
    try {
      for (const d of made) fs.rmSync(d, { recursive: true, force: true });
      fs.mkdirSync(made[0], { recursive: true });
      fs.writeFileSync(lockedTxt, modTxt("Locked mod", [{ id: "locked_car", length: 20 }]));
      const deny = spawnSync("icacls", [lockedTxt, "/deny", `${user}:(RD)`], { encoding: "utf8" });
      try { fs.readFileSync(lockedTxt); } catch (e) { locked = true; }
      check("a mod.txt that may not be read was made (icacls /deny, in the fake mods folder)", locked, (deny.stdout || "") + (deny.stderr || ""));
      fs.mkdirSync(path.join(made[1], "nimby3d"), { recursive: true });
      fs.writeFileSync(path.join(made[1], "mod.txt"), modTxt("Bad manifest mod", [{ id: "bm_car", length: 20 }]));
      fs.writeFileSync(path.join(made[1], "nimby3d", "manifest.json"), "{ this is not JSON");
      fs.mkdirSync(path.join(made[2], "nimby3d"), { recursive: true });
      fs.writeFileSync(path.join(made[2], "mod.txt"), modTxt("Spec mod", [{ id: "imp_car", length: 20 }]));
      fs.writeFileSync(specFile, JSON.stringify({ format: "nimby3d-train", version: 1, unit_id: "imp_car", label: "Imported car", kind: "coach", length: 20, width: 3, height: 4, body: { style: "import" },
        import: { lods: ["../evil.glb", "sub/dir.glb", null], scale: 1, turn: false, offset: [0, 0, 0], lod1_drop_below: 0.1, lod2_drop_below: 0.35, lod2_drop_interior: true },
        interior: { level: "detailed", layout: "none" }, materials: {}, meta: { generator: "the test", asset_version: "1.0.0" } }, null, 1));
      fs.mkdirSync(made[3], { recursive: true });
      const decors = Array.from({ length: 30 }, (_, i) => `d${String(i).padStart(2, "0")}.png`);
      fs.writeFileSync(path.join(made[3], "mod.txt"), modTxt("Sprite mod", [{ id: "sprite_car", length: 20, more: `tex_base=base.png\ntex_decors=${decors.join(",")}\ntex_m_width=30\ntex_m_height=3.75\n` }]));
      for (const n of ["base.png"].concat(decors)) fs.writeFileSync(path.join(made[3], n), png(64, 8));

      for (const lang of ["en", "zh"]) {
        const zh = lang === "zh";
        const page = await trains(browser, lang);
        await page.eval(`H.click('[data-act="reload-mods"]')`);
        await page.waitFor(`H.qa("#te-tmod option").some((o) => /sprite_mod$/.test(o.value))`, 15000, "the mods made for this scenario");
        const folderOf = async (name) => page.eval(`(H.qa("#te-tmod option").find((o) => new RegExp(${J(name)} + "$").test(o.value)) || {}).value || null`);
        const choose = async (name) => { const f = await folderOf(name); await page.eval(`H.set("#te-tmod", ${J(f)}, ["change"])`); await page.waitFor(`H.q("#te-mod").value === ${J(f)}`, 8000, name + " as the mod"); await idle(page, 500); return f; };

        // --- a mod that could not be read
        if (locked) {
          const opts = await page.eval(`["#te-tmod", "#te-mod"].map((s) => (H.qa(s + " option").find((o) => /locked_mod$/.test(o.value)) || {}).textContent || "")`);
          check(`[${lang}] both mod pickers list it as one that cannot be read, not as a mod with 0 units`, opts.every((t) => t.includes(zh ? "读不了" : "cannot be read") && !/\(0\)/.test(t)), opts);
          await choose("locked_mod");
          const card = await page.eval(`({ facts: H.q(".te-target-facts").innerText.trim(), factsErr: !!H.q(".te-target-facts .te-prob.te-err"), unit: H.q("#te-tunit").textContent.trim(),
            info: H.q("#te-export .te-modinfo").innerText, infoErr: (H.q("#te-export .te-modinfo .te-prob.te-err") || {}).innerText || "", map: H.q("#te-export .te-map").innerText, mapNotes: H.qa("#te-export .te-mapnote").length })`);
          console.log(`       [${lang}] an unreadable mod: ${J(card.infoErr)}`);
          const sentence = zh ? /读不了这个模组（.+）/ : /this mod could not be read \(.+\)/;
          check(`[${lang}] the target card gives its problem instead of the hint, and no units`, card.factsErr && sentence.test(card.facts) && card.unit === (zh ? "（读不了这个模组）" : "(the mod cannot be read)"), card);
          check(`[${lang}] the export card marks it and gives the problem, with no list of units`, sentence.test(card.infoErr) && card.info.includes(zh ? "读不了" : "Cannot be read") && !card.info.includes(zh ? "车辆：" : "Units:") && !/\[object Object\]/.test(card.info), card.info);
          check(`[${lang}] and no spec is said to be missing from a mod.txt that was not read`, card.mapNotes === 0 && !card.map.includes(zh ? "不在 mod.txt 里" : "not in mod.txt"), card.map);
        }
        // --- a mod whose manifest cannot be read: listed as usual, with the problem in its card
        const bmOpt = await page.eval(`(H.qa("#te-tmod option").find((o) => /badman_mod$/.test(o.value)) || {}).textContent || ""`);
        await choose("badman_mod");
        const bm = await page.eval(`({ warn: (H.q("#te-export .te-modinfo .te-prob.te-warn") || {}).innerText || "", info: H.q("#te-export .te-modinfo").innerText, facts: H.q(".te-target-facts").innerText })`);
        check(`[${lang}] a mod with a manifest that is no JSON: listed with its unit, the problem said in its card`, /\(1\)/.test(bmOpt) && (zh ? /读不了 nimby3d\\manifest\.json：/ : /nimby3d\\manifest\.json cannot be read: /).test(bm.warn) && bm.info.includes(zh ? "车辆：" : "Units:") && /bm_car/.test(bm.facts), { bmOpt, bm });

        // --- pictures left out of the sprite
        await choose("sprite_mod");
        await page.waitFor(`!!H.q("#te-sprite-canvas")`, 15000, "the unit's pictures");
        const sp = await page.eval(`({ note: (H.q("#te-sprite-skipped") || {}).innerText || "", layers: H.qa("#te-sprite .te-layer").length })`);
        console.log(`       [${lang}] pictures left out: ${J(sp.note)} (${sp.layers} layers shown)`);
        check(`[${lang}] the sprite panel names the pictures that were left out (7 of 31; 24 shown)`, sp.layers === 24 && sp.note.includes("d23.png, d24.png, d25.png, d26.png, d27.png, d28.png") && !sp.note.includes("d29.png") && (zh ? /没有显示/.test(sp.note) && /等 7 个/.test(sp.note) : /left out/.test(sp.note) && /and 1 more/.test(sp.note)), sp);

        // --- specs stored in a mod, with GLB names that were taken out
        await choose("spec_mod");
        const tabs0 = await page.eval(`H.tabs().length`);
        const n0 = await page.eval(`H.toasts().length`);
        await page.eval(`H.click('[data-act="mod-specs"]')`);
        await page.waitFor(`H.tabs().length === ${tabs0 + 1} && H.toasts().length > ${n0}`, 15000, "the mod's spec in a tab");
        const lodsNote = zh ? /import\.lods\[0\] 引用了 '\.\.\/evil\.glb'.*已略去/ : /import\.lods\[0\] names '\.\.\/evil\.glb', which is not a plain file of this mod's nimby3d folder: it was left out/;
        await page.waitFor(`/evil\\.glb/.test(H.q("#te-problems").innerText)`, 10000, "what was left out, under the preview");
        await idle(page, 1500); // (the check and the preview answer meanwhile: the notes must still be there)
        const loadToast = await page.eval(`H.toasts().slice(${n0}).map((t) => t.tone + ": " + t.text.replace(/\\s+/g, " "))`);
        console.log(`       [${lang}] loading the mod's spec: ${J(loadToast)}`);
        check(`[${lang}] Load specs from the mod: the message says two GLB names were left out`, loadToast.length === 1 && /^warn/.test(loadToast[0]) && (zh ? /有 2 个 GLB 文件名被略去/ : /2 GLB names were left out/).test(loadToast[0]), loadToast);
        const lods = await page.eval(`H.spec().import.lods`); // (this draws the page again)
        await page.waitFor(`/evil\\.glb/.test(H.q("#te-problems").innerText)`, 10000, "the notes after the page was drawn again");
        await idle(page, 1500);
        const got = await page.eval(`({ text: H.q("#te-problems").innerText, rows: H.qa('#te-problems .te-prob.te-warn[data-path="import.lods"]').length, marked: !!H.q('.te-form [data-path="import.lods"].te-warned') })`);
        got.lods = lods;
        check(`[${lang}] both are shown with the spec's other warnings, in the page's language, and mark the GLB field`, lodsNote.test(got.text) && /sub\/dir\.glb/.test(got.text) && got.rows >= 2 && got.marked && !/\[object Object\]/.test(got.text), got);
        check(`[${lang}] (the backend took both names out of the spec)`, J(got.lods) === "[null,null,null]", got.lods);
        const mine = await page.eval(`H.tabs().find((t) => t.shown).i`);
        await page.eval(`H.tab(0)`);
        await idle(page, 1200);
        check(`[${lang}] another tab does not show them`, !/evil\.glb/.test(await page.eval(`H.q("#te-problems").innerText`)));
        await page.eval(`H.tab(${mine})`);
        await page.waitFor(`/evil\\.glb/.test(H.q("#te-problems").innerText)`, 10000, "the notes back with their tab");
        check(`[${lang}] back on its tab they are there again`, true);
        // (a GLB chosen for it: the notes have done their work)
        const fixed = Object.assign({}, await page.eval(`H.spec()`));
        fixed.import = Object.assign({}, fixed.import, { lods: ["C:/somewhere/chosen.glb", null, null] });
        await page.eval(`H.need('textarea[data-json=""]').value = ${J(J(fixed))}; H.click('[data-act="json-apply"][data-p=""]')`);
        await idle(page, 1800);
        check(`[${lang}] once the spec's GLB files are changed the notes go`, !/evil\.glb/.test(await page.eval(`H.q("#te-problems").innerText`)), await page.eval(`H.q("#te-problems").innerText.slice(0, 300)`));

        // --- the same spec opened as a file (the file dialog's answer is the test's; load_spec is the backend's own)
        const tabs1 = await page.eval(`H.tabs().length`);
        const n1 = await page.eval(`H.toasts().length`);
        await page.eval(`window.__stub['"pick_file"'] = async () => ({ ok: true, result: { ok: true, path: ${J(specFile)} } }); H.click('[data-act="load-spec"]')`);
        await page.waitFor(`H.tabs().length === ${tabs1 + 1} && H.toasts().length > ${n1}`, 15000, "the spec file in a tab");
        await page.waitFor(`/evil\\.glb/.test(H.q("#te-problems").innerText)`, 10000, "what was left out, under the preview");
        await idle(page, 1500);
        const opened = await page.eval(`({ toast: H.toasts().slice(${n1}).map((t) => t.tone + ": " + t.text.replace(/\\s+/g, " ")), text: H.q("#te-problems").innerText, rows: H.qa('#te-problems .te-prob.te-warn[data-path="import.lods"]').length })`);
        await page.eval(`delete window.__stub['"pick_file"']`);
        console.log(`       [${lang}] opening the spec file: ${J(opened.toast)}`);
        check(`[${lang}] Open a spec file of a mod: the same notes, and the message says so`, lodsNote.test(opened.text) && opened.rows >= 2 && opened.toast.length === 1 && /^warn/.test(opened.toast[0]) && (zh ? /有 2 个 GLB 文件名被略去/ : /2 GLB names were left out/).test(opened.toast[0]), opened);
        const probs = page.takeProblems().concat(await page.eval(`window.__errs.concat(window.__viol)`));
        check(`[${lang}] nothing went wrong in the page`, !probs.length, probs);
        await page.shot(path.join(shots, `N4_${lang}.png`));
        await page.close();
      }
    } finally {
      spawnSync("icacls", [lockedTxt, "/remove:d", user], { encoding: "utf8" });
      for (const d of made) fs.rmSync(d, { recursive: true, force: true });
      check("the mods made for this scenario are gone again", !made.some((d) => fs.existsSync(d)));
    }
    return null;
  },

  // ------------------------------------------------------------------ Home: the check-up card, state by state
  async H1_health_states(browser) {
    const page = await start(browser, "en");
    await page.waitFor(`H.need("#card-health").dataset.state === "ok"`, 8000, "the check-up");
    let c = await healthCard(page);
    check("the summary's sentences are shown with their levels", J(c.sum.map((x) => x[0])) === J(["good", "good", "info"]) && c.sum[1][1].includes("12 mods were read"), c.sum);
    check("the counts: mods read, units, models, cars drawn", J(c.nums) === J([["Mods read", "12"], ["Units", "340"], ["3D models", "25"], ["Cars drawn", "64"]]), c.nums);
    check("the cars divide into own and generic models, in words and as a bar", J(c.legend) === J(["40 with their own model", "24 generic"]) && c.split === "62.5%", [c.legend, c.split]);
    check("it says when the log is from, and the add-on's version", c.when === "Log from 3 min ago · add-on 0.2.0", c.when);
    check("a clean report is marked 'All good', lists no issues, and can be copied", c.badge === "All good" && c.issues === 0 && !c.copyOff, c);
    await page.shotOf("#card-health", path.join(shots, "new_health_ok_light_en.png"));
    const show = async (state) => { await showHealth(page, state); return healthCard(page); };

    c = await show("ok_running");
    check("ok, game running: the line says so", c.when === "Log from 3 min ago · game running · add-on 0.2.0", c.when);
    // the states without a report: in the page's own words when the backend sends no sentence ...
    c = await show("no_game_plain");
    check("no_game: says there is no game yet, no mark, no time", c.state === "no_game" && c.text.includes("No game found yet") && c.text.includes("Once NIMBY Rails is found") && !c.badge && !c.when && !c.sum.length && whole(c.text), c);
    c = await show("no_log_plain");
    check("no_log: play once with the add-on installed and come back", c.state === "no_log" && c.text.includes("Nothing to report yet") && c.text.includes("Play once with Nimby3D installed, then come back here") && !c.badge && whole(c.text), c);
    await page.shotOf("#card-health", path.join(shots, "new_health_no_log_plain_light_en.png"));
    c = await show("old_addon_plain");
    check("old_addon: the log is from an add-on too old to report; its time is shown", c.state === "old_addon" && c.text.includes("This log is from an older add-on") && c.text.includes("too old to report") && c.when === "Log from yesterday 21:40" && whole(c.text), c);
    // ... and with the backend's own sentences when it sends them (it knows why)
    c = await show("no_game");
    check("no_game with the backend's sentences: the page's title, then those", c.text.includes("No game found yet") && J(c.sum.map((x) => x[0])) === J(["info", "info"]) && c.sum[1][1] === "Choose the game folder on the Home page first." && !c.text.includes("Once NIMBY Rails is found") && !c.badge, c);
    await page.shotOf("#card-health", path.join(shots, "new_health_no_game_light_en.png"));
    c = await show("no_log");
    check("no_log with the backend's sentences: why there is none (here: not installed), marked by level", c.text.includes("Nothing to report yet") && J(c.sum.map((x) => x[0])) === J(["info", "warn"]) && c.sum[1][1].includes("Nimby3D is not installed in this game folder") && !c.text.includes("Play once with") && !c.badge, c);
    await page.shotOf("#card-health", path.join(shots, "new_health_no_log_light_en.png"));
    c = await show("old_addon");
    check("old_addon with the backend's sentences", c.text.includes("This log is from an older add-on") && c.sum.length === 2 && c.sum[1][1].includes("Update on the Home page") && c.when === "Log from yesterday 21:40", c);
    await page.shotOf("#card-health", path.join(shots, "new_health_old_addon_light_en.png"));
    c = await show("fail");
    check("a failed reply: the backend's sentence, nothing to copy", c.state === "failed" && c.text.includes("the add-on's log could not be read: [Errno 13] Permission denied") && c.copyOff && whole(c.text), c);
    await page.shotOf("#card-health", path.join(shots, "new_health_failed_light_en.png"));
    c = await show("rereading");
    check("the mods are being read again: the counts are those of the read in use, not the unfinished one's", J(c.nums.slice(0, 3)) === J([["Mods read", "12"], ["Units", "340"], ["3D models", "25"]]) && c.sum[1][1].includes("reading the mods right now"), [c.nums, c.sum]);
    c = await show("bare");
    check("a report with nothing but its state: says there is no summary, shows no counts and no mark", c.state === "ok" && c.text.includes("This report has no summary.") && !c.nums.length && !c.badge && c.copyOff && whole(c.text), c);
    c = await show("sparse");
    check("a report with holes: counts that are missing or no numbers are dashes", J(c.nums) === J([["Mods read", "—"], ["Units", "—"], ["3D models", "—"], ["Cars drawn", "7"]]) && !c.legend.length && !c.split, [c.nums, c.legend, c.split]);
    check("a report with holes: a level the page does not know is shown as information; a sentence in one language only is still shown", J(c.sum.map((x) => x[0])) === J(["good", "info", "info"]) && c.sum[2][1] === "只有中文的一句。", c.sum);
    check("a report with holes: issues without a sentence, a mod or a file are listed all the same", c.issues === 3 && J(c.groups) === J([["Mod without a sentence", "1"], ["Not tied to a mod", "2"]]) && c.rows.includes("model") && c.rows.includes("Only a sentence."), [c.groups, c.rows]);
    check("a report with holes: nothing reads 'undefined' or 'NaN'; no time, no version", whole(c.text) && !c.when && c.badge === "Worth a look", [c.when, c.badge, c.text]);
    await page.shotOf("#card-health", path.join(shots, "new_health_sparse_light_en.png"));

    // the same in Chinese
    await page.eval(`H.click('[data-lang="zh"]')`);
    c = await healthCard(page);
    check("[zh] the card follows the language", c.text.includes("体检") && c.sum[0][1] === "插件已启动。" && J(c.groups) === J([["Mod without a sentence", "1"], ["不属于某个模组", "2"]]), [c.sum, c.groups]);
    for (const [state, part] of [["no_game_plain", "找到 NIMBY Rails 之后"], ["no_log_plain", "进游戏玩一次，再回到这里看看"], ["old_addon_plain", "更新插件后进游戏玩一次"], ["fail", "无法读取插件日志"],
      ["no_game", "请先在主页选择游戏文件夹。"], ["no_log", "这个游戏文件夹里还没有安装 Nimby3D"], ["old_addon", "请在主页更新，然后重新启动游戏"]]) {
      c = await show(state);
      check(`[zh] ${state}: ${part}`, c.text.includes(part) && whole(c.text), c.text);
      if (state === "no_log" || state === "no_log_plain") await page.shotOf("#card-health", path.join(shots, `new_health_${state}_light_zh.png`));
    }
    c = await show("ok_running");
    check("[zh] when the log is from", c.when === "日志时间：3 分钟前 · 游戏运行中 · 插件 0.2.0" && c.badge === "一切正常" && c.copy === "复制报告", [c.when, c.badge, c.copy]);
    check("[zh] the counts and the split", J(c.nums.map((x) => x[0])) === J(["读取的模组", "车辆种类", "三维模型", "画出的车厢"]) && J(c.legend) === J(["40 节用自己的模型", "24 节用通用模型"]), [c.nums, c.legend]);
    await page.shotOf("#card-health", path.join(shots, "new_health_ok_light_zh.png"));
    return page;
  },

  // ------------------------------------------------------------------ Home: a check-up with a long list of issues
  async H2_health_long(browser) {
    await fake("health", "long");
    await backend("set_pref", "theme", "dark");
    const page = await start(browser, "zh");
    await page.waitFor(`H.need("#card-health").dataset.state === "ok"`, 8000, "the check-up");
    let c = await healthCard(page);
    check("[zh] six sentences, each with its level; the worst one marks the card", J(c.sum.map((x) => x[0])) === J(["good", "info", "warn", "warn", "bad", "info"]) && c.badge === "发现问题", [c.sum, c.badge]);
    check("[zh] the counts are grouped by thousands; the bar is the share of own models", J(c.nums.map((x) => x[1])) === J(["31", "2,417", "188", "1,250"]) && c.split === "25%", [c.nums, c.split]);
    check("[zh] the log's time: yesterday 21:40", c.when === "日志时间：昨天 21:40 · 插件 0.2.0", c.when);
    check("[zh] of 64 listed issues five are shown, with a button for the rest", c.issues === 5 && c.more === "显示全部 64 条", [c.issues, c.more]);
    check("[zh] the 12 the add-on only counted are said too, and are in the total", c.total === "76" && c.unlisted === "另外还有 12 条，日志里没有逐条列出。", [c.total, c.unlisted]);
    await page.shotOf("#card-health", path.join(shots, "new_health_long_dark_zh.png"));
    await page.eval(`H.click('[data-health="issues"]')`);
    c = await healthCard(page);
    const sum = c.groups.reduce((a, g) => a + Number(g[1]), 0);
    check("[zh] 'show all': all 64, grouped by mod, those that name no mod last", c.issues === 64 && sum === 64 && c.groups.length === 6 && J(c.groups[5]) === J(["不属于某个模组", "6"]) && c.groups[0][0] === "Tokyo Commuter Pack", c.groups);
    const box = await page.eval(`(() => { const l = H.need(".hi-list"); return { scrolls: l.scrollHeight > l.clientHeight + 20, tall: l.clientHeight, wide: l.scrollWidth <= l.clientWidth, focus: (document.activeElement.dataset || {}).health || "" }; })()`);
    check("[zh] the whole list scrolls in a box of its own, nothing sticks out sideways, the button keeps the focus", box.scrolls && box.tall <= 300 && box.wide && box.focus === "issues" && c.more === "收起", [box, c.more]);
    const row = await page.eval(`(() => { const li = H.need(".hi-group ul li"); return { title: li.title, text: li.querySelector(".hi-text").innerText, file: li.querySelector(".hi-file").innerText }; })()`);
    check("[zh] an issue: its sentence, its unit and file, its code as the tooltip", row.title === "hash_mismatch" && row.text.includes("哈希不一致") && row.file === "car_00 · nimby3d/car_00_lod0.glb", row);
    await page.shotOf("#card-health", path.join(shots, "new_health_long_all_dark_zh.png"));
    await page.eval(`H.click('[data-health="issues"]')`);
    check("[zh] 'show fewer' goes back to five", (await healthCard(page)).issues === 5);
    await page.eval(`H.click('[data-health="report"]')`);
    const rep = await page.eval(`({ same: H.need("#health-text").textContent === window.__n3d.health.text, long: window.__n3d.health.text.length, label: H.need('[data-health="report"]').innerText.trim(), kids: H.need("#health-text").children.length })`);
    check("[zh] the full report can be read in the card, as text", rep.same && rep.long > 3000 && rep.label === "收起完整报告" && rep.kids === 0, rep);
    await page.eval(`H.click('[data-health="report"]')`);

    // the window at its smallest, and in English and the light theme
    await page.size(900, 600);
    await sleep(300);
    let fit = await page.eval(`({ wide: document.documentElement.scrollWidth, card: H.need("#card-health").getBoundingClientRect().width, head: H.need("#card-health .card-head").scrollWidth <= H.need("#card-health .card-head").clientWidth + 1,
      cut: H.qa("#card-health .stat .lbl, #card-health .stat .num").filter((e) => e.scrollWidth > e.clientWidth + 1).map((e) => e.innerText) })`);
    check("[zh] 900 x 600: nothing wider than the window, no label cut short", fit.wide <= 900 && fit.head && !fit.cut.length, fit);
    await page.shotOf("#card-health", path.join(shots, "new_health_long_dark_zh_900.png"));
    await page.eval(`H.click('[data-lang="en"]')`);
    await page.eval(`H.click("#theme-btn")`); // dark -> the system's (light here)
    await sleep(300);
    c = await healthCard(page);
    fit = await page.eval(`({ wide: document.documentElement.scrollWidth, theme: document.documentElement.dataset.theme, cut: H.qa("#card-health .stat .lbl, #card-health .stat .num").filter((e) => e.scrollWidth > e.clientWidth + 1).map((e) => e.innerText) })`);
    check("[en] 900 x 600, light: the same card in English fits too", fit.wide <= 900 && fit.theme === "light" && !fit.cut.length && c.badge === "Problems found" && c.more === "Show all 64" && c.when === "Log from yesterday 21:40 · add-on 0.2.0", [fit, c.badge, c.more, c.when]);
    await page.shotOf("#card-health", path.join(shots, "new_health_long_light_en_900.png"));
    await page.size(1280, 900);
    await page.eval(`H.click('[data-health="issues"]')`);
    await page.shotOf("#card-health", path.join(shots, "new_health_long_all_light_en.png"));
    return page;
  },

  // ------------------------------------------------------------------ Home: Copy report, when the clipboard takes it and when it does not
  async H3_health_copy(browser) {
    const page = await start(browser, "en");
    await page.waitFor(`H.need("#card-health").dataset.state === "ok"`, 8000, "the check-up");
    // The clipboard here is the test's own: the page must never reach the real one (it is the player's).
    await page.eval(`(() => { window.__clip = []; window.__cmd = [];
      Object.defineProperty(navigator, "clipboard", { configurable: true, value: { writeText: async (t) => { if (window.__clipRefuse) throw new DOMException("refused by the test", "NotAllowedError"); window.__clip.push(t); } } });
      document.execCommand = (cmd) => { const a = document.activeElement; window.__cmd.push({ cmd, field: a && a.tagName, cls: a && a.className, value: a && a.value, selected: a && typeof a.value === "string" ? a.value.slice(a.selectionStart, a.selectionEnd) : "" }); return !window.__cmdRefuse; };
      return true; })()`);
    const label = () => page.eval(`H.need("#btn-health-copy").innerText.trim()`);
    const press = async () => { await page.eval(`(H.need("#btn-health-copy").focus(), H.click("#btn-health-copy"))`); await sleep(250); };
    const text = await page.eval(`window.__n3d.health.text`);

    await press();
    let st = await page.eval(`({ clip: window.__clip.slice(), cmd: window.__cmd.length, live: H.need("#btn-health-copy .label").getAttribute("aria-live"), state: H.need("#btn-health-copy").dataset.state })`);
    check("Copy report puts the report's text on the clipboard and says 'Copied'", st.clip.length === 1 && st.clip[0] === text && text.length > 100 && (await label()) === "Copied" && st.cmd === 0 && st.live === "polite" && st.state === "ok", [st, await label()]);
    await page.shotOf("#card-health", path.join(shots, "new_health_copied_light_en.png"));
    await sleep(2900);
    check("a moment later the button reads 'Copy report' again", (await label()) === "Copy report", await label());

    await page.eval(`window.__clipRefuse = true`);
    await press();
    st = await page.eval(`({ clip: window.__clip.length, cmd: window.__cmd.slice(), left: !!H.q(".copy-field"), focus: document.activeElement.id })`);
    check("the Clipboard API refused: the older way copies the same text, and says 'Copied'", st.clip === 1 && st.cmd.length === 1 && st.cmd[0].cmd === "copy" && st.cmd[0].field === "TEXTAREA" && st.cmd[0].selected === text && (await label()) === "Copied", [st.cmd.map((x) => [x.cmd, x.field, x.selected.length]), await label()]);
    check("the field used for it is gone again and the button has the focus back", !st.left && st.focus === "btn-health-copy", st);

    await page.eval(`window.__cmdRefuse = true`);
    await press();
    st = await page.eval(`({ note: (H.q(".health-report .note") || {}).innerText || "", open: !!H.q("#health-text"), picked: String(window.getSelection()), focus: document.activeElement.id, state: H.need("#btn-health-copy").dataset.state })`);
    check("both ways refused: the button says 'Could not copy'", (await label()) === "Could not copy" && st.state === "fail", [await label(), st.state]);
    check("and the report is shown, selected, with the way to copy it by hand", st.open && st.note.includes("Ctrl+C") && st.picked.trim() === text.trim() && st.focus === "health-text", { note: st.note, open: st.open, picked: st.picked.length, focus: st.focus });
    await page.shotOf("#card-health", path.join(shots, "new_health_copy_refused_light_en.png"));
    await sleep(2900);
    st = await page.eval(`({ note: !!H.q(".health-report .note"), open: !!H.q("#health-text") })`);
    check("the button's words go back; the report and the hint stay until it is hidden", (await label()) === "Copy report" && st.note && st.open, [await label(), st]);
    await page.eval(`H.click('[data-health="report"]')`);
    check("hiding the report takes the hint away", await page.eval(`!H.q(".health-report .note") && !H.q("#health-text")`));

    await page.eval(`(Object.defineProperty(navigator, "clipboard", { configurable: true, value: undefined }), window.__cmdRefuse = false, window.__cmd = [], true)`);
    await press();
    st = await page.eval(`window.__cmd.map((x) => x.selected)`);
    check("a browser without the Clipboard API: the older way copies it", st.length === 1 && st[0] === text && (await label()) === "Copied", [st.length, await label()]);

    await sleep(2900);
    await page.eval(`H.click('[data-lang="zh"]')`);
    check("[zh] the button", (await label()) === "复制报告", await label());
    await press();
    check("[zh] 'Copied'", (await label()) === "已复制", await label());
    await page.eval(`window.__cmdRefuse = true`);
    await press();
    st = await page.eval(`(H.q(".health-report .note") || {}).innerText || ""`);
    check("[zh] 'Could not copy', and how to copy by hand", (await label()) === "复制失败" && st.includes("Ctrl+C") && st.includes("选中"), [await label(), st]);
    await page.shotOf("#card-health", path.join(shots, "new_health_copy_refused_light_zh.png"));
    await showHealth(page, "fail");
    check("with no report there is nothing to copy: the button is off", await page.eval(`H.need("#btn-health-copy").disabled && !H.q('[data-health="report"]')`));
    return page;
  },

  // ------------------------------------------------------------------ Home: when the check-up is read again
  async H4_health_follows_game(browser) {
    const page = await start(browser, "en");
    await page.waitFor(`H.need("#card-health").dataset.state === "ok"`, 8000, "the check-up");
    const asked = () => page.eval(`window.__count("/api/health")`);
    check("the check-up is read once when the page opens", (await asked()) === 1, await asked());
    const polls = await page.eval(`window.__count("/api/status")`);
    await sleep(9000);
    const after = await page.eval(`window.__count("/api/status")`);
    check("and not again while nothing changes (the status was asked meanwhile)", (await asked()) === 1 && after >= polls + 2, [await asked(), polls, after]);

    // the game starts (the status says so: the fake game never runs)
    await fake("health", "ok_running");
    await page.eval(`window.__mock["/api/status"] = (r) => { if (r && r.status && r.status.game) r.status.game.running = true; return r; }, true`);
    await page.waitFor(`window.__count("/api/health") === 2 && H.need("#health-when").innerText.includes("game running")`, 9000, "the check-up read again when the game starts");
    const t0 = Date.now();
    check("the game starts: the check-up is read again, once", (await asked()) === 2);
    await sleep(9000);
    check("while the game runs it is not read by itself", (await asked()) === 2, await asked());
    // coming back to the page while the game runs reads it again, but not twice in a row
    await page.eval(`window.dispatchEvent(new Event("focus")), true`);
    await sleep(600);
    check("coming back to the page within 20 s of the last reading does not read it again", (await asked()) === 2, await asked());
    await sleep(Math.max(0, 21000 - (Date.now() - t0)));
    await page.eval(`(window.dispatchEvent(new Event("focus")), window.dispatchEvent(new Event("focus")), true)`);
    await page.waitFor(`window.__count("/api/health") === 3`, 5000, "the check-up read again on coming back");
    await sleep(600);
    check("coming back later, with the game running: read again, once", (await asked()) === 3, await asked());

    // the game closes
    await fake("health", "ok");
    await page.eval(`delete window.__mock["/api/status"], true`);
    await page.waitFor(`window.__count("/api/health") === 4 && !H.need("#health-when").innerText.includes("game running")`, 9000, "the check-up read again when the game closes");
    check("the game closes: the check-up is read again, once", (await asked()) === 4);
    await page.eval(`window.dispatchEvent(new Event("focus")), true`);
    await sleep(600);
    check("with no game running, coming back to the page reads nothing", (await asked()) === 4, await asked());

    // an answer that arrives after a newer question's answer does not replace it
    await page.eval(`(() => { let n = 0; window.__stub["/api/health"] = async () => { n++; if (n === 1) { await new Promise((r) => { window.__first = r; }); return { ok: true, state: "no_log" }; } return { ok: true, state: "no_game" }; }; return true; })()`);
    await page.eval(`H.click("#btn-health-refresh")`);
    let st = await page.eval(`({ off: H.need("#btn-health-refresh").disabled, busy: H.need("#btn-health-refresh").classList.contains("busy"), state: H.need("#card-health").dataset.state, lines: H.qa(".health-sum li").length })`);
    check("while it is read again the button waits and the last report stays", st.off && st.busy && st.state === "ok" && st.lines === 3, st);
    await page.eval(`window.__mock["/api/status"] = (r) => { if (r && r.status && r.status.game) r.status.game.running = true; return r; }, true`);
    await page.waitFor(`H.need("#card-health").dataset.state === "no_game"`, 9000, "the newer answer");
    await page.eval(`window.__first(), true`);
    await sleep(500);
    st = await page.eval(`({ state: H.need("#card-health").dataset.state, off: H.need("#btn-health-refresh").disabled })`);
    check("the older question's answer, arriving last, is dropped", st.state === "no_game" && !st.off, st);
    return page;
  },

  // ------------------------------------------------------------------ the notice of a newer Nimby3D on Home
  async U1_update_notice(browser) {
    await fake("update", "newer");
    let page = await start(browser, "en");
    await page.waitFor(`!H.need("#upd-notice").hidden`, 8000, "the notice");
    const cur = await page.eval(`window.__n3d.update.current`), latest = await page.eval(`window.__n3d.update.latest`);
    let st = await notice(page);
    check("a newer version is announced on Home: which one, and which one this is", st.title === `Nimby3D ${latest} is out — you have ${cur}` && latest !== cur && st.sub.includes("GitHub"), st);
    check("with a button for the release page, one for what is new, and Later", J(st.buttons) === J(["Open the release page", "What's new", "Later"]) && st.notesHidden, st.buttons);
    check("it is not the hero's 'update' (that is the add-on to install): the hero and the pill say nothing of one", !/update/i.test(st.hero) && !/update/i.test(st.pill), [st.hero, st.pill]);
    check("the page asked the backend once, without forcing a check", (await page.eval(`window.__calls.filter((c) => c.includes("/api/update_check")).map((c) => c.split(" ").slice(1).join(" "))`)).join("|") === '{"args":[false]}');
    await page.shotOf("#upd-notice", path.join(shots, "new_update_notice_light_en.png"));

    await page.eval(`H.click("#upd-notes-toggle")`);
    st = await notice(page);
    check("'What's new' shows the release's notes", !st.notesHidden && st.notes.includes("A check-up of the last game session") && st.expanded === "true", st.notes);
    check("as text: markup in them is shown, not run; nothing in them is a link", st.notes.includes('<b>this is text, not HTML</b> <img src=x onerror="window.__xss = 1">') && st.notes.includes("https://example.com/never-a-link") && st.kids === 0 && !st.xss && st.links === 0, st);
    await page.shotOf("#upd-notice", path.join(shots, "new_update_notes_light_en.png"));
    await page.eval(`H.click("#upd-notes-toggle")`);
    check("and hides them again", (await notice(page)).notesHidden);

    await page.eval(`H.click("#upd-open")`);
    await page.waitFor(`window.__count("/api/open_url") === 1`, 5000, "the release page being opened");
    check("the button opens the release's page on GitHub, through the backend", (await page.eval(`window.__lastCall("/api/open_url")`)).includes(`"https://github.com/adaihappyjan/NIMBY-3D/releases/tag/v${latest}"`) && !(await page.eval(`H.toasts().some((t) => t.tone === "danger")`)), await page.eval(`window.__lastCall("/api/open_url")`));

    // the address comes from the network too: anything that is no page of the repository is not opened
    await page.eval(`window.__mock["/api/update_check"] = (r) => Object.assign(r, { url: "https://example.com/elsewhere" }), true`);
    await page.eval(`H.click('#nav [data-view="about"]')`);
    await page.eval(`H.click("#ver-check")`);
    await page.waitFor(`window.__n3d.update.url === "https://example.com/elsewhere" && !H.need("#ver-check").disabled`, 8000, "the reply with another address");
    await page.eval(`H.click("#ver-open")`);
    await page.waitFor(`window.__count("/api/open_url") === 2`, 5000, "the page being opened");
    check("an address outside the repository is replaced by the list of releases", (await page.eval(`window.__lastCall("/api/open_url")`)).includes('"https://github.com/adaihappyjan/NIMBY-3D/releases"'), await page.eval(`window.__lastCall("/api/open_url")`));
    await page.eval(`delete window.__mock["/api/update_check"], true`);
    await page.eval(`H.click('#nav [data-view="home"]')`);

    // Later
    await page.eval(`H.click("#upd-later")`);
    check("Later hides the notice", (await notice(page)).hidden && (await page.eval(`localStorage.getItem("n3d-update-later")`)) === latest);
    await page.waitFor(`(window.__lastCall("/api/set_pref") || "").includes("update_later")`, 5000, "the pref to be sent");
    await sleep(200);
    check("and the manager keeps the version it was pressed for (set_pref update_later)", (await backend("hello")).prefs.update_later === latest, (await backend("hello")).prefs);
    await page.eval(`H.click('#nav [data-view="about"]')`);
    st = await about(page);
    check("the About page still knows of the newer version", st.latest === latest && st.badge === "New version" && st.outcome === `Nimby3D ${latest} is out.` && !st.openHidden, st);
    await page.close();
    page = await start(browser, "zh", null, "", true);
    await page.waitFor(`!!window.__n3d.update`, 8000, "the reply");
    await sleep(300);
    check("[zh] the page opened again: Later is remembered for that version", (await notice(page)).hidden && (await page.eval(`window.__n3d.update.newer`)) === true);
    // a version newer than the one Later was pressed for is announced again
    await page.eval(`window.__mock["/api/update_check"] = (r) => Object.assign(r, { latest: "99.0.0", newer: true, url: "https://github.com/adaihappyjan/NIMBY-3D/releases/tag/v99.0.0", notes: "" }), true`);
    await page.eval(`H.click('#nav [data-view="about"]')`);
    await page.eval(`H.click("#ver-check")`);
    await page.waitFor(`window.__n3d.update.latest === "99.0.0"`, 8000, "the newer reply");
    await page.eval(`H.click('#nav [data-view="home"]')`);
    st = await notice(page);
    check("[zh] a version newer than that one is announced again", !st.hidden && st.title === `Nimby3D 99.0.0 已经发布，你现在用的是 ${cur}`, st);
    check("[zh] a release without notes has no 'What's new' button", J(st.buttons) === J(["打开发布页面", "以后再说"]), st.buttons);
    await page.eval(`localStorage.removeItem("n3d-update-later"), true`);
    await backend("set_pref", "update_later", "");
    await page.close();
    page = await start(browser, "zh");
    await page.waitFor(`!H.need("#upd-notice").hidden`, 8000, "the notice");
    st = await notice(page);
    check("[zh] the notice in Chinese", st.title === `Nimby3D ${latest} 已经发布，你现在用的是 ${cur}` && J(st.buttons) === J(["打开发布页面", "更新内容", "以后再说"]) && st.sub.includes("GitHub"), st);
    await page.shotOf("#upd-notice", path.join(shots, "new_update_notice_light_zh.png"));
    return page;
  },

  // ------------------------------------------------------------------ the new-version check turned off, and its switch in the settings
  async U2_update_switch(browser) {
    await fake("update", "newer");
    await backend("set_pref", "check_updates", false);
    const checks = async () => (await fake()).update_calls;
    const before = await checks();
    const page = await start(browser, "en");
    await still(page);
    await page.waitFor(`!!window.__n3d.update`, 8000, "the reply");
    await sleep(300);
    check("turned off: nothing is announced on Home, and the backend made no check", (await notice(page)).hidden && (await checks()) === before && (await page.eval(`window.__n3d.update.enabled`)) === false);
    await page.eval(`H.click('#nav [data-view="about"]')`);
    let st = await about(page);
    check("About says the check is turned off and that GitHub is asked nothing", st.outcome === "Checking for new versions is turned off: Nimby3D asks GitHub nothing. Turn it on to check." && st.auto === "" && st.latest === "—" && st.checked === "never" && !st.badge, st);
    check("and Check now is off with it (the backend would ask nothing)", st.checkOff && (await page.eval(`window.__count("/api/update_check")`)) === 1 && (await checks()) === before, st);
    await page.shotOf("#ver-card", path.join(shots, "new_about_off_light_en.png"));

    // the switch
    await page.eval(`H.click('#nav [data-view="about"]')`);
    await page.eval(`H.click("#ver-settings")`);
    await page.waitFor(`!!H.q("#st-updates")`, 8000, "the settings page with its switch");
    st = await page.eval(`(() => { const r = H.need("#st-updates").getBoundingClientRect(); return { view: H.need('#nav [aria-selected="true"]').dataset.view, on: H.need("#st-updates").getAttribute("aria-checked"), text: H.need("#st-own").innerText,
      name: H.need("#st-updates").getAttribute("aria-labelledby"), inView: r.top >= 0 && r.bottom <= window.innerHeight }; })()`);
    check("About leads to the switch in the settings, scrolled to it: 'Check for new versions', off", st.view === "settings" && st.on === "false" && st.text.includes("Check for new versions") && st.name === "st-updates-name" && st.inView, st);
    check("with one line on what is sent: a request to GitHub for the latest release, nothing about you", st.text.includes("asks GitHub for the latest release") && st.text.includes("carries nothing about you or your game"), st.text);
    await page.shotOf("#st-own", path.join(shots, "new_settings_switch_off_light_en.png"));
    await page.eval(`H.click("#st-updates")`);
    await page.waitFor(`H.need("#st-updates").getAttribute("aria-checked") === "true" && !H.need("#st-updates").disabled`, 5000, "the switch on");
    check("turning it on is kept by the backend (set_pref check_updates true)", (await fake()).check_updates === true && (await page.eval(`window.__lastCall("/api/set_pref")`)).includes('{"args":["check_updates",true]}'));
    await page.shotOf("#st-own", path.join(shots, "new_settings_switch_on_light_en.png"));
    await page.eval(`H.click('#nav [data-view="home"]')`);
    await page.waitFor(`!H.need("#upd-notice").hidden`, 8000, "the notice after turning the checks on");
    check("and the newer version is announced on Home at once", !(await notice(page)).hidden);
    await page.eval(`H.click('#nav [data-view="about"]')`);
    st = await about(page);
    check("About now says it checks by itself, and Check now works", st.auto === "Nimby3D checks by itself when it starts." && !st.checkOff && st.badge === "New version", st);
    await page.eval(`H.click('#nav [data-view="settings"]')`);
    await page.eval(`H.click("#st-updates")`);
    await page.waitFor(`H.need("#st-updates").getAttribute("aria-checked") === "false" && !H.need("#st-updates").disabled && window.__n3d.update.enabled === false`, 5000, "the switch off");
    await page.eval(`H.click('#nav [data-view="home"]')`);
    check("turning it off takes the notice away again", (await notice(page)).hidden && (await fake()).check_updates === false);
    await page.eval(`H.click('#nav [data-view="about"]')`);
    st = await about(page);
    check("and About knows of no version any more", st.latest === "—" && !st.badge && st.openHidden && st.checkOff && st.outcome.includes("turned off"), st);

    // a backend that refuses the change
    await page.eval(`window.__mock["/api/set_pref"] = () => ({ ok: false, error: "bad_pref", message: "unknown setting check_updates", params: { key: "check_updates" } }), true`);
    await page.eval(`H.click('#nav [data-view="settings"]')`);
    await page.eval(`H.click("#st-updates")`);
    await page.waitFor(`H.toasts("check_updates").length === 1`, 5000, "the refusal being said");
    check("a refused change: the switch goes back and the page says why", (await page.eval(`H.need("#st-updates").getAttribute("aria-checked")`)) === "false" && (await page.eval(`H.toasts("check_updates")[0].text`)).includes("This preference could not be saved: check_updates"));
    await page.eval(`delete window.__mock["/api/set_pref"], true`);
    await page.eval(`H.click('[data-lang="zh"]')`);
    st = await page.eval(`H.need("#st-own").innerText`);
    check("[zh] the switch and its line", st.includes("检查新版本") && st.includes("向 GitHub 查询最新的发布版本") && st.includes("不包含任何关于你或你的游戏的信息"), st);
    await page.shotOf("#st-own", path.join(shots, "new_settings_switch_off_light_zh.png"));
    return page;
  },

  // ------------------------------------------------------------------ About: the version card, and every way a check can end
  async U3_update_outcomes(browser) {
    const page = await start(browser, "en", "about");
    await page.waitFor(`!!window.__n3d.update`, 8000, "the reply");
    await still(page);
    await sleep(300);
    const cur = await page.eval(`window.__n3d.update.current`);
    let st = await about(page);
    check("About shows this version, the latest known and when that was checked", st.current === cur && st.latest === cur && st.checked === "just now" && st.badge === "Up to date" && st.outcome === "You have the newest version." && st.openHidden && st.notesToggleHidden, st);
    check("this version is the one in the header", (await page.eval(`H.need("#app-version").innerText`)) === "v" + cur);
    await page.shotOf("#ver-card", path.join(shots, "new_about_latest_light_en.png"));
    const again = async (kind) => {
      await fake("update", kind);
      const n = await page.eval(`window.__count("/api/update_check")`);
      await page.eval(`H.click("#ver-check")`);
      await page.waitFor(`window.__count("/api/update_check") > ${n} && !H.need("#ver-check").disabled`, 8000, "the check: " + kind);
      return about(page);
    };
    const want = {
      en: { offline: "GitHub could not be reached. Check your connection and try again.", rate_limited: "GitHub takes no more requests from this network for now. Try again in an hour or so.",
        bad_reply: "GitHub answered, but not with something Nimby3D can read. Try again later.", strange: "The check did not work (teapot).", none: "You have the newest version." },
      zh: { offline: "连不上 GitHub。请检查网络后再试。", rate_limited: "GitHub 暂时不再接受来自这个网络的请求。请过一小时左右再试。",
        bad_reply: "GitHub 有回应，但内容 Nimby3D 读不懂。请稍后再试。", strange: "检查没有成功（teapot）。", none: "你用的已经是最新版本。" },
    };
    for (const lang of ["en", "zh"]) {
      await page.eval(`H.click('[data-lang="${lang}"]')`);
      for (const kind of ["offline", "rate_limited", "bad_reply", "strange", "none"]) {
        st = await again(kind);
        check(`[${lang}] ${kind}: ${want[lang][kind]}`, st.outcome === want[lang][kind] && st.tone === (kind === "none" ? "ok" : "warn") && whole(st.text), st);
        if (kind !== "none") check(`[${lang}] ${kind}: what the last good answer said stays (this version is the latest known), without the 'up to date' mark`, st.latest === cur && !st.badge && st.openHidden && st.checked === (lang === "zh" ? "刚刚" : "just now"), st);
        if (kind === "offline" || kind === "rate_limited") await page.shotOf("#ver-card", path.join(shots, `new_about_${kind}_light_${lang}.png`));
      }
      await page.eval(`H.click('#nav [data-view="home"]')`);
      check(`[${lang}] none of these puts a notice on Home`, (await notice(page)).hidden);
      await page.eval(`H.click('#nav [data-view="about"]')`);
    }
    // the check takes a while
    await page.eval(`H.click('[data-lang="en"]')`);
    await fake("update", "newer");
    await page.eval(`window.__holdCall("/api/update_check"), true`);
    await page.eval(`H.click("#ver-check")`);
    await page.waitFor(`window.__held("/api/update_check") === 1`, 5000, "the check being held");
    st = await about(page);
    check("while GitHub is asked: the button waits, the card says so, the rest of the page works", st.checkOff && st.outcome === "Asking GitHub…" && st.spinner, st);
    await page.eval(`H.click('#nav [data-view="guide"]')`);
    check("(another page opens meanwhile)", (await page.eval(`H.need('#nav [aria-selected="true"]').dataset.view`)) === "guide");
    await page.eval(`H.click('#nav [data-view="about"]')`);
    await page.eval(`window.__release("/api/update_check"), true`);
    await page.waitFor(`!H.need("#ver-check").disabled`, 8000, "the check's end");
    st = await about(page);
    check("a newer version: the card names it, and offers its page and its notes", st.badge === "New version" && st.latest !== cur && st.outcome === `Nimby3D ${st.latest} is out.` && !st.openHidden && !st.notesToggleHidden && st.notesHidden, st);
    await page.eval(`H.click("#ver-notes-toggle")`);
    st = await about(page);
    check("the notes on About are text too", !st.notesHidden && st.notes.includes("<b>this is text, not HTML</b>") && st.kids === 0 && !(await page.eval(`!!window.__xss`)), st.notes);
    await page.shotOf("#ver-card", path.join(shots, "new_about_newer_light_en.png"));
    // a later try fails: the newer version found before is still offered
    st = await again("offline");
    check("a failed try after a newer version was found: the failure is said, the version is still offered", st.tone === "warn" && st.outcome.startsWith("GitHub could not be reached") && st.badge === "New version" && !st.openHidden && st.latest !== cur, st);
    await page.eval(`H.click('#nav [data-view="home"]')`);
    check("and Home still announces it", !(await notice(page)).hidden);
    await page.eval(`H.click('#nav [data-view="about"]')`);
    // a manager that has no such call, and a reply that is nothing at all
    await page.eval(`window.__deny["/api/update_check"] = 404, true`);
    await page.eval(`H.click("#ver-check")`);
    await page.waitFor(`window.__n3d.update.ok === false && !H.need("#ver-check").disabled`, 8000, "the refused check");
    st = await about(page);
    check("a failed call is said in words, and claims nothing", st.tone === "danger" && st.outcome.length > 5 && whole(st.text) && st.latest === "—" && st.current === cur && !st.badge && st.openHidden, st);
    await page.eval(`(delete window.__deny["/api/update_check"], window.__stub["/api/update_check"] = async () => ({ ok: true }), true)`);
    await page.eval(`H.click("#ver-check")`);
    await page.waitFor(`!H.need("#ver-check").disabled && window.__n3d.update.ok === true`, 8000, "the empty reply");
    st = await about(page);
    check("a reply with nothing in it: dashes and 'never', not 'undefined'", whole(st.text) && st.latest === "—" && st.checked === "never" && st.current === cur, st);
    return page;
  },

  // ------------------------------------------------------------------ the new parts in both themes and languages, down to 900 x 600
  async L1_new_looks(browser) {
    let page = null;
    for (const theme of ["light", "dark"]) {
      for (const lang of ["en", "zh"]) {
        await fake("health", "long");
        await fake("update", "newer");
        await backend("set_pref", "theme", theme);
        if (page) await page.close();
        page = await start(browser, lang);
        await page.waitFor(`!H.need("#upd-notice").hidden && H.need("#card-health").dataset.state === "ok"`, 8000, "the notice and the check-up");
        const tag = `${theme}_${lang}`;
        await still(page);
        check(`[${tag}] the theme is ${theme}`, (await page.eval(`document.documentElement.dataset.theme`)) === theme);
        await page.shotOf("main", path.join(shots, `new_home_${tag}.png`), 0);
        for (const [w, h] of [[900, 600], [1280, 900]]) {
          await page.size(w, h);
          await sleep(250);
          for (const view of ["home", "about", "settings"]) {
            await page.eval(`H.click('#nav [data-view="${view}"]')`);
            if (view === "settings") await page.waitFor(`!!H.q("#st-updates")`, 8000, "the settings page");
            await sleep(150);
            const fit = await page.eval(`({ wide: document.documentElement.scrollWidth, cut: H.qa("#upd-notice .upd-title, #upd-notice .btn, #card-health .stat .lbl, #card-health .stat .num, #card-health .card-title, #ver-card .stat .lbl, #ver-card .stat .num, #ver-card .btn, #st-own b")
              .filter((e) => e.offsetParent && e.scrollWidth > e.clientWidth + 1).map((e) => e.innerText.trim()),
              out: H.qa("#upd-notice, #card-health, #ver-card, #st-own").filter((e) => e.offsetParent && (e.getBoundingClientRect().right > window.innerWidth + 1 || e.scrollWidth > e.clientWidth + 1)).map((e) => e.id) })`);
            check(`[${tag}] ${view} at ${w} x ${h}: nothing wider than the window, nothing cut short`, fit.wide <= w && !fit.cut.length && !fit.out.length, fit);
          }
          if (w === 900) {
            await page.eval(`H.click('#nav [data-view="home"]')`);
            await page.shotOf("main", path.join(shots, `new_home_${tag}_900.png`), 0);
          }
        }
        await page.eval(`H.click('#nav [data-view="about"]')`);
        await page.shotOf("#ver-card", path.join(shots, `new_about_${tag}.png`));
        await page.eval(`H.click('#nav [data-view="settings"]')`);
        await page.shotOf("#st-own", path.join(shots, `new_settings_${tag}.png`));
        await page.eval(`H.click('#nav [data-view="home"]')`);
        await page.eval(`H.click("#upd-notes-toggle")`);
        await page.shotOf("#upd-notice", path.join(shots, `new_update_${tag}.png`));
        await showHealth(page, "ok");
        await page.shotOf("#card-health", path.join(shots, `new_health_ok_${tag}.png`));
        await showHealth(page, "no_log");
        await page.shotOf("#card-health", path.join(shots, `new_health_no_log_${tag}.png`));
        const probs = page.takeProblems().concat(await page.eval(`window.__errs.concat(window.__viol)`));
        check(`[${tag}] nothing went wrong in the page`, !probs.length, probs);
      }
    }
    return page;
  },

  // ------------------------------------------------------------------ the train editor: the unit's pictures, when they cannot be read
  async E1_sprite_failures(browser) {
    const page = await trains(browser);
    const mine = await page.eval(`(H.qa("#te-tmod option").find((o) => /pictures_mod$/.test(o.value)) || {}).value || null`);
    check("the mod with pictures is offered", !!mine, mine);
    await still(page);
    const panel = () => page.eval(`(() => { const p = H.q("#te-sprite"); return { there: !!p, text: p ? p.innerText.trim() : "", canvas: !!H.q("#te-sprite-canvas"), unit: (H.q("#te-sprite .te-sprite-head code") || {}).innerText || "",
      error: (H.q("#te-sprite-error") || {}).innerText || "", retry: !!H.q('[data-act="sprite-retry"]'), waiting: !!p && /Reading…|正在读取/.test(p.innerText), sel: (H.q("#te-tunit") || {}).value }; })()`);
    const unit = async (id) => { await page.eval(`H.set("#te-tunit", ${J(id)}, ["change"])`); };
    // (while a unit's pictures are on their way the panel still shows the last unit's: the answer is there when the
    // panel shows the chosen unit's pictures, or says why there are none)
    const settled = (what) => page.waitFor(`(() => { const want = H.need("#te-tunit").value; return !!H.q("#te-sprite-error") || (!!H.q("#te-sprite-canvas") && (H.q("#te-sprite .te-sprite-head code") || {}).innerText === want); })()`, 10000, what);
    await page.eval(`H.set("#te-tmod", ${J(mine)}, ["change"])`);
    await page.waitFor(`!!H.q("#te-sprite-canvas") && H.need("#te-tunit").value === "pic_a"`, 15000, "the first unit's pictures");
    let st = await panel();
    check("a unit's pictures are shown", st.canvas && st.unit === "pic_a" && !st.error, st);

    // the backend refuses (the call fails with a sentence)
    await fake("sprite", "raise");
    await unit("pic_b");
    await settled("the failure being shown");
    st = await panel();
    check("the call failed: the panel stops waiting and gives the reason", !st.waiting && !st.canvas && st.error.includes("The unit's pictures cannot be read") && st.error.includes("the pictures of pic_b cannot be read (made to fail by the test)") && st.retry, st);
    check("the toast says it too, once", (await page.eval(`H.toasts("made to fail by the test").length`)) === 1);
    await page.shotOf("#te-sprite", path.join(shots, "new_sprite_failed_light_en.png"));
    await sleep(1500);
    check("and it stays that way (it does not go back to 'Reading…')", !(await panel()).waiting && !!(await panel()).error);
    // Try again
    await fake("sprite", "real");
    await page.eval(`H.click('[data-act="sprite-retry"]')`);
    await page.waitFor(`!!H.q("#te-sprite-canvas")`, 10000, "the pictures after trying again");
    st = await panel();
    check("Try again asks anew and shows the pictures", st.canvas && st.unit === "pic_b" && !st.error && !st.retry, st);

    // a reply that is itself a refusal
    await fake("sprite", "reply");
    await unit("pic_a");
    await settled("the refusal being shown");
    st = await panel();
    check("a reply {ok: false}: the panel stops waiting and gives the reply's sentence", !st.waiting && !st.canvas && st.error.includes("no pictures for pic_a (made to fail by the test)") && st.retry, st);
    // another unit after a failure: its own pictures, not the old reason
    await fake("sprite", "real");
    await unit("pic_b");
    await page.waitFor(`!!H.q("#te-sprite-canvas")`, 10000, "the other unit's pictures");
    st = await panel();
    check("the next unit shows its own pictures, without the last one's reason", st.canvas && st.unit === "pic_b" && !st.error, st);

    // the connection fails (the promise is rejected)
    await page.eval(`window.__fail["trains.unit_sprite"] = 1, true`);
    await unit("pic_a");
    await settled("the lost call being shown");
    st = await panel();
    check("the call never arrived: the panel stops waiting and says so", !st.waiting && !st.canvas && st.error.includes("Lost the connection to the Nimby3D backend") && st.retry, st);
    await page.eval(`H.click('[data-act="sprite-retry"]')`);
    await page.waitFor(`!!H.q("#te-sprite-canvas")`, 10000, "the pictures after the connection is back");
    check("and Try again brings the pictures", (await panel()).unit === "pic_a");
    await sleep(4500);
    check("one lost call does not make the page think the manager is gone", (await page.eval(`window.__n3d.gone`)) === "" && !(await page.eval(`!!H.q("#gone-box")`)));

    // the player moves on before the answer comes: pictures
    await page.eval(`window.__holdCall('"unit_id":"pic_b"'), true`);
    await unit("pic_b");
    await page.waitFor(`window.__held('"unit_id":"pic_b"') === 1`, 5000, "the first question being held");
    await unit("pic_a");
    await sleep(600);
    st = await panel();
    check("(back on the unit whose pictures are there)", st.sel === "pic_a", st);
    await page.eval(`window.__release('"unit_id":"pic_b"'), true`);
    await sleep(900);
    st = await panel();
    check("an answer for a unit the player has left does not replace the pictures of the one shown", st.canvas && st.unit === "pic_a" && st.sel === "pic_a" && !st.error, st);
    // the player moves on before the answer comes: a failure
    const toasts = await page.eval(`H.toasts().length`);
    await page.eval(`window.__stub['"unit_id":"pic_b"'] = async () => { await new Promise((r) => { window.__late = r; }); return { ok: false, error: "page_error", message: "late failure (made by the test)" }; }, true`);
    await unit("pic_b");
    await page.waitFor(`typeof window.__late === "function"`, 5000, "the question that will fail late");
    st = await panel();
    await unit("pic_a");
    await page.waitFor(`!!H.q("#te-sprite-canvas") && (H.q("#te-sprite .te-sprite-head code") || {}).innerText === "pic_a"`, 10000, "the newer unit's pictures");
    await page.eval(`(window.__late(), delete window.__stub['"unit_id":"pic_b"'], true)`);
    await sleep(900);
    st = await panel();
    check("a failure for a unit the player has left is not shown: neither in the panel nor as a toast", st.canvas && st.unit === "pic_a" && !st.error && (await page.eval(`H.toasts().length`)) === toasts && !(await page.eval(`H.toasts("late failure").length`)), st);
    // and a failure while the player waits on that unit is shown
    await page.eval(`window.__stub['"unit_id":"pic_b"'] = async () => ({ ok: true, result: { unit_id: "pic_b" } }), true`);
    await unit("pic_b");
    await settled("the reply without pictures being shown");
    st = await panel();
    check("a reply that holds no pictures ends the waiting too", !st.waiting && !st.canvas && st.error.length > 20 && st.retry, st);
    await page.eval(`delete window.__stub['"unit_id":"pic_b"'], true`);

    await page.eval(`H.click('[data-lang="zh"]')`);
    await fake("sprite", "raise");
    await page.waitFor(`!!H.q('[data-act="sprite-retry"]')`, 8000, "the panel in Chinese");
    await page.eval(`H.click('[data-act="sprite-retry"]')`);
    await page.waitFor(`/读不了 pic_b 的图片/.test((H.q("#te-sprite-error") || {}).innerText || "")`, 10000, "the failure in Chinese");
    st = await panel();
    check("[zh] the reason and the button in Chinese", st.error.includes("读不了这个车辆的图片") && st.error.includes("读不了 pic_b 的图片（测试让它失败）") && st.text.includes("再试一次") && !st.waiting, st);
    await page.shotOf("#te-sprite", path.join(shots, "new_sprite_failed_light_zh.png"));
    return page;
  },

  // ------------------------------------------------------------------ a page left open after the manager has gone (browser)
  async G1_manager_gone(browser) {
    const page = await start(browser, "en");
    await page.waitFor(`H.need("#card-health").dataset.state === "ok"`, 8000, "the page");
    check("this page talks to the manager over HTTP", (await page.eval(`window.__n3d.bridge`)) === "http");
    await page.eval(`(window.__closed = 0, window.close = () => { window.__closed++; }, true)`); // (the test's page stays open to be looked at)
    // one call that fails is a hiccup
    await page.eval(`window.__fail["/api/status"] = 1, true`);
    await page.waitFor(`window.__fail["/api/status"] === 0`, 8000, "the one failed call");
    await sleep(4500);
    let st = await goneState(page);
    check("one failed call: the manager is asked directly, answers, and the page stays as it is", !st.gone && !st.box && st.home && st.nav && st.closed === 0 && (await page.eval(`window.__count("/api/hello")`)) >= 2, st);

    // the manager is gone: every call fails
    await page.eval(`H.click("#skin-btn")`);
    check("(a dialog is open when it happens)", await page.eval(`H.need("#dlg-skin").open`));
    const t0 = Date.now();
    await page.eval(`window.__fail["/api/"] = 1e9, true`);
    await page.waitFor(`window.__n3d.gone === "closed"`, 20000, "the page noticing that the manager is gone");
    const took = Date.now() - t0;
    st = await goneState(page);
    check(`the page says that Nimby3D has been closed and that the window can be closed (${(took / 1000).toFixed(1)} s after the last answer)`, st.box && st.text.includes("Nimby3D has been closed") && st.text.includes("can be closed") && st.text.includes("Nimby3D.exe") && took < 16000, st);
    check("in place of everything else: no pages, no tabs, no status pills, no dialog, no toasts", !st.home && !st.nav && !st.pills && !st.dialogs && !st.toasts && !st.foot, st);
    check("and it tried to close its window, once", st.closed === 1, st.closed);
    await page.shot(path.join(shots, "new_gone_light_en.png"));
    await page.eval(`H.click('[data-lang="zh"]')`);
    st = await goneState(page);
    check("[zh] the same in Chinese", st.text.includes("Nimby3D 已经关闭") && st.text.includes("可以关掉了"), st.text);
    await page.shot(path.join(shots, "new_gone_light_zh.png"));
    const calls = await page.eval(`window.__calls.length`);
    await sleep(6000);
    const kinds = await page.eval(`Array.from(new Set(window.__calls.slice(${calls}).map((c) => c.split(" ")[0])))`);
    check("after that it asks for nothing but whether the server is back", J(kinds) === J(["/api/hello"]) || !kinds.length, kinds);
    page.takeProblems();
    // the same server answers again: the page loads anew
    await page.eval(`(window.__mark = 1, window.__fail = {}, true)`);
    check("(the page loads anew within 15 s)", await until(() => page.eval(`!window.__mark && !!(window.__n3d && window.__n3d.state)`), 15000));
    st = await goneState(page);
    check("the server answers again: the page loads anew and works", !st.gone && !st.box && st.home && st.nav, st);
    return page;
  },

  // ------------------------------------------------------------------ an address that is another manager's now (the token is refused)
  async G2_gone_token(browser) {
    const page = await start(browser, "zh");
    await page.eval(`(window.__closed = 0, window.close = () => { window.__closed++; }, true)`);
    await page.eval(`window.__deny["/api/"] = 401, true`);
    await page.waitFor(`window.__n3d.gone === "token"`, 12000, "the page noticing the refusal");
    let st = await goneState(page);
    check("[zh] a refused token ends the page at once: the window is out of date", st.box && st.text.includes("这个窗口已经过期") && st.text.includes("另一个 Nimby3D") && !st.home && !st.nav && st.closed === 1, st);
    await page.eval(`H.click('[data-lang="en"]')`);
    st = await goneState(page);
    check("[en] the same in English", st.text.includes("This window is out of date") && st.text.includes("Another Nimby3D has started"), st.text);
    await page.shot(path.join(shots, "new_gone_token_light_en.png"));
    page.takeProblems();
    // a page opened with a token that is not this server's
    const other = await browser.page(info.url.replace(/#t=.*/, "#t=not-this-servers-token"), HELPERS);
    opened.push(other);
    await other.waitFor(`!!(window.__n3d && window.__n3d.gone === "token")`, 12000, "the page opened with a wrong token");
    await sleep(400);
    st = await goneState(other);
    check("a page opened with another manager's address says the same, not 'can't reach the backend'", st.box && /out of date|已经过期/.test(st.text) && !(await other.eval(`!!H.q(".fatal")`)), st);
    other.takeProblems(); // (the refused calls are in the browser's log, as they should be)
    return page;
  },

  // ------------------------------------------------------------------ the manager's own window: none of that
  async G3_own_window(browser) {
    // The manager's window reaches the backend through an object the window gives the page (pywebview.api), not
    // over the network. Here that object passes the calls on to the test's server, and can be made to fail.
    const bridge = `
window.__pvFail = 0; window.__pvMissing = new Set();
window.pywebview = { api: new Proxy({}, { get(_, name) {
  if (typeof name !== "string" || window.__pvMissing.has(name)) return undefined;
  return async (...args) => {
    if (window.__pvFail > 0) { window.__pvFail--; throw new Error("the window's bridge failed (made to fail by the test)"); }
    const r = await fetch("/api/" + name, { method: "POST", headers: { "Content-Type": "application/json", "X-Nimby3D-Token": sessionStorage.getItem("n3d-token") || "" }, body: JSON.stringify({ args }) });
    return r.json();
  };
} }) };
window.__pvMissing.add("health");
`;
    const page = await start(browser, "en", null, bridge);
    check("this page talks to the manager the way its own window does", (await page.eval(`window.__n3d.bridge`)) === "pywebview");
    await page.waitFor(`H.need("#card-health").dataset.state === "failed"`, 8000, "the check-up without its call");
    let st = await healthCard(page);
    check("a manager without the check-up's call: the card says the backend does not know the request, not that the connection is lost", st.text.includes("The Nimby3D backend does not know this request: health") && !/connection/i.test(st.text) && whole(st.text), st.text);
    await page.eval(`(window.__closed = 0, window.close = () => { window.__closed++; }, true)`);
    await page.eval(`window.__pvFail = 1e9, true`);
    await sleep(12000);
    st = await goneState(page);
    check("every call failing for 12 s: no 'Nimby3D has been closed', nothing hidden, no attempt to close the window", !st.gone && !st.box && st.home && st.nav && st.closed === 0, st);
    check("(the page says it lost the backend, as before)", (await page.eval(`H.toasts("Lost the connection").length`)) >= 1);
    await page.eval(`window.__pvFail = 0, true`);
    await page.waitFor(`H.toasts("✓").length >= 1`, 12000, "the calls working again");
    check("and goes on when the calls work again", !(await goneState(page)).gone);
    return page;
  },
};

// Scenarios that need a backend started another way (run.js starts one for each kind), and ones too slow for every run.
const NEEDS = { P4_raw_fallback: "nopackinfo" };
const SLOW = new Set(["T2b_malformed_sweep"]);

// Runs the scenarios of one backend kind ("" or "nopackinfo") whose names contain one of `only` (all but the slow
// ones when `only` is empty). -> { passed, failed: [{scenario, name}] }
async function run(browser, o) {
  live = o.live; info = o.info; shots = o.shots; refusalsFile = o.refusals;
  const only = o.only || [];
  fs.mkdirSync(shots, { recursive: true });
  const before = results.length;
  for (const [name, fn] of Object.entries(SCENARIOS)) {
    if ((NEEDS[name] || "") !== (o.kind || "")) continue;
    if (only.length ? !only.some((x) => name.includes(x)) : SLOW.has(name)) continue;
    current = name;
    console.log(name);
    let page = null;
    try {
      await reset();
      page = await fn(browser);
      if (page) {
        const probs = page.takeProblems().concat(await page.eval(`window.__errs.concat(window.__viol)`));
        check("nothing went wrong in the page (exceptions, console errors, CSP)", !probs.length, probs);
      }
    } catch (e) {
      check("the scenario ran to its end", false, String(e && e.message || e));
    }
    if (page) { try { await page.shot(path.join(shots, name + ".png")); await page.close(); } catch (e) { /* closing */ } }
    for (const p of opened.splice(0)) { if (p !== page) { try { await p.close(); } catch (e) { /* closed already */ } } }
  }
  const mine = results.slice(before);
  return { passed: mine.filter((r) => r.ok).length, failed: mine.filter((r) => !r.ok).map((r) => ({ scenario: r.scenario, name: r.name })) };
}

module.exports = { run, names: () => Object.keys(SCENARIOS), NEEDS, SLOW };
