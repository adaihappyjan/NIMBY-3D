// Pure helpers of the manager's page, cut out of its source files and run in node (no browser, no backend).
// usage: node tests/ui/helpers_test.js [ui folder] [refusals.json, as capture_refusals.py writes it]
// (the ui folder: manager/ui of this tree when none is given)
const fs = require("fs");
const path = require("path");
const ui = process.argv[2] || path.join(__dirname, "..", "..", "manager", "ui");
let failed = 0, passed = 0;
const same = (a, b) => JSON.stringify(a) === JSON.stringify(b);
function check(name, got, want) {
  if (same(got, want)) { passed++; return; }
  failed++;
  console.log("FAIL " + name + ": got " + JSON.stringify(got) + ", want " + JSON.stringify(want));
}
function cut(src, from, to, file) {
  const a = src.indexOf(from);
  if (a < 0) throw new Error(file + ": start marker not found: " + from);
  const b = src.indexOf(to, a);
  if (b < 0) throw new Error(file + ": end marker not found: " + to);
  return src.slice(a, b);
}

// ---------------------------------------------------------------- train_editor.js: parseNum, parseList, say
const te = fs.readFileSync(path.join(ui, "train_editor.js"), "utf8");
const numbers = cut(te, "  const POINT_NUMBER", "  // linear RGB", "train_editor.js");
const sayCode = cut(te, "  const say = (x) => {", "  async function api(", "train_editor.js");
const T = new Function("getLang", "const lang = () => getLang();\n" + numbers + sayCode + "\nreturn { parseNum, parseList, say, keepNotes, notesOf };");
let teLang = "en";
const { parseNum, parseList, say, keepNotes, notesOf } = T(() => teLang);

const nums = [
  ["2.5", 2.5], ["2,5", 2.5], ["-1,5", -1.5], ["+2.5", 2.5], [" 3 ", 3], ["0,125", 0.125], ["12,5", 12.5],
  ["1,2345", 1.2345], ["1234,567", 1234.567], ["2.", 2], ["2,", 2], [".5", 0.5], ["1e3", 1000], ["1.5e-2", 0.015],
  // could group thousands: not guessed
  ["1,234", null], ["12,500", null], ["999,000", null], ["-1,234", null],
  // not numbers
  ["", null], [",", null], ["1.234,5", null], ["1,2,3", null], ["abc", null], ["1 2", null], ["--1", null], ["1,5e3", null], ["Infinity", null], ["0x10", null],
];
for (const [text, want] of nums) check("parseNum(" + JSON.stringify(text) + ")", parseNum(text), want);

const lists = [
  ["", []], ["   ", []], ["3", [3]], ["1, 2, 3", [1, 2, 3]], ["1 2 3", [1, 2, 3]], ["1,2,3", [1, 2, 3]], ["1;2;3", [1, 2, 3]],
  ["1.5, 2.5", [1.5, 2.5]], ["1.5 2.5", [1.5, 2.5]], ["-4.2, 0, 4.2", [-4.2, 0, 4.2]], ["1,-2", [1, -2]], ["1,,2", [1, 2]],
  ["1, 2, 3,", [1, 2, 3]], ["1,2,3,", [1, 2, 3]], [" 1 ,2 ", [1, 2]], ["1\t2\n3", [1, 2, 3]],
  // decimal commas: only with ';' or spaces between the items
  ["7,5; 2,5", [7.5, 2.5]], ["7,5;2,5", [7.5, 2.5]], ["7,5 2,5", [7.5, 2.5]], ["-7,5 0 7,5", [-7.5, 0, 7.5]], ["7,5 2", [7.5, 2]],
  ["1, 2; 3", [1, 2, 3]], ["1,2; 3", [1.2, 3]],
  // one item with a comma and nothing else: two numbers, as the commas of "1,2,3" (shown back as "7, 5")
  ["7,5", [7, 5]], ["1,234", [1, 234]],
  // both kinds of comma: neither reading is taken
  ["1,5, 2,5", null], ["1, 2,5, 3", null], ["1,2, 3", null],
  // an item that could be thousands, or is no number
  ["1,234 5", null], ["1,234; 5", null], ["1, x", null], ["1 2a", null], ["1.2.3", null],
];
for (const [text, want] of lists) check("parseList(" + JSON.stringify(text) + ")", parseList(text), want);
// what is shown back is read the same again
for (const [text, want] of lists) {
  if (!want) continue;
  check("round trip of " + JSON.stringify(text), parseList(want.join(", ")), want);
}

