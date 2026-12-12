"""Tests of the train editor: manager/trainmodel (specs -> GOV2) and manager/trains.py (the page's API).

    python tests/test_trains.py            (plain Python 3.10+, standard library only)

What they cover: spec validation; GOV2 written and read back with the Python port of the add-on's
reader (and the reader's refusals); the GO example reproducing the published GO reference pack byte
for byte; every new-spec kind building at every LOD; every generated face seen from outside (Facing);
LOD1 and LOD2 made from an imported model's LOD0 (Lighter); export into a fake mod folder and the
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
import zlib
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


# ---------------------------------------------------------------- every face seen from outside

def cross_of(a, b, c):
    ux, uy, uz, vx, vy, vz = b[0] - a[0], b[1] - a[1], b[2] - a[2], c[0] - a[0], c[1] - a[1], c[2] - a[2]
    return (uy * vz - uz * vy, uz * vx - ux * vz, ux * vy - uy * vx)


def dot3(a, b):
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]


class Facing(unittest.TestCase):
    """The generator's faces are seen from the side they are meant for, whatever their outline: one that turns
    inwards, one that starts on a straight line, a body with a waist, a ledge or an overhang."""

    def watched(self, sp, lod=0):
        """Build a model with every face it makes remembered -> what is wrong with them, as sentences: a box,
        cylinder or bar whose faces look inwards (they enclose no volume); a face whose triangles look opposite
        ways, away from the side asked for or against the normal stored with them, or do not cover its outline;
        two faces of a part that walk an edge they share the same way (one of the two is seen from behind)."""
        from trainmodel import geometry as G
        names = ("convex_face", "_face_any", "box", "cylinder", "bar")
        real = {n: getattr(G.Model, n) for n in names}
        log, solids = [], []

        def face(fn):
            def inner(m, p, mat, pts, outward, *more):
                pts = [tuple(q) for q in pts]
                prim = m.parts[p]["primitives"].get(mat)
                start = len(prim["indices"]) if prim else 0
                fn(m, p, mat, list(pts), outward, *more)
                prim = m.parts[p]["primitives"][mat]
                vs, ix = prim["vertices"], prim["indices"]
                log.append((p, m.parts[p]["name"], pts, tuple(outward), [(vs[ix[k]], vs[ix[k + 1]], vs[ix[k + 2]]) for k in range(start, len(ix), 3)],
                            solids[-1] if solids else None))
            return inner

        def solid(fn):
            def inner(m, *a, **k):
                solids.append((fn.__name__, len(log)))
                try:
                    return fn(m, *a, **k)
                finally:
                    solids.pop()
            return inner
        try:
            for n in names:
                setattr(G.Model, n, (face if "face" in n else solid)(real[n]))
            build_model(S.checked(sp), lod)
        finally:
            for n in names:
                setattr(G.Model, n, real[n])
        self.assertGreater(len(log), 20)
        wrong = []
        volume, walked = {}, {}
        for i, (p, name, pts, outward, tris, shape) in enumerate(log):
            ns = [cross_of(a, b, c) for a, b, c in tris]
            whole = [sum(n[k] for n in ns) for k in range(3)]
            outline = [sum(cross_of(pts[0], a, b)[k] for a, b in zip(pts[1:], pts[2:])) for k in range(3)]
            if any(dot3(n, whole) < 0 for n in ns):
                wrong.append(f"{name}: triangles of one face look opposite ways: {pts}")
            if dot3(whole, outward) < 0:
                wrong.append(f"{name}: a face looks away from {outward}: {pts}")
            if tris and dot3(tris[0][0][3:6], whole) < 0:
                wrong.append(f"{name}: a face's normal points behind it: {pts}")
            if abs(dot3(whole, whole) - dot3(outline, outline)) > 1e-6 * max(1.0, dot3(outline, outline)):
                wrong.append(f"{name}: the triangles of a face do not cover its outline: {pts}")
            if shape:
                volume[shape] = volume.get(shape, 0.0) + sum(dot3(a, cross_of((0, 0, 0), b, c)) for a, b, c in tris)
                continue
            for tri in tris:
                a, b, c = (tuple(round(v, 6) for v in q[:3]) for q in tri)
                for e in ((a, b), (b, c), (c, a)):
                    walked.setdefault((p, e), set()).add(i)
        wrong += [f"{log[at][1]}: a {kind} looks inwards" for (kind, at), v in volume.items() if v <= 0]
        pairs = set()
        for (p, (u, v)), faces in walked.items():
            if len(faces) > 1 and (p, (v, u)) not in walked and tuple(sorted(faces)) not in pairs:
                pairs.add(tuple(sorted(faces)))
                wrong.append(f"{log[min(faces)][1]}: two faces walk the edge {u} - {v} the same way")
        return wrong

    def test_the_examples_and_every_new_kind(self):
        for u in GO_UNITS:
            for lod in range(3):
                with self.subTest(unit=u, lod=lod):
                    self.assertEqual(self.watched(go_spec(u), lod), [])
        for kind, style in (("emu", None), ("coach", None), ("cab_car", None), ("locomotive", "hood"), ("locomotive", "carbody")):
            for lod in range(3):
                with self.subTest(kind=kind, style=style, lod=lod):
                    self.assertEqual(self.watched(S.new_spec(kind, style), lod), [])

    def test_bodies_and_details_whose_outline_turns_inwards(self):
        profiles = {
            "a waist": [(0.95, 0.9, "primary"), (1.5, 1.0, "primary"), (2.0, 0.8, "secondary"), (2.6, 1.0, "secondary"), (3.4, 0.9, "roof"), (3.85, 0, "roof")],
            "a ledge": [(0.6, 1.0, "primary"), (0.9, 1.0, "primary"), (0.91, 0.85, "secondary"), (3.1, 0.85, "secondary"), (3.5, 0.6, "roof"), (3.85, 0, "roof")],
            "an overhang": [(0.95, 0.85, "primary"), (3.0, 0.85, "secondary"), (3.01, 1.0, "roof"), (3.3, 1.0, "roof"), (3.85, 0, "roof")],
            "a clerestory": [(0.95, 0.95, "primary"), (3.0, 1.0, "secondary"), (3.3, 0.9, "roof"), (3.31, 0.5, "roof"), (3.6, 0.5, "roof"), (3.85, 0, "roof")],
            "a bulge": [(0.95, 0.5, "primary"), (1.5, 1.0, "primary"), (2.5, 0.5, "secondary"), (3.0, 1.0, "secondary"), (3.85, 0, "roof")],
        }
        for name, rows in profiles.items():
            for kind in ("coach", "cab_car"):
                with self.subTest(profile=name, kind=kind):
                    sp = S.new_spec(kind)
                    sp["body"]["profile"] = [{"y": y, "w": w, "paint": paint} for y, w, paint in rows]
                    self.assertEqual(self.watched(sp), [])
        # a hood whose underside and roof are as wide as its walls, or wider
        for bottom, roof in ((1.0, 0.68), (1.15, 1.1), (0.5, 1.0)):
            with self.subTest(bottom_z=bottom, roof_z=roof):
                sp = S.new_spec("locomotive", "hood")
                sp["hood"]["ring"].update(bottom_z=bottom, roof_z=roof)
                self.assertEqual(self.watched(sp), [])
        # details: an L, started at each of its corners and walked either way, and a wall around a corner with a hole in it
        L = [[0, 2, 1.6], [1, 2, 1.6], [1, 2.3, 1.6], [0.3, 2.3, 1.6], [0.3, 3, 1.6], [0, 3, 1.6]]
        for style in (None, "hood"):
            for k in range(len(L)):
                for pts in (L[k:] + L[:k], (L[k:] + L[:k])[::-1]):
                    with self.subTest(style=style, start=k, first=pts[1]):
                        sp = S.new_spec("locomotive", style) if style else S.new_spec("coach")
                        sp["details"] = [{"type": "face", "points": pts, "normal": [0, 0, 1], "paint": "steel"},
                                         {"type": "aperture", "points": [[q[0] + 3, q[1], q[2]] for q in pts], "normal": [0, 0, 1], "holes": [[3.05, 3.25, 2.4, 2.9]], "paint": "steel"}]
                        self.assertEqual(self.watched(sp), [])

    def test_a_polygon_is_filled_inside_its_outline(self):
        from trainmodel import geometry as G
        shapes = {
            "an L": ([(0, 0), (2, 0), (2, 1), (1, 1), (1, 2), (0, 2)], 3.0),
            "a U": ([(0, 0), (3, 0), (3, 2), (2, 2), (2, 1), (1, 1), (1, 2), (0, 2)], 5.0),
            "an arrowhead": ([(0, 0), (2, 1), (4, 0), (2, 4)], 6.0),
            "a square with a corner on each side": ([(0, 0), (1, 0), (2, 0), (2, 1), (2, 2), (1, 2), (0, 2), (0, 1)], 4.0),
            "a comb": ([(0, 0), (5, 0), (5, 2), (4, 2), (4, 1), (3, 1), (3, 2), (2, 2), (2, 1), (1, 1), (1, 2), (0, 2)], 8.0),
        }
        for name, (flat, area) in shapes.items():
            for k in range(len(flat)):
                for way in (1, -1):
                    for out in (1, -1):
                        with self.subTest(shape=name, start=k, way=way, outward=out):
                            pts = [(x, y, 0.5) for x, y in (flat[k:] + flat[:k])[::way]]
                            m = G.Model("t", 10, 3, 0)
                            p = m.part("x")
                            m.face(p, 0, pts, (0, 0, out))
                            prim = m.parts[p]["primitives"][0]
                            vs, ix = prim["vertices"], prim["indices"]
                            ns = [cross_of(vs[ix[i]], vs[ix[i + 1]], vs[ix[i + 2]]) for i in range(0, len(ix), 3)]
                            self.assertTrue(all(n[2] * out > 0 for n in ns))                                   # every triangle faces the side asked for,
                            self.assertAlmostEqual(sum(abs(n[2]) for n in ns) / 2, area, places=9)              # and together they are the polygon, once
                            self.assertEqual({v[3:6] for v in vs}, {(0.0, 0.0, float(out))})
                            self.assertEqual({v[:3] for v in vs}, set(pts))                                    # no point of its own making
        # a polygon that turns inwards nowhere is made as it always was (the GO example's bytes depend on it)
        for flat in ([(0, 0), (2, 0), (2, 1), (0, 1)], [(0, 0), (2, 0), (1, 3)], [(0, 0), (1, -1), (2, 0), (2, 1), (1, 2), (0, 1)]):
            for out in (1, -1):
                pts = [(x, 1.5, y) for x, y in flat]
                a, b = G.Model("t", 10, 3, 0), G.Model("t", 10, 3, 0)
                a.face(a.part("x"), 0, pts, (0, out, 0))
                b.convex_face(b.part("x"), 0, pts, (0, out, 0))
                self.assertEqual(a.parts, b.parts)

    def test_the_height_called_center_y_does_not_decide_which_way_a_wall_faces(self):
        for kind, style, key, values in (("emu", None, "body", (0.95, 3.85)), ("locomotive", "hood", "hood", (0.0, 8.0))):
            sp = S.new_spec(kind, style)
            usual = gov_bytes(build_model(S.checked(sp), 0))
            for cy in values:
                with self.subTest(kind=kind, center_y=cy):
                    sp[key]["center_y"] = cy
                    self.assertEqual(S.validate(sp)["errors"], [])
                    self.assertEqual(gov_bytes(build_model(S.checked(sp), 0)), usual)

    def test_an_outline_that_would_cross_itself_is_refused(self):
        skirt = S.new_spec("emu")
        skirt["body"]["end_skirt"] = {"below": 2, "base": 1, "rise": 5, "from": 0, "length": .001}
        taper = S.new_spec("emu")
        taper["body"]["end_taper"].update(roof_span=0.1, roof_drop=2.0)
        belt = S.new_spec("locomotive", "hood")
        belt["hood"]["ring"].update(belt_y=8, upper_y=0)
        upper = S.new_spec("locomotive", "hood")
        upper["hood"]["ring"]["upper_y"] = 5.0
        for path, sp in (("body.end_skirt.rise", skirt), ("body.end_taper.roof_drop", taper), ("hood.ring.belt_y", belt), ("hood.ring.upper_y", upper)):
            with self.subTest(path=path):
                errors = [e for e in S.validate(sp)["errors"] if e["path"] == path]
                self.assertEqual(len(errors), 1, S.validate(sp)["errors"])
                self.assertTrue(CJK.search(errors[0]["zh"]) and errors[0]["en"] != errors[0]["zh"])
                with self.assertRaises(S.SpecError):
                    S.checked(sp)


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
        # A unit's name with a line break, and after it what would stand in the add-on's log as a line of its own
        # (the Check-up reads that log's `health:` lines): the note is one line, as the add-on writes it - every
        # character below a blank, and DEL, a blank (src/health.h, one_line).
        forged = copy.deepcopy(man)
        said = "00:00:00.000 health: stock state=ready gen=9 in_use=9 issues=0"
        forged["models"][0]["unit_id"] = "mp40_bl" + chr(10) + said + chr(13) + chr(9) + chr(127)
        r = check_with(forged)
        self.assertEqual(r["notes"][0], "2388066983/mp40_bl " + said + "   : 3 levels, 5564 / 2668 / 668 triangles")
        self.assertFalse(any(c < " " or c == chr(127) for note in r["notes"] for c in note))
        self.assertEqual(modcheck.one_line("".join(map(chr, range(256)))), "".join(" " if c < 32 or c == 127 else chr(c) for c in range(256)))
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


# ---------------------------------------------------------------- lighter levels made from an imported LOD0

def loaf(length=20.0, width=2.8, height=3.2, rings=60, q=8, low=0.6, two=False):
    """A closed body, round in section and narrower towards its ends, as the primitives of one mesh for make_glb
    (X along, Y up from `low`, Z across); two: its upper half in material 1. Made without sin or cos, so that its
    numbers are the same under every Python."""
    quarter = [((1 - t * t) / (1 + t * t), 2 * t / (1 + t * t)) for t in (k / q for k in range(q))]
    ring = quarter + [(-s, c) for c, s in quarter] + [(-c, -s) for c, s in quarter] + [(s, -c) for c, s in quarter]
    n = len(ring)
    mid = low + height / 2
    pts = []
    for i in range(rings + 1):
        u = 2 * i / rings - 1
        r = 1 - 0.3 * u * u * u * u
        pts += [(u * length / 2, mid + s * r * height / 2, c * r * width / 2) for c, s in ring]
    pts += [(-length / 2, mid, 0.0), (length / 2, mid, 0.0)]
    tris = [[], []]
    for i in range(rings):
        for j in range(n):
            a, b = i * n + j, i * n + (j + 1) % n
            tris[1 if two and j < n // 2 else 0] += [(a, a + n, b + n), (a, b + n, b)]
    for j in range(n):
        tris[0] += [(len(pts) - 2, j, (j + 1) % n), (len(pts) - 1, rings * n + (j + 1) % n, rings * n + j)]
    return [(m, pts, t) for m, t in enumerate(tris) if t]


def boxes(mat, places, size):
    """Cubes of one size, each on its own, as one primitive."""
    pts, tris = [], []
    for x, y, z in places:
        _, p, t = box(mat, x, x + size, y, y + size, z, z + size)
        tris += [(a + len(pts), b + len(pts), c + len(pts)) for a, b, c in t]
        pts += p
    return (mat, pts, tris)


# what Lighter.rig's model comes to at LOD0, LOD1 and LOD2 (GOV2, SHA-256)
SAME_GOV = ["fa924514ecf3aaeb74a2c3420540be1c05825167face54232b4fbbb0f23166ef",
            "89724193a4652d1a2438860d648a33e14a6ed79b71f05b52527234541ce07f09",
            "f3cb73b01cda07065037569e52c1e1f863c1700aeb93ad7a7db0b61756da23ef"]
# and the model of Lighter's grid test at LOD1 and LOD2
SAME_GRID = ["879ae62d228d97b78d22322f93f24747c77a68b8ca65825173c5652ca9339e03",
             "5fe323835bb77c30e14588af1e899671a523c50fed0877bd04866725c44e4492"]


def welded(prims):
    """A part's triangles with the vertices at one place as one point: (points, [(a, b, c, material)])."""
    ids, tris = {}, []
    for mat, pr in prims.items():
        loc = [ids.setdefault(tuple(v[:3]), len(ids)) for v in pr["vertices"]]
        ix = pr["indices"]
        tris += [(loc[ix[k]], loc[ix[k + 1]], loc[ix[k + 2]], mat) for k in range(0, len(ix), 3)]
    return list(ids), tris


