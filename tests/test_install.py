"""Tests of tools/install.py against fake game folders under build/fix_manager (never the real game).

Run: python tests/test_install.py [--quick] [-k <name part>]
  --quick  skips the command-line run that exports a copy of a real save (read-only on the save)

The running game is simulated by mapping the installed dlls as images (LoadLibraryEx
LOAD_LIBRARY_AS_IMAGE_RESOURCE): like a loaded module they can be renamed but not overwritten or
deleted. The dlls are copies of Python's own .pyd files (valid PE files of different content).

Nothing is opened on the desktop (N3D_NO_SHELL is set for the whole run: no window, browser, Explorer, dialog or
message box) and no address outside this machine is asked.

What the file needs beside itself: tools/install.py, tools/export_data.py, manager/ (app.py, dialogs.py,
nimby3d_ini.py, shaderpacks.py, ui/), Nimby3D.pyw and VERSION; Windows, and any Python from 3.10 on with nothing
installed. A test that needs more says so and is skipped: the packaging test (tools/package_release.py with Pillow
and a portable runtime: the developer's tree), and the two that read a real game folder's elevation file
(N3D_TEST_REAL_GAME, or the game Steam has installed; not with --quick).
"""
from __future__ import annotations

import ctypes
import io
import json
import os
import shutil
import struct
import subprocess
import sys
import threading
import time
import traceback
from ctypes import wintypes
from pathlib import Path

PROJECT = Path(__file__).resolve().parents[1]
ROOT = PROJECT / "build" / "fix_manager" / "tests"
sys.path.insert(0, str(PROJECT / "tools"))

# nothing below may resolve to the real game: every location is pinned before the module is imported
os.environ["N3D_GAME_DIR"] = str(ROOT / "unset_game")
os.environ["N3D_STATE_DIR"] = str(ROOT / "state")
# and nothing may be opened on the desktop, by this process or by one it starts
os.environ["N3D_NO_SHELL"] = "1"
import install as inst  # noqa: E402

# The "developer's locations" these tests install from are their own (N3D_TOOLS: a fake tools folder in each Env),
# wherever this tree is: also in the published repository, whose root holds the package's marker file - which is
# what switches those locations off for a player.
inst.dev_allowed = lambda: not os.environ.get("N3D_NO_DEV")


def real_game() -> Path | None:
    """A real NIMBY Rails folder to read the game's elevation file from (nothing is ever written there):
    N3D_TEST_REAL_GAME, else the game in one of Steam's libraries. None where there is none."""
    given = os.environ.get("N3D_TEST_REAL_GAME")
    folders = [Path(given)] if given else [lib / "steamapps" / "common" / inst._installdir(lib) for lib in inst.steam_libraries()]
    return next((p for p in folders if (p / inst.GAME_EXE).is_file()), None)


VERSIONS = ["select.pyd", "_bz2.pyd", "_lzma.pyd", "_socket.pyd", "unicodedata.pyd", "_queue.pyd", "_overlapped.pyd"]
PYD = Path(sys.base_prefix) / "DLLs"
if not (PYD / VERSIONS[0]).is_file():  # the package's own runtime keeps them beside python.exe
    PYD = Path(sys.base_prefix)

RUNNING = {"value": False}
inst.game_running = lambda game=None: RUNNING["value"]


# ---------------------------------------------------------------- fixtures

class Env:
    def __init__(self, name: str):
        self.root = ROOT / name
        assert ROOT in self.root.parents
        if self.root.exists():
            shutil.rmtree(self.root)
        self.game = self.root / "game"
        self.saves = self.root / "saves"
        self.tools = self.root / "tools"
        self.payload = self.root / "payload"
        for d in (self.game, self.saves, self.tools / "reshade", self.tools / "avatar", self.tools / "ambient", self.payload):
            d.mkdir(parents=True)
        (self.game / "NimbyRails.exe").write_bytes(b"MZ fake game, never run")
        self.save = self.saves / "Test Autosave 1.nimbyrails5"
        self.save.write_bytes(b"FAKE SAVE 1")
        self.reshade(0)
        self.addon(1)
        (self.tools / "textures.bin").write_bytes(b"T" * 4096)
        amb = self.tools / "ambient"
        (amb / "manifest.json").write_text(json.dumps({"models": [{"name": "bus", "lods": [{"file": "bus_lod0.glb"}, {"file": "bus_lod1.glb"}]}]}))
        (amb / "bus_lod0.glb").write_bytes(b"glTF bus 0")
        (amb / "bus_lod1.glb").write_bytes(b"glTF bus 1")
        shaders = b"N3DS" + struct.pack("<I", 1) + struct.pack("<QI", 42, 3) + b"abc"
        (self.tools / "shaders.bin").write_bytes(shaders)
        self.vrm(self.tools / "avatar" / "Model.vrm", b"default figure")
        env = {
            "N3D_GAME_DIR": self.game, "N3D_SAVES_DIR": self.saves, "N3D_TOOLS": self.tools, "N3D_PAYLOAD": self.payload,
            "N3D_STATE_DIR": self.root / "state", "N3D_ADDON": self.tools / "nimby3d.addon64", "N3D_TEXTURES": self.tools / "textures.bin",
            "N3D_LANDCOVER": self.tools / "none.tif", "N3D_LANDCOVER_OVERVIEW": self.tools / "none.bin", "N3D_AMBIENT": amb,
            "N3D_SHADER_CACHE": self.tools / "shaders.bin", "N3D_SHOTS": self.root / "shots", "N3D_DEM": self.tools / "dem400.pmtiles",
            "N3D_SHADERPACKS": self.root / "shaderpacks",
        }
        for k in ("N3D_RESHADE", "N3D_AVATAR", "NIMBY_SAVE_DIR"):
            os.environ.pop(k, None)
        for k, v in env.items():
            os.environ[k] = str(v)
        (self.root / "shaderpacks").mkdir()
        (self.root / "shaderpacks" / "BSL v7.0.zip").write_bytes(b"zip")
        (self.root / "shaderpacks" / "Complementary").mkdir()
        RUNNING["value"] = False
        self.logs: list[str] = []

    def reshade(self, v: int) -> None:
        shutil.copyfile(PYD / VERSIONS[v], self.tools / "reshade" / "ReShade64.dll")

    def addon(self, v: int) -> None:
        shutil.copyfile(PYD / VERSIONS[v], self.tools / "nimby3d.addon64")

    @staticmethod
    def vrm(path: Path, body: bytes) -> Path:
        path.write_bytes(b"glTF" + struct.pack("<II", 2, 12 + len(body)) + body)
        return path

    def log(self, line) -> None:
        self.logs.append(str(line))

    def manifest(self) -> dict:
        return json.loads((self.game / inst.MANIFEST_NAME).read_text("utf-8"))

    def install(self, **kw):
        return inst.install(log=self.log, **kw)


def fake_export(save, out):
    data = Path(save).read_bytes()
    if b"BAD" in data:
        raise ValueError("this save is broken")
    tmp = Path(str(out) + ".new")
    tmp.write_bytes(b"N3D1" + data)
    os.replace(tmp, out)
    return 3, 10


def fake_tracks(save, out):
    Path(out).write_bytes(b"N3DT" + Path(save).read_bytes())
    return {"nodes": 10, "special": 2, "platforms": 4, "signals": 5, "stations": 3}


def fake_dem(save, out, ring=1, dem=None):
    assert dem is not None, "the elevation file must come from the game folder or N3D_DEM"
    Path(out).write_bytes(b"N3DE" + b"\0" * 64)
    return 7


inst._exporters = lambda: (fake_export, fake_dem, fake_tracks)

_k32 = ctypes.WinDLL("kernel32", use_last_error=True)
_k32.LoadLibraryExW.restype = wintypes.HMODULE
_k32.LoadLibraryExW.argtypes = [wintypes.LPCWSTR, wintypes.HANDLE, wintypes.DWORD]
_k32.FreeLibrary.argtypes = [wintypes.HMODULE]


class Game:
    """The game, running: holds dxgi.dll and the add-on mapped as images until stop()."""

    def __init__(self, folder: Path, names=("dxgi.dll", "nimby3d.addon64")):
        self.handles = []
        for n in names:
            h = _k32.LoadLibraryExW(str(folder / n), None, 0x20)
            assert h, f"could not map {n}: {ctypes.get_last_error()}"
            self.handles.append(h)

    def stop(self):
        for h in self.handles:
            _k32.FreeLibrary(h)
        self.handles = []


def expect_error(code, fn, *a, **kw):
    try:
        fn(*a, **kw)
    except inst.InstallError as ex:
        assert ex.code == code, f"expected {code}, got {ex.code}: {ex}"
        return ex
    raise AssertionError(f"expected InstallError {code}")


def listing(folder: Path) -> dict:
    return {str(p.relative_to(folder)).replace("\\", "/"): p.read_bytes() for p in sorted(folder.rglob("*")) if p.is_file()}


def same_bytes(a: Path, b: Path) -> bool:
    return a.read_bytes() == b.read_bytes()


# ---------------------------------------------------------------- tests

def test_fresh_install_status_and_remove():
    e = Env("fresh")
    r = e.install()
    g = e.game
    for n in ("dxgi.dll", "ReShade.ini", "nimby3d.addon64", "nimby3d_data.bin", "nimby3d_tracks.bin", "nimby3d_dem.bin",
              "nimby3d_shaders.bin", "nimby3d_textures.bin", "nimby3d_avatar.vrm", "nimby3d_ambient/bus_lod0.glb", inst.MANIFEST_NAME):
        assert (g / n).exists(), n
    assert same_bytes(g / "dxgi.dll", e.tools / "reshade" / "ReShade64.dll")
    m = e.manifest()
    assert m["format"] == 2 and isinstance(m["files"]["dxgi.dll"], str), "files stays name -> sha"
    for n in ("dxgi.dll", "nimby3d.addon64", "nimby3d_data.bin", "nimby3d_tracks.bin", "nimby3d_dem.bin", "nimby3d_textures.bin",
              "nimby3d_avatar.vrm", "nimby3d_ambient/bus_lod1.glb", "nimby3d_shaders.bin"):
        assert n in m["files"], n
    assert m["reshade_ini"]["mode"] == "created"
    ini = (g / "ReShade.ini").read_text()
    assert "KeyOverlay=113,0,1,0" in ini and f"SavePath={e.root / 'shots'}" in ini and ini.startswith("[GENERAL]\nNoReloadOnInit=1\n\n[INPUT]")
    assert m["stations"] == 3 and m["nodes"] == 10 and m["dem_tiles"] == 7 and m["save"] == str(e.save)
    assert r["staged"] == [] and not list(g.glob("nimby3d_tmp_*")) and not list(g.glob("*.nimby3d-new"))
    s = inst.status()
    assert s["state"] == "installed" and not s["update_available"] and s["game"]["how"] == "env"
    assert s["files_summary"]["missing"] == 0 and s["files_summary"]["modified"] == 0, s["files"]
    assert s["shaderpacks"] == ["BSL v7.0.zip", "Complementary"]
    assert s["avatar"]["present"] and s["data"]["save_name"] == e.save.name and not s["data"]["stale"]
    assert s["sources"]["reshade"]["how"] == "dev" and s["sources"]["addon"]["how"] == "env"
    json.dumps(s)
    # a second install changes nothing
    r = e.install()
    assert r["results"]["dxgi.dll"] == "unchanged" and r["results"]["nimby3d.addon64"] == "unchanged"
    # a newer build: update available
    e.addon(2)
    assert inst.status()["update_available"]
    # ReShade writes its logs; the add-on its log and settings
    for n in ("ReShade.log", "ReShadePreset.ini", "nimby3d_probe.log", "nimby3d.ini", "nimby3d_units.txt"):
        (g / n).write_text("x")
    (g / "nimby3d_dumps").mkdir()
    (g / "nimby3d_dumps" / "frame.bin").write_bytes(b"d")
    plan = inst.remove_plan()
    names = {d["name"] for d in plan["delete"]}
    assert {"dxgi.dll", "ReShade.ini", "ReShade.log", "ReShadePreset.ini", "nimby3d_probe.log", "nimby3d.addon64", "nimby3d_ambient", inst.MANIFEST_NAME} <= names, names
    assert {"nimby3d.ini", "nimby3d_units.txt", "nimby3d_dumps"} <= {k["name"] for k in plan["keep"]}
    RUNNING["value"] = True
    expect_error("game_running", inst.remove, log=e.log)
    RUNNING["value"] = False
    inst.remove(log=e.log)
    left = sorted(p.name for p in g.iterdir())
    assert left == ["NimbyRails.exe", "nimby3d.ini", "nimby3d_dumps", "nimby3d_units.txt"], left
    inst.remove(purge=True, log=e.log)
    assert sorted(p.name for p in g.iterdir()) == ["NimbyRails.exe"]
    assert inst.status()["state"] == "not_installed"