teLang = "en";
check("say string en", say("plain"), "plain");
check("say pair en", say({ en: "E", zh: "Z" }), "E");
check("say pair with path en", say({ path: "a.b", en: "E", zh: "Z" }), "E");
check("say only zh, en page", say({ zh: "Z" }), "Z");
check("say null", say(null), "");
check("say undefined", say(undefined), "");
check("say number", say(5), "5");
check("say empty object", say({}), "");
teLang = "zh";
check("say string zh", say("plain"), "plain");
check("say pair zh", say({ en: "E", zh: "Z" }), "Z");
check("say only en, zh page", say({ en: "E" }), "E");
check("say empty zh falls back", say({ en: "E", zh: "" }), "E");

// what was said when a spec was loaded: kept with the spec while its import.lods are what was loaded
{
  const spec = { unit_id: "a", import: { lods: [null, "C:/m/nimby3d/b.glb", null] } };
  check("keepNotes: none", keepNotes(spec, []), 0);
  check("notesOf: none kept", notesOf(spec), []);
  check("keepNotes: two pairs", keepNotes(spec, [{ en: "E1", zh: "Z1" }, { path: "import.lods", en: "E2", zh: "Z2" }]), 2);
  check("notesOf: both, each with the field's path", notesOf(spec), [{ path: "import.lods", en: "E1", zh: "Z1" }, { path: "import.lods", en: "E2", zh: "Z2" }]);
  spec.label = "another label";
  check("notesOf: still there after another field changed", notesOf(spec).length, 2);
  const was = spec.import.lods[0];
  spec.import.lods[0] = "C:/chosen.glb";
  check("notesOf: gone once import.lods changed", notesOf(spec), []);
  spec.import.lods[0] = was;
  check("notesOf: back when import.lods are as loaded again", notesOf(spec).length, 2);
  spec.import = "nonsense";
  check("notesOf: a spec whose import is no object", notesOf(spec), []);
  check("keepNotes: a plain string", keepNotes(spec, ["plain"]), 1);
  check("notesOf: the string as a sentence with the path", notesOf(spec), [{ path: "import.lods", en: "plain" }]);
  check("keepNotes: nothing to keep them with", keepNotes(null, [{ en: "E" }]), 0);
  check("keepNotes: not a list", keepNotes({}, "x"), 0);
  check("notesOf: null", notesOf(null), []);
  check("notesOf: another spec", notesOf({ unit_id: "a" }), []);
}

// ---------------------------------------------------------------- app.js: t, complete, errText
const app = fs.readFileSync(path.join(ui, "app.js"), "utf8");
const i18n = cut(app, "  const I18N = {", "\n  // ---", "app.js");
const tr = cut(app, "  const PLACEHOLDER", "  const tHtml", "app.js");
const et = cut(app, "  function errText(res) {", "\n  // ---", "app.js");
const A = new Function(i18n + "\nlet lang = 'en';\n" + tr + et + "\nreturn { t, complete, errText, I18N, setLang: (l) => { lang = l; } };")();

// no text of either language may come out with a raw {placeholder}, whatever the parameters
for (const l of ["en", "zh"]) {
  A.setLang(l);
  let raw = 0;
  for (const key of Object.keys(A.I18N[l])) {
    for (const p of [undefined, null, {}, { name: null }, { name: undefined }]) {
      if (/\{\w+\}/.test(A.t(key, p))) { raw++; console.log("raw placeholder in " + l + " " + key + ": " + A.t(key, p)); }
    }
  }
  check("raw placeholders, " + l, raw, 0);
}
A.setLang("en");
check("t unknown key", A.t("no.such.key"), "no.such.key");
check("t fills", A.t("err.bad_log", { name: "x.log" }), "There is no such log: x.log");
check("t missing parameter", A.t("err.bad_log", {}), "There is no such log: ");
check("complete yes", A.complete("err.bad_log", { name: "a" }), true);
check("complete no", A.complete("err.bad_log", {}), false);
check("complete null value", A.complete("err.bad_log", { name: null }), false);
check("complete unknown key", A.complete("err.nope", {}), false);
check("complete zero is a value", A.complete("err.bad_log", { name: 0 }), true);

