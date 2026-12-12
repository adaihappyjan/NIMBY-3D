"""Tests of the train editor: manager/trainmodel (specs -> GOV2) and manager/trains.py (the page's API).

    python tests/test_trains.py            (plain Python 3.10+, standard library only)

What they cover: spec validation; GOV2 written and read back with the Python port of the add-on's
reader (and the reader's refusals); the GO example reproducing the published GO reference pack byte
for byte; every new-spec kind building at every LOD; export into a fake mod folder and the
add-on-equivalent check; manifest merging, backups and stale files; refusals to write anywhere but
<mod>\\nimby3d; and, in the class Findings, the cases of the code review one by one (source GLBs kept,
nothing written that the add-on would refuse, hostile GLB files, what may be removed, the paths a
mod's spec may name, an unreadable mod, pictures, the mod check against the add-on's reader, both
languages). Everything is written under build\\fix_trains\\tests (made afresh each run).

The four tests that read the GO reference pack as installed are skipped unless
N3D_GO_REFERENCE names its nimby3d folder (or a copy lies in build\\reference\\go\\nimby3d).
"""
from __future__ import annotations

import ast
import base64
import copy
import hashlib
import json
import math
import os
import re
import shutil
import struct
import sys
import threading
import time
import unittest
from pathlib import Path

sys.dont_write_bytecode = True
PROJECT = Path(__file__).resolve().parent.parent
MANAGER = PROJECT / "manager"
sys.path.insert(0, str(MANAGER))

from trainmodel import spec as S  # noqa: E402
from trainmodel import gov, modcheck, preview  # noqa: E402
from trainmodel.export import build_model, generate, gov_bytes, file_stem, plain_name  # noqa: E402
import trains as T  # noqa: E402
from trains import TrainsApi, TrainsError, ADDON_SCANS_LOCAL_MODS  # noqa: E402

EXAMPLE = MANAGER / "examples" / "go_train"
FIX = PROJECT / "build" / "fix_trains" / "tests"
# the GO reference pack as deployed (read only; the tests that compare with it are skipped without it)
DEPLOYED = Path(os.environ.get("N3D_GO_REFERENCE", PROJECT / "build/reference/go/nimby3d"))
GO_UNITS = ("mp40_bl", "bilevel1", "bicab1")


def go_spec(unit):
    return json.loads((EXAMPLE / f"{unit}.train.json").read_text("utf-8"))


class FakeCtx:
    def __init__(self, root: Path):
        self.root = root
        self.state_dir = root / "state"
        self.lines = []

    def game_dir(self):
        return self.root / "game"

    def log(self, line):
        self.lines.append(str(line))

    def workshop_dirs(self):
        return [self.root / "workshop"]

    def local_mods_dir(self):
        return self.root / "local"


MOD_TXT = """[ModMeta]
schema=2
name=Test mod
author=Tests
version=1.0.0

[TrainUnit]
schema=2
id={a}
length={la}
width=3

[TrainUnit]
schema=2
id={b}
length={lb}
width=3
"""


def make_mod(folder: Path, a="bilevel1", b="bicab1", la=25.91, lb=25.91) -> Path:
    folder.mkdir(parents=True, exist_ok=True)
    (folder / "mod.txt").write_text(MOD_TXT.format(a=a, b=b, la=la, lb=lb), "utf-8")
    return folder


def tree(folder: Path) -> dict:
    return {str(p.relative_to(folder)): hashlib.sha256(p.read_bytes()).hexdigest() for p in sorted(folder.rglob("*")) if p.is_file()}


