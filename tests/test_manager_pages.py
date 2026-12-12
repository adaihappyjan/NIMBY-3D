"""Tests of the manager's Shader packs and Add-on settings pages and of the page registry's backend (manager/app.py,
manager/nimby3d_ini.py, manager/shaderpacks.py), against fake folders under build/fix_manager/pages: never the real
game folder, never the real %APPDATA%\\.minecraft\\shaderpacks (N3D_SHADERPACKS points at a fake one) and never the
real Recycle Bin (shaderpacks.recycle is replaced by a function that moves into a fake bin). Also here: the check-up
(what the add-on's log says of itself), the check for a newer version (against a small server of the test's own on
127.0.0.1: no other address is ever asked) and that nothing is opened on the desktop while N3D_NO_SHELL is set.

Run: python tests/test_manager_pages.py [-k <name part>]

What the file needs beside itself: manager/ (app.py, dialogs.py, nimby3d_ini.py, shaderpacks.py, ui/),
tools/install.py and VERSION; Windows, and any Python from 3.10 on with nothing installed. What it uses when it is
there, and says so when it is not: n3d_packinfo.exe (build/ or manager/payload/tools: one test is skipped without it),
the real settings_schema.json (build/ or manager/payload), pywebview (a stand-in otherwise), Pillow (to compare the
skins' pictures with what it reads), tools/make_skins.py with Pillow (the developer's tree: its test is skipped).
"""
from __future__ import annotations

import http.server
import json
import os
import shutil
import struct
import sys
import threading
import time
import traceback
import types
import zipfile
import zlib
from pathlib import Path

PROJECT = Path(__file__).resolve().parents[1]
ROOT = PROJECT / "build" / "fix_manager" / "pages"
REAL_PACKS = Path(os.environ.get("APPDATA", "")) / ".minecraft" / "shaderpacks"
sys.path.insert(0, str(PROJECT / "tools"))
sys.path.insert(0, str(PROJECT / "manager"))

# nothing below may resolve to the real game or the real shader packs: pinned before anything is imported
os.environ["N3D_GAME_DIR"] = str(ROOT / "unset_game")
os.environ["N3D_STATE_DIR"] = str(ROOT / "state")
os.environ["N3D_SHADERPACKS"] = str(ROOT / "unset_packs")
os.environ["N3D_SAVES_DIR"] = str(ROOT / "unset_saves")
os.environ["N3D_NO_SHELL"] = "1"
import install as inst  # noqa: E402
import nimby3d_ini as nini  # noqa: E402
import shaderpacks as packs  # noqa: E402
import app as mgr  # noqa: E402

RUNNING = {"value": False}
inst.game_running = lambda game=None: RUNNING["value"]
REAL_RECYCLE = packs.recycle
BIN: list[Path] = []


def first_there(*paths: Path) -> Path:
    """The first of the paths that is a file (the first of all when none is)."""
    return next((p for p in paths if p.is_file()), paths[0])


# the developer's build, else what a package (and the published repository) carries in its payload
TOOL = first_there(PROJECT / "build" / "n3d_packinfo.exe", PROJECT / "manager" / "payload" / "tools" / "n3d_packinfo.exe")
REAL_SCHEMA = first_there(PROJECT / "build" / "settings_schema.json", PROJECT / "manager" / "payload" / "settings_schema.json")

# A small shader pack of the tests' own, with what packs commonly have: options (a switch, one that is off, values
# to choose from), two profiles, a program an option switches, a file that others include.
PACK_FILES = {
    "shaders/shaders.properties": "# a pack for the manager's tests\n\nprofile.LOW = !BLOOM SHADOW_RES:512 FOG_STRENGTH:0.5\n"
                                  "profile.HIGH = BLOOM SHADOW_RES:2048\n\nprogram.world0/composite1.enabled = BLOOM\n",
    "shaders/lib/settings.glsl": "// the pack's options\n#define BLOOM            // glow around bright things\n"
                                 "//#define DEBUG_DEPTH    // show linear depth instead of the picture\n"
                                 "#define FOG_STRENGTH 1.0 // [0.0 0.5 1.0 2.0]\n#define SHADOW_RES 1024  // [512 1024 2048]\n"
                                 "const float sunPathRotation = -30.0; // [-40.0 -30.0 0.0]\n",
    "shaders/lib/fullscreen.vsh.glsl": "varying vec2 texcoord;\nvoid main()\n{\n\tgl_Position = ftransform();\n\ttexcoord = gl_MultiTexCoord0.xy;\n}\n",
    "shaders/world0/composite1.vsh": '#version 120\n#include "/lib/fullscreen.vsh.glsl"\n',
    "shaders/world0/composite1.fsh": "#version 120\nuniform sampler2D colortex0;\nvarying vec2 texcoord;\n/* RENDERTARGETS: 5 */\nvoid main()\n{\n"
                                     "\tgl_FragData[0] = vec4(max(texture2D(colortex0, texcoord).rgb - 0.8, 0.0), 1.0);\n}\n",
    "shaders/world0/final.vsh": '#version 120\n#include "/lib/fullscreen.vsh.glsl"\n',
    "shaders/world0/final.fsh": '#version 120\n#include "/lib/settings.glsl"\nuniform sampler2D colortex0;\nuniform sampler2D colortex5;\nvarying vec2 texcoord;\n'
                                "void main()\n{\n\tvec3 c = texture2D(colortex0, texcoord).rgb * FOG_STRENGTH;\n#ifdef BLOOM\n"
                                "\tc += texture2D(colortex5, texcoord).rgb * 0.5;\n#endif\n\tgl_FragColor = vec4(c, 1.0);\n}\n",
}


def make_pack(folder: Path) -> Path:
    """The tests' pack as a folder (its shaders/ inside)."""
    for name, text in PACK_FILES.items():
        p = folder / name
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_bytes(text.encode("utf-8"))
    return folder


PACK = make_pack(ROOT / "the_pack")


def fake_recycle(path):
    """Instead of the Recycle Bin: into a bin folder beside the fake packs (and remembered)."""
    p = Path(path)
    assert ROOT in p.parents, f"the test would have recycled {p}"
    bin_dir = ROOT / "bin"
    bin_dir.mkdir(exist_ok=True)
    dst = bin_dir / f"{len(BIN)}_{p.name}"
    shutil.move(str(p), str(dst))
    BIN.append(p)


packs.recycle = fake_recycle


def never_recycle(path):
    raise AssertionError(f"the real Recycle Bin was asked to take {path}")


def _http(base, name, *args, token=None, headers=None, method="POST", path=None):
    """A call of the manager's local server as the page makes it: (status, the answer - JSON read - , its headers)."""
    import urllib.error
    import urllib.request
    url = base + (path if path is not None else "/api/" + name)
    data = json.dumps({"args": list(args)}).encode() if method == "POST" else None
    req = urllib.request.Request(url, data=data, method=method)
    if method == "POST":
        req.add_header("Content-Type", "application/json")
    if token:
        req.add_header("X-Nimby3D-Token", token)
    for k, v in (headers or {}).items():
        req.add_header(k, v)
    try:
        # (asked directly: a proxy this PC may be set to use has no part in a call of 127.0.0.1)
        with urllib.request.build_opener(urllib.request.ProxyHandler({})).open(req, timeout=30) as r:
            body = r.read()
            return r.status, (json.loads(body) if r.headers.get("Content-Type", "").startswith("application/json") else body), dict(r.headers)
    except urllib.error.HTTPError as ex:
        body = ex.read()
        try:
            body = json.loads(body)
        except ValueError:
            pass
        return ex.code, body, dict(ex.headers)


class Env:
    def __init__(self, name: str):
        self.root = ROOT / name
        assert ROOT in self.root.parents
        if self.root.exists():
            shutil.rmtree(self.root)
        self.game = self.root / "game"
        self.packs = self.root / "shaderpacks"
        self.state = self.root / "state"
        for d in (self.game, self.state, self.root / "saves"):
            d.mkdir(parents=True)
        (self.game / "NimbyRails.exe").write_bytes(b"MZ fake game, never run")
        os.environ.update(N3D_GAME_DIR=str(self.game), N3D_SHADERPACKS=str(self.packs), N3D_STATE_DIR=str(self.state),
                          N3D_SAVES_DIR=str(self.root / "saves"))
        for k in ("N3D_PACKINFO", "N3D_SETTINGS_SCHEMA", "N3D_TEST_PICK_FILE", "N3D_TEST_PICK_DIR", "N3D_MODS_DIR", "N3D_WORKSHOP_DIRS",
                  "N3D_UPDATE_URL"):
            os.environ.pop(k, None)
        os.environ["N3D_NO_SHELL"] = "1"
        RUNNING["value"] = False
        self.api = mgr.Api(mgr.Settings(self.state / "settings.json"), "headless", dry_shell=True)
        BIN.clear()
        shutil.rmtree(ROOT / "bin", ignore_errors=True)

    @property
    def ini(self) -> Path:
        return self.game / "nimby3d.ini"

    def close(self):
        self.api._shutdown()


def make_zip(path: Path, files: dict) -> Path:
    path.parent.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(path, "w") as z:
        for name, data in files.items():
            z.writestr(name, data)
    return path


def pack_zip_from(folder: Path, path: Path, prefix: str = "") -> Path:
    """A ZIP of a test pack folder (its shaders/ at the root, or under prefix)."""
    path.parent.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(path, "w") as z:
        for p in sorted(folder.rglob("*")):
            if p.is_file():
                z.write(p, prefix + p.relative_to(folder).as_posix())
    return path


SCHEMA = {"version": 1, "pages": [{"id": 1, "name": {"en": "Performance", "zh": "性能"}}, {"id": 64, "name": {"en": "Time", "zh": "时间"}}],
          "settings": [
              {"key": "clouds", "kind": "choice", "default": 1, "min": 0, "max": 2, "step": 1, "pages": [1], "flags": [],
               "name": {"en": "Clouds", "zh": "云"}, "hint": {"en": "", "zh": ""},
               "choices": [{"value": 0, "label": {"en": "Off", "zh": "关"}}, {"value": 1, "label": {"en": "Normal", "zh": "普通"}}, {"value": 2, "label": {"en": "High", "zh": "高"}}]},
              {"key": "shadows", "kind": "slider", "default": 0.65, "min": 0, "max": 1, "step": 0.05, "pages": [1], "flags": ["percent"], "name": {"en": "Shadows", "zh": "阴影"}, "hint": {}},
              {"key": "bld_range", "kind": "slider", "default": 5000, "min": 1000, "max": 12000, "step": 500, "pages": [1], "flags": ["metres"], "name": {"en": "Range", "zh": "距离"}, "hint": {}},
              {"key": "trees", "kind": "toggle", "default": 1, "min": 0, "max": 1, "step": 1, "pages": [1], "flags": [], "name": {"en": "Trees", "zh": "树"}, "hint": {}},
              {"key": "weather", "kind": "choice", "default": -1, "min": -1, "max": 4, "step": 1, "pages": [1], "flags": [], "name": {"en": "Weather", "zh": "天气"}, "hint": {},
               "choices": [{"value": v, "label": {"en": str(v), "zh": str(v)}} for v in (-1, 0, 1, 2, 3, 4)]},
              {"key": "labels", "kind": "choice", "default": 2, "min": 0, "max": 2, "step": 1, "pages": [1], "flags": [], "name": {"en": "Labels", "zh": "标签"}, "hint": {},
               "choices": [{"value": v, "label": {"en": str(v), "zh": str(v)}} for v in (0, 1, 2)]},
              {"key": "shaderpack", "kind": "pick", "default": 0, "min": 0, "max": 0, "step": 1, "pages": [1], "flags": [], "name": {"en": "Pack", "zh": "光影包"}, "hint": {}},
              {"key": "sun_date", "kind": "date", "default": 0, "min": 0, "max": 1231, "step": 1, "pages": [64], "flags": [], "name": {"en": "Date", "zh": "日期"}, "hint": {}},
              {"key": "timezone", "kind": "zone", "default": -99, "min": -12, "max": 14, "step": 0.5, "pages": [64], "flags": [], "name": {"en": "Zone", "zh": "时区"}, "hint": {}},
              {"key": "ground_slots", "kind": "slider", "default": 160, "min": 64, "max": 320, "step": 16, "pages": [1], "flags": ["restart"], "name": {"en": "Slots", "zh": "槽"}, "hint": {}},
              {"key": "first_person", "kind": "toggle", "default": 0, "min": 0, "max": 1, "step": 1, "pages": [64], "flags": ["nofile"], "name": {"en": "FP", "zh": "第一人称"}, "hint": {}},
              {"key": "this_station_raise", "kind": "slider", "default": 0, "min": 0, "max": 20, "step": 0.5, "pages": [64], "flags": ["station", "height"], "name": {"en": "Raise", "zh": "抬高"}, "hint": {}},
          ]}


def write_schema(e: Env, schema=SCHEMA) -> Path:
    p = e.root / "settings_schema.json"
    p.write_text(json.dumps(schema, ensure_ascii=False), "utf-8")
    os.environ["N3D_SETTINGS_SCHEMA"] = str(p)
    return p


# ---------------------------------------------------------------- nimby3d.ini

def test_ini_round_trip_keeps_everything():
    """Comments, unknown keys, blank lines, a byte order mark, CRLF and bytes that are not UTF-8 stay exactly; only the
    lines of the changed keys change; a new key goes at the end with the file's own line end."""
    raw = (b"\xef\xbb\xbf# my notes\r\n\r\nclouds=2\r\n  shadows = 0.40  \r\n; a comment\r\nshaderpack_options=BLOOM=false FOG=2\r\n"
           b"future_key=\xff\xfe odd bytes\r\n[section]\r\nclouds=0\r\nlast_line_without_end=1")
    ini = nini.IniText(raw)
    assert ini.encoding == "utf-8" and ini.bom and ini.newline == "\r\n"
    assert ini.get("clouds") == "0", "the last line of a key counts, as the add-on reads it"
    assert ini.get("shadows") == "0.40" and ini.get("shaderpack_options") == "BLOOM=false FOG=2" and ini.get("section") is None
    assert ini.to_bytes() == raw, "read and written back unchanged: the very same bytes"
    changed = nini.apply_changes(ini, SCHEMA, {"clouds": 0, "trees": 0, "shadows": 0.65})
    assert changed == ["clouds", "trees", "shadows"], changed
    out = ini.to_bytes()
    assert out.startswith(b"\xef\xbb\xbf# my notes\r\n\r\nclouds=0\r\nshadows=0.65\r\n; a comment\r\nshaderpack_options=BLOOM=false FOG=2\r\n"
                          b"future_key=\xff\xfe odd bytes\r\n[section]\r\nlast_line_without_end=1\r\n# NIMBY 3D"), out
    assert out.endswith(b"trees=0\r\n") and out.count(b"clouds=") == 1, "a second line of a changed key goes, as the add-on drops it"
    # back to the default: the line goes; a setting at its default with no line gets none
    ini = nini.IniText(out)
    assert nini.apply_changes(ini, SCHEMA, {"trees": None, "bld_range": 5000}) == ["trees"]
    assert b"trees=" not in ini.to_bytes() and b"bld_range" not in ini.to_bytes()
    assert nini.reset_all(ini, SCHEMA) == ["clouds", "shadows"]
    left = ini.to_bytes()
    assert b"# my notes" in left and b"shaderpack_options=BLOOM=false FOG=2" in left and b"\xff\xfe odd bytes" in left and left.startswith(b"\xef\xbb\xbf")
    # Notepad's "Unicode": UTF-16 with its mark, and without one; LF line ends
    for enc, bom in (("utf-16-le", b"\xff\xfe"), ("utf-16-be", b"\xfe\xff"), ("utf-16-le", b"")):
        text = "# 注释\nclouds=2\nshaderpack_file=光影.zip\n"
        ini = nini.IniText(bom + text.encode(enc))
        assert ini.encoding == enc and ini.bom == bool(bom) and ini.get("shaderpack_file") == "光影.zip", (enc, bom)
        nini.apply_changes(ini, SCHEMA, {"clouds": 0})
        again = nini.IniText(ini.to_bytes())
        assert ini.to_bytes().startswith(bom) and again.encoding == enc and again.text == "# 注释\nclouds=0\nshaderpack_file=光影.zip\n", (enc, again.text)
    # a new file: plain UTF-8, LF, the add-on's header
    ini = nini.IniText(b"")
    nini.apply_changes(ini, SCHEMA, {"clouds": 2})
    assert ini.to_bytes() == b"# NIMBY 3D settings (the panel in the game writes this file: F10)\nclouds=2\n"