def test_foreign_dxgi_untouched():
    e = Env("foreign")
    g = e.game
    (g / "dxgi.dll").write_bytes(b"someone else's ReShade")
    (g / "ReShade.ini").write_text("[GENERAL]\nEffectSearchPaths=.\\reshade-shaders\n")
    (g / "ReShade.log").write_text("their log")
    before = listing(g)
    expect_error("foreign_dxgi", e.install)
    assert listing(g) == before, "a refused install must not write anything"
    # no install record, foreign ReShade, but a leftover add-on: only the add-on goes
    shutil.copyfile(e.tools / "nimby3d.addon64", g / "nimby3d.addon64")
    (g / "nimby3d_data.bin").write_bytes(b"old")
    plan = inst.remove_plan()
    assert {k["name"]: k["reason"] for k in plan["keep"]}.get("dxgi.dll") == "no_record"
    inst.remove(log=e.log)
    assert listing(g) == before
    # the same with no dxgi.dll and no record: the user's ReShade.ini and log stay (bug a)
    (g / "dxgi.dll").unlink()
    before = listing(g)
    inst.remove(log=e.log)
    assert listing(g) == before
    # installed by the tool, then the player put their own dxgi.dll over it
    (g / "ReShade.ini").unlink()
    (g / "ReShade.log").unlink()
    e.install()
    (g / "dxgi.dll").write_bytes(b"their own again")
    s = inst.status()
    assert s["reshade"]["foreign_dxgi"] and not s["reshade"]["ours"]
    expect_error("foreign_dxgi", e.install)
    inst.disable(log=e.log)
    assert (g / "dxgi.dll").read_bytes() == b"their own again" and (g / "nimby3d.addon64.nimby3d-disabled").exists()
    inst.enable(log=e.log)
    inst.remove(log=e.log)
    assert (g / "dxgi.dll").read_bytes() == b"their own again", "a dxgi.dll that is not the tool's is never deleted"
    assert (g / "ReShade.ini").exists(), "the ini the other ReShade uses stays"
    assert not (g / "nimby3d.addon64").exists()


def test_user_reshade_ini_preserved():
    e = Env("userini")
    g = e.game
    mine = "[GENERAL]\r\nEffectSearchPaths=.\\fx\r\nNoReloadOnInit=0\r\n\r\n[INPUT]\r\nKeyOverlay=36,0,0,0\r\n"
    (g / "ReShade.ini").write_bytes(mine.encode())
    (g / "ReShade.log").write_text("from before")
    (g / "ReShadePreset.ini").write_text("Techniques=SMAA")
    e.install()
    text = (g / "ReShade.ini").read_bytes().decode()
    assert "KeyOverlay=36,0,0,0" in text and "NoReloadOnInit=0" in text and "EffectSearchPaths=.\\fx" in text, text
    assert "TutorialProgress=4" in text and "\r\n" in text and "KeyOverlay=113" not in text
    m = e.manifest()
    assert m["reshade_ini"]["mode"] == "merged" and set(m["preexisting"]) == {"ReShade.log", "ReShadePreset.ini", "ReShade.ini"}
    # a reinstall adds nothing and keeps the user's later edits
    (g / "ReShade.ini").write_bytes((g / "ReShade.ini").read_bytes() + b"[EXTRA]\r\nMine=1\r\n")
    e.install()
    assert b"Mine=1" in (g / "ReShade.ini").read_bytes()
    (g / "ReShade.log1").write_text("written by the tool's ReShade")
    inst.remove(log=e.log)
    assert (g / "ReShade.ini").read_bytes().decode() == mine + "[EXTRA]\r\nMine=1\r\n", "only the added keys are taken back"
    assert (g / "ReShade.log").read_text() == "from before" and (g / "ReShadePreset.ini").exists()
    assert not (g / "ReShade.log1").exists() and not (g / "dxgi.dll").exists()

    # an ini the tool created and ReShade rewrote since: kept on reinstall, deleted on remove
    e = Env("createdini")
    g = e.game
    e.install()
    changed = (g / "ReShade.ini").read_text() + "[DEPTH]\nUseAspectRatioHeuristics=1\n"
    (g / "ReShade.ini").write_text(changed)
    e.install()
    assert (g / "ReShade.ini").read_text() == changed
    # while the game runs the ini is not touched at all
    RUNNING["value"] = True
    (g / "ReShade.ini").write_text("[GENERAL]\n")
    e.install()
    assert (g / "ReShade.ini").read_text() == "[GENERAL]\n"
    RUNNING["value"] = False
    inst.remove(log=e.log)
    assert not (g / "ReShade.ini").exists()


def test_failed_export_leaves_consistent_record():
    e = Env("failexport")
    g = e.game
    e.save.write_bytes(b"BAD SAVE")
    before = listing(g)
    ex = expect_error("export_failed", e.install)
    assert "this save is broken" in str(ex)
    assert listing(g) == before and not list(g.glob("nimby3d_tmp_*")), "nothing in the game folder changes"
    # a failure after the first files are in place: they are recorded, so nothing blocks a retry or remove
    e.save.write_bytes(b"FAKE SAVE 2")
    real = inst.merge_shaders
    inst.merge_shaders = lambda *a, **k: (_ for _ in ()).throw(OSError("disk full"))
    try:
        try:
            e.install()
            raise AssertionError("expected the failure")
        except OSError:
            pass
    finally:
        inst.merge_shaders = real
    m = e.manifest()
    for n in ("dxgi.dll", "nimby3d.addon64", "nimby3d_data.bin", "nimby3d_tracks.bin", "nimby3d_dem.bin"):
        assert n in m["files"], n
    assert not list(g.glob("nimby3d_tmp_*"))
    e.install()  # not refused as a foreign dxgi.dll
    # a crash between putting dxgi.dll and recording it: the SHA was written first, so it still counts as the tool's
    inst.remove(log=e.log)
    e.reshade(3)
    real_record = inst.Manifest.record

    def crash(self, name, *a, **k):
        if name == "dxgi.dll":
            raise KeyboardInterrupt("power cut")
        return real_record(self, name, *a, **k)

    inst.Manifest.record = crash
    try:
        try:
            e.install()
        except KeyboardInterrupt:
            pass
    finally:
        inst.Manifest.record = real_record
    m = e.manifest()
    assert "dxgi.dll" not in m["files"] and (g / "dxgi.dll").exists() and m["history"]["dxgi.dll"]
    assert not inst.status()["reshade"]["foreign_dxgi"]
    e.install()
    inst.remove(log=e.log)
    assert sorted(p.name for p in g.iterdir()) == ["NimbyRails.exe"]


def test_staged_installs_with_old_suffixes():
    e = Env("staged")
    g = e.game
    e.install()
    a = Game(g)  # the game started with version A
    RUNNING["value"] = True
    e.reshade(1)
    e.addon(2)
    r = e.install()
    assert sorted(r["staged"]) == ["dxgi.dll", "nimby3d.addon64"], r
    assert (g / "dxgi.dll.old0").exists() and (g / "nimby3d.addon64.old0").exists()
    assert same_bytes(g / "nimby3d.addon64", e.tools / "nimby3d.addon64")
    assert set(e.manifest()["aside"]) == {"dxgi.dll.old0", "nimby3d.addon64.old0"}
    assert sorted(inst.status()["staged"]) == ["dxgi.dll.old0", "nimby3d.addon64.old0"]
    # a second session holds version B while the first still holds the .old0 copies
    b = Game(g)
    e.reshade(4)
    e.addon(5)
    r = e.install()  # the first versions here raised FileExistsError for dxgi.dll.old0
    assert sorted(r["staged"]) == ["dxgi.dll", "nimby3d.addon64"]
    assert (g / "dxgi.dll.old1").exists() and (g / "nimby3d.addon64.old1").exists()
    # a third time while both still run: .old2
    e.addon(6)
    b2 = Game(g, ("nimby3d.addon64",))
    r = e.install()
    assert r["staged"] == ["nimby3d.addon64"] and (g / "nimby3d.addon64.old2").exists()
    a.stop()
    b.stop()
    b2.stop()
    RUNNING["value"] = False
    e.install()  # the copies are free now: cleaned up
    assert not list(g.glob("*.old*")), list(g.glob("*.old*"))
    assert e.manifest()["aside"] == []
    # copies the first versions left (no record of them): a dxgi.dll copy only when it is byte for byte the tool's
    shutil.copyfile(g / "dxgi.dll", g / "dxgi.dll.old0")
    (g / "dxgi.dll.old1").write_bytes(b"not ours")
    shutil.copyfile(g / "nimby3d.addon64", g / "nimby3d.addon64.old0")
    inst.remove(log=e.log)
    assert sorted(p.name for p in g.iterdir()) == ["NimbyRails.exe", "dxgi.dll.old1"]


def test_large_files_compared_by_content():
    e = Env("large")
    g = e.game
    e.install()
    tex = e.tools / "textures.bin"
    tex.write_bytes(b"U" * 4096)  # same size, new content
    e.install()
    assert (g / "nimby3d_textures.bin").read_bytes() == b"U" * 4096, "a new file of the same size is copied"
    st = (g / "nimby3d_textures.bin").stat()
    os.utime(tex, (time.time() + 50, time.time() + 50))  # touched, same content
    e.logs.clear()
    e.install()
    assert any("nimby3d_textures.bin: unchanged" in l for l in e.logs), e.logs
    assert (g / "nimby3d_textures.bin").stat().st_mtime_ns == st.st_mtime_ns
    # while the game runs an existing large file is not replaced
    RUNNING["value"] = True
    tex.write_bytes(b"V" * 4096)
    e.logs.clear()
    e.install()
    assert (g / "nimby3d_textures.bin").read_bytes() == b"U" * 4096
    assert any("not copied while the game runs" in l for l in e.logs)


def test_disable_enable():
    e = Env("disable")
    g = e.game
    expect_error("not_installed", inst.disable, log=e.log)
    e.install()
    RUNNING["value"] = True
    expect_error("game_running", inst.disable, log=e.log)
    RUNNING["value"] = False
    inst.disable(log=e.log)
    assert not (g / "dxgi.dll").exists() and (g / "dxgi.dll.nimby3d-disabled").exists()
    assert not (g / "nimby3d.addon64").exists() and (g / "nimby3d.addon64.nimby3d-disabled").exists()
    s = inst.status()
    assert s["state"] == "disabled" and s["reshade"]["ours"] and s["manifest"]["exists"]
    assert e.manifest()["disabled"] == {"dxgi.dll": "dxgi.dll.nimby3d-disabled", "nimby3d.addon64": "nimby3d.addon64.nimby3d-disabled"}
    assert inst.disable(log=e.log).get("already")
    # an update while disabled: the plan still knows the files
    e.addon(3)
    assert inst.status()["update_available"]
    # enabling works while the game runs (from its next start)
    RUNNING["value"] = True
    r = inst.enable(log=e.log)
    assert r["running"] and (g / "dxgi.dll").exists() and (g / "nimby3d.addon64").exists()
    assert inst.status()["state"] == "installed"
    RUNNING["value"] = False
    # install while disabled turns it back on and drops the disabled copies
    inst.disable(log=e.log)
    e.install()
    assert (g / "dxgi.dll").exists() and not list(g.glob("*.nimby3d-disabled")) and "disabled" not in e.manifest()
    # remove while disabled deletes the disabled copies too
    inst.disable(log=e.log)
    inst.remove(log=e.log)
    assert sorted(p.name for p in g.iterdir()) == ["NimbyRails.exe"]


def test_avatar():
    e = Env("avatar")
    g = e.game
    e.install()
    assert (g / "nimby3d_avatar.vrm").read_bytes().endswith(b"default figure")
    mine = e.vrm(e.root / "Mine.vrm", b"my own figure")
    bad = e.root / "Bad.vrm"
    bad.write_bytes(b"not a model")
    expect_error("avatar_bad", inst.set_avatar, bad, log=e.log)
    expect_error("avatar_missing", inst.set_avatar, e.root / "nope.vrm", log=e.log)
    inst.set_avatar(mine, log=e.log)
    assert (g / "nimby3d_avatar.vrm").read_bytes().endswith(b"my own figure")
    s = inst.status()["avatar"]
    assert s["present"] and s["name"] == "Mine.vrm" and s["ours"]
    e.install()  # the chosen model stays
    assert (g / "nimby3d_avatar.vrm").read_bytes().endswith(b"my own figure")
    inst.clear_avatar(log=e.log)
    assert not (g / "nimby3d_avatar.vrm").exists()
    e.install()  # cleared: the default does not come back
    assert not (g / "nimby3d_avatar.vrm").exists() and inst.status()["avatar"]["cleared"]
    inst.set_avatar(mine, log=e.log)
    assert (g / "nimby3d_avatar.vrm").exists()
    inst.remove(log=e.log)
    assert not (g / "nimby3d_avatar.vrm").exists()
    # one the player put there by hand: not overwritten by install, not cleared, kept by remove unless --purge
    e = Env("avatar_hand")
    g = e.game
    e.vrm(g / "nimby3d_avatar.vrm", b"placed by hand")
    e.install()
    assert (g / "nimby3d_avatar.vrm").read_bytes().endswith(b"placed by hand")
    expect_error("avatar_not_ours", inst.clear_avatar, log=e.log)
    plan = inst.remove_plan()
    assert "nimby3d_avatar.vrm" in {k["name"] for k in plan["keep"]}
    assert "nimby3d_avatar.vrm" in {k["name"] for k in inst.remove_plan(purge=True)["delete"]}
    inst.remove(log=e.log)
    assert (g / "nimby3d_avatar.vrm").exists()


def test_packaged_figure():
    e = Env("mascot")
    bundled = e.vrm(e.payload / inst.AVATAR_NAME, b"Nimby3D-chan v2")
    target = e.game / inst.AVATAR_NAME
    assert inst.status()["avatar"]["mascot"]
    e.install()
    assert target.read_bytes() == bundled.read_bytes() and inst.status()["avatar"]["mascot"]
    mine = e.vrm(e.root / "Custom.vrm", b"My chosen figure")
    inst.set_avatar(mine, log=e.log)
    e.install()
    assert target.read_bytes() == mine.read_bytes() and not inst.status()["avatar"]["mascot"]
    inst.clear_avatar(log=e.log)
    e.install()
    assert not target.exists() and not inst.status()["avatar"]["mascot"]
    e = Env("mascot_manual")
    e.vrm(e.payload / inst.AVATAR_NAME, b"Nimby3D-chan v2")
    e.install()
    target = e.vrm(e.game / inst.AVATAR_NAME, b"Manually replaced")
    e.install()
    assert target.read_bytes().endswith(b"Manually replaced")
    assert not inst.status()["avatar"]["mascot"]
    expect_error("avatar_not_ours", inst.clear_avatar, log=e.log)