class Base(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.dir = FIX / cls.__name__
        if cls.dir.exists():
            shutil.rmtree(cls.dir)
        cls.dir.mkdir(parents=True)
        cls.ctx = FakeCtx(cls.dir)
        cls.api = TrainsApi(cls.ctx)


# ---------------------------------------------------------------- specs

class SpecValidation(Base):
    def test_go_specs_are_valid(self):
        for u in GO_UNITS:
            pr = S.validate(go_spec(u))
            self.assertEqual(pr["errors"], [], u)
            self.assertEqual(pr["warnings"], [], u)

    def test_every_new_kind_is_valid_and_builds_three_lods(self):
        for kind, style in (("emu", None), ("coach", None), ("cab_car", None), ("locomotive", "hood"), ("locomotive", "carbody")):
            with self.subTest(kind=kind, style=style):
                sp = S.new_spec(kind, style)
                pr = S.validate(sp)
                self.assertEqual(pr["errors"], [])
                out = generate(S.checked(sp))
                tris = [st["triangles"] for st in out["stats"]]
                self.assertTrue(tris[0] > tris[1] > tris[2] > 0, tris)
                self.assertLess(tris[0], 20000)
                for name, data in out["files"].items():
                    if name.endswith(".gov"):
                        gov.decode(data)  # the add-on's rules hold

    def errors_of(self, sp):
        return {e["path"]: e for e in S.validate(sp)["errors"]}

    def test_clear_errors(self):
        sp = go_spec("bilevel1")
        bad = copy.deepcopy(sp)
        bad["unit_id"] = " bilevel1"
        bad["length"] = "long"
        bad["body"]["profile"][-1]["w"] = 0.5
        bad["windows"][0]["y1"] = 3.0
        bad["doors"]["travel"] = 3
        bad["materials"]["primary"]["color"] = [2, 0, 0]
        bad["kind"] = "tram"
        errs = self.errors_of(bad)
        for path in ("unit_id", "length", "materials.primary.color", "kind"):
            self.assertIn(path, errs, f"no error at {path}: {list(errs)}")
            self.assertTrue(errs[path]["en"] and errs[path]["zh"])
        bad1 = copy.deepcopy(sp)
        bad1["doors"]["travel"] = 3   # GOV2 allows at most 2 m
        self.assertIn("doors.travel", self.errors_of(bad1))
        bad2 = copy.deepcopy(sp)
        bad2["body"]["profile"][-1]["w"] = 0.5
        self.assertIn("body.profile[7].w", self.errors_of(bad2))
        bad3 = copy.deepcopy(sp)
        bad3["windows"][0]["y1"] = 3.0
        self.assertIn("windows[0]", self.errors_of(bad3))
        bad4 = copy.deepcopy(sp)
        bad4["body"]["profile"][2]["paint"] = "no_such_material"
        self.assertIn("body.profile[2].paint", self.errors_of(bad4))
        bad5 = copy.deepcopy(sp)
        bad5["doors"]["centers"] = [-6.1, -5.8]
        self.assertIn("doors.centers", self.errors_of(bad5))

    def test_details_and_hood_checks(self):
        sp = go_spec("mp40_bl")
        bad = copy.deepcopy(sp)
        bad["details"].append({"type": "box", "center": [0, 1], "size": [1, 1, 1], "paint": "steel"})
        bad["details"].append({"type": "teapot"})
        bad["details"].append({"type": "side", "items": [{"type": "side", "items": []}]})
        bad["hood"]["sections"][2][0] = -9.0
        bad["hood"]["ring_paint"] = bad["hood"]["ring_paint"][:9]
        errs = self.errors_of(bad)
        n = len(sp["details"])
        for path in (f"details[{n}].center", f"details[{n + 1}].type", f"details[{n + 2}].items[0]", "hood.sections", "hood.ring_paint"):
            self.assertIn(path, errs, list(errs))

    def test_not_a_spec(self):
        self.assertTrue(S.validate([1, 2])["errors"])
        self.assertTrue(S.validate({"format": "something else", "unit_id": "x"})["errors"])
        self.assertTrue(S.validate({"unit_id": "x", "materials": [], "body": {}})["errors"])
        with self.assertRaises(S.SpecError):
            S.checked({"unit_id": "x"})

    def test_fit_and_arrange(self):
        sp = S.new_spec("emu")
        big = S.fit(sp, length=30, width=3.1, height=4.0)
        self.assertEqual((big["length"], big["width"], big["height"]), (30, 3.1, 4.0))
        self.assertEqual(S.validate(big)["errors"], [])
        self.assertGreater(max(big["doors"]["centers"]), max(sp["doors"]["centers"]))
        hood = S.fit(go_spec("mp40_bl"), length=18.0)
        self.assertEqual(S.validate(hood)["errors"], [])
        self.assertLess(hood["hood"]["sections"][-1][0], 9.0)
        generate(S.checked(hood))
        sp2 = S.arrange(S.new_spec("coach"), 3, 1.0, .4)
        self.assertEqual(len(sp2["doors"]["centers"]), 3)
        self.assertEqual(S.validate(sp2)["errors"], [])
        with self.assertRaises(ValueError):
            S.arrange(go_spec("mp40_bl"), 2)


# ---------------------------------------------------------------- GOV2

class Gov2(unittest.TestCase):
    def test_round_trip(self):
        for unit in GO_UNITS:
            for lod in range(3):
                with self.subTest(unit=unit, lod=lod):
                    c = build_model(S.normalized(go_spec(unit)), lod)
                    data = gov_bytes(c)
                    m = gov.decode(data)
                    self.assertEqual(m["version"], 2)
                    self.assertEqual(len(m["materials"]), len(c.materials))
                    self.assertEqual([p["name"] for p in m["parts"]], [p["name"] for p in c.m.parts])
                    st = gov.bake_stats(m)
                    self.assertEqual(st["triangles"], c.m.stats()["triangles"])
                    self.assertEqual(st["vertices"], c.m.stats()["vertices"])
                    # glass is blended except at LOD2
                    glass = m["materials"][2]
                    self.assertEqual(glass["blend"], lod < 2)
                    # door leaves carry their binding; the coaches have 8 of them
                    doors = [p for p in m["parts"] if p["role"] == "door_leaf"]
                    self.assertEqual(len(doors), 0 if unit == "mp40_bl" else 8)
                    for p in doors:
                        self.assertIn(p["door_side"], (1, 2))
                        self.assertAlmostEqual(sum(v * v for v in p["slide"]), 1, places=5)
                    # the whole model sits within the vehicle's length and on the rails
                    ext = st["extent"]
                    self.assertLessEqual(ext["x"][1] - ext["x"][0], c.m.length + 1e-3)
                    self.assertGreaterEqual(ext["y"][0], -1e-3)

    def corrupt(self, data, at, value: bytes):
        b = bytearray(data)
        b[at:at + len(value)] = value
        return bytes(b)

    def test_reader_refusals(self):
        data = gov_bytes(build_model(S.normalized(go_spec("mp40_bl")), 2))
        cases = {
            "not GOV1 or GOV2": b"GOV3" + data[4:],
            "truncated": data[:10],
            # (cut inside the vertex data: the add-on's reader says this, as here)
            "buffer sizes out of range": data[:-7],
            "bytes left over at the end": data + b"\0\0\0\0",
            "material or part count out of range": self.corrupt(data, 4, struct.pack("<I", 0)),
        }
        for why, bad in cases.items():
            with self.subTest(why=why):
                with self.assertRaises(gov.GovError) as cm:
                    gov.decode(bad)
                self.assertIn(why, str(cm.exception))
        # a normal of the wrong length: the first vertex of the first primitive
        m = gov.decode(data)
        # find the first primitive's first normal by searching for its vertex block
        p0 = next(p for p in m["parts"] if p["prims"])
        v = p0["prims"][0]["verts"]
        needle = struct.pack("<8f", *v[:8])
        at = data.index(needle)
        bad = self.corrupt(data, at + 12, struct.pack("<f", 2.0))
        with self.assertRaises(gov.GovError) as cm:
            gov.decode(bad)
        self.assertIn("normal", str(cm.exception))

    def test_encoder_matches_go_reference_layout(self):
        # material and part headers are where the README of the GO pack says
        data = gov_bytes(build_model(S.normalized(go_spec("bilevel1")), 0))
        magic, nm, np_ = struct.unpack_from("<4sII", data, 0)
        self.assertEqual((magic, nm, np_), (b"GOV2", 16, 21))
        n = struct.unpack_from("<I", data, 12)[0]
        self.assertEqual(data[16:16 + n], b"go_green")


# ---------------------------------------------------------------- the GO example

class GoRegression(unittest.TestCase):
    def test_reproduces_the_published_hashes(self):
        expected = json.loads((EXAMPLE / "example.json").read_text("utf-8"))["expected"]
        for unit in GO_UNITS:
            out = generate(S.checked(go_spec(unit)))
            for v, e in zip(out["entry"]["variants"], expected[unit]):
                with self.subTest(unit=unit, lod=v["lod"]):
                    self.assertEqual(v["native_sha256"], e["native_sha256"])
                    self.assertEqual(v["rig_sha256"], e["rig_sha256"])
                    self.assertEqual(v["triangles"], e["triangles"])

    def test_known_reference_hashes(self):
        # the published GO reference pack 0.2.0 (its manifest.json), LOD0 GOV2 of each unit
        known = {"mp40_bl": "7b09e6eefb9568f13330311353075e892b5c636ec3ffe85b0d8ed06bff1b51c4",
                 "bilevel1": "352cec692414cd860f034b6ce610e3e0264e979ba97edbcf7f6f3cbc582bf832",
                 "bicab1": "562c79e2d26371cf3f288d76d77738b2594146b2d4cf63a6a32ac0d596f8d756"}
        for unit, sha in known.items():
            c = build_model(S.normalized(go_spec(unit)), 0)
            self.assertEqual(hashlib.sha256(gov_bytes(c)).hexdigest(), sha, unit)

    @unittest.skipUnless((DEPLOYED / "manifest.json").is_file(), "the GO Workshop item is not installed here")
    def test_identical_to_the_deployed_files_including_glb(self):
        for unit in GO_UNITS:
            out = generate(S.checked(go_spec(unit)), glb=True)
            for name, data in out["files"].items():
                with self.subTest(file=name):
                    self.assertEqual(hashlib.sha256(data).hexdigest(), hashlib.sha256((DEPLOYED / name).read_bytes()).hexdigest())

    def test_mod_example_manifest_matches(self):
        man = json.loads((EXAMPLE / "mod_example" / "nimby3d" / "manifest.json").read_text("utf-8"))
        self.assertEqual((man["schema"], man["native_format"], man["source_workshop_id"]), (2, "GOV2", "2388066983"))
        units = modcheck.parse_mod_txt((EXAMPLE / "mod_example" / "mod.txt").read_text("utf-8"))["units"]
        self.assertEqual([u["id"] for u in units], list(GO_UNITS))
        expected = json.loads((EXAMPLE / "example.json").read_text("utf-8"))["expected"]
        for m in man["models"]:
            self.assertEqual([v["native_sha256"] for v in m["variants"]], [e["native_sha256"] for e in expected[m["unit_id"]]])


# ---------------------------------------------------------------- export and the mod check

class Export(Base):
    def test_export_validate_merge_backup(self):
        mod = make_mod(self.dir / "local" / "my_mod")
        (mod / "textures").mkdir()
        (mod / "textures" / "a.png").write_bytes(b"\x89PNG not really")
        outside = tree(mod)
        res = self.api.export([go_spec("bilevel1")], str(mod))
        self.assertEqual(res["source_workshop_id"], "my_mod")
        self.assertIsNone(res["backup"])
        names = {f["name"] for f in res["written"]}
        self.assertTrue({"bilevel1_lod0.gov", "bilevel1_lod1.gov", "bilevel1_lod2.gov", "manifest.json", "bilevel1.train.json"} <= names)
        # nothing outside nimby3d changed
        after = {k: v for k, v in tree(mod).items() if not k.startswith("nimby3d")}
        self.assertEqual(after, outside)
        chk = res["check"]
        self.assertTrue(chk["valid"])
        self.assertEqual(chk["loads"], ADDON_SCANS_LOCAL_MODS)  # a local mod: loaded when the add-on reads local mods (it does now)
        self.assertEqual(chk["log_lines"], ["my_mod/bilevel1: 3 levels, 12518 / 7038 / 1888 triangles"])
        # a foreign model and foreign keys in the manifest survive a merge
        man_path = mod / "nimby3d" / "manifest.json"
        man = json.loads(man_path.read_text("utf-8"))
        man["livery"] = "kept"
        man["models"].append({"unit_id": "someone_else", "length_m": 10, "width_m": 3, "variants": []})
        man_path.write_text(json.dumps(man), "utf-8")
        (mod / "nimby3d" / "notes.txt").write_text("not ours", "utf-8")
        res2 = self.api.export([go_spec("bicab1"), go_spec("bilevel1")], str(mod), glb=True)
        man2 = json.loads(man_path.read_text("utf-8"))
        self.assertEqual(man2["livery"], "kept")
        self.assertEqual([m["unit_id"] for m in man2["models"]], ["bilevel1", "someone_else", "bicab1"])
        self.assertTrue((mod / "nimby3d" / "notes.txt").is_file())
        self.assertTrue(res2["backup"])
        backup = Path(res2["backup"])
        self.assertTrue(backup.is_dir() and backup.is_relative_to(self.ctx.state_dir))
        rec = json.loads((backup / "backup.json").read_text("utf-8"))
        self.assertIn("manifest.json", rec["files"])
        self.assertIn("bilevel1_lod0.gov", rec["files"])
        self.assertTrue((mod / "nimby3d" / "bicab1_lod0.glb").is_file())
        # replacing bicab1 without GLB removes its now unnamed GLB files (backed up first)
        res3 = self.api.export([go_spec("bicab1")], str(mod), glb=False)
        self.assertEqual(sorted(res3["removed"]), ["bicab1_lod0.glb", "bicab1_lod1.glb", "bicab1_lod2.glb"])
        self.assertFalse((mod / "nimby3d" / "bicab1_lod0.glb").exists())
        self.assertTrue((Path(res3["backup"]) / "nimby3d" / "bicab1_lod0.glb").is_file())
        self.assertTrue((mod / "nimby3d" / "bilevel1_lod0.glb").is_file())  # another unit's: untouched
        v = self.api.validate_mod(str(mod))
        self.assertEqual(v["log_lines"], ["my_mod/bilevel1: 3 levels, 12518 / 7038 / 1888 triangles",
                                          "my_mod/someone_else: not used ()",
                                          "my_mod/bicab1: 3 levels, 13050 / 7370 / 2052 triangles"])
        self.assertTrue(any("someone_else" in w["en"] for w in v["warnings"]))  # not in mod.txt
        # leftover temporary files: none
        self.assertFalse([p.name for p in (mod / "nimby3d").iterdir() if p.name.endswith(".tmp")])

    def test_workshop_item_is_protected_and_checked_like_the_addon(self):
        mod = make_mod(self.dir / "workshop" / "2388066983", "mp40_bl", "bilevel1", 20.73, 25.91)
        with self.assertRaises(TrainsError) as cm:
            self.api.export(go_spec("mp40_bl"), str(mod))
        self.assertIn("Workshop", str(cm.exception))
        self.assertFalse((mod / "nimby3d").exists())
        res = self.api.export([go_spec("mp40_bl"), go_spec("bilevel1")], str(mod), allow_protected=True)
        self.assertEqual(res["source_workshop_id"], "2388066983")
        self.assertTrue(res["check"]["loads"])
        self.assertEqual(res["check"]["log_lines"], ["2388066983/mp40_bl: 3 levels, 5564 / 2668 / 668 triangles",
                                                     "2388066983/bilevel1: 3 levels, 12518 / 7038 / 1888 triangles"])
        # the files are the GO reference pack's
        expected = json.loads((EXAMPLE / "example.json").read_text("utf-8"))["expected"]
        for lod in range(3):
            got = hashlib.sha256((mod / "nimby3d" / f"mp40_bl_lod{lod}.gov").read_bytes()).hexdigest()
            self.assertEqual(got, expected["mp40_bl"][lod]["native_sha256"])
        # the add-on's refusals, one by one
        nd = mod / "nimby3d"
        man = json.loads((nd / "manifest.json").read_text("utf-8"))

        def check_with(doc, raw=None):
            (nd / "manifest.json").write_bytes(raw if raw is not None else json.dumps(doc).encode("utf-8"))
            return modcheck.check_manifest(mod, "2388066983")
        r = check_with(dict(man, source_workshop_id="123"))
        self.assertFalse(r["used"])
        self.assertIn("the manifest is for 123, not this; not used", r["notes"][0])
        r = check_with(dict(man, schema="2"))
        self.assertIn("another schema or format", r["notes"][0])
        r = check_with(None, b"\xef\xbb\xbf" + json.dumps(man).encode("utf-8"))
        self.assertIn("not JSON", r["notes"][0])
        broken = copy.deepcopy(man)
        broken["models"][0]["variants"][1]["native_sha256"] = "0" * 64
        r = check_with(broken)
        self.assertIn("mp40_bl_lod1.gov is not the file the manifest names (its hash differs)", r["notes"][0])
        broken = copy.deepcopy(man)
        broken["models"][0]["variants"][0]["native_mesh"] = "..\\mod.txt"
        r = check_with(broken)
        self.assertIn("a variant without a level, a plain file name or a hash", r["notes"][0])
        broken = copy.deepcopy(man)
        del broken["models"][0]["variants"][0]
        r = check_with(broken)
        self.assertIn("a level of detail is missing", r["notes"][0])
        check_with(man)
        self.assertTrue(modcheck.check_manifest(mod, "2388066983")["used"])

    def test_refuses_to_write_outside_nimby3d(self):
        # no mod.txt: not a mod
        plain = self.dir / "local" / "not_a_mod"
        plain.mkdir(parents=True)
        with self.assertRaises(TrainsError):
            self.api.export(go_spec("bilevel1"), str(plain))
        self.assertEqual(list(plain.iterdir()), [])
        # a folder that does not exist
        with self.assertRaises(TrainsError):
            self.api.export(go_spec("bilevel1"), str(self.dir / "nowhere"))
        # nimby3d a file, not a folder
        mod = make_mod(self.dir / "local" / "file_mod")
        (mod / "nimby3d").write_text("x", "utf-8")
        with self.assertRaises(TrainsError):
            self.api.export(go_spec("bilevel1"), str(mod))
        # nimby3d a junction to somewhere else
        mod2 = make_mod(self.dir / "local" / "junction_mod")
        elsewhere = self.dir / "elsewhere"
        elsewhere.mkdir()
        try:
            import _winapi
            _winapi.CreateJunction(str(elsewhere), str(mod2 / "nimby3d"))
        except (ImportError, OSError, AttributeError):
            self.skipTest("cannot make a junction here")
        with self.assertRaises(TrainsError):
            self.api.export(go_spec("bilevel1"), str(mod2))
        self.assertEqual(list(elsewhere.iterdir()), [])
        os.rmdir(mod2 / "nimby3d")

    def test_hostile_unit_ids_stay_inside(self):
        mod = make_mod(self.dir / "local" / "names_mod", "..\\..\\evil", "CON", 25.91, 25.91)
        sp = go_spec("bilevel1")
        sp["unit_id"] = "..\\..\\evil"
        sp2 = go_spec("bicab1")
        sp2["unit_id"] = "CON"
        res = self.api.export([sp, sp2], str(mod))
        for f in res["written"]:
            self.assertTrue(plain_name(f["name"]), f["name"])
            self.assertTrue((mod / "nimby3d" / f["name"]).is_file())
        self.assertFalse((self.dir / "evil_lod0.gov").exists())
        self.assertTrue(res["check"]["valid"], res["check"])
        for bad in ("CON.gov", "nul", "a/b", "..", ".hidden", "x.", "x ", "COM1.txt", "LPT¹.gov", ""):
            self.assertFalse(plain_name(bad), bad)
        self.assertTrue(plain_name(file_stem("..\\..\\evil") + "_lod0.gov"))

    def test_bad_specs_are_refused_before_writing(self):
        mod = make_mod(self.dir / "local" / "bad_spec_mod")
        bad = go_spec("bilevel1")
        bad["doors"]["travel"] = 5
        with self.assertRaises(TrainsError) as cm:
            self.api.export(bad, str(mod))
        self.assertIn("doors.travel", str(cm.exception))
        with self.assertRaises(TrainsError):
            self.api.export([go_spec("bilevel1"), go_spec("bilevel1")], str(mod))
        self.assertFalse((mod / "nimby3d").exists())

    def test_wrong_source_id_is_written_but_reported(self):
        mod = make_mod(self.dir / "local" / "src_mod")
        res = self.api.export(go_spec("bilevel1"), str(mod), source_workshop_id="99999")
        self.assertTrue(any("source_workshop_id" in w["en"] and "source_workshop_id" in w["zh"] for w in res["warnings"]))
        self.assertFalse(res["check"]["valid"])


# ---------------------------------------------------------------- the rest of the page's API

class PageApi(Base):
    def test_examples_and_new_specs(self):
        ex = self.api.examples()
        self.assertIn("go_train", [e["name"] for e in ex["examples"]])
        self.assertEqual(ex["addon_scans_local_mods"], ADDON_SCANS_LOCAL_MODS)
        go = self.api.load_example("go_train")
        self.assertEqual([s["unit_id"] for s in go["specs"]], list(GO_UNITS))
        self.assertIn("[TrainUnit]", go["mod_txt"])
        with self.assertRaises(TrainsError):
            self.api.load_example("../go_train")
        with self.assertRaises(TrainsError):
            self.api.new_spec("tram")
        self.assertTrue(self.api.validate(self.api.new_spec("coach"))["valid"])

    def test_preview_payload(self):
        p = self.api.preview(go_spec("bicab1"), 0)
        mesh = p["mesh"]
        self.assertEqual([s["triangles"] for s in p["stats"]], [13050, 7370, 2052])
        n = mesh["count"]
        self.assertEqual(len(base64.b64decode(mesh["positions"])), n * 6)
        self.assertEqual(len(base64.b64decode(mesh["normals"])), n * 3)
        self.assertEqual(len(base64.b64decode(mesh["material"])), n)
        idx = base64.b64decode(mesh["indices"])
        self.assertEqual(len(idx), mesh["triangles"] * 3 * (2 if mesh["index_type"] == "u16" else 4))
        self.assertEqual(len(mesh["doors"]), 8)
        self.assertLess(mesh["opaque"], mesh["triangles"] * 3)  # glass after the opaque triangles
        groups = set(base64.b64decode(mesh["group"]))
        self.assertEqual(groups, {0, 1, 2, 3, 4})
        self.assertLess(len(json.dumps(p)), 1_500_000)
        with self.assertRaises(TrainsError):
            bad = go_spec("bicab1")
            bad["length"] = -1
            self.api.preview(bad, 0)

    def test_save_load_spec(self):
        sp = self.api.new_spec("emu")
        r = self.api.save_spec(sp, str(self.dir / "my_emu"))
        self.assertTrue(r["path"].endswith("my_emu.train.json"))
        back = self.api.load_spec(r["path"])
        self.assertEqual(back["spec"], sp)
        self.assertTrue(back["valid"])
        (self.dir / "x.json").write_text("[1, 2]", "utf-8")
        with self.assertRaises(TrainsError):
            self.api.load_spec(str(self.dir / "x.json"))
        with self.assertRaises(TrainsError):
            self.api.save_spec(sp, str(self.dir / "no_such_folder" / "a.train.json"))

    def test_list_mods(self):
        make_mod(self.dir / "local" / "listed")
        ws = make_mod(self.dir / "workshop" / "12345", "u1", "u2", 20, 21)
        (self.dir / "local" / "script_only").mkdir(parents=True)
        (self.dir / "local" / "script_only" / "mod.txt").write_text("[ModMeta]\nname=Script\n[Script]\nid=s\n", "utf-8")
        game = self.dir / "game" / "resources" / "trains"
        game.mkdir(parents=True)
        (game / "mod.txt").write_text("[TrainUnit]\nid=builtin_emu\nlength=20\nwidth=3\n", "utf-8")
        mods = {m["folder"]: m for m in self.api.list_mods()["mods"]}
        loc = mods[str(self.dir / "local" / "listed")]
        self.assertEqual((loc["source"], loc["id"], loc["scanned_by_addon"], loc["protected"]), ("local", "listed", ADDON_SCANS_LOCAL_MODS, False))
        w = mods[str(ws)]
        self.assertEqual((w["source"], w["id"], w["expected_source"], w["protected"]), ("workshop", "12345", "12345", True))
        self.assertEqual([u["id"] for u in w["units"]], ["u1", "u2"])
        g = mods[str(game)]
        self.assertEqual((g["source"], g["expected_source"]), ("game", "builtin"))
        self.assertNotIn(str(self.dir / "local" / "script_only"), mods)

    def test_mod_txt_like_the_addon(self):
        t = "\ufeff[ModMeta]\nname=X\n; comment\n[TrainUnit]\n id = a1 \nlength= 25.91\nwidth=3\n[TrainUnit]\nid=no_length\n[TrainUnit]\nid=b2\nlength=12abc\n"
        units = modcheck.parse_mod_txt(t)["units"]
        self.assertEqual([(u["id"], u["length"]) for u in units], [("a1", 25.91), ("b2", 12.0)])


# ---------------------------------------------------------------- your own model: GLB -> GOV2

def make_glb(nodes, meshes_tris, materials, roots=None):
    """A small GLB: meshes_tris is a list of meshes, each a list of (material, positions [(x,y,z)...],
    triangles [(a,b,c)...]); normals are each triangle's (vertices are not shared)."""
    blob = bytearray()
    views, accessors, meshes = [], [], []

    def add(data: bytes, target):
        while len(blob) % 4:
            blob.append(0)
        views.append({"buffer": 0, "byteOffset": len(blob), "byteLength": len(data), "target": target})
        blob.extend(data)
        return len(views) - 1
    for prims in meshes_tris:
        out = []
        for mat, pos, tris in prims:
            P, N, I = [], [], []
            for a, b, c in tris:
                pa, pb, pc = pos[a], pos[b], pos[c]
                e1 = [pb[k] - pa[k] for k in range(3)]
                e2 = [pc[k] - pa[k] for k in range(3)]
                n = [e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0]]
                ln = sum(v * v for v in n) ** .5
                n = [v / ln for v in n]
                for p in (pa, pb, pc):
                    I.append(len(P))
                    P.append(p)
                    N.append(n)
            pv = add(struct.pack(f"<{3 * len(P)}f", *[v for p in P for v in p]), 34962)
            accessors.append({"bufferView": pv, "componentType": 5126, "count": len(P), "type": "VEC3",
                              "min": [min(p[k] for p in P) for k in range(3)], "max": [max(p[k] for p in P) for k in range(3)]})
            pa_ = len(accessors) - 1
            nv = add(struct.pack(f"<{3 * len(N)}f", *[v for n in N for v in n]), 34962)
            accessors.append({"bufferView": nv, "componentType": 5126, "count": len(N), "type": "VEC3"})
            na_ = len(accessors) - 1
            iv = add(struct.pack(f"<{len(I)}H", *I), 34963)
            accessors.append({"bufferView": iv, "componentType": 5123, "count": len(I), "type": "SCALAR"})
            out.append({"attributes": {"POSITION": pa_, "NORMAL": na_}, "indices": len(accessors) - 1, "material": mat})
        meshes.append({"primitives": out})
    doc = {"asset": {"version": "2.0"}, "scene": 0, "scenes": [{"nodes": roots if roots is not None else list(range(len(nodes)))}],
           "nodes": nodes, "meshes": meshes, "materials": materials, "accessors": accessors, "bufferViews": views,
           "buffers": [{"byteLength": len(blob)}]}
    js = json.dumps(doc).encode()
    js += b" " * ((-len(js)) % 4)
    blob += b"\0" * ((-len(blob)) % 4)
    return (struct.pack("<III", 0x46546C67, 2, 28 + len(js) + len(blob)) + struct.pack("<II", len(js), 0x4E4F534A) + js
            + struct.pack("<II", len(blob), 0x004E4942) + bytes(blob))


def box(mat, x0, x1, y0, y1, z0, z1):
    p = [(x, y, z) for x in (x0, x1) for y in (y0, y1) for z in (z0, z1)]
    # vertex k = (x?, y?, z?) bits: x 4, y 2, z 1; faces wound to face outwards
    t = [(0, 1, 3), (0, 3, 2), (4, 6, 7), (4, 7, 5), (0, 4, 5), (0, 5, 1), (2, 3, 7), (2, 7, 6), (0, 2, 6), (0, 6, 4), (1, 5, 7), (1, 7, 3)]
    return (mat, p, t)