def test_ini_values_like_the_addon():
    """src/settings.h ini_read / ini_value: how each kind is read and written."""
    S = {s["key"]: s for s in SCHEMA["settings"]}
    p, f = nini.parse, nini.format_value
    assert p(S["shadows"], "0.4") == 0.4 and p(S["shadows"], "+0.5x") == 0.5 and p(S["shadows"], "7") == 1.0 and p(S["shadows"], "abc") is None
    assert p(S["shadows"], "nan") == 0.65 and p(S["trees"], "5") == 1.0 and p(S["trees"], "0") == 0.0
    assert p(S["clouds"], "1.6") == 2.0 and p(S["clouds"], "-3") == 0.0
    assert p(S["labels"], "-1") == 2.0 and p(S["weather"], "-7") == -1.0, "the add-on's two special cases"
    assert p(S["sun_date"], "07-15") == 715 and p(S["sun_date"], "7-4") == 704 and p(S["sun_date"], "13-01") == 0 and p(S["sun_date"], "715") is None
    assert p(S["timezone"], "8.25") == 8.5 and p(S["timezone"], "-3.75") == -4.0 and p(S["timezone"], "20") == -99 and p(S["timezone"], "-99") == -99
    assert f(S["shadows"], 0.4) == "0.40" and f(S["bld_range"], 5500) == "5500" and f(S["clouds"], 2) == "2" and f(S["trees"], 1) == "1"
    assert f(S["timezone"], -3.5) == "-3.5" and f(S["sun_date"], 704) == "07-04" and f(S["weather"], -1) == "-1" and f(S["shadows"], -0.0) == "0.00"
    ini = nini.IniText(b"sun_date=07-15\ntimezone=8.0\n")
    assert nini.apply_changes(ini, SCHEMA, {"sun_date": 0, "timezone": -99}) == ["sun_date", "timezone"]
    assert ini.text == "", "the computer's date and the zone by the longitude have no line"
    try:
        nini.apply_changes(ini, SCHEMA, {"first_person": 1})
        raise AssertionError("a nofile setting was written")
    except nini.IniError as ex:
        assert ex.code == "bad_setting"
    for bad in ({"shaderpack": 1}, {"this_station_raise": 2}, {"nope": 1}):
        try:
            nini.apply_changes(ini, SCHEMA, bad)
            raise AssertionError(bad)
        except nini.IniError as ex:
            assert ex.code == "bad_setting", bad
    if not REAL_SCHEMA.is_file():
        return "the real schema is not here (build/ or manager/payload): checked against a small one only"
    schema = json.loads(REAL_SCHEMA.read_text("utf-8"))
    table = nini.editable(schema)
    for key, s in table.items():  # every setting: its default written and read back is its default
        d = float(s["default"])
        if nini.omitted(s, d):
            continue
        assert nini.parse(s, nini.format_value(s, d)) == nini.clamp(s, d), key
    assert "shaderpack" not in table and "first_person" not in table and not [k for k in table if k.startswith("this_station")]
    return f"{len(table)} settings of the real schema round-trip"


def test_settings_api():
    e = Env("settings")
    try:
        os.environ["N3D_SETTINGS_SCHEMA"] = str(e.root / "missing.json")
        r = e.api.settings_get()
        assert r["ok"] and r["schema"] is None and r["schema_error"]["error"] == "no_schema"
        assert e.api.settings_set({"clouds": 0})["error"] == "no_schema" and not e.ini.exists()
        write_schema(e)
        original = "\ufeff# mine\r\nclouds=2\r\nmystery=5\r\nshaderpack=1\r\nshaderpack_file=X.zip\r\n"
        e.ini.write_bytes(original.encode("utf-8"))
        r = e.api.settings_get()
        assert r["ok"] and r["values"]["clouds"] == 2 and r["values"]["shadows"] == 0.65 and r["lines"] == {"clouds": "2"}
        assert r["ini"]["bom"] and r["ini"]["newline"] == "crlf" and r["unknown_keys"] == ["mystery", "shaderpack_file"]
        assert "first_person" not in r["values"] and "shaderpack" not in r["values"]
        assert {f["id"] for f in r["files"]} >= {"nimby3d.ini", "nimby3d_stations.txt", "nimby3d_probe.log", "shaderpacks", "state"}
        r = e.api.settings_set({"shadows": 0.3, "sun_date": 1224})
        assert r["ok"] and r["written"] and r["result"] == ["shadows", "sun_date"]
        text = e.ini.read_bytes().decode("utf-8")
        assert text.startswith("\ufeff# mine\r\nclouds=2\r\nmystery=5\r\nshaderpack=1\r\nshaderpack_file=X.zip\r\n") and text.endswith("shadows=0.30\r\nsun_date=12-24\r\n"), text
        assert e.api.settings_set({"shadows": "x"})["error"] == "bad_value"
        assert e.api.settings_set({"first_person": 1})["error"] == "bad_setting"
        r = e.api.settings_reset_all()
        assert r["ok"] and sorted(r["result"]) == ["clouds", "shadows", "sun_date"]
        assert e.ini.read_bytes().decode("utf-8") == "\ufeff# mine\r\nmystery=5\r\nshaderpack=1\r\nshaderpack_file=X.zip\r\n# NIMBY 3D settings (the panel in the game writes this file: F10)\r\n"
        ev = e.api.events(0, 0)["events"]
        assert any(x.get("key") == "settings_reset" for x in ev) and any(x.get("key") == "settings_written" for x in ev)
        assert not list(e.game.glob("*.nimby3d-new")), "no temporary file is left"
        assert e.api.open_game_file("nimby3d.ini")["dry"] and e.api.open_game_file("..\\x")["error"] == "bad_file"
        # through the page interface, as a page calls it
        r = e.api.page_call("settings_get", {})
        assert r["ok"] and r["result"]["values"]["clouds"] == 1
        assert e.api.page_call("settings_set", {"changes": {"nope": 1}})["error"] == "bad_setting"
    finally:
        e.close()


# ---------------------------------------------------------------- shader packs

def test_pack_import_and_remove():
    e = Env("packs_files")
    packs.recycle = fake_recycle
    try:
        assert not e.packs.exists()
        good = make_zip(e.root / "in" / "Good Pack.zip", {"shaders/final.fsh": "void main(){}", "shaders/shaders.properties": ""})
        nested = make_zip(e.root / "in" / "Nested.zip", {"Nested v2/shaders/composite.fsh": "x", "Nested v2/readme.txt": "x"})
        notpack = make_zip(e.root / "in" / "Textures.zip", {"assets/minecraft/textures/a.png": "x"})
        notzip = e.root / "in" / "Broken.zip"
        notzip.write_bytes(b"not a zip at all")
        r = e.api.packs_import(str(good))
        assert r["ok"] and r["name"] == "Good Pack.zip" and (e.packs / "Good Pack.zip").read_bytes() == good.read_bytes(), r
        assert e.packs.is_dir(), "the shader packs folder is made when missing"
        assert e.api.packs_import(str(nested))["ok"], "a shaders folder inside a top folder counts (src/iris/source.h)"
        assert e.api.packs_import(str(notpack))["error"] == "not_a_pack"
        assert e.api.packs_import(str(notzip))["error"] == "not_a_zip"
        assert e.api.packs_import(str(e.root / "in" / "none.zip"))["error"] == "pack_missing"
        txt = e.root / "in" / "pack.txt"
        txt.write_text("x")
        assert e.api.packs_import(str(txt))["error"] == "not_a_pack"
        # the same name again: refused, then replaced (the old one into the bin)
        assert e.api.packs_import(str(good))["error"] == "pack_exists" and not BIN
        good.write_bytes(make_zip(e.root / "in2" / "Good Pack.zip", {"shaders/final.fsh": "v2"}).read_bytes())
        assert e.api.packs_import(str(good), True)["ok"] and BIN == [e.packs / "Good Pack.zip"]
        with zipfile.ZipFile(e.packs / "Good Pack.zip") as z:
            assert z.read("shaders/final.fsh") == b"v2"
        # folders
        folder = e.root / "in" / "My Folder Pack"
        shutil.copytree(PACK, folder)
        assert e.api.packs_import(str(folder))["ok"] and (e.packs / "My Folder Pack" / "shaders").is_dir()
        empty = e.root / "in" / "Empty"
        (empty / "textures").mkdir(parents=True)
        assert e.api.packs_import(str(empty))["error"] == "not_a_pack"
        assert e.api.packs_import(str(e.packs / "Nested.zip"))["error"] == "already_there"
        assert not list(e.packs.glob(".*nimby3d-new")), "no half-copied pack is left"
        # the list, as the panel orders it: known packs first (none here), then by name
        lst = e.api.packs_list()
        assert lst["ok"] and [p["name"] for p in lst["packs"]] == ["Good Pack.zip", "My Folder Pack", "Nested.zip"], lst["packs"]
        assert lst["packs"][1]["kind"] == "folder" and lst["packs"][1]["files"] > 3 and lst["packs"][0]["size"] > 0
        # remove: into the bin (never deleted); one chosen in nimby3d.ini turns the packs off
        assert e.api.packs_select("Nested.zip")["ok"]
        r = e.api.packs_remove("Nested.zip")
        assert r["ok"] and r["recycled"] and r["turned_off"] and BIN[-1] == e.packs / "Nested.zip" and not (e.packs / "Nested.zip").exists()
        assert (ROOT / "bin").is_dir() and any(p.name.endswith("Nested.zip") for p in (ROOT / "bin").iterdir())
        assert nini.IniText.load(e.ini).get("shaderpack") == "0"
        r = e.api.packs_remove("My Folder Pack")
        assert r["ok"] and not r["turned_off"] and not (e.packs / "My Folder Pack").exists()
        for bad in ("..", "../game", "a/b", "C:\\x", "", "Missing.zip"):
            assert e.api.packs_remove(bad)["error"] in ("bad_pack", "pack_missing"), bad
        assert (e.game / "NimbyRails.exe").exists(), "nothing outside the packs folder is touched"
        # the shell call the Recycle Bin uses, tried with a copy (nothing goes into the real Recycle Bin)
        scratch = e.root / "copy_me.txt"
        scratch.write_text("x")
        rc, aborted = packs.shell_file_op(packs.FO_COPY, str(scratch), str(e.root / "copied.txt"),
                                          packs.FOF_SILENT | packs.FOF_NOCONFIRMATION | packs.FOF_NOERRORUI)
        assert rc == 0 and not aborted and (e.root / "copied.txt").read_text() == "x"
        # the real function is never reached through the page: swap it for one that fails
        packs.recycle = never_recycle
        assert e.api.packs_import(str(good))["error"] == "pack_exists"
    finally:
        packs.recycle = fake_recycle
        e.close()


def setup_packs(e: Env) -> tuple[str, str, str]:
    """Three packs made of the test packs: a ZIP whose name the add-on knows, another ZIP, a folder."""
    a = pack_zip_from(PACK, e.packs / "BSL_test v1.zip").name
    b = pack_zip_from(PACK, e.packs / "Other Pack.zip", "Other Pack/").name
    c = "Folder Pack"
    shutil.copytree(PACK, e.packs / c)
    return a, b, c


def test_pack_choice_and_option_memory():
    """The ini holds the options of one pack: choosing another keeps the first one's in the state folder and brings
    them back with it. Everything else in nimby3d.ini stays."""
    e = Env("packs_choice")
    try:
        a, b, c = setup_packs(e)
        os.environ["N3D_PACKINFO"] = str(e.root / "no_tool.exe")  # options are only format-checked here
        e.ini.write_bytes(b"# mine\nclouds=2\n")
        lst = e.api.packs_list()
        assert [p["name"] for p in lst["packs"]] == [a, c, b] and lst["packs"][0]["known"], "a known pack first, as the panel lists them"
        assert lst["selection"]["enabled"] is False and lst["selection"]["owner"] == "" and not lst["packinfo"]["exists"]
        assert e.api.packs_enable(True)["ok"]
        ini = nini.IniText.load(e.ini)
        assert ini.get("shaderpack") == "1" and ini.get("shaderpack_file") == a, "turned on: the first the panel lists, by name"
        r = e.api.packs_save_options(a, "", {"BLOOM": "false", "FOG_STRENGTH": "2.0"})
        assert r["ok"] and r["result"]["in_ini"]
        assert nini.IniText.load(e.ini).get("shaderpack_options") == "BLOOM=false FOG_STRENGTH=2.0"
        r = e.api.packs_save_options(a, "HIGH", {})
        assert r["error"] == "profile_unchecked" and r["params"]["name"] == "HIGH" and "n3d_packinfo.exe" in r["params"]["error"], \
            "no new profile without the pack reader to check it"
        assert "HIGH" in r["message"] and nini.IniText.load(e.ini).get("shaderpack_profile") is None
        # what a refusal carries: the page's text for bad_option takes {options}, the one for bad_profile {name}
        r = e.api.packs_save_options(a, "", {"BAD NAME": "1", "FINE": "1", "X": "a b"})
        assert r["error"] == "bad_option" and r["params"] == {"options": "BAD NAME=1, X=a b"} and r["message"] == "the pack does not take BAD NAME=1, X=a b", r
        assert e.api.packs_save_options(a, "", {"X": "a b"})["params"] == {"options": "X=a b"}
        r = e.api.packs_save_options(a, "two words", {})
        assert r["error"] == "bad_profile" and r["params"] == {"name": "two words"} and r["message"] == "the pack has no profile two words", r
        try:
            packs.save_options(nini.IniText.load(e.ini), a, "", ["BLOOM=false"], e.api._memory(), packs.scan(e.packs))
            raise AssertionError("options that are no NAME -> VALUE table were taken")
        except packs.PackError as ex:
            assert ex.code == "bad_request" and ex.params == {"message": "options must be NAME -> VALUE"} and str(ex) == "options must be NAME -> VALUE"
        assert nini.IniText.load(e.ini).get("shaderpack_options") == "BLOOM=false FOG_STRENGTH=2.0", "a refusal changes nothing"
        # a profile nimby3d.ini already holds for the pack (set in the game's panel, or when the reader was there) goes
        # back with the options the page sends; changing it stays refused
        ini = nini.IniText.load(e.ini)
        ini.set("shaderpack_profile", "HIGH")
        nini.write_atomic(e.ini, ini.to_bytes())
        assert e.api.packs_info(a)["current"]["profile"] == "HIGH"
        r = e.api.packs_save_options(a, "HIGH", {"BLOOM": "true"})
        assert r["ok"] and r["result"]["in_ini"] and r["result"]["profile"] == "HIGH", r
        ini = nini.IniText.load(e.ini)
        assert ini.get("shaderpack_profile") == "HIGH" and ini.get("shaderpack_options") == "BLOOM=true"
        r = e.api.packs_save_options(a, "LOW", {"BLOOM": "false"})
        assert r["error"] == "profile_unchecked" and r["params"]["name"] == "LOW" and nini.IniText.load(e.ini).get("shaderpack_options") == "BLOOM=true"
        assert e.api.packs_save_options(a, "", {"BLOOM": "false", "FOG_STRENGTH": "2.0"})["ok"], "taking the profile off needs no reader"
        assert nini.IniText.load(e.ini).get("shaderpack_profile") is None
        # the same for a pack that is not the one chosen: its profile is in the manager's memory
        e.api._memory().put(c, "LOW", "")
        assert e.api.packs_save_options(c, "LOW", {"FOG_STRENGTH": "2.0"})["ok"] and e.api.packs_save_options(c, "HIGH", {})["error"] == "profile_unchecked"
        e.api._memory().put(c, "", "")
        # another pack: A's options go to the memory, the ini has none for B
        r = e.api.packs_select(b.lower().upper())  # (names are compared as the add-on does, ignoring case)
        assert r["ok"] and r["result"]["name"] == b
        ini = nini.IniText.load(e.ini)
        assert ini.get("shaderpack_file") == b and ini.get("shaderpack_options") is None and ini.get("clouds") == "2"
        mem = json.loads((e.state / "shaderpack_options.json").read_text("utf-8"))["packs"]
        assert mem[a.lower()]["options"] == "BLOOM=false FOG_STRENGTH=2.0"
        # options of a pack not chosen: remembered only
        r = e.api.packs_save_options(c, "", {"BLOOM": "true"})
        assert r["ok"] and not r["result"]["in_ini"] and nini.IniText.load(e.ini).get("shaderpack_options") is None
        assert e.api.packs_save_options(b, "", {"SHADOW_RES": "2048"})["ok"]
        assert nini.IniText.load(e.ini).get("shaderpack_options") == "SHADOW_RES=2048"
        lst = e.api.packs_list()
        assert {p["name"]: (p["selected"], p["saved"]) for p in lst["packs"]} == {a: (False, True), b: (True, True), c: (False, True)}
        # back to A: its options return, B's are kept
        assert e.api.packs_select(a)["ok"]
        ini = nini.IniText.load(e.ini)
        assert ini.get("shaderpack_file") == a and ini.get("shaderpack_options") == "BLOOM=false FOG_STRENGTH=2.0"
        assert packs.Memory(e.state / "shaderpack_options.json").get(b)["options"] == "SHADOW_RES=2048"
        assert e.api.packs_select(c)["ok"] and nini.IniText.load(e.ini).get("shaderpack_options") == "BLOOM=true"
        # off and on again: the same pack
        assert e.api.packs_enable(False)["ok"]
        ini = nini.IniText.load(e.ini)
        assert ini.get("shaderpack") == "0" and ini.get("shaderpack_file") == c and ini.get("shaderpack_options") == "BLOOM=true"
        assert e.api.packs_enable(True)["ok"] and nini.IniText.load(e.ini).get("shaderpack") == "1"
        assert e.api.packs_select("Nope.zip")["error"] == "pack_missing"
        text = e.ini.read_text("utf-8")
        assert text.startswith("# mine\nclouds=2\n") and text.count("shaderpack_file=") == 1
        # the add-on's view of it: on, the folder named (shaderpack=1 + the name: src/addon.cpp load_settings)
        sel = packs.selection(nini.IniText.load(e.ini), packs.scan(e.packs))
        assert sel["enabled"] and sel["owner"] == c and sel["file"] == c
        # the info call without the pack reader: an error to show, the options still there
        r = e.api.packs_info(c)
        assert r["ok"] and r["info"] is None and r["error"]["error"] == "packinfo_missing" and r["current"]["options"] == {"BLOOM": "true"}
        r = e.api.packs_info(a)
        assert r["current"] == {"profile": "", "options": {"BLOOM": "false", "FOG_STRENGTH": "2.0"}, "source": "memory"}
        st = e.api.status()["status"]
        assert st["pack"] == {"enabled": True, "name": c}
    finally:
        e.close()