// errText: code text when complete; else the backend's sentence; never a raw placeholder
const reply = (o) => Object.assign({ ok: false }, o);
check("errText en, complete", A.errText(reply({ error: "bad_log", message: "no such log", params: { name: "a.log" } })), "There is no such log: a.log");
check("errText en, parameter missing -> message", A.errText(reply({ error: "bad_log", message: "no such log", params: {} })), "no such log");
check("errText en, no params -> message", A.errText(reply({ error: "bad_log", message: "no such log" })), "no such log");
check("errText en, unknown code -> message", A.errText(reply({ error: "page_error", message: "the spec has errors" })).includes("the spec has errors"), true);
check("errText en, unknown code, nothing else", A.errText(reply({ error: "zzz_code" })), "zzz_code");
check("errText en, watch_stopped", A.errText(reply({ error: "watch_stopped", message: "x" })), "Auto-sync was stopped.");
check("errText en, bad_pref", A.errText(reply({ error: "bad_pref", message: "x", params: { key: "lang" } })), "This preference could not be saved: lang");
check("errText en, bad_key", A.errText(reply({ error: "bad_key", message: "x", params: { key: "a b" } })), "Not a valid key for nimby3d.ini: a b");
A.setLang("zh");
check("errText zh, complete", A.errText(reply({ error: "bad_log", message: "no such log", params: { name: "a.log" } })), "没有这个日志：a.log");
check("errText zh, message_zh, code without text", A.errText(reply({ error: "zzz_code", message: "english", message_zh: "中文句子" })), "中文句子");
check("errText zh, no message_zh, code without text", A.errText(reply({ error: "zzz_code", message: "english" })), "english");
check("errText zh, parameter missing, message_zh", A.errText(reply({ error: "bad_log", message: "english", message_zh: "中文", params: {} })), "中文");
check("errText zh, parameter missing, no sentence at all", /\{\w+\}/.test(A.errText(reply({ error: "bad_log" }))), false);
const pe = A.errText(reply({ error: "page_error", message: "english sentence", message_zh: "中文句子" }));
check("errText zh, page_error shows message_zh", pe.includes("中文句子") && !pe.includes("english sentence"), true);
A.setLang("en");
const pe2 = A.errText(reply({ error: "page_error", message: "english sentence", message_zh: "中文句子" }));
check("errText en, page_error shows message", pe2.includes("english sentence") && !pe2.includes("中文句子"), true);
// bad_profile / bad_option and the like with parameters that do not match the text
for (const l of ["en", "zh"]) {
  A.setLang(l);
  for (const code of ["bad_profile", "bad_option", "bad_value", "bad_request", "no_pack", "pack_error"]) {
    for (const params of [undefined, {}, { name: "x" }, { profile: "HIGH" }, { option: "o", value: "v" }]) {
      const text = A.errText(reply({ error: code, message: "the backend's sentence", params }));
      if (/\{\w+\}/.test(text) || !text) { failed++; console.log("FAIL errText " + l + " " + code + " " + JSON.stringify(params) + ": " + text); } else passed++;
    }
  }
}
check("errText offline", typeof A.errText(null), "string");

