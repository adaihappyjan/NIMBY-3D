"""Tests of the train editor: manager/trainmodel (specs -> GOV2) and manager/trains.py (the page's API).

    python tests/test_trains.py            (plain Python 3.10+, standard library only)

What they cover: spec validation; GOV2 written and read back with the Python port of the add-on's
reader (and the reader's refusals); the GO example reproducing the published GO reference pack byte
for byte; every new-spec kind building at every LOD; export into a fake mod folder and the
add-on-equivalent check; manifest merging, backups and stale files; refusals to write anywhere but
<mod>\\nimby3d. Everything is written under build\\fix_trains\\tests (made afresh each run).
"""
from __future__ import annotations

import base64
import copy
import hashlib
import json
import os
import shutil
import struct
import sys
import unittest
from pathlib import Path

sys.dont_write_bytecode = True
PROJECT = Path(__file__).resolve().parent.parent
MANAGER = PROJECT / "manager"
sys.path.insert(0, str(MANAGER))

from trainmodel import spec as S  # noqa: E402
from trainmodel import gov, modcheck, preview  # noqa: E402
from trainmodel.export import build_model, generate, gov_bytes, file_stem, plain_name  # noqa: E402
from trains import TrainsApi, TrainsError, ADDON_SCANS_LOCAL_MODS  # noqa: E402

EXAMPLE = MANAGER / "examples" / "go_train"
FIX = PROJECT / "build" / "fix_trains" / "tests"
# the GO reference pack as deployed (read only; the test that compares with it is skipped without it)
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
        self.assertTrue(any("source_workshop_id" in w for w in res["warnings"]))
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
        # the GLB copy goes when the model is exported again without it
        res2 = self.api.export(back, str(mod))
        self.assertIn("imported_coach_source_lod0.glb", res2["removed"])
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


if __name__ == "__main__":
    unittest.main(verbosity=2)
