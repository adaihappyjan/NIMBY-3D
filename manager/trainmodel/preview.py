"""A built model as a compact mesh for the editor's WebGL viewer.

Positions are quantised to 16 bits over the model's extent, normals to 8 bits; per vertex a material
index, a door index (0: not a door leaf; k: the k-th entry of "doors", whose slide vector says where
it goes when its side opens) and a group (0 body, 1 interior, 2 door leaf, 3 running gear, 4 the
interior wall lining). Each
array is base64 of little-endian bytes. Indices: opaque triangles first, then glass.

A level drawn with textures (an imported model's: glbimport.py) has besides: "uv", two floats a
vertex; "textures", the texture files it is drawn with ({"id": the file's SHA-256, which
TrainsApi.texture gives the picture for, "width", "height", "alpha"}); "runs", the triangles in the
order they are drawn, each run {"first", "count" (indices), "texture": its number in "textures" or
-1, "wrap_s", "wrap_t"}, the opaque runs before the glass; and for each material that has one its
"texture" and the "tint" (colour and "tint_alpha") its texture is multiplied with - its "color" is
then what it looks like on the whole, the texture's mean colour times the tint. A level without
textures has none of these, and is what it ever was.
"""
from __future__ import annotations

import base64
import sys
from array import array

from . import materials as mats

GROUPS = {"interior": 1, "door_leaf": 2, "bogie": 3, "wheelset": 3, "coupler": 3}


def _b64(arr: array) -> str:
    if sys.byteorder != "little":
        arr = array(arr.typecode, arr)
        arr.byteswap()
    return base64.b64encode(arr.tobytes()).decode("ascii")


def encode(c) -> dict:
    m = c.m
    parts = m.parts
    at = []
    door_of = []
    doors = []
    group_of = []
    for i, p in enumerate(parts):
        t = list(p["translation"])
        if p["parent"] is not None:
            t = [t[k] + at[p["parent"]][k] for k in range(3)]
        at.append(t)
        # the nearest door leaf up the tree moves this part
        dd = 0
        g = 4 if p["extras"].get("detail") == "lining" else GROUPS.get(p["extras"]["role"], 0)
        qq = i
        while qq is not None:
            ex = parts[qq]["extras"]
            if ex["role"] == "door_leaf":
                if qq == i:
                    doors.append({"side": {"left": 1, "right": 2}.get(ex.get("side"), 0),
                                  "slide": [ex["slide_axis"][k] * ex["travel_m"] for k in range(3)], "part": p["name"]})
                    dd = len(doors)
                else:
                    dd = door_of[qq]
                g = 2
                break
            qq = parts[qq]["parent"]
        door_of.append(dd)
        group_of.append(g)
    pos, nrm = [], []
    mat_ids = array("B")
    door_ids = array("B")
    groups = array("B")
    opaque, glass = [], []
    blend = [mt["blend"] for mt in c.materials]
    painted = getattr(c, "textures", None) or {}
    uvs = array("f")
    files = []          # the texture files, in the order the materials first name them
    runs = {}           # (glass, the texture's number, wrap_s, wrap_t) -> its indices, in the order the runs first come
    for mat in sorted(painted):
        if painted[mat]["texture"].sha256 not in [t.sha256 for t in files]:
            files.append(painted[mat]["texture"])
    number = {t.sha256: k for k, t in enumerate(files)}
    for i, p in enumerate(parts):
        ox, oy, oz = at[i]
        for mat, prim in sorted(p["primitives"].items()):
            base = len(pos)
            for v in prim["vertices"]:
                pos.append((v[0] + ox, v[1] + oy, v[2] + oz))
                nrm.append((v[3], v[4], v[5]))
            n = len(prim["vertices"])
            mat_ids.extend([mat] * n)
            door_ids.extend([min(door_of[i], 255)] * n)
            groups.extend([group_of[i]] * n)
            if not painted:
                (glass if blend[mat] else opaque).extend(base + k for k in prim["indices"])
                continue
            t = painted.get(mat)
            if t is None:
                uvs.extend([0.0, 0.0] * n)
                how = (blend[mat], -1, "repeat", "repeat")
            else:
                for v in prim["vertices"]:
                    uvs.append(_f32(v[6]))
                    uvs.append(_f32(v[7]))
                how = (blend[mat], number[t["texture"].sha256], t["wrap_s"], t["wrap_t"])
            runs.setdefault(how, []).extend(base + k for k in prim["indices"])
    run_list = []
    for how, idx_ in sorted(runs.items(), key=lambda r: r[0][0]):     # (the opaque runs first; each kind in the order it came)
        dst = glass if how[0] else opaque
        run_list.append({"first": len(dst) + (len(opaque) if how[0] else 0), "count": len(idx_), "texture": how[1], "wrap_s": how[2], "wrap_t": how[3]})
        dst.extend(idx_)
    count = len(pos)
    if count == 0:
        lo = [0.0, 0.0, 0.0]
        hi = [1.0, 1.0, 1.0]
    else:
        lo = [min(pv[k] for pv in pos) for k in range(3)]
        hi = [max(pv[k] for pv in pos) for k in range(3)]
    span = [max(hi[k] - lo[k], 1e-6) for k in range(3)]
    qpos = array("H")
    for pv in pos:
        qpos.extend(int(round((pv[k] - lo[k]) / span[k] * 65535)) for k in range(3))
    qn = array("b")
    for nv in nrm:
        qn.extend(max(-127, min(127, int(round(x * 127)))) for x in nv)
    idx = opaque + glass
    index_type = "u16" if count <= 65535 else "u32"
    ia = array("H" if index_type == "u16" else "I", idx)
    if ia.itemsize != (2 if index_type == "u16" else 4):
        ia = array("L", idx)
    materials = []
    for k, mt in enumerate(c.materials):
        materials.append({"key": mt["key"], "name": mt["name"], "color": mats.hex_of(mt["rgba"][:3]), "alpha": mt["rgba"][3],
                          "emissive": mats.hex_of(mt["emissive"]) if any(mt["emissive"]) else None,
                          "metallic": mt["metallic"], "roughness": mt["roughness"], "blend": mt["blend"]})
        if k in painted:
            factor = painted[k]["factor"]
            materials[-1].update(texture=number[painted[k]["texture"].sha256], tint=mats.hex_of(factor[:3]), tint_alpha=factor[3])
    extra = {}
    if painted:
        extra = {"uv": _b64(uvs), "runs": run_list,
                 "textures": [{"id": t.sha256, "width": t.width, "height": t.height, "alpha": t.alpha, "bytes": len(t.png)} for t in files]}
    return {
        "lod": m.lod,
        "count": count,
        "min": lo, "max": hi,
        "positions": _b64(qpos),
        "normals": _b64(qn),
        "material": _b64(mat_ids),
        "door": _b64(door_ids),
        "group": _b64(groups),
        "indices": _b64(ia),
        "index_type": index_type,
        "opaque": len(opaque),
        "triangles": len(idx) // 3,
        "materials": materials,
        "doors": doors,
        "parts": [{"name": p["name"], "role": p["extras"]["role"]} for p in parts],
        **extra,
    }


def _f32(x: float) -> float:
    """A texture coordinate as a float of 32 bits holds it (one too large for that is of no texture: 0)."""
    return x if -1e30 < x < 1e30 else 0.0