def test_refresh_and_watch():
    e = Env("watch")
    g = e.game
    expect_error("not_installed", inst.refresh, log=e.log)
    e.install()
    save2 = e.saves / "Test Autosave 2.nimbyrails5"
    save2.write_bytes(b"FAKE SAVE TWO")
    os.utime(save2, (time.time() + 5, time.time() + 5))
    assert inst.status()["data"]["stale"]
    inst.refresh(log=e.log)
    assert (g / "nimby3d_data.bin").read_bytes() == b"N3D1FAKE SAVE TWO" and e.manifest()["save"] == str(save2)
    assert not inst.status()["data"]["stale"]
    stop = threading.Event()
    refreshed = []
    t = threading.Thread(target=inst.watch, kwargs=dict(stop=stop, log=e.log, interval=0.1, settle=0.2, on_refresh=refreshed.append), daemon=True)
    t.start()
    time.sleep(0.6)
    assert refreshed == [], "the newest save is already exported"
    assert inst.status()["watch"]["running"]
    save3 = e.saves / "Test Autosave 3.nimbyrails5"
    save3.write_bytes(b"FAKE SAVE THREE")
    os.utime(save3, (time.time() + 10, time.time() + 10))
    for _ in range(50):
        if refreshed:
            break
        time.sleep(0.1)
    assert refreshed and refreshed[0]["save"] == str(save3), refreshed
    # a half-written save (unreadable) is retried, not fatal
    save4 = e.saves / "Test Autosave 4.nimbyrails5"
    save4.write_bytes(b"BAD half written")
    os.utime(save4, (time.time() + 20, time.time() + 20))
    time.sleep(0.8)
    assert t.is_alive() and any("could not read" in l for l in e.logs)
    stop.set()
    t.join(5)
    assert not t.is_alive() and not inst.status()["watch"]["running"]


def test_legacy_record():
    """A game folder as the first versions of the tool left it (record: three SHAs; ReShade.ini rewritten by ReShade)."""
    e = Env("legacy")
    g = e.game
    shutil.copyfile(e.tools / "reshade" / "ReShade64.dll", g / "dxgi.dll")
    shutil.copyfile(e.tools / "nimby3d.addon64", g / "nimby3d.addon64")
    (g / "nimby3d_data.bin").write_bytes(b"N3D1old")
    (g / "nimby3d_landcover.tif").write_bytes(b"tif")
    (g / "ReShade.ini").write_text(inst.render_ini(inst.reshade_keys(None)) + "[DEPTH]\nX=1\n")
    (g / "ReShade.log").write_text("log")
    (g / "nimby3d_units.txt").write_text("learnt")
    (g / "nimby3d.addon64.old0").write_bytes(b"old addon")
    (g / inst.MANIFEST_NAME).write_text(json.dumps({"files": {n: inst.sha(g / n) for n in ("dxgi.dll", "nimby3d.addon64", "nimby3d_data.bin")},
                                                     "save": str(e.save), "stations": 1, "nodes": 2, "dem_tiles": 3}))
    s = inst.status()
    assert s["state"] == "installed" and s["manifest"]["legacy"] and s["reshade"]["ours"]
    assert any(f["name"] == "nimby3d_landcover.tif" for f in s["files"])
    e.addon(4)
    e.install()
    assert "[DEPTH]\nX=1" in (g / "ReShade.ini").read_text(), "ReShade's settings are kept"
    assert not (g / "nimby3d.addon64.old0").exists()
    m = e.manifest()
    assert m["format"] == 2 and m["reshade_ini"]["mode"] == "legacy" and m["legacy"]
    # what the first versions did stays known after the record is rewritten: a later install while the game
    # runs (the ini is not touched then) and the remove still treat ReShade.ini as the tool's
    RUNNING["value"] = True
    e.install()
    RUNNING["value"] = False
    s = inst.status()
    assert s["manifest"]["legacy"] and s["reshade"]["ini"] == "legacy"
    assert "ReShade.ini" in {d["name"] for d in inst.remove_plan()["delete"]}
    inst.remove(log=e.log)
    assert sorted(p.name for p in g.iterdir()) == ["NimbyRails.exe", "nimby3d_units.txt"]
    # a record that cannot be read proves nothing, and nothing is done without it (test_unreadable_record_...)
    shutil.copyfile(e.tools / "reshade" / "ReShade64.dll", g / "dxgi.dll")
    (g / "ReShade.ini").write_text("[GENERAL]\n")
    (g / inst.MANIFEST_NAME).write_text("{ not json")
    assert not inst.Manifest(g).legacy and inst.Manifest(g).unreadable
    before = listing(g)
    expect_error("record_unreadable", e.install)
    expect_error("record_unreadable", inst.remove, log=e.log)
    assert listing(g) == before


# ---------------------------------------------------------------- what the code review found

_k32.CreateFileW.restype = wintypes.HANDLE
_k32.CreateFileW.argtypes = [wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD, ctypes.c_void_p, wintypes.DWORD, wintypes.DWORD, wintypes.HANDLE]
_k32.CloseHandle.argtypes = [wintypes.HANDLE]


def _hold(path: Path):
    """As another program that has a file open and shares nothing (a scanner, a backup): the handle to close."""
    h = _k32.CreateFileW(str(path), 0x80000000, 0, None, 3, 0, None)  # GENERIC_READ, no sharing, OPEN_EXISTING
    assert h not in (None, 0, wintypes.HANDLE(-1).value), f"could not hold {path}: {ctypes.get_last_error()}"
    return h


def test_package_in_a_drive_root():
    """The package extracted straight into a drive (Q:\\Nimby3D-0.1.0), or its files into the drive's root itself:
    tools/install.py must load there (PROJECT.parents[1] does not exist). The source is run with a pretended place;
    nothing is written."""
    code = compile((PROJECT / "tools" / "install.py").read_text("utf-8"), "install.py", "exec")
    path = list(sys.path)
    try:
        for pretend in (r"Q:\Nimby3D-0.1.0\tools\install.py", r"Q:\tools\install.py", r"Q:\Games\Nimby3D-0.1.0\tools\install.py"):
            ns = {"__file__": pretend, "__name__": "install_elsewhere"}
            exec(code, ns)  # (was: IndexError for the first two)
            assert ns["DEV_TOOLS"] == Path(r"Q:\tools") and ns["PROJECT"] == Path(pretend).parent.parent, pretend
    finally:
        sys.path[:] = path


def test_startup_failure_is_reported():
    """A failure before the window or the server is up ends in manager.log and (not in tests: N3D_NO_SHELL) a message
    box, not in nothing: a copy of manager/app.py beside a tools/install.py that fails as it did in a drive's root,
    started as the launchers start it; then the real one with a port that is taken."""
    sys.path.insert(0, str(PROJECT / "manager"))
    import app as mgr
    e = Env("startfail")
    tree = e.root / "pkg"
    (tree / "manager").mkdir(parents=True)
    (tree / "tools").mkdir()
    shutil.copyfile(PROJECT / "manager" / "app.py", tree / "manager" / "app.py")
    (tree / "tools" / "install.py").write_text('raise IndexError("no such parent (a stand-in for a package that does not load)")\n')
    state = e.root / "state_fail"
    env = dict(os.environ, N3D_NO_SHELL="1", N3D_STATE_DIR=str(state))
    r = subprocess.run([sys.executable, "-B", str(tree / "manager" / "app.py"), "--headless"], capture_output=True, text=True, env=env, timeout=60)
    assert r.returncode == 3, (r.returncode, r.stderr[-800:])
    assert "IndexError: no such parent" in r.stderr and r.stdout == ""
    log = (state / "manager.log").read_text("utf-8")
    assert "Nimby3D could not start" in log and "IndexError: no such parent" in log and "install.py" in log, log
    pyw = Path(sys.executable).with_name("pythonw.exe")  # no console at all: what a double click runs
    if pyw.is_file():
        (state / "manager.log").unlink()
        r = subprocess.run([str(pyw), "-B", str(tree / "manager" / "app.py")], env=env, timeout=60)
        assert r.returncode == 3 and "IndexError: no such parent" in (state / "manager.log").read_text("utf-8")
    # through Nimby3D.pyw (the same report), and Nimby3D.pyw with no manager beside it (its own; no box in tests)
    shutil.copyfile(PROJECT / "Nimby3D.pyw", tree / "Nimby3D.pyw")
    (state / "manager.log").unlink()
    r = subprocess.run([sys.executable, "-B", str(tree / "Nimby3D.pyw"), "--headless"], capture_output=True, text=True, env=env, timeout=60)
    assert r.returncode == 3 and "IndexError: no such parent" in (state / "manager.log").read_text("utf-8"), (r.returncode, r.stderr[-800:])
    (e.root / "alone").mkdir()
    shutil.copyfile(PROJECT / "Nimby3D.pyw", e.root / "alone" / "Nimby3D.pyw")
    r = subprocess.run([sys.executable, "-B", str(e.root / "alone" / "Nimby3D.pyw")], capture_output=True, text=True, env=env, timeout=60)
    assert r.returncode == 1 and "app.py" in r.stderr, (r.returncode, r.stderr[-800:])
    # a failure in main itself: the port asked for belongs to someone else
    import socket
    taken = socket.socket()
    taken.bind(("127.0.0.1", 0))
    taken.listen(1)
    try:
        state2 = e.root / "state_port"
        r = subprocess.run([sys.executable, "-B", str(PROJECT / "manager" / "app.py"), "--headless", "--port", str(taken.getsockname()[1])],
                           capture_output=True, text=True, env=dict(env, N3D_STATE_DIR=str(state2)), timeout=60)
        assert r.returncode == 3 and ("OSError" in r.stderr or "PermissionError" in r.stderr), (r.returncode, r.stderr[-800:])
        assert "Nimby3D could not start" in (state2 / "manager.log").read_text("utf-8")
    finally:
        taken.close()
    # the words of the message box, and the log's place when the manager's own folder cannot be written
    for zh, started, first in ((False, False, "Nimby3D could not start."), (False, True, "Nimby3D stopped because of an error."),
                               (True, False, "Nimby3D 无法启动。"), (True, True, "Nimby3D 因出错而停止。")):
        text = mgr.failure_text(zh, started, "IndexError: 0\nsecond line", r"C:\x\manager.log")
        assert text.startswith(first + "\n\nIndexError: 0 second line\n\n") and r"C:\x\manager.log" in text and "ZIP" in text, text
    assert "manager.log" not in mgr.failure_text(False, False, "x", None)
    blocked = e.root / "a file where the folder should be"
    blocked.write_text("x")
    old = {k: os.environ.get(k) for k in ("N3D_STATE_DIR", "N3D_NO_SHELL")}
    os.environ.update(N3D_STATE_DIR=str(blocked), N3D_NO_SHELL="1")
    import tempfile
    temp = e.root / "temp"  # (the test's own "temporary folder": nothing is left in the real one)
    temp.mkdir()
    old_temp, tempfile.tempdir = tempfile.tempdir, str(temp)
    err, sys.stderr = sys.stderr, io.StringIO()
    try:
        try:
            raise ValueError("the reason")
        except ValueError:
            where = mgr.report_failure(*sys.exc_info())
        said, sys.stderr = sys.stderr.getvalue(), err
        assert "ValueError: the reason" in said
        assert where and Path(where) == temp / "manager.log", where
        text = Path(where).read_text("utf-8", errors="replace")
        assert "ValueError: the reason" in text
    finally:
        sys.stderr = err
        tempfile.tempdir = old_temp
        for k, v in old.items():
            os.environ.pop(k, None) if v is None else os.environ.__setitem__(k, v)


