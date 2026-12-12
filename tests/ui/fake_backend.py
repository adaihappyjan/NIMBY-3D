"""The manager's own HTTP server (manager/app.py, headless) against fake folders only, for the page's tests.

usage: python tests/ui/fake_backend.py <work folder> [nopackinfo] [keep]

Everything the manager reads or writes is pinned to <work folder>: the game folder (a file named NimbyRails.exe,
never run), the state folder, the shader packs, the saves, the local mods, the Workshop folder, the payload. The
only things read outside it are this tree's own sources and two files of its build folder (the settings schema
and the pack reader; "nopackinfo" points the manager at a pack reader that is not there). The folder is emptied
first, unless "keep" is given; one this script did not make itself is refused.

Three things the real backend can only answer after a game session, or from the network, are answered here
instead, so the page's tests ask for nothing outside this machine and get the same answer every time:

  health()          the check-up of the last game session: one of HEALTH below
  update_check()    the new-version check: one of the outcomes of UPDATES below (never a request to GitHub)
  unit_sprite()     the train editor's call for a unit's pictures: the real one, or made to fail

Which answer is given is chosen from the page with fake(what, value): POST /api/fake {"args": ["health", "no_log"]}.
And whatever the manager itself may try, this process reaches no other machine (no_network below).
The server writes <work folder>/server.json ({"url", "token", "port", "pid"}) once it listens, and stops when
<work folder>/stop appears, or after 45 minutes.
"""
from __future__ import annotations

import datetime
import json
import os
import shutil
import sys
import time
from pathlib import Path

PROJECT = Path(__file__).resolve().parents[2]
MARK = ".n3d_ui_tests"  # in a work folder this script made: only such a folder is ever emptied

MOD_TXT = """[ModMeta]
schema=2
name={name}
author=Tests
version=1.0.0
"""
UNIT = """
[TrainUnit]
schema=2
id={id}
name={id}
length={length}
width=3
{more}"""


def make_mod(folder: Path, name: str, units) -> None:
    folder.mkdir(parents=True)
    text = MOD_TXT.format(name=name)
    for unit in units:
        uid, length, more = (tuple(unit) + ("",))[:3]
        text += UNIT.format(id=uid, length=length, more=more)
    (folder / "mod.txt").write_text(text, "utf-8")


def tiny_png() -> bytes:
    """A 4 x 2 grey picture (the sprite of the fake mod's unit)."""
    import struct
    import zlib

    def chunk(kind: bytes, data: bytes) -> bytes:
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data) & 0xFFFFFFFF)

    raw = b"".join(b"\0" + bytes([128, 128, 128, 255]) * 4 for _ in range(2))
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", 4, 2, 8, 6, 0, 0, 0)) + chunk(b"IDAT", zlib.compress(raw)) + chunk(b"IEND", b"")


def no_network() -> None:
    """From here on this process connects to this machine only, and looks up no other name: whatever the manager
    does by itself (it asks GitHub for the latest release when it starts), a test run asks nothing of the network.
    To the manager it is as if the machine were offline."""
    import socket

    here = ("127.0.0.1", "localhost", "::1", "")
    real_connect, real_connect_ex, real_lookup = socket.socket.connect, socket.socket.connect_ex, socket.getaddrinfo

    def host_of(address) -> str:
        return str(address[0]) if isinstance(address, tuple) and address else ""

    def connect(self, address):
        if host_of(address) not in here:
            raise OSError(f"the page's tests reach no other machine (asked for {host_of(address)})")
        return real_connect(self, address)

    def connect_ex(self, address):
        if host_of(address) not in here:
            raise OSError(f"the page's tests reach no other machine (asked for {host_of(address)})")
        return real_connect_ex(self, address)

    def lookup(host, *args, **kwargs):
        name = host.decode("ascii", "replace") if isinstance(host, bytes) else str(host or "")
        if name not in here:
            raise socket.gaierror(socket.EAI_NONAME, f"the page's tests look up no name (asked for {name})")
        return real_lookup(host, *args, **kwargs)

    socket.socket.connect, socket.socket.connect_ex, socket.getaddrinfo = connect, connect_ex, lookup


