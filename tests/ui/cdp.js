// A small DevTools-protocol client for headless Chrome (node's own WebSocket, no packages), for the page's tests.
const { spawn, spawnSync } = require("child_process");
const fs = require("fs");
const path = require("path");

const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

// The browser to drive: N3D_UI_BROWSER when set, else Chrome (or Chromium) where it is usually installed.
function findBrowser() {
  const named = process.env.N3D_UI_BROWSER;
  const env = process.env;
  const usual = process.platform === "win32"
    ? [env.ProgramFiles, env["ProgramFiles(x86)"], env.LOCALAPPDATA].filter(Boolean).map((base) => path.join(base, "Google", "Chrome", "Application", "chrome.exe"))
    : process.platform === "darwin"
      ? ["/Applications/Google Chrome.app/Contents/MacOS/Google Chrome", "/Applications/Chromium.app/Contents/MacOS/Chromium"]
      : ["/usr/bin/google-chrome", "/usr/bin/google-chrome-stable", "/usr/bin/chromium", "/usr/bin/chromium-browser"];
  const exe = named || usual.find((p) => fs.existsSync(p));
  if (!exe) throw new Error("no Chrome found (looked in " + usual.join(", ") + "): set N3D_UI_BROWSER to a Chrome or Chromium executable");
  // Never Microsoft Edge on Windows: every headless Edge run leaves "tab proxy" entries in Explorer's Alt+Tab list
  // that cannot be opened and stay until Explorer restarts (they pile up, one or more a run). Headless Chrome
  // leaves none.
  if (process.platform === "win32" && /msedge/i.test(path.basename(exe))) {
    throw new Error("Microsoft Edge is not started headless here (each run litters Explorer's Alt+Tab list): use Chrome, " + exe);
  }
  return exe;
}

function describe(d) {
  if (!d) return "?";
  const ex = d.exception || {};
  const where = (d.url || "").split("/").pop() + ":" + d.lineNumber + ":" + d.columnNumber;
  return (ex.description || ex.value || d.text || "?") + " @ " + where;
}