def test_pack_options_with_the_pack_reader():
    """With n3d_packinfo.exe: profiles and values are checked against the pack itself."""
    if not TOOL.is_file():
        return "skipped (no n3d_packinfo.exe in build/ or manager/payload/tools: it is built from tools/n3d_packinfo.cpp)"
    e = Env("packs_reader")
    try:
        a, b, c = setup_packs(e)
        os.environ["N3D_PACKINFO"] = str(TOOL)
        assert e.api.packs_select(c)["ok"]
        r = e.api.packs_info(c)
        assert r["ok"] and r["error"] is None and r["selected"], r
        info = r["info"]
        names = {o["name"]: o for o in info["options"]}
        assert [p["name"] for p in info["profiles"]] == ["LOW", "HIGH"] and names["BLOOM"]["kind"] == "toggle" and "2.0" in names["FOG_STRENGTH"]["values"]
        r = e.api.packs_info(c, "LOW")
        assert isinstance(r["profile_defaults"], dict) and set(r["profile_defaults"]) == set(names)
        assert e.api.packs_save_options(c, "low", {})["error"] == "bad_profile", "profiles are exact (case too)"
        assert e.api.packs_save_options(c, "", {"FOG_STRENGTH": "3.0"})["error"] == "bad_option", "only the pack's own values"
        assert e.api.packs_save_options(c, "", {"NOT_AN_OPTION": "1"})["error"] == "bad_option"
        r = e.api.packs_save_options(c, "LOW", {"FOG_STRENGTH": "2.0"})
        assert r["ok"] and r["result"]["in_ini"]
        ini = nini.IniText.load(e.ini)
        assert ini.get("shaderpack_profile") == "LOW" and ini.get("shaderpack_options") == "FOG_STRENGTH=2.0"
        # ZIPs, one with its pack in a folder of its own
        for name in (a, b):
            r = e.api.packs_info(name)
            assert r["ok"] and r["info"] and len(r["info"]["options"]) == len(names), (name, r.get("error"))
        bad = make_zip(e.packs / "Broken.zip", {"shaders/final.fsh": "x"})
        bad.write_bytes(b"garbage")
        r = e.api.packs_info("Broken.zip")
        assert r["ok"] and r["info"] is None and r["error"]["error"] == "packinfo_failed", r
        return f"{len(names)} options, {len(info['profiles'])} profiles"
    finally:
        e.close()


def test_pack_names_that_windows_reads_as_another():
    """The page names the pack to remove. Windows drops the dots and spaces at a name's end ("..." and ". ." are the
    shader packs folder itself, ".. " the folder above it, "Pack." is "Pack") and keeps some names for devices (NUL,
    CON, COM1 ...): none of these is a pack's name, so removing "..." cannot send the whole folder to the Recycle Bin."""
    e = Env("packs_names")
    recycled = []
    packs.recycle = lambda p: recycled.append(Path(p))
    try:
        a, b, c = setup_packs(e)
        before = sorted(p.name for p in e.packs.iterdir())
        for bad in ("...", "....", ". .", ".. ", " ..", ".", "..", c + ".", c + " ", " " + c, c + "...", a + ".", "nul", "NUL", "nul.zip", "CON", "com1",
                    "COM1.zip", "lpt9", "aux.txt", "prn", "CONIN$", "a/b", "a\\b", "..\\" + e.game.name, "C:", "C:pack.zip", "a:b", "a*b", "a?b", 'a"b',
                    "a<b>", "a|b", "tab\tname", "new\nline", ""):
            r = e.api.packs_remove(bad)
            assert r["error"] == "bad_pack" and r["params"] == {"name": bad}, (bad, r)
            assert e.api.packs_info(bad)["error"] == "bad_pack", bad
            assert e.api.packs_save_options(bad, "", {})["error"] == "bad_pack", bad
        for bad in (None, 5, b"x", ["a"]):
            try:
                packs._child(e.packs, bad)
                raise AssertionError(f"{bad!r} was taken as a pack's name")
            except packs.PackError as ex:
                assert ex.code == "bad_pack"
        assert recycled == [] and sorted(p.name for p in e.packs.iterdir()) == before
        for good in (a, c, "名字 v1.2.zip", "a..b", ".hidden", "Pack (1)", "console", "com10.zip", "nulls", "x.y.z"):
            assert packs._child(e.packs, good) == e.packs / good, good
        assert e.api.packs_remove("Missing.zip")["error"] == "pack_missing"
        assert e.api.packs_remove(c)["ok"] and recycled == [e.packs / c]
    finally:
        packs.recycle = fake_recycle
        e.close()


def test_pack_import_stops_what_is_no_pack_to_copy():
    """Importing copies what was picked into the shader packs folder. A folder that holds that folder (the .minecraft
    folder picked instead of a pack) would be copied into itself without end; a folder of any size was copied whole;
    and with "replace" the pack already there went to the Recycle Bin before the copy had worked."""
    import contextlib
    import io
    e = Env("packs_import")
    packs.recycle = fake_recycle
    limits = packs.MAX_PACK_BYTES, packs.MAX_PACK_FILES
    real_copy = shutil.copy2
    try:
        mc = e.root / "minecraft"
        store = mc / "shaderpacks"
        os.environ["N3D_SHADERPACKS"] = str(store)
        shutil.copytree(PACK, store / "Inner Pack")
        (mc / "shaders").mkdir()
        (mc / "shaders" / "final.fsh").write_text("void main(){}")  # (so that it passes for a pack)
        for src in (store, mc, e.root):
            r = e.api.packs_import(str(src))
            assert r["error"] == "holds_packs_folder" and r["params"] == {"name": src.name} and src.name in r["message"], (src, r)
        assert sorted(p.name for p in store.iterdir()) == ["Inner Pack"], "nothing was copied"
        # too many files, too many bytes: refused before anything is copied, a ZIP as well as a folder
        big = e.root / "in" / "Big Pack"
        shutil.copytree(PACK, big)
        count = sum(1 for p in big.rglob("*") if p.is_file())
        packs.MAX_PACK_FILES = count - 1
        r = e.api.packs_import(str(big))
        assert r["error"] == "pack_too_big" and r["params"] == {"name": "Big Pack", "gb": 4, "files": count - 1}, r
        assert r["message"] == f"Big Pack is too large to be a shader pack (more than 4 GB or {count - 1} files)"
        packs.MAX_PACK_FILES = count
        packs.MAX_PACK_BYTES = sum(p.stat().st_size for p in big.rglob("*") if p.is_file()) - 1
        assert e.api.packs_import(str(big))["error"] == "pack_too_big"
        zipped = pack_zip_from(PACK, e.root / "in" / "Zipped.zip")
        packs.MAX_PACK_BYTES = zipped.stat().st_size - 1
        assert e.api.packs_import(str(zipped))["error"] == "pack_too_big"
        assert sorted(p.name for p in store.iterdir()) == ["Inner Pack"], "and nothing half copied is left"
        packs.MAX_PACK_BYTES, packs.MAX_PACK_FILES = limits
        assert e.api.packs_import(str(big))["ok"] and e.api.packs_import(str(zipped))["ok"]
        # replace: the pack that is there goes to the bin only once the new one has been copied whole
        old = (store / "Zipped.zip").read_bytes()
        pack_zip_from(PACK, zipped, "Deeper/")
        new = zipped.read_bytes()
        assert new != old

        def disk_full(src, dst, **kw):
            Path(dst).write_bytes(b"half")
            raise OSError(28, "No space left on device")

        shutil.copy2 = disk_full
        with contextlib.redirect_stderr(io.StringIO()):
            r = e.api.packs_import(str(zipped), True)
        shutil.copy2 = real_copy
        assert r["ok"] is False and BIN == [] and (store / "Zipped.zip").read_bytes() == old, r
        packs.MAX_PACK_BYTES = 10
        assert e.api.packs_import(str(zipped), True)["error"] == "pack_too_big" and BIN == [] and (store / "Zipped.zip").read_bytes() == old
        assert e.api.packs_import(str(big), True)["error"] == "pack_too_big" and BIN == [] and (store / "Big Pack" / "shaders").is_dir()
        packs.MAX_PACK_BYTES = limits[0]
        assert sorted(p.name for p in store.iterdir()) == ["Big Pack", "Inner Pack", "Zipped.zip"], "no temporary copy is left"
        assert e.api.packs_import(str(zipped), True)["ok"] and BIN == [store / "Zipped.zip"] and (store / "Zipped.zip").read_bytes() == new
    finally:
        shutil.copy2 = real_copy
        packs.MAX_PACK_BYTES, packs.MAX_PACK_FILES = limits
        packs.recycle = fake_recycle
        e.close()


# ---------------------------------------------------------------- the page registry's backend

class StubTrainsError(Exception):
    """As the train editor's TrainsError: a code, an English text, and a Chinese one in `zh` (or None)."""

    def __init__(self, code, text, zh=None):
        super().__init__(text)
        self.code = code
        self.zh = zh


class StubTrainsApi:
    made = 0

    def __init__(self, ctx):
        StubTrainsApi.made += 1
        self.ctx = ctx

    def hello(self, x=0, **kw):
        return {"x": x, "kw": kw, "game": self.ctx.game_dir(), "state": self.ctx.state_dir, "mods": self.ctx.local_mods_dir(),
                "workshop": self.ctx.workshop_dirs(), "thread": threading.current_thread().name, "tuple": (1, 2)}

    def say(self, text):
        self.ctx.log(f"trains: {text}")
        return True

    def fail(self):
        raise ValueError("the model has no wheels")

    def refuse(self, zh=None):
        raise StubTrainsError("no_wheels", "the model has no wheels", zh)

    def _secret(self):
        return "no"

    attribute = 5


def test_trains_routing_with_a_stub():
    e = Env("trains")
    real = sys.modules.get("trains")
    server = None
    try:
        # no module: a clean error
        sys.modules["trains"] = None  # (import of trains stops here: as when manager/trains.py is not there)
        r = e.api.page_call("trains.hello", {})
        assert r == {"ok": False, "error": "no_train_editor", "message": "train editor not installed", "params": {}}, r
        stub = types.ModuleType("trains")
        stub.TrainsApi = StubTrainsApi
        sys.modules["trains"] = stub
        StubTrainsApi.made = 0
        mods = e.root / "Saved Games" / "mods"
        ws1, ws2 = e.root / "lib1" / "1134710", e.root / "lib2" / "1134710"
        for d in (mods, ws1, ws2):
            d.mkdir(parents=True)
        os.environ.update(N3D_MODS_DIR=str(mods), N3D_WORKSHOP_DIRS=os.pathsep.join([str(ws1), str(ws2), str(e.root / "missing")]))
        r = e.api.page_call("trains.hello", {"x": 3, "y": "z"})
        assert r["ok"], r
        res = r["result"]
        assert res["x"] == 3 and res["kw"] == {"y": "z"} and res["game"] == str(e.game) and res["state"] == str(e.state)
        assert res["mods"] == str(mods) and res["workshop"] == [str(ws1), str(ws2)] and res["tuple"] == [1, 2]
        assert res["thread"].startswith("n3d-page"), "on a worker thread"
        assert e.api.page_call("trains.hello", [7])["result"]["x"] == 7, "a list of arguments works too"
        assert StubTrainsApi.made == 1, "made once"
        r = e.api.page_call("trains.fail", {})
        assert r["ok"] is False and r["message"] == "the model has no wheels" and "message_zh" not in r, r
        # an error that carries its Chinese text (the train editor's TrainsError.zh): handed on as message_zh
        r = e.api.page_call("trains.refuse", {"zh": "模型没有车轮"})
        assert r == {"ok": False, "error": "no_wheels", "message": "the model has no wheels", "params": {"message": "the model has no wheels"},
                     "message_zh": "模型没有车轮"}, r
        for zh in (None, "", 5, ["模型"]):
            r = e.api.page_call("trains.refuse", {"zh": zh})
            assert r["error"] == "no_wheels" and r["message"] == "the model has no wheels" and "message_zh" not in r, (zh, r)
        for bad in ("trains._secret", "trains.attribute", "trains.nope", "trains.", "trains.__init__", "trains.a.b"):
            assert e.api.page_call(bad, {})["error"] == "no_such_call", bad
        assert e.api.page_call("trains.hello", "text")["error"] == "bad_request"
        assert e.api.page_call("trains.hello", {"nope_positional": 1, "x": 1})["ok"], "keyword arguments the method takes in **kw"
        assert e.api.page_call("trains.say", {})["error"] == "bad_request", "a missing argument"
        assert e.api.page_call("trains.say", {"text": "hi"})["result"] is True
        assert any(ev["type"] == "log" and ev["text"] == "trains: hi" for ev in e.api.events(0, 0)["events"]), "ctx.log goes to the activity log"
        # the Api's own methods through the same door; never the door itself or the long poll
        assert e.api.page_call("hello", {})["result"]["ok"] and e.api.page_call("page_call", {})["error"] == "no_such_call"
        assert e.api.page_call("events", {})["error"] == "no_such_call" and e.api.page_call("_run", {})["error"] == "no_such_call"
        # over HTTP (browser mode)
        server, token = mgr.serve(e.api)
        base = f"http://127.0.0.1:{server.server_address[1]}"
        code, body, _ = _http(base, "page_call", "trains.hello", {"x": 5}, token=token)
        assert code == 200 and body["ok"] and body["result"]["x"] == 5, body
        code, body, _ = _http(base, "page_call", "trains.refuse", {"zh": "模型没有车轮"}, token=token)
        assert code == 200 and body["error"] == "no_wheels" and body["message_zh"] == "模型没有车轮", body
        big = "w" * 300000
        code, body, _ = _http(base, "page_call", "trains.hello", {"x": big}, token=token)
        assert code == 200 and len(body["result"]["x"]) == 300000, "a page may send more than an ordinary call"
        assert _http(base, "status", big, token=token)[0] == 413, "an ordinary call may not"
        import urllib.request
        req = urllib.request.Request(base + "/api/trains.hello", data=json.dumps({"args": {"x": 6}}).encode(), method="POST",
                                     headers={"Content-Type": "application/json", "X-Nimby3D-Token": token})
        with urllib.request.build_opener(urllib.request.ProxyHandler({})).open(req, timeout=20) as resp:
            assert json.loads(resp.read())["result"]["x"] == 6, "POST /api/trains.<method> as well"
        assert _http(base, "trains.hello", token=None)[0] == 401
        # a refused call with a body on a kept-alive connection (another tab with an old token): the next call on it still works
        import http.client
        conn = http.client.HTTPConnection("127.0.0.1", server.server_address[1], timeout=20)
        for tok, want in (("old-token", 401), (token, 200), ("x", 401), (token, 200)):
            conn.request("POST", "/api/status", body=json.dumps({"args": []}), headers={"Content-Type": "application/json", "X-Nimby3D-Token": tok})
            resp = conn.getresponse()
            resp.read()
            assert resp.status == want, (tok, resp.status)
        conn.request("POST", "/api/nope", body="{}", headers={"X-Nimby3D-Token": token})
        assert conn.getresponse().status == 404
        conn.close()
        # ... and the refusal itself arrives, however much was sent with the call (not a connection that breaks)
        for size in (1000, 70000, 300000, 3000000):
            code, body, _ = _http(base, "status", "w" * size, token="old-token")
            assert code == 401 and body == {"ok": False, "error": "token"}, (size, code, body)
        # the page's own files: the new scripts, the train editor's when there, nothing else
        for path in ("/page_packs.js", "/page_settings.js", "/app.js", "/"):
            assert _http(base, "", method="GET", path=path)[0] == 200, path
        missing = 200 if (mgr.UI / "train_editor.js").is_file() else 404
        assert _http(base, "", method="GET", path="/train_editor.js")[0] == missing
        for path in ("/../app.py", "/%2e%2e/app.py", "/..%5capp.py", "/.hidden.js", "/assets/../../app.py", "/C:/Windows/win.ini"):
            assert _http(base, "", method="GET", path=path)[0] == 404, path
        # file dialogs for pages (answered by the test variables in headless mode)
        os.environ["N3D_TEST_PICK_FILE"] = str(e.root / "chosen.json")
        assert e.api.page_call("pick_file", {"title": "x", "filters": [["Models (json)", "*.json;*.gov"]], "save": True, "name": "a.json"})["result"]["path"] == str(e.root / "chosen.json")
        os.environ["N3D_TEST_PICK_FILE"] = ""
        assert e.api.pick_file()["path"] is None
        os.environ.pop("N3D_TEST_PICK_FILE")
        assert e.api.pick_file()["error"] == "no_dialog" and e.api.pick_dir()["error"] == "no_dialog"
        os.environ["N3D_TEST_PICK_DIR"] = str(e.root)
        assert e.api.page_call("pick_dir", {"title": "x"})["result"]["path"] == str(e.root)
    finally:
        if server:
            server.shutdown()
            server.server_close()
        if real is not None:
            sys.modules["trains"] = real
        else:
            sys.modules.pop("trains", None)
        e.api._trains_api = None
        e.close()


