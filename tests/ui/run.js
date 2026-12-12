// The page's browser-driven tests in one go: headless Chrome (cdp.js) against the manager's server on fake folders
// (fake_backend.py). Nothing outside the work folder is written, nothing is asked of the network, no window opens.
//
//   node tests/ui/run.js                      every view in both languages, then every scenario but the slow ones
//   node tests/ui/run.js H_ U_                only the scenarios whose names contain one of these
//   node tests/ui/run.js --pages              only the views
//   node tests/ui/run.js T2b_malformed_sweep  a slow scenario runs when it is named
//
//   --work <folder>    where the fake folders and the browser's profile (both made anew at each run) and the
//                      pictures go (default: N3D_UI_WORK, else n3d_ui_tests in the system's temporary folder)
//   --shots <folder>   where the pictures go instead (default: <work>/shots)
//   --list             the scenarios' names
//
// N3D_UI_BROWSER: the Chrome to use (default: where Chrome is usually installed; Microsoft Edge is refused on
// Windows, see cdp.js). N3D_UI_PYTHON: the Python that runs the backend (default: python). VERBOSE=1: every detail.
// The exit code is 1 when anything failed. (The pure helpers need no browser: node tests/ui/helpers_test.js.)
const fs = require("fs");
const os = require("os");
const path = require("path");
const { spawn, spawnSync } = require("child_process");
const { launch, sleep, findBrowser } = require("./cdp.js");
const scenarios = require("./scenarios.js");
const pages = require("./pages.js");

const args = process.argv.slice(2);
const take = (flag) => { const i = args.indexOf(flag); if (i < 0) return null; const v = args[i + 1]; args.splice(i, 2); return v || null; };
const has = (flag) => { const i = args.indexOf(flag); if (i < 0) return false; args.splice(i, 1); return true; };
const work = path.resolve(take("--work") || process.env.N3D_UI_WORK || path.join(os.tmpdir(), "n3d_ui_tests"));
const shots = path.resolve(take("--shots") || path.join(work, "shots"));
const onlyPages = has("--pages");
if (has("--list")) { console.log(scenarios.names().join("\n")); process.exit(0); }
const only = args.filter((a) => !a.startsWith("--"));
const python = process.env.N3D_UI_PYTHON || "python";
const here = __dirname;

const servers = [];
// The manager's server on fake folders under `folder`; -> what it wrote to server.json ({url, token, port, pid}).
async function startBackend(folder, flags) {
  const file = path.join(folder, "server.json");
  fs.rmSync(file, { force: true }); // (one left by a run before is not this server's)
  const log = fs.openSync(path.join(work, path.basename(folder) + ".log"), "w");
  const proc = spawn(python, ["-B", path.join(here, "fake_backend.py"), folder].concat(flags || []), { stdio: ["ignore", log, log], windowsHide: true });
  const server = { proc, folder, log };
  servers.push(server);
  for (let i = 0; i < 240; i++) {
    if (proc.exitCode !== null) throw new Error("the backend stopped at once (exit " + proc.exitCode + "): see " + path.join(work, path.basename(folder) + ".log"));
    if (fs.existsSync(file)) { try { return JSON.parse(fs.readFileSync(file, "utf8")); } catch (e) { /* being written */ } }
    await sleep(250);
  }
  throw new Error("the backend did not start within a minute");
}
async function stopBackends() {
  for (const s of servers.splice(0)) {
    try { fs.writeFileSync(path.join(s.folder, "stop"), ""); } catch (e) { /* the folder is gone */ }
    for (let i = 0; i < 40 && s.proc.exitCode === null; i++) await sleep(250);
    if (s.proc.exitCode === null) s.proc.kill();
    try { fs.closeSync(s.log); } catch (e) { /* closed */ }
  }
}

(async () => {
  findBrowser(); // (fails here, before anything is started, when there is no browser to use)
  fs.mkdirSync(work, { recursive: true });
  const wanted = scenarios.names().filter((n) => (only.length ? only.some((x) => n.includes(x)) : !scenarios.SLOW.has(n)));
  if (only.length && !wanted.length) { console.error("no scenario's name contains " + only.join(" or ") + " (--list names them)"); process.exit(2); }
  const kinds = onlyPages ? [] : Array.from(new Set(wanted.map((n) => scenarios.NEEDS[n] || "")));
  const failed = [];
  let passed = 0, browser = null;
  const add = (r) => { passed += r.passed; failed.push(...r.failed); };
  try {
    let refusals = "";
    if (kinds.includes("")) { // the backend's real refusals, for the scenarios that show them
      const dir = path.join(work, "refusals");
      const r = spawnSync(python, ["-B", path.join(here, "capture_refusals.py"), dir], { encoding: "utf8", windowsHide: true });
      if (r.status !== 0) throw new Error("capture_refusals.py failed:\n" + (r.stdout || "") + (r.stderr || ""));
      refusals = path.join(dir, "refusals.json");
    }
    browser = await launch(path.join(work, "chrome_profile"));
    if (onlyPages || !only.length) {
      const live = path.join(work, "live_pages");
      add(await pages.run(browser, { info: await startBackend(live), shots }));
      await stopBackends();
    }
    for (const kind of kinds) {
      const live = path.join(work, kind ? "live_" + kind : "live");
      const info = await startBackend(live, kind ? [kind] : []);
      add(await scenarios.run(browser, { kind, live, info, shots, refusals, only }));
      await stopBackends();
    }
  } finally {
    if (browser) await browser.close();
    await stopBackends();
  }
  console.log(`\n${passed} passed, ${failed.length} failed`);
  failed.forEach((f) => console.log("  FAILED " + f.scenario + ": " + f.name));
  console.log("pictures: " + shots);
  process.exit(failed.length ? 1 : 0);
})().catch(async (e) => { console.error("THE RUN FAILED", e); await stopBackends(); process.exit(2); });