def prepare(root: Path, keep: bool = False, with_packinfo: bool = True) -> dict:
    """The fake folders under `root` and the environment that pins the manager to them. -> the folders by name"""
    no_network()
    root = root.resolve()
    if root.exists() and any(root.iterdir()) and not (root / MARK).is_file():
        sys.exit(f"{root} is not empty and was not made by this script: give a folder of its own")
    if root.exists() and not keep:
        shutil.rmtree(root)
    root.mkdir(parents=True, exist_ok=True)
    (root / MARK).write_text("made by tests/ui/fake_backend.py; emptied at each run\n", "utf-8")
    names = ("game", "shaderpacks", "state", "saves", "mods", "workshop", "out", "payload")
    d = {n: root / n for n in names}
    fresh = not (d["game"] / "NimbyRails.exe").is_file()
    for p in d.values():
        p.mkdir(parents=True, exist_ok=True)
    (d["game"] / "NimbyRails.exe").write_bytes(b"MZ fake game, never run")
    for f in ("stop", "server.json"):
        (root / f).unlink(missing_ok=True)
    if fresh:
        make_mod(d["mods"] / "my_mod", "My mod", [("bilevel1", 25.91), ("bicab1", 25.91), ("short_car", 18.0)])
        make_mod(d["mods"] / "other_mod", "Other mod", [("tram_a", 30.0)])
        # a mod whose units have sprite pictures (for the train editor's sprite panel)
        make_mod(d["mods"] / "pictures_mod", "Pictures mod", [("pic_a", 20.0, "tex_base=a.png\ntex_m_width=20\ntex_m_height=4\n"),
                                                          ("pic_b", 22.0, "tex_base=b.png\ntex_m_width=22\ntex_m_height=4\n")])
        for n in ("a.png", "b.png"):
            (d["mods"] / "pictures_mod" / n).write_bytes(tiny_png())
        make_mod(d["workshop"] / "2388066983", "GO fake", [("mp40_bl", 20.7), ("bilevel1", 25.91), ("bicab1", 25.91)])
        for pack in ("m1_pack", "m0_reference"):
            shutil.copytree(PROJECT / "tests" / "iris_packs" / pack, d["shaderpacks"] / pack)
    for k in list(os.environ):
        if k.startswith("N3D_") or k == "NIMBY_SAVE_DIR":
            os.environ.pop(k)
    os.environ.update(
        N3D_GAME_DIR=str(d["game"]), N3D_STATE_DIR=str(d["state"]), N3D_SHADERPACKS=str(d["shaderpacks"]), N3D_SAVES_DIR=str(d["saves"]),
        N3D_NO_SHELL="1", N3D_NO_DEV="1", N3D_PAYLOAD=str(d["payload"]), N3D_MODS_DIR=str(d["mods"]), N3D_WORKSHOP_DIRS=str(d["workshop"]),
        N3D_TEST_PICK_FILE=str(d["out"] / "saved.train.json"), N3D_TEST_PICK_DIR=str(d["mods"] / "other_mod"),
        N3D_SETTINGS_SCHEMA=str(PROJECT / "build" / "settings_schema.json"),
        N3D_PACKINFO=str(PROJECT / "build" / "n3d_packinfo.exe") if with_packinfo else str(root / "no_such_packinfo.exe"),
    )
    for p in (PROJECT / "tools", PROJECT / "manager"):
        if str(p) not in sys.path:
            sys.path.insert(0, str(p))
    d["root"] = root
    return d


# ---------------------------------------------------------------- the canned answers

FAKE = {"health": "ok", "update": "none", "sprite": "real", "update_calls": 0, "forced_calls": 0}