def _webview_or_stub():
    """pywebview when this Python has it (the package's own runtime does), else a stand-in with what pick_file reads.
    Returns (module, real)."""
    try:
        import webview
        return webview, True
    except Exception:  # noqa: BLE001
        stub = types.ModuleType("webview")
        stub.FileDialog = types.SimpleNamespace(OPEN=10, FOLDER=20, SAVE=30)
        sys.modules["webview"] = stub
        return stub, False


def test_file_names_proposed_by_a_page():
    """A page proposes the name a save dialog opens with (pick_file's `name`). Only a plain name Windows takes gets to
    the dialog: no folders, no characters or device names Windows refuses (the dialog then fails before it is shown,
    which looks like "cancelled")."""
    import dialogs
    table = {"a.json": "a.json", "C:\\x\\y?.json": "y_.json", "../../etc/passwd": "passwd", "..\\..\\Windows\\evil.json": "evil.json", "..": "", "...": "",
             "nul.txt": "", "con": "", "COM1.json": "", "a<b>:c.gov": "a_b__c.gov", "  name.  ": "name", "": "", None: "", "tab\there.json": "tab_here.json",
             "名字 1.gov": "名字 1.gov", "a\x00b.json": "a_b.json", 'x"y|z*.json': "x_y_z_.json", 5: "5", "___": "", "dir/": "", "new\r\nline.json": "new__line.json"}
    for name, want in table.items():
        assert dialogs.safe_file_name(name) == want, (name, dialogs.safe_file_name(name))
    long = dialogs.safe_file_name("x" * 300 + ".json")
    assert len(long) == 150 and long.endswith(".json") and len(dialogs.safe_file_name("y" * 500)) == 150
    # the window's own dialog gets the same name, the title without control characters, and only patterns that are patterns
    e = Env("pick_names")
    webview, real = _webview_or_stub()
    seen = []

    class Window:
        def create_file_dialog(self, kind, directory="", allow_multiple=False, save_filename="", file_types=()):
            seen.append((kind, directory, save_filename, tuple(file_types)))
            return ("C:\\chosen\\" + (save_filename or "none"),)

    api = mgr.Api(mgr.Settings(e.state / "settings.json"), "window", dry_shell=True)
    api._window = Window()
    try:
        r = api.pick_file("Export\r\nmodel", [["Models", "*.json"], ["bad", "*.json|cmd"], ["worse", "..\\*"], "text"], True, "..\\..\\Windows\\evil?.json")
        assert r == {"ok": True, "path": "C:\\chosen\\evil_.json"}, r
        assert seen[-1] == (webview.FileDialog.SAVE, "", "evil_.json", ("Models (*.json)", "All files (*.*)")), seen[-1]
        assert api.pick_file("t", None, True, "nul")["ok"] and seen[-1][2] == "" and seen[-1][0] == webview.FileDialog.SAVE
        assert api.pick_file("t", [["Any", "*.*"]], False, "x.json")["ok"] and seen[-1][0] == webview.FileDialog.OPEN and seen[-1][3] == ("Any (*.*)",)
        assert api.page_call("pick_file", {"save": True, "name": "a/b/c.gov"})["result"]["path"] == "C:\\chosen\\c.gov"
    finally:
        if not real:
            sys.modules.pop("webview", None)
        api._shutdown()
        e.close()
    return "with pywebview" if real else "with a stand-in for pywebview (not in this Python)"


class _FakeEvent:
    def __init__(self):
        self.handlers = []

    def __iadd__(self, fn):
        self.handlers.append(fn)
        return self

    def fire(self):
        for fn in list(self.handlers):
            fn()


class _FakeWindow:
    """What WindowGuard uses of a pywebview window: its uid, the backend's address of the page shown, the events it
    listens to and load_url."""
    uid = "master"

    def __init__(self):
        self.url = None
        self.loads = []
        self.events = types.SimpleNamespace(loaded=_FakeEvent(), before_show=_FakeEvent())
        self.gui = types.SimpleNamespace(get_current_url=lambda uid: self.url, os=os)
        self._functions = {}  # (pywebview's table of extra functions for the window)

    def load_url(self, url):
        self.loads.append(url)


def test_window_calls_are_for_the_manager_s_own_page():
    """Window mode: pywebview hands its js_api object to whatever page the window shows, again after every navigation,
    and resolves the name a page calls with getattr, dots included. The manager gives it a gate, not the Api: the
    public calls while the window shows the manager's own page, nothing at all on any other page; and the window is
    sent back. Checked here with a stand-in window and, when this Python has pywebview, with pywebview's own code that
    lists the functions for a page and resolves a call (no real window is opened)."""
    import contextlib
    import inspect
    import io
    e = Env("window_guard")
    origin = "http://127.0.0.1:50123"
    window = _FakeWindow()
    api = e.api
    api._window = window  # (as run_window sets it: the Api's own way to the window, which no page may reach)
    guard = mgr.WindowGuard(api, origin + "/")
    gate = guard.js_api
    guard.attach(window)
    said = io.StringIO()

    def reachable(name: str):
        """As pywebview's js_bridge_call finds what to call for a name (util.py: the window's table of functions,
        then js_api attribute by attribute)."""
        obj = gate
        for part in name.split("."):
            obj = getattr(obj, part, None)
            if obj is None:
                break
        return window._functions.get(name) or obj

    def again(url: str) -> bool:
        """The manager's own page under an address of its own (see WindowGuard.back)."""
        return guard.own(url) and url.startswith(origin + "/?again=") and url[len(origin + "/?again="):].isdigit()

    def is_refused(name: str) -> bool:
        """Nothing is found for the name, or what is found only refuses."""
        fn = reachable(name)
        if fn is None:
            return True
        try:
            fn()
        except PermissionError:
            return True
        except Exception:  # noqa: BLE001
            pass
        return False

    own = (origin + "/", origin + "/index.html", origin + "/#home", origin, origin + "/?x=1")
    foreign = (None, "", "about:blank", "file:///C:/Users/x/Downloads/page.html", "https://example.com/", origin + ".evil.example/", origin + "0/",
               "http://127.0.0.1:50124/", "http://localhost:50123/", "http://127.0.0.1:50123@evil.example/", "data:text/html,x", origin.replace("http", "https") + "/")
    try:
        with contextlib.redirect_stderr(said):
            for url in own:
                assert guard.own(url), url
            for url in foreign:
                assert not guard.own(url), url
            # no page yet, and any page that is not the manager's: no names are handed out and none resolves
            for url in foreign:
                window.url = url
                assert dir(gate) == [] and not guard.on_own_page(), url
                for name in ("status", "hello", "install", "remove", "page_call", "_run", "_window", "__class__", "__init__", "__dict__", "open_url"):
                    assert reachable(name) is None, (url, name)
                assert is_refused("_window.gui.os.getcwd") and is_refused("status.__globals__")
            assert guard.refused > 0, "a call from a page that is not the manager's is counted"
            time.sleep(0.3)
            assert len(window.loads) == 1 and again(window.loads[0]), "and the window is sent back to the manager's page (once a second at most)"
            # the manager's own page: every public call, nothing else
            window.url = origin + "/"
            refused = guard.refused
            assert sorted(dir(gate)) == sorted(mgr.PUBLIC)
            for name in mgr.PUBLIC:
                fn = reachable(name)
                assert inspect.isfunction(fn) and fn.__name__ == name, name
            assert reachable("hello")()["ok"] and reachable("status")()["ok"] and reachable("page_call")("hello", {})["ok"]
            assert reachable("set_pref")("theme", "dark")["ok"] and api._settings.get("theme") == "dark"
            assert guard.refused == refused
            refused_before = guard.refused
            # nothing but the calls: no private name, and no way on from a call to what is behind it (before: the Api
            # itself was given, and "_window.gui.os.system" led a page to the operating system)
            assert api._window.gui.os is os, "the stand-in window has the path the real one has"
            for name in ("_run", "_shutdown", "_window", "_window.gui.os.system", "_settings", "_game", "__class__", "__class__.__init__", "__dict__",
                         "__getattribute__", "__reduce__", "__init__", "guard", "api", "calls", "nope", "", "status.__self__", "status.__globals__.os",
                         "status.__globals__.core", "status.__globals__.__builtins__.open", "status.__builtins__.open", "status.__closure__.cell_contents",
                         "status.__func__", "status.__wrapped__", "hello.__self__._window", "hello.__code__.co_consts.__class__.__base__.__subclasses__",
                         "status.__class__.__call__", "PUBLIC", "window", "js_api", "trains.hello", "hello.__name__.format", "status.__call__"):
                assert is_refused(name), name
            # (a dotted name is refused by the window's table before pywebview follows it: from a function object the
            # attributes alone lead on into Python's own types)
            fn = reachable("status")
            assert callable(fn.__code__.co_consts.__class__.__base__.__subclasses__) and isinstance(window._functions, dict) and len(window._functions) == 0
            assert fn.__globals__ == {"__builtins__": {}} and "__self__" not in dir(fn) and getattr(fn, "__self__", None) is None
            assert all(not isinstance(c.cell_contents, (mgr.Api, mgr.WindowGuard)) for c in fn.__closure__), "the cell holds the one method, not the Api"
            assert guard.refused > refused_before, "and counted"
            for value in (5, None, b"x"):
                try:
                    type(gate).__getattribute__(gate, value)
                    raise AssertionError("a name that is no text resolved")
                except (AttributeError, TypeError):
                    pass
            try:
                gate.anything = 1
                raise AssertionError("the gate took an attribute")
            except AttributeError:
                pass
            # the WebView2 control's NavigationStarting: anything but the manager's page is cancelled before it starts
            guard._last_back = 0.0
            window.loads.clear()
            for url, cancelled in [(u, False) for u in own if u != origin] + [(u, True) for u in foreign if u not in (None, "", "about:blank")] + [("about:blank", False)]:
                args = types.SimpleNamespace(Uri=url, Cancel=False, NavigationId=7)
                guard._navigation_starting(None, args)
                assert args.Cancel is cancelled, url
            guard._navigation_starting(None, object())  # (whatever the event gives: never an exception into the window's thread)
            # WebView2 reports a cancelled navigation as completed, and pywebview then puts its bridge into the page a
            # second time (the page's pending calls are lost). Where pywebview's handler could not be put behind the
            # guard's (as here), the page is loaded again
            time.sleep(0.9)
            assert len(window.loads) == 1 and again(window.loads[0]) and not guard.filtering
            # ... and where it could, pywebview does not hear of the cancelled navigation, and of every other
            passed = []
            guard._completed, guard.filtering = (lambda sender, args: passed.append(getattr(args, "NavigationId", None))), True
            away = types.SimpleNamespace(Uri="https://example.com/", Cancel=False, NavigationId=41)
            stay = types.SimpleNamespace(Uri=origin + "/", Cancel=False, NavigationId=42)
            guard._navigation_starting(None, away)
            guard._navigation_starting(None, stay)
            assert away.Cancel and not stay.Cancel and guard._cancelled == {41}
            for nav in (41, 42, 41):  # (the same number once more is another navigation)
                guard._navigation_completed(None, types.SimpleNamespace(NavigationId=nav))
            assert passed == [42, 41] and guard._cancelled == set()
            guard._navigation_completed(None, types.SimpleNamespace())  # (no number: passed on)
            assert len(passed) == 3
            guard._completed, guard.filtering = None, False
            time.sleep(0.3)
            assert len(window.loads) == 1, "no second load of the page"
            # a page that got shown all the same: back to the manager's page when it has loaded
            guard._last_back = 0.0
            window.loads.clear()
            window.url = "file:///C:/Users/x/Downloads/page.html"
            window.events.loaded.fire()
            time.sleep(0.3)
            assert len(window.loads) == 1 and again(window.loads[0])
            window.events.loaded.fire()  # (not again within the second)
            time.sleep(0.2)
            assert len(window.loads) == 1
            guard._last_back = 0.0
            window.events.loaded.fire()  # (later: again, under an address the window has not had: the control loads
            time.sleep(0.3)              # nothing when it is given the address it already shows)
            assert len(window.loads) == 2 and again(window.loads[1]) and window.loads[1] != window.loads[0]
            window.url = origin + "/"
            window.loads.clear()
            window.events.loaded.fire()
            time.sleep(0.2)
            assert window.loads == [] and guard._seen_own
            # without pywebview's Windows backend the hook fails quietly; the gate and the way back do not depend on it
            if "webview" not in sys.modules or not hasattr(sys.modules["webview"], "platforms"):
                window.events.before_show.fire()
                assert guard.hooked is False
        note = "stand-in window"
        webview, real = _webview_or_stub()
        if not real:
            sys.modules.pop("webview", None)
            return note + "; pywebview is not in this Python"
        # pywebview's own code (6.x util.py), driven with a stand-in window: the list of functions it would hand to the
        # page, and the call it would make for a message from the page
        import webview.util as wutil
        from webview.event import Event
        scripts, answers = [], []
        pyw = types.SimpleNamespace(uid="master", js_api_endpoint=None, text_select=False, zoomable=False, draggable=False, easy_drag=True,
                                    frameless=False, state={}, _functions=window._functions, _js_api=gate, _expose_lock=threading.Lock(),
                                    run_js=scripts.append, evaluate_js=answers.append)
        pyw.events = types.SimpleNamespace(before_load=Event(pyw, True), _pywebviewready=Event(pyw), loaded=Event(pyw))

        def handed_out() -> list:
            scripts.clear()
            pyw.events.loaded = Event(pyw)
            wutil.inject_pywebview("edgechromium", pyw)
            assert pyw.events.loaded.wait(10)
            finish = next(s for s in scripts if s.startswith("window.pywebview._createApi(JSON.parse('"))
            return json.loads(finish.split("JSON.parse('", 1)[1].split("'));", 1)[0])

        def call(name, params, wait=1.0):
            answers.clear()
            wutil.js_bridge_call(pyw, name, params, "id1")
            end = time.time() + wait
            while not answers and time.time() < end:
                time.sleep(0.02)
            return list(answers)

        with contextlib.redirect_stderr(said):
            window.url = origin + "/"
            listed = handed_out()
            assert sorted(f["func"] for f in listed) == sorted(mgr.PUBLIC) and all(f["params"] == [] for f in listed), listed
            got = call("hello", [])
            assert len(got) == 1 and got[0].startswith('window.pywebview._returnValuesCallbacks["hello"]["id1"]({value:') and '"ok": true' in got[0], got
            got = call("set_pref", ["theme", "light"])
            assert len(got) == 1 and "isError" not in got[0] and api._settings.get("theme") == "light"
            for name in ("_shutdown", "_window", "__class__", "nope"):
                assert call(name, [], 0.3) == [], name
            for name in ("_window.gui.os.getcwd", "status.__globals__.os.getcwd", "hello.__code__.co_consts.__class__.__base__.__subclasses__"):
                got = call(name, [])
                assert len(got) == 1 and "isError: true" in got[0] and "PermissionError" in got[0], (name, got)
            window.url = "https://example.com/"
            assert handed_out() == []
            refused = guard.refused
            for name in ("hello", "status", "remove"):
                assert call(name, [], 0.3) == [], name
            assert len(call("_window.gui.os.getcwd", [])) == 1
            assert guard.refused == refused + 4 and api._settings.get("theme") == "light"
        import importlib.metadata
        return note + f" and pywebview {importlib.metadata.version('pywebview')}'s own function list and call resolution"
    finally:
        api._window = None
        e.close()