class GlbImport(Base):
    def import_spec(self, lods, length=25.0, width=3.0, **extra):
        from trainmodel import glbimport
        sp = {"unit_id": "imported", "kind": "coach", "length": length, "width": width, "height": 4.2, "body": {"style": "import"},
              "import": {"lods": lods, **extra}, "materials": glbimport.materials_of(lods[0])}
        self.assertEqual(S.validate(sp)["errors"], [])
        return sp

    @unittest.skipUnless((DEPLOYED / "manifest.json").is_file(), "the GO Workshop item is not installed here")
    def test_the_go_packs_own_glbs_import_byte_for_byte(self):
        from trainmodel.export import rig_bytes
        for unit, length, width in (("mp40_bl", 20.73, 3.2), ("bilevel1", 25.91, 3.0), ("bicab1", 25.91, 3.0)):
            sp = self.import_spec([str(DEPLOYED / f"{unit}_lod{lod}.glb") for lod in range(3)], length, width)
            sp["unit_id"] = unit
            for lod in range(3):
                with self.subTest(unit=unit, lod=lod):
                    c = build_model(S.normalized(sp), lod)
                    self.assertEqual(gov_bytes(c), (DEPLOYED / f"{unit}_lod{lod}.gov").read_bytes())
                    self.assertEqual(rig_bytes(c), (DEPLOYED / f"{unit}_lod{lod}.rig.json").read_bytes())

    def test_generated_models_round_trip_through_glb(self):
        from trainmodel.export import glb_bytes, rig_bytes
        for kind, style in (("emu", None), ("locomotive", "hood"), ("cab_car", None)):
            sp = S.checked(S.new_spec(kind, style))
            for lod in range(3):
                with self.subTest(kind=kind, style=style, lod=lod):
                    c = build_model(sp, lod)
                    f = self.dir / f"{kind}_{style}_{lod}.glb"
                    f.write_bytes(glb_bytes(c))
                    lods = [str(f), None, None] if lod == 0 else [str(self.dir / f"{kind}_{style}_0.glb"), None, None]
                    lods[lod] = str(f)
                    isp = self.import_spec(lods, sp["length"], sp["width"])
                    isp["unit_id"] = sp["unit_id"]
                    ic = build_model(S.normalized(isp), lod)
                    self.assertEqual(gov_bytes(ic), gov_bytes(c))
                    self.assertEqual(rig_bytes(ic), rig_bytes(c))

    def blender_like(self, name="blender.glb", turn=False, scale=1.0, shift=0.0):
        s, sh = scale, shift
        mats = [{"name": "Body Paint", "pbrMetallicRoughness": {"baseColorFactor": [0.8, 0.1, 0.1, 1], "metallicFactor": 0.2, "roughnessFactor": 0.5}},
                {"name": "Window Glass", "pbrMetallicRoughness": {"baseColorFactor": [0.1, 0.2, 0.3, 0.3]}, "alphaMode": "BLEND"},
                {"name": "Seats", "pbrMetallicRoughness": {"baseColorFactor": [0.1, 0.1, 0.5, 1], "baseColorTexture": {"index": 0}}}]
        d = -1 if turn else 1
        meshes = [
            [box(0, (-12.5 + sh) * s, (12.5 + sh) * s, 1.0 * s, 4.0 * s, -1.5 * s, 1.5 * s), box(1, (-3 + sh) * s, (3 + sh) * s, 2.0 * s, 2.8 * s, 1.5 * s, 1.52 * s)],   # 0 body + glass
            [box(0, -0.3 * s, 0.3 * s, 0, 1.9 * s, -0.02 * s, 0.02 * s)],                       # 1 a door leaf (origin at its bottom middle)
            [box(0, -1.4 * s, 1.4 * s, -0.2 * s, 0.2 * s, -1.2 * s, 1.2 * s)],                  # 2 bogie frame
            [box(0, -0.1 * s, 0.1 * s, -0.43 * s, 0.43 * s, -0.8 * s, 0.8 * s)],                # 3 a wheelset, 0.86 m tall
            [box(2, -10 * s, 10 * s, 1.1 * s, 1.6 * s, -1.2 * s, 1.2 * s)],                     # 4 seats
            [box(0, -0.02 * s, 0.02 * s, 0, 0.05 * s, -0.02 * s, 0.02 * s)],                    # 5 a tiny detail
        ]
        z = 1.49 * s
        nodes = [
            {"name": "Body", "mesh": 0},
            {"name": "door_left_1.001", "mesh": 1, "translation": [(-6.3 + sh) * s * d, 1.1 * s, -z * d]},
            {"name": "door_left_2", "mesh": 1, "translation": [(-5.7 + sh) * s * d, 1.1 * s, -z * d]},
            {"name": "door_right_1_fwd", "mesh": 1, "translation": [(6.3 + sh) * s * d, 1.1 * s, z * d], "extras": {"travel_m": 0.55}},
            {"name": "bogie_front", "mesh": 2, "translation": [(8.6 + sh) * s * d, 0.43 * s, 0], "children": [7, 8]},
            {"name": "interior_seats", "mesh": 4, "translation": [sh * s * d, 0, 0]},
            {"name": "detail_horn", "mesh": 5, "translation": [(12 + sh) * s * d, 4.0 * s, 0]},
            {"name": "wheelset_1", "mesh": 3, "translation": [-1.2 * s * d, 0, 0]},
            # a wheelset turned 90 degrees about Y in Blender's way: the importer bakes it in
            {"name": "wheelset_2", "mesh": 3, "translation": [1.2 * s * d, 0, 0], "rotation": [0, 0.7071067811865476, 0, 0.7071067811865476]},
            {"name": "Camera"},
        ]
        roots = [0, 1, 2, 3, 4, 5, 6, 9]
        data = make_glb(nodes, meshes, mats, roots)
        f = self.dir / name
        f.write_bytes(data)
        return f

    def test_blender_naming_roles_bindings_and_lods(self):
        from trainmodel import glbimport
        f = self.blender_like()
        sp = self.import_spec([str(f), None, None])
        c0 = build_model(S.normalized(sp), 0)
        parts = {p["name"]: p for p in c0.m.parts}
        self.assertEqual(c0.m.parts[0]["extras"]["role"], "vehicle_root")
        self.assertNotIn("Camera", parts)  # nothing to draw: left out
        self.assertEqual(parts["Body"]["extras"]["role"], "static")
        dl1, dl2, dr1 = parts["door_left_1.001"]["extras"], parts["door_left_2"]["extras"], parts["door_right_1_fwd"]["extras"]
        self.assertEqual((dl1["role"], dl1["side"], dl1["slide_axis"]), ("door_leaf", "left", [-1, 0, 0]))   # away from its neighbour
        self.assertEqual((dl2["side"], dl2["slide_axis"]), ("left", [1, 0, 0]))
        self.assertEqual((dr1["side"], dr1["slide_axis"], dr1["travel_m"]), ("right", [1, 0, 0], 0.55))       # _fwd, and the custom property
        self.assertAlmostEqual(dl1["travel_m"], 0.6, places=3)                                                # its own length
        self.assertEqual(parts["bogie_front"]["extras"]["rotation_axis"], [0, 1, 0])
        self.assertEqual(parts["wheelset_1"]["extras"]["radius_m"], 0.43)
        self.assertEqual(parts["wheelset_1"]["parent"], c0.m.parts.index(parts["bogie_front"]))
        self.assertEqual(parts["interior_seats"]["extras"]["role"], "interior")
        # the turned wheelset's box is 1.6 m along X now (rotation baked in), still 0.86 tall
        vs = [v for pr in parts["wheelset_2"]["primitives"].values() for v in pr["vertices"]]
        self.assertAlmostEqual(max(v[0] for v in vs) - min(v[0] for v in vs), 1.6, places=4)
        self.assertAlmostEqual(max(v[1] for v in vs) - min(v[1] for v in vs), 0.86, places=4)
        # materials: glass by its alpha mode, the texture noticed
        mats = {m["name"]: m for m in c0.materials}
        self.assertTrue(mats["Window Glass"]["blend"] and mats["Window Glass"]["double_sided"])
        self.assertTrue(any("texture" in w["en"] for w in c0.warnings))
        # LOD2 made from LOD0: no interior, no tiny detail, opaque glass; the rig stays
        c2 = build_model(S.normalized(sp), 2)
        p2 = {p["name"]: p for p in c2.m.parts}
        self.assertEqual(p2["interior_seats"]["primitives"], {})
        self.assertEqual(p2["detail_horn"]["primitives"], {})
        self.assertTrue(p2["door_left_2"]["primitives"])
        self.assertFalse(any(m["blend"] for m in c2.materials))
        for lod in range(3):
            st = gov.bake_stats(gov.decode(gov_bytes(build_model(S.normalized(sp), lod))))
            self.assertGreater(st["triangles"], 0)
            self.assertGreater(st["door_vertices"], 0)
        self.assertTrue(glbimport.check(glbimport.load(str(f), "x", 1, False, (0, 0, 0)), 25.0, 3.0) == [])

    def test_conventions_broken_are_reported_and_fixed(self):
        from trainmodel import glbimport
        cm = self.blender_like("centimetres.glb", scale=100.0)
        warns = [w["en"] for w in glbimport.check(glbimport.load(str(cm), "x", 1, False, (0, 0, 0)), 25.0, 3.0)]
        self.assertTrue(any("centimetres" in w for w in warns), warns)
        self.assertEqual(glbimport.check(glbimport.load(str(cm), "x", 0.01, False, (0, 0, 0)), 25.0, 3.0), [])
        off = self.blender_like("off_centre.glb", shift=2.0)
        warns = [w["en"] for w in glbimport.check(glbimport.load(str(off), "x", 1, False, (0, 0, 0)), 25.0, 3.0)]
        self.assertTrue(any("middle is at x" in w for w in warns), warns)
        self.assertEqual(glbimport.check(glbimport.load(str(off), "x", 1, False, (-2.0, 0, 0)), 25.0, 3.0), [])
        back = self.blender_like("backwards.glb", turn=True)
        c = build_model(S.normalized(self.import_spec([str(back), None, None], turn=True)), 0)
        d = {p["name"]: p for p in c.m.parts}
        self.assertEqual(d["door_right_1_fwd"]["extras"]["side"], "right")
        self.assertGreater(d["bogie_front"]["translation"][0], 0)  # turned round: the front bogie at +X again
        with self.assertRaises(glbimport.GlbError):
            glbimport.parse(b'{"asset": {"version": "2.0"}}')
        with self.assertRaises(glbimport.GlbError):
            glbimport.parse(cm.read_bytes()[:40])

    def test_import_through_the_page_api_and_export(self):
        f = self.blender_like("for_export.glb")
        mod = make_mod(self.dir / "local" / "import_mod", "imported_coach", "other", 25.0, 25.0)
        r = self.api.import_glb(str(f), unit_id="imported_coach", length=25.0, width=3.0)
        sp = r["spec"]
        self.assertEqual(sp["body"]["style"], "import")
        self.assertEqual(r["report"]["roles"]["door_leaf"], 3)
        p = self.api.preview(sp, 0)
        self.assertEqual(p["report"]["roles"]["wheelset"], 2)
        self.assertTrue(any(w["path"] == "import" for w in p["warnings"]))  # the texture
        res = self.api.export(sp, str(mod), include_sources=True)
        names = {w["name"] for w in res["written"]}
        self.assertIn("imported_coach_source_lod0.glb", names)
        self.assertTrue(res["check"]["valid"], res["check"])
        stored = json.loads((mod / "nimby3d" / "imported_coach.train.json").read_text("utf-8"))
        self.assertEqual(stored["import"]["lods"], ["imported_coach_source_lod0.glb", None, None])  # no path of this computer
        back = self.api.read_mod_models(str(mod))["specs"][0]["spec"]
        self.assertTrue(Path(back["import"]["lods"][0]).is_file())
        self.assertTrue(self.api.validate(back)["valid"])
        # exported again as the page does by default (sources not ticked): a GLB the spec names is
        # never removed, and the mod reads back as before
        res2 = self.api.export(back, str(mod))
        self.assertEqual(res2["removed"], [])
        self.assertTrue((mod / "nimby3d" / "imported_coach_source_lod0.glb").is_file())
        self.assertTrue(res2["check"]["valid"], res2["check"])
        self.assertEqual(json.loads((mod / "nimby3d" / "imported_coach.train.json").read_text("utf-8"))["import"]["lods"], stored["import"]["lods"])
        again = self.api.read_mod_models(str(mod))["specs"][0]["spec"]
        self.assertEqual(again, back)
        self.assertTrue(self.api.validate(again)["valid"])
        # a spec saved beside the GLB keeps a relative path, and loads back absolute
        saved = self.api.save_spec(sp, str(self.dir / "imported.train.json"))
        self.assertEqual(json.loads(Path(saved["path"]).read_text("utf-8"))["import"]["lods"][0], "for_export.glb")
        self.assertEqual(Path(self.api.load_spec(saved["path"])["spec"]["import"]["lods"][0]), f)


# ---------------------------------------------------------------- the mod's sprite pictures

def tiny_png(w=4, h=2, rgba=(10, 120, 60, 255)):
    import zlib
    raw = b"".join(b"\0" + bytes(rgba) * w for _ in range(h))

    def chunk(t, d):
        return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xFFFFFFFF)
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0)) + chunk(b"IDAT", zlib.compress(raw)) + chunk(b"IEND", b"")


class Sprites(Base):
    def test_unit_sprite(self):
        mod = self.dir / "local" / "sprite_mod"
        (mod / "Tex").mkdir(parents=True)
        (mod / "Tex" / "car_base.png").write_bytes(tiny_png(1024, 128))
        (mod / "Tex" / "car_decal1.png").write_bytes(tiny_png(1024, 128, (200, 200, 200, 255)))
        (mod / "mod.txt").write_text("[ModMeta]\nname=Sprites\n[TrainUnit]\nid=car\nlength=24\nwidth=2.9\ntex_base=tex/CAR_BASE.png\n"
                                     "tex_top=tex/missing.png\ntex_decors=tex/car_decal1.png, ../../outside.png\ntex_m_width=30\n", "utf-8")
        (self.dir / "outside.png").write_bytes(tiny_png())
        sp = self.api.unit_sprite(str(mod), "car")
        self.assertEqual((sp["length"], sp["tex_m_width"], sp["tex_m_height"]), (24.0, 30.0, 3.75))
        self.assertEqual([(l["kind"], l["w"], l["h"], l["mime"]) for l in sp["layers"]], [("base", 1024, 128, "image/png"), ("decor", 1024, 128, "image/png")])
        self.assertEqual(sp["missing"], ["tex/missing.png", "../../outside.png"])   # nothing outside the mod folder is read
        self.assertEqual(base64.b64decode(sp["layers"][0]["data"])[:8], b"\x89PNG\r\n\x1a\n")
        info = self.api.mod_info(str(mod))
        self.assertTrue(info["units"][0]["sprite"])
        with self.assertRaises(TrainsError):
            self.api.unit_sprite(str(mod), "nope")

    @unittest.skipUnless((DEPLOYED.parent / "mod.txt").is_file(), "the GO Workshop item is not installed here")
    def test_go_mod_sprites(self):
        sp = self.api.unit_sprite(str(DEPLOYED.parent), "mp40_bl")
        self.assertEqual([l["kind"] for l in sp["layers"]], ["base", "top", "decor", "decor", "decor"])
        self.assertEqual((sp["layers"][0]["w"], sp["layers"][0]["h"]), (1024, 128))
        self.assertEqual(sp["missing"], [])


# ---------------------------------------------------------------- the code review's findings, case by case

BS = chr(92)
BODY = box(0, -10, 10, 0.3, 3.5, -1.4, 1.4)
PAINT = [{"name": "paint", "pbrMetallicRoughness": {"baseColorFactor": [0.5, 0.5, 0.5, 1]}}]
CJK = re.compile("[\u4e00-\u9fff]")


def raw_glb(doc, blob=b""):
    """A GLB of this JSON and this binary part exactly as given (for files that are wrong on purpose)."""
    js = json.dumps(doc, separators=(",", ":")).encode("utf-8")
    js += b" " * ((-len(js)) % 4)
    blob = bytes(blob) + b"\0" * ((-len(blob)) % 4)
    chunks = struct.pack("<II", len(js), 0x4E4F534A) + js
    if blob:
        chunks += struct.pack("<II", len(blob), 0x004E4942) + blob
    return struct.pack("<III", 0x46546C67, 2, 12 + len(chunks)) + chunks


def tiny_gov(parts) -> bytes:
    """A GOV2 file of one material and these parts, each (its parent or -1, its translation, and None or
    the three corners of its one triangle - or (the corners, the normal of all three))."""
    def text(t):
        b = t.encode("utf-8")
        return struct.pack("<I", len(b)) + b
    out = b"GOV2" + struct.pack("<II", 1, len(parts))
    out += text("m") + struct.pack("<9f", 1, 1, 1, 1, 0, 1, 0, 0, 0) + struct.pack("<II", 0, 0)
    for k, (parent, t, tri) in enumerate(parts):
        out += text(f"p{k}") + struct.pack("<i3f", parent, *t) + text("") + struct.pack("<I", 0) + struct.pack("<10f", *([0.0] * 10))
        if tri is None:
            out += struct.pack("<I", 0)
            continue
        corners, normal = tri if len(tri) == 2 else (tri, (0, 1, 0))
        out += struct.pack("<IIII", 1, 0, 3, 3)
        for v in corners:
            out += struct.pack("<8f", *v, *normal, 0, 0)
        out += struct.pack("<3I", 0, 1, 2)
    return out