def _yesterday(hour: int, minute: int) -> int:
    d = datetime.datetime.now() - datetime.timedelta(days=1)
    return int(d.replace(hour=hour, minute=minute, second=0, microsecond=0).timestamp())


def _report(version, summary, numbers, issues) -> str:
    lines = [f"Nimby3D check-up (add-on {version or '?'})", ""]
    lines += [f"[{s.get('level', '?')}] {s.get('en') or s.get('zh', '')}" for s in summary]
    for group, values in numbers.items():
        lines.append(f"{group}: " + ", ".join(f"{k}={v}" for k, v in values.items()))
    lines += [f"issue {i.get('kind', '?')}/{i.get('code', '?')} {i.get('mod', '')} {i.get('file', '')}: {i.get('en', '')}" for i in issues]
    return "\n".join(lines) + "\n"


def _health_ok(running: bool, when: int) -> dict:
    """A session without trouble, as the manager reports it: the counts are numbers, and more is in the reply than
    the page shows (issues_more, partial, unreadable; groups and keys of numbers it has no place for)."""
    summary = [
        {"level": "good", "en": "The add-on started and drew the 3D view.", "zh": "插件已启动，并画出了 3D 视图。"},
        {"level": "good", "en": "12 mods were read: 340 units, 25 of them with a 3D model.", "zh": "读取了 12 个模组：340 种车辆，其中 25 种有三维模型。"},
        {"level": "info", "en": "64 cars were drawn: 40 with their own model, 24 with the generic one.", "zh": "画了 64 节车：40 节用自己的模型，24 节用通用模型。"},
    ]
    numbers = {"addon": {"version": "0.2.0"}, "stock": {"state": "ready", "gen": 1, "mods": 12, "lists": 14, "units": 340, "manifests": 3, "models": 25, "own": 25, "refused": 0},
               "draw": {"cars": 64, "own": 40, "generic": 24, "unassigned": 0}, "view": {"opened": 1}, "gfx": {"own_models": 1}}
    return {"ok": True, "state": "ok", "when": when, "running": running, "version": "0.2.0", "summary": summary, "numbers": numbers, "stock_in_use": numbers["stock"],
            "issues": [], "issues_more": 0, "partial": False, "unreadable": False, "text": _report("0.2.0", summary, numbers, [])}


def _health_rereading() -> dict:
    """The mods changed while the game runs and are being read again: the last `stock` line is of that read and has
    no counts yet; those of the read in use are in "stock_in_use"."""
    r = _health_ok(True, int(time.time()) - 20)
    r["numbers"] = {**r["numbers"], "stock": {"state": "reading", "gen": 2}}
    r["summary"] = r["summary"][:1] + [{"level": "info", "en": "The add-on is reading the mods right now; look again in a moment.", "zh": "插件正在读取模组，请稍后再看。"}]
    return r