// the backend's newer refusal codes, with the parameters it sends (the real replies when a refusals.json is given)
const real = process.argv[3] ? JSON.parse(fs.readFileSync(process.argv[3], "utf8")) : null;
const pick = (name, made) => (real && real[name]) || made;
const newer = [
  ["record_unreadable", pick("record_unreadable", reply({ error: "record_unreadable", message: "the install record (nimby3d_install.json) in the game folder cannot be read, so nothing was changed.", params: { name: "nimby3d_install.json", path: "C:\\game\\nimby3d_install.json" } })),
    "The install record (nimby3d_install.json) in the game folder cannot be read, so nothing was changed. Try again; if the file is damaged, delete it yourself (Nimby3D then no longer knows which files it put there).",
    "游戏文件夹里的安装记录（nimby3d_install.json）无法读取，所以什么都没有改动。请再试一次；如果这个文件已经损坏，请自己把它删掉（之后 Nimby3D 就不再知道哪些文件是它放进去的）。"],
  ["holds_packs_folder", pick("holds_packs_folder", reply({ error: "holds_packs_folder", message: "outer_pack is not a pack: the shader packs folder itself is inside it", params: { name: "outer_pack" } })),
    "outer_pack is not a pack: the shader packs folder itself is inside it.", "outer_pack 不是光影包：光影包文件夹本身就在它里面。"],
  ["pack_too_big", pick("pack_too_big", reply({ error: "pack_too_big", message: "huge_pack.zip is too large to be a shader pack (more than 4 GB or 20000 files)", params: { name: "huge_pack.zip", gb: 4, files: 20000 } })),
    "huge_pack.zip is too large to be a shader pack (more than 4 GB or 20000 files).", "huge_pack.zip 太大，不会是光影包（超过 4 GB 或 20000 个文件）。"],
  ["bad_pack", pick("bad_pack 'NUL'", reply({ error: "bad_pack", message: "not a pack name: NUL", params: { name: "NUL" } })), "Not a pack name: NUL", "不是光影包的名字：NUL"],
  ["bad_pack", pick("bad_pack 'abc.'", reply({ error: "bad_pack", message: "not a pack name: abc.", params: { name: "abc." } })), "Not a pack name: abc.", "不是光影包的名字：abc."],
  ["bad_profile", pick("bad_profile (not one of the pack's)", reply({ error: "bad_profile", message: "the pack has no profile NO_SUCH_PROFILE", params: { name: "NO_SUCH_PROFILE" } })),
    "The pack has no profile NO_SUCH_PROFILE.", "这个光影包没有这个预设：NO_SUCH_PROFILE"],
  ["bad_option", pick("bad_option (not one of the pack's)", reply({ error: "bad_option", message: "the pack does not take NO_SUCH_OPTION=1, ANOTHER=x", params: { options: "NO_SUCH_OPTION=1, ANOTHER=x" } })),
    "The pack does not take: NO_SUCH_OPTION=1, ANOTHER=x", "这个光影包不接受：NO_SUCH_OPTION=1, ANOTHER=x"],
];
for (const [code, r, en, zh] of newer) {
  check("the reply is a refusal with this code: " + code, r.ok === false && r.error === code, true);
  A.setLang("en"); check("errText en, " + code + " " + JSON.stringify(r.params), A.errText(r), en);
  A.setLang("zh"); check("errText zh, " + code + " " + JSON.stringify(r.params), A.errText(r), zh);
}
{
  const r = pick("profile_unchecked", reply({ error: "profile_unchecked", message: "the profile HIGH was not saved: without the pack reader (n3d_packinfo.exe) it cannot be checked against the pack (the pack reader n3d_packinfo.exe is missing (C:\\x\\n3d_packinfo.exe))", params: { name: "HIGH", error: "the pack reader n3d_packinfo.exe is missing (C:\\x\\n3d_packinfo.exe)" } }));
  check("the reply is a refusal with this code: profile_unchecked", r.ok === false && r.error === "profile_unchecked", true);
  A.setLang("en");
  check("errText en, profile_unchecked", A.errText(r), "The profile HIGH was not saved: without the pack reader (n3d_packinfo.exe) it cannot be checked against the pack (" + r.params.error + ").");
  A.setLang("zh");
  check("errText zh, profile_unchecked", A.errText(r), "预设 HIGH 没有保存：读取光影包的工具（n3d_packinfo.exe）用不了，无法核对这个光影包有没有这个预设（" + r.params.error + "）。");
}
// and with a parameter missing: the backend's own sentence, never a raw placeholder
for (const l of ["en", "zh"]) {
  A.setLang(l);
  for (const code of ["record_unreadable", "holds_packs_folder", "pack_too_big", "profile_unchecked", "bad_pack"]) {
    for (const params of [undefined, {}, { gb: 4 }, { path: "x" }]) {
      const text = A.errText(reply({ error: code, message: "the backend's sentence", params }));
      check("errText " + l + " " + code + " " + JSON.stringify(params) + " falls back to the sentence", text, "the backend's sentence");
      const bare = A.errText(reply({ error: code, params }));
      check("errText " + l + " " + code + " " + JSON.stringify(params) + " with no sentence has no raw placeholder", !!bare && !/\{\w+\}/.test(bare), true);
    }
  }
}
// the home page's line for a record that cannot be read, and the log line of a save the watch gave up on
for (const l of ["en", "zh"]) {
  A.setLang(l);
  for (const key of ["pill.record", "hero.record.title", "hero.record.sub"]) check("there is a text for " + key + " (" + l + ")", A.I18N[l][key] !== undefined && A.t(key).length > 5, true);
}
check("zh has log.watch_gave_up", A.complete("log.watch_gave_up", { name: "a", error: "b" }) && A.I18N.zh["log.watch_gave_up"] !== undefined, true);
A.setLang("zh");
check("log.watch_gave_up zh", A.t("log.watch_gave_up", { name: "My save.nimbyrails5", error: "Permission denied" }), "无法读取 My save.nimbyrails5（Permission denied）；在游戏再次存档之前不再重试");
check("the warning pattern of the log knows watch_gave_up", /watch_failed\|watch_gave_up\|/.test(app), true);


