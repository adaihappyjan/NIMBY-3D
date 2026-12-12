// Every view of the manager's page in both languages: does it mount, does anything go wrong (exceptions, console
// errors, the Content-Security-Policy), is any text left raw ({placeholder}, "undefined", "NaN"). Started by run.js.
const path = require("path");
const { sleep, EARLY } = require("./cdp.js");

// -> { passed, failed: [{scenario, name}] }; a picture of each view goes to o.shots as <lang>_<view>.png
async function run(browser, o) {
  const failed = [];
  let passed = 0;
  for (const lang of ["en", "zh"]) {
    const page = await browser.page(o.info.url, EARLY);
    await page.waitFor("!!(window.__n3d && window.__n3d.state)", 20000, "the page to start");
    await page.eval(`document.querySelector('[data-lang="${lang}"]').click()`);
    await page.waitFor(`window.__n3d.lang === "${lang}"`, 5000, "the language");
    await sleep(600);
    const views = await page.eval(`Array.from(document.querySelectorAll("#nav [data-view]")).map((b) => b.dataset.view)`);
    console.log(`[${lang}] views: ${views.join(", ")}; csp meta: ${await page.eval(`!!document.querySelector('meta[http-equiv="Content-Security-Policy"]')`)}`);
    for (const v of views) {
      await page.eval(`document.querySelector('#nav [data-view="${v}"]').click()`);
      await sleep(v.includes("train") ? 6000 : 2500);
      const r = await page.eval(`(() => {
        const root = Array.from(document.querySelectorAll("main > .view")).find((e) => !e.hidden);
        const text = root ? root.innerText : "";
        const lines = text.split("\\n").map((x) => x.trim()).filter(Boolean);
        return { id: root ? root.id : null, chars: text.length, nodes: root ? root.querySelectorAll("*").length : 0,
          raw: Array.from(new Set(document.body.innerText.match(/\\{\\w+\\}|\\bundefined\\b|\\bNaN\\b/g) || [])),
          ascii: lines.filter((l) => l.length >= 28 && /^[\\x20-\\x7e]+$/.test(l) && /[a-z] [a-z]/.test(l)).slice(0, 12),
          viol: window.__viol.splice(0), errs: window.__errs.splice(0), toasts: Array.from(document.querySelectorAll(".toast")).map((t) => t.innerText) };
      })()`);
      const problems = page.takeProblems();
      const ok = r.id && r.chars > 40 && !r.raw.length && !r.viol.length && !r.errs.length && !problems.length;
      if (ok) passed++; else failed.push({ scenario: "pages", name: `[${lang}] ${v}` });
      console.log(`  ${ok ? "ok  " : "FAIL"} [${lang}] ${v}: root=${r.id} chars=${r.chars} nodes=${r.nodes}`
        + (r.raw.length ? " raw=" + JSON.stringify(r.raw) : "") + (r.viol.length ? " csp=" + JSON.stringify(r.viol) : "")
        + (r.errs.length ? " errs=" + JSON.stringify(r.errs) : "") + (problems.length ? " devtools=" + JSON.stringify(problems) : "")
        + (r.toasts.length ? " toasts=" + JSON.stringify(r.toasts) : ""));
      if (lang === "zh" && r.ascii.length && process.env.VERBOSE) console.log(`       english-looking lines: ${JSON.stringify(r.ascii)}`);
      await page.shot(path.join(o.shots, `${lang}_${v}.png`));
    }
    await page.close();
  }
  return { passed, failed };
}

module.exports = { run };