def _health_long() -> dict:
    """A session with trouble: every level in the summary, 64 issues over five mods and some that name no mod, and
    12 more that are only counted. The counts are digits in text here (the page takes both)."""
    summary = [
        {"level": "good", "en": "The add-on started and drew the 3D view.", "zh": "插件已启动，并画出了 3D 视图。"},
        {"level": "info", "en": "31 mods were read: 2,417 units, 188 of them with a 3D model.", "zh": "读取了 31 个模组：2,417 种车辆，其中 188 种有三维模型。"},
        {"level": "warn", "en": "64 model files were left out; the cars they are for are drawn with the generic model.", "zh": "有 64 个模型文件没有用上；对应的车辆改用通用模型来画。"},
        {"level": "warn", "en": "1,250 cars were drawn: 312 with their own model, 938 with the generic one.", "zh": "画了 1,250 节车：312 节用自己的模型，938 节用通用模型。"},
        {"level": "bad", "en": "The shader pack ExamplePack could not be loaded: composite3.fsh did not compile.", "zh": "光影包 ExamplePack 无法载入：composite3.fsh 编译失败。"},
        {"level": "info", "en": "The session lasted 1 h 12 min.", "zh": "这次游戏持续了 1 小时 12 分钟。"},
    ]
    numbers = {"stock": {"state": "ready", "mods": "31", "units": "2417", "models": "188"},
               "draw": {"cars": "1250", "own": "312", "generic": "938"}}
    mods = ["Tokyo Commuter Pack", "GO Transit rolling stock", "一个名字很长很长的中文模组（含高速列车与通勤列车）", "DB Regio", "SNCF TER"]
    codes = [("hash_mismatch", "{f} is not the file its manifest lists (the hash differs).", "{f} 不是清单里登记的那个文件（哈希不一致）。"),
             ("missing_file", "{f} is listed in the manifest but is not in the mod.", "清单里有 {f}，但模组里没有这个文件。"),
             ("too_big", "{f} has more triangles than a model may have.", "{f} 的三角形数量超过了模型的上限。")]
    issues = []
    for n in range(58):
        mod = mods[n % len(mods) if n % 7 else 0]
        code, en, zh = codes[n % len(codes)]
        file = f"nimby3d/car_{n:02d}_lod{n % 3}.glb"
        issues.append({"kind": "model", "code": code, "mod": mod, "unit": f"car_{n:02d}", "file": file, "en": en.format(f=file), "zh": zh.format(f=file)})
    for n in range(6):
        issues.append({"kind": "gpu", "code": "compile_failed", "mod": "", "unit": "", "file": f"shaders/composite{n}.fsh",
                       "en": f"composite{n}.fsh did not compile.", "zh": f"composite{n}.fsh 编译失败。"})
    return {"ok": True, "state": "ok", "when": _yesterday(21, 40), "running": False, "version": "0.2.0", "summary": summary, "numbers": numbers,
            "issues": issues, "issues_more": 12, "partial": False, "unreadable": False, "text": _report("0.2.0", summary, numbers, issues)}


def _health_sparse() -> dict:
    """A report with holes: no time, no version, numbers that are missing or are no numbers, issues without a mod, a
    file or a Chinese sentence. Nothing of it may reach the page as "undefined" or "NaN"."""
    summary = [{"level": "good", "en": "The add-on started.", "zh": "插件已启动。"},
               {"level": "strange", "en": "The rolling stock was still being read when the log ended."},
               {"level": "info", "zh": "只有中文的一句。"}]
    numbers = {"stock": {"state": "loading", "mods": "", "units": "many"}, "draw": {"cars": "7", "own": None}}
    issues = [{"kind": "model", "code": "hash_mismatch", "en": "A model file is not the one its manifest lists."},
              {"en": "Only a sentence."}, {"kind": "model", "mod": "Mod without a sentence", "file": "nimby3d/x.glb"}]
    return {"ok": True, "state": "ok", "when": None, "running": False, "version": None, "summary": summary, "numbers": numbers,
            "issues": issues, "text": _report(None, summary, numbers, issues)}


def _no_report(state: str, summary, when=None) -> dict:
    return {"ok": True, "state": state, "when": when, "running": False, "version": None, "summary": summary, "numbers": {}, "issues": [], "issues_more": 0,
            "partial": False, "unreadable": False, "text": f"Nimby3D check-up\nstate: {state}\n" + "".join(f"- [{s['level']}] {s['en']}\n" for s in summary)}


# the states without a report, with the sentences the manager sends for them, and "_plain" without any (an older
# manager, or one that has nothing to add: the page then says it in its own words)
_NO_GAME = [{"level": "info", "en": "No NIMBY Rails game folder is known, so there is nothing to check.", "zh": "还没有找到 NIMBY Rails 的游戏文件夹，所以无法体检。"},
            {"level": "info", "en": "Choose the game folder on the Home page first.", "zh": "请先在主页选择游戏文件夹。"}]