def test_local_mods_and_workshop_folders():
    """Where the train editor finds mods: the game's own folder beside the saves, each Steam library's Workshop folder."""
    e = Env("mods")
    try:
        saves = e.root / "Saved Games" / "Weird and Wry" / "NIMBY Rails"
        (saves / "mods").mkdir(parents=True)
        os.environ["N3D_SAVES_DIR"] = str(saves)
        assert mgr.local_mods_dir() == saves / "mods"
        os.environ["N3D_SAVES_DIR"] = str(e.root / "nowhere")
        found = mgr.local_mods_dir()
        assert found is None or found.name == "mods"
        lib = e.root / "Steam"
        game = lib / "steamapps" / "common" / "NIMBY Rails"
        ws = lib / "steamapps" / "workshop" / "content" / "1134710"
        ws.mkdir(parents=True)
        game.mkdir(parents=True)
        os.environ.pop("N3D_WORKSHOP_DIRS", None)
        assert ws in mgr.workshop_dirs(game), "the game's own library counts"
    finally:
        e.close()


# ---------------------------------------------------------------- appearance skins

def png_bytes(width: int, height: int, rgba=(200, 100, 50, 128)) -> bytes:
    """A PNG picture of one colour (written by hand: the tests need no picture library)."""
    def chunk(kind: bytes, data: bytes) -> bytes:
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))

    rows = (b"\0" + bytes(rgba) * width) * height
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)) + chunk(b"IDAT", zlib.compress(rows, 9)) + chunk(b"IEND", b"")


def webp_bytes(width: int, height: int) -> bytes:
    """What a WebP file begins with (the extended form, which states its size): enough for the manager, which reads
    a picture's kind and size from its beginning and hands the file on as it is."""
    body = b"WEBP" + b"VP8X" + struct.pack("<I", 10) + b"\x10\0\0\0" + (width - 1).to_bytes(3, "little") + (height - 1).to_bytes(3, "little")
    return b"RIFF" + struct.pack("<I", len(body)) + body


def jpeg_bytes(width: int, height: int) -> bytes:
    """What a JPEG file begins with, up to the part that states its size (and its end mark)."""
    return (b"\xff\xd8" + b"\xff\xe0" + struct.pack(">H", 16) + b"JFIF\0\x01\x01\0\0\x01\0\x01\0\0"
            + b"\xff\xc0" + struct.pack(">HBHHB", 17, 8, height, width, 3) + b"\x01\x11\0\x02\x11\x01\x03\x11\x01" + b"\xff\xd9")


def test_skin_preference_and_pictures():
    e = Env("skins")
    try:
        h = e.api.hello()
        assert h["prefs"]["skin"] == "classic" and h["skin_pictures"] == {}
        assert e.api.set_pref("skin", "sleepy")["ok"] and e.api.hello()["prefs"]["skin"] == "sleepy"
        assert mgr.Settings(e.state / "settings.json").get("skin") == "sleepy", "remembered between runs"
        assert e.api.set_pref("skin", "pink")["error"] == "bad_pref" and e.api.set_pref("skin", None)["error"] == "bad_pref"
        pics = e.root / "pics"
        pics.mkdir()
        (pics / "mine.png").write_bytes(png_bytes(300, 450))
        (pics / "mine.webp").write_bytes(webp_bytes(400, 600))
        (pics / "mine.jpg").write_bytes(jpeg_bytes(512, 768))
        (pics / "tiny.png").write_bytes(png_bytes(64, 64, (0, 0, 0, 0)))
        r = e.api.skin_set_picture("afternoon", str(pics / "mine.png"))
        assert r["ok"] and r["data"].startswith("data:image/png;base64,") and (r["width"], r["height"]) == (300, 450), r
        assert (e.state / "skins" / "afternoon.png").read_bytes() == (pics / "mine.png").read_bytes(), "a copy in the state folder"
        assert set(e.api.hello()["skin_pictures"]) == {"afternoon"}
        r = e.api.skin_set_picture("afternoon", str(pics / "mine.webp"))
        assert r["ok"] and r["data"].startswith("data:image/webp;base64,") and (r["width"], r["height"]) == (400, 600)
        assert not (e.state / "skins" / "afternoon.png").exists() and (e.state / "skins" / "afternoon.webp").exists(), "one picture a skin"
        r = e.api.page_call("skin_set_picture", {"skin": "nightshift", "path": str(pics / "mine.jpg")})
        assert r["ok"] and r["result"]["data"].startswith("data:image/jpeg;base64,") and r["result"]["width"] == 512
        assert e.api.skin_picture("nightshift")["height"] == 768
        # refused: the classic skin (no picture), unknown skins, not pictures, a type that does not match its name, sizes
        (pics / "text.png").write_text("not a picture")
        (pics / "mine.png").replace(pics / "really_png.jpg")
        big = pics / "big.png"
        with open(big, "wb") as f:
            f.write(b"\x89PNG\r\n\x1a\n")
            f.seek((9 << 20) - 1)
            f.write(b"\0")
        for skin, path, code in (("classic", pics / "mine.webp", "bad_skin"), ("pink", pics / "mine.webp", "bad_skin"),
                                 ("sleepy", pics / "text.png", "bad_picture"), ("sleepy", pics / "really_png.jpg", "bad_picture"),
                                 ("sleepy", pics / "tiny.png", "picture_size"), ("sleepy", big, "picture_too_big"),
                                 ("sleepy", pics / "none.png", "pack_missing"), ("sleepy", e.root / "settings.ini", "bad_picture")):
            assert e.api.skin_set_picture(skin, str(path))["error"] == code, (skin, path.name)
        assert not (e.state / "skins" / "sleepy.png").exists()
        # back to the default picture
        assert e.api.skin_reset_picture("afternoon")["ok"] and e.api.skin_picture("afternoon")["data"] is None
        assert not (e.state / "skins" / "afternoon.webp").exists() and set(e.api.hello()["skin_pictures"]) == {"nightshift"}
        assert e.api.skin_reset_picture("classic")["error"] == "bad_skin"
        # the shipped pictures: read by the same header reader (and as a picture library reads them, when this Python
        # has one), served to the page
        try:
            from PIL import Image
        except ImportError:
            Image = None
        shipped = sorted((mgr.UI / "skins").glob("*.webp"))
        assert {"afternoon.webp", "sleepy.webp", "nightshift.webp"} <= {p.name for p in shipped}, "each skin's picture is among the page's files"
        for p in shipped:
            info = mgr.picture_info(p.read_bytes())
            assert info and info[0] == "image/webp" and info[1] > 0 and info[2] > 0, p.name
            if Image is not None:
                with Image.open(p) as im:
                    assert info == ("image/webp", im.width, im.height), p.name
        server, token = mgr.serve(e.api)
        try:
            base = f"http://127.0.0.1:{server.server_address[1]}"
            code, body, hdr = _http(base, "", method="GET", path="/skins/afternoon.webp")
            assert code == 200 and hdr.get("Content-Type") == "image/webp" and body[:4] == b"RIFF"
            assert _http(base, "", method="GET", path="/skins/skins.json")[0] == 200
        finally:
            server.shutdown()
            server.server_close()
        return None if Image is not None else "without Pillow: the skins' pictures were read by the manager's own reader only"
    finally:
        e.close()


def test_make_skins():
    """tools/make_skins.py: the three skins' pictures from art/nimby3d-chan/v2 (never the painterly one), transparent,
    900 pixels high; a placeholder where a picture is missing; nothing else left in the folder."""
    if not (PROJECT / "tools" / "make_skins.py").is_file():
        return "skipped (tools/make_skins.py is not in this tree: the skins' pictures are made in the developer's)"
    try:
        from PIL import Image
    except ImportError:
        return "skipped (this Python has no Pillow, which tools/make_skins.py needs)"
    import make_skins
    out = ROOT / "skins_out"
    shutil.rmtree(out, ignore_errors=True)
    out.mkdir(parents=True)
    (out / "old_v1.png").write_bytes(b"old")
    r = make_skins.build(out=out, log=lambda *a: None)
    assert sorted(r["files"]) == sorted(["afternoon.webp", "afternoon_thumb.webp", "sleepy.webp", "sleepy_thumb.webp",
                                         "nightshift.webp", "nightshift_thumb.webp", "skins.json"])
    assert not (out / "old_v1.png").exists() and sorted(p.name for p in out.iterdir()) == sorted(r["files"])
    assert "painterly" not in json.dumps(r["sources"]) and "painterly" not in (out / "skins.json").read_text("utf-8")
    for skin in ("afternoon", "sleepy", "nightshift"):
        with Image.open(out / f"{skin}.webp") as im:
            assert im.height == 900 and im.mode == "RGBA" and im.getpixel((0, 0))[3] == 0, skin
    art = make_skins.ART / make_skins.SKINS["afternoon"]
    if art.is_file():
        assert r["sources"]["afternoon"] == art.name
    r = make_skins.build(art=ROOT / "no_art", out=out, log=lambda *a: None)
    assert r["sources"] == {"afternoon": None, "sleepy": None, "nightshift": None}
    with Image.open(out / "sleepy.webp") as im:
        assert im.height == 900 and im.mode == "RGBA"
    shutil.rmtree(out)
    shipped = json.loads((mgr.UI / "skins" / "skins.json").read_text("utf-8"))
    assert set(shipped["skins"]) == {"afternoon", "sleepy", "nightshift"} and all(shipped["skins"].values()), "the shipped skins come from the art"


# ---------------------------------------------------------------- the check-up

def write_log(e: Env, lines, tail: str = "") -> Path:
    """The add-on's log in the fake game folder: each line with its time in front and ended as the add-on's writer
    ends it (CR LF), then `tail` (a line the game is in the middle of writing)."""
    text = "".join(f"22:{i // 60 % 60:02d}:{i % 60:02d}.{i % 1000:03d} {line}\r\n" for i, line in enumerate(lines)) + tail
    p = e.game / mgr.HEALTH_LOG
    p.write_bytes(text.encode("utf-8"))
    e.api._health_memo = None  # (a log written again within the clock's tick, the same size: read again all the same)
    return p


def checked(r: dict, state: str) -> dict:
    """What every answer of the check-up has."""
    assert r["ok"] is True and r["state"] == state, r
    assert {"ok", "state", "when", "running", "version", "summary", "numbers", "issues", "text"} <= set(r), sorted(r)
    assert r["summary"] and all(set(s) == {"level", "en", "zh"} and s["level"] in ("good", "info", "warn", "bad") and s["en"] and s["zh"]
                                for s in r["summary"]), r["summary"]
    assert all({"kind", "code", "mod", "file", "en", "zh"} <= set(i) and i["kind"] in mgr.HEALTH_KINDS and i["en"] and i["zh"] for i in r["issues"]), r["issues"]
    assert r["text"].startswith("Nimby3D check-up\n") and f"state: {state};" in r["text"] and all(s["en"] in r["text"] for s in r["summary"]), r["text"]
    json.dumps(r)
    return r


def said(r: dict, lang: str = "en") -> str:
    return " ".join(s[lang] for s in r["summary"])


HEALTH_LINES = [
    "nimby3d started",
    'health: addon version="0.2.0"',
    "health: stock state=reading gen=1 in_use=0 watch=0",
    'health: issue gen=1 kind=manifest code=manifest_not_json mod="2890000001" file="manifest.json" detail="manifest.json is not JSON; not used"',
    'health: issue gen=1 kind=model code=hash_mismatch mod="My Trains" unit="E235" file="e235_lod0.gov" '
    'detail="not used (e235_lod0.gov is not the file the manifest names (its hash differs))"',
    "health: stock state=ready gen=1 in_use=1 mods=14 lists=9 units=320 compositions=41 manifests=3 models=25 refused=2 own=25 ms=1400 issues=2 watch=1",
    "health: gfx own_models=1 why=ok",
    "health: view state=open opened=1",
    "health: draw cars=120 own=80 generic=40 unassigned=5 on_card=12 card_mb=85.5",
    "the picture took 4 ms",
    "health: draw cars=96 own=90 generic=6 unassigned=0 on_card=14 card_mb=91.2",
    "a line that only speaks of health: draw cars=1 own=1",
    'health: name_of_a_later_addon answer=42 text="new in a later add-on"',
]