def test_unreadable_record_is_never_written_over():
    """A record that is there but cannot be read (damaged, not a record, held by another program) still is what proves
    which files are the tool's: no operation changes anything while it is so, and its bytes stay."""
    sys.path.insert(0, str(PROJECT / "manager"))
    import app as mgr
    e = Env("unreadable")
    g = e.game
    e.install()
    record = g / inst.MANIFEST_NAME
    good = record.read_bytes()
    vrm = e.vrm(e.root / "mine.vrm", b"my figure")
    stopped = threading.Event()
    stopped.set()  # (a watch that wrongly started would end at once instead of running on)
    ops = {
        "install": lambda: e.install(),
        "refresh": lambda: inst.refresh(log=e.log),
        "watch": lambda: inst.watch(stop=stopped, log=e.log, interval=0.05, settle=0.05),
        "disable": lambda: inst.disable(log=e.log),
        "enable": lambda: inst.enable(log=e.log),
        "set_avatar": lambda: inst.set_avatar(vrm, log=e.log),
        "clear_avatar": lambda: inst.clear_avatar(log=e.log),
        "remove_plan": lambda: inst.remove_plan(),
        "remove": lambda: inst.remove(log=e.log),
        "remove --purge": lambda: inst.remove(purge=True, log=e.log),
    }
    record.write_bytes(b"{ not json")
    before = listing(g)
    for name, op in ops.items():
        expect_error("record_unreadable", op)
        assert listing(g) == before, name
    for bad in (b"", b"[1, 2]", b'"text"', b'{"files": [], "history": {}}', b'{"files": {}, "history": {"dxgi.dll": "abc"}}',
                b'{"files": {}, "aside": {}}', good[:len(good) // 2], b"\xff\xfe\x00"):
        record.write_bytes(bad)
        before = listing(g)
        expect_error("record_unreadable", e.install)
        s = inst.status()  # the state is still shown
        assert s["manifest"]["exists"] and s["manifest"]["unreadable"] and s["state"] == "installed", bad[:20]
        assert listing(g) == before, bad[:20]
    # the manager: says so, and neither starts auto-sync nor makes a removal plan
    api = mgr.Api(mgr.Settings(e.root / "state" / "settings.json"), "headless", dry_shell=True)
    try:
        assert api.watch_start()["error"] == "record_unreadable" and not api._watching() and not api._settings.get("auto_watch")
        r = api.remove_plan()
        assert r["error"] == "record_unreadable" and r["params"]["name"] == inst.MANIFEST_NAME and inst.MANIFEST_NAME in r["message"]
        assert api.status()["status"]["manifest"]["unreadable"]
    finally:
        api._shutdown()
    # held by another program that shares nothing: the same, and fine again as soon as that one lets go
    record.write_bytes(good)
    h = _hold(record)
    try:
        assert inst.Manifest(g).unreadable
        expect_error("record_unreadable", e.install)
        expect_error("record_unreadable", inst.disable, log=e.log)
    finally:
        _k32.CloseHandle(h)
    assert record.read_bytes() == good and not inst.Manifest(g).unreadable
    s = inst.status()
    assert s["state"] == "installed" and s["reshade"]["ours"] and not s["reshade"]["foreign_dxgi"] and not s["manifest"]["unreadable"]
    e.install()  # (before: the unreadable record was written over by the first operation, and this was "foreign_dxgi" for good)
    inst.remove(log=e.log)
    assert sorted(p.name for p in g.iterdir()) == ["NimbyRails.exe"]
    # a record that is taken away while it is being read is simply not there
    assert not inst.Manifest(g).exists and not inst.Manifest(g).unreadable


def test_reshade_files_of_the_player_survive_any_first_action():
    """A ReShadePreset.ini, ReShade.log and ReShade.ini that were in the game folder before the tool's ReShade stay when
    it is removed, whatever was done first: the figure chosen or taken out, a leftover add-on turned off or on (each
    of these writes the install record before the first install does)."""
    mine = "[GENERAL]\r\nEffectSearchPaths=.\\fx\r\n\r\n[INPUT]\r\nKeyOverlay=36,0,0,0\r\n"

    def figure(e):
        inst.set_avatar(e.vrm(e.root / "mine.vrm", b"my figure"), log=e.log)

    def no_figure(e):
        inst.clear_avatar(log=e.log)

    def off(e):
        shutil.copyfile(e.tools / "nimby3d.addon64", e.game / "nimby3d.addon64")  # a leftover add-on, no record
        inst.disable(log=e.log)

    def on(e):
        shutil.copyfile(e.tools / "nimby3d.addon64", e.game / ("nimby3d.addon64" + inst.DISABLED_SUFFIX))
        inst.enable(log=e.log)

    def several(e):
        figure(e)
        off(e)
        inst.enable(log=e.log)
        inst.clear_avatar(log=e.log)

    for name, first in {"install": None, "figure": figure, "no_figure": no_figure, "off": off, "on": on, "several": several}.items():
        e = Env("order_" + name)
        g = e.game
        (g / "ReShade.ini").write_bytes(mine.encode())
        (g / "ReShade.log").write_text("their log")
        (g / "ReShadePreset.ini").write_text("Techniques=SMAA")
        if first:
            first(e)
            assert (g / inst.MANIFEST_NAME).exists() and "preexisting" not in e.manifest(), name  # the record is older than the install
        e.install()
        assert set(e.manifest()["preexisting"]) == {"ReShade.ini", "ReShade.log", "ReShadePreset.ini"}, (name, e.manifest()["preexisting"])
        (g / "ReShade.log1").write_text("written by the tool's ReShade")
        e.install()  # again: the list stays as it is
        plan = inst.remove_plan()
        assert {"ReShade.log", "ReShadePreset.ini"} <= {k["name"] for k in plan["keep"]}, (name, plan)
        assert "ReShade.log1" in {d["name"] for d in plan["delete"]}, name
        inst.remove(log=e.log)
        assert (g / "ReShade.log").read_text() == "their log" and (g / "ReShadePreset.ini").read_text() == "Techniques=SMAA", name
        assert (g / "ReShade.ini").read_bytes().decode() == mine, name
        assert sorted(p.name for p in g.iterdir()) == ["NimbyRails.exe", "ReShade.ini", "ReShade.log", "ReShadePreset.ini"], name
    # and where there was nothing of ReShade's: what the tool's ReShade writes later goes with it, figure first or not
    e = Env("order_clean")
    g = e.game
    figure(e)
    e.install()
    assert e.manifest()["preexisting"] == []
    (g / "ReShade.log").write_text("written by the tool's ReShade")
    (g / "ReShadePreset.ini").write_text("written by the tool's ReShade")
    inst.remove(log=e.log)
    assert sorted(p.name for p in g.iterdir()) == ["NimbyRails.exe"]


def test_a_list_written_without_looking_proves_nothing():
    """0.1.0 wrote "preexisting": [] into every record that was there before its first install (a figure chosen first,
    a leftover add-on turned off first) without looking at the folder. Such a list does not prove that a
    ReShadePreset.ini or a ReShade log came with the tool's ReShade: remove keeps them, except a log whose own first
    line shows the tool's ReShade wrote it. A list made by looking still decides alone."""
    def hello(version, dll) -> str:
        return (f"06:35:45:386 [60240] | INFO  | Initializing crosire's ReShade version '{version}' (64-bit) loaded from '{dll}' into "
                f"'{dll.parent / 'NimbyRails.exe'}' (0xE16BC6E1) ...\n06:35:45:400 [60240] | INFO  | Registering hooks ...\n")

    def as_0_1_0_left_it(e, when=None):
        """The record after 0.1.0's first install into a folder whose record was older than that install."""
        m = e.manifest()
        assert "format" in m and "preexisting" not in m
        m["preexisting"] = []
        m["installed_at"] = when or inst._now()
        (e.game / inst.MANIFEST_NAME).write_text(json.dumps(m, indent=1), "utf-8")
        e.install()
        m = e.manifest()
        assert m["preexisting"] == [] and "preexisting_seen" not in m and list(m).index("format") < list(m).index("preexisting")
        assert not inst.preexisting_proven(inst.Manifest(e.game))

    e = Env("unproven")
    g = e.game
    (g / "ReShade.log").write_text("their log")
    (g / "ReShadePreset.ini").write_text("Techniques=SMAA")
    inst.set_avatar(e.vrm(e.root / "mine.vrm", b"my figure"), log=e.log)  # the record is there before the install
    as_0_1_0_left_it(e)
    version = inst.file_version(g / "dxgi.dll")
    assert version and inst.file_version(g / "NimbyRails.exe") is None, "the stand-in for ReShade's dll has a version resource"
    later = time.time() + 120
    # another ReShade's log (the player had one of another version here once), and one the tool's ReShade has written since
    (g / "ReShade.log1").write_text(hello("5.9.2.1680", g / "dxgi.dll"))
    (g / "ReShade.log2").write_text(hello(version, g / "dxgi.dll"))
    for n in ("ReShade.log1", "ReShade.log2"):
        os.utime(g / n, (later, later))
    plan = inst.remove_plan()
    kept = {k["name"]: k for k in plan["keep"]}
    assert {"ReShade.log", "ReShade.log1", "ReShadePreset.ini"} <= set(kept), plan
    assert all(kept[n]["reason"] == "no_record" and kept[n]["unproven"] for n in ("ReShade.log", "ReShade.log1", "ReShadePreset.ini")), plan
    assert {d["name"]: d["reason"] for d in plan["delete"]}["ReShade.log2"] == "reshade_generated", plan
    # what does not make a log the tool's: written before the tool's first install, loaded from another folder, another dll
    for text, when in ((hello(version, g / "dxgi.dll"), time.time() - 86400), (hello(version, e.root / "elsewhere" / "dxgi.dll"), later),
                       (hello(version, g / "d3d11.dll"), later), (hello(version, g / "dxgi.dll").replace("ReShade version", "Shade version"), later),
                       ("x" * 5000 + hello(version, g / "dxgi.dll"), later), ("", later)):
        (g / "ReShade.log2").write_text(text)
        os.utime(g / "ReShade.log2", (when, when))
        assert not inst.reshade_log_is_ours(g, inst.Manifest(g), "ReShade.log2"), text[:80]
        assert "ReShade.log2" in {k["name"] for k in inst.remove_plan()["keep"]}
    (g / "ReShade.log2").write_text(hello(version, Path(str(g).upper()) / "DXGI.DLL"))  # (Windows' names: the case does not matter)
    os.utime(g / "ReShade.log2", (later, later))
    assert inst.reshade_log_is_ours(g, inst.Manifest(g), "ReShade.log2")
    e.logs.clear()
    r = inst.remove(log=e.log)
    assert sorted(p.name for p in g.iterdir()) == ["NimbyRails.exe", "ReShade.log", "ReShade.log1", "ReShadePreset.ini"], sorted(p.name for p in g.iterdir())
    assert (g / "ReShade.log").read_text() == "their log" and (g / "ReShadePreset.ini").read_text() == "Techniques=SMAA"
    assert r["unproven"] == ["ReShade.log", "ReShade.log1", "ReShadePreset.ini"] and "ReShade.log2" in r["removed"], r
    assert sum("does not prove" in line for line in e.logs) == 3, e.logs
    # the same record where everything of ReShade's really is the tool's ReShade's: the log goes by its own first
    # line, ReShadePreset.ini (which says nothing of who wrote it) stays, and the log says so
    e = Env("unproven_ours")
    g = e.game
    inst.set_avatar(e.vrm(e.root / "mine.vrm", b"my figure"), log=e.log)
    as_0_1_0_left_it(e)
    (g / "ReShade.log").write_text(hello(inst.file_version(g / "dxgi.dll"), g / "dxgi.dll"))
    os.utime(g / "ReShade.log", (later, later))
    (g / "ReShadePreset.ini").write_text("written by the tool's ReShade")
    inst.disable(log=e.log)  # (turned off: the dll is there under its other name, and still proves the version)
    assert inst.reshade_log_is_ours(g, inst.Manifest(g), "ReShade.log")
    inst.remove(log=e.log)
    assert sorted(p.name for p in g.iterdir()) == ["NimbyRails.exe", "ReShadePreset.ini"]
    # a record of a version that knew a ReShade of the tool's but kept no list: what was there before cannot be seen
    # any more, so the list it gets now is empty and proves as little
    e = Env("unproven_no_list")
    g = e.game
    e.install()
    m = e.manifest()
    assert m["preexisting"] == [] and m["preexisting_seen"] is True and inst.preexisting_proven(inst.Manifest(g))
    del m["preexisting"], m["preexisting_seen"]
    (g / inst.MANIFEST_NAME).write_text(json.dumps(m, indent=1), "utf-8")
    assert not inst.preexisting_proven(inst.Manifest(g))
    e.install()
    m = e.manifest()
    assert m["preexisting"] == [] and "preexisting_seen" not in m and not inst.preexisting_proven(inst.Manifest(g))
    (g / "ReShadePreset.ini").write_text("whose?")
    inst.remove(log=e.log)
    assert sorted(p.name for p in g.iterdir()) == ["NimbyRails.exe", "ReShadePreset.ini"]
    # proof enough, each alone: a list that names something, the mark, a list the first install wrote into a record
    # it made itself (0.1.0 looked then: the list stands before "format"), a record of the first versions
    e = Env("proven")
    g = e.game
    e.install()
    m = e.manifest()
    assert list(m).index("preexisting") < list(m).index("format")
    del m["preexisting_seen"]
    (g / inst.MANIFEST_NAME).write_text(json.dumps(m, indent=1), "utf-8")
    assert inst.preexisting_proven(inst.Manifest(g))
    (g / "ReShade.log").write_text("no first line of ReShade's")
    (g / "ReShadePreset.ini").write_text("written by the tool's ReShade")
    assert {"ReShade.log", "ReShadePreset.ini"} <= {d["name"] for d in inst.remove_plan()["delete"]}
    m = {k: v for k, v in m.items() if k != "preexisting"}
    for pre, mark, proven in (([], None, False), (["ReShade.log"], None, True), ([], True, True), ([], "yes", False), ("ReShade.log", True, False)):
        (g / inst.MANIFEST_NAME).write_text(json.dumps({**m, "preexisting": pre, **({"preexisting_seen": mark} if mark is not None else {})}), "utf-8")
        assert inst.preexisting_proven(inst.Manifest(g)) is proven, (pre, mark)
    (g / inst.MANIFEST_NAME).write_text(json.dumps({**m, "preexisting": ["ReShade.log"]}), "utf-8")
    plan = inst.remove_plan()
    assert "ReShade.log" in {k["name"] for k in plan["keep"]} and "ReShadePreset.ini" in {d["name"] for d in plan["delete"]}, plan
    assert not any(k.get("unproven") for k in plan["keep"])
    assert inst.preexisting_proven(inst.Manifest(g)) and not inst.preexisting_proven(inst.Manifest(e.root / "no game"))


def test_only_the_tools_own_old_copies_go():
    """<name>.old<N> is how the tool names a file it had to rename aside. A file of such a name that it did not put there
    (a player's backup of nimby3d.ini, another program's) is never deleted: only copies it recorded, or that are byte
    for byte a file it put under that name."""
    e = Env("asides")
    g = e.game
    e.install()
    (g / "nimby3d.ini").write_text("clouds=2\n")
    keep = {"nimby3d.ini.old1": b"my settings before I broke them", "nimby3d_units.txt.old0": b"a backup", "nimby3d.addon64.old7": b"not a build this tool put here",
            "dxgi.dll.old3": b"someone else's", "ReShade.ini.old0": b"[GENERAL]\n", "nimby3d_data.bin.old2": b"data from somewhere"}
    for n, data in keep.items():
        (g / n).write_bytes(data)
    shutil.copyfile(g / "nimby3d.addon64", g / "nimby3d.addon64.old0")  # byte for byte the tool's: an earlier version's aside
    shutil.copyfile(g / "dxgi.dll", g / "dxgi.dll.old0")
    assert sorted(inst.status()["staged"]) == ["dxgi.dll.old0", "nimby3d.addon64.old0"], inst.status()["staged"]
    e.addon(2)
    e.install()
    assert not (g / "nimby3d.addon64.old0").exists() and not (g / "dxgi.dll.old0").exists()
    for n, data in keep.items():
        assert (g / n).read_bytes() == data, n
    plan = inst.remove_plan()
    assert not {d["name"] for d in plan["delete"]} & set(keep), plan["delete"]
    inst.remove(log=e.log)
    assert sorted(p.name for p in g.iterdir()) == sorted(["NimbyRails.exe", "nimby3d.ini"] + list(keep))
    # a record that names something else as an aside (by hand, by a fault): not followed outside the pattern
    e.install()
    m = e.manifest()
    m["aside"] = ["NimbyRails.exe", "..\\saves\\Test Autosave 1.nimbyrails5", "nimby3d.ini.old1", 5]
    (g / inst.MANIFEST_NAME).write_text(json.dumps(m))
    assert [p.name for p in inst._aside_candidates(g, inst.Manifest(g))] == ["nimby3d.ini.old1"]
    e.install()
    assert (g / "NimbyRails.exe").exists() and e.save.exists()


def test_watch_leaves_a_save_it_cannot_export():
    """A save that cannot be exported as it is was tried again every round for as long as the manager ran (a log line
    and a full read of the save each time). Now WATCH_TRIES times, further apart, then not until it changes."""
    e = Env("watch_tries")
    e.install()
    tried = []
    real = inst.refresh

    def counting(game, save=None, **kw):
        tried.append(Path(save).name)
        return real(game, save, **kw)

    inst.refresh = counting
    stop = threading.Event()
    refreshed = []
    t = threading.Thread(target=inst.watch, kwargs=dict(stop=stop, log=e.log, interval=0.1, settle=0.05, on_refresh=refreshed.append), daemon=True)
    try:
        bad = e.saves / "Test Autosave 2.nimbyrails5"
        bad.write_bytes(b"BAD for good")
        os.utime(bad, (time.time() + 20, time.time() + 20))
        t.start()
        time.sleep(3.0)
        assert tried == [bad.name] * inst.WATCH_TRIES, tried
        assert sum("could not read" in l for l in e.logs) == inst.WATCH_TRIES and sum("not tried again" in l for l in e.logs) == 1, e.logs
        assert t.is_alive() and refreshed == []
        bad.write_bytes(b"FAKE SAVE written again, whole")  # the game saves again: read at once
        os.utime(bad, (time.time() + 30, time.time() + 30))
        for _ in range(50):
            if refreshed:
                break
            time.sleep(0.1)
        assert refreshed and refreshed[0]["save"] == str(bad) and tried[-1] == bad.name, (refreshed, tried)
    finally:
        stop.set()
        t.join(5)
        inst.refresh = real
    assert not t.is_alive()
    # two watches of one process (the manager starts a new one when the save or the game folder is changed, while the
    # old one may still be finishing): the old one's end does not take the new one's heartbeat away
    stops = [threading.Event(), threading.Event()]
    threads = [threading.Thread(target=inst.watch, kwargs=dict(stop=s, log=e.log, interval=5.0, settle=0.05), daemon=True) for s in stops]
    try:
        threads[0].start()
        time.sleep(0.3)
        threads[1].start()
        time.sleep(0.3)
        stops[0].set()
        threads[0].join(5)
        assert not threads[0].is_alive() and inst.watch_heartbeat_path().exists() and inst.status()["watch"]["running"]
    finally:
        for s in stops:
            s.set()
        threads[1].join(5)
    assert not inst.watch_heartbeat_path().exists() and not inst.status()["watch"]["running"]
    # the heartbeat is read by the manager's status, perhaps at the very moment the watch ends (Windows then refuses to
    # delete it): it is taken away all the same, not left to say "running" for another minute
    stop = threading.Event()
    t = threading.Thread(target=inst.watch, kwargs=dict(stop=stop, log=e.log, interval=0.2, settle=0.05), daemon=True)
    t.start()
    for _ in range(50):
        if inst.watch_heartbeat_path().exists():
            break
        time.sleep(0.05)
    h = _hold(inst.watch_heartbeat_path())
    try:
        stop.set()
        time.sleep(0.3)
        assert t.is_alive(), "it waits for the reader"
    finally:
        _k32.CloseHandle(h)
    t.join(5)
    assert not t.is_alive() and not inst.watch_heartbeat_path().exists() and inst.watch_state() is None


def test_data_files_get_the_folder_s_access_list():
    """The save's data files are made in a scratch folder inside the game folder and moved into place. Made with
    tempfile.mkdtemp, that folder is for its owner alone from Python 3.12.4 on (the package's Python is 3.13), and the
    files kept that: unreadable for every other account. They must have what any file made in the game folder has."""
    icacls = shutil.which("icacls")
    if not icacls:
        return "skipped (no icacls)"
    e = Env("acl")
    g = e.game
    e.install()
    (g / "plain.txt").write_text("x")

    def access(p: Path) -> list[str]:
        out = subprocess.run([icacls, str(p)], capture_output=True).stdout.decode("mbcs", "replace")
        return sorted(l.replace(str(p), "").strip() for l in out.splitlines() if ":(" in l.replace(str(p), ""))

    want = access(g / "plain.txt")
    assert want, "icacls lists the access of a plain file"
    for n in inst.DATA_FILES:
        assert access(g / n) == want, (n, access(g / n), want)
    newer = e.saves / "Test Autosave 2.nimbyrails5"
    newer.write_bytes(b"FAKE SAVE TWO")
    os.utime(newer, (time.time() + 5, time.time() + 5))
    inst.refresh(log=e.log)
    for n in ("nimby3d_data.bin", "nimby3d_tracks.bin"):
        assert access(g / n) == want, (n, access(g / n), want)
    assert not list(g.glob("nimby3d_tmp_*"))
    return f"{len(want)} entries, Python {sys.version.split()[0]}"


def test_finding_the_game_and_saves():
    e = Env("find")
    lib = e.root / "library"
    game = lib / "steamapps" / "common" / "NIMBY Rails"
    game.mkdir(parents=True)
    (game / "NimbyRails.exe").write_bytes(b"MZ")
    assert inst.game_folder_from(lib) == game and inst.game_folder_from(game) == game
    assert inst.game_folder_from(e.root) is None
    assert inst.find_game(lib, how="manual") == {"dir": str(game), "how": "manual", "valid": True}
    os.environ["N3D_GAME_DIR"] = str(e.root / "nothing here")
    f = inst.find_game()
    assert f["how"] == "env" and not f["valid"], "a wrong N3D_GAME_DIR is reported, never swapped for another folder"
    expect_error("game_not_found", inst.install, log=e.log)
    s = inst.status()
    assert s["state"] == "no_game" and not s["game"]["found"]
    os.environ["N3D_GAME_DIR"] = str(e.game)
    os.environ["N3D_SAVES_DIR"] = str(e.root / "empty")
    expect_error("no_saves", inst.newest_save)
    os.environ["N3D_SAVES_DIR"] = str(e.saves)
    assert inst.newest_save() == e.save
    # the payload folder comes before the developer's locations
    shutil.copyfile(PYD / VERSIONS[6], e.payload / "ReShade64.dll")
    assert inst.source("reshade") == (e.payload / "ReShade64.dll", "payload")
    assert inst.source("reshade", {"reshade": e.tools / "x.dll"})[1] == "argument"
    # what Steam says on this machine (read-only)
    libs = inst.steam_libraries()
    assert all(p.is_dir() for p in libs)


def test_ini_merge_and_strip():
    keys = inst.reshade_keys(Path(r"C:\shots"))
    text = "; comment\n[INPUT]\nKeyOverlay=36,0,0,0\n\n[OTHER]\nA=1\n"
    merged, added, sections = inst.ini_merge_missing(text, keys)
    assert "KeyOverlay=36,0,0,0" in merged and merged.count("KeyOverlay") == 1
    assert ["GENERAL", "NoReloadOnInit", "1"] in added and "INPUT" not in sections and "GENERAL" in sections
    assert inst.ini_strip(merged, added, sections) == text.rstrip("\n") + "\n"
    # a key the player changed after it was added stays
    changed = merged.replace("ShowFPS=0", "ShowFPS=1")
    assert "ShowFPS=1" in inst.ini_strip(changed, added, sections)
    # only line ends split lines: a form feed or other separator inside a value survives the round trip
    odd = "[GENERAL]\nPath=C:\\fx\x0cdir\u2028x\n"
    merged, added, sections = inst.ini_merge_missing(odd, keys)
    assert "Path=C:\\fx\x0cdir\u2028x\n" in merged and inst.ini_strip(merged, added, sections) == odd


def test_cli():
    e = Env("cli")
    py = sys.executable
    tool = str(PROJECT / "tools" / "install.py")
    env = dict(os.environ)
    r = subprocess.run([py, tool], capture_output=True, text=True, env=env)
    assert r.returncode == 1 and "Usage:" in r.stderr and "python install.py install" in r.stderr
    r = subprocess.run([py, tool, "status"], capture_output=True, text=True, env=env, encoding="utf-8")
    assert r.returncode == 0 and json.loads(r.stdout)["state"] == "not_installed", r.stderr
    r = subprocess.run([py, tool, "remove"], capture_output=True, text=True, env=env)
    assert r.returncode == 0 and "nothing to remove" in r.stdout
    r = subprocess.run([py, tool, "refresh"], capture_output=True, text=True, env=env)
    assert r.returncode == 1 and "not installed; run install first" in r.stderr
    r = subprocess.run([py, tool, "enable"], capture_output=True, text=True, env=env)
    assert r.returncode == 1 and "not installed" in r.stderr


def test_cli_real_save_export():
    """The command line with the real exporters on a copy of a real save (the save itself is only read)."""
    if "--quick" in sys.argv:
        return "skipped (--quick)"
    saves = inst.save_dir_candidates()
    real = None
    for d in saves:
        cands = sorted(d.glob("*.nimbyrails5"), key=lambda p: p.stat().st_mtime) if d.is_dir() else []
        if cands:
            real = cands[-1]
            break
    game = real_game()
    dem = game / "resources" / "maps" / "dem400.pmtiles" if game else None
    if real is None or dem is None or not dem.is_file():
        return "skipped (no real save, or no game folder with its elevation file, on this machine)"
    e = Env("cli_real")
    shutil.copyfile(real, e.saves / real.name)
    e.save.unlink()
    env = dict(os.environ, N3D_DEM=str(dem))
    tool = str(PROJECT / "tools" / "install.py")
    t = time.time()
    r = subprocess.run([sys.executable, tool, "install"], capture_output=True, text=True, env=env, encoding="utf-8", errors="replace")
    assert r.returncode == 0, r.stderr[-2000:]
    assert "installed into" in r.stdout and "data from" in r.stdout, r.stdout
    head = (e.game / "nimby3d_data.bin").read_bytes()[:4]
    assert head == b"N3D1" and (e.game / "nimby3d_tracks.bin").read_bytes()[:4] == b"N3DT" and (e.game / "nimby3d_dem.bin").read_bytes()[:4] == b"N3DE"
    r = subprocess.run([sys.executable, tool, "refresh"], capture_output=True, text=True, env=env, encoding="utf-8", errors="replace")
    assert r.returncode == 0 and "data from" in r.stdout, r.stderr[-2000:]
    r = subprocess.run([sys.executable, tool, "disable"], capture_output=True, text=True, env=env)
    assert r.returncode == 0 and (e.game / "nimby3d.addon64.nimby3d-disabled").exists(), r.stderr
    r = subprocess.run([sys.executable, tool, "enable"], capture_output=True, text=True, env=env)
    assert r.returncode == 0 and (e.game / "nimby3d.addon64").exists(), r.stderr
    w = subprocess.Popen([sys.executable, "-u", tool, "watch"], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, env=env)
    time.sleep(4)
    w.terminate()
    out, err = w.communicate(10)
    assert "watching" in out, (out, err)
    r = subprocess.run([sys.executable, tool, "remove"], capture_output=True, text=True, env=env)
    assert r.returncode == 0 and "removed:" in r.stdout, r.stderr
    assert sorted(p.name for p in e.game.iterdir()) == ["NimbyRails.exe"]
    shutil.rmtree(e.saves)  # no copy of the player's save is left behind
    return f"exported {real.name} (copy) in {time.time() - t:.1f} s"


# ---------------------------------------------------------------- the manager (manager/app.py)

def _http(base, name, *args, token=None, headers=None, method="POST", path=None):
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


def test_manager_api_over_http():
    sys.path.insert(0, str(PROJECT / "manager"))
    import app as mgr
    assert mgr.core is inst, "the manager drives the same install module"
    e = Env("manager")
    g = e.game
    pick_vrm = e.vrm(e.root / "Figure.vrm", b"chosen in the manager")
    lib = e.root / "library"
    (lib / "steamapps" / "common" / "NIMBY Rails").mkdir(parents=True)
    (lib / "steamapps" / "common" / "NIMBY Rails" / "NimbyRails.exe").write_bytes(b"MZ")
    os.environ.update(N3D_NO_SHELL="1", N3D_TEST_PICK_AVATAR=str(pick_vrm), N3D_TEST_PICK_SAVE=str(e.save), N3D_TEST_PICK_FOLDER=str(lib))
    settings = mgr.Settings(e.root / "state" / "settings.json")
    api = mgr.Api(settings, "headless", dry_shell=True)
    server, token = mgr.serve(api)
    base = f"http://127.0.0.1:{server.server_address[1]}"
    seq = [0]

    def call(name, *args):
        code, body, _ = _http(base, name, *args, token=token)
        assert code == 200, (name, code, body)
        return body

    def wait_op(op, timeout=20):
        end = time.time() + timeout
        while time.time() < end:
            r = call("events", seq[0], 5)
            seq[0] = r["seq"]
            for ev in r["events"]:
                if ev["type"] == "op_end" and ev["op"] == op:
                    return ev
        raise AssertionError(f"no op_end for {op}")

    try:
        # the page and the guards
        code, body, hdr = _http(base, "", method="GET", path="/")
        assert code == 200 and b"<title>Nimby3D</title>" in body and "default-src 'self'" in hdr.get("Content-Security-Policy", "")
        for p in ("/app.js", "/style.css", "/icon.svg"):
            assert _http(base, "", method="GET", path=p)[0] == 200, p
        assert _http(base, "", method="GET", path="/../tools/install.py")[0] == 404
        assert _http(base, "", method="GET", path="/", headers={"Host": "evil.example:80"})[0] == 403
        assert _http(base, "status")[0] == 401, "no token"
        assert _http(base, "status", token="wrong")[0] == 401
        assert _http(base, "status", token=token, headers={"Origin": "http://evil.example"})[0] == 403
        assert _http(base, "close", token=token)[0] == 404 and _http(base, "_run", token=token)[0] == 404
        assert _http(base, "status", 1, 2, 3, token=token)[0] == 400

        h = call("hello")
        assert h["ok"] and h["mode"] == "headless" and h["system_lang"] in ("zh", "en")
        s = call("status")["status"]
        assert s["state"] == "not_installed" and s["game"]["found"] and s["game"]["how"] == "env" and s["app"]["busy"] is None
        assert call("set_pref", "lang", "zh")["ok"] and call("set_pref", "theme", "dark")["ok"]
        assert call("set_pref", "game_dir", "C:\\")["error"] == "bad_pref" and call("set_pref", "theme", "pink")["error"] == "bad_pref"
        assert json.loads((e.root / "state" / "settings.json").read_text())["lang"] == "zh"
        assert call("refresh")["ok"] and wait_op("refresh")["error"] == "not_installed"
        assert call("watch_start")["error"] == "not_installed"

        # install, with a slow export so a second operation finds it busy
        real = inst._exporters
        inst._exporters = lambda: ((lambda s, o: (time.sleep(1.0), fake_export(s, o))[1]), fake_dem, fake_tracks)
        try:
            assert call("install") == {"ok": True, "op": "install"}
            time.sleep(0.2)
            assert call("status")["status"]["app"]["busy"] == "install"
            assert call("disable")["error"] == "busy" and call("remove")["error"] == "busy"
            end = wait_op("install")
        finally:
            inst._exporters = real
        assert end["ok"] and end["result"]["stations"] == 3, end
        r = call("events", 0, 0)
        kinds = {ev["type"] for ev in r["events"]}
        assert {"op_start", "op_end", "log", "progress"} <= kinds, kinds
        assert any(ev["type"] == "log" and ev.get("key") == "put" and ev["params"]["name"] == "dxgi.dll" for ev in r["events"])
        s = call("status")["status"]
        assert s["state"] == "installed" and s["files_summary"]["missing"] == 0 and s["data"]["stations"] == 3

        # refresh, auto-sync
        assert call("refresh")["ok"] and wait_op("refresh")["ok"]
        assert call("watch_start")["ok"]
        time.sleep(0.5)
        s = call("status")["status"]
        assert s["watch"]["running"] and s["app"]["watch_own"] and s["app"]["auto_watch"]
        newer = e.saves / "Test Autosave 9.nimbyrails5"
        newer.write_bytes(b"FAKE SAVE NINE")
        os.utime(newer, (time.time() + 30, time.time() + 30))
        synced = None
        end = time.time() + 30
        while time.time() < end and not synced:
            r = call("events", seq[0], 5)
            seq[0] = r["seq"]
            synced = next((ev for ev in r["events"] if ev["type"] == "synced"), None)
        assert synced and synced["result"]["save"] == str(newer), "auto-sync refreshed the new save"
        assert call("watch_stop")["ok"]
        time.sleep(0.3)
        s = call("status")["status"]
        assert not s["watch"]["running"] and not s["app"]["auto_watch"]

        # disable / enable
        assert call("disable")["ok"] and wait_op("disable")["ok"]
        assert call("status")["status"]["state"] == "disabled"
        assert call("enable")["ok"] and wait_op("enable")["ok"]
        assert call("status")["status"]["state"] == "installed"
        RUNNING["value"] = True
        assert call("disable")["ok"] and wait_op("disable")["error"] == "game_running"
        RUNNING["value"] = False

        # saves: pin one (refreshes at once), back to the newest
        r = call("choose_save")
        assert r["ok"] and r["save"] == str(e.save) and r["refreshing"]
        wait_op("refresh")
        s = call("status")["status"]
        assert s["app"]["pinned_save"] == str(e.save) and s["data"]["save"] == str(e.save)
        assert call("use_newest_save")["ok"]
        wait_op("refresh")
        assert call("status")["status"]["app"]["pinned_save"] is None

        # the player's figure
        assert call("choose_avatar")["ok"] and wait_op("avatar")["ok"]
        a = call("status")["status"]["avatar"]
        assert a["present"] and a["name"] == "Figure.vrm" and (g / "nimby3d_avatar.vrm").read_bytes().endswith(b"chosen in the manager")
        os.environ["N3D_TEST_PICK_AVATAR"] = str(e.root / "Bad.vrm")
        (e.root / "Bad.vrm").write_bytes(b"nope")
        assert call("choose_avatar")["error"] == "avatar_bad"
        os.environ["N3D_TEST_PICK_AVATAR"] = ""
        assert call("choose_avatar") == {"ok": False, "cancelled": True}
        assert call("clear_avatar")["ok"] and wait_op("clear_avatar")["ok"]
        assert not call("status")["status"]["avatar"]["present"]

        # logs and Explorer (not opened in tests)
        (g / "nimby3d_probe.log").write_text("\n".join(f"line {i}" for i in range(300)) + "\n")
        r = call("read_log", "nimby3d_probe.log", 200)
        assert r["ok"] and len(r["log"]["lines"]) == 200 and r["log"]["lines"][-1] == "line 299"
        assert call("read_log", "ReShade.log", 50)["log"]["exists"] is False
        assert call("read_log", "..\\..\\secret.txt", 5)["error"] == "bad_log"
        assert call("open_game_folder")["dry"] and call("open_log", "nimby3d_probe.log")["dry"]
        assert call("open_log", "C:\\Windows\\win.ini")["error"] == "bad_log"
        s = call("status")["status"]
        assert any(l["name"] == "nimby3d_probe.log" and l["size"] > 0 for l in s["logs"])

        # the game folder: chosen (a Steam library picked: the game inside it), wrong, back to automatic
        r = call("choose_game_folder")
        assert r["ok"] and r["dir"] == str(lib / "steamapps" / "common" / "NIMBY Rails")
        s = call("status")["status"]
        assert s["game"]["how"] == "manual" and s["state"] == "not_installed" and s["app"]["manual_game"]
        assert call("set_game_folder", str(e.root))["error"] == "bad_folder"
        r = call("auto_game_folder")
        assert r["ok"] and r["found"]["dir"] == str(g)
        assert call("status")["status"]["state"] == "installed"

        # uninstall: the plan lists exactly what goes
        (g / "nimby3d.ini").write_text("x")
        plan = call("remove_plan", False)["plan"]
        assert "nimby3d.ini" in {k["name"] for k in plan["keep"]} and "dxgi.dll" in {d["name"] for d in plan["delete"]}
        plan = call("remove_plan", True)["plan"]
        assert "nimby3d.ini" in {d["name"] for d in plan["delete"]}
        assert call("remove", True)["ok"] and wait_op("remove")["ok"]
        assert sorted(p.name for p in g.iterdir()) == ["NimbyRails.exe"]
        assert call("status")["status"]["state"] == "not_installed"
    finally:
        api._shutdown()
        server.shutdown()
        server.server_close()
        for k in ("N3D_TEST_PICK_AVATAR", "N3D_TEST_PICK_SAVE", "N3D_TEST_PICK_FOLDER"):
            os.environ.pop(k, None)


def _raw_http(port: int, request: bytes, wait: float = 8.0) -> tuple[int, bytes]:
    """A request sent as it is (the ones a browser would not send): (status, body); status 0 when no answer came."""
    import socket
    out = b""
    with socket.create_connection(("127.0.0.1", port), timeout=wait) as s:
        s.sendall(request)
        try:
            while True:
                got = s.recv(65536)
                if not got:
                    break
                out += got
                head, sep, rest = out.partition(b"\r\n\r\n")
                length = [int(line.split(b":")[1]) for line in head.split(b"\r\n") if line.lower().startswith(b"content-length")]
                if sep and length and len(rest) >= length[0]:
                    break
        except (socket.timeout, OSError):
            return 0, out
    if not out.startswith(b"HTTP/"):
        return 0, out
    return int(out.split(b" ", 2)[1]), out.partition(b"\r\n\r\n")[2]


def test_manager_http_answers_bad_requests():
    """The local server answers every request, the odd ones too: each of these ended the connection without an answer
    (an exception in the request's thread), and a length of -1 kept that thread reading for as long as the page stayed."""
    import contextlib
    sys.path.insert(0, str(PROJECT / "manager"))
    import app as mgr
    e = Env("manager_http")
    os.environ["N3D_NO_SHELL"] = "1"
    api = mgr.Api(mgr.Settings(e.root / "state" / "settings.json"), "headless", dry_shell=True)
    server, token = mgr.serve(api)
    port = server.server_address[1]
    static, _ = mgr.serve(api, static_only=True)

    def post(name: bytes, body: bytes = b'{"args": []}', tok: bytes | None = None, length=None, to: int = port) -> tuple[int, bytes]:
        tok = token.encode() if tok is None else tok
        return _raw_http(to, b"POST /api/" + name + b" HTTP/1.1\r\nHost: 127.0.0.1:" + str(to).encode() + b"\r\nX-Nimby3D-Token: " + tok
                         + b"\r\nContent-Type: application/json\r\nContent-Length: " + str(len(body) if length is None else length).encode() + b"\r\n\r\n" + body)

    try:
        code, body = post(b"hello")
        assert code == 200 and json.loads(body)["ok"]
        # a token that is not ASCII (hmac.compare_digest takes no such text)
        for tok in (b"\xe9\xe9", "令牌".encode(), token.encode() + b"\xff", b""):
            code, body = post(b"status", tok=tok)
            assert code == 401 and json.loads(body) == {"ok": False, "error": "token"}, (tok, code, body)
        # lengths that are no lengths
        for length in (-1, -65536, "abc", "1e3", ""):
            code, body = post(b"status", length=length)
            assert code == (200 if length == "" else 400), (length, code, body)
        # brackets nested deeper than Python follows them (as a page's call, which may be large)
        deep = b'{"args": ["hello", ' + b"[" * 60000 + b"]" * 60000 + b"]}"
        code, body = post(b"page_call", deep)
        assert code == 400 and json.loads(body)["error"] == "bad_request", (code, body[:200])
        for bad in (b"[1, 2]", b'"text"', b"{not json", b'{"args": 5}', b"\xff\xfe"):
            assert post(b"status", bad)[0] == 400, bad
        # a reply with half a character in it: nimby3d.ini names a pack in bytes that are not UTF-8 (typed in an editor
        # that saved it in the system's code page)
        (e.game / "nimby3d.ini").write_bytes(b"shaderpack=1\r\nshaderpack_file=\xb9\xe2\xd3\xb0 BSL.zip\r\n")
        direct = api.packs_list()
        assert direct["ok"] and any(0xD800 <= ord(c) <= 0xDFFF for c in direct["selection"]["file"]), "the case: a name that is no text"
        code, body = post(b"packs_list")
        assert code == 200 and json.loads(body)["selection"]["file"] == direct["selection"]["file"], (code, body[:200])
        # an exception nobody expected in a call: an answer the page can show
        api.hello = lambda: 1 // 0
        with contextlib.redirect_stderr(io.StringIO()):
            code, body = post(b"hello")
        del api.hello
        r = json.loads(body)
        assert code == 500 and r["ok"] is False and r["error"] == "unexpected" and "ZeroDivisionError" in r["message"], (code, r)
        # the window's own server gives the page's files and takes no calls, whatever the token
        code, body, hdr = _http(f"http://127.0.0.1:{static.server_address[1]}", "", method="GET", path="/")
        assert code == 200 and b"<title>Nimby3D</title>" in body and "default-src 'self'" in hdr.get("Content-Security-Policy", "")
        for tok in (None, b"x"):
            code, body = post(b"hello", tok=tok, to=static.server_address[1])
            assert code == 403 and json.loads(body) == {"ok": False, "error": "forbidden"}, (code, body)
        # and all of that left the server as it was
        code, body = post(b"hello")
        assert code == 200 and json.loads(body)["ok"]
        assert sum(t.name.startswith("Thread-") and t.is_alive() for t in threading.enumerate()) < 20, "no request is still being read"
    finally:
        api._shutdown()
        for s in (server, static):
            s.shutdown()
            s.server_close()


def test_manager_auto_sync_keeps_running():
    """Auto-sync is a switch the player sets once. It stays on through what the manager does: installing (it starts
    when there is an install to watch), another save or game folder (the watch follows; the one that was running may
    still be in the middle of a long export and is not waited for), and it is off only when switched off."""
    sys.path.insert(0, str(PROJECT / "manager"))
    import app as mgr
    e = Env("manager_watch")
    g = e.game
    other = e.root / "other" / "NIMBY Rails"
    other.mkdir(parents=True)
    (other / "NimbyRails.exe").write_bytes(b"MZ")
    os.environ.update(N3D_NO_SHELL="1", N3D_TEST_PICK_SAVE=str(e.save))
    settings = mgr.Settings(e.root / "state" / "settings.json")
    api = mgr.Api(settings, "headless", dry_shell=True)
    real_watch, real_exporters = inst.watch, inst._exporters
    inst.watch = lambda *a, **kw: real_watch(*a, **dict(kw, interval=0.2, settle=0.05))  # (shorter rounds)

    def until(what, check, timeout=15.0):
        end = time.time() + timeout
        while time.time() < end:
            if check():
                return
            time.sleep(0.05)
        raise AssertionError(f"not within {timeout} s: {what} (watching {api._watching()}, heartbeat {inst.watch_state()}, operation {api._op}, "
                             f"threads {sorted(t.name for t in threading.enumerate() if t.name.startswith('n3d'))})")

    def events(kind):
        return [ev for ev in api.events(0, 0)["events"] if ev["type"] == kind]

    try:
        # switched on before there is anything to watch (as main() keeps the wish of an earlier run): starts with the install
        settings.set("auto_watch", True)
        assert api.watch_start()["error"] == "not_installed" and settings.get("auto_watch") and not api._watching()
        assert api.install()["ok"]
        until("auto-sync starts once installed", api._watching)
        until("the heartbeat", lambda: (inst.watch_state() or {}).get("game") == str(g))
        # a long export is running when another save is chosen: the choice returns at once and the new watch runs
        inst._exporters = lambda: ((lambda s, o: (time.sleep(2.5), fake_export(s, o))[1]), fake_dem, fake_tracks)
        newer = e.saves / "Test Autosave 2.nimbyrails5"
        newer.write_bytes(b"FAKE SAVE TWO")
        os.utime(newer, (time.time() + 10, time.time() + 10))
        until("the slow sync begins", lambda: (api._op or {}).get("name") == "sync")
        old_thread = api._watch_thread
        t0 = time.time()
        r = api.choose_save()
        took = time.time() - t0
        assert r["ok"] and r["save"] == str(e.save) and took < 1.5, (r, took)
        assert api._watching() and api._watch_thread is not old_thread and old_thread.is_alive() and settings.get("auto_watch"), "a new watch beside the old one"
        until("the old watch ends with its export", lambda: not old_thread.is_alive())
        inst._exporters = real_exporters
        assert api._watching() and settings.get("auto_watch"), "its end is not the end of auto-sync"
        assert not [ev for ev in events("watch") if ev.get("running") is False], events("watch")
        until("the new watch's heartbeat", lambda: (inst.watch_state() or {}).get("save") == str(e.save))
        assert api.status()["status"]["watch"]["running"] and api.status()["status"]["app"]["watch_own"]
        # ... and it works: the save chosen is written again and synced
        n = len(events("synced"))
        e.save.write_bytes(b"FAKE SAVE 1, played on")
        os.utime(e.save, (time.time() + 20, time.time() + 20))
        until("the chosen save is synced", lambda: len(events("synced")) > n and events("synced")[-1]["result"]["save"] == str(e.save))
        # another game folder with no install in it: nothing to watch there, the switch stays; back: it runs again
        until("idle", lambda: api._op is None)
        r = api.set_game_folder(str(other))
        assert r["ok"] and settings.get("auto_watch")
        until("the watch of the first folder ends", lambda: not api._watching() and inst.watch_state() is None)
        assert settings.get("auto_watch"), "the switch is the player's"
        r = api.auto_game_folder()
        assert r["ok"] and r["found"]["dir"] == str(g)
        until("auto-sync runs again in the first folder", lambda: api._watching() and (inst.watch_state() or {}).get("game") == str(g))
        # switched off: off, also after the next operation
        assert api.watch_stop()["ok"] and not settings.get("auto_watch")
        until("stopped", lambda: not api._watching())
        assert api.refresh()["ok"]
        until("the refresh ends", lambda: api._op is None and any(ev["op"] == "refresh" for ev in events("op_end")))
        time.sleep(0.3)
        assert not api._watching() and not settings.get("auto_watch")
        # removing switches it off (there is nothing left to watch)
        assert api.watch_start()["ok"] and api._watching()
        assert api.remove()["ok"]
        until("removed", lambda: api._op is None and any(ev["op"] == "remove" for ev in events("op_end")))
        time.sleep(0.3)
        assert not api._watching() and not settings.get("auto_watch") and sorted(p.name for p in g.iterdir()) == ["NimbyRails.exe"]
    finally:
        inst.watch, inst._exporters = real_watch, real_exporters
        api._shutdown()
        os.environ.pop("N3D_TEST_PICK_SAVE", None)


def test_manager_headless_entry_point():
    """python manager/app.py --headless: the real process (real exporters are not reached: nothing is installed)."""
    e = Env("manager_proc")
    env = dict(os.environ, N3D_NO_SHELL="1")
    p = subprocess.Popen([sys.executable, "-u", str(PROJECT / "manager" / "app.py"), "--headless"], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, env=env)
    try:
        info = json.loads(p.stdout.readline())
        base = f"http://127.0.0.1:{info['port']}"
        assert info["url"].startswith(base + "/#t=")
        code, body, _ = _http(base, "hello", token=info["token"])
        assert code == 200 and body["mode"] == "headless"
        code, body, _ = _http(base, "status", token=info["token"])
        assert code == 200 and body["status"]["game"]["dir"] == str(e.game) and body["status"]["state"] == "not_installed"
        assert _http(base, "choose_game_folder", token=info["token"])[1]["error"] == "no_dialog", "headless never opens a dialog"
        code, body, _ = _http(base, "remove_plan", token=info["token"])
        assert code == 200 and body["plan"]["delete"] == []
    finally:
        p.terminate()
        p.wait(10)


def test_manager_in_a_folder_with_address_characters():
    """The package extracted into a folder whose name has characters that mean something in an address (#, %, ?
    cannot be in a Windows name, &, =, ;, a space): the manager starts there and its page is served. (The window gets
    the page from this same local server, as http://127.0.0.1:<port>/, so no part of the folder's path is in an
    address; given the file's path, pywebview cut it at the "#".)"""
    sys.path.insert(0, str(PROJECT / "manager"))
    import app as mgr
    e = Env("manager_hash")
    tree = e.root / "Nimby3D #1 100%25 a&b=c; (x)"
    (tree / "manager").mkdir(parents=True)
    (tree / "tools").mkdir()
    for f in (PROJECT / "manager").glob("*.py"):
        shutil.copyfile(f, tree / "manager" / f.name)
    shutil.copytree(PROJECT / "manager" / "ui", tree / "manager" / "ui")
    for n in ("install.py", "export_data.py", "station_icons.py"):
        shutil.copyfile(PROJECT / "tools" / n, tree / "tools" / n)
    shutil.copyfile(PROJECT / "VERSION", tree / "VERSION")
    env = dict(os.environ, N3D_NO_SHELL="1")
    p = subprocess.Popen([sys.executable, "-B", "-u", str(tree / "manager" / "app.py"), "--headless"], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, env=env)
    try:
        info = json.loads(p.stdout.readline())
        base = f"http://127.0.0.1:{info['port']}"
        code, body, hdr = _http(base, "", method="GET", path="/")
        assert code == 200 and b"<title>Nimby3D</title>" in body and "default-src 'self'" in hdr.get("Content-Security-Policy", "")
        for path in ("/app.js", "/style.css", "/?again=1", "/index.html"):
            assert _http(base, "", method="GET", path=path)[0] == 200, path
        code, body, _ = _http(base, "hello", token=info["token"])
        assert code == 200 and body["ok"] and body["version"] == (PROJECT / "VERSION").read_text("utf-8").strip()
    finally:
        p.terminate()
        p.wait(10)
    # what the window is given: the local server's address, and that address only counts as the manager's own
    guard = mgr.WindowGuard(mgr.Api(mgr.Settings(e.root / "state" / "settings.json"), "headless", dry_shell=True), base)
    assert guard.origin == base and guard.own(base + "/?again=1") and not guard.own((tree / "manager" / "ui" / "index.html").as_uri())
    guard.api._shutdown()


def test_manager_language_play_and_links():
    """The language follows the system until one is chosen; Install & Play starts the game afterwards (not while it
    runs); links open only the page's own destinations. Explorer, Steam and the browser are never opened here."""
    sys.path.insert(0, str(PROJECT / "manager"))
    import app as mgr
    e = Env("manager_play")
    os.environ["N3D_NO_SHELL"] = "1"
    settings = mgr.Settings(e.root / "state" / "settings.json")
    api = mgr.Api(settings, "headless", dry_shell=True)
    try:
        h = api.hello()
        assert h["default_lang"] == mgr.system_lang() and h["prefs"]["lang"] is None and api._lang() == mgr.system_lang()
        other = "en" if mgr.system_lang() == "zh" else "zh"
        assert api.set_pref("lang", other)["ok"] and api._lang() == other and api.hello()["prefs"]["lang"] == other
        assert mgr.Settings(e.root / "state" / "settings.json").get("lang") == other, "the choice is remembered"
        assert api.open_url("https://github.com/adaihappyjan")["dry"] and api.open_url("https://github.com/adaihappyjan/NIMBY-Timetable-Toolkit")["ok"]
        assert api.open_url("steam://store/1134710")["ok"] and api.open_url("https://example.com")["error"] == "bad_link"
        # the train editor's links: anything on GitHub, the Steam Community (Workshop) and pixiv, nothing that only looks like them
        for url in ("https://steamcommunity.com/sharedfiles/filedetails/?id=1", "https://www.pixiv.net/users/1", "https://github.com/someone/mod"):
            assert api.open_url(url)["ok"], url
        for url in ("https://github.com.evil.example/x", "https://github.com@evil.example/", "http://github.com/x", "https://github.com:8443/x",
                    "https://pixiv.net/x", "javascript:alert(1)", "file:///C:/Windows/win.ini", "https://evil.example/https://github.com/"):
            assert api.open_url(url)["error"] == "bad_link", url
        # the link ends up in the command line Windows starts the browser or Steam with: whatever the destination,
        # nothing that would be more than one word there (a quote, a space of any kind, a backslash, a control character)
        for url in ('steam://store/1134710/" -silent -applaunch 1', "steam://store/1134710/x y", "steam://store/1134710/\tx",
                    "https://store.steampowered.com/app/1134710/x y", 'https://store.steampowered.com/app/1134710/"', 'https://github.com/a"b',
                    "https://github.com/a b", "https://github.com/a\\b", "https://github.com/a\nb", "https://github.com/a\u3000b",
                    "https://github.com/a\x7fb", "https://github.com/a\x00b", " https://github.com/a", "https://github.com/a\u00a0b"):
            assert not mgr.link_allowed(url) and api.open_url(url)["error"] == "bad_link", ascii(url)
        for url in (None, 5, ["https://github.com/a"], b"https://github.com/a"):
            assert not mgr.link_allowed(url), url
        for url in ("https://www.pixiv.net/users/1?x=%E3%81%82&y=1#top", "steam://store/1134710/", "https://store.steampowered.com/app/1134710/NIMBY_Rails/"):
            assert mgr.link_allowed(url), url

        def finish(op):
            for _ in range(200):
                for ev in api.events(0, 0)["events"][::-1]:
                    if ev["type"] == "op_end" and ev["op"] == op:
                        return ev
                time.sleep(0.05)
            raise AssertionError(op)

        assert api.install(True)["ok"]
        end = finish("install")
        assert end["ok"] and end["result"]["launched"] == "dry", end
        assert api.play() == {"ok": True, "launched": "dry"}
        RUNNING["value"] = True
        assert api.play()["error"] == "already_running"
        assert api.disable()["ok"] and finish("disable")["error"] == "game_running"
        RUNNING["value"] = False
        assert api.disable()["ok"]
        time.sleep(0.3)
        api._events.items.clear()
        RUNNING["value"] = True  # enabling while the game runs: no second copy of the game is started
        assert api.enable(True)["ok"]
        end = finish("enable")
        assert end["ok"] and "launched" not in end["result"], end
    finally:
        RUNNING["value"] = False
        api._shutdown()


def test_status_with_sources_missing():
    """A package missing files (half extracted, files removed) must still show its state, not fail."""
    e = Env("missing_sources")
    e.install()
    (e.tools / "reshade" / "ReShade64.dll").unlink()
    (e.tools / "nimby3d.addon64").unlink()
    s = inst.status()
    assert s["state"] == "installed" and s["available"] == {} and not s["update_available"]
    assert not s["sources"]["reshade"]["exists"] and not s["sources"]["addon"]["exists"]
    expect_error("missing_source", e.install)


def _motw(path: Path) -> None:
    with open(str(path) + ":Zone.Identifier", "w") as f:
        f.write("[ZoneTransfer]\r\nZoneId=3\r\n")


def _has_motw(path: Path) -> bool:
    return os.path.exists(str(path) + ":Zone.Identifier")


def test_mark_of_the_web():
    """Files from a downloaded ZIP carry a Zone.Identifier stream: none reaches the game folder, and the
    manager takes it off its own files."""
    e = Env("motw")
    for p in [e.tools / "nimby3d.addon64", e.tools / "reshade" / "ReShade64.dll", e.tools / "textures.bin"] + list((e.tools / "ambient").iterdir()):
        _motw(p)
        assert _has_motw(p)
    e.install()
    for n in ("dxgi.dll", "nimby3d.addon64", "nimby3d_textures.bin", "nimby3d_ambient/bus_lod0.glb", "nimby3d_avatar.vrm"):
        assert (e.game / n).exists() and not _has_motw(e.game / n), n
    sys.path.insert(0, str(PROJECT / "manager"))
    import app as mgr
    tree = e.root / "pkg"
    (tree / "runtime" / "Lib").mkdir(parents=True)
    files = [tree / "a.dll", tree / "runtime" / "Lib" / "b.py", tree / "runtime" / "python.exe"]
    for f in files:
        f.write_bytes(b"x")
        _motw(f)
    assert mgr.unblock_tree(tree) == 3 and not any(_has_motw(f) for f in files)


def test_plain_dem_reader():
    """tools/export_data.py reads the game's elevation tiles without numpy or Pillow (the package has neither):
    byte for byte what tools/pmtiles_dem.py gives. Reads the real game's dem400.pmtiles (read-only)."""
    if "--quick" in sys.argv:
        return "skipped (--quick)"
    game = real_game()
    dem = game / "resources" / "maps" / "dem400.pmtiles" if game else None
    if dem is None or not dem.is_file():
        return "skipped (no game folder with its elevation file on this machine)"
    import export_data
    try:
        import pmtiles_dem
    except ImportError:
        return "skipped (numpy / Pillow not here to compare against)"
    plain, ref = export_data.PlainDemReader(dem), pmtiles_dem.DemReader(dem)
    coords = [(70, 92), (71, 93), (128, 85), (0, 0), (200, 100)]
    try:
        for c in coords:
            a, b = plain.tile(8, *c), ref.tile(8, *c)
            assert (a is None) == (b is None) and (a is None or a == b.tobytes()), c
    finally:
        plain.close()
    return f"{len(coords)} tiles identical"


def test_package():
    """tools/package_release.py into a scratch folder: the files a player gets and nothing else, the repository's
    part (the native source, not in the ZIP) beside them, no local paths in either, the developer's locations off,
    a launcher that checks the package and takes the Mark of the Web off it, and a target that is only replaced
    when it holds an unchanged earlier package."""
    import importlib.util
    if not (PROJECT / "tools" / "package_release.py").is_file():
        return "skipped (tools/package_release.py is not in this tree: packages are made from the developer's)"
    if importlib.util.find_spec("PIL") is None:
        return "skipped (this Python has no Pillow, which the packager needs for the skins' pictures)"
    import package_release as pr
    try:
        pr.find_runtime()
    except pr.BuildError:
        return "skipped (no portable runtime on this machine)"
    target = ROOT / "package"
    if target.exists():
        shutil.rmtree(target)
    (target / ".git").mkdir(parents=True)  # a repository folder of its own is tolerated and kept
    (target / ".git" / "HEAD").write_text("ref: refs/heads/main\n")
    r = pr.build(target, with_zip=False, log=lambda *a: None)
    names = {p.relative_to(target).as_posix() for p in target.rglob("*") if p.is_file()}
    for n in ("Nimby3D.exe", "Nimby3D.cmd", "VERSION", "LICENSE", "README.md", "THIRD_PARTY_NOTICES.md", pr.MARKER,
              "manager/app.py", "manager/ui/index.html", "manager/ui/guide.js", "manager/ui/assets/author-adaihappyjan.png",
              "manager/nimby3d_ini.py", "manager/shaderpacks.py", "manager/ui/page_packs.js", "manager/ui/page_settings.js",
              "manager/payload/settings_schema.json", "manager/payload/tools/n3d_packinfo.exe",
              "manager/ui/skins/afternoon.webp", "manager/ui/skins/sleepy.webp", "manager/ui/skins/nightshift.webp",
              "manager/payload/nimby3d.addon64", "manager/payload/ReShade64.dll", "manager/payload/nimby3d_textures.bin",
              "manager/payload/nimby3d_shaders.bin", "manager/payload/ambient_vehicles/manifest.json", "tools/install.py",
              "tools/export_data.py", "tools/station_icons.py", "tools/vendor/toolkit_autotrack.py", "tools/vendor/libzstd.dll", "runtime/pythonw.exe", ".git/HEAD"):
        assert n in names, n
    # what a player gets (the ZIP): the tree without the repository's own part
    repo_only = set(r["repo_only"])
    assert repo_only <= names and r["gone"] == []
    player = {n for n in names if n not in repo_only and not n.startswith(".git/")}
    for n in ("Nimby3D.exe", "Nimby3D.cmd", "Nimby3D.pyw", "manager/app.py", "manager/dialogs.py", "tools/install.py", "runtime/pythonw.exe", "README.md", pr.MARKER):
        assert n in player, n
    assert not [n for n in player if n.startswith(("tests/", "src/", "build/", "assets/", "docs/", "third_party/", "release/", ".git"))
                or (not n.startswith("runtime/") and n.endswith((".tif", ".cpp", ".h", ".cs")))]
    assert {n for n in names if n.lower().endswith(".vrm")} == {"manager/payload/nimby3d_avatar.vrm"}
    assert pr.sha256(target / "manager/payload/nimby3d_avatar.vrm") == pr.MASCOT_SHA256
    assert not [n for n in player if n.startswith("tools/") and n not in ("tools/install.py", "tools/export_data.py", "tools/station_icons.py") and not n.startswith("tools/vendor/")]
    assert "landcover" not in " ".join(player)
    assert not [n for n in player if "/" not in n and n not in ("Nimby3D.exe", "Nimby3D.cmd", "Nimby3D.pyw", "VERSION", "LICENSE", "README.md",
                                                             "README.zh-CN.md", "CHANGELOG.md", "THIRD_PARTY_NOTICES.md", pr.MARKER)]
    # the repository's part: the native source and what builds and tests it there, in the tree only
    for n in ("build.py", ".gitignore", "src/addon.cpp", "third_party/reshade/include/reshade.hpp", "third_party/clipper2/LICENSE",
              "tests/test_trains.py", "assets/foliage/leaf_atlas.png", "docs/images/banner.webp"):
        assert n in names and n in repo_only, n
    assert "src/foliage_asset.h" not in names and ".gitattributes" in repo_only
    # no path of this machine anywhere, the source included
    assert not pr.scan_local_paths([target / n for n in names], target)
    assert not [n for n in names if "painterly" in n or "nimby3d-chan" in n or n.startswith("art/")], "only the skins' own pictures"
    assert not [n for n in names if n.startswith("manager/ui/skins/") and not n.endswith((".webp", "skins.json"))]
    assert (target / "VERSION").read_text().strip() == pr.VERSION and pr.VERSION in (target / "README.md").read_text("utf-8")
    notices = (target / "THIRD_PARTY_NOTICES.md").read_text("utf-8")
    for word in ("ReShade", "Clipper2", "Zstandard", "Python", "pywebview", "pythonnet", "ambientCG", "Poly Haven", "WebView2", "Nimby3D-chan", "nimby3d_avatar.vrm",
                 "The trees' branch picture"):
        assert word in notices, word
    # the fallback launcher: Windows line ends (cmd.exe misreads bare LF) and the bundled runtime first
    cmd = (target / "Nimby3D.cmd").read_bytes()
    assert cmd.count(b"\r\n") == cmd.count(b"\n") > 10
    chk = subprocess.run(["cmd", "/c", str(target / "Nimby3D.cmd"), "--check"], capture_output=True, timeout=60,
                         env={k: v for k, v in os.environ.items() if k != "N3D_PYTHONW"})
    assert chk.returncode == 0 and str(target / "runtime" / "pythonw.exe").encode() in chk.stdout, chk.stdout + chk.stderr
    # the package's own runtime, with no developer locations, finds everything in its payload
    env = {k: v for k, v in os.environ.items() if not k.startswith(("N3D_", "PYTHON"))}
    env.update(N3D_GAME_DIR=str(ROOT / "package_game"), N3D_STATE_DIR=str(ROOT / "package_state"))
    (ROOT / "package_game").mkdir(exist_ok=True)
    (ROOT / "package_game" / "NimbyRails.exe").write_bytes(b"MZ")
    out = subprocess.run([str(target / "runtime" / "python.exe"), "-B", "tools/install.py", "status"], capture_output=True, text=True,
                         cwd=str(target), env=env, encoding="utf-8")
    s = json.loads(out.stdout)
    assert not s["dev"] and s["state"] == "not_installed"
    assert all(s["sources"][k]["how"] == "payload" for k in ("addon", "reshade", "shader_cache", "textures", "ambient")), s["sources"]
    assert s["sources"]["avatar"]["how"] == "payload" and s["sources"]["landcover"]["how"] == "none"
    # the launcher: a report instead of a start; the Mark of the Web comes off every file
    for p in (target / "Nimby3D.exe", target / "runtime" / "python313.dll", target / "manager" / "app.py"):
        _motw(p)
    report = ROOT / "launcher_report.json"
    rc = subprocess.run([str(target / "Nimby3D.exe"), "--launcher-report", str(report)], timeout=60).returncode
    rep = json.loads(report.read_text("utf-8"))
    assert rc == 0 and rep["ok"] and rep["unblocked"] >= 3 and not _has_motw(target / "runtime" / "python313.dll"), rep
    # alone (an incomplete package), and run from inside a ZIP the way Explorer does it
    for folder, words in ((ROOT / "lonely", "missing"), (ROOT / "Temp1_Nimby3D-test.zip" / "Nimby3D", "inside the ZIP")):
        folder.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(target / "Nimby3D.exe", folder / "Nimby3D.exe")
        rc = subprocess.run([str(folder / "Nimby3D.exe"), "--launcher-report", str(report)], timeout=60).returncode
        rep = json.loads(report.read_text("utf-8"))
        assert rc == 1 and not rep["ok"] and words in rep["message"] and "解压" in rep["message"], rep
    # a Python that ends before the manager could say anything itself (here: its standard library is gone) is reported
    # by the launcher (exit code 1; its message box stays closed with N3D_NO_SHELL). Not reported: a manager that has
    # said so itself (it ends with 3, see test_startup_failure_is_reported), one that ends well, one that keeps running
    fake = ROOT / "launch"
    if fake.exists():
        shutil.rmtree(fake)
    (fake / "manager" / "payload").mkdir(parents=True)
    (fake / "tools").mkdir()
    (fake / "runtime").mkdir()
    for f in (target / "runtime").iterdir():
        if f.is_file():
            shutil.copyfile(f, fake / "runtime" / f.name)
    shutil.copyfile(target / "Nimby3D.exe", fake / "Nimby3D.exe")
    (fake / "tools" / "install.py").write_text("")
    (fake / "manager" / "payload" / "nimby3d.addon64").write_bytes(b"x")
    quiet = dict(os.environ, N3D_NO_SHELL="1")

    def launch(app_py: str) -> tuple[int, float]:
        (fake / "manager" / "app.py").write_text(app_py)
        t0 = time.time()
        return subprocess.run([str(fake / "Nimby3D.exe")], env=quiet, timeout=60).returncode, time.time() - t0

    for code, want in ((7, 1), (1, 1), (3, 0), (0, 0)):
        rc, took = launch(f"import sys\nsys.exit({code})\n")
        assert rc == want and took < 6, (code, rc, took)
    rc, took = launch("import time\ntime.sleep(11)\n")
    assert rc == 0 and 6 < took < 11, (rc, took)  # (the launcher leaves after watching the start)
    time.sleep(4)  # until that Python has ended: its folder is removed below
    stdlib = next(f for f in (fake / "runtime").iterdir() if f.name.startswith("python3") and f.suffix == ".zip")
    stdlib.unlink()
    rc, took = launch("import sys\nsys.exit(0)\n")
    assert rc == 1 and took < 6, (rc, took)
    shutil.rmtree(fake)
    # replacing: a file of someone else's stops it; a file changed by hand stops it unless --force; what a checkout's
    # own build leaves in build/ and .venv/ is neither a stranger nor removed
    (target / "build").mkdir()
    (target / "build" / "x.o").write_bytes(b"made by the repository's build.py")
    (target / ".venv" / "Scripts").mkdir(parents=True)
    (target / ".venv" / "Scripts" / "python.exe").write_bytes(b"MZ")
    (target / "notes.txt").write_text("mine")
    try:
        pr.build(target, with_zip=False, log=lambda *a: None)
        raise AssertionError("a foreign file was overwritten")
    except pr.BuildError as ex:
        assert "notes.txt" in str(ex)
    (target / "notes.txt").unlink()
    with open(target / "README.md", "a", encoding="utf-8") as f:
        f.write("\nedited\n")
    try:
        pr.build(target, with_zip=False, log=lambda *a: None)
        raise AssertionError("a changed file was overwritten")
    except pr.BuildError as ex:
        assert "README.md" in str(ex)
    r2 = pr.build(target, with_zip=False, force=True, log=lambda *a: None)
    assert (target / ".git" / "HEAD").exists() and "edited" not in (target / "README.md").read_text("utf-8")
    assert (target / "build" / "x.o").read_bytes() == b"made by the repository's build.py" and (target / ".venv" / "Scripts" / "python.exe").exists()
    assert r2["repo_only"] == r["repo_only"] and r2["gone"] == [] and not [n for n in r2["repo_only"] if n.startswith(("build/", ".venv/"))]
    for d in ("lonely", "Temp1_Nimby3D-test.zip"):
        shutil.rmtree(ROOT / d)
    return f"{r['files']} files, {r['bytes'] / 1048576:.1f} MB"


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
        finally:
            RUNNING["value"] = False
    assert ROOT in Path(os.environ.get("N3D_GAME_DIR", "")).parents, "the game folder is still a fake one under build/"
    print(f"{len(tests) - failed - skipped} of {len(tests)} passed" + (f", {skipped} skipped" if skipped else ""))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