_NO_LOG = [{"level": "info", "en": "There is no log of the add-on in the game folder.", "zh": "游戏文件夹里没有插件的日志。"},
           {"level": "warn", "en": "Nimby3D is not installed in this game folder: install it on the Home page, then start the game.", "zh": "这个游戏文件夹里还没有安装 Nimby3D：请先在主页安装，然后启动游戏。"}]
_OLD_ADDON = [{"level": "warn", "en": "The add-on in the game folder is an older one that does not report its state yet.", "zh": "游戏文件夹里的插件版本较旧，还不会报告自己的状态。"},
              {"level": "info", "en": "Update on the Home page, then start the game again: the check-up works from then on.", "zh": "请在主页更新，然后重新启动游戏，之后就可以体检了。"}]

HEALTH = {
    "no_game": lambda: _no_report("no_game", _NO_GAME),
    "no_log": lambda: _no_report("no_log", _NO_LOG),
    "old_addon": lambda: _no_report("old_addon", _OLD_ADDON, _yesterday(21, 40)),
    "no_game_plain": lambda: _no_report("no_game", []),
    "no_log_plain": lambda: _no_report("no_log", []),
    "old_addon_plain": lambda: _no_report("old_addon", [], _yesterday(21, 40)),
    "ok": lambda: _health_ok(False, int(time.time()) - 185),
    "ok_running": lambda: _health_ok(True, int(time.time()) - 185),
    "long": _health_long,
    "rereading": _health_rereading,
    "sparse": _health_sparse,
    "bare": lambda: {"ok": True, "state": "ok"},  # (nothing but the state)
    "fail": lambda: {"ok": False, "error": "health_failed", "message": "the add-on's log could not be read: [Errno 13] Permission denied",
                     "message_zh": "无法读取插件日志：[Errno 13] Permission denied"},
}

NOTES = """Nimby3D {v}

- A check-up of the last game session on the Home page
- A notice when a new version is out
- <b>this is text, not HTML</b> <img src=x onerror="window.__xss = 1">
- https://example.com/never-a-link

Thank you for the reports!"""

UPDATES = ("none", "newer", "offline", "rate_limited", "bad_reply", "strange")