def test_check_up_says_what_the_addon_did():
    """Api.health(): each state it can be in, and of a log with health lines the numbers, the issues and the sentences."""
    e = Env("health")
    version = mgr.APP_VERSION
    real_scan = mgr.scan_health_log
    server = None
    try:
        mgr.APP_VERSION = "0.2.0"
        log = e.game / mgr.HEALTH_LOG
        # no game folder
        os.environ["N3D_GAME_DIR"] = str(e.root / "nowhere")
        r = checked(e.api.health(), "no_game")
        assert r["when"] is None and r["running"] is False and r["version"] is None and r["numbers"] == {} and r["issues"] == [] and "Home page" in said(r)
        os.environ["N3D_GAME_DIR"] = str(e.game)
        # no log: nothing installed, installed and not started yet, installed while the game runs, turned off
        r = checked(e.api.health(), "no_log")
        assert r["when"] is None and r["version"] is None and "not installed" in said(r) and "安装" in said(r, "zh")
        (e.game / "nimby3d.addon64").write_bytes(b"MZ")
        assert "Start NIMBY Rails once" in said(checked(e.api.health(), "no_log"))
        RUNNING["value"] = True
        r = checked(e.api.health(), "no_log")
        assert r["running"] is True and "installed after the game started" in said(r)
        RUNNING["value"] = False
        (e.game / "nimby3d.addon64").replace(e.game / ("nimby3d.addon64" + inst.DISABLED_SUFFIX))
        assert "turned off" in said(checked(e.api.health(), "no_log"))
        (e.game / ("nimby3d.addon64" + inst.DISABLED_SUFFIX)).replace(e.game / "nimby3d.addon64")
        # an empty log, one whose first line is still being written, one that cannot be read
        for raw in (b"", b"22:00:00.001 nimby3d star"):
            log.write_bytes(raw)
            e.api._health_memo = None
            assert "empty" in said(checked(e.api.health(), "no_log"))
        log.unlink()
        log.mkdir()  # (a folder of the log's name: there, and not to be opened as a file)
        r = checked(e.api.health(), "no_log")
        assert r["unreadable"] is True and "cannot be read" in said(r)
        log.rmdir()
        # the log of an add-on from before the health lines
        write_log(e, ["nimby3d started", "device 0x1234, 2560x1440", "a line that only speaks of health: stock state=ready"])
        r = checked(e.api.health(), "old_addon")
        assert r["when"] == int(log.stat().st_mtime) and r["version"] is None and r["numbers"] == {} and r["issues"] == [] and len(r["summary"]) == 3
        assert "older one" in said(r) and "Update on the Home page" in said(r) and "更新" in said(r, "zh")
        # health lines: the add-on against this manager's own version
        write_log(e, HEALTH_LINES)
        for manager, word in (("0.2.0", None), ("0.3.0", "older than this manager (0.3.0)"), ("0.1.9", "newer than this manager (0.1.9)"), ("dev", None)):
            mgr.APP_VERSION = manager
            r = checked(e.api.health(), "ok")
            assert (word in said(r)) if word else ("this manager" not in said(r)), (manager, said(r))
            assert 3 <= len(r["summary"]) <= 8 and f"manager {manager}; add-on 0.2.0" in r["text"]
        mgr.APP_VERSION = "0.2.0"
        r = checked(e.api.health(), "ok")
        assert r["version"] == "0.2.0" and r["when"] == int(log.stat().st_mtime) and r["running"] is False and r["partial"] is False and r["unreadable"] is False
        n = r["numbers"]
        assert n["addon"] == {"version": "0.2.0"} and n["stock"]["state"] == "ready" and n["stock"]["mods"] == 14 and n["stock"]["ms"] == 1400
        assert n["draw"] == {"cars": 96, "own": 90, "generic": 6, "unassigned": 0, "on_card": 14, "card_mb": 91.2}, "a name's last line is its state"
        assert n["gfx"] == {"own_models": 1, "why": "ok"} and n["view"] == {"state": "open", "opened": 1}
        assert n["name_of_a_later_addon"] == {"answer": 42, "text": "new in a later add-on"} and "issue" not in n and "issues_more" not in n
        assert [(i["kind"], i["code"], i["mod"], i["unit"], i["file"]) for i in r["issues"]] == [
            ("manifest", "manifest_not_json", "2890000001", "", "manifest.json"), ("model", "hash_mismatch", "My Trains", "E235", "e235_lod0.gov")]
        assert r["issues"][0]["en"] == "manifest.json is not JSON; not used" and r["issues"][0]["zh"] == mgr.ISSUE_TEXT["manifest_not_json"][1]
        assert "哈希" in r["issues"][1]["zh"] and r["issues_more"] == 0
        for word in ("ran in the game (version 0.2.0)", "is not running", "14 mods", "9 unit lists", "320 units", "3 model packs", "25 3D models in use",
                     "25 units have a 3D model of their own", "Of 96 train cars drawn, 90 use their own 3D model and 6 the generic one.",
                     "2 things were refused, skipped or cut by a limit (1 with model packs, 1 with models)"):
            assert word in said(r), (word, said(r))
        assert "graphics card" not in said(r) and "read number" not in said(r)
        for word in ("版本 0.2.0", "14 个模组", "320 种车辆", "画出的 96 节车厢中，90 节用的是自己的 3D 模型", "有 2 项内容被拒绝"):
            assert word in said(r, "zh"), (word, said(r, "zh"))
        assert r["stock_in_use"] == n["stock"]
        for word in ("stock: state=ready gen=1 in_use=1 mods=14 lists=9 units=320", 'name_of_a_later_addon: answer=42 text="new in a later add-on"', "Issues (2 listed)",
                     "- model/hash_mismatch mod=My Trains unit=E235 file=e235_lod0.gov: not used (e235_lod0.gov is not the file"):
            assert word in r["text"], (word, r["text"])
        # the mods are being read again while the game runs: what was read before stays in use until that is done
        lines = HEALTH_LINES + ["health: stock state=reading gen=2 in_use=1 watch=1"]
        write_log(e, lines, tail="22:59:59.000 health: stock state=ready gen=3 in_use=3 mods=99")
        RUNNING["value"] = True
        r = checked(e.api.health(), "ok")
        assert r["running"] is True and r["numbers"]["stock"] == {"state": "reading", "gen": 2, "in_use": 1, "watch": 1}, "a line without its end is not read yet"
        assert r["stock_in_use"]["gen"] == 1 and r["stock_in_use"]["mods"] == 14 and [i["code"] for i in r["issues"]] == ["manifest_not_json", "hash_mismatch"]
        for word in ("running now", "reading the mods right now (read number 2 of this session", "Until it has, what was read before stays in use: 14 mods", "2 things were refused"):
            assert word in said(r), (word, said(r))
        assert "继续使用之前读到的内容：14 个模组" in said(r, "zh")
        # ... and then the new read is in use: its issues, and those that name no read; the read before is history
        lines += ['health: issue gen=2 kind=limit code=limit_models_total mod="game" unit="X1" detail="not used (as many models are kept as there may be (4096))"',
                  'health: issue kind=gpu code=code_of_a_later_addon detail="the graphics card had no room left for the models"',
                  'health: issue gen=1 kind=model code=lod_missing mod="late" detail="of the read before, written late"',
                  "health: reload gen=2 ms=800 swap_ms=0.4 mods_added=1 mods_removed=0 lists_changed=1 packs_changed=0 other_changed=0 stock_changed=1 packs_read=1 packs_kept=2 "
                  "models_kept=24 models_new=0 models_gone=1 card_kept=12 card_freed=1",
                  "health: stock state=ready gen=2 in_use=2 mods=15 lists=9 units=330 compositions=41 manifests=3 models=24 refused=1 own=24 ms=800 issues=1 watch=1",
                  "health: gfx own_models=0 why=card"]
        write_log(e, lines)
        r = checked(e.api.health(), "ok")
        assert [(i["kind"], i["code"], i["mod"], i["n"]) for i in r["issues"]] == [("limit", "limit_models_total", "game", None), ("gpu", "code_of_a_later_addon", "", None)], \
            "the issues of the read in use, and those of no read"
        assert r["issues"][0]["zh"] == mgr.ISSUE_TEXT["limit_models_total"][1] and r["issues"][0]["en"].startswith("not used (as many models")
        assert r["issues"][1]["en"] == r["issues"][1]["zh"] == "the graphics card had no room left for the models", "a code not known here: the add-on's own sentence"
        assert r["numbers"]["reload"]["mods_added"] == 1 and r["numbers"]["reload"]["swap_ms"] == 0.4 and r["numbers"]["stock"]["mods"] == 15 and r["stock_in_use"]["gen"] == 2
        assert "bad" in {s["level"] for s in r["summary"]} and "This was read number 2" in said(r) and "This graphics card cannot" in said(r)
        assert "2 things were refused, skipped or cut by a limit (1 limits reached, 1 on the graphics card)" in said(r) and len(r["summary"]) <= 8
        # other things the last lines can say
        for last, word in (("health: gfx own_models=0 why=setting", "vehicle_models=0"), ("health: gfx own_models=0 why=reason_of_a_later_addon", "(reason: reason_of_a_later_addon)"),
                           ("health: stock state=off gen=2 in_use=2 watch=1", "trains=0"), ("health: draw cars=0 own=0 generic=0", "No train cars were in the picture")):
            write_log(e, lines + [last])
            assert word in said(checked(e.api.health(), "ok")), (last, said(e.api.health()))
        # a later read fails: the read before it stays in use, with its issues - to which the card's are added, some said twice
        card = ('health: issue gen=2 kind=gpu code=card_full mod="My Trains" unit="E235" '
                'detail="not sent to the card: the models on it take as much as they may (512 MB); its cars keep the generic model"')
        lines += ["health: stock state=reading gen=3 in_use=2 watch=1",
                  'health: issue gen=3 kind=other code=reload_failed detail="the mods could not be read again (out of memory?): what was read before stays in use"',
                  "health: stock state=failed gen=3 in_use=2 ms=120 issues=1 watch=1",
                  card,
                  'health: issue gen=2 kind=limit code=limit_frame_triangles n=7 detail="cars keep the generic model: the models in view have more triangles than a picture may draw (3000000)"',
                  card]
        write_log(e, lines)
        r = checked(e.api.health(), "ok")
        assert [i["code"] for i in r["issues"]] == ["reload_failed", "limit_models_total", "card_full", "limit_frame_triangles", "code_of_a_later_addon"], [i["code"] for i in r["issues"]]
        assert r["numbers"]["stock"] == {"state": "failed", "gen": 3, "in_use": 2, "ms": 120, "issues": 1, "watch": 1} and r["stock_in_use"]["mods"] == 15
        assert r["issues"][0]["zh"] == mgr.ISSUE_TEXT["reload_failed"][1] and r["issues"][2]["unit"] == "E235" and "显卡" in r["issues"][2]["zh"]
        assert r["issues"][3]["n"] == 7 and r["issues"][3]["en"].endswith("(3000000) (count: 7)") and r["issues"][3]["zh"].endswith("部分车厢使用通用模型（数量：7）。")
        assert "could not read the mods again (out of memory, or an error), so what was read before stays in use: 15 mods" in said(r) and "所以继续使用之前读到的内容：15 个模组" in said(r, "zh")
        assert "5 things were refused, skipped or cut by a limit (2 limits reached, 2 on the graphics card, 1 other)" in said(r)
        # ... fails once more: of the reads that failed, the last one's issues
        lines += ["health: stock state=reading gen=4 in_use=2 watch=1",
                  'health: issue gen=4 kind=list code=lists_failed detail="the lists could not be worked out (out of memory?)"',
                  'health: issue gen=4 kind=other code=reload_failed detail="the mods could not be read again (out of memory?): what was read before stays in use"',
                  'health: issue gen=3 kind=other code=code_written_late detail="of the read that failed before"',
                  "health: stock state=failed gen=4 in_use=2 ms=90 issues=2 watch=1"]
        write_log(e, lines)
        r = checked(e.api.health(), "ok")
        assert [i["code"] for i in r["issues"]] == ["lists_failed", "reload_failed", "limit_models_total", "card_full", "limit_frame_triangles", "code_of_a_later_addon"]
        # ... and then a read comes into use again
        lines += ["health: stock state=reading gen=5 in_use=2 watch=1",
                  "health: stock state=ready gen=5 in_use=5 mods=16 lists=10 units=331 compositions=41 manifests=3 models=25 refused=0 own=25 ms=700 issues=0 watch=1"]
        write_log(e, lines)
        r = checked(e.api.health(), "ok")
        assert [i["code"] for i in r["issues"]] == ["code_of_a_later_addon"] and r["stock_in_use"]["gen"] == 5 and "16 mods" in said(r) and "This was read number 5" in said(r)
        # the first read of all fails: nothing was read before
        write_log(e, ['health: addon version="0.2.0"', "health: stock state=reading gen=1 in_use=0 watch=0",
                      'health: issue gen=1 kind=list code=lists_failed detail="the lists could not be read (out of memory?)"',
                      "health: stock state=failed gen=1 in_use=1 mods=3 lists=0 units=0 compositions=0 manifests=0 models=0 refused=0 own=0 ms=30 issues=1 watch=0"])
        r = checked(e.api.health(), "ok")
        assert r["stock_in_use"] is None and [i["code"] for i in r["issues"]] == ["lists_failed"] and "车辆列表读取失败" in r["issues"][0]["zh"]
        assert "could not read the mods (out of memory, or an error): no train is told apart this time" in said(r) and "3 mods" not in said(r)
        # lines as an add-on might write them that names no read in use: the newest read any line speaks of
        write_log(e, ['health: addon version="0.2.0"', 'health: issue gen=1 kind=model code=lod_missing mod="one"', 'health: issue gen=2 kind=model code=lod_missing mod="two"',
                      'health: issue gen=1 kind=model code=lod_missing mod="late"', "health: stock state=failed gen=2"])
        r = checked(e.api.health(), "ok")
        assert [i["mod"] for i in r["issues"]] == ["two"] and r["stock_in_use"] is None
        RUNNING["value"] = False
        write_log(e, ['health: addon version="0.2.0"', "health: stock state=ready gen=1 in_use=1 mods=0 lists=1 units=40 manifests=0 models=0 refused=0", "health: view state=closed opened=0"])
        r = checked(e.api.health(), "ok")
        assert "Nothing was refused" in said(r) and "has not been opened" in said(r) and r["issues"] == [] and {s["level"] for s in r["summary"]} <= {"good", "info"}
        write_log(e, ["health: stock state=ready gen=1 refused=3"])
        r = checked(e.api.health(), "ok")
        assert r["version"] is None and "3 model packs or models were refused; the log does not say which" in said(r) and "add-on unknown" in r["text"]
        # the log is read again only when it has changed
        write_log(e, HEALTH_LINES)
        scans = []
        mgr.scan_health_log = lambda path: (scans.append(path), real_scan(path))[1]
        a, b = e.api.health(), e.api.health()
        assert a == b and len(scans) == 1
        with open(log, "ab") as f:
            f.write(b"23:00:00.000 health: draw cars=7 own=7 generic=0\r\n")
        assert e.api.health()["numbers"]["draw"]["cars"] == 7 and len(scans) == 2
        mgr.scan_health_log = real_scan
        # as the page asks: through the pages' door, and over HTTP
        assert e.api.page_call("health", {})["result"]["state"] == "ok"
        server, token = mgr.serve(e.api)
        code, body, _ = _http(f"http://127.0.0.1:{server.server_address[1]}", "health", token=token)
        assert code == 200 and body["ok"] and body["state"] == "ok" and body["numbers"]["draw"]["cars"] == 7 and "列车" not in body["text"]
        return f"{len(mgr.ISSUE_TEXT)} issue codes worded"
    finally:
        mgr.APP_VERSION, mgr.scan_health_log = version, real_scan
        RUNNING["value"] = False
        if server:
            server.shutdown()
            server.server_close()
        e.close()