// ---------------------------------------------------------------- app.js: reading the check-up and the new-version reply
const fmtCode = cut(app, "  function when(epoch) {", "  function rel(epoch) {", "app.js");
const repCode = cut(app, "  const pairText = ", "\n  // ---", "app.js");
const R = new Function(i18n + "\nlet lang = 'en';\n" + tr + et + fmtCode + repCode
  + "\nreturn { pairText, healthNum, healthGroup, healthStock, healthMark, groupIssues, issueText, issueAbout, whenWords, updateOutcome, t, setLang: (l) => { lang = l; } };")();
const never = (text) => !/undefined|NaN|null|\{\w+\}/.test(text);

// pairText: the page's language when the pair has it, else the other one; never "undefined"
R.setLang("en");
check("pairText en", R.pairText({ en: "English", zh: "中文" }), "English");
check("pairText en, only zh", R.pairText({ zh: "中文" }), "中文");
check("pairText of nothing", [R.pairText(null), R.pairText(undefined), R.pairText({}), R.pairText({ en: null })], ["", "", "", ""]);
check("pairText of a plain sentence", R.pairText("as it is"), "as it is");
R.setLang("zh");
check("pairText zh", R.pairText({ en: "English", zh: "中文" }), "中文");
check("pairText zh, only en", R.pairText({ en: "English" }), "English");
check("pairText zh, an empty zh", R.pairText({ en: "English", zh: "" }), "English");

// healthNum: counts arrive as text; whatever is no number is null (drawn as a dash)
check("healthNum of counts", ["340", "0", " 12 ", "1.5", "-3", 7, 0].map(R.healthNum), [340, 0, 12, 1.5, -3, 7, 0]);
check("healthNum of what is no number", ["", "many", "12 cars", "1e3", null, undefined, NaN, Infinity, {}, [], true].map(R.healthNum), [null, null, null, null, null, null, null, null, null, null, null]);
check("healthGroup of a report without numbers", [R.healthGroup(null, "stock"), R.healthGroup({}, "stock"), R.healthGroup({ numbers: { stock: "x" } }, "stock"), R.healthGroup({ numbers: { stock: { mods: "3" } } }, "stock")], [{}, {}, {}, { mods: "3" }]);

// healthMark: the worst level of the summary; issues alone are worth a look
check("healthMark good", R.healthMark({ summary: [{ level: "good" }, { level: "info" }], issues: [] }), "good");
check("healthMark warn", R.healthMark({ summary: [{ level: "good" }, { level: "warn" }] }), "warn");
check("healthMark bad beats warn", R.healthMark({ summary: [{ level: "warn" }, { level: "bad" }, { level: "good" }] }), "bad");
check("healthMark: issues without a warning sentence", R.healthMark({ summary: [{ level: "good" }], issues: [{}] }), "warn");
check("healthMark of a report that says nothing", [R.healthMark({}), R.healthMark(null), R.healthMark({ summary: "x", issues: 3 }), R.healthMark({ summary: [null, 5], issues: [] })], ["", "", "", ""]);
check("healthMark: a level the page does not know is no warning", R.healthMark({ summary: [null, 5, { level: "odd" }] }), "good");
check("healthMark: issues that are only counted are worth a look too", [R.healthMark({ summary: [{ level: "good" }], issues: [], issues_more: 3 }), R.healthMark({ issues_more: "2" }),
  R.healthMark({ summary: [{ level: "good" }], issues_more: 0 }), R.healthMark({ issues_more: "many" })], ["warn", "warn", "good", ""]);