def install_fakes(mgr, api, state: Path) -> None:
    """health(), update_check() and fake() on the manager's Api, the pref check_updates when the manager does not
    have it itself, and a unit_sprite() that fails when told to."""
    cls = type(api)
    current = mgr.APP_VERSION if mgr.APP_VERSION[:1].isdigit() else "0.1.1"
    parts = (current.split(".") + ["0", "0"])[:3]
    latest = f"{parts[0]}.{int(parts[1]) + 1 if parts[1].isdigit() else 1}.0"

    own_pref = "check_updates" not in mgr.Settings.DEFAULTS
    prefs = {"check_updates": True}
    if own_pref:
        real_hello, real_set = cls.hello, cls.set_pref

        def hello(self):
            r = real_hello(self)
            r.setdefault("prefs", {})["check_updates"] = prefs["check_updates"]
            return r

        def set_pref(self, key, value):
            if key == "check_updates":
                prefs["check_updates"] = bool(value)
                return {"ok": True}
            return real_set(self, key, value)

        cls.hello, cls.set_pref = hello, set_pref

    def enabled(self) -> bool:
        return bool(prefs["check_updates"] if own_pref else self._settings.get("check_updates"))

    def health(self):
        return HEALTH[FAKE["health"]]()

    def update_check(self, force=False):
        """As the manager's own: turned off, it asks nothing and says nothing but its version, forced or not; a try
        that fails leaves what the last good answer said (FAKE["known"]) in the reply, beside the error."""
        on = enabled(self)
        reply = {"ok": True, "enabled": on, "current": current, "latest": None, "newer": False, "url": None, "notes": "", "checked": None, "error": None}
        if not on:
            return reply
        FAKE["update_calls"] += 1
        FAKE["forced_calls"] += 1 if force else 0
        kind = FAKE["update"]
        FAKE["checked"] = int(time.time())
        if kind in ("offline", "rate_limited", "bad_reply", "strange"):
            return {**reply, **(FAKE.get("known") or {}), "checked": FAKE["checked"], "error": kind if kind != "strange" else "teapot"}
        if kind == "newer":
            FAKE["known"] = {"latest": latest, "newer": True, "notes": NOTES.format(v=latest), "url": f"https://github.com/adaihappyjan/NIMBY-3D/releases/tag/v{latest}"}
        else:
            FAKE["known"] = {"latest": current, "newer": False, "notes": "", "url": f"https://github.com/adaihappyjan/NIMBY-3D/releases/tag/v{current}"}
        return {**reply, **FAKE["known"], "checked": FAKE["checked"]}

    def fake(self, what=None, value=None):
        """Chooses a canned answer; with no arguments, says what is chosen and how often update_check() really checked."""
        if what is None:
            return {"ok": True, **FAKE, "check_updates": enabled(self)}
        if what == "health" and value in HEALTH or what == "update" and value in UPDATES or what == "sprite" and value in ("real", "raise", "reply"):
            FAKE[what] = value
            return {"ok": True}
        if what == "forget":  # no check has ever been made, nothing is known of any version
            FAKE.pop("checked", None)
            FAKE.pop("known", None)
            return {"ok": True}
        return {"ok": False, "error": "bad_request", "message": f"fake({what!r}, {value!r})"}

    cls.health, cls.update_check, cls.fake = health, update_check, fake
    mgr.PUBLIC = tuple(sorted(set(mgr.PUBLIC) | {"health", "update_check", "fake"}))

    import trains  # manager/trains.py

    real_sprite = trains.TrainsApi.unit_sprite

    def unit_sprite(self, folder, unit_id):
        if FAKE["sprite"] == "raise":
            raise trains.TrainsError(f"the pictures of {unit_id} cannot be read (made to fail by the test)", f"读不了 {unit_id} 的图片（测试让它失败）")
        if FAKE["sprite"] == "reply":
            return {"ok": False, "message": f"no pictures for {unit_id} (made to fail by the test)", "message_zh": f"没有 {unit_id} 的图片（测试让它失败）"}
        return real_sprite(self, folder, unit_id)

    trains.TrainsApi.unit_sprite = unit_sprite


def main() -> int:
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    flags = sys.argv[2:]
    d = prepare(Path(sys.argv[1]), keep="keep" in flags, with_packinfo="nopackinfo" not in flags)
    root = d["root"]
    import install as inst  # tools/install.py
    import shaderpacks as packs  # manager/shaderpacks.py
    import app as mgr  # manager/app.py

    inst.game_running = lambda game=None: False

    def fake_recycle(path):  # (the real one moves to the Recycle Bin)
        p = Path(path)
        assert root in p.parents, f"would have recycled {p}"
        (root / "bin").mkdir(exist_ok=True)
        shutil.move(str(p), str(root / "bin" / f"{time.time_ns()}_{p.name}"))

    packs.recycle = fake_recycle
    api = mgr.Api(mgr.Settings(d["state"] / "settings.json"), "headless", dry_shell=True)
    install_fakes(mgr, api, d["state"])
    server, token = mgr.serve(api)
    port = server.server_address[1]
    info = {"port": port, "token": token, "url": f"http://127.0.0.1:{port}/#t={token}", "pid": os.getpid(), "root": str(root)}
    (root / "server.json").write_text(json.dumps(info), "utf-8")
    print("SERVING", json.dumps(info), flush=True)
    deadline = time.time() + 45 * 60
    try:
        while not (root / "stop").exists() and time.time() < deadline:
            time.sleep(0.25)
    finally:
        try:
            api._shutdown()
        finally:
            server.shutdown()
            server.server_close()
    print("STOPPED", flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