def test_check_up_reads_any_log_without_failing():
    """The log is the add-on's, but the check-up trusts nothing in it: quotes that never close, names and keys it does
    not know, bytes that are no text, megabytes without a line's end, a log of 50 MB, more issues than there may be."""
    e = Env("health_odd")
    limits = mgr.HEALTH_SCAN_BYTES, mgr.HEALTH_HEAD_BYTES, mgr.HEALTH_SCAN_SECONDS
    log = e.game / mgr.HEALTH_LOG
    try:
        def read(raw: bytes) -> dict:
            log.write_bytes(raw)
            e.api._health_memo = None
            r = e.api.health()
            assert r["ok"] is True and r["state"] in ("ok", "old_addon", "no_log"), r
            json.dumps(r)
            return r

        head = b'22:00:00.001 health: addon version="0.2.0"\r\n'
        # quotes: what stands before one that never closes counts; \\ and \" inside a string
        r = read(head + b'22:00:01.000 health: stock state=ready gen=1 mods=3 bad="never closed lists=9\r\n'
                 + b'22:00:02.000 health: issue gen=1 kind=model code=file_unreadable mod="a \\"quoted\\" mod" file="sub\\\\file.gov" detail="a \\\\ and a \\" in it"\r\n'
                 + b'22:00:03.000 health: issue gen=1 kind=nonsense code="Not A Code!" mod=bare\r\n'
                 + b'22:00:04.000 health: issue\r\n')
        assert r["state"] == "ok" and r["numbers"]["stock"] == {"state": "ready", "gen": 1, "mods": 3}, r["numbers"]
        one, two, three = r["issues"]
        assert (one["mod"], one["file"], one["en"]) == ('a "quoted" mod', "sub\\file.gov", 'a \\ and a " in it') and one["zh"] == mgr.ISSUE_TEXT["file_unreadable"][1]
        assert (two["kind"], two["code"], two["mod"]) == ("other", "notacode", "bare") and "notacode" in two["en"] and "notacode" in two["zh"]
        assert (three["kind"], three["code"], three["mod"], three["file"]) == ("other", "unknown", "", "")
        # lines that are not health lines, and odd values in those that are
        r = read(head + b"\r\n".join([
            b"health: ", b"health:", b"22:00:01.000 health: UPPER x=1", b"22:00:01.100 health: name_" + b"x" * 40 + b" a=1",
            b"22:00:02.000 health: draw cars=5 =7 own=3",
            b"22:00:03.000 health: view state=open opened=99999999999999999999 x=1e9 y=-0.5 z=--3 w= q=\"\"",
            b"22:00:04.000 health: long text=\"" + b"y" * 9000 + b"\"",
            b"\x00\x01\x02\xff\xfe health: draw cars=7",
            b"22:00:05.000 health: utf8 text=\"\xe5\x88\x97\xe8\xbd\xa6 \xff\xfe ok\" tab=\"a\tb\"",
            b"22:00:06.000 health: wide " + b" ".join(b"k%d=%d" % (i, i) for i in range(50)),
        ] + [b"22:00:07.000 health: n%d v=%d" % (i, i) for i in range(70)]) + b"\r\n" + b"22:00:09.000 health: draw cars=999")
        n = r["numbers"]
        assert n["draw"] == {"cars": 5} and "upper" not in " ".join(n).lower() and "long" not in n and not [k for k in n if k.startswith("name_")], sorted(n)
        assert n["view"] == {"state": "open", "opened": "99999999999999999999", "x": "1e9", "y": -0.5, "z": "--3", "w": "", "q": ""}, n["view"]
        assert n["utf8"] == {"text": "列车 \ufffd\ufffd ok", "tab": "a b"} and len(n["wide"]) == mgr.HEALTH_KEYS and len(n) == mgr.HEALTH_NAMES
        # a name's line with nothing after it is its state too (nothing known), and line ends without the CR
        r = read(head.replace(b"\r\n", b"\n") + b"22:00:01.000 health: stock state=ready gen=1 mods=3\n22:00:02.000 health: stock\n22:00:03.000 health: draw cars=4\n")
        assert r["version"] == "0.2.0" and r["numbers"]["stock"] == {} and r["numbers"]["draw"] == {"cars": 4}
        # bytes that are no text at all, megabytes without a line's end, zeros: the lines after them are still found
        rubbish = bytes(range(256)) * 400
        r = read(head + rubbish + b"\r\n22:00:01.000 health: draw cars=8\r\n" + b"x" * (3 << 20) + b"\r\n22:00:02.000 health: view state=open opened=3\r\n"
                 + b"\0" * (1 << 20) + b"\n22:00:03.000 health: gfx own_models=1 why=ok\r\n" + rubbish)
        assert r["state"] == "ok" and r["numbers"]["draw"] == {"cars": 8} and r["numbers"]["view"]["opened"] == 3 and r["numbers"]["gfx"]["why"] == "ok"
        assert read(rubbish * 20)["state"] in ("old_addon", "no_log") and read(b"\xff" * 100000)["state"] == "no_log"
        # no more issues than there may be of one read, whatever the log holds; the rest are counted
        def issue(gen, i) -> bytes:
            return b'22:01:00.000 health: issue %skind=model code=lod_missing mod="mod%d" detail="d%d"\r\n' % (b"gen=%d " % gen if gen else b"", i, i)

        r = read(head + b"".join(issue(1, i) for i in range(64)) + b"22:01:01.000 health: issues_more gen=1 n=17\r\n22:01:02.000 health: stock state=ready gen=1 refused=81\r\n")
        assert len(r["issues"]) == 64 and r["issues_more"] == 17 and "81 things were refused" in said(r) and "and more" in said(r)
        assert "Issues (64 listed, 17 more not listed)" in r["text"]
        r = read(head + b"".join(issue(1, i) for i in range(100)) + b"22:01:02.000 health: stock state=ready gen=1\r\n")
        assert len(r["issues"]) == 64 and r["issues_more"] == 36 and r["issues"][63]["mod"] == "mod63", "an add-on that does not stop at 64 itself"
        r = read(head + b"".join(issue(None, i) for i in range(70)) + b"".join(issue(3, i) for i in range(5)))
        assert len(r["issues"]) == 69 and r["issues_more"] == 6 and r["issues"][0]["mod"] == "mod0" and r["issues"][5]["mod"] == "mod0"
        r = read(head + b"22:01:01.000 health: issues_more gen=1 n=17\r\n" + issue(2, 0) + b"22:01:02.000 health: stock state=ready gen=2\r\n")
        assert len(r["issues"]) == 1 and r["issues_more"] == 0, "what an older read left out is not the newest read's"
        r = read(head + issue(1, 0) + b"22:01:02.000 health: stock state=ready gen=2 refused=0\r\n")
        assert r["issues"] == [] and "Nothing was refused" in said(r), "nor are an older read's issues"
        # a log of 50 MB: read to its end, a line in its middle included
        filler = b"22:30:00.000 the picture took 4 ms: 96 cars, 14 models on the card, nothing new to say of it\r\n" * 12000
        mgr.HEALTH_SCAN_SECONDS = 120.0  # (however slow this disk is today: the limit itself is tried below)
        with open(log, "wb") as f:
            f.write(head + b"22:00:01.000 health: stock state=ready gen=1 mods=3\r\n")
            for i in range(50):
                f.write(filler)
                if i == 24:
                    f.write(b"22:40:00.000 health: view state=open opened=2\r\n")
            f.write(b"23:59:00.000 health: draw cars=11 own=11 generic=0\r\n")
        size = log.stat().st_size
        assert size > 50 << 20
        e.api._health_memo = None
        t = time.time()
        r = e.api.health()
        took = time.time() - t
        assert r["state"] == "ok" and r["partial"] is False and r["version"] == "0.2.0" and r["numbers"]["view"]["opened"] == 2 and r["numbers"]["draw"]["cars"] == 11
        assert took < 30, took
        # of a log larger than is read, the beginning and the end; and never for longer than the time allowed
        mgr.HEALTH_SCAN_BYTES, mgr.HEALTH_HEAD_BYTES = 4 << 20, 1 << 20
        e.api._health_memo = None
        r = e.api.health()
        assert r["state"] == "ok" and r["partial"] is True and r["version"] == "0.2.0" and r["numbers"]["stock"]["mods"] == 3 and r["numbers"]["draw"]["cars"] == 11
        assert "view" not in r["numbers"] and "very large" in said(r) and "日志非常大" in said(r, "zh")
        mgr.HEALTH_SCAN_BYTES, mgr.HEALTH_HEAD_BYTES, mgr.HEALTH_SCAN_SECONDS = limits[0], limits[1], 0.0
        e.api._health_memo = None
        t = time.time()
        r = e.api.health()
        assert r["ok"] is True and time.time() - t < 10
        assert (r["state"], r["partial"]) == ("ok", True) or (r["state"], r["unreadable"]) == ("no_log", True), "what was read in no time at all, or nothing"
        mgr.HEALTH_SCAN_SECONDS = 120.0
        r = e.api.health()
        assert r["state"] == "ok" and r["partial"] is False and r["numbers"]["view"]["opened"] == 2, "what ran out of time is not kept: read again"
        return f"a log of {size >> 20} MB read in {took:.2f} s"
    finally:
        mgr.HEALTH_SCAN_BYTES, mgr.HEALTH_HEAD_BYTES, mgr.HEALTH_SCAN_SECONDS = limits
        if log.is_file():
            log.unlink()  # (50 MB are not left behind)
        e.close()


def test_check_up_report_names_nobody():
    """The text for a bug report: no path beyond a mod folder's own name, no user name, whatever the log holds."""
    e = Env("health_private")
    keep = {k: os.environ.get(k) for k in ("USERNAME", "USERPROFILE")}
    try:
        os.environ.update(USERNAME="N3dPlayer", USERPROFILE="C:\\Users\\n3dplayer")
        assert {"N3dPlayer", "n3dplayer"} <= set(mgr.user_names())

        def quoted(text: str) -> str:
            return '"' + text.replace("\\", "\\\\").replace('"', '\\"') + '"'

        mod = "C:\\Users\\n3dplayer\\Saved Games\\Weird and Wry\\NIMBY Rails\\mods\\My Mod"
        file = mod + "\\nimby3d\\a.gov"
        write_log(e, [
            'health: addon version="0.2.0"',
            f"health: issue gen=1 kind=list code=code_of_a_later_addon mod={quoted(mod)} file={quoted(file)} detail={quoted('cannot read ' + file + ' (access denied)')}",
            'health: issue gen=1 kind=model code=hash_mismatch mod="n3dplayer trains" file="e.gov" detail="made by N3DPLAYER for n3dplayer"',
            "health: issue gen=1 kind=other code=another_later_code mod=\"X\" detail="
            + quoted("see \\\\server\\share\\n3dplayer\\log.txt and G:/Steam Games/steamapps/workshop/content/1134710/123/mod.txt"),
            "health: issue gen=1 kind=other code=another_later_code mod=" + quoted("mods\\Relative Mod") + " detail=" + quoted("kept in Users\\n3dplayer\\x"),
            "health: name_of_a_later_addon where=" + quoted("D:\\Games\\NIMBY Rails\\nimby3d_probe.log") + ' who="n3dplayer"',
            "health: stock state=ready gen=1 mods=2",
        ])
        r = checked(e.api.health(), "ok")
        a, b, c, d = r["issues"]
        assert (a["mod"], a["file"]) == ("My Mod", "a.gov") and a["en"] == a["zh"] == "cannot read a.gov (access denied)", a
        assert b["mod"] == "n3dplayer trains", "on the player's own screen a mod keeps its name"
        assert c["en"] == "see log.txt and mod.txt" and d["mod"] == "Relative Mod", (c, d)
        assert r["numbers"]["name_of_a_later_addon"]["where"] == "nimby3d_probe.log"

        def strings(v):
            if isinstance(v, dict):
                return [s for x in v.values() for s in strings(x)]
            if isinstance(v, list):
                return [s for x in v for s in strings(x)]
            return [v] if isinstance(v, str) else []

        for s in strings(r):
            assert ":\\" not in s and ":/" not in s and "\\\\server" not in s and "Saved Games" not in s and "steamapps" not in s, s
        text = r["text"]
        assert "n3dplayer" not in text.lower() and "<user>" in text, text
        for word in ("mod=My Mod", "file=a.gov", "mod=<user> trains", "made by <user> for <user>", "see log.txt and mod.txt", "who=<user>",
                     "mod=Relative Mod: kept in Users\\<user>\\x", "where=nimby3d_probe.log", "manager " + mgr.APP_VERSION):
            assert word in text, (word, text)
        # who counts as the person at this PC
        os.environ.update(USERNAME="User", USERPROFILE="C:\\Users\\Public")
        assert not {"User", "Public"} & set(mgr.user_names()), "names that say nothing of a person are left alone"
        os.environ.update(USERNAME="李雷", USERPROFILE="C:\\Users\\李雷")
        assert "李雷" in mgr.user_names() and mgr.without_person("李雷的模组 in C:\\Users\\李雷\\mods\\车") == "<user>的模组 in 车"
        assert mgr.without_paths("a.gov") == "a.gov" and mgr.without_paths("C:\\") == "" and mgr.without_paths("x C:/a/b/c.txt y") == "x c.txt y"
    finally:
        for k, v in keep.items():
            os.environ.pop(k, None) if v is None else os.environ.__setitem__(k, v)
        e.close()


# ---------------------------------------------------------------- new versions

NOTES = "## What is new\r\n\r\n* **Trains** have [models](https://evil.example/y) <b>now</b>\r\n* `a setting`\r\n\r\n<!-- not for readers -->\r\n" + "word " * 1000


class _Releases(http.server.BaseHTTPRequestHandler):
    """A stand-in for GitHub's API on 127.0.0.1: the path asked decides the answer."""

    def log_message(self, fmt, *args):
        pass

    def _send(self, code: int, body: bytes = b"", headers: dict | None = None) -> None:
        self.send_response(code)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        for k, v in (headers or {}).items():
            self.send_header(k, v)
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        from urllib.parse import unquote
        srv, p = self.server, self.path
        srv.seen.append((p, dict(self.headers)))

        def release(tag: str, body: str = "") -> bytes:
            return json.dumps({"tag_name": tag, "name": "Nimby3D", "body": body, "html_url": "https://evil.example/elsewhere", "draft": False}).encode()

        if p == "/good":
            self._send(200, release("v9.9.9", NOTES))
        elif p.startswith("/tag/"):
            self._send(200, release(unquote(p[5:])))
        elif p == "/slow":
            time.sleep(srv.slow)
            self._send(200, release("v9.9.9"))
        elif p == "/trickle":
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.end_headers()
            for _ in range(60):
                self.wfile.write(b" ")
                self.wfile.flush()
                time.sleep(0.1)
        elif p == "/huge":
            self._send(200, b'{"tag_name": "v9.9.9", "body": "' + b"x" * (1 << 20) + b'"}')
        elif p == "/rubbish":
            self._send(200, b"\x00\xff not JSON at all <html>")
        elif p == "/list":
            self._send(200, b"[1, 2]")
        elif p == "/limit":
            self._send(403, b'{"message": "API rate limit exceeded"}', {"X-RateLimit-Limit": "60", "X-RateLimit-Remaining": "0"})
        elif p == "/later":
            self._send(403, b"{}", {"Retry-After": "60"})
        elif p == "/429":
            self._send(429, b"{}")
        elif p == "/forbidden":
            self._send(403, b"{}", {"X-RateLimit-Remaining": "41"})
        elif p == "/broken":
            self._send(500, b"oops")
        elif p == "/away":
            self._send(302, b"", {"Location": srv.other + "/good"})
        elif p == "/moved":
            self._send(301, b"", {"Location": "/good"})
        else:
            self._send(404, b'{"message": "Not Found"}')


class _ReleaseServer(http.server.ThreadingHTTPServer):
    daemon_threads = True

    def __init__(self):
        super().__init__(("127.0.0.1", 0), _Releases)
        self.seen: list = []     # (path, headers) of every request
        self.slow = 2.5          # seconds /slow waits
        self.other = ""          # where /away sends on
        self.base = f"http://127.0.0.1:{self.server_address[1]}"
        threading.Thread(target=self.serve_forever, kwargs={"poll_interval": 0.05}, name="test-releases", daemon=True).start()

    def handle_error(self, request, client_address):  # (a caller that gave up waiting: nothing to say)
        pass