def junction(target: Path, link: Path) -> bool:
    try:
        import _winapi
        _winapi.CreateJunction(str(target), str(link))
        return True
    except (ImportError, OSError, AttributeError):
        return False


def is_pairs(items) -> bool:
    """A list of sentences in both languages: [{"en": ..., "zh": ...}] (other keys are allowed)."""
    return isinstance(items, list) and all(isinstance(x, dict) and isinstance(x.get("en"), str) and x["en"]
                                           and isinstance(x.get("zh"), str) and x["zh"] for x in items)


class Findings(Base):
    def glb(self, name, nodes=None, meshes=None, materials=None, roots=None):
        f = self.dir / name
        f.write_bytes(make_glb(nodes or [{"name": "body", "mesh": 0}], meshes or [[BODY]], materials or PAINT, roots))
        return f

    def car(self, name, **kw):
        """(a GLB, by default a 20 m box; what import_glb makes of it for the unit mycar)"""
        f = self.glb(name, **kw)
        return f, self.api.import_glb(str(f), unit_id="mycar", length=20, width=3)

    def stored_lods(self, mod, unit="mycar"):
        return json.loads((mod / "nimby3d" / f"{unit}.train.json").read_text("utf-8"))["import"]["lods"]

    def backups(self):
        root = self.ctx.state_dir / "train_backups"
        return sorted(p.name for p in root.iterdir()) if root.is_dir() else []

    # ---- 1: a re-export with the default options removed the GLB the model is made from
    def test_01_a_glb_that_a_spec_names_is_never_removed(self):
        f, r = self.car("f1.glb")
        sp = r["spec"]
        mod = make_mod(self.dir / "local" / "f1_mod", "mycar", "other", 20, 20)
        nd = mod / "nimby3d"
        copy_ = nd / "mycar_source_lod0.glb"
        # without the sources: said, since the stored spec then names a file the mod does not have
        res = self.api.export(sp, str(mod))
        self.assertFalse(copy_.exists())
        self.assertTrue(any("not in the mod" in w["en"] for w in res["warnings"]), res["warnings"])
        # with them; then the spec read back from the mod, exported as the page does by default
        self.api.export(sp, str(mod), include_sources=True)
        self.assertEqual(copy_.read_bytes(), f.read_bytes())
        back = self.api.read_mod_models(str(mod))["specs"][0]
        self.assertEqual(back["warnings"], [])
        self.assertEqual(Path(back["spec"]["import"]["lods"][0]), copy_)
        res = self.api.export(back["spec"], str(mod))
        self.assertEqual(res["removed"], [])
        self.assertTrue(copy_.is_file())
        self.assertTrue(res["check"]["valid"], res["check"])
        self.assertEqual(self.stored_lods(mod), ["mycar_source_lod0.glb", None, None])
        self.assertEqual(json.loads((nd / "manifest.json").read_text("utf-8"))["models"][0]["sources"], ["mycar_source_lod0.glb"])
        self.assertTrue(self.api.validate(back["spec"])["valid"])                       # the spec the page still holds
        self.assertTrue(self.api.validate(self.api.read_mod_models(str(mod))["specs"][0]["spec"])["valid"])
        # the page's own spec (its file outside the mod), default options: the mod's copy stays, untouched
        res = self.api.export(sp, str(mod))
        self.assertEqual((res["removed"], [w["name"] for w in res["written"] if w["name"].endswith(".glb")], res["warnings"]), ([], [], []))
        self.assertEqual(self.stored_lods(mod), ["mycar_source_lod0.glb", None, None])
        # ... and follows the file when that changes (the copy of before goes to the backup)
        old = copy_.read_bytes()
        f.write_bytes(make_glb([{"name": "body", "mesh": 0}], [[box(0, -10, 10, 0.3, 3.0, -1.4, 1.4)]], PAINT))
        res = self.api.export(sp, str(mod))
        self.assertEqual(copy_.read_bytes(), f.read_bytes())
        self.assertEqual((Path(res["backup"]) / "nimby3d" / copy_.name).read_bytes(), old)
        self.assertTrue(res["check"]["valid"])
        # the sources without the spec (include_spec not ticked): written all the same
        mod2 = make_mod(self.dir / "local" / "f1_mod2", "mycar", "other", 20, 20)
        res = self.api.export(sp, str(mod2), include_spec=False, include_sources=True)
        names = {w["name"] for w in res["written"]}
        self.assertIn("mycar_source_lod0.glb", names)
        self.assertNotIn("mycar.train.json", names)
        self.assertEqual(json.loads((mod2 / "nimby3d" / "manifest.json").read_text("utf-8"))["models"][0]["sources"], ["mycar_source_lod0.glb"])
        # a GLB of the player's own in the folder, under any name: named as it is, and never removed;
        # the copy of before, which nothing names any more, goes (into the backup)
        own = nd / "my own model.glb"
        own.write_bytes(f.read_bytes())
        sp2 = self.api.import_glb(str(own), unit_id="mycar", length=20, width=3)["spec"]
        res = self.api.export(sp2, str(mod), glb=True)
        self.assertEqual(self.stored_lods(mod), ["my own model.glb", None, None])
        self.assertEqual(res["removed"], ["mycar_source_lod0.glb"])
        self.assertTrue((Path(res["backup"]) / "nimby3d" / "mycar_source_lod0.glb").is_file())
        self.assertTrue(own.is_file() and res["check"]["valid"])
        gen = S.new_spec("coach")
        gen["unit_id"] = "mycar"
        res = self.api.export(gen, str(mod))                                            # the unit's model is a generated one now
        self.assertEqual(sorted(res["removed"]), ["mycar_lod0.glb", "mycar_lod1.glb", "mycar_lod2.glb"])
        self.assertTrue(own.is_file())                                                  # not a name of this exporter's: it stays
        # a spec file of the player's own left in the folder keeps the GLB it names, whatever the manifest lists
        mod3 = make_mod(self.dir / "local" / "f1_mod3", "mycar", "other", 20, 20)
        self.api.export(sp, str(mod3), include_sources=True)
        shutil.copy(mod3 / "nimby3d" / "mycar.train.json", mod3 / "nimby3d" / "my variant.train.json")
        res = self.api.export(gen, str(mod3))
        self.assertEqual(res["removed"], [])
        self.assertTrue((mod3 / "nimby3d" / "mycar_source_lod0.glb").is_file())
        variant = self.api.load_spec(str(mod3 / "nimby3d" / "my variant.train.json"))
        self.assertTrue(variant["valid"], variant["errors"])

    # ---- 2: a model the add-on refuses replaced one that worked
    def test_02_nothing_the_addon_would_refuse_is_written(self):
        from trainmodel.export import addon_refusals
        _, r = self.car("f2_good.glb")
        good = r["spec"]
        mod = make_mod(self.dir / "local" / "f2_mod", "mycar", "other", 20, 20)
        self.assertTrue(self.api.export(good, str(mod))["check"]["valid"])
        before, kept = tree(mod), self.backups()
        # every part named detail_*: the lower levels, made from LOD0, would hold nothing
        _, r = self.car("f2_details.glb", nodes=[{"name": "detail_body", "mesh": 0}])
        limits = self.api.preview(r["spec"], 0)["limits"]
        self.assertTrue(is_pairs(limits) and len(limits) == 2, limits)
        self.assertTrue("LOD1" in limits[0]["en"] and "nothing to draw" in limits[0]["en"] and "LOD1" in limits[0]["zh"], limits)
        with self.assertRaises(TrainsError) as cm:
            self.api.export(r["spec"], str(mod))
        self.assertIn("nothing was written", str(cm.exception))
        self.assertIn("LOD1 has nothing to draw", str(cm.exception))
        self.assertIn("什么都没有写入", cm.exception.zh)
        # a LOD0 file chosen after the import that has too many materials
        many = self.glb("f2_many.glb", materials=[{"name": f"m{i}"} for i in range(300)])
        sp = copy.deepcopy(good)
        sp["import"]["lods"][0] = str(many)
        with self.assertRaises(TrainsError) as cm:
            self.api.export(sp, str(mod))
        self.assertIn("at most 256", str(cm.exception))
        self.assertTrue(CJK.search(cm.exception.zh))
        self.assertEqual(tree(mod), before)                              # the working model stays as it was
        self.assertEqual(self.backups(), kept)
        self.assertTrue(self.api.validate_mod(str(mod))["valid"])
        # custom properties the add-on would refuse the whole model for are put right at import, and said
        wheel = box(0, -0.1, 0.1, -0.43, 0.43, -0.8, 0.8)
        leaf = box(0, -0.3, 0.3, 0, 1.9, -0.02, 0.02)
        nodes = [{"name": "body", "mesh": 0},
                 {"name": "wheelset_1", "mesh": 1, "translation": [5, 0.43, 0], "extras": {"radius_m": 5}},
                 {"name": "w", "mesh": 1, "translation": [-5, 0.43, 0], "extras": {"role": "wheelset", "radius_m": 0}},
                 {"name": "bogie_1", "mesh": 1, "translation": [5, 0.43, 0], "extras": {"rotation_axis": [0, 0, 2]}},
                 {"name": "bogie_2", "mesh": 1, "translation": [-5, 0.43, 0], "extras": {"rotation_axis": "up"}},
                 {"name": "door_left_1", "mesh": 2, "translation": [0, 1, -1.4], "extras": {"slide_axis": [0, 0, 0], "travel_m": 9, "open_seconds": -1}},
                 {"name": "door_right_1", "mesh": 2, "translation": [0, 1, 1.4], "extras": {"slide_axis": [1, 0], "travel_m": "far"}},
                 {"name": "door_right_2", "mesh": 2, "translation": [3, 1, 1.4], "extras": {"slide_axis": [0, 0, 3]}},
                 {"name": "thing", "mesh": 1, "translation": [0, 0.43, 0], "extras": {"travel_m": 3, "radius_m": -1, "side": "left"}},
                 {"name": "n" * 5000, "mesh": 1, "translation": [2, 0.43, 0]}]
        _, r = self.car("f2_rig.glb", nodes=nodes, meshes=[[BODY], [wheel], [leaf]])
        self.assertTrue(is_pairs(r["warnings"]))
        said = " | ".join(w["en"] for w in r["warnings"])
        for key in ("wheelset_1: radius_m = 5 is not", "w: radius_m = 0 is not", 'bogie_2: rotation_axis = "up" is not', "door_left_1: slide_axis = [0, 0, 0] is not",
                    "door_left_1: travel_m = 9 is not", "door_right_1: slide_axis = [1, 0] is not", 'door_right_1: travel_m = "far" is not', "longer than 200 bytes"):
            self.assertIn(key, said)
        c = build_model(S.normalized(r["spec"]), 0)
        ex = {p["name"]: p["extras"] for p in c.m.parts}
        self.assertEqual((ex["wheelset_1"]["radius_m"], ex["w"]["radius_m"]), (0.43, 0.43))        # half the height of its mesh
        self.assertEqual(ex["bogie_1"]["rotation_axis"], [0.0, 0.0, 1.0])                          # made of length 1
        self.assertEqual(ex["bogie_2"]["rotation_axis"], [0, 1, 0])
        self.assertEqual((ex["door_left_1"]["slide_axis"], ex["door_left_1"]["travel_m"], ex["door_left_1"]["open_seconds"]), ([1, 0, 0], 2.0, 1.6))
        self.assertEqual((ex["door_right_1"]["slide_axis"], ex["door_right_1"]["travel_m"]), ([1, 0, 0], 0.6))    # the leaf's own length
        self.assertEqual(ex["door_right_2"]["slide_axis"], [0.0, 0.0, 1.0])
        self.assertEqual(ex["thing"], {"role": "static"})                 # a binding on a part with no use for it is left out
        self.assertTrue(all(len(p["name"].encode("utf-8")) <= 200 for p in c.m.parts))
        self.assertEqual(self.api.preview(r["spec"], 0)["limits"], [])
        res = self.api.export(r["spec"], str(mod))
        self.assertTrue(res["check"]["valid"], res["check"])
        # the check itself, and the generator's part too small to have a triangle
        out = generate(S.checked(S.new_spec("coach")))
        self.assertEqual(addon_refusals(out), [])
        name = out["entry"]["variants"][1]["native_mesh"]
        out["files"][name] = out["files"][name][:-1]
        refused = addon_refusals(out)
        self.assertEqual([lod for lod, _ in refused], [1])
        self.assertTrue(refused[0][1])
        speck = S.new_spec("coach")
        speck["materials"]["speck"] = {"name": "speck", "color": [1, 0, 0]}
        speck["details"] = [{"type": "box", "center": [0, 2, 0], "size": [2e-5, 2e-5, 2e-5], "paint": "speck"}]
        self.assertEqual(addon_refusals(generate(S.checked(speck))), [])

    # ---- 3 and 7: a small file took all the memory or never came back; compressed files failed in Python's words
    def test_03_07_hostile_and_compressed_glbs_end_in_a_readable_error(self):
        from trainmodel import glbimport
        base = {"asset": {"version": "2.0"}, "scene": 0, "scenes": [{"nodes": [0]}]}
        blob = struct.pack("<36f", 0, 0, 0, 1, 0, 0, 0, 1, 0, *([0.0] * 27))     # a triangle, then zeros
        whole = {"buffer": 0, "byteOffset": 0, "byteLength": 144}

        def acc(**kw):
            return dict({"bufferView": 0, "componentType": 5126, "count": 3, "type": "VEC3"}, **kw)

        def g(blob_=blob, **kw):
            d = dict(base, nodes=[{"mesh": 0}], meshes=[{"primitives": [{"attributes": {"POSITION": 0}}]}], accessors=[acc()],
                     bufferViews=[whole], buffers=[{"byteLength": 144}])
            d.update(kw)
            return raw_glb(d, blob_)

        def prim(**kw):
            return [{"primitives": [dict({"attributes": {"POSITION": 0}}, **kw)]}]
        nodata = [{"componentType": 5126, "count": 24, "type": "VEC3"}]
        deep = b'{"asset":{"version":"2.0"},"x":' + b"[" * 5000 + b"]" * 5000 + b"}"
        deep += b" " * ((-len(deep)) % 4)
        index_view = {"buffer": 0, "byteOffset": 144, "byteLength": 6}
        cases = [
            ("a count of a million with no data", g(accessors=[{"componentType": 5126, "count": 1000001, "type": "VEC3"}]), "more than the add-on takes"),
            ("no data in the file (as compressed meshes are stored)", g(accessors=nodata), "untick Compression"),
            ("a count below zero", g(accessors=[acc(count=-1)]), "count"),
            ("a count that is text", g(accessors=[acc(count="3")]), "count"),
            ("a stride shorter than a vertex", g(bufferViews=[dict(whole, byteStride=4)]), "stride"),
            ("an offset below zero", g(bufferViews=[dict(whole, byteOffset=-24)]), "offset"),
            ("a stride that is no whole number", g(bufferViews=[dict(whole, byteStride=16.5)]), "stride"),
            ("a buffer that is not there", g(bufferViews=[dict(whole, buffer=5)]), "buffer that does not exist"),
            ("a view that is not there", g(accessors=[acc(bufferView=9)]), "bufferView that does not exist"),
            ("an accessor that is not there", g(meshes=prim(attributes={"POSITION": 4})), "does not exist"),
            ("data past the end", g(accessors=[acc(count=13)]), "past the end"),
            ("a number that is not finite", g(struct.pack("<36f", float("nan"), *([0.0] * 35))), "not finite"),
            ("a sparse accessor", g(accessors=[acc(sparse={})]), "sparse"),
            ("a type nobody knows", g(accessors=[acc(type="VEC9")]), "type"),
            ("Draco, required", g(extensionsRequired=["KHR_draco_mesh_compression"], accessors=nodata), "Draco"),
            ("Draco, on the primitive only", g(meshes=prim(extensions={"KHR_draco_mesh_compression": {"bufferView": 0, "attributes": {"POSITION": 0}}})), "Draco"),
            ("meshopt, on the view", g(bufferViews=[dict(whole, extensions={"EXT_meshopt_compression": {"buffer": 0, "byteLength": 20, "count": 3, "byteStride": 12}})]), "meshopt"),
            ("meshopt, required", g(extensionsRequired=["EXT_meshopt_compression"]), "meshopt"),
            ("a second buffer with no data", g(buffers=[{"byteLength": 144}, {"byteLength": 36}]), "buffer 1 has no data"),
            ("an extension nobody knows, required", g(extensionsRequired=["EXT_made_up"]), "EXT_made_up"),
            ("a buffer in another file", g(buffers=[{"uri": "C:/Windows/win.ini", "byteLength": 5}]), "another file"),
            ("buffers that are no objects", g(buffers=[5]), "not a list of objects"),
            ("nodes that are no objects", g(nodes=[5]), "not a list of objects"),
            ("JSON nested 5000 deep", struct.pack("<III", 0x46546C67, 2, 20 + len(deep)) + struct.pack("<II", len(deep), 0x4E4F534A) + deep, "nested too deeply"),
            ("a child that is not there", g(nodes=[{"mesh": 0, "children": [7]}]), "child that does not exist"),
            ("a matrix of three numbers", g(nodes=[{"mesh": 0, "matrix": [1, 2, 3]}]), "matrix"),
            ("a translation that is text", g(nodes=[{"mesh": 0, "translation": "x"}]), "translation"),
            ("a mesh that is not there", g(nodes=[{"mesh": 3}]), "mesh does not exist"),
            ("primitives that are no list", g(meshes=[{"primitives": 5}]), "primitives"),
            ("a material that is text", g(meshes=prim(material="red")), "material"),
            ("positions used as the triangle list", g(meshes=prim(indices=0)), "triangle list"),
            ("normals for fewer vertices", g(accessors=[acc(), acc(count=2)], meshes=prim(attributes={"POSITION": 0, "NORMAL": 1})), "NORMAL"),
            ("an index past the vertices", g(blob + struct.pack("<3H", 0, 1, 7), bufferViews=[whole, index_view], buffers=[{"byteLength": 152}],
                                             accessors=[acc(), {"bufferView": 1, "componentType": 5123, "count": 3, "type": "SCALAR"}], meshes=prim(indices=1)), "index past"),
            ("300 materials", make_glb([{"name": "body", "mesh": 0}], [[BODY]], [{"name": f"m{i}"} for i in range(300)]), "at most 256"),
            ("4097 parts", g(nodes=[{"mesh": 0} for _ in range(4097)], scenes=[{"nodes": list(range(4097))}]), "4096"),
            ("every node the child of every node", g(nodes=[{"mesh": 0, "children": list(range(40))} for _ in range(40)]), "one parent"),
            ("a file of nothing but empty chunks", struct.pack("<III", 0x46546C67, 2, 12 + 8 * 100) + struct.pack("<II", 0, 0) * 100, "more than 64 parts"),
        ]
        for label, data, said in cases:
            with self.subTest(case=label):
                self.assertLess(len(data), 200000)
                t = time.perf_counter()
                with self.assertRaises(glbimport.GlbError) as cm:
                    glbimport.convert(data, "u")
                self.assertLess(time.perf_counter() - t, 5.0)
                self.assertIn(said, str(cm.exception))
                self.assertTrue(cm.exception.zh and CJK.search(cm.exception.zh), cm.exception.zh)
        # links between nodes that glTF does not allow: every node is read once, whatever the file says
        t = time.perf_counter()
        out = glbimport.convert(raw_glb(dict(base, nodes=[{"children": [k + 1, k + 1]} for k in range(24)] + [{}])), "u")
        self.assertEqual(len(out.parts), 1)                                                  # (nothing to draw: the root alone)
        out = glbimport.convert(make_glb([{"children": [k + 1, k + 1]} for k in range(24)] + [{"name": "body", "mesh": 0}], [[BODY]], PAINT, roots=[0]), "u")
        self.assertEqual(len(out.parts), 26)                                                 # (a child listed twice is one child)
        diamond = [{"name": "top", "children": [1, 2]}, {"name": "left", "children": [3]}, {"name": "right", "children": [3]}, {"name": "body", "mesh": 0}]
        out = glbimport.convert(make_glb(diamond, [[BODY]], PAINT, roots=[0]), "u")
        self.assertEqual([p["name"] for p in out.parts], ["u", "top", "left", "body", "right"])   # body once, where it came first
        self.assertTrue(any("more than one place" in w["en"] for w in out.warnings))
        out = glbimport.convert(make_glb([{"name": "body", "mesh": 0, "children": [0]}], [[BODY]], PAINT, roots=[0]), "u")     # its own child
        self.assertEqual((len(out.parts), sum(len(pr["indices"]) for p in out.parts for pr in p["primitives"].values())), (2, 36))
        self.assertTrue(any("more than one place" in w["en"] for w in out.warnings))
        out = glbimport.convert(make_glb([{"children": [k + 1]} for k in range(700)] + [{"name": "body", "mesh": 0}], [[BODY]], PAINT, roots=[0]), "u")
        self.assertEqual((len(out.parts), out.parts[-1]["name"], len(out.parts[-1]["primitives"])), (702, "body", 1))   # however deep
        self.assertLess(time.perf_counter() - t, 5.0)
        # the budgets are the add-on's own limits, counted while reading
        self.assertEqual((glbimport.MAX_VERTICES, glbimport.MAX_INDICES, glbimport.MAX_PARTS, glbimport.MAX_MATERIALS), (1000000, 3000000, 4096, 256))
        four = make_glb([{"name": n, "mesh": 0} for n in "abcd"], [[BODY]], PAINT)                 # 36 vertices, 12 triangles each
        self.assertEqual(len(glbimport.convert(four, "u").parts), 5)
        for name, limit, said in (("MAX_VERTICES", 110, "vertices"), ("MAX_INDICES", 110, "triangles")):
            real = getattr(glbimport, name)
            setattr(glbimport, name, limit)
            try:
                with self.assertRaises(glbimport.GlbError) as cm:
                    glbimport.convert(four, "u")
            finally:
                setattr(glbimport, name, real)
            self.assertIn(f"the model has more than {limit if said == 'vertices' else limit // 3} {said}", str(cm.exception))
        # what is left out is said, but not without end
        lines = g(meshes=[{"primitives": [{"attributes": {"POSITION": 0}, "mode": 1}] * 50}])
        out = glbimport.convert(lines, "u")
        self.assertEqual(len(out.warnings), 21)                                              # twenty one by one, the rest counted
        self.assertIn("30 more primitives", out.warnings[-1]["en"])
        real = glbimport.MAX_PRIMITIVES
        glbimport.MAX_PRIMITIVES = 40
        try:
            with self.assertRaises(glbimport.GlbError) as cm:
                glbimport.convert(lines, "u")
        finally:
            glbimport.MAX_PRIMITIVES = real
        self.assertIn("primitives", str(cm.exception))
        wheels = make_glb([{"name": "body", "mesh": 0}] + [{"name": f"wheelset_{k}", "mesh": 0, "extras": {"radius_m": -1}} for k in range(300)], [[BODY]], PAINT)
        out = glbimport.convert(wheels, "u")
        self.assertEqual(len(out.warnings), glbimport.MAX_WARNINGS + 1)
        self.assertIn("100 more", out.warnings[-1]["en"])
        # through the page's API: the file's name, the advice, both languages
        f = self.dir / "f3_draco.glb"
        f.write_bytes(cases[14][1])
        with self.assertRaises(TrainsError) as cm:
            self.api.import_glb(str(f))
        self.assertTrue(str(cm.exception).startswith("f3_draco.glb: ") and "untick Compression" in str(cm.exception), str(cm.exception))
        self.assertTrue(cm.exception.zh.startswith("f3_draco.glb：") and "Compression" in cm.exception.zh, cm.exception.zh)

    # ---- 4 and 9: the old manifest decided what was deleted; file names were compared letter case and all
    def test_04_09_only_the_units_own_files_go_and_names_compare_as_windows_does(self):
        mod = make_mod(self.dir / "local" / "f4_mod")
        nd = mod / "nimby3d"
        self.api.export(go_spec("bilevel1"), str(mod), glb=True)
        (nd / "other_tool.dat").write_text("x", "utf-8")
        (nd / "notes.txt").write_text("y", "utf-8")
        man = json.loads((nd / "manifest.json").read_text("utf-8"))
        entry = man["models"][0]
        entry["spec"] = "manifest.json"                                  # (as a stranger's pack or a hand-edited manifest might)
        entry["sources"] = ["other_tool.dat", "notes.txt", ".." + BS + "mod.txt", 5]
        for v in entry["variants"]:
            v["native_mesh"] = v["native_mesh"].upper()                  # BILEVEL1_LOD0.GOV: the same file to Windows
            v["glb"] = v["glb"].replace("bilevel1", "Bilevel1")
        (nd / "manifest.json").write_text(json.dumps(man), "utf-8")
        res = self.api.export(go_spec("bilevel1"), str(mod))
        self.assertEqual(sorted(n.lower() for n in res["removed"]), ["bilevel1_lod0.glb", "bilevel1_lod1.glb", "bilevel1_lod2.glb"])
        self.assertEqual(sorted(p.name.lower() for p in nd.iterdir()),
                         sorted(["bilevel1.train.json", "manifest.json", "notes.txt", "other_tool.dat"]
                                + [f"bilevel1_lod{n}{ext}" for n in range(3) for ext in (".gov", ".rig.json")]))
        self.assertTrue((mod / "mod.txt").is_file())
        self.assertTrue(res["check"]["valid"], res["check"])
        self.assertEqual(res["check"]["log_lines"], ["f4_mod/bilevel1: 3 levels, 12518 / 7038 / 1888 triangles"])
        # two units whose ids differ in letter case only: each has files of its own
        mod = make_mod(self.dir / "local" / "f9_mod", "Car", "car", 25.91, 25.91)
        nd = mod / "nimby3d"
        a, b = go_spec("bilevel1"), go_spec("bicab1")
        a["unit_id"], b["unit_id"] = "Car", "car"
        self.api.export(a, str(mod))
        first = tree(nd)
        res = self.api.export(b, str(mod))
        after = tree(nd)
        for name, digest in first.items():
            if name != "manifest.json":
                self.assertEqual(after[name], digest, name)              # Car's files are as they were
        self.assertIn("car__lod0.gov", after)
        lines = ["f9_mod/Car: 3 levels, 12518 / 7038 / 1888 triangles", "f9_mod/car: 3 levels, 13050 / 7370 / 2052 triangles"]
        self.assertEqual(res["check"]["log_lines"], lines)
        res = self.api.export(b, str(mod))                               # again: the same names, nothing of Car's touched
        self.assertEqual(res["removed"], [])
        self.assertEqual({k: v for k, v in tree(nd).items() if k != "manifest.json"}, {k: v for k, v in after.items() if k != "manifest.json"})
        mod = make_mod(self.dir / "local" / "f9_mod2", "Car", "car", 25.91, 25.91)
        res = self.api.export([a, b], str(mod))                          # and both in one export
        self.assertEqual(res["check"]["log_lines"], [line.replace("f9_mod", "f9_mod2") for line in lines])
        self.assertEqual(len({w["name"].lower() for w in res["written"]}), len(res["written"]))

    # ---- 5: a mod's spec made this program look for files anywhere, on other computers too
    def test_05_a_mods_spec_names_only_plain_files_of_its_own_folder(self):
        from trainmodel import glbimport
        share = BS * 2 + "nimby3d-test.invalid" + BS + "share"
        unc = share + BS + "a.glb"
        mod = make_mod(self.dir / "workshop" / "5550005", "car", "other", 20, 20)
        nd = mod / "nimby3d"
        nd.mkdir()
        f = self.glb("f5.glb")
        shutil.copy(f, nd / "car_source_lod0.glb")
        outside = self.dir / "f5_outside.glb"
        shutil.copy(f, outside)
        spec = {"format": "nimby3d-train", "version": 1, "unit_id": "car", "kind": "coach", "length": 20, "width": 3, "height": 4,
                "body": {"style": "import"}, "import": {"lods": [unc, str(outside), (".." + BS) * 3 + "f5_outside.glb"]}, "materials": {}}
        (nd / "car.train.json").write_text(json.dumps(spec), "utf-8")
        (nd / "manifest.json").write_text(json.dumps({"schema": 2, "native_format": "GOV2", "source_workshop_id": "5550005", "models": []}), "utf-8")
        looked = []
        real_isfile, real_stat = os.path.isfile, os.stat

        def isfile(p):
            looked.append(str(p))
            return False if S.is_network_path(str(p)) else real_isfile(p)

        def stat(p, *a, **k):
            looked.append(str(p))
            if S.is_network_path(str(p)):
                raise OSError("not looked at in the test")
            return real_stat(p, *a, **k)
        os.path.isfile, os.stat = isfile, stat
        try:
            got = self.api.read_mod_models(str(mod))["specs"][0]                 # the page's "load the specs of the mod"
            with self.assertRaises(TrainsError):
                self.api.preview(got["spec"], 0)                                  # (LOD0 has no file now)
            loaded = self.api.load_spec(str(nd / "car.train.json"))
            from_the_mod = list(looked)
            direct = S.validate(spec)["errors"]                                   # the spec as it is, given to the check
        finally:
            os.path.isfile, os.stat = real_isfile, real_stat
        self.assertEqual(got["spec"]["import"]["lods"], [None, None, None])
        self.assertTrue(is_pairs(got["warnings"]) and len(got["warnings"]) == 3, got["warnings"])
        self.assertEqual(loaded["spec"]["import"]["lods"], [None, None, None])
        self.assertEqual(len([w for w in loaded["warnings"] if w["path"] == "import.lods"]), 3)
        self.assertEqual([p for p in from_the_mod if "f5_outside" in p or "nimby3d-test.invalid" in p], [])   # nothing outside the folder was looked for
        self.assertTrue(any(e["path"] == "import.lods[0]" and "network path" in e["en"] for e in direct), direct)
        self.assertEqual([p for p in looked if "nimby3d-test.invalid" in p], [])                               # and never anything on the network
        # a plain name of a file in the folder is what a mod's spec may hold
        spec["import"]["lods"] = ["car_source_lod0.glb", "CON", ".hidden.glb", unc, str(outside)]
        (nd / "car.train.json").write_text(json.dumps(spec), "utf-8")
        got = self.api.read_mod_models(str(mod))["specs"][0]
        self.assertEqual(got["spec"]["import"]["lods"], [str(nd / "car_source_lod0.glb"), None, None, None, None])
        self.assertEqual(len(got["warnings"]), 2)
        spec["import"]["lods"] = ["car_source_lod0.glb", None, None]
        (nd / "car.train.json").write_text(json.dumps(spec), "utf-8")
        got = self.api.read_mod_models(str(mod))["specs"][0]
        self.assertEqual(got["warnings"], [])
        self.assertTrue(self.api.validate(got["spec"])["valid"])
        # a path on another computer is refused wherever one can be given, before anything looks at it
        calls = {"unit_sprite": lambda: self.api.unit_sprite(share, "car"), "import_glb": lambda: self.api.import_glb(unc),
                 "save_spec": lambda: self.api.save_spec(go_spec("bilevel1"), share + BS + "x.train.json"), "load_spec": lambda: self.api.load_spec(unc),
                 "mod_info": lambda: self.api.mod_info(share), "read_mod_models": lambda: self.api.read_mod_models(share),
                 "validate_mod": lambda: self.api.validate_mod(share), "export": lambda: self.api.export(go_spec("bilevel1"), share),
                 "export, forward slashes": lambda: self.api.export(go_spec("bilevel1"), share.replace(BS, "/"))}
        for label, call in calls.items():
            with self.subTest(call=label):
                with self.assertRaises(TrainsError) as cm:
                    call()
                self.assertIn("network path", str(cm.exception))
                self.assertIn("网络路径", cm.exception.zh)
        with self.assertRaises(glbimport.GlbError) as cm:
            glbimport.load(unc, "car", 1, False, (0, 0, 0))
        self.assertIn("network path", str(cm.exception))
        for path, network in ((unc, True), (unc.replace(BS, "/"), True), (BS * 2 + "?" + BS + "C:" + BS + "x.glb", True), (BS + "??" + BS + "C:" + BS + "x.glb", True),
                              ("C:" + BS + "x.glb", False), ("a.glb", False), (BS + "x.glb", False), ("Z:/models/a.glb", False)):
            self.assertEqual(S.is_network_path(path), network, path)
        # (the folders this program is itself set up with may be on a share: what lies in them is not refused)
        self.assertEqual(T._local_path(share + BS + "mods" + BS + "mine", own_roots=[Path(share + BS + "mods")]), share + BS + "mods" + BS + "mine")
        with self.assertRaises(TrainsError):
            T._local_path(share + BS + "elsewhere", own_roots=[Path(share + BS + "mods")])

    # ---- 6: one mod with an odd manifest.json and no mod was listed at all
    def test_06_one_unreadable_mod_does_not_hide_the_others(self):
        good = make_mod(self.dir / "local" / "f6_good")
        bad = make_mod(self.dir / "workshop" / "5550006", "u1", "u2", 20, 21)
        (bad / "nimby3d").mkdir()
        for raw, said in ((b"[]", "JSON object"), (b"null", "JSON object"), (b'{"models": 5}', None), (b'{"models": [{"unit_id": [1]}, 7, {"unit_id": "u1"}]}', None),
                          (b"[" * 3000 + b"]" * 3000, "nested too deeply"), (b"hello", "cannot be read"), (b"", "cannot be read"), (b"\xff\xfe{}", "cannot be read")):
            with self.subTest(manifest=raw[:30]):
                (bad / "nimby3d" / "manifest.json").write_bytes(raw)
                mods = {m["folder"]: m for m in self.api.list_mods()["mods"]}
                self.assertIn(str(good), mods)
                m = mods[str(bad)]
                self.assertEqual(([u["id"] for u in m["units"]], m["unreadable"]), (["u1", "u2"], False))
                self.assertEqual(m["models"], ["u1"] if b'"u1"' in raw else [])
                if said:
                    self.assertTrue(said in m["problem"]["en"] and CJK.search(m["problem"]["zh"]), m["problem"])
                else:
                    self.assertIsNone(m["problem"])
                self.assertFalse(self.api.validate_mod(str(bad))["valid"])       # (and neither of these raises)
                self.api.read_mod_models(str(bad))
        # whatever goes wrong while one mod is read, it is listed as unreadable and the rest come back
        real = modcheck.read_mod_txt

        def broken(path):
            if Path(path).parent == bad:
                raise PermissionError(13, "Permission denied")
            return real(path)
        modcheck.read_mod_txt = broken
        try:
            mods = {m["folder"]: m for m in self.api.list_mods()["mods"]}
        finally:
            modcheck.read_mod_txt = real
        m = mods[str(bad)]
        self.assertEqual((m["unreadable"], m["units"], m["models"], m["source"], m["id"], m["protected"]), (True, [], [], "workshop", "5550006", True))
        self.assertTrue("Permission denied" in m["problem"]["en"] and CJK.search(m["problem"]["zh"]))
        self.assertEqual(set(m), set(mods[str(good)]))                           # (shaped as any other entry)
        self.assertFalse(mods[str(good)]["unreadable"])
        # models that stay in the manifest may be of any shape
        mod = make_mod(self.dir / "local" / "f6_odd")
        self.api.export(go_spec("bilevel1"), str(mod))
        mp = mod / "nimby3d" / "manifest.json"
        man = json.loads(mp.read_text("utf-8"))
        man["models"] += [{"unit_id": "other", "length_m": 5, "variants": ["x"], "sources": 5, "spec": 7}, {"unit_id": [1], "variants": {"a": 1}}, "text", None]
        mp.write_text(json.dumps(man), "utf-8")
        res = self.api.export(go_spec("bilevel1"), str(mod))
        self.assertTrue(res["check"]["valid"], res["check"])
        self.assertEqual([m["unit_id"] for m in json.loads(mp.read_text("utf-8"))["models"]], ["bilevel1", "other", [1]])

    # ---- 8: an imported model's material named like a standard one was repainted with the editor's own
    def test_08_an_imported_models_materials_are_the_files_own(self):
        a = self.glb("f8_a.glb", materials=[{"name": "Paint", "pbrMetallicRoughness": {"baseColorFactor": [1, 0, 0, 1]}}])
        b = self.glb("f8_b.glb", materials=[{"name": "Steel", "pbrMetallicRoughness": {"baseColorFactor": [1, 0, 0, 1], "metallicFactor": 0, "roughnessFactor": 1}}])
        g = self.glb("f8_g.glb", materials=[{"name": "Glass", "pbrMetallicRoughness": {"baseColorFactor": [1, 0, 0, 1]}}])
        sp = self.api.import_glb(str(a), unit_id="car", length=20, width=3)["spec"]
        self.assertEqual(set(S.normalized(sp)["materials"]), {"paint"})                      # no standard key is added to it
        self.assertTrue({"steel", "glass"} <= set(S.normalized(S.new_spec("coach"))["materials"]))   # (a generated model has them all, as before)
        sp["import"]["lods"] = [str(b), None, None]                                           # as the page's "choose another GLB" does
        m = self.api.preview(sp, 0)["mesh"]["materials"]
        self.assertEqual([(x["key"], x["color"], x["metallic"], x["roughness"]) for x in m], [("steel", "#ff0000", 0, 1)])
        sp["import"]["lods"] = [str(g), None, None]
        m = self.api.preview(sp, 0)["mesh"]["materials"]
        self.assertEqual([(x["key"], x["color"], x["alpha"], x["blend"]) for x in m], [("glass", "#ff0000", 1, False)])

    # ---- 10: a small mod.txt made one answer hold hundreds of megabytes of pictures
    def test_10_a_units_pictures_come_once_each_and_only_so_many(self):
        mod = self.dir / "local" / "f10_mod"
        (mod / "tex").mkdir(parents=True)
        (mod / "tex" / "a.png").write_bytes(tiny_png())
        (mod / "tex" / "big.png").write_bytes(tiny_png() + b"\0" * 100000)
        for k in range(40):
            (mod / "tex" / f"d{k}.png").write_bytes(tiny_png(4, 2, (k, 0, 0, 255)))

        def sprite(decors):
            (mod / "mod.txt").write_text("[TrainUnit]\nid=car\nlength=24\nwidth=3\ntex_base=tex/a.png\ntex_decors=" + ",".join(decors) + "\n", "utf-8")
            return self.api.unit_sprite(str(mod), "car")
        sp = sprite(["tex/big.png"] * 300 + ["TEX/BIG.PNG", "tex/./big.png"])                # one picture, named 302 times
        self.assertEqual([(layer["kind"], layer["name"]) for layer in sp["layers"]], [("base", "tex/a.png"), ("decor", "tex/big.png")])
        self.assertEqual((sp["missing"], sp["skipped"]), ([], []))
        sp = sprite([f"tex/d{k}.png" for k in range(40)])                                    # more pictures than one answer holds
        self.assertEqual(len(sp["layers"]), T.MAX_SPRITE_LAYERS)
        self.assertEqual(sp["skipped"], [f"tex/d{k}.png" for k in range(T.MAX_SPRITE_LAYERS - 1, 40)])
        sp = sprite([f"tex/none{k}.png" for k in range(5000)])                               # thousands that are not there
        self.assertLessEqual(len(sp["missing"]) + len(sp["skipped"]), 8 * T.MAX_SPRITE_LAYERS)
        real = T.MAX_SPRITE_TOTAL
        T.MAX_SPRITE_TOTAL = 50000                                                           # and no more bytes than so many
        try:
            sp = sprite(["tex/big.png", "tex/d1.png"])
        finally:
            T.MAX_SPRITE_TOTAL = real
        self.assertEqual(([layer["name"] for layer in sp["layers"]], sp["skipped"]), (["tex/a.png", "tex/d1.png"], ["tex/big.png"]))

    # ---- 11: the mod check said "loads" where the add-on does not, and the other way round
    def test_11_the_mod_check_agrees_with_the_addons_reader(self):
        mod = make_mod(self.dir / "local" / "f11_mod")
        self.api.export(go_spec("bilevel1"), str(mod))
        mp = mod / "nimby3d" / "manifest.json"
        raw = mp.read_bytes()
        doc = json.loads(raw)

        def check(data):
            mp.write_bytes(data if isinstance(data, bytes) else json.dumps(data).encode("utf-8"))
            try:
                v = self.api.validate_mod(str(mod))
                json.dumps(v, allow_nan=False)                        # (what the page gets is JSON it can read)
                return v
            finally:
                mp.write_bytes(raw)

        def swapped(old, new):
            self.assertIn(old, raw)
            return raw.replace(old, new)
        self.assertTrue(check(raw)["loads"])
        deep = cur = {}
        for _ in range(80):
            cur["a"] = {}
            cur = cur["a"]
        v = check(dict(doc, extra=deep))                              # the add-on's reader stops at 64 levels
        self.assertFalse(v["valid"])
        self.assertTrue("64" in v["problems"][0]["en"] and CJK.search(v["problems"][0]["zh"]), v["problems"])
        self.assertTrue(check(swapped(b'"metres"', b'"met\tres"'))["valid"])          # a raw TAB in a string: it takes that
        self.assertTrue(check(swapped(b'"schema": 2', b'"schema": 02'))["valid"])     # and reads 02 as 2
        v = check(swapped(b'"lod": 1,', b'"lod": 1e999,'))                            # (this used to raise OverflowError)
        self.assertFalse(v["valid"])
        self.assertIn("a variant without a level, a plain file name or a hash", v["log_lines"][0])
        v = check(swapped(b'"length_m": 25.91', b'"length_m": 1' + b"0" * 400))       # too large for a number: no vehicle's length
        self.assertFalse(v["valid"])
        self.assertIn("not used (a length_m that is no vehicle's)", v["log_lines"][0])
        self.assertIsNone(v["models"][0]["length_m"])
        # entries the add-on passes over do not stop it from using the others: warnings, not problems
        v = check(dict(doc, models=doc["models"] + [{"unit_id": "bicab1", "length_m": 25.91, "variants": {"a": 1}}, {"unit_id": "", "length_m": 1, "variants": []},
                                                    dict(doc["models"][0])]))
        self.assertTrue(v["valid"])
        self.assertEqual(v["problems"], [])
        self.assertEqual(len([w for w in v["warnings"] if "skipped" in w["en"]]), 2)
        self.assertEqual(len([w for w in v["warnings"] if "comes first" in w["en"]]), 1)
        self.assertTrue(is_pairs(v["warnings"]) and all(CJK.search(w["zh"]) for w in v["warnings"]))
        # the reader itself, as src/vehicle_models.h has it
        j = modcheck.addon_json
        self.assertEqual(j(b'{"a": 1, "a": 2}'), {"a": 1.0})                         # the first of two keys counts
        self.assertEqual(j(b"[01, .5, +3, 1.5e]"), [1.0, 0.5, 3.0, 1.5])
        # a number out of range: nothing when its exponent is negative, else without end (also one written small without an exponent)
        self.assertEqual(j(b"[1e999, -1e999, 1e-999, 0e999, 0." + b"0" * 400 + b"1]"), [math.inf, -math.inf, 0.0, 0.0, math.inf])
        self.assertEqual(j(b'"a\tb"'), "a\tb")
        # a device's name is told by the letters a to z alone, as the add-on tells it
        self.assertEqual([plain_name(n) for n in ("CONIN$.gov", "conin$.gov", "conın$.gov", "nul.gov", "a_lod0.gov")], [False, False, True, False, True])
        for wrong in (b'{"a": 1} x', b"[1 2]", b"[tru]", b"[1,]", b"\xef\xbb\xbf{}", b"", b"[" * 80 + b"]" * 80):
            with self.assertRaises(ValueError):
                j(wrong)
        # folders the add-on passes over: a name that starts with a dot, a junction
        dot = make_mod(self.dir / "local" / ".f11_hidden")
        c = self.api.export(go_spec("bilevel1"), str(dot))["check"]
        self.assertEqual((c["valid"], c["scanned_by_addon"], c["loads"]), (True, False, False))
        self.assertTrue(any("starts with a dot" in w["en"] for w in c["warnings"]))
        self.assertFalse({m["folder"]: m for m in self.api.list_mods()["mods"]}[str(dot)]["scanned_by_addon"])
        plain = {m["folder"]: m for m in self.api.list_mods()["mods"]}[str(mod)]
        self.assertEqual(plain["scanned_by_addon"], ADDON_SCANS_LOCAL_MODS)
        real = make_mod(self.dir / "f11_real")
        link = self.dir / "local" / "f11_link"
        if junction(real, link):
            try:
                v = self.api.validate_mod(str(link))
                self.assertFalse(v["scanned_by_addon"] or v["loads"])
                self.assertTrue(any("junction" in w["en"] for w in v["warnings"]))
            finally:
                os.rmdir(link)

    def test_11b_two_exports_at_once_keep_both_models(self):
        mod = make_mod(self.dir / "local" / "f11_race")
        both = threading.Barrier(2)
        real = self.api._commit

        def commit(*a, **k):
            # (were the manifest read and merged before the lock is taken, both exports would stand
            # here together, each with a manifest that lacks the other's model)
            try:
                both.wait(timeout=1.0)
            except threading.BrokenBarrierError:
                pass
            return real(*a, **k)
        results = {}

        def run(unit):
            try:
                results[unit] = self.api.export(go_spec(unit), str(mod))
            except Exception as ex:  # noqa: BLE001
                results[unit] = ex
        threads = [threading.Thread(target=run, args=(u,)) for u in ("bilevel1", "bicab1")]
        self.api._commit = commit
        try:
            for t in threads:
                t.start()
            for t in threads:
                t.join(120)
        finally:
            del self.api._commit
        for u in ("bilevel1", "bicab1"):
            self.assertIsInstance(results.get(u), dict, results.get(u))
        man = json.loads((mod / "nimby3d" / "manifest.json").read_text("utf-8"))
        self.assertEqual(sorted(m["unit_id"] for m in man["models"]), ["bicab1", "bilevel1"])
        v = self.api.validate_mod(str(mod))
        self.assertTrue(v["valid"] and all(m["used"] for m in v["models"]), v)

    # ---- 12: specs that validate but cannot be built; imports that do not validate
    def test_12_what_validates_can_be_built_and_what_is_imported_validates(self):
        from trainmodel.export import addon_refusals

        def first_error(sp):
            errors = S.validate(sp)["errors"]
            return errors[0]["path"] if errors else None
        sp = S.new_spec("emu")
        sp["window_frame"] = {"border": .005, "glass_inset": 0, "reveal": 0}
        self.assertEqual(first_error(sp), "window_frame.reveal")
        sp = S.new_spec("emu")
        sp["interior"]["ceiling_y"] = sp["interior"]["floor_y"]
        self.assertEqual(first_error(sp), "interior.ceiling_y")
        sp = S.new_spec("emu")
        sp["gangway"]["door"].update(height=0, width=0, thickness=0)
        self.assertEqual(first_error(sp), "gangway.door.height")
        sp = S.new_spec("emu")
        sp["logo"] = {"type": "go", "x": 0, "y": 2, "scale": 1e-9}
        self.assertEqual(first_error(sp), "logo.scale")
        sp = S.new_spec("emu")
        sp["interior"]["layout"] = "bilevel"
        sp["interior"]["bilevel"] = {"stairs_lower": {"count": 0}, "seat_z": "abc"}
        self.assertEqual(first_error(sp), "interior.bilevel.seat_z")
        # doors arranged on a body that had none get their height too
        loco = S.arrange(S.new_spec("locomotive", "carbody"), 2, None, None)
        self.assertEqual(len(loco["doors"]["centers"]), 2)
        self.assertLess(loco["doors"]["y0"], loco["doors"]["y1"])
        self.assertEqual(S.validate(loco)["errors"], [])
        out = generate(S.checked(loco))
        self.assertEqual(addon_refusals(out), [])
        self.assertTrue(all(st["triangles"] > 0 for st in out["stats"]))
        # what import_glb returns is a spec the check takes: a flat wagon, a coupler unit one metre long
        flat = self.glb("f12_flat.glb", nodes=[{"name": "deck", "mesh": 0}], meshes=[[box(0, -9, 9, 0.4, 1.25, -1.4, 1.4)]])
        sp = self.api.import_glb(str(flat), unit_id="flat", length=18, width=3)["spec"]
        self.assertEqual(sp["height"], 1.25)
        self.assertEqual(S.validate(sp)["errors"], [])
        small = self.glb("f12_coupler.glb", nodes=[{"name": "coupler", "mesh": 0}], meshes=[[box(0, -0.5, 0.5, 0.3, 0.9, -0.5, 0.5)]])
        for sizes, expected in (({}, (1.0, 1.0)), ({"length": 1.001, "width": 1.0}, (1.001, 1.0))):
            sp = self.api.import_glb(str(small), unit_id="Flexity_coupler", **sizes)["spec"]
            self.assertEqual((sp["length"], sp["width"]), expected)
            self.assertEqual(S.validate(sp)["errors"], [])
        mod = make_mod(self.dir / "local" / "f12_mod", "Flexity_coupler", "other", 1.001, 20)
        self.assertTrue(self.api.export(sp, str(mod))["check"]["valid"])
        gen = S.new_spec("coach")
        gen["length"] = 1.0
        self.assertEqual(first_error(gen), "length")                     # (a generated body keeps its range)
        # a file with nothing to draw is said so at import
        empty = self.dir / "f12_empty.glb"
        empty.write_bytes(raw_glb({"asset": {"version": "2.0"}, "scene": 0, "scenes": [{"nodes": [0]}], "nodes": [{"name": "Camera"}]}))
        with self.assertRaises(TrainsError) as cm:
            self.api.import_glb(str(empty))
        self.assertIn("nothing to draw", str(cm.exception))
        self.assertTrue(CJK.search(cm.exception.zh))
        # and should a build fail all the same, the page is told what it means
        real = T.build_model

        def broken(spec, lod):
            raise ValueError("degenerate normal")
        T.build_model = broken
        try:
            sp = S.new_spec("coach")
            sp["label"] = "f12 (not built before)"
            with self.assertRaises(TrainsError) as cm:
                self.api.preview(sp, 0)
        finally:
            T.build_model = real
        self.assertIn("a surface of the model has no area", str(cm.exception))
        self.assertTrue(CJK.search(cm.exception.zh))

    # ---- the add-on's limits (src/vehicle_models.h, rollingstock.h, addon.cpp): what it turns down is told here as it tells it
    def pack(self, name, models, where="local"):
        """A mod of that name with a manifest of these models: each a ready entry, or (unit id, length_m,
        {lod: the bytes of its GOV2 file})."""
        mod = self.dir / where / name
        nd = mod / "nimby3d"
        nd.mkdir(parents=True, exist_ok=True)
        entries, ids = [], []
        for k, m in enumerate(models):
            if not isinstance(m, tuple):
                entries.append(m)
                continue
            unit, length, lods = m
            variants = []
            for lod, data in lods.items():
                (nd / f"m{k}_lod{lod}.gov").write_bytes(data)
                variants.append({"lod": lod, "native_mesh": f"m{k}_lod{lod}.gov", "native_sha256": hashlib.sha256(data).hexdigest()})
            entries.append({"unit_id": unit, "length_m": length, "width_m": 3, "variants": variants})
            ids.append(unit)
        (mod / "mod.txt").write_text("[ModMeta]\nname=t\n" + "".join(f"[TrainUnit]\nid={u}\nlength=20\n" for u in dict.fromkeys(ids)), "utf-8")
        (nd / "manifest.json").write_bytes(json.dumps({"schema": 2, "native_format": "GOV2", "source_workshop_id": name, "models": entries}).encode("utf-8"))
        return mod

    def test_13_a_model_no_further_and_no_longer_than_the_addon_takes(self):
        from trainmodel.export import addon_refusals, level_refusal, TOO_FAR, NO_LENGTH, LONG_ID
        tri = [(0, 0, 0), (1, 0, 0), (0, 0, 1)]

        def read(parts):
            return gov.bake_stats(gov.decode(tiny_gov(parts)))

        def why(parts):
            with self.assertRaises(gov.GovError) as cm:
                gov.decode(tiny_gov(parts))
            return str(cm.exception)
        # the reader: a part no further than 500 m from the model's origin, a vertex no further from its part
        self.assertEqual(read([(-1, (500, -500, 500), tri)])["vertices"], 3)
        self.assertEqual(why([(-1, (500.001, 0, 0), tri)]), "a part too far from the model's origin")
        self.assertEqual(why([(-1, (0, 0, -501), tri)]), "a part too far from the model's origin")
        self.assertEqual(why([(-1, (300, 0, 0), None), (0, (250, 0, 0), tri)]), "a part too far from the model's origin")   # with its parents' places
        self.assertEqual(read([(-1, (400, 0, 0), None), (0, (-450, 0, 0), tri)])["reach_x"], 50.0)
        # (the places are added up as floats, as the add-on adds them: this sum is 500 to it)
        self.assertEqual(read([(-1, (250.00001525878906, 0, 0), None), (0, (250, 0, 0), tri)])["vertices"], 3)
        self.assertEqual(read([(-1, (0, 0, 0), [(0, 0, 0), (500, 0, 0), (0, 500, -500)])])["reach_x"], 500.0)
        self.assertEqual(why([(-1, (0, 0, 0), [(0, 0, 0), (500.5, 0, 0), (0, 0, 1)])]), "a vertex too far from the model's origin")
        self.assertEqual(why([(-1, (0, 0, 0), [(0, -501, 0), (1, 0, 0), (0, 0, 1)])]), "a vertex too far from the model's origin")
        self.assertEqual(why([(-1, (0, 0, 0), ([(0, 0, 0), (600, 0, 0), (0, 0, 1)], (0, 2, 0)))]), "a normal that is not of unit length")   # (asked first)
        # a level: no further along its length than twice the model's length_m (a vertex is measured
        # from its part and a part from the origin, so 300 m and 300 m more is read, and judged here)
        both = tiny_gov([(-1, (300, 0, 0), [(0, 0, 0), (300, 0, 0), (0, 0, 1)])])
        self.assertEqual(gov.bake_stats(gov.decode(both))["reach_x"], 600.0)
        self.assertIsNone(level_refusal(both, 300))
        self.assertEqual(level_refusal(both, 299.9), TOO_FAR)
        self.assertEqual(level_refusal(tiny_gov([(-1, (0, 0, 0), None)]), 20), "a level of detail is missing")
        self.assertEqual(level_refusal(both[:-1], 300), "buffer sizes out of range")
        # what the editor makes: the GO example stays well inside (it reaches half its length)
        for unit in GO_UNITS:
            out = generate(S.normalized(go_spec(unit)))
            self.assertEqual(addon_refusals(out), [])
            for v in out["entry"]["variants"]:
                reach = gov.bake_stats(gov.decode(out["files"][v["native_mesh"]]))["reach_x"] / out["entry"]["length_m"]
                self.assertTrue(0.49 < reach <= 0.5, (unit, v["lod"], reach))
        # ... and the entry itself is judged with its levels
        out = generate(S.checked(S.new_spec("coach")))
        out["entry"]["length_m"] = 0.05
        self.assertEqual(addon_refusals(out), [(None, NO_LENGTH)])
        out["entry"].update(length_m=4, unit_id="x" * 257)
        self.assertEqual([r for r in addon_refusals(out)][:2], [(None, LONG_ID), (0, TOO_FAR)])
        for reason in (NO_LENGTH, LONG_ID):
            said = T._refusal(None, reason)
            self.assertTrue(reason in said["en"] and CJK.search(said["zh"]), said)
        # through the page: a model of the player's own that is longer than four times the unit
        f, r = self.car("f13.glb")                                      # 20 m: it reaches 10 m
        mod = make_mod(self.dir / "local" / "f13_mod", "mycar", "other", 20, 20)
        self.assertTrue(self.api.export(r["spec"], str(mod))["check"]["valid"])
        before, kept = tree(mod), self.backups()
        short = dict(r["spec"], length=4.99)
        self.assertTrue(self.api.validate(short)["valid"])               # (a spec does not tell how far its file reaches)
        limits = self.api.preview(short, 0)["limits"]
        self.assertTrue(is_pairs(limits) and len(limits) == 3 and all(TOO_FAR in l["en"] and CJK.search(l["zh"]) for l in limits), limits)
        with self.assertRaises(TrainsError) as cm:
            self.api.export(short, str(mod))
        self.assertTrue("nothing was written" in str(cm.exception) and TOO_FAR in str(cm.exception) and CJK.search(cm.exception.zh))
        self.assertEqual(self.api.preview(dict(r["spec"], length=5), 0)["limits"], [])
        # ... or that was not made in metres
        big = copy.deepcopy(r["spec"])
        big["import"]["scale"] = 60
        limits = self.api.preview(big, 0)["limits"]
        self.assertTrue(all("a vertex too far from the model's origin" in l["en"] and "0.01" in l["en"] and CJK.search(l["zh"]) for l in limits) and len(limits) == 3, limits)
        with self.assertRaises(TrainsError) as cm:
            self.api.export(big, str(mod))
        self.assertIn("too far from the model's origin", str(cm.exception))
        moved = copy.deepcopy(r["spec"])
        moved["import"]["offset"] = [0, 0, 502]
        self.assertTrue(all("a part too far from the model's origin" in l["en"] for l in self.api.preview(moved, 0)["limits"]))
        moved["import"]["offset"] = [0, 0, 499]
        self.assertEqual(self.api.preview(moved, 0)["limits"], [])
        self.assertEqual((tree(mod), self.backups()), (before, kept))    # nothing of all that was written
        # a generated model: a detail further off than the add-on takes anything is an error of the spec,
        # one that makes the model too long is told by the model made
        gen = S.new_spec("coach")
        gen["unit_id"] = "mycar"
        gen["details"] = [{"type": "box", "center": [0, 600, 0], "size": [1, 1, 1], "paint": "primary"}]
        errors = self.api.validate(gen)["errors"]
        self.assertTrue(len(errors) == 1 and errors[0]["path"] == "details[0].center" and "-500 and 500" in errors[0]["en"] and CJK.search(errors[0]["zh"]), errors)
        gen["details"][0]["center"] = [130, 2, 0]
        self.assertTrue(self.api.validate(gen)["valid"])
        self.assertTrue(all(TOO_FAR in l["en"] for l in self.api.preview(gen, 0)["limits"]))
        with self.assertRaises(TrainsError):
            self.api.export(gen, str(mod))
        self.assertEqual(tree(mod), before)
        # a unit id of 64 characters is 256 bytes at most: the longest the add-on keeps
        gen["details"] = []
        gen["unit_id"] = "\U0001d538" * 64
        self.assertEqual((len(gen["unit_id"].encode("utf-8")), self.api.validate(gen)["valid"]), (256, True))

    def test_14_a_manifest_as_the_addon_reads_it_now(self):
        small = tiny_gov([(-1, (0, 0, 0), [(-10, 0, 0), (10, 0, 0), (0, 0, 1)])])           # it reaches 10 m
        lods = {0: small}
        # a length_m of 0.1 to 1000 m, and a model no further along it than twice that
        lengths = [0.05, 0.1, 4.99, 5, 1000, 1000.5]
        v = self.api.validate_mod(str(self.pack("f14_lengths", [(f"u{k}", n, lods) for k, n in enumerate(lengths)])))
        self.assertEqual([m["used"] for m in v["models"]], [False, False, False, True, True, False])
        self.assertEqual([m["why"] for m in v["models"]], ["a length_m that is no vehicle's", "m1_lod0.gov: the model reaches more than 2 times its length_m from its middle",
                                                           "m2_lod0.gov: the model reaches more than 2 times its length_m from its middle", "", "", "a length_m that is no vehicle's"])
        self.assertIn("f14_lengths/u0: not used (a length_m that is no vehicle's)", v["log_lines"])
        self.assertIn("f14_lengths/u2: not used (m2_lod0.gov: the model reaches more than 2 times its length_m from its middle)", v["log_lines"])
        self.assertIn("f14_lengths/u3: 1 levels, 1 / 0 / 0 triangles", v["log_lines"])
        self.assertTrue(v["valid"] and v["loads"])
        # one file for a level
        twice = {"unit_id": "a", "length_m": 20, "variants": [{"lod": 0, "native_mesh": "m1_lod0.gov", "native_sha256": hashlib.sha256(small).hexdigest()}] * 2}
        # a unit named again keeps the model read first: the first that is good
        wrong = {"unit_id": "b", "length_m": 20, "variants": [{"lod": 0, "native_mesh": "m1_lod0.gov", "native_sha256": "0" * 64}]}
        v = self.api.validate_mod(str(self.pack("f14_again", [twice, ("a", 20, lods), ("a", 30, lods), wrong, ("b", 20, lods), ("b", 20, lods),
                                                               ("é" * 128, 20, lods), ("é" * 128 + "x", 20, lods)])))
        self.assertEqual([(m["unit_id"][-1], m["used"]) for m in v["models"]], [("a", False), ("a", True), ("a", False), ("b", False), ("b", True), ("b", False), ("é", True), ("x", False)])
        self.assertEqual(v["models"][0]["why"], "a level of detail given twice")
        self.assertIn("f14_again/a: not used (a level of detail given twice)", v["log_lines"])
        self.assertEqual(v["log_lines"].count("f14_again/a: named again; the model read first is kept"), 1)
        self.assertEqual(v["log_lines"].count("f14_again/b: named again; the model read first is kept"), 1)
        self.assertEqual(len([w for w in v["warnings"] if "comes first" in w["en"]]), 2)
        skipped = [w for w in v["warnings"] if "skipped without a word" in w["en"]]
        self.assertTrue(len(skipped) == 1 and "256 bytes" in skipped[0]["en"] and "256" in skipped[0]["zh"], skipped)     # an id of 257 bytes
        self.assertFalse(any("x:" in line for line in v["log_lines"]))                       # (the add-on says nothing of it)
        self.assertTrue(v["valid"] and v["problems"] == [] and is_pairs(v["warnings"]))
        # the first 512 models of a manifest
        mod = self.pack("f14_many", [{}] * 511 + [("last", 20, lods)])
        self.assertTrue(self.api.validate_mod(str(mod))["valid"])
        mod = self.pack("f14_many", [{}] * 512 + [("last", 20, lods)])
        v = self.api.validate_mod(str(mod))
        self.assertEqual((v["valid"], len(v["models"])), (False, 512))
        self.assertIn("f14_many: more models than a manifest may name (512); the rest are not read", v["log_lines"])
        late = [w for w in v["warnings"] if "reads the first 512 only" in w["en"]]
        self.assertTrue(len(late) == 1 and "513 models" in late[0]["en"] and CJK.search(late[0]["zh"]), v["warnings"])
        self.assertEqual({m["folder"]: m for m in self.api.list_mods()["mods"]}[str(mod)]["units"][0]["has_model"], False)
        # a manifest of 1 MB at most
        mod = self.pack("f14_large", [("a", 20, lods)])
        mp = mod / "nimby3d" / "manifest.json"
        raw = mp.read_bytes()
        mp.write_bytes(raw + b" " * ((1 << 20) - len(raw)))
        self.assertTrue(self.api.validate_mod(str(mod))["valid"])
        self.assertIsNone(self.api.mod_info(str(mod))["problem"])
        mp.write_bytes(raw + b" " * ((1 << 20) + 1 - len(raw)))
        v = self.api.validate_mod(str(mod))
        self.assertEqual((v["valid"], v["models"], v["log_lines"]), (False, [], ["f14_large: manifest.json is larger than a manifest is (1 MB); not used"]))
        self.assertTrue(len(v["problems"]) == 1 and "larger than 1 MB" in v["problems"][0]["en"] and "1 MB" in v["problems"][0]["zh"] and CJK.search(v["problems"][0]["zh"]))
        info = self.api.mod_info(str(mod))
        self.assertTrue("larger than 1 MB" in info["problem"]["en"] and CJK.search(info["problem"]["zh"]) and info["models"] == [] and not info["units"][0]["has_model"])
        # what is counted over all the packs together is counted for the one: the least the add-on would refuse
        real = modcheck.LIBRARY_READ, modcheck.LIBRARY_KEPT
        mod = self.pack("f14_budget", [("a", 20, lods), ("b", 20, lods), ("c", 20, lods)])
        try:
            modcheck.LIBRARY_KEPT = 2 * (3 * modcheck.VERTEX_BYTES + 12)
            self.assertEqual([m["used"] for m in self.api.validate_mod(str(mod))["models"]], [True, True, False])
            modcheck.LIBRARY_KEPT = real[1]
            modcheck.LIBRARY_READ = (mod / "nimby3d" / "manifest.json").stat().st_size + len(small)
            v = self.api.validate_mod(str(mod))
            self.assertEqual([m["used"] for m in v["models"]], [True, False, False])
            self.assertIn("the packs read before it are as much as is read", v["models"][1]["why"])
        finally:
            modcheck.LIBRARY_READ, modcheck.LIBRARY_KEPT = real
        # an export is refused, with nothing written, when the add-on would not read what it adds
        kept_models = [{"unit_id": f"old{k}", "length_m": 20, "variants": []} for k in range(512)]
        mod = self.pack("f14_full", kept_models)
        (mod / "mod.txt").write_text(MOD_TXT.format(a="bilevel1", b="bicab1", la=25.91, lb=25.91), "utf-8")
        before, kept = tree(mod), self.backups()
        with self.assertRaises(TrainsError) as cm:
            self.api.export(go_spec("bilevel1"), str(mod))
        self.assertTrue("reads the first 512" in str(cm.exception) and "bilevel1" in str(cm.exception) and "Nothing was written" in str(cm.exception))
        self.assertTrue(CJK.search(cm.exception.zh) and "512" in cm.exception.zh)
        self.assertEqual((tree(mod), self.backups()), (before, kept))
        mod = self.pack("f14_room", kept_models[:511])
        (mod / "mod.txt").write_text(MOD_TXT.format(a="bilevel1", b="bicab1", la=25.91, lb=25.91), "utf-8")
        res = self.api.export(go_spec("bilevel1"), str(mod))
        self.assertTrue(res["check"]["valid"] and res["check"]["models"][511]["used"], res["check"]["warnings"])
        mod = self.pack("f14_heavy", [])
        (mod / "mod.txt").write_text(MOD_TXT.format(a="bilevel1", b="bicab1", la=25.91, lb=25.91), "utf-8")
        mp = mod / "nimby3d" / "manifest.json"
        mp.write_bytes(json.dumps(dict(json.loads(mp.read_bytes()), notes="x" * (1 << 20))).encode("utf-8"))
        before = tree(mod)
        with self.assertRaises(TrainsError) as cm:
            self.api.export(go_spec("bilevel1"), str(mod))
        self.assertTrue("no manifest larger than 1 MB" in str(cm.exception) and "Nothing was written" in str(cm.exception) and CJK.search(cm.exception.zh))
        self.assertEqual(tree(mod), before)

    def test_15_a_mod_txt_as_the_addon_keeps_it_now(self):
        def units(n, first=""):
            return first + "".join(f"[TrainUnit]\nid=u{k}\nlength=20\n" for k in range(n))
        # an id of 256 bytes at most, 4096 units in one list
        long_id = "é" * 128
        t = modcheck.parse_mod_txt(f"[TrainUnit]\nid={long_id}\nlength=20\n[TrainUnit]\nid={long_id}x\nlength=20\n" + units(4096))
        self.assertEqual(([u["id"] for u in t["units"][:2]], len(t["units"]), t["left_out"]), ([long_id, "u0"], 4096, {"units": 2, "compositions": 0}))
        # a length as the add-on reads it: kept in a float, and none where the number is past one
        t = modcheck.parse_mod_txt("".join(f"[TrainUnit]\nid=n{k}\nlength={n}\n" for k, n in enumerate(("+4", "25.91m", "1e-50", "3.2e38", "+-5", "inf", ".5"))))
        self.assertEqual([(u["id"], u["length"]) for u in t["units"]], [("n0", 4.0), ("n1", 25.91), ("n6", 0.5)])
        # a composition of 128 units in order at most, and at most 1000 of one
        def train(*compositions):
            return "[Train]\nid=t\n" + "".join(f"composition_{k}={c}\n" for k, c in enumerate(compositions))
        many = ",".join(["car"] * 128)
        t = modcheck.parse_mod_txt(train(f"id,name,{many}", f"id,name,{many},car", "id,name,head,car 1000 4 2000,tail", "id,name,head,car 1001,tail", "id,name,car 99999999999999999999"))
        self.assertEqual(t["left_out"], {"units": 0, "compositions": 3})
        # through the page: said, in both languages
        mod = make_mod(self.dir / "local" / "f15_mod")
        self.api.export(go_spec("bilevel1"), str(mod))
        text = (mod / "mod.txt").read_text("utf-8")
        (mod / "mod.txt").write_text(text + f"[TrainUnit]\nid={long_id}x\nlength=20\n" + train(f"id,name,{many},car"), "utf-8")
        v = self.api.validate_mod(str(mod))
        self.assertTrue(v["valid"] and v["loads"] and is_pairs(v["warnings"]))
        self.assertTrue(any("leaves out 1 [TrainUnit]s" in w["en"] and "256" in w["zh"] and CJK.search(w["zh"]) for w in v["warnings"]), v["warnings"])
        self.assertTrue(any("leaves out 1 composition(s)" in w["en"] and "128" in w["zh"] and CJK.search(w["zh"]) for w in v["warnings"]), v["warnings"])
        self.assertNotIn(long_id + "x", v["units"])
        # a mod.txt larger than 4 MB is not read by the add-on at all
        (mod / "mod.txt").write_text(text + "; " + "x" * (4 << 20) + "\n", "utf-8")
        t = modcheck.read_mod_txt(mod / "mod.txt")
        self.assertEqual((t["too_large"], t["units"], t["meta"]["name"]), (True, [], "Test mod"))
        v = self.api.validate_mod(str(mod))
        self.assertFalse(v["valid"] or v["loads"])
        self.assertTrue(any("mod.txt is larger than 4 MB" in p["en"] and CJK.search(p["zh"]) for p in v["problems"]), v["problems"])
        self.assertIn("larger than 4 MB", self.api.mod_info(str(mod))["problem"]["en"])
        res = self.api.export(go_spec("bilevel1"), str(mod))
        self.assertTrue(any("mod.txt is larger than 4 MB" in w["en"] for w in res["warnings"]) and not res["check"]["valid"])
        (mod / "mod.txt").write_text(text, "utf-8")
        self.assertTrue(self.api.validate_mod(str(mod))["loads"])

    def test_16_a_local_mod_with_the_name_of_a_workshop_folder_is_not_read(self):
        (self.dir / "workshop" / "777001").mkdir(parents=True)           # (with or without a mod.txt: the add-on has the name)
        twin = make_mod(self.dir / "local" / "777001")
        res = self.api.export(go_spec("bilevel1"), str(twin))
        c = res["check"]
        self.assertEqual((c["valid"], c["scanned_by_addon"], c["loads"], c["location"]), (True, False, False, "local"))
        said = [w for w in c["warnings"] if "has this folder's name" in w["en"]]
        self.assertTrue(len(said) == 1 and "does not read this local mod at all" in said[0]["en"] and CJK.search(said[0]["zh"]), c["warnings"])
        self.assertFalse({m["folder"]: m for m in self.api.list_mods()["mods"]}[str(twin)]["scanned_by_addon"])
        self.assertFalse(self.api.validate_mod(str(twin))["loads"])
        other = make_mod(self.dir / "local" / "777002")                  # a name of its own
        c = self.api.export(go_spec("bilevel1"), str(other))["check"]
        self.assertEqual((c["valid"], c["scanned_by_addon"], c["loads"]), (True, True, True))
        (self.dir / "workshop" / "777003").write_bytes(b"")              # a file of that name in the Workshop's folder is no mod
        third = make_mod(self.dir / "local" / "777003")
        self.assertTrue(self.api.export(go_spec("bilevel1"), str(third))["check"]["loads"])

    @unittest.skipUnless((DEPLOYED.parent / "mod.txt").is_file(), "the GO Workshop item is not installed here")
    def test_17_the_installed_go_pack_passes_the_check_as_it_is_now(self):
        item = DEPLOYED.parent
        c = modcheck.check_manifest(item, item.name)
        self.assertTrue(c["used"] and c["problems"] == [] and c["warnings"] == [], c)
        self.assertEqual(sorted(m["unit_id"] for m in c["models"] if m["used"]), sorted(GO_UNITS))
        for m in c["models"]:
            for lod in m["lods"]:
                reach = max(abs(lod["extent"]["x"][0]), abs(lod["extent"]["x"][1])) / m["length_m"]
                self.assertTrue(0.49 < reach <= 0.5, (m["unit_id"], lod["lod"], reach))
        t = modcheck.read_mod_txt(item / "mod.txt")
        self.assertEqual((t["too_large"], t["left_out"]), (False, {"units": 0, "compositions": 0}))

    # ---- the caveats
    def test_caveat_nimby3d_must_be_a_folder_of_the_mod_itself(self):
        mod = make_mod(self.dir / "local" / "c1_mod").resolve()
        self.assertFalse(T._plain_folder(mod, "nimby3d"))                # not there
        (mod / "nimby3d").mkdir()
        self.assertTrue(T._plain_folder(mod, "nimby3d"))
        mod2 = make_mod(self.dir / "local" / "c1_mod2").resolve()
        (mod2 / "nimby3d").write_text("a file", "utf-8")
        self.assertFalse(T._plain_folder(mod2, "nimby3d"))
        os.remove(mod2 / "nimby3d")
        elsewhere = self.dir / "c1_elsewhere"
        elsewhere.mkdir()
        if not junction(elsewhere, mod2 / "nimby3d"):
            self.skipTest("cannot make a junction here")
        real = T._is_reparse
        try:
            self.assertFalse(T._plain_folder(mod2, "nimby3d"))
            T._is_reparse = lambda p: False                              # (were the link not recognised as one:
            self.assertFalse(T._plain_folder(mod2, "nimby3d"))           # where it leads is still not the mod's own folder)
            with self.assertRaises(TrainsError) as cm:
                self.api.export(go_spec("bilevel1"), str(mod2))
            self.assertIn("not a plain folder", str(cm.exception))
            self.assertEqual(list(elsewhere.iterdir()), [])
        finally:
            T._is_reparse = real
            os.rmdir(mod2 / "nimby3d")

    def test_caveat_a_mod_inside_a_workshop_item_is_protected_too(self):
        item = make_mod(self.dir / "workshop" / "5550777", "u1", "u2", 20, 21)
        sub = make_mod(item / "extras")
        info = self.api.mod_info(str(sub))
        self.assertEqual((info["source"], info["protected"], info["scanned_by_addon"]), ("workshop", True, False))
        with self.assertRaises(TrainsError) as cm:
            self.api.export(go_spec("bilevel1"), str(sub))
        self.assertIn("inside a Steam Workshop item", str(cm.exception))
        self.assertIn("创意工坊", cm.exception.zh)
        self.assertFalse((sub / "nimby3d").exists())
        res = self.api.export(go_spec("bilevel1"), str(sub), allow_protected=True)
        c = res["check"]
        self.assertEqual((res["location"], c["valid"], c["scanned_by_addon"], c["loads"]), ("workshop", True, False, False))
        self.assertTrue(any("inside a Workshop item" in w["en"] for w in c["warnings"]))
        top = self.api.mod_info(str(item))                               # (the item itself is as before)
        self.assertEqual((top["source"], top["protected"], top["scanned_by_addon"]), ("workshop", True, True))

    def test_caveat_only_the_newest_backups_are_kept(self):
        mod = make_mod(self.dir / "local" / "c3_mod")
        self.api.export(go_spec("bilevel1"), str(mod))
        root = self.ctx.state_dir / "train_backups"
        if root.is_dir():
            shutil.rmtree(root)                                          # (those of the tests before this one)
        for k in range(25):
            d = root / f"20200101-0000{k:02d}_old"
            (d / "nimby3d").mkdir(parents=True)
            (d / "backup.json").write_text("{}", "utf-8")
        (root / "not_ours").mkdir()
        (root / "not_ours" / "keep.txt").write_text("x", "utf-8")
        (root / "20190101-000000_no_record").mkdir()
        (root / "20180101-000000_a_file").write_text("x", "utf-8")
        res = self.api.export(go_spec("bilevel1"), str(mod))             # (which makes a backup of its own)
        names = sorted(p.name for p in root.iterdir())
        ours = [n for n in names if (root / n / "backup.json").is_file()]
        self.assertEqual(len(ours), T.KEEP_BACKUPS)
        self.assertEqual(T.KEEP_BACKUPS, 20)
        self.assertEqual((ours[0], ours[-1]), ("20200101-000006_old", Path(res["backup"]).name))     # the six oldest went
        for n in ("not_ours", "20190101-000000_no_record", "20180101-000000_a_file"):
            self.assertIn(n, names)                                      # nothing else is ever taken away
        self.assertTrue((root / "not_ours" / "keep.txt").is_file())

    # ---- both languages
    def test_language_every_error_and_every_sentence_comes_in_both(self):
        self.assertIsNone(TrainsError("only English").zh)
        self.assertEqual((str(TrainsError("en", "中文")), TrainsError("en", "中文").zh, TrainsError("en", zh="中文").zh), ("en", "中文", "中文"))
        # every TrainsError made in trains.py and every GlbError of the importer is given both texts
        for file, name in ((MANAGER / "trains.py", "TrainsError"), (MANAGER / "trainmodel" / "glbimport.py", "GlbError")):
            made = [n for n in ast.walk(ast.parse(file.read_text("utf-8"))) if isinstance(n, ast.Call) and isinstance(n.func, ast.Name) and n.func.id == name]
            self.assertGreater(len(made), 20, file.name)
            for call in made:
                self.assertGreaterEqual(len(call.args) + len(call.keywords), 2, f"{file.name}:{call.lineno}: {name} without its Chinese text")
        mod = make_mod(self.dir / "local" / "lang_mod")
        ws = make_mod(self.dir / "workshop" / "5550009")
        (self.dir / "lang_list.json").write_text("[1, 2]", "utf-8")
        (self.dir / "lang_not.json").write_text("{not json", "utf-8")
        bad = go_spec("bilevel1")
        bad["doors"]["travel"] = 5
        nowhere = self.dir / "lang_nowhere"
        calls = {
            "no such example": lambda: self.api.load_example("nope"),
            "no such kind": lambda: self.api.new_spec("tram"),
            "a level that is not one": lambda: self.api.preview(go_spec("bilevel1"), 7),
            "a spec with errors": lambda: self.api.preview(bad, 0),
            "nothing to export": lambda: self.api.export([], str(mod)),
            "no folder chosen": lambda: self.api.export(go_spec("bilevel1"), ""),
            "a folder that is not there": lambda: self.api.export(go_spec("bilevel1"), str(nowhere)),
            "not a mod": lambda: self.api.export(go_spec("bilevel1"), str(self.dir)),
            "a Workshop item": lambda: self.api.export(go_spec("bilevel1"), str(ws)),
            "a spec with errors, exported": lambda: self.api.export(bad, str(mod)),
            "the same unit twice": lambda: self.api.export([go_spec("bilevel1"), go_spec("bilevel1")], str(mod)),
            "no such unit": lambda: self.api.unit_sprite(str(mod), "nope"),
            "not a mod, for its pictures": lambda: self.api.unit_sprite(str(self.dir), "x"),
            "no such GLB": lambda: self.api.import_glb(str(self.dir / "lang_none.glb")),
            "not a GLB": lambda: self.api.import_glb(str(self.dir / "lang_list.json")),
            "a spec that is no object": lambda: self.api.save_spec([1], str(self.dir / "x.train.json")),
            "no such folder to save in": lambda: self.api.save_spec(go_spec("bilevel1"), str(nowhere / "a.train.json")),
            "no such spec file": lambda: self.api.load_spec(str(self.dir / "lang_none.json")),
            "not JSON": lambda: self.api.load_spec(str(self.dir / "lang_not.json")),
            "not a spec": lambda: self.api.load_spec(str(self.dir / "lang_list.json")),
            "not a mod folder": lambda: self.api.mod_info(str(self.dir)),
            "not a folder": lambda: self.api.validate_mod(str(nowhere)),
        }
        for label, call in calls.items():
            with self.subTest(case=label):
                with self.assertRaises(TrainsError) as cm:
                    call()
                self.assertTrue(cm.exception.zh and CJK.search(cm.exception.zh), (str(cm.exception), cm.exception.zh))
                self.assertNotEqual(cm.exception.zh, str(cm.exception))
        # the sentences a result brings are pairs; the add-on's own log lines stay as the add-on writes them
        _, r = self.car("lang_door.glb", nodes=[{"name": "body", "mesh": 0}, {"name": "door_left_1", "mesh": 0, "extras": {"slide_axis": "x"}}])
        self.assertTrue(r["warnings"] and is_pairs(r["warnings"]))
        _, r = self.car("lang_details.glb", nodes=[{"name": "detail_body", "mesh": 0}])
        p = self.api.preview(r["spec"], 0)
        self.assertTrue(p["limits"] and is_pairs(p["limits"]) and is_pairs(p["warnings"]))
        res = self.api.export(go_spec("bilevel1"), str(mod), source_workshop_id="99999")
        self.assertTrue(res["warnings"] and is_pairs(res["warnings"]))
        self.assertTrue(res["check"]["problems"] and is_pairs(res["check"]["problems"]) and is_pairs(res["check"]["warnings"]))
        self.assertTrue(res["check"]["log_lines"] and all(isinstance(line, str) for line in res["check"]["log_lines"]))
        json.dumps([p, res], allow_nan=False)


if __name__ == "__main__":
    unittest.main(verbosity=2)