class Page {
  constructor(cdp, sessionId, targetId) {
    this.cdp = cdp; this.sessionId = sessionId; this.targetId = targetId; this.problems = [];
    cdp.handlers.push((m) => { if (m.sessionId === sessionId) this.onEvent(m); });
  }
  onEvent(m) {
    const p = m.params || {};
    if (m.method === "Runtime.exceptionThrown") this.problems.push("exception: " + describe(p.exceptionDetails));
    else if (m.method === "Runtime.consoleAPICalled" && ["error", "warning", "assert"].includes(p.type)) {
      this.problems.push("console." + p.type + ": " + (p.args || []).map((a) => (a.value !== undefined ? String(a.value) : a.description || a.type)).join(" "));
    } else if (m.method === "Log.entryAdded" && ["error", "warning"].includes(p.entry.level)) {
      this.problems.push("log." + p.entry.level + " [" + p.entry.source + "]: " + p.entry.text + (p.entry.url ? " <" + p.entry.url.replace(/#.*/, "") + ">" : ""));
    }
  }
  S(method, params) { return this.cdp.send(method, params || {}, this.sessionId); }
  async eval(expr) {
    const r = await this.S("Runtime.evaluate", { expression: expr, awaitPromise: true, returnByValue: true, userGesture: true });
    if (r.exceptionDetails) throw new Error("eval failed: " + describe(r.exceptionDetails) + "\n  in: " + expr.slice(0, 300));
    return r.result.value;
  }
  async waitFor(expr, ms, what) {
    const end = Date.now() + (ms || 10000);
    for (;;) {
      if (await this.eval(expr)) return true;
      if (Date.now() > end) throw new Error("timed out waiting for " + (what || expr));
      await sleep(80);
    }
  }
  // the size of the page's window (the manager's own window is at least 900 x 600)
  size(width, height) { return this.S("Emulation.setDeviceMetricsOverride", { width, height, deviceScaleFactor: 1, mobile: false }); }
  async shot(file) {
    const r = await this.S("Page.captureScreenshot", { format: "png" });
    fs.mkdirSync(path.dirname(file), { recursive: true });
    fs.writeFileSync(file, Buffer.from(r.data, "base64"));
  }
  // one element alone, scrolled into view first (null when it is not there or not shown)
  async shotOf(selector, file, pad) {
    const box = await this.eval(`(() => { const el = document.querySelector(${JSON.stringify(selector)}); if (!el) return null; el.scrollIntoView({ block: "center" });
      const r = el.getBoundingClientRect(); return r.width && r.height ? { x: r.left + window.scrollX, y: r.top + window.scrollY, width: r.width, height: r.height } : null; })()`);
    if (!box) return null;
    const p = pad === undefined ? 12 : pad;
    const clip = { x: Math.max(0, box.x - p), y: Math.max(0, box.y - p), width: box.width + 2 * p, height: box.height + 2 * p, scale: 1 };
    const r = await this.S("Page.captureScreenshot", { format: "png", clip, captureBeyondViewport: true });
    fs.mkdirSync(path.dirname(file), { recursive: true });
    fs.writeFileSync(file, Buffer.from(r.data, "base64"));
    return file;
  }
  takeProblems() { const p = this.problems; this.problems = []; return p; }
  async close() { await this.cdp.send("Target.closeTarget", { targetId: this.targetId }); }
}

class Browser {
  constructor(proc, ws) {
    this.proc = proc; this.ws = ws; this.id = 0; this.pending = new Map(); this.handlers = [];
    ws.addEventListener("message", (ev) => {
      const m = JSON.parse(ev.data);
      if (m.id) {
        const p = this.pending.get(m.id);
        this.pending.delete(m.id);
        if (!p) return;
        if (m.error) p.reject(new Error(m.error.message + " (" + p.method + ")")); else p.resolve(m.result);
      } else this.handlers.forEach((h) => h(m));
    });
  }
  send(method, params, sessionId) {
    const id = ++this.id;
    const msg = { id, method, params: params || {} };
    if (sessionId) msg.sessionId = sessionId;
    return new Promise((resolve, reject) => { this.pending.set(id, { resolve, reject, method }); this.ws.send(JSON.stringify(msg)); });
  }
  // a new tab; `early` is a script run in every document of it before the page's own
  async page(url, early) {
    const { targetId } = await this.send("Target.createTarget", { url: "about:blank" });
    const { sessionId } = await this.send("Target.attachToTarget", { targetId, flatten: true });
    const page = new Page(this, sessionId, targetId);
    await page.S("Page.enable"); await page.S("Runtime.enable"); await page.S("Log.enable");
    await page.size(1280, 900);
    if (early) await page.S("Page.addScriptToEvaluateOnNewDocument", { source: early });
    if (url) await page.S("Page.navigate", { url });
    return page;
  }
  async close() {
    try { await Promise.race([this.send("Browser.close"), sleep(3000)]); } catch (e) { /* closing */ }
    const end = Date.now() + 5000;
    while (this.proc.exitCode === null && Date.now() < end) await sleep(100);
    if (this.proc.exitCode === null) {
      if (process.platform === "win32") spawnSync("taskkill", ["/PID", String(this.proc.pid), "/T", "/F"]);
      else this.proc.kill("SIGKILL");
    }
    for (let i = 0; i < 20 && this.profileDir; i++) { try { fs.rmSync(this.profileDir, { recursive: true, force: true }); break; } catch (e) { await sleep(250); } }
  }
}

// Chrome, headless, with a profile folder of its own (made empty first, removed when the browser is closed). It
// reaches this machine only: every name but this machine's resolves to nothing, and whatever is not for this
// machine goes to a proxy that is not there.
async function launch(profileDir, extra) {
  const exe = findBrowser();
  fs.rmSync(profileDir, { recursive: true, force: true });
  fs.mkdirSync(profileDir, { recursive: true });
  const args = ["--headless=new", "--remote-debugging-port=0", "--user-data-dir=" + profileDir, "--no-first-run", "--no-default-browser-check",
    "--disable-component-update", "--disable-background-networking", "--disable-sync", "--disable-extensions", "--disable-default-apps",
    "--host-resolver-rules=MAP * ~NOTFOUND , EXCLUDE 127.0.0.1 , EXCLUDE localhost", "--proxy-server=127.0.0.1:9",
    "--mute-audio", "--window-size=1280,900", "--lang=en-US"].concat(extra || [], ["about:blank"]);
  const proc = spawn(exe, args, { stdio: ["ignore", "ignore", "pipe"] });
  const wsUrl = await new Promise((resolve, reject) => {
    let buf = "";
    const timer = setTimeout(() => reject(new Error("the browser did not report its DevTools address: " + buf.slice(0, 500))), 30000);
    proc.stderr.on("data", (d) => {
      buf += d;
      const m = buf.match(/DevTools listening on (ws:\/\/\S+)/);
      if (m) { clearTimeout(timer); resolve(m[1]); }
    });
    proc.on("exit", (c) => { clearTimeout(timer); reject(new Error("the browser exited early (" + c + "): " + buf.slice(0, 500))); });
  });
  const ws = new WebSocket(wsUrl);
  await new Promise((resolve, reject) => { ws.addEventListener("open", resolve); ws.addEventListener("error", () => reject(new Error("no DevTools connection"))); });
  const browser = new Browser(proc, ws);
  browser.profileDir = profileDir;
  return browser;
}

// Run in the page before its own scripts: collects what goes wrong, and can hold chosen API calls back.
const EARLY = `
window.__viol = [];
document.addEventListener("securitypolicyviolation", (e) => window.__viol.push(e.violatedDirective + " <- " + (e.blockedURI || "inline") + " @" + (e.sourceFile || "").split("/").pop() + ":" + e.lineNumber));
window.__errs = [];
window.addEventListener("error", (e) => window.__errs.push("error: " + e.message + " @" + (e.filename || "").split("/").pop() + ":" + e.lineno));
window.addEventListener("unhandledrejection", (e) => window.__errs.push("rejection: " + ((e.reason && (e.reason.stack || e.reason.message)) || e.reason)));
window.__hold = {};   // key -> a call whose address or body contains the key waits until __release(key)
window.__stub = {};   // key -> async (what) => the reply, without asking the backend
window.__mock = {};   // key -> (reply, what) => the reply to give instead of the backend's
window.__fail = {};   // key -> how many such calls still fail as if the backend were gone
window.__deny = {};   // key -> the HTTP status such calls get instead of an answer (401: the token is not this
                      // server's; 404: the server has no such call)
window.__calls = [];
{
  const real = window.fetch.bind(window);
  const json = (o, status) => new Response(JSON.stringify(o), { status: status || 200, headers: { "Content-Type": "application/json" } });
  window.fetch = async (url, opts) => {
    const body = opts && typeof opts.body === "string" ? opts.body : "";
    const what = String(url) + " " + body;
    window.__calls.push(what);
    for (const key of Object.keys(window.__hold)) {
      if (what.includes(key)) { const h = window.__hold[key]; h.seen++; await h.promise; }
    }
    for (const key of Object.keys(window.__fail)) {
      if (what.includes(key) && window.__fail[key] > 0) { window.__fail[key]--; throw new TypeError("Failed to fetch (made to fail by the test)"); }
    }
    for (const key of Object.keys(window.__deny)) {
      if (what.includes(key)) return json({ ok: false, error: { 401: "token", 404: "no_such_call" }[window.__deny[key]] || "forbidden" }, window.__deny[key]);
    }
    for (const key of Object.keys(window.__stub)) {
      if (what.includes(key)) return json(await window.__stub[key](what));
    }
    const res = await real(url, opts);
    for (const key of Object.keys(window.__mock)) {
      if (what.includes(key)) return json(window.__mock[key](await res.clone().json(), what), res.status);
    }
    return res;
  };
}
window.__count = (key) => window.__calls.filter((c) => c.includes(key)).length;
window.__lastCall = (key) => { const c = window.__calls.filter((x) => x.includes(key)); return c.length ? c[c.length - 1] : null; };
// hold back every API call whose address or body contains the key, until __release(key)
window.__holdCall = (key) => { let release; const promise = new Promise((r) => { release = r; }); window.__hold[key] = { promise, release, seen: 0 }; };
window.__held = (key) => (window.__hold[key] ? window.__hold[key].seen : -1);
window.__release = (key) => { const h = window.__hold[key]; delete window.__hold[key]; if (h) h.release(); };
`;

module.exports = { launch, sleep, EARLY, findBrowser };