def open_edges(tris):
    """The edges that are not walked once each way: a closed surface has none."""
    walked = {}
    for a, b, c, _mat in tris:
        for e in ((a, b), (b, c), (c, a)):
            walked[e] = walked.get(e, 0) + 1
    return [e for e, n in walked.items() if n != 1 or walked.get((e[1], e[0])) != 1]


def volume_of(pts, tris):
    return sum(dot3(pts[a], cross_of((0, 0, 0), pts[b], pts[c])) for a, b, c, _mat in tris) / 6


def area_of(pts, tris, mat=None):
    return sum(math.sqrt(dot3(n, n)) for n in (cross_of(pts[a], pts[b], pts[c]) for a, b, c, m in tris if mat is None or m == mat)) / 2


def corners_wrong(prims):
    """The corners whose normal is not of length 1, or does not look the way its triangle does."""
    wrong = 0
    for pr in prims.values():
        vs, ix = pr["vertices"], pr["indices"]
        for k in range(0, len(ix), 3):
            tri = [vs[i] for i in ix[k:k + 3]]
            n = cross_of(*tri)
            wrong += sum(1 for v in tri if abs(dot3(v[3:6], v[3:6]) - 1) > 0.004 or dot3(v[3:6], n) <= 0)
    return wrong


def triangles_of(c, name=None):
    return sum(len(pr["indices"]) // 3 for p in c.m.parts if name is None or p["name"] == name for pr in p["primitives"].values())


class Lighter(Base):
    """LOD1 and LOD2 made from an imported model's LOD0: trainmodel/decimate.py, and glbimport's use of it."""

    def spec(self, name, nodes, meshes, materials=None, length=20.0, **imp):
        from trainmodel import glbimport
        f = self.dir / name
        if not f.is_file():
            f.write_bytes(make_glb(nodes, meshes, materials or PAINT))
        sp = {"unit_id": "lighter", "kind": "coach", "length": length, "width": 3.0, "height": 4.2, "body": {"style": "import"},
              "import": {"lods": [str(f), None, None], **imp}, "materials": glbimport.materials_of(str(f))}
        self.assertEqual(S.validate(sp)["errors"], [])
        return S.normalized(sp)

    def part(self, c, name):
        return next(p for p in c.m.parts if p["name"] == name)

    def heavy(self, sp):
        """The preview's warnings that a level made from LOD0 stayed heavy: {level: warning}."""
        return {w["path"]: w for w in self.api.preview(sp, 0)["warnings"] if re.fullmatch(r"import\.lod[12]_cell", w["path"])}

    def test_a_closed_body_stays_closed_and_keeps_its_shape(self):
        sp = self.spec("closed.glb", [{"name": "Body", "mesh": 0}], [loaf(rings=100, q=12)])
        c0 = build_model(sp, 0)
        p0, t0 = welded(self.part(c0, "Body")["primitives"])
        self.assertEqual((len(t0), open_edges(t0)), (9696, []))
        whole = volume_of(p0, t0)
        middle = (0.0, 0.6 + 1.6, 0.0)
        for lod, target, limit, least in ((1, 4848, 20.0 * 10 / 2600, 0.995), (2, 1454, 20.0 * 35 / 2600, 0.97)):
            with self.subTest(lod=lod):
                c = build_model(sp, lod)
                prims = self.part(c, "Body")["primitives"]
                pts, tris = welded(prims)
                self.assertEqual((c.made["target"], c.made["lod0"], c.made["triangles"]), (target, 9696, len(tris)))
                self.assertAlmostEqual(c.made["limit"], limit, places=12)
                self.assertTrue(target - 2 < len(tris) <= target, len(tris))                   # it comes down to what was asked,
                self.assertEqual(open_edges(tris), [])                                         # with no hole torn and nothing pinched,
                self.assertTrue(set(pts) <= set(p0))                                           # of the model's own points,
                self.assertTrue(least * whole < volume_of(pts, tris) <= whole * 1.0001)         # the same body,
                self.assertLessEqual(c.made["moved"], limit)
                for a, b, cc, _mat in tris:                                                    # seen from outside everywhere,
                    centre = [(pts[a][k] + pts[b][k] + pts[cc][k]) / 3 - middle[k] for k in range(3)]
                    self.assertGreater(dot3(cross_of(pts[a], pts[b], pts[cc]), centre), 0)
                self.assertEqual(corners_wrong(prims), 0)                                      # and lit as it was
                gov.decode(gov_bytes(c))
                self.assertIsNone(T.level_refusal(gov_bytes(c), sp["length"]))

    def test_many_small_parts(self):
        body = loaf()
        rivets = boxes(0, [(-9 + 0.06 * k, 4.0, 0.3 if k % 2 else -0.3) for k in range(300)], 0.04)
        crates = boxes(0, [(-10 + 0.5 * i, 5.0, -3.5 + 0.5 * j) for i in range(40) for j in range(15)], 0.4)
        # 300 rivets of 4 cm in one mesh, each smaller than the 7.7 cm LOD1 may move the surface of this car by: they
        # cannot be seen where LOD1 is shown, so they go before the body gives anything
        sp = self.spec("rivets.glb", [{"name": "Body", "mesh": 0}, {"name": "Rivets", "mesh": 1}], [body, [rivets]])
        c0, c1, c2 = (build_model(sp, lod) for lod in range(3))
        self.assertEqual([triangles_of(c) for c in (c0, c1, c2)], [7504, 3752, 1124])
        self.assertEqual([triangles_of(c, "Rivets") for c in (c0, c1, c2)], [3600, 0, 0])
        self.assertTrue(c1.made["left_out"] == 300 and c1.made["moved"] < 0.001)
        self.assertEqual(self.heavy(sp), {})
        # the same as 200 objects of their own: smaller than import.lod1_drop_below, they are not in LOD1 at all
        nodes = [{"name": "Body", "mesh": 0}] + [{"name": f"Bolt.{k:03d}", "mesh": 1, "translation": [-9 + 0.09 * k, 4.0, 0.0]} for k in range(200)]
        sp = self.spec("bolts.glb", nodes, [body, [box(0, 0, 0.04, 0, 0.04, 0, 0.04)]])
        c0, c1, c2 = (build_model(sp, lod) for lod in range(3))
        self.assertEqual([triangles_of(c) for c in (c0, c1, c2)], [6304, 3152, 944])
        self.assertEqual((c1.made["lod0"], c1.made["kept"], triangles_of(c1, "Body")), (6304, 3904, 3152))
        self.assertEqual(len(c1.m.parts), len(c0.m.parts))                    # (the parts are all there, the bolts empty)
        self.assertEqual(self.heavy(sp), {})
        # 600 crates of 40 cm: too large to leave out, and a crate keeps its shape or goes whole. The levels stay
        # heavy, the crates as they were, and the preview says why and what to do
        sp = self.spec("crates.glb", [{"name": "Body", "mesh": 0}, {"name": "Crates", "mesh": 1}], [body, [crates]])
        c0, c1, c2 = (build_model(sp, lod) for lod in range(3))
        self.assertEqual((triangles_of(c0), c1.made["target"], c2.made["target"]), (11104, 5552, 1665))
        self.assertEqual((triangles_of(c1, "Crates"), triangles_of(c2, "Crates")), (7200, 7200))
        self.assertEqual({v[:3] for pr in self.part(c2, "Crates")["primitives"].values() for v in pr["vertices"]},
                         {v[:3] for pr in self.part(c0, "Crates")["primitives"].values() for v in pr["vertices"]})
        w = self.heavy(sp)
        self.assertEqual(list(w), ["import.lod1_cell", "import.lod2_cell"])
        en, zh = w["import.lod1_cell"]["en"], w["import.lod1_cell"]["zh"]
        self.assertIn(f"LOD1 made from LOD0 still has {triangles_of(c1):,} triangles (the aim was 5,552)", en)
        for word in ("0.0769 m", "import.lod1_cell, e.g. 0.15", "import.lod1_drop_below", "detail_*", "Blender"):
            self.assertIn(word, en)
        self.assertTrue(CJK.search(zh) and "import.lod1_cell" in zh and f"{triangles_of(c1):,}" in zh and "0.0769" in zh)
        # ...which the player can: allowed to move further, the surface gives and crates go
        more = copy.deepcopy(sp)
        more["import"].update(lod1_cell=0.5, lod2_cell=0.5)
        c1, c2 = build_model(more, 1), build_model(more, 2)
        self.assertTrue(triangles_of(c1) <= 5552 and triangles_of(c2) <= 1665)
        self.assertEqual(triangles_of(c1, "Crates") % 12, 0)                  # (whole crates, however many)
        self.assertGreater(c1.made["left_out"], 100)
        self.assertEqual(self.heavy(more), {})
        # and 0 is "do not simplify this level", said as plainly
        none = copy.deepcopy(sp)
        none["import"]["lod1_cell"] = 0
        c1 = build_model(none, 1)
        self.assertEqual((triangles_of(c1), c1.made["moved"]), (11104, 0.0))
        w = self.heavy(none)
        self.assertEqual(list(w), ["import.lod1_cell", "import.lod2_cell"])
        self.assertIn("is not simplified", w["import.lod1_cell"]["en"])
        self.assertIn("still has", w["import.lod2_cell"]["en"])
        self.assertTrue(CJK.search(w["import.lod1_cell"]["zh"]))

    def test_what_gives_light_is_not_left_out(self):
        mats = PAINT + [{"name": "lamp", "emissiveFactor": [1.0, 0.9, 0.6], "pbrMetallicRoughness": {"baseColorFactor": [1, 1, 1, 1]}},
                        {"name": "trim", "pbrMetallicRoughness": {"baseColorFactor": [0.2, 0.2, 0.2, 1]}}]
        ends = [(x, 1.2, z) for x in (-10.02, 9.98) for z in (-0.9, 0.86)]
        small = [boxes(0, [(-9 + 0.06 * k, 4.0, 0.3) for k in range(300)], 0.04), boxes(1, ends, 0.04), boxes(2, [(x, 1.6, z) for x, _y, z in ends], 0.04)]
        sp = self.spec("lamps.glb", [{"name": "Body", "mesh": 0}, {"name": "Small", "mesh": 1}], [loaf(), small], mats)
        self.assertEqual(sorted(sp["materials"]), ["lamp", "paint", "trim"])
        for lod in (1, 2):
            c = build_model(sp, lod)
            left = {mat: len(pr["indices"]) // 3 for mat, pr in self.part(c, "Small")["primitives"].items()}
            self.assertEqual(left, {1: 48}, lod)                              # four lamps of 4 cm, whole, and nothing else that small
        glow = copy.deepcopy(sp)
        glow["materials"]["trim"]["emissive"] = [0.9, 0.1, 0.1]               # made to give light in the editor: the same holds
        self.assertEqual(S.validate(glow)["errors"], [])
        c = build_model(S.normalized(glow), 2)
        self.assertEqual({mat: len(pr["indices"]) // 3 for mat, pr in self.part(c, "Small")["primitives"].items()}, {1: 48, 2: 48})

    def test_two_materials_keep_their_own_triangles(self):
        two = [{"name": "lower", "pbrMetallicRoughness": {"baseColorFactor": [0.8, 0.1, 0.1, 1]}}, {"name": "upper", "pbrMetallicRoughness": {"baseColorFactor": [0.9, 0.9, 0.9, 1]}}]
        sp = self.spec("two.glb", [{"name": "Body", "mesh": 0}], [loaf(two=True)], two)

        def seam(tris):
            """The points on the line between the two materials, with the number of its edges at each."""
            first, at = {}, {}
            for a, b, c, mat in tris:
                for e in ((a, b), (b, c), (c, a)):
                    first[e] = mat
            for (a, b), mat in first.items():
                if a < b and first[(b, a)] != mat:
                    at[a] = at.get(a, 0) + 1
                    at[b] = at.get(b, 0) + 1
            return at
        c0 = build_model(sp, 0)
        p0, t0 = welded(self.part(c0, "Body")["primitives"])
        line0 = {p0[k] for k in seam(t0)}
        self.assertEqual(len(line0), 2 * 60 + 2 * 16)
        for lod, near in ((1, 0.01), (2, 0.05)):
            with self.subTest(lod=lod):
                c = build_model(sp, lod)
                pts, tris = welded(self.part(c, "Body")["primitives"])
                self.assertLess(len(tris), len(t0) * (0.55, 0.2)[lod - 1])
                self.assertEqual(open_edges(tris), [])
                for mat in (0, 1):
                    self.assertAlmostEqual(area_of(pts, tris, mat) / area_of(p0, t0, mat), 1.0, delta=near)
                line = seam(tris)
                self.assertEqual(set(line.values()), {2})                          # the line between them is one closed line still,
                self.assertTrue({pts[k] for k in line} <= line0)                   # through points that were on it
        # on a flat sheet with a straight line between two paints nothing needs to give: 3,200 triangles become
        # 100 at most, and each paint covers exactly what it covered
        grid = [(-10 + 0.2 * i, 1.0, -1.5 + 0.1875 * j) for i in range(101) for j in range(17)]
        cells = [(i * 17 + j, i * 17 + j + 1, (i + 1) * 17 + j + 1, (i + 1) * 17 + j) for i in range(100) for j in range(16)]
        halves = [(m, grid, [t for a, b, c, d in cells if (a % 17 >= 8) == bool(m) for t in ((a, b, c), (a, c, d))]) for m in (0, 1)]
        sp = self.spec("sheet.glb", [{"name": "Sheet", "mesh": 0}], [halves], two, lod1_triangles=100)
        c0, c1 = build_model(sp, 0), build_model(sp, 1)
        pts, tris = welded(self.part(c1, "Sheet")["primitives"])
        self.assertEqual(triangles_of(c0), 3200)
        self.assertLessEqual(len(tris), 100)
        self.assertEqual([round(area_of(pts, tris, mat), 9) for mat in (0, 1)], [30.0, 30.0])
        self.assertEqual({round(n[1] / math.sqrt(dot3(n, n)), 9) for n in (cross_of(pts[a], pts[b], pts[c]) for a, b, c, _m in tris)}, {1.0})

    def rig(self, name="rig.glb", **imp):
        door = loaf(length=0.6, width=0.05, height=1.9, rings=12, q=3, low=0.0)
        nodes = [
            {"name": "Body", "mesh": 0},
            {"name": "door_left_1", "mesh": 1, "translation": [-5.3, 1.0, -1.42]},
            {"name": "door_left_2", "mesh": 1, "translation": [-4.7, 1.0, -1.42]},
            {"name": "door_right_1", "mesh": 1, "translation": [5.3, 1.0, 1.42], "extras": {"travel_m": 0.55}},
            {"name": "bogie_front", "mesh": 2, "translation": [7.0, 0.43, 0.0], "children": [8, 9]},
            {"name": "coupler_front", "mesh": 4, "translation": [10.0, 0.9, 0.0]},
            {"name": "interior_seats", "mesh": 5},
            {"name": "detail_horn", "mesh": 4, "translation": [9.0, 3.9, 0.0]},
            {"name": "wheelset_1", "mesh": 3, "translation": [-1.2, 0.0, 0.0]},
            {"name": "wheelset_2", "mesh": 3, "translation": [1.2, 0.0, 0.0]},
        ]
        meshes = [loaf(), door, loaf(length=2.8, width=2.4, height=0.4, rings=16, q=4, low=-0.2),
                  loaf(length=0.86, width=1.6, height=0.86, rings=10, q=4, low=-0.43),
                  [box(0, -0.15, 0.15, -0.1, 0.1, -0.1, 0.1)], [box(0, -8, 8, 1.0, 1.5, -1.0, 1.0)]]
        f = self.dir / name
        f.write_bytes(make_glb(nodes, meshes, PAINT, roots=[0, 1, 2, 3, 4, 5, 6, 7]))
        return self.spec(name, None, None, **imp)

    def test_what_moves_in_the_game_stays_a_part_of_its_own(self):
        sp = self.rig()
        c0, c1, c2 = (build_model(sp, lod) for lod in range(3))
        rig = ("door_left_1", "door_left_2", "door_right_1", "bogie_front", "wheelset_1", "wheelset_2", "coupler_front")
        self.assertEqual({p["name"]: p["extras"]["role"] for p in c0.m.parts if p["name"] in rig},
                         {"door_left_1": "door_leaf", "door_left_2": "door_leaf", "door_right_1": "door_leaf", "bogie_front": "bogie",
                          "wheelset_1": "wheelset", "wheelset_2": "wheelset", "coupler_front": "coupler"})
        self.assertEqual(self.part(c0, "door_right_1")["extras"]["travel_m"], 0.55)
        self.assertEqual([triangles_of(c) for c in (c0, c1, c2)], [6124, 3062, 918])
        for c in (c1, c2):
            with self.subTest(lod=c.lod):
                # the same parts in the same order, each with its place (its pivot), its parent and what it is to do
                self.assertEqual([(p["name"], p["translation"], p["parent"], p["extras"]) for p in c.m.parts],
                                 [(p["name"], p["translation"], p["parent"], p["extras"]) for p in c0.m.parts])
                for name in rig:
                    p0, p = self.part(c0, name), self.part(c, name)
                    self.assertGreaterEqual(triangles_of(c, name), 2, name)
                    own = {v[:3] for pr in p0["primitives"].values() for v in pr["vertices"]}
                    self.assertTrue({v[:3] for pr in p["primitives"].values() for v in pr["vertices"]} <= own, name)   # nothing of another part in it
                    self.assertEqual(corners_wrong(p["primitives"]), 0)
                for name in ("door_left_1", "bogie_front", "wheelset_2"):
                    self.assertLess(triangles_of(c, name), triangles_of(c0, name), name)       # (and it gives its share)
                # a door leaf is as long and as high as it was, a wheel as round
                for name, axes in (("door_left_1", (0, 1)), ("door_right_1", (0, 1)), ("wheelset_1", (0, 1, 2)), ("bogie_front", (0, 2))):
                    for k in axes:
                        span = [max(v[k] for pr in q["primitives"].values() for v in pr["vertices"]) - min(v[k] for pr in q["primitives"].values() for v in pr["vertices"])
                                for q in (self.part(c0, name), self.part(c, name))]
                        self.assertGreater(span[1], span[0] * 0.9, (name, k))
                st = gov.bake_stats(gov.decode(gov_bytes(c)))
                self.assertGreater(st["door_vertices"], 0)
        self.assertEqual((triangles_of(c1, "detail_horn"), triangles_of(c2, "detail_horn"), triangles_of(c2, "interior_seats")), (0, 0, 0))
        self.assertGreater(triangles_of(c1, "interior_seats"), 0)

    def test_degenerate_input(self):
        from trainmodel import decimate

        def mesh(pts, tris, mat=0):
            return {mat: {"vertices": [tuple(float(v) for v in p) + (0.0, 1.0, 0.0, 0.0, 0.0) for p in pts], "indices": [i for t in tris for i in t]}}
        flat = [(0, 0, 0), (1, 0, 0), (0, 0, 1), (1, 0, 1)]
        cases = {
            "nothing at all": [],
            "parts without a triangle": [{}, {}],
            "one triangle": [mesh(flat, [(0, 2, 1)])],
            "triangles of no area": [mesh([(0, 0, 0), (1, 0, 0), (2, 0, 0), (0, 0, 0), (1e-12, 0, 1e-12)], [(0, 1, 2), (0, 0, 1), (0, 3, 1), (0, 1, 4)])],
            "one triangle a hundred times, half of them from behind": [mesh(flat, [(0, 2, 1)] * 50 + [(0, 1, 2)] * 50)],
            "three sheets on one edge": [mesh(flat + [(0, 1, 0), (0, -1, 0)], [(0, 2, 1), (0, 2, 4), (0, 2, 5)])],
            "two triangles that touch in a point": [mesh([(0, 0, 0), (1, 0, 0), (0, 0, 1), (-1, 0, 0), (0, 0, -1)], [(0, 2, 1), (0, 4, 3)])],
            "a sheet and the same sheet from behind": [mesh(flat, [(0, 2, 1), (1, 2, 3), (0, 1, 2), (1, 3, 2)])],
            "a point used by no triangle, and an empty part beside a full one": [mesh(flat + [(5, 5, 5)], [(0, 2, 1), (1, 2, 3)]), {}],
            "numbers far apart": [mesh([(0, 0, 0), (1e9, 0, 0), (0, 0, 1e-9), (1e9, 0, 1e9), (-1e9, 1e9, 0)], [(0, 2, 1), (1, 2, 3), (0, 4, 2)])],
        }
        for name, meshes in cases.items():
            for target in (0, 1, 3, 1000):
                for limit in (0.0, 1e-9, 0.5, 1e12):
                    for keep in ((), (0,), (0, 1, 7)):
                        with self.subTest(case=name, target=target, limit=limit, keep=keep):
                            given = copy.deepcopy(meshes)
                            out, info = decimate.reduce(meshes, target, limit, keep)
                            self.assertEqual(meshes, given)                                    # (what it was given is as it was)
                            self.assertEqual(len(out), len(meshes))
                            n = 0
                            for part in out:
                                for pr in part.values():
                                    vs, ix = pr["vertices"], pr["indices"]
                                    self.assertTrue(ix and len(ix) % 3 == 0 and all(0 <= i < len(vs) for i in ix))
                                    for k in range(0, len(ix), 3):
                                        cr = cross_of(vs[ix[k]], vs[ix[k + 1]], vs[ix[k + 2]])
                                        self.assertGreater(dot3(cr, cr), 0)
                                    self.assertTrue(all(len(v) == 8 and all(math.isfinite(x) for x in v) for v in vs))
                                    n += len(ix) // 3
                            self.assertEqual((info["after"], info["after"] <= info["before"]), (n, True))
                            self.assertEqual(decimate.reduce(meshes, target, limit, keep), (out, info))
        # and in a file: slivers and a triangle twice beside a body. LOD0 has them as they came, the lighter levels build
        junk = (0, [(0, 4, 0), (1, 4, 0), (0.5, 4, 1e-11), (0, 4.5, 0), (1, 4.5, 0), (0, 4.5, 1)], [(0, 1, 2), (3, 5, 4), (3, 5, 4), (3, 4, 5)])
        sp = self.spec("junk.glb", [{"name": "Body", "mesh": 0}, {"name": "Junk", "mesh": 1}], [loaf(), [junk]])
        for lod in range(3):
            c = build_model(sp, lod)
            gov.decode(gov_bytes(c))
            self.assertIsNone(T.level_refusal(gov_bytes(c), sp["length"]))
            self.assertEqual(corners_wrong(self.part(c, "Body")["primitives"]), 0)
        self.assertTrue(1990 < triangles_of(build_model(sp, 1)) <= 2000)

    def test_the_same_bytes_every_time_and_under_every_python(self):
        from trainmodel import glbimport
        sp = self.rig("same.glb")
        first = [gov_bytes(build_model(sp, lod)) for lod in range(3)]
        glbimport._CACHE.clear()                                                  # (made anew, not remembered)
        again = [gov_bytes(build_model(sp, lod)) for lod in (2, 1, 0)][::-1]      # and asked for in another order
        self.assertEqual(first, again)
        # What this file's models come to. A change to the simplifier that is meant changes them; a Python, a
        # computer or a run that gives others has found something that is not the same everywhere.
        self.assertEqual([hashlib.sha256(d).hexdigest() for d in first], SAME_GOV)

    def test_a_very_heavy_model_is_merged_on_a_grid_first(self):
        """Above decimate.COARSE_ABOVE triangles the points are merged on a grid before any edge is collapsed. Here
        the grid is made to begin at 3,000 triangles, so that a model a test can make goes through it."""
        from trainmodel import decimate, glbimport
        mats = [{"name": "lower", "pbrMetallicRoughness": {"baseColorFactor": [0.8, 0.1, 0.1, 1]}}, {"name": "upper", "pbrMetallicRoughness": {"baseColorFactor": [0.9, 0.9, 0.9, 1]}},
                {"name": "lamp", "emissiveFactor": [1.0, 0.9, 0.6], "pbrMetallicRoughness": {"baseColorFactor": [1, 1, 1, 1]}}]
        small = [boxes(0, [(-9 + 0.06 * k, 4.0, 0.3) for k in range(300)], 0.04), boxes(2, [(x, 1.2, z) for x in (-10.02, 9.98) for z in (-0.9, 0.86)], 0.04)]
        nodes = [{"name": "Body", "mesh": 0}, {"name": "Small", "mesh": 1}, {"name": "coupler_front", "mesh": 2, "translation": [10.0, 0.9, 0.0]}]
        # (a coupler of 8 cm, all of it within one cell of the grid: it moves in the game, so it must not be gone)
        sp = self.spec("grid.glb", nodes, [loaf(rings=150, q=12, two=True), small, [box(0, 0.01, 0.09, 0.01, 0.09, 0.01, 0.09)]], mats, lod1_cell=0.4, lod2_cell=0.4)
        real = decimate.reduce
        decimate.reduce = lambda *a, **k: real(*a, coarse_above=3000, **k)
        try:
            c0, c1, c2 = (build_model(sp, lod) for lod in range(3))
        finally:
            decimate.reduce = real
            glbimport._CACHE.clear()
        p0, t0 = welded(self.part(c0, "Body")["primitives"])
        self.assertEqual((triangles_of(c0), len(t0), open_edges(t0)), (18156, 14496, []))
        whole = volume_of(p0, t0)
        for c, target in ((c1, 8000), (c2, 2500)):
            with self.subTest(lod=c.lod):
                made = c.made
                self.assertEqual((made["target"], made["coarse"]), (target, 0.2))          # cells half as wide as the surface may move,
                self.assertTrue(0.2 < made["moved"] <= made["limit"] == 0.4, made)         # and with what the grid moved, no further than that
                self.assertLessEqual(triangles_of(c), target)
                prims = self.part(c, "Body")["primitives"]
                pts, tris = welded(prims)
                self.assertEqual(open_edges(tris), [])                                     # the body closed still,
                self.assertTrue(set(pts) <= set(p0))                                       # of its own points,
                self.assertTrue(0.99 * whole < volume_of(pts, tris) <= whole * 1.0001)
                for mat in (0, 1):
                    self.assertAlmostEqual(area_of(pts, tris, mat) / area_of(p0, t0, mat), 1.0, delta=0.02)
                for a, b, cc, _mat in tris:                                                # and no triangle turned to face inwards: out
                    n = cross_of(pts[a], pts[b], pts[cc])                                  # from the axis, or at the ends along it
                    mid = [(pts[a][k] + pts[b][k] + pts[cc][k]) / 3 for k in range(3)]
                    self.assertTrue(dot3(n, (0.0, mid[1] - 2.2, mid[2])) > 0 or (abs(mid[0]) > 9.9 and n[0] * mid[0] > 0), (mid, n))
                self.assertEqual(corners_wrong(prims), 0)
                # the rivets are gone, the lamps whole, and the coupler is there
                self.assertEqual({mat: len(pr["indices"]) // 3 for mat, pr in self.part(c, "Small")["primitives"].items()}, {2: 48})
                self.assertEqual(triangles_of(c, "coupler_front"), 12)
                gov.decode(gov_bytes(c))
                self.assertIsNone(T.level_refusal(gov_bytes(c), sp["length"]))
        self.assertEqual([hashlib.sha256(gov_bytes(c)).hexdigest() for c in (c1, c2)], SAME_GRID)

    def test_the_work_is_done_once(self):
        from trainmodel import decimate
        sp = self.rig("once.glb")
        real = decimate.reduce
        calls = []

        def counted(meshes, target, *a, **k):
            calls.append(target)
            return real(meshes, target, *a, **k)
        decimate.reduce = counted
        try:
            p = self.api.preview(sp, 0)
            self.assertEqual(([st["triangles"] for st in p["stats"]], calls), ([6124, 3062, 918], [3062, 918]))    # LOD1, then LOD2 from it
            for lod in (1, 2, 0):
                self.api.preview(sp, lod)
            repaint = copy.deepcopy(sp)
            repaint["materials"]["paint"]["color"] = [0.1, 0.6, 0.2]
            self.assertEqual([st["triangles"] for st in self.api.preview(repaint, 1)["stats"]], [6124, 3062, 918])
            self.assertEqual(len(calls), 2)                                       # another colour: nothing to simplify again
            fewer = copy.deepcopy(sp)
            fewer["import"]["lod2_triangles"] = 400
            self.assertEqual([st["triangles"] for st in self.api.preview(fewer, 2)["stats"]], [6124, 3062, 400])
            self.assertEqual(calls, [3062, 918, 400])                              # another LOD2: LOD1 is there already
        finally:
            decimate.reduce = real

    def test_how_far_a_level_comes_down_is_the_players_to_say(self):
        from trainmodel import glbimport
        plan = glbimport.level_plan
        # left to the program: half of LOD0 for LOD1 and 15 % for LOD2, within what the add-on's distances ask for,
        # and a surface that moves by no more than half a pixel where the level is first shown
        self.assertEqual([plan({}, 1, 20.0, n)[0] for n in (500, 6000, 100000)], [2000, 3000, 8000])
        self.assertEqual([plan({}, 2, 20.0, n)[0] for n in (500, 6000, 100000)], [600, 900, 2500])
        self.assertAlmostEqual(plan({}, 1, 26.0, 6000)[1], 0.1, places=12)      # (LOD1 is shown from 10 car lengths, LOD2 from 35:
        self.assertAlmostEqual(plan({}, 2, 26.0, 6000)[1], 0.35, places=12)     # half a pixel of 1080 lines is 1/2600 of the distance)
        self.assertEqual(plan({"lod1_triangles": 300, "lod1_cell": 0.02, "lod2_cell": 0}, 1, 20.0, 6000), (300, 0.02))
        self.assertEqual(plan({"lod1_triangles": 300, "lod1_cell": 0.02, "lod2_cell": 0}, 2, 20.0, 6000), (900, 0.0))
        sp = self.rig("say.glb")
        for field, value in (("lod1_triangles", 99), ("lod2_triangles", 1000001), ("lod1_triangles", 2.5), ("lod2_triangles", True),
                             ("lod1_triangles", "many"), ("lod1_cell", 0.0005), ("lod2_cell", -1), ("lod2_cell", "wide")):
            with self.subTest(field=field, value=value):
                bad = copy.deepcopy(sp)
                bad["import"][field] = value
                errors = S.validate(bad)["errors"]
                self.assertEqual([e["path"] for e in errors], [f"import.{field}"])
                self.assertTrue(CJK.search(errors[0]["zh"]))
        for field, value in (("lod1_triangles", 100), ("lod2_triangles", 1000000), ("lod1_triangles", 3000.0), ("lod1_triangles", None),
                             ("lod1_cell", 0), ("lod1_cell", None), ("lod2_cell", 0.001), ("lod2_cell", 10)):
            good = copy.deepcopy(sp)
            good["import"][field] = value
            self.assertEqual(S.validate(good)["errors"], [], (field, value))
        # the numbers the player gives are the numbers the levels get
        mine = copy.deepcopy(sp)
        mine["import"].update(lod1_triangles=1200, lod2_triangles=300)
        self.assertEqual([triangles_of(build_model(mine, lod)) for lod in range(3)], [6124, 1200, 300])
        # a model description from before these fields, with the distances it had: it loads, and a distance is
        # still how far the surface gives (little here, so the levels stay heavier than they are asked to be)
        old = copy.deepcopy(sp)
        old["import"].update(lod1_cell=0.03, lod2_cell=0.12)
        self.assertEqual(S.validate(old)["errors"], [])
        c1, c2 = build_model(old, 1), build_model(old, 2)
        self.assertTrue(c1.made["moved"] <= 0.03 and c2.made["moved"] <= 0.12)
        self.assertTrue(triangles_of(c2) < triangles_of(c1) < 6124)
        # LOD2 beside a LOD1 with a file of its own is made from LOD0
        both = copy.deepcopy(sp)
        both["import"]["lods"][1] = both["import"]["lods"][0]
        self.assertEqual(S.validate(both)["errors"], [])
        self.assertEqual([triangles_of(build_model(both, lod)) for lod in range(3)], [6124, 6124, 918])
        self.assertIsNone(build_model(both, 1).made)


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

    def test_whatever_is_wrong_ends_in_an_error_the_page_can_show(self):
        """unit_sprite never leaves the page waiting: a folder, a mod.txt or a unit that is not as it should be ends
        in a TrainsError with both texts (the backend's reply is then {"ok": false, "message", "message_zh"}), and a
        picture that is not one is named in "missing" of an ordinary answer."""
        mod = self.dir / "local" / "sprite_odd"
        (mod / "tex" / "folder.png").mkdir(parents=True)
        (mod / "tex" / "ok.png").write_bytes(tiny_png(64, 8))
        (mod / "tex" / "empty.png").write_bytes(b"")
        (mod / "tex" / "cut.png").write_bytes(tiny_png()[:20])
        (mod / "tex" / "text.png").write_bytes(b"this is no picture\n" * 50)
        (mod / "tex" / "segments.jpg").write_bytes(b"\xff\xd8" + b"\xff\xe0\x00\x02" * 500000)   # a JPEG of nothing but empty segments
        (mod / "tex" / "cut.jpg").write_bytes(b"\xff\xd8\xff\xe0\x00")
        (mod / "tex" / "real.jpg").write_bytes(b"\xff\xd8\xff\xe0\x00\x04\x00\x00\xff\xc0\x00\x11\x08" + struct.pack(">HH", 128, 1024) + b"\x03" + b"\0" * 20)
        odd_names = ["tex/empty.png", "tex/cut.png", "tex/text.png", "tex/folder.png", "tex", "", "tex/", "/", "C:/Windows/win.ini", "tex/a\0b.png",
                     "tex/<>|?*.png", "tex/" + "n" * 5000 + ".png", "..", "tex/../../outside.png", "\\\\server\\share\\x.png", "NUL", "tex/CON.png"]
        (mod / "mod.txt").write_text("[TrainUnit]\nid=car\nlength=24\nwidth=3\ntex_base=tex/ok.png\ntex_top=tex/segments.jpg, tex/cut.jpg, tex/real.jpg\n"
                                     + "".join(f"tex_decors={n}\n" for n in odd_names) + "[TrainUnit]\nid=7\nlength=20\n", "utf-8", newline="\n")
        began = time.monotonic()
        sp = self.api.unit_sprite(str(mod), "car")
        self.assertEqual([(layer["name"], layer["mime"], layer["w"], layer["h"]) for layer in sp["layers"]],
                         [("tex/ok.png", "image/png", 64, 8), ("tex/segments.jpg", "image/jpeg", 0, 0), ("tex/cut.jpg", "image/jpeg", 0, 0), ("tex/real.jpg", "image/jpeg", 1024, 128)])
        named = list(dict.fromkeys(modcheck.read_mod_txt(mod / "mod.txt")["units"][0]["tex_decors"]))
        self.assertEqual(sp["missing"], named)                           # (nothing outside the mod folder is looked at, no device opened)
        self.assertTrue(len(named) >= len(odd_names) - 2 and "C:/Windows/win.ini" in named and "NUL" in named)
        self.assertEqual(sorted(sp), ["layers", "length", "missing", "skipped", "tex_m_height", "tex_m_width", "unit_id", "width"])
        self.assertTrue(all(sorted(layer) == ["data", "h", "kind", "mime", "name", "w"] for layer in sp["layers"]))
        json.dumps(sp, allow_nan=False)
        self.assertEqual(self.api.unit_sprite(mod, 7)["layers"], [])      # (a folder as a Path and an id as a number are taken as meant)
        real = T.MAX_SPRITE
        T.MAX_SPRITE = 10                                                 # a picture larger than one may be is not read
        try:
            self.assertIn("tex/ok.png", self.api.unit_sprite(str(mod), "car")["missing"])
        finally:
            T.MAX_SPRITE = real
        garbage = self.dir / "local" / "sprite_garbage"
        garbage.mkdir()
        (garbage / "mod.txt").write_bytes(bytes(range(256)) * 400 + b"\n[TrainUnit\nid\n=\n[[[]]]\nid=car\n")
        large = self.dir / "local" / "sprite_large"
        large.mkdir()
        (large / "mod.txt").write_bytes(b"[TrainUnit]\nid=car\nlength=24\n" + b"; filler\n" * 500000)
        nomod = self.dir / "local" / "sprite_nomod"
        (nomod / "mod.txt").mkdir(parents=True)                           # a folder with the name of the list
        calls = {
            "nothing given": lambda: self.api.unit_sprite(),
            "no folder": lambda: self.api.unit_sprite(None, "car"),
            "an empty folder name": lambda: self.api.unit_sprite("  ", "car"),
            "a folder that is a number": lambda: self.api.unit_sprite(5, "car"),
            "a folder that is a list": lambda: self.api.unit_sprite([str(mod)], "car"),
            "no unit": lambda: self.api.unit_sprite(str(mod)),
            "an empty unit id": lambda: self.api.unit_sprite(str(mod), ""),
            "a unit id that is a list": lambda: self.api.unit_sprite(str(mod), ["car"]),
            "a unit id that is true": lambda: self.api.unit_sprite(str(mod), True),
            "no such unit": lambda: self.api.unit_sprite(str(mod), "nope"),
            "a unit id as long as a book": lambda: self.api.unit_sprite(str(mod), "x" * 1000000),
            "a folder that is not there": lambda: self.api.unit_sprite(str(self.dir / "sprite_nowhere"), "car"),
            "a file for a folder": lambda: self.api.unit_sprite(str(mod / "mod.txt"), "car"),
            "mod.txt is a folder": lambda: self.api.unit_sprite(str(nomod), "car"),
            "a folder on another computer": lambda: self.api.unit_sprite("\\\\server\\share\\mod", "car"),
            "a device": lambda: self.api.unit_sprite("\\\\.\\pipe\\nimby3d", "car"),
            "a name with a NUL in it": lambda: self.api.unit_sprite(str(mod) + "\0x", "car"),
            "a name of 40,000 letters": lambda: self.api.unit_sprite("C:\\" + "a" * 40000, "car"),
            "a name the system does not take": lambda: self.api.unit_sprite(str(self.dir / 'a<b>|"?*'), "car"),
            "a mod.txt of bytes": lambda: self.api.unit_sprite(str(garbage), "car"),
            "a mod.txt larger than the add-on reads": lambda: self.api.unit_sprite(str(large), "car"),
        }

        def failing(owner, name, error):
            def call():
                kept = getattr(owner, name)

                def broken(*a, **k):
                    raise error
                setattr(owner, name, broken)
                try:
                    return self.api.unit_sprite(str(mod), "car")
                finally:
                    setattr(owner, name, kept)
            return call
        calls["a mod.txt that cannot be read"] = failing(modcheck, "read_mod_txt", PermissionError(13, "Permission denied"))
        calls["a list that breaks the reader"] = failing(modcheck, "read_mod_txt", RecursionError("maximum recursion depth exceeded"))
        calls["a folder that cannot be listed"] = failing(T, "_find_inside", OSError(5, "Input/output error"))
        calls["a picture that breaks the reader"] = failing(T, "_image_info", struct.error("unpack requires a buffer of 4 bytes"))
        calls["no memory for the pictures"] = failing(T, "_image_info", MemoryError())
        for label, call in calls.items():
            with self.subTest(case=label):
                with self.assertRaises(TrainsError) as cm:
                    call()
                en, zh = str(cm.exception), cm.exception.zh
                self.assertTrue(en and isinstance(zh, str) and CJK.search(zh) and zh != en, (en, zh))
                self.assertLess(len(en) + len(zh), 100000)
        self.assertLess(time.monotonic() - began, 60)                     # (none of it is waited for)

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


# ---------------------------------------------------------------- textures of an imported model

def painted_glb(prims, materials, pictures=(), textures=None, samplers=None, nodes=None, more=None):
    """A GLB whose vertices have texture coordinates. prims: one mesh's [(material, [(x, y, z, nx, ny, nz, u, v) ...],
    [(a, b, c) ...])], the vertices shared as they are given; pictures: files' bytes, kept inside the .glb, or an image
    as glTF writes one ({"uri": ...}); textures: glTF's (left out: one for each picture, in their order)."""
    blob = bytearray()
    views, accessors, out = [], [], []

    def add(data, target=None):
        while len(blob) % 4:
            blob.append(0)
        views.append({"buffer": 0, "byteOffset": len(blob), "byteLength": len(data), **({"target": target} if target else {})})
        blob.extend(data)
        return len(views) - 1

    def acc(view, count, kind, comp=5126, **more_):
        accessors.append({"bufferView": view, "componentType": comp, "count": count, "type": kind, **more_})
        return len(accessors) - 1
    for mat, vs, tris in prims:
        at = {"POSITION": acc(add(struct.pack(f"<{3 * len(vs)}f", *[c for v in vs for c in v[:3]]), 34962), len(vs), "VEC3",
                              min=[min(v[k] for v in vs) for k in range(3)], max=[max(v[k] for v in vs) for k in range(3)]),
              "NORMAL": acc(add(struct.pack(f"<{3 * len(vs)}f", *[c for v in vs for c in v[3:6]]), 34962), len(vs), "VEC3"),
              "TEXCOORD_0": acc(add(struct.pack(f"<{2 * len(vs)}f", *[c for v in vs for c in v[6:8]]), 34962), len(vs), "VEC2")}
        flat = [i for t in tris for i in t]
        out.append({"attributes": at, "indices": acc(add(struct.pack(f"<{len(flat)}I", *flat), 34963), len(flat), "SCALAR", 5125), "material": mat})
    images_ = [pic if isinstance(pic, dict) else {"bufferView": add(pic), "mimeType": "image/png" if pic[:4] == b"\x89PNG" else "image/jpeg"} for pic in pictures]
    doc = {"asset": {"version": "2.0"}, "scene": 0, "scenes": [{"nodes": [0]}], "nodes": nodes or [{"name": "body", "mesh": 0}], "meshes": [{"primitives": out}],
           "materials": materials, "accessors": accessors, "bufferViews": views, "buffers": [{"byteLength": len(blob)}], "images": images_,
           "textures": textures if textures is not None else [{"source": k} for k in range(len(images_))]}
    if samplers:
        doc["samplers"] = samplers
    doc.update(more or {})
    return raw_glb(doc, blob)


def uv_box(mat, x0, x1, y0, y1, z0, z1):
    """A box as one primitive for painted_glb: each side its own four corners, and its own sixth of the texture's width."""
    sides = [((1, 0, 0), [(x1, y0, z0), (x1, y1, z0), (x1, y1, z1), (x1, y0, z1)]), ((-1, 0, 0), [(x0, y0, z1), (x0, y1, z1), (x0, y1, z0), (x0, y0, z0)]),
             ((0, 1, 0), [(x0, y1, z0), (x0, y1, z1), (x1, y1, z1), (x1, y1, z0)]), ((0, -1, 0), [(x0, y0, z1), (x0, y0, z0), (x1, y0, z0), (x1, y0, z1)]),
             ((0, 0, 1), [(x1, y0, z1), (x1, y1, z1), (x0, y1, z1), (x0, y0, z1)]), ((0, 0, -1), [(x0, y0, z0), (x0, y1, z0), (x1, y1, z0), (x1, y0, z0)])]
    vs, tris = [], []
    for k, (n, corners) in enumerate(sides):
        b = len(vs)
        vs += [(*p, *n, (k + u) / 6, v) for p, (u, v) in zip(corners, ((0, 1), (0, 0), (1, 0), (1, 1)))]
        tris += [(b, b + 1, b + 2), (b, b + 2, b + 3)]
    return (mat, vs, tris)


def picture(w, h, pixel, alpha=False):
    """A PNG file of 8 bits a channel: pixel(x, y) -> (r, g, b) or (r, g, b, a)."""
    n = 4 if alpha else 3
    raw = b"".join(b"\0" + bytes(c for x in range(w) for c in pixel(x, y)[:n]) for y in range(h))

    def chunk(t, d):
        return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xFFFFFFFF)
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6 if alpha else 2, 0, 0, 0)) + chunk(b"IDAT", zlib.compress(raw)) + chunk(b"IEND", b"")


def jpeg_picture(w, h, pixel, path: Path) -> bytes:
    """A JPEG file of the pixels, written by Windows (there is no other encoder here)."""
    import ctypes
    from trainmodel import images
    gdi, _ = images._windows()
    clsid = (ctypes.c_ubyte * 16)(*struct.pack("<IHH8B", 0x557CF401, 0x1A04, 0x11D3, 0x9A, 0x73, 0x00, 0x00, 0xF8, 0x1E, 0xF3, 0x2E))
    gdi.GdipSaveImageToFile.argtypes = (ctypes.c_void_p, ctypes.c_wchar_p, ctypes.c_void_p, ctypes.c_void_p)
    gdi.GdipSaveImageToFile.restype = ctypes.c_int
    with images._Bitmap.of_rgba(w, h, bytes(c for y in range(h) for x in range(w) for c in (*pixel(x, y)[:3], 255))) as bitmap:
        if gdi.GdipSaveImageToFile(bitmap.handle, str(path), clsid, None) != 0:
            raise OSError("Windows did not write the JPEG")
    return path.read_bytes()


def uv_sheet(nx=40, ny=12, w=20.0, h=3.0):
    """A car's side, flat, as one primitive: its two halves lie on two pieces of the texture, laid out differently
    (the corners along the middle are there twice). -> (the primitive, where the left half's points lie on the
    texture, where the right half's do)."""
    def fl(x, y):
        return (x / w, y / h * 0.5)

    def fr(x, y):
        return (0.9 - y / h * 0.3, 0.5 + x / w * 0.5)
    vs, tris, at = [], [], {}

    def v(i, j, right):
        key = (i, j, right if i == nx // 2 else None)
        if key not in at:
            x, y = i * w / nx - w / 2, 0.5 + j * h / ny
            at[key] = len(vs)
            vs.append((x, y, 1.5, 0.0, 0.0, 1.0, *(fr if (right if i == nx // 2 else i > nx // 2) else fl)(x, y - 0.5)))
        return at[key]
    for i in range(nx):
        for j in range(ny):
            a, b, c, d = (v(i + di, j + dj, i >= nx // 2) for di, dj in ((0, 0), (1, 0), (1, 1), (0, 1)))
            tris += [(a, b, c), (a, c, d)]
    return (0, vs, tris), fl, fr


def sheet_wrong(prims, fl, fr):
    """How many triangles of a made uv_sheet do not lie on the piece of the texture their half has."""
    bad = 0
    for vs, ix in prims:
        for k in range(0, len(ix), 3):
            tri = [vs[i] for i in ix[k:k + 3]]
            f = fr if sum(t[0] for t in tri) / 3 > 0 else fl
            bad += any(abs(t[6] - f(t[0], t[1] - 0.5)[0]) > 1e-5 or abs(t[7] - f(t[0], t[1] - 0.5)[1]) > 1e-5 for t in tri)
    return bad


def uv_tube(n=48, m=40, r=1.5, length=20.0):
    """A round body as one primitive: the texture goes once round it, its seam along the top (the corners along the
    seam are there twice, at u = 0 and at u = 1)."""
    vs, tris = [], []
    for i in range(m + 1):
        for k in range(n + 1):
            a = 2 * math.pi * (k % n) / n
            vs.append((i * length / m - length / 2, 2.0 + r * math.cos(a), r * math.sin(a), 0.0, math.cos(a), math.sin(a), k / n, i / m))
    for i in range(m):
        for k in range(n):
            a, b, c, d = i * (n + 1) + k, (i + 1) * (n + 1) + k, (i + 1) * (n + 1) + k + 1, i * (n + 1) + k + 1
            tris += [(a, b, c), (a, c, d)]
    return (0, vs, tris)


def tube_wrong(prims, length=20.0):
    """How many triangles of a made uv_tube are not on the texture where they are on the tube, or go the long way round it."""
    bad = 0
    for vs, ix in prims:
        for k in range(0, len(ix), 3):
            tri = [vs[i] for i in ix[k:k + 3]]
            ok = max(t[6] for t in tri) - min(t[6] for t in tri) < 0.5
            for t in tri:
                a = math.atan2(t[2], t[1] - 2.0) / (2 * math.pi) % 1.0
                ok = ok and min(abs(t[6] - a), abs(t[6] - a - 1), abs(t[6] - a + 1)) < 1e-5 and abs(t[7] - (t[0] + length / 2) / length) < 1e-5
            bad += not ok
    return bad


def as_meshes(prim):
    """A primitive of painted_glb as the simplifier takes a model."""
    return [{prim[0]: {"vertices": [tuple(v) for v in prim[1]], "indices": [i for t in prim[2] for i in t]}}]


def made_prims(meshes_or_ctx):
    """(vertices, indices) of every primitive: of the simplifier's answer, or of a built model (its parts where they are)."""
    if isinstance(meshes_or_ctx, list):
        return [(p["vertices"], p["indices"]) for mesh in meshes_or_ctx for p in mesh.values()]
    out = []
    for p in meshes_or_ctx.m.parts:
        t = p["translation"]
        for prim in p["primitives"].values():
            out.append(([(v[0] + t[0], v[1] + t[1], v[2] + t[2], *v[3:]) for v in prim["vertices"]], prim["indices"]))
    return out


# the texture file an 8 x 4 PNG of Textures.LIVERY's pixels becomes (its SHA-256): the same under every Python
LIVERY_SHA = "a0e3ff0fb0f6492cd893cf1a6a934f5c90a195180c689431a3c3cc9b85119a39"
# what the simplifier makes of uv_sheet() with its texture, at 60 triangles (the SHA-256 of its repr)
SHEET_SHA = "57399531fe4e5609dfc8f179b49b507c8883055a35ed5c234081e3b72bd9fb57"
ADDON_SOURCES = (PROJECT / "src" / "vehicle_models.h", PROJECT / "src" / "model_textures.h")


class Textures(Base):
    """An imported model's base colour textures: from the .glb (trainmodel/glbimport.py, images.py) through the
    lighter levels (decimate.py) into the mod (export.py, trains.py), the mod check (modcheck.py) and the preview."""

    BODY = (-10, 10, 0.3, 3.5, -1.4, 1.4)

    @staticmethod
    def LIVERY(x, y):
        return (x * 30, y * 60, 200)

    def material(self, name="paint", factor=(1, 1, 1, 1), texture=0, **more):
        pbr = {"baseColorFactor": list(factor)}
        if texture is not None:
            pbr["baseColorTexture"] = texture if isinstance(texture, dict) else {"index": texture}
        return {"name": name, "pbrMetallicRoughness": pbr, **more}

    def car(self, name, materials, pictures=(), prims=None, unit="mycar", **doc):
        """(a .glb of a 20 m box unless prims say otherwise; what import_glb makes of it)"""
        f = self.dir / name
        f.write_bytes(painted_glb(prims or [uv_box(0, *self.BODY)], materials, pictures, **doc))
        return f, self.api.import_glb(str(f), unit_id=unit, length=20, width=3)

    def built(self, sp, lod=0, **imp):
        sp = copy.deepcopy(sp)
        sp["import"].update(imp)
        self.assertEqual(S.validate(sp)["errors"], [])
        return build_model(S.normalized(sp), lod)

    def manifest(self, mod):
        return json.loads((mod / "nimby3d" / "manifest.json").read_text("utf-8"))

    def textures_in(self, mod):
        return sorted(p.name for p in (mod / "nimby3d").glob("tex_*.png"))

    def test_a_texture_goes_from_the_file_into_the_mod_and_the_preview(self):
        f, r = self.car("livery.glb", [self.material(factor=(1, 0.5, 0.25, 1))], [picture(8, 4, self.LIVERY)],
                        textures=[{"source": 0, "sampler": 0}], samplers=[{"wrapS": 33071, "wrapT": 33648}])
        sp = r["spec"]
        self.assertFalse([w for w in r["warnings"] if "texture" in w["en"]], r["warnings"])
        c = self.built(sp)
        self.assertEqual(sorted(c.textures), [0])
        t = c.textures[0]
        tex = t["texture"]
        self.assertEqual((tex.width, tex.height, tex.alpha, tex.source_kind, tex.scaled), (8, 4, False, "png", False))
        self.assertEqual((t["wrap_s"], t["wrap_t"], t["factor"]), ("clamp", "mirror", [1.0, 0.5, 0.25, 1.0]))
        self.assertEqual((tex.sha256, tex.name), (hashlib.sha256(tex.png).hexdigest(), f"tex_{tex.sha256[:24]}.png"))
        self.assertEqual(tex.sha256, LIVERY_SHA)
        # the material's own colour: what the texture comes to on the whole, times the factor (what is drawn without it)
        self.assertEqual([round(v, 6) for v in c.materials[0]["rgba"]], [round(a * b, 6) for a, b in zip((1, 0.5, 0.25, 1), (*tex.light[:3], 1))])
        self.assertTrue(0 < c.materials[0]["rgba"][2] < 0.25)
        # the texture coordinates are the file's
        self.assertEqual(sorted({(round(v[6], 5), round(v[7], 5)) for p in c.m.parts for pr in p["primitives"].values() for v in pr["vertices"]}),
                         sorted({(round(k / 6, 5), float(v)) for k in range(7) for v in (0, 1)}))
        # ... into the mod: the file by its hash, each level's list in the manifest, the GOV2 file as ever
        mod = make_mod(self.dir / "local" / "tex_mod", "mycar", "other", 20, 20)
        res = self.api.export(sp, str(mod))
        self.assertIn(tex.name, {w["name"] for w in res["written"]})
        self.assertEqual((mod / "nimby3d" / tex.name).read_bytes(), tex.png)
        entry = self.manifest(mod)["models"][0]
        for v in entry["variants"]:
            self.assertEqual(v["textures"], [{"material": 0, "file": tex.name, "sha256": tex.sha256, "wrap_s": "clamp", "wrap_t": "mirror", "factor": [1.0, 0.5, 0.25, 1.0]}])
            g = gov.decode((mod / "nimby3d" / v["native_mesh"]).read_bytes())
            self.assertEqual([round(x, 5) for x in g["materials"][0]["rgba"]], [round(x, 5) for x in c.materials[0]["rgba"]])
        self.assertTrue(res["check"]["valid"] and res["check"]["loads"], res["check"])
        self.assertIn("tex_mod/mycar: 3 levels, 12 / 12 / 12 triangles, 1 texture", res["check"]["log_lines"])
        self.assertEqual((res["models"][0]["textures"], res["check"]["models"][0]["textures"], res["check"]["models"][0]["texture_issues"]), (1, 1, []))
        # ... and into the preview: where the texture lies, the runs it is drawn in, the picture when asked for
        p = self.api.preview(sp, 0)
        mesh = p["mesh"]
        self.assertEqual(len(base64.b64decode(mesh["uv"])), mesh["count"] * 8)
        self.assertEqual(mesh["runs"], [{"first": 0, "count": mesh["triangles"] * 3, "texture": 0, "wrap_s": "clamp", "wrap_t": "mirror"}])
        self.assertEqual(mesh["textures"], [{"id": tex.sha256, "width": 8, "height": 4, "alpha": False, "bytes": len(tex.png)}])
        self.assertEqual((mesh["materials"][0]["texture"], mesh["materials"][0]["tint"], mesh["materials"][0]["tint_alpha"]), (0, "#ffbc89", 1.0))
        self.assertEqual((p["stats"][0]["textures"], p["stats"][0]["texture_bytes"]), (1, len(tex.png)))
        self.assertEqual([(x["file"], x["width"], x["height"], x["kind"], x["materials"]) for x in p["report"]["textures"]], [(tex.name, 8, 4, "png", ["paint"])])
        got = self.api.texture(tex.sha256)
        self.assertEqual((got["id"], got["mime"], got["width"], got["height"], base64.b64decode(got["data"])), (tex.sha256, "image/png", 8, 4, tex.png))
        for wrong in ("0" * 64, None, 7):
            with self.assertRaises(TrainsError) as cm:
                self.api.texture(wrong)
            self.assertTrue(cm.exception.zh and CJK.search(cm.exception.zh))
        json.dumps([p, res, got], allow_nan=False)

    def test_a_jpeg_is_read_and_written_as_a_png(self):
        data = jpeg_picture(48, 24, lambda x, y: (200, 40 + x * 3, 30), self.dir / "roof.jpg")
        f, r = self.car("jpeg.glb", [self.material()], [data])
        c = self.built(r["spec"])
        tex = c.textures[0]["texture"]
        self.assertEqual((tex.width, tex.height, tex.alpha, tex.source_kind, tex.png[:8]), (48, 24, False, "jpeg", b"\x89PNG\r\n\x1a\n"))
        self.assertIsNone(modcheck.texture_refusal(tex.png))
        self.assertEqual((c.textures[0]["wrap_s"], c.textures[0]["wrap_t"]), ("repeat", "repeat"))       # no sampler: glTF's default
        self.assertTrue(c.materials[0]["rgba"][0] > 0.5 > c.materials[0]["rgba"][2])                          # (reddish, whatever the decoder's bits)
        mod = make_mod(self.dir / "local" / "jpeg_mod", "mycar", "other", 20, 20)
        res = self.api.export(r["spec"], str(mod))
        v = self.manifest(mod)["models"][0]["variants"][0]
        self.assertEqual(sorted(v["textures"][0]), ["factor", "file", "material", "sha256"])                     # repeat is not written
        self.assertTrue(res["check"]["valid"] and res["check"]["models"][0]["textures"] == 1, res["check"])

    def test_how_a_texture_is_laid_on(self):
        turned = {"index": 0, "extensions": {"KHR_texture_transform": {"offset": [0.25, 0.5], "scale": [2, 3], "rotation": math.pi / 2}}}
        mats = [self.material("turned", texture=turned), self.material("moved", texture={"index": 1, "extensions": {"KHR_texture_transform": {"offset": [0.5, 0]}}}),
                self.material("as_it_is", texture=2), self.material("too_much", texture={"index": 0, "extensions": {"KHR_texture_transform": {"scale": [1e9, 1]}}})]
        prims = [uv_box(k, -10 + 5 * k, -5 + 5 * k, 0.3, 3.5, -1.4, 1.4) for k in range(4)]
        f, r = self.car("laid.glb", mats, [picture(8, 4, self.LIVERY)], prims, textures=[{"source": 0}, {"source": 0, "sampler": 0}, {"source": 0, "sampler": 1}],
                        samplers=[{"wrapS": 33648}, {"wrapS": 1234, "wrapT": "clamp"}], more={"extensionsUsed": ["KHR_texture_transform"]})
        c = self.built(r["spec"])
        self.assertEqual([(c.textures[k]["wrap_s"], c.textures[k]["wrap_t"]) for k in range(4)], [("repeat", "repeat"), ("mirror", "repeat"), ("repeat", "repeat"), ("repeat", "repeat")])
        self.assertEqual(len({c.textures[k]["texture"].sha256 for k in range(4)}), 1)                 # one picture: one texture file
        was = {k: {tuple(round(x, 4) for x in v[:6]): (v[6], v[7]) for v in prims[k][1]} for k in range(4)}    # (a corner, on the side it is of)

        def laid(k):
            body = c.m.parts[[p["name"] for p in c.m.parts].index("body")]
            t = body["translation"]
            return [((v[6], v[7]), was[k][tuple(round(v[j] + (t[j] if j < 3 else 0), 4) for j in range(6))]) for v in body["primitives"][k]["vertices"]]
        # glTF: scaled, then turned (u' = cos u + sin v, v' = -sin u + cos v), then moved
        for (u, v), (u0, v0) in laid(0):
            self.assertAlmostEqual(u, 3 * v0 + 0.25, places=5)
            self.assertAlmostEqual(v, -2 * u0 + 0.5, places=5)
        self.assertTrue(all(abs(u - u0 - 0.5) < 1e-6 and abs(v - v0) < 1e-6 for (u, v), (u0, v0) in laid(1)))
        self.assertTrue(all(abs(u - u0) < 1e-6 and abs(v - v0) < 1e-6 for k in (2, 3) for (u, v), (u0, v0) in laid(k)))
        said = [w for w in r["warnings"] if "too_much" in w["en"]]
        self.assertTrue(len(said) == 1 and "too large to be meant" in said[0]["en"] and CJK.search(said[0]["zh"]), r["warnings"])

    def test_what_cannot_be_drawn_is_said_and_the_plain_colour_stays(self):
        good = picture(8, 4, self.LIVERY)
        names = ["webp", "basis", "outside", "second", "maps", "cut_out", "broken", "nowhere", "no_data"]
        factor = [(0.1 * (k + 1), 0.5, 0.25, 1) for k in range(len(names))]
        tex = [0, 1, 2, {"index": 3, "texCoord": 1}, 3, 3, 4, 40, 5]
        mats = [self.material(n, factor[k], tex[k]) for k, n in enumerate(names)]
        mats[4]["normalTexture"] = {"index": 3}
        mats[5]["alphaMode"] = "MASK"
        pictures = [b"RIFF\x20\0\0\0WEBPVP8 " + bytes(24), b"\xabKTX 20\xbb\r\n\x1a\n" + bytes(64), {"uri": "livery.png"}, good, b"\x89PNG\r\n\x1a\n" + bytes(40), {"name": "empty"}]
        textures = [{"source": 0}, {"extensions": {"KHR_texture_basisu": {"source": 1}}}, {"source": 2}, {"source": 3}, {"source": 4}, {"source": 5}]
        prims = [uv_box(k, -9 + 2 * k, -7.5 + 2 * k, 0.3, 3.5, -1.4, 1.4) for k in range(len(names))]
        f, r = self.car("refused.glb", mats, pictures, prims, textures=textures, more={"extensionsUsed": ["KHR_texture_basisu"]})
        sp = r["spec"]
        c = self.built(sp)
        said = [w["en"] for w in c.warnings]
        for want in ("webp: the texture cannot be used (it is a WebP picture; only PNG and JPEG are read); 1 material(s) keep their plain colour",
                     "basis: the texture cannot be used (it is a KTX2 (Basis) picture; only PNG and JPEG are read); 1 material(s) keep their plain colour",
                     "outside: the texture cannot be used (its picture is in another file (livery.png): export as glTF Binary (.glb), which keeps the pictures in the one file); "
                     "1 material(s) keep their plain colour",
                     "second: its texture is laid out by a second set of texture coordinates (TEXCOORD_1), which is not read; the material keeps its plain colour",
                     "nowhere: its texture is not one the file has; the material keeps its plain colour",
                     "no_data: the texture cannot be used (its picture has no data in the file); 1 material(s) keep their plain colour",
                     "1 material(s) have other maps (normal, metal and roughness, occlusion or glow): only the base colour texture is drawn"):
            self.assertIn(want, said)
        self.assertTrue(any(w.startswith("cut_out: cut-out transparency (alpha mode Mask) is not drawn") for w in said), said)
        self.assertTrue(any(w.startswith("broken: the texture cannot be used (") and w.endswith("1 material(s) keep their plain colour") for w in said), said)
        self.assertTrue(is_pairs(c.warnings) and all(CJK.search(w["zh"]) for w in c.warnings), c.warnings)
        # the two that can be drawn are; every other material is the colour the file gives it
        self.assertEqual(sorted(c.textures), [4, 5])
        for k in (0, 1, 2, 3, 6, 7, 8):
            self.assertEqual([round(v, 6) for v in c.materials[k]["rgba"]], [round(v, 6) for v in factor[k]], names[k])
        mod = make_mod(self.dir / "local" / "refused_mod", "mycar", "other", 20, 20)
        res = self.api.export(sp, str(mod))
        self.assertTrue(res["check"]["valid"] and res["check"]["loads"] and res["check"]["models"][0]["textures"] == 1, res["check"])
        self.assertEqual(sorted(t["material"] for t in self.manifest(mod)["models"][0]["variants"][0]["textures"]), [4, 5])
        self.assertTrue(any("texture" in w["en"] for w in self.api.preview(sp, 0)["warnings"]))

    def test_plain_colours_when_the_player_says_so(self):
        f, r = self.car("plain.glb", [self.material(factor=(1, 0.5, 0.25, 1))], [picture(8, 4, self.LIVERY)])
        sp = r["spec"]
        with_, without = self.built(sp), self.built(sp, textures=False)
        self.assertEqual((sorted(with_.textures), without.textures), ([0], {}))
        # the colour is the same either way - the texture's on the whole, times the factor -, and so is the model's file
        self.assertEqual(without.materials[0]["rgba"], with_.materials[0]["rgba"])
        self.assertEqual(gov_bytes(without), gov_bytes(with_))
        self.assertFalse([w for w in without.warnings if "texture" in w["en"]], without.warnings)
        off = copy.deepcopy(sp)
        off["import"]["textures"] = False
        mesh = self.api.preview(off, 0)
        self.assertTrue(all(k not in mesh["mesh"] for k in ("uv", "runs", "textures")) and "texture" not in mesh["mesh"]["materials"][0])
        self.assertTrue("textures" not in mesh["stats"][0] and "textures" not in mesh["report"])
        mod = make_mod(self.dir / "local" / "plain_mod", "mycar", "other", 20, 20)
        res = self.api.export(off, str(mod))
        self.assertEqual((self.textures_in(mod), [v.get("textures") for v in self.manifest(mod)["models"][0]["variants"]], res["models"][0]["textures"]), ([], [None] * 3, 0))
        self.assertIn("plain_mod/mycar: 3 levels, 12 / 12 / 12 triangles", res["check"]["log_lines"])
        # a colour chosen in the editor is multiplied with the texture, drawn or not
        red = copy.deepcopy(sp)
        red["materials"]["paint"]["color"] = [1, 0, 0]
        for c in (self.built(red), self.built(red, textures=False)):
            self.assertEqual([round(v, 6) for v in c.materials[0]["rgba"]], [round(with_.textures[0]["texture"].light[0], 6), 0, 0, 1])
        self.assertEqual(self.built(red).textures[0]["factor"], [1.0, 0.0, 0.0, 1.0])
        # textures: a flag
        for bad in ("yes", 1, None):
            wrong = copy.deepcopy(sp)
            wrong["import"]["textures"] = bad
            self.assertTrue(any(e["path"] == "import.textures" for e in S.validate(wrong)["errors"]) or bad is None, bad)

    def test_the_largest_side_is_the_players_to_say(self):
        f, r = self.car("large.glb", [self.material()], [picture(64, 32, lambda x, y: (x * 4, y * 8, 128))])
        sp = r["spec"]
        whole = self.built(sp).textures[0]["texture"]
        self.assertEqual((whole.width, whole.height, whole.scaled), (64, 32, False))
        small = self.built(sp, texture_size=16).textures[0]["texture"]
        self.assertEqual((small.width, small.height, small.scaled, small.source_width, small.source_height), (16, 8, True, 64, 32))
        self.assertNotEqual(small.name, whole.name)
        self.assertEqual(self.built(sp, texture_size=2048).textures[0]["texture"].sha256, whole.sha256)     # never made larger
        for bad in (8, 15, 2049, 4096, 100.5, "512", True, [512]):
            wrong = copy.deepcopy(sp)
            wrong["import"]["texture_size"] = bad
            errs = [e for e in S.validate(wrong)["errors"] if e["path"] == "import.texture_size"]
            self.assertTrue(len(errs) == 1 and CJK.search(errs[0]["zh"]), (bad, errs))
        for good in (16, 300, 2048):
            ok = copy.deepcopy(sp)
            ok["import"]["texture_size"] = good
            self.assertEqual(S.validate(ok)["errors"], [], good)
        # the preview's picture is the file the export writes
        ok["import"]["texture_size"] = 16
        p = self.api.preview(ok, 0)
        self.assertEqual((p["mesh"]["textures"][0]["id"], p["mesh"]["textures"][0]["width"], p["report"]["textures"][0]["source"]), (small.sha256, 16, [64, 32]))

    def test_a_model_is_drawn_with_sixteen_textures_at_most(self):
        n = 18
        mats = [self.material(f"m{k}", texture=k) for k in range(n)]
        # (m0 the smallest box ... m17 the largest; m3 and m5 share a picture)
        pictures = [picture(4, 4, lambda x, y, k=k: (k * 10, 255 - k * 10, 77)) for k in range(n)]
        pictures[5] = pictures[3]
        prims = [uv_box(k, -9 + k, -9 + k + 0.3 + 0.03 * k, 0.3, 1.0 + 0.1 * k, -1.0, 1.0) for k in range(n)]
        f, r = self.car("many.glb", mats, pictures, prims)
        sp = r["spec"]
        c = self.built(sp)
        self.assertEqual(sorted(c.textures), list(range(1, n)))                      # 17 materials, 16 texture files: m0's is the one too many
        self.assertEqual(len({t["texture"].sha256 for t in c.textures.values()}), 16)
        said = [w for w in c.warnings if "16 at most" in w["en"]]
        self.assertTrue(len(said) == 1 and said[0]["en"].startswith("the model has 17 textures") and "(m0)" in said[0]["en"] and CJK.search(said[0]["zh"]), c.warnings)
        self.assertEqual([round(v, 4) for v in c.materials[0]["rgba"][:3]], [round(v, 4) for v in images_light(pictures[0])])    # its texture's colour on the whole
        self.assertEqual(len(self.api.preview(sp, 0)["report"]["textures"]), 16)
        mod = make_mod(self.dir / "local" / "many_mod", "mycar", "other", 20, 20)
        res = self.api.export(sp, str(mod))
        self.assertEqual((len(self.textures_in(mod)), res["models"][0]["textures"], res["check"]["models"][0]["textures"], res["check"]["models"][0]["texture_issues"]), (16, 16, 16, []))
        self.assertTrue(res["check"]["valid"] and res["check"]["loads"], res["check"])
        doc = self.manifest(mod)
        self.assertTrue(all(len(v["textures"]) == 17 for v in doc["models"][0]["variants"]))
        # a manifest that names a seventeenth file all the same: the add-on reads sixteen and says so once, and so does the check
        extra = picture(2, 2, lambda x, y: (9, 9, 9))
        (mod / "nimby3d" / "extra.png").write_bytes(extra)
        for v in doc["models"][0]["variants"]:
            v["textures"].append({"material": 0, "file": "extra.png", "sha256": hashlib.sha256(extra).hexdigest()})
        (mod / "nimby3d" / "manifest.json").write_bytes(json.dumps(doc).encode("utf-8"))
        v = self.api.validate_mod(str(mod))
        self.assertEqual((v["models"][0]["used"], v["models"][0]["textures"], v["models"][0]["texture_issues"]), (True, 16, ["limit_model_textures"]))
        self.assertIn("many_mod/mycar: the model names more texture files than a model may (16); the materials of the rest keep their plain colours", v["log_lines"])
        self.assertIn("the model names more texture files than a model may (", "".join(p.read_text("utf-8") for p in ADDON_SOURCES))

    def test_the_seams_of_a_texture_stay_where_they_are(self):
        from trainmodel import decimate
        sheet, fl, fr = uv_sheet()
        tube = uv_tube()
        self.assertEqual((sheet_wrong(made_prims(as_meshes(sheet)), fl, fr), tube_wrong(made_prims(as_meshes(tube)))), (0, 0))
        cases = [("a sheet of two pieces", as_meshes(sheet), 60, 0.05, {}, lambda m: sheet_wrong(made_prims(m), fl, fr)),
                 ("a tube with a seam", as_meshes(tube), 600, 0.03, {}, lambda m: tube_wrong(made_prims(m))),
                 ("the tube, merged on a grid first", as_meshes(tube), 600, 0.06, {"coarse_above": 1000}, lambda m: tube_wrong(made_prims(m))),
                 ("a finer sheet, merged on a grid first", as_meshes(uv_sheet(80, 24)[0]), 200, 0.2, {"coarse_above": 1000}, lambda m: sheet_wrong(made_prims(m), fl, fr))]
        for label, meshes, target, limit, more, wrong in cases:
            with self.subTest(case=label):
                before = sum(len(p["indices"]) for mesh in meshes for p in mesh.values()) // 3
                blind, _ = decimate.reduce(meshes, target, limit, **more)
                seeing, info = decimate.reduce(meshes, target, limit, textured=(0,), **more)
                self.assertGreater(wrong(blind), 0)                      # (the shape alone would smear the texture: the test can tell)
                self.assertEqual(wrong(seeing), 0)
                self.assertLess(info["after"], before // 2)
                again, _ = decimate.reduce(meshes, target, limit, textured=(0,), **more)
                self.assertEqual(again, seeing)
        # the same bytes under every Python (the sheet's numbers are made without sin or cos)
        made, _ = decimate.reduce(as_meshes(sheet), 60, 0.05, textured=(0,))
        self.assertEqual(hashlib.sha256(repr(made).encode()).hexdigest(), SHEET_SHA)
        # a material that has no texture among them is simplified as ever
        plain, _ = decimate.reduce(as_meshes(tube), 600, 0.03)
        other, _ = decimate.reduce(as_meshes(tube), 600, 0.03, textured=(3,))
        self.assertEqual(other, plain)

    def test_the_lighter_levels_of_a_textured_model(self):
        from trainmodel import decimate
        f, r = self.car("tube.glb", [self.material()], [picture(8, 4, self.LIVERY)], [uv_tube()])
        sp = r["spec"]
        real = decimate.reduce
        calls = []

        def counted(meshes, target, *a, **k):
            calls.append((target, tuple(k.get("textured") or ())))
            return real(meshes, target, *a, **k)
        decimate.reduce = counted
        try:
            painted = [self.built(sp, lod) for lod in range(3)]
            self.assertEqual([c.m.stats()["triangles"] for c in painted], [3840, 2000, 600])
            self.assertEqual(calls, [(2000, (0,)), (600, (0,))])
            self.assertEqual([tube_wrong(made_prims(c)) for c in painted], [0, 0, 0])
            self.assertTrue(all(sorted(c.textures) == [0] for c in painted))      # LOD2 has the texture too
            # without the textures the levels are made as a model without any has them: other triangles, kept apart
            plain = [self.built(sp, lod, textures=False) for lod in range(3)]
            self.assertEqual([c.m.stats()["triangles"] for c in plain], [3840, 2000, 600])
            self.assertEqual(calls[2:], [(2000, ()), (600, ())])
            self.assertGreater(tube_wrong(made_prims(plain[1])), 0)
            self.assertNotEqual(gov_bytes(plain[1]), gov_bytes(painted[1]))
            # asked again, with another colour or another size of the picture: nothing is simplified again
            again = [self.built(sp, lod, texture_size=16) for lod in range(3)] + [self.built(sp, lod) for lod in range(3)]
            self.assertEqual(len(calls), 4)
            self.assertEqual([gov_bytes(c) for c in again[3:]], [gov_bytes(c) for c in painted])
        finally:
            decimate.reduce = real

    def test_texture_files_in_a_mod_are_shared_and_go_with_their_last_model(self):
        f, r = self.car("shared.glb", [self.material()], [picture(64, 32, lambda x, y: (x * 4, y * 8, 128))])
        one = r["spec"]
        two = copy.deepcopy(one)
        two["unit_id"] = two["label"] = "other"
        mod = make_mod(self.dir / "local" / "shared_mod", "mycar", "other", 20, 20)
        nd = mod / "nimby3d"
        res = self.api.export([one, two], str(mod))
        whole = self.textures_in(mod)
        self.assertEqual((len(whole), [m["textures"] for m in res["models"]]), (1, [1, 1]))      # one file for the two models
        stray = nd / ("tex_" + "0" * 24 + ".png")
        stray.write_bytes(b"not of this exporter's models")
        # exported again as it is: the texture file is neither written again nor put into the backup
        stamp = (nd / whole[0]).stat().st_mtime_ns
        res = self.api.export([one, two], str(mod))
        self.assertNotIn(whole[0], {w["name"] for w in res["written"]})
        self.assertEqual(((nd / whole[0]).stat().st_mtime_ns, res["removed"]), (stamp, []))
        kept = Path(res["backup"]) / "nimby3d"
        self.assertTrue(not (kept / whole[0]).exists() and (kept / "mycar_lod0.gov").is_file(), sorted(p.name for p in kept.iterdir()))
        # one model with a smaller picture: its file is new, the other model's stays
        small = copy.deepcopy(one)
        small["import"]["texture_size"] = 16
        res = self.api.export(small, str(mod))
        both = self.textures_in(mod)
        self.assertEqual((len(both), res["removed"], res["check"]["valid"]), (3, [], True))     # (the two, and the stray one)
        new = next(n for n in both if n not in whole and n != stray.name)
        self.assertIn(new, {w["name"] for w in res["written"]})
        self.assertEqual([[t["file"] for t in m["variants"][0]["textures"]] for m in self.manifest(mod)["models"]], [[new], whole])
        # the other model too: the large picture's file goes with the last model that named it, into the backup
        small["unit_id"] = small["label"] = "other"
        res = self.api.export(small, str(mod))
        self.assertEqual((res["removed"], self.textures_in(mod), res["check"]["valid"]), (whole, sorted([new, stray.name]), True))
        self.assertTrue((Path(res["backup"]) / "nimby3d" / whole[0]).is_file())
        self.assertEqual(stray.read_bytes(), b"not of this exporter's models")                    # a file no model of the manifest named is never touched

    def test_the_mod_check_reads_textures_as_the_addon_does(self):
        f, r = self.car("checked.glb", [self.material("a"), self.material("b", texture=None)], [picture(8, 4, self.LIVERY)],
                        [uv_box(0, -10, 0, 0.3, 3.5, -1.4, 1.4), uv_box(1, 0, 10, 0.3, 3.5, -1.4, 1.4)])
        mod = make_mod(self.dir / "local" / "checked_mod", "mycar", "other", 20, 20)
        self.assertTrue(self.api.export(r["spec"], str(mod))["check"]["valid"])
        nd = mod / "nimby3d"
        mp = nd / "manifest.json"
        raw = mp.read_bytes()
        good = json.loads(raw)["models"][0]["variants"][0]["textures"][0]
        sources = "\n".join(p.read_text("utf-8") for p in ADDON_SOURCES)

        def check(listed, lod=0):
            """what the check says of the model when level `lod`'s list is this: (the record, the log's lines about it)"""
            doc = json.loads(raw)
            doc["models"][0]["variants"][lod]["textures"] = listed
            mp.write_bytes(json.dumps(doc).encode("utf-8"))
            try:
                v = self.api.validate_mod(str(mod))
                json.dumps(v, allow_nan=False)
            finally:
                mp.write_bytes(raw)
            rec = v["models"][0]
            self.assertTrue(rec["used"] and v["loads"], v)                           # a texture never takes the model away
            return rec, [line for line in v["log_lines"] if line.startswith("checked_mod/mycar: ")], v

        def file(name, data):
            (nd / name).write_bytes(data)
            return {**good, "file": name, "sha256": hashlib.sha256(data).hexdigest()}

        def header(w, h, depth=8, colour=2, interlace=0):
            ihdr = struct.pack(">IIBBBBB", w, h, depth, colour, 0, 0, interlace)
            return b"\x89PNG\r\n\x1a\n" + struct.pack(">I", 13) + b"IHDR" + ihdr + struct.pack(">I", zlib.crc32(b"IHDR" + ihdr) & 0xFFFFFFFF)
        end = struct.pack(">I", 0) + b"IEND" + struct.pack(">I", zlib.crc32(b"IEND") & 0xFFFFFFFF)
        e2 = "entry 2 of level 0's textures"
        cases = [
            # (the level's list, the add-on's issue codes, its words after "mod/unit: ", the parts of them its source has as they stand)
            ({"material": 0}, ["texture_list"], "level 0's textures is not a list; its materials keep their plain colours", ["'s textures is not a list; its materials keep their plain colours"]),
            ([good, {"material": 1, "file": "x.png"}], ["texture_entry_incomplete"],
             f"x.png: {e2} is skipped: it needs a material's number, a plain file name and a hash; a wrap mode must be repeat, clamp or mirror, a factor four numbers from 0 to 1",
             [" is skipped: it needs a material's number, a plain file name and a hash; "]),
            ([good, {**good, "material": 1, "wrap_s": "wrap"}], ["texture_entry_incomplete"], None, []),
            ([good, {**good, "material": 1, "factor": [1, 1, 1, 2]}], ["texture_entry_incomplete"], None, []),
            ([good, {**good, "material": 1, "file": "../x.png"}], ["texture_entry_incomplete"], None, []),
            ([good, {**good, "material": 2}], ["texture_material"], f"{good['file']}: {e2} is skipped: it names material 2, and the level has 2", [" is skipped: it names material ", ", and the level has "]),
            ([good, good], ["texture_material"], f"{good['file']}: {e2} is skipped: material 0 is given a texture a second time, and the first is kept",
             [" is given a texture a second time, and the first is kept"]),
            ([{**good, "file": "gone.png"}], ["texture_unreadable"], "gone.png: it cannot be read; the material keeps its plain colour", ['"it cannot be read"', "; the material keeps its plain colour"]),
            ([{**good, "sha256": "0" * 64}], ["texture_hash_mismatch"], f"{good['file']}: it is not the file the manifest names (its hash differs); the material keeps its plain colour",
             ["it is not the file the manifest names (its hash differs)"]),
            ([file("t_jpeg.png", b"\xff\xd8\xff\xe0" + bytes(60))], ["texture_not_png"], "t_jpeg.png: it is not a PNG file; the material keeps its plain colour", ['"not a PNG file"']),
            ([file("t_deep.png", header(4, 4, depth=16) + end)], ["texture_format"],
             "t_deep.png: it is not a PNG of 8 bits a channel, RGB or RGBA, without interlacing; the material keeps its plain colour", ['"not a PNG of 8 bits a channel, RGB or RGBA, without interlacing"']),
            ([file("t_laced.png", header(4, 4, interlace=1) + end)], ["texture_format"], None, []),
            ([file("t_wide.png", header(2049, 4) + end)], ["texture_size"], "t_wide.png: it is more than 2048 pixels a side; the material keeps its plain colour", ['"more than 2048 pixels a side"']),
            ([file("t_none.png", header(0, 4) + end)], ["texture_broken"], "t_none.png: it is a texture of no size; the material keeps its plain colour", ['"a texture of no size"']),
            ([file("t_short.png", header(4, 4))], ["texture_broken"], "t_short.png: it is a PNG file that ends too early; the material keeps its plain colour", ['"a PNG file that ends too early"']),
            ([file("t_empty.png", header(4, 4) + end)], ["texture_broken"],
             "t_empty.png: it is a PNG file whose pixels cannot be unpacked, or are not as many as its size says; the material keeps its plain colour",
             ['"a PNG file whose pixels cannot be unpacked, or are not as many as its size says"']),
            ([good] + [{"material": 1}] * 256, ["texture_entry_incomplete", "limit_variant_textures"], "level 0's list names more textures than a level may (256); the rest are not read",
             ["'s list names more textures than a level may ("]),
        ]
        for listed, codes, words, parts in cases:
            rec, lines, v = check(listed)
            if codes is not None:
                self.assertEqual(rec["texture_issues"], codes, lines)
            if words is not None:
                self.assertIn("checked_mod/mycar: " + words, lines)
                self.assertTrue(any(words in w["en"] and CJK.search(w["zh"]) for w in v["warnings"]), v["warnings"])
            for part in parts:
                self.assertIn(part, sources, "the add-on's source no longer has these words")
        # a PNG whose rows are filtered in no known way (its checksums are not looked at)
        bad = b"".join(b"\7" + bytes(12) for y in range(4))
        odd = header(4, 4) + struct.pack(">I", len(zlib.compress(bad))) + b"IDAT" + zlib.compress(bad) + bytes(4) + end
        self.assertEqual(modcheck.texture_refusal(odd), ("texture_broken", "a PNG file with a row filtered in no known way"))
        rec, lines, v = check([file("t_filter.png", odd)])
        self.assertEqual(rec["texture_issues"], ["texture_broken"])
        self.assertIn("checked_mod/mycar: t_filter.png: it is a PNG file with a row filtered in no known way; the material keeps its plain colour", lines)
        self.assertIn('"a PNG file with a row filtered in no known way"', sources)
        self.assertEqual(modcheck.texture_refusal(bytes((24 << 20) + 1)), ("texture_too_large", "larger than a texture's file may be (24 MB)"))
        self.assertIn('"larger than a texture\'s file may be (24 MB)"', sources)
        self.assertIsNone(modcheck.texture_refusal((nd / good["file"]).read_bytes()))
        # the model with its list as it was exported: no issue, and the line the add-on writes
        rec, lines, v = check([good])
        self.assertEqual((rec["textures"], rec["texture_issues"], lines), (1, [], ["checked_mod/mycar: 3 levels, 24 / 24 / 24 triangles, 1 texture"]))
        self.assertIn('", %zu texture%s"', sources)


def images_light(png: bytes):
    """The colour a picture comes to on the whole (linear), as trainmodel/images.py works it out."""
    from trainmodel import images
    return images.texture(png).light[:3]


if __name__ == "__main__":
    unittest.main(verbosity=2)