// groupIssues: by mod in the order the mods appear; those that name no mod last
const grouped = R.groupIssues([{ mod: "B", en: "1" }, { en: "2" }, { mod: "A", en: "3" }, null, "x", { mod: "B", en: "4" }, { mod: "  ", en: "5" }, { mod: 7, en: "6" }]);
check("groupIssues: the groups", grouped.map((g) => [g.mod, g.items.map((i) => i.en).join("")]), [["B", "14"], ["A", "3"], ["", "256"]]);
check("groupIssues of nothing", [R.groupIssues(null), R.groupIssues(undefined), R.groupIssues("x"), R.groupIssues([])], [[], [], [], []]);
check("groupIssues keeps all 64", R.groupIssues(Array.from({ length: 64 }, (_, i) => ({ mod: "m" + (i % 5), en: "e" }))).reduce((a, g) => a + g.items.length, 0), 64);

// issueText: the sentence; without one, the code and kind, else the file; never "undefined"
R.setLang("en");
check("issueText: the sentence", R.issueText({ en: "The file differs.", zh: "文件不一致。", code: "hash_mismatch" }), "The file differs.");
check("issueText: no sentence -> code and kind", R.issueText({ code: "hash_mismatch", kind: "model", file: "a.glb" }), "hash_mismatch · model");
check("issueText: only a file", R.issueText({ file: "a.glb" }), "a.glb");
check("issueText: nothing at all", R.issueText({}), "");
check("healthStock: the read in use when the report names it, else the last stock line", [R.healthStock({ numbers: { stock: { state: "reading", gen: 2 } }, stock_in_use: { mods: 3 } }),
  R.healthStock({ numbers: { stock: { mods: 5 } }, stock_in_use: null }), R.healthStock({ numbers: { stock: { mods: 5 } } }), R.healthStock({ stock_in_use: "x" }), R.healthStock(null)],
  [{ mods: 3 }, { mods: 5 }, { mods: 5 }, {}, {}]);
check("issueAbout: the unit and the file it names", [R.issueAbout({ unit: "car_01", file: "a.glb", mod: "m" }), R.issueAbout({ unit: "", file: "a.glb" }), R.issueAbout({ unit: "car_01" }), R.issueAbout({}), R.issueAbout({ unit: 3, file: null })],
  ["car_01 · a.glb", "a.glb", "car_01", "", ""]);
R.setLang("zh");
check("issueText zh", R.issueText({ en: "The file differs.", zh: "文件不一致。" }), "文件不一致。");
check("issueText zh, only en", R.issueText({ en: "The file differs." }), "The file differs.");

// whenWords: "just now", "3 min ago", "today 09:05", "yesterday 21:40", then the date
const at = (y, mo, d, h, mi, s) => new Date(y, mo - 1, d, h, mi, s || 0).getTime() / 1000;
const noon = at(2026, 5, 10, 15, 0);
R.setLang("en");
check("whenWords: seconds ago", R.whenWords(noon - 30, noon), "just now");
check("whenWords: 3 min ago", R.whenWords(noon - 185, noon), "3 min ago");
check("whenWords: 59 min ago", R.whenWords(noon - 3599, noon), "59 min ago");
check("whenWords: earlier today", R.whenWords(at(2026, 5, 10, 9, 5), noon), "today 09:05");
check("whenWords: yesterday", R.whenWords(at(2026, 5, 9, 21, 40), noon), "yesterday 21:40");
check("whenWords: older is a date", R.whenWords(at(2026, 5, 7, 21, 40), noon), "2026-05-07 21:40");
check("whenWords: across midnight, within the hour", R.whenWords(at(2026, 5, 9, 23, 50), at(2026, 5, 10, 0, 10)), "20 min ago");
check("whenWords: across midnight, longer ago", R.whenWords(at(2026, 5, 9, 22, 0), at(2026, 5, 10, 0, 30)), "yesterday 22:00");
check("whenWords: across a month's end", R.whenWords(at(2026, 4, 30, 8, 0), at(2026, 5, 1, 12, 0)), "yesterday 08:00");
check("whenWords: a clock that is ahead", R.whenWords(noon + 120, noon), "today 15:02");
check("whenWords of no time", [null, undefined, 0, -5, "1700000000", NaN, Infinity, {}].map((x) => R.whenWords(x, noon)), ["", "", "", "", "", "", "", ""]);
R.setLang("zh");
check("whenWords zh: 3 min ago", R.whenWords(noon - 185, noon), "3 分钟前");
check("whenWords zh: today", R.whenWords(at(2026, 5, 10, 9, 5), noon), "今天 09:05");
check("whenWords zh: yesterday", R.whenWords(at(2026, 5, 9, 21, 40), noon), "昨天 21:40");