def test_update_check_asks_only_when_it_may():
    """Api.update_check against a server of the test's own: what it asks and when, what it makes of each kind of
    answer, and that nothing at all is asked when the check is switched off or (in tests) no address is given."""
    import socket
    from urllib.parse import quote
    e = Env("update")
    a, b = _ReleaseServer(), _ReleaseServer()
    a.other = b.base
    keep = mgr.UPDATE_TIMEOUT, mgr.APP_VERSION, mgr.latest_release
    cache = e.state / mgr.UPDATE_CACHE
    nothing = {"ok": True, "enabled": True, "current": "7.3.1", "latest": None, "newer": False, "url": None, "notes": "", "checked": None, "error": None}
    server = None

    def ask(where=None, force=False, fresh=True) -> dict:
        if fresh and cache.exists():
            cache.unlink()
        if where is None:
            os.environ.pop("N3D_UPDATE_URL", None)
        else:
            os.environ["N3D_UPDATE_URL"] = a.base + where if where.startswith("/") else where
        r = e.api.update_check(True) if force else e.api.update_check()
        assert r["ok"] is True and list(r) == list(nothing) and r["current"] == mgr.APP_VERSION and r["error"] in (None,) + mgr.UPDATE_ERRORS, r
        json.dumps(r)
        return r

    def age(seconds: float) -> None:
        rec = json.loads(cache.read_text("utf-8"))
        rec["checked"] -= seconds
        cache.write_text(json.dumps(rec), "utf-8")

    def never(*args):
        raise AssertionError(f"an address was asked: {args}")

    try:
        mgr.UPDATE_TIMEOUT, mgr.APP_VERSION = 1.0, "7.3.1"
        assert mgr.RELEASES_API == "https://api.github.com/repos/" + mgr.REPO + "/releases/latest" and mgr.REPO.endswith("/NIMBY-3D")
        # in tests (N3D_NO_SHELL) no address is asked unless one is given: never GitHub's
        assert e.api.hello()["prefs"]["check_updates"] is True and mgr.no_shell()
        mgr.latest_release = never
        assert ask(None) == nothing and ask(None, force=True) == nothing and not cache.exists()
        # switched off: nothing is asked and nothing but the manager's own version is said
        assert e.api.set_pref("check_updates", False)["ok"] and e.api.hello()["prefs"]["check_updates"] is False
        assert mgr.Settings(e.state / "settings.json").get("check_updates") is False, "remembered between runs"
        assert ask("/good", force=True) == {**nothing, "enabled": False} and not cache.exists()
        for written in ('"no"', "0", "null", "[]", '"true"', "1"):  # (a settings file edited by hand: only a plain true switches it on)
            (e.root / "by_hand.json").write_text('{"check_updates": %s, "lang": "en"}' % written, "utf-8")
            assert mgr.Settings(e.root / "by_hand.json").get("check_updates") is False, written
        (e.root / "by_hand.json").write_text('{"check_updates": true}', "utf-8")
        assert mgr.Settings(e.root / "by_hand.json").get("check_updates") is True and mgr.Settings(e.root / "none.json").get("check_updates") is True
        assert e.api.set_pref("check_updates", 1)["ok"] and e.api.hello()["prefs"]["check_updates"] is True
        # "Later" on the notice of a version: remembered between runs, a version's text and nothing else
        assert e.api.hello()["prefs"]["update_later"] == "" and e.api.set_pref("update_later", "0.3.0")["ok"]
        assert mgr.Settings(e.state / "settings.json").get("update_later") == "0.3.0" and e.api.hello()["prefs"]["update_later"] == "0.3.0"
        for bad in ("<b>0.3.0</b>", "0.3.0 beta", "9" * 40, 3, None, ["0.3.0"]):
            assert e.api.set_pref("update_later", bad).get("error") == "bad_pref", bad
        (e.root / "by_hand.json").write_text('{"update_later": "<script>"}', "utf-8")
        assert mgr.Settings(e.root / "by_hand.json").get("update_later") == ""
        assert e.api.set_pref("update_later", "")["ok"] and e.api.hello()["prefs"]["update_later"] == ""
        mgr.latest_release = keep[2]
        assert a.seen == []
        # a release newer than this manager
        r = ask("/good")
        assert (r["latest"], r["newer"], r["error"], r["enabled"]) == ("9.9.9", True, None, True) and abs(r["checked"] - time.time()) < 60, r
        assert r["url"] == "https://github.com/adaihappyjan/NIMBY-3D/releases/tag/v9.9.9" and mgr.link_allowed(r["url"]) and e.api.open_url(r["url"])["dry"]
        assert r["notes"].startswith("What is new\n\n- Trains have models now\n- a setting\n\nword word") and r["notes"].endswith("…"), r["notes"][:80]
        assert len(r["notes"]) <= mgr.UPDATE_NOTES_CHARS and not any(mark in r["notes"] for mark in ("**", "](", "<", "`", "\r", "evil.example", "not for readers"))
        path, headers = a.seen[-1]
        assert path == "/good" and headers["User-Agent"] == "Nimby3D-manager" and headers["Accept"] == "application/vnd.github+json"
        assert {k.lower() for k in headers} <= {"host", "user-agent", "accept", "accept-encoding", "connection"}, headers
        assert "7.3.1" not in json.dumps([path, headers]), "the request says nothing of the version it comes from"
        assert json.loads(cache.read_text("utf-8"))["latest"] == "9.9.9"
        # a good answer is kept for 12 hours, also against being asked again by hand within a minute
        seen = len(a.seen)
        assert ask("/rubbish", fresh=False) == r and ask("/rubbish", force=True, fresh=False) == r and len(a.seen) == seen
        age(61)
        assert ask("/tag/v9.10.0", force=True, fresh=False)["latest"] == "9.10.0" and len(a.seen) == seen + 1
        age(12 * 3600 - 60)
        assert ask("/good", fresh=False)["latest"] == "9.10.0" and len(a.seen) == seen + 1
        age(120)
        assert ask("/good", fresh=False)["latest"] == "9.9.9" and len(a.seen) == seen + 2
        # a failure is kept for an hour, and what the last good answer said stays known
        age(13 * 3600)
        r = ask("/rubbish", fresh=False)
        assert (r["error"], r["latest"], r["newer"]) == ("bad_reply", "9.9.9", True) and r["url"].endswith("/v9.9.9") and len(a.seen) == seen + 3
        assert abs(r["checked"] - time.time()) < 60
        assert ask("/good", fresh=False) == r and len(a.seen) == seen + 3
        age(3601)
        assert ask("/good", fresh=False)["error"] is None and len(a.seen) == seen + 4
        # a clock that was put back, a cache that is not one: asked again
        age(-7200)
        assert ask("/tag/v9.9.8", fresh=False)["latest"] == "9.9.8" and len(a.seen) == seen + 5
        for junk in ("{ not json", "[]", '{"checked": "yesterday"}', '{"checked": true, "latest": "1.0"}', '{"checked": 1e9, "error": "sunspots"}',
                     '{"checked": %d, "latest": "newest", "tag": "x"}' % time.time(), '{"checked": %d, "latest": "9.0", "tag": 5}' % time.time()):
            cache.write_text(junk, "utf-8")
            assert ask("/good", fresh=False)["latest"] == "9.9.9", junk
        # a folder that will not keep the answer: it is kept while the manager runs, and GitHub asked no more often
        cache.unlink()
        cache.mkdir()
        seen = len(a.seen)
        r = ask("/good", fresh=False)
        assert r["latest"] == "9.9.9" and len(a.seen) == seen + 1 and cache.is_dir()
        assert ask("/tag/v9.9.7", fresh=False) == r and ask("/tag/v9.9.7", force=True, fresh=False) == r and len(a.seen) == seen + 1
        cache.rmdir()
        e.api._update_unsaved = None
        # every kind of answer that is no release, each within the time allowed
        closed = socket.socket()
        closed.bind(("127.0.0.1", 0))
        nobody = f"http://127.0.0.1:{closed.getsockname()[1]}/x"
        closed.close()
        for where, error in (("/slow", "offline"), ("/trickle", "offline"), (nobody, "offline"), ("/huge", "bad_reply"), ("/rubbish", "bad_reply"),
                             ("/list", "bad_reply"), ("/tag/nightly", "bad_reply"), ("/tag/", "bad_reply"), ("/tag/release-1.0", "bad_reply"),
                             ("/none", "bad_reply"), ("/broken", "bad_reply"), ("/forbidden", "bad_reply"), ("/away", "bad_reply"),
                             ("/limit", "rate_limited"), ("/later", "rate_limited"), ("/429", "rate_limited"),
                             ("not an address", "bad_reply"), ((e.state / "settings.json").as_uri(), "bad_reply")):
            t = time.time()
            r = ask(where)
            assert r == {**nothing, "checked": r["checked"], "error": error}, (where, r)
            assert abs(r["checked"] - time.time()) < 60 and time.time() - t < mgr.UPDATE_TIMEOUT + 3, (where, time.time() - t)
        assert b.seen == [], "an answer that sends on to another host is not followed"
        assert ask("/moved")["latest"] == "9.9.9" and a.seen[-1][0] == "/good", "on the same host it is"
        # versions are compared as numbers; the page's link is to the release's own tag
        for tag, latest, newer, link in (("v7.3.1", "7.3.1", False, "v7.3.1"), ("7.3.2", "7.3.2", True, "7.3.2"), ("v7.10.0", "7.10.0", True, "v7.10.0"),
                                         ("v7.3", "7.3", False, "v7.3"), ("v7.4", "7.4", True, "v7.4"), ("v07.03.01", "7.3.1", False, "v07.03.01"),
                                         ("v8.0.0-beta.2", "8.0.0", True, "v8.0.0-beta.2"), ("V6.99.99", "6.99.99", False, "V6.99.99"),
                                         ('v8.1.0 "x" y', "8.1.0", True, "v8.1.0")):
            r = ask("/tag/" + quote(tag))
            assert (r["latest"], r["newer"], r["error"]) == (latest, newer, None) and r["url"] == mgr.RELEASE_PAGE + link and mgr.link_allowed(r["url"]), (tag, r)
        assert mgr.version_numbers("v0.10.0") == (0, 10, 0) and mgr.version_numbers(" 0.9.1-beta2 ") == (0, 9, 1) and mgr.version_numbers("V2") == (2,)
        for bad in ("", None, "latest", "release-1.0", "v", ".1", "1234567", "v1234567.1", "-1.0"):
            assert mgr.version_numbers(bad) is None, bad
        assert mgr.version_newer("0.10.0", "0.9.1") and not mgr.version_newer("0.9.1", "0.10.0") and mgr.version_newer("0.2.0.1", "0.2")
        assert not mgr.version_newer("0.2", "0.2.0") and not mgr.version_newer("0.2.0", "0.2") and not mgr.version_newer("1.0", "dev") and not mgr.version_newer("dev", "1.0")
        mgr.APP_VERSION = "dev"  # (a tree without a VERSION file: nothing is newer than it)
        r = ask("/good")
        assert (r["current"], r["latest"], r["newer"]) == ("dev", "9.9.9", False)
        mgr.APP_VERSION = "7.3.1"
        # whatever goes wrong inside, the page gets an answer
        mgr.latest_release = lambda *args: 1 / 0
        err, sys.stderr = sys.stderr, open(os.devnull, "w")
        try:
            r = ask("/good")
        finally:
            sys.stderr.close()
            sys.stderr = err
        assert r == {**nothing, "error": "bad_reply"}
        mgr.latest_release = keep[2]
        # as the page asks
        assert e.api.page_call("update_check", {"force": True})["result"]["latest"] == "9.9.9"
        server, token = mgr.serve(e.api)
        code, body, _ = _http(f"http://127.0.0.1:{server.server_address[1]}", "update_check", token=token)
        assert code == 200 and body["latest"] == "9.9.9" and body["newer"] is True
        return f"{len(a.seen)} requests, all to 127.0.0.1"
    finally:
        mgr.UPDATE_TIMEOUT, mgr.APP_VERSION, mgr.latest_release = keep
        os.environ.pop("N3D_UPDATE_URL", None)
        for s in (a, b, server):
            if s is not None:
                s.shutdown()
                s.server_close()
        e.close()


# ---------------------------------------------------------------- nothing on the desktop

def test_nothing_is_opened_with_no_shell():
    """With N3D_NO_SHELL set (as in every test) nothing shows on the desktop and no other program is started: no
    browser, no window, no Explorer, no Steam, no dialog, no message box, nothing into the Recycle Bin - and a manager
    that is already running is not brought to the front. Tried with every opener replaced by one that fails."""
    import ctypes
    import io
    import subprocess
    import dialogs
    e = Env("no_shell")
    opened: list = []

    def opener(what: str):
        def call(*args, **kw):
            opened.append((what, args))
            raise AssertionError(f"{what} was called while N3D_NO_SHELL is set: {args}")
        return call

    user32 = ctypes.windll.user32
    targets = [(mgr.subprocess, "Popen"), (mgr.os, "startfile"), (mgr.webbrowser, "open")] + [(user32, n) for n in ("MessageBoxW", "FindWindowW", "ShowWindow", "SetForegroundWindow")]
    real = [(obj, name, getattr(obj, name)) for obj, name in targets]
    api = mgr.Api(mgr.Settings(e.state / "settings.json"), "browser")  # (not told to keep the shell closed: the variable alone has to)
    try:
        for obj, name, _ in real:
            setattr(obj, name, opener(name))
        assert mgr.no_shell() and api._dry is False
        assert mgr.open_browser("http://127.0.0.1:9/#t=x") == "dry"
        (e.state / "server.json").write_text(json.dumps({"url": "http://127.0.0.1:9/#t=x", "pid": 1}), "utf-8")
        assert mgr.show_running_instance(e.state) is None
        assert mgr.run_window(api, "system") is False and api._window is None
        link = "https://github.com/adaihappyjan/NIMBY-3D"
        assert api.open_url(link) == {"ok": True, "url": link, "dry": True} and api.open_url("steam://store/1134710")["dry"]
        assert api.open_game_folder()["dry"] and api.open_log()["dry"] and api.open_game_file("state")["dry"] and api.packs_open_folder()["dry"]
        assert api.play() == {"ok": True, "launched": "dry"}
        assert api.pick_file("x", [["Models", "*.json"]], True, "a.json")["error"] == "no_dialog" and api.pick_dir("x")["error"] == "no_dialog"
        for choose in (api.choose_game_folder, api.choose_save, api.choose_avatar):
            assert choose()["error"] == "no_dialog", choose.__name__
        for ask in (lambda: dialogs.open_file("x", [("All files", "*.*")]), lambda: dialogs.save_file("x", [("All files", "*.*")], "a.txt"),
                    lambda: dialogs.pick_folder("x")):
            try:
                ask()
            except OSError as ex:
                assert "N3D_NO_SHELL" in str(ex)
            else:
                raise AssertionError("a dialog was asked for")
        kept = e.root / "kept.zip"
        kept.write_bytes(b"x")
        try:
            REAL_RECYCLE(kept)
        except packs.PackError as ex:
            assert ex.code == "recycle_failed"
        else:
            raise AssertionError("the real Recycle Bin took a file")
        assert kept.read_bytes() == b"x"
        err, sys.stderr = sys.stderr, io.StringIO()
        try:
            try:
                raise ValueError("said without a box")
            except ValueError:
                where = mgr.report_failure(*sys.exc_info())
        finally:
            sys.stderr = err
        assert where and Path(where) == e.state / "manager.log" and "said without a box" in Path(where).read_text("utf-8")
        assert opened == [], opened
    finally:
        for obj, name, fn in real:
            setattr(obj, name, fn)
        api._shutdown()
        e.close()
    # the manager itself, started as a window and as a page in the browser: it serves its page and opens nothing
    # (its openers write into a file here, should one be reached), then ends by itself
    marker = e.root / "opened.txt"
    runner = e.root / "start_manager.py"
    runner.write_text(
        "import ctypes, os, subprocess, sys, webbrowser\n"
        f"sys.path.insert(0, {str(PROJECT / 'manager')!r})\n"
        "def opened(*args, **kw):\n"
        f"    with open({str(marker)!r}, 'a', encoding='utf-8') as f:\n"
        "        f.write(repr(args) + '\\n')\n"
        "    raise OSError('nothing may be opened in a test')\n"
        "subprocess.Popen = os.startfile = webbrowser.open = opened\n"
        "for name in ('MessageBoxW', 'FindWindowW', 'ShowWindow', 'SetForegroundWindow'):\n"
        "    setattr(ctypes.windll.user32, name, opened)\n"
        "import app\n"
        "real = app.open_browser\n"
        "def told(url):\n"
        "    how = real(url)\n"
        "    print('page:', how, flush=True)\n"
        "    return how\n"
        "app.open_browser = told\n"
        "sys.exit(app.main())\n", "utf-8")
    for args in ([], ["--browser"]):
        state = e.root / ("state" + "".join(args).replace("-", "_"))
        r = subprocess.run([sys.executable, "-B", str(runner), *args, "--idle-exit", "1"], capture_output=True, text=True, timeout=120,
                           env=dict(os.environ, N3D_NO_SHELL="1", N3D_STATE_DIR=str(state)), creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
        assert r.returncode == 0 and "page: dry" in r.stdout, (args, r.returncode, r.stdout, r.stderr[-800:])
        assert not marker.exists(), marker.read_text("utf-8")
        assert state.is_dir() and not (state / "server.json").exists(), "the note of its address is taken away when it ends"


# ---------------------------------------------------------------- runner

def main() -> int:
    only = sys.argv[sys.argv.index("-k") + 1] if "-k" in sys.argv else None
    tests = [(n, f) for n, f in globals().items() if n.startswith("test_") and callable(f) and (not only or only in n)]
    failed = skipped = 0
    for name, fn in tests:
        t = time.time()
        try:
            note = fn()
            if isinstance(note, str) and note.startswith("skipped"):  # (a test that cannot run here returns why)
                skipped += 1
                print(f"SKIP {name} - {note}", flush=True)
            else:
                print(f"PASS {name} ({time.time() - t:.1f} s){' - ' + note if note else ''}", flush=True)
        except Exception:
            failed += 1
            print(f"FAIL {name}", flush=True)
            traceback.print_exc()
    assert Path(os.environ["N3D_SHADERPACKS"]).resolve() != REAL_PACKS.resolve() and ROOT in Path(os.environ["N3D_GAME_DIR"]).parents
    print(f"{len(tests) - failed - skipped} of {len(tests)} passed" + (f", {skipped} skipped" if skipped else ""))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