// updateOutcome: what the About page says after a look for a newer version, in words for every outcome
const base = { ok: true, enabled: true, current: "0.1.1", latest: null, newer: false, url: null, notes: "", checked: null, error: null };
const said = (u, auto) => { const o = R.updateOutcome(u, auto); return [o.tone, o.text !== undefined ? o.text : R.t(o.key, o.params)]; };
for (const l of ["en", "zh"]) {
  R.setLang(l);
  const zh = l === "zh";
  check("updateOutcome " + l + ": a newer version", said({ ...base, latest: "0.2.0", newer: true }, true), ["info", zh ? "Nimby3D 0.2.0 已经发布。" : "Nimby3D 0.2.0 is out."]);
  check("updateOutcome " + l + ": the newest already", said({ ...base, latest: "0.1.1" }, true), ["ok", zh ? "你用的已经是最新版本。" : "You have the newest version."]);
  check("updateOutcome " + l + ": never checked", said(base, true), ["info", zh ? "还没有检查过。" : "No check has been made yet."]);
  check("updateOutcome " + l + ": before any reply", said(null, true)[1], zh ? "还没有检查过。" : "No check has been made yet.");
  check("updateOutcome " + l + ": turned off", said({ ...base, enabled: false }, false)[1].includes(zh ? "已关闭" : "turned off"), true);
  check("updateOutcome " + l + ": offline", said({ ...base, error: "offline" }, true), ["warn", zh ? "连不上 GitHub。请检查网络后再试。" : "GitHub could not be reached. Check your connection and try again."]);
  check("updateOutcome " + l + ": rate_limited", said({ ...base, error: "rate_limited" }, true)[1].includes(zh ? "一小时" : "an hour"), true);
  check("updateOutcome " + l + ": bad_reply", said({ ...base, error: "bad_reply" }, true)[1].includes(zh ? "读不懂" : "can read"), true);
  check("updateOutcome " + l + ": an error the page does not know names it", said({ ...base, error: "teapot" }, true)[1].includes("teapot"), true);
  check("updateOutcome " + l + ": an error wins over an older latest", said({ ...base, latest: "0.2.0", newer: true, error: "offline" }, true)[0], "warn");
  check("updateOutcome " + l + ": a failed call", said({ ok: false, error: "no_such_call" }, true), ["danger", zh ? "Nimby3D 的后台不认识这项请求" : "The Nimby3D backend does not know this request"]);
  check("updateOutcome " + l + ": a failed call that names the call", said({ ok: false, error: "no_such_call", params: { name: "update_check" } }, true)[1], zh ? "Nimby3D 的后台不认识这项请求：update_check" : "The Nimby3D backend does not know this request: update_check");
  for (const u of [null, base, { ...base, error: "offline" }, { ...base, error: "x" }, { ...base, latest: "1", newer: true }, { ok: false }, { ok: false, error: "offline" }, {}]) {
    for (const auto of [true, false]) check("updateOutcome " + l + " never shows a hole: " + JSON.stringify(u) + " " + auto, never(said(u, auto)[1]) && said(u, auto)[1].length > 3, true);
  }
}
// every text of the new parts is there in both languages, and its placeholders are the same in both
for (const key of Object.keys(R.t ? A.I18N.en : {})) {
  if (!/^(health|newver|ver|gone|when)\.|^card\.health$|^err\.no_such_call$/.test(key)) continue;
  const names = (s2) => Array.from(String(s2).matchAll(/\{(\w+)\}/g)).map((m) => m[1]).sort().join(",");
  check("zh has " + key, typeof A.I18N.zh[key] === "string" && A.I18N.zh[key].length > 0, true);
  check("the placeholders of " + key + " are the same in zh", names(A.I18N.zh[key]), names(A.I18N.en[key]));
}

console.log(passed + " passed, " + failed + " failed");
process.exit(failed ? 1 : 0);
