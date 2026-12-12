"""Your own model: a GLB (glTF 2.0 binary, as Blender exports it) turned into GOV2 parts.

Standard library only. What is read: the scene's nodes (their hierarchy, translation, rotation, scale
or matrix), meshes (triangles: POSITION, NORMAL, TEXCOORD_0, indices) and materials (base colour
factor and base colour texture, metallic, roughness, emissive, alpha mode, double sided). Skins,
morph targets, animations, cameras and lights are not used.

A material's base colour texture (a PNG or JPEG picture inside the file, laid out by TEXCOORD_0) is
kept: images.py makes the texture file the add-on reads of it, no larger than import.texture_size
pixels a side (1024 without one, 2048 at most), and the material is drawn with it, multiplied by
its base colour factor. How the texture goes on past its edges (the sampler's wrap modes: repeat,
clamp, mirrored repeat) is kept; a KHR_texture_transform (offset, rotation, scale) is worked into
the texture coordinates here. Every other map (normal, metal and roughness, occlusion, glow), a
second set of texture coordinates, cut-out transparency (alpha mode MASK) and pictures of another
kind (WebP, KTX2) are not used: the importer says so, and the material keeps its plain colour.
The plain colour of a material that has a texture is its texture's mean colour times the factor:
what an add-on that does not know textures shows, what is shown when a texture file is lost, and
what the material is with import.textures false, when no texture is used at all (a model whose
colours are all in its textures has white factors: it is not to come out white).
The add-on draws at most 16 texture files a model: of more, those that cover the most surface.

GOV2 parts have no rotation of their own, so every node's rotation and scale are baked into its
vertices; a part keeps only its origin (where wheelsets and bogies turn, from where doors slide).

A node's role comes from its custom properties (glTF "extras", Blender: Object Properties ->
Custom Properties, exported with Include -> Custom Properties), else from its name:

  door_left_*, door_right_*   a door leaf on the left (-Z) / right (+Z) side; it slides along
                              slide_axis (property; or _fwd / _back at the end of the name: +X / -X;
                              else away from the nearest leaf beside it) by travel_m (property; else
                              its own length), open_seconds / close_seconds (1.6 / 0.7)
  bogie_*                     turns about its origin around +Y
  wheelset_*, wheels_*, axle_*  turns about its origin around +Z; radius_m (property; else half its height)
  interior_*                  left out at LOD2 (and kept at LOD0/1)
  coupler_*                   a coupler
  detail_*                    left out at LOD1 and LOD2 when they are made from LOD0
  anything else               a static part of the body

LOD1 and LOD2 without a file of their own are made from LOD0: parts smaller than import.lod1_drop_below /
lod2_drop_below (and detail_*, and at LOD2 the interior) are left out, and what stays is brought down to a number of
triangles by collapsing edges (decimate.py). That number is import.lod1_triangles / lod2_triangles, or without one
about half of LOD0's triangles for LOD1 and 15 % for LOD2, as the GO example's own levels are (within 2,000 to 8,000
and 600 to 2,500). import.lod1_cell / lod2_cell is how far (metres) the surface may move for it: without one, half a
pixel of a 1080-line screen at the nearest distance the add-on shows that level from; 0: the level is not simplified.

A material is glass (blended, both sides) when its alpha mode is BLEND, or its name says glass or
window and its alpha is below 1.

The model must be in metres, +X the front, +Y up, +Z right, the origin at the middle of the vehicle on
the rail head (Blender: front along +X, top along +Z, the right side towards -Y; export glTF 2.0 with
+Y Up). check() says where an import breaks these rules.

A file is data from anywhere (a mod may bring one): whatever is wrong with it ends in a GlbError that
says what, never in another exception, and no more is read than the add-on could draw (MAX_* below),
so a few hundred bytes cannot ask for gigabytes or for hours. Compressed files (Draco, meshopt) are
named as such: this reader has no decoder for them.
"""
from __future__ import annotations

import base64
import json
import math
import os
import re
import struct
import sys
import threading
from array import array
from pathlib import Path

from .geometry import Model, total
from . import decimate
from . import images
from . import materials as mats
from .spec import is_network_path

MAX_GLB = 300 << 20
MAX_JSON = 32 << 20
# The add-on's own limits per model (src/vehicle_models.h): what is over them could never be drawn, so
# it is refused while reading rather than built first.
MAX_PARTS = 4096
MAX_MATERIALS = 256
MAX_VERTICES = 1000000
MAX_INDICES = 3000000
MAX_NODES = 65536
MAX_DOOR_LEAVES = 512
MAX_PRIMITIVES = 262144     # primitives looked at in one file, drawn or not
MAX_CHUNKS = 64             # parts of the GLB container (a GLB has two)
MAX_WARNINGS = 200
MAX_NAME = 200      # bytes of a part's or a material's name (GOV2 takes 4096, a spec's material name 200)
MAX_PICTURE = 128 << 20     # bytes of one picture file inside a .glb
MODEL_TEXTURES = 16         # the texture files the add-on draws one model with (src/model_textures.h, kModelTextures)
WRAP_WORDS = {10497: "repeat", 33071: "clamp", 33648: "mirror"}   # glTF's sampler wrap modes, as the manifest names them
OTHER_SOURCES = ("KHR_texture_basisu", "EXT_texture_webp", "EXT_texture_avif", "MSFT_texture_dds")
# Whether LOD2 is drawn with the textures too. It is: see the note at build().
LOD2_TEXTURES = True
GLB_MAGIC = 0x46546C67
JSON_CHUNK = 0x4E4F534A
BIN_CHUNK = 0x004E4942
COMP = {5120: ("b", 1), 5121: ("B", 1), 5122: ("h", 2), 5123: ("H", 2), 5125: ("I", 4), 5126: ("f", 4)}
NCOMP = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4, "MAT2": 4, "MAT3": 9, "MAT4": 16}
NORM_DIV = {"b": 127.0, "B": 255.0, "h": 32767.0, "H": 65535.0}
INDEX_TYPES = (5121, 5123, 5125)
RIG_KEYS = ("role", "detail", "slide_axis", "travel_m", "side", "animation_ready", "open_seconds", "close_seconds", "rotation_axis", "radius_m")
RIG_ROLES = ("door_leaf", "bogie", "wheelset", "coupler", "vehicle_root")
# the bindings each role has (a binding on a part of another role means nothing, and is left out)
ROLE_KEYS = {"door_leaf": ("slide_axis", "travel_m", "side", "animation_ready", "open_seconds", "close_seconds"),
             "bogie": ("rotation_axis",), "wheelset": ("rotation_axis", "radius_m")}
COMPRESSION = {"KHR_draco_mesh_compression": "Draco", "EXT_meshopt_compression": "meshopt", "KHR_meshopt_compression": "meshopt"}
# extensions a file may require without changing how its meshes are stored
PLAIN_EXTENSIONS = ("KHR_mesh_quantization", "KHR_lights_punctual", "KHR_xmp_json_ld", "KHR_animation_pointer")
PLAIN_EXTENSION_FAMILIES = ("KHR_materials_", "KHR_texture_", "EXT_texture_")


class GlbError(ValueError):
    """A file that cannot be imported: str() says why in English, .zh in Chinese."""

    def __init__(self, message, zh=None):
        super().__init__(message)
        self.zh = zh or None


def _msg(en, zh, **kw):
    return {"en": en.format(**kw), "zh": zh.format(**kw)}


def _real(v):
    return isinstance(v, (int, float)) and not isinstance(v, bool) and math.isfinite(v)


def _reals(v, n):
    return isinstance(v, list) and len(v) == n and all(_real(x) for x in v)


def _index(v, n):
    return isinstance(v, int) and not isinstance(v, bool) and 0 <= v < n


def _objects(doc, key):
    v = doc.get(key)
    if v is None:
        return []
    if not isinstance(v, list) or not all(isinstance(x, dict) for x in v):
        raise GlbError(f'the file\'s "{key}" is not a list of objects: not a glTF 2.0 file', f'文件里的 "{key}" 不是对象列表：不是 glTF 2.0 文件')
    return v


def _text(v, limit=MAX_NAME):
    """A name as GOV2 can hold it: text that encodes as UTF-8, of at most `limit` bytes ("" for anything else)."""
    if not isinstance(v, str):
        return ""
    try:
        b = v.encode("utf-8")
    except UnicodeEncodeError:
        b = v.encode("utf-8", errors="replace")
        v = b.decode("utf-8")
    if len(b) > limit:
        v = b[:limit].decode("utf-8", errors="ignore")
    return v


def _compressed(name):
    kind = COMPRESSION[name]
    return GlbError(f"the file's meshes are compressed with {kind} ({name}), which this importer cannot read: export it again without "
                    "compression (Blender's glTF export: untick Compression under Data)",
                    f"文件的网格用 {kind}（{name}）压缩了，本导入器读不了：请不压缩重新导出（Blender 的 glTF 导出选项：取消勾选 Data 下的 Compression）")


# ---------------------------------------------------------------- reading the file

def parse(data: bytes):
    """(the glTF JSON, [buffers as bytes])"""
    if len(data) > MAX_GLB:
        raise GlbError("the file is larger than 300 MB", "文件超过 300 MB")
    if data[:1] == b"{" or data[:3] == b"\xef\xbb\xbf":
        raise GlbError("this is a .gltf text file: export as glTF Binary (.glb) instead", "这是 .gltf 文本文件：请导出为 glTF Binary（.glb）")
    if len(data) < 20:
        raise GlbError("not a GLB file (too short)", "不是 GLB 文件（太短）")
    magic, version, length = struct.unpack_from("<III", data, 0)
    if magic != GLB_MAGIC:
        raise GlbError("not a GLB file (it does not start with glTF)", "不是 GLB 文件（开头不是 glTF）")
    if version != 2:
        raise GlbError(f"a GLB of version {version}: only glTF 2.0 is read", f"GLB 版本为 {version}：只读 glTF 2.0")
    off, end = 12, min(length, len(data))
    doc, binary = None, None
    chunks = 0
    while off + 8 <= end:
        chunks += 1
        if chunks > MAX_CHUNKS:
            raise GlbError(f"the GLB is made of more than {MAX_CHUNKS} parts: not a file a glTF exporter writes", f"GLB 里的数据块超过 {MAX_CHUNKS} 个：不是 glTF 导出器写出的文件")
        clen, ctype = struct.unpack_from("<II", data, off)
        off += 8
        chunk = data[off:off + clen]
        off += clen
        if ctype == JSON_CHUNK and doc is None:
            if len(chunk) > MAX_JSON:
                raise GlbError("the GLB's JSON part is larger than 32 MB", "GLB 的 JSON 部分超过 32 MB")
            try:
                doc = json.loads(chunk.decode("utf-8").rstrip(" \0"))
            except RecursionError:
                raise GlbError("the GLB's JSON cannot be read: it is nested too deeply", "读不了 GLB 的 JSON：嵌套太深") from None
            except (UnicodeDecodeError, ValueError) as ex:
                raise GlbError(f"the GLB's JSON cannot be read: {ex}", f"读不了 GLB 的 JSON：{ex}") from None
        elif ctype == BIN_CHUNK and binary is None:
            binary = chunk
    if not isinstance(doc, dict):
        raise GlbError("the GLB has no JSON chunk", "GLB 里没有 JSON 部分")
    # what the file says a reader must understand
    required = doc.get("extensionsRequired")
    for name in required if isinstance(required, list) else []:
        if not isinstance(name, str):
            continue
        if name in COMPRESSION:
            raise _compressed(name)
        if name not in PLAIN_EXTENSIONS and not name.startswith(PLAIN_EXTENSION_FAMILIES):
            raise GlbError(f"the file needs the glTF extension {_text(name)}, which this importer does not read",
                           f"文件需要 glTF 扩展 {_text(name)}，本导入器不支持")
    buffers = []
    for i, b in enumerate(_objects(doc, "buffers")):
        uri = b.get("uri")
        if uri is None:
            ext = b.get("extensions")
            for name in COMPRESSION:
                if isinstance(ext, dict) and name in ext:
                    raise _compressed(name)
            # (glTF: only the first buffer may be the GLB's own binary part)
            if i != 0:
                raise GlbError(f"buffer {i} has no data in the file", f"缓冲区 {i} 在文件里没有数据")
            if binary is None:
                raise GlbError("the GLB names a binary buffer but has none", "GLB 引用了二进制缓冲区，但文件里没有")
            buffers.append(binary)
        elif isinstance(uri, str) and uri.startswith("data:"):
            try:
                buffers.append(base64.b64decode(uri.split(",", 1)[1]))
            except (IndexError, ValueError):
                raise GlbError(f"buffer {i} has a data URI that cannot be read", f"缓冲区 {i} 的 data URI 读不了") from None
        else:
            raise GlbError(f"buffer {i} is in another file ({_text(uri) or '?'}): export as glTF Binary (.glb), which keeps everything in one file",
                           f"缓冲区 {i} 在另一个文件里（{_text(uri) or '?'}）：请导出为 glTF Binary（.glb），所有数据都在一个文件里")
    return doc, buffers


def accessor(doc, buffers, index, indices=False):
    """An accessor as a flat list of numbers and its number of components. indices: it must hold
    whole numbers without a sign, one per entry (a primitive's triangle list)."""
    accs = doc.get("accessors")
    if not isinstance(accs, list) or not _index(index, len(accs)) or not isinstance(accs[index], dict):
        raise GlbError(f"accessor {_text(str(index), 40)} does not exist", f"访问器 {_text(str(index), 40)} 不存在")
    a = accs[index]
    if "sparse" in a:
        raise GlbError("sparse accessors are not supported (Blender does not write them for meshes)", "不支持稀疏访问器（Blender 导出网格时不会写）")
    ctype, kind = a.get("componentType"), a.get("type")
    fmt, size = COMP.get(ctype, (None, 0)) if isinstance(ctype, int) else (None, 0)
    n = NCOMP.get(kind) if isinstance(kind, str) else None
    if fmt is None or n is None:
        raise GlbError(f"accessor {index} has a type this importer does not read", f"访问器 {index} 的类型本导入器不支持")
    if indices and (n != 1 or ctype not in INDEX_TYPES):
        raise GlbError(f"accessor {index} is used as a triangle list but does not hold whole numbers without a sign",
                       f"访问器 {index} 被用作三角形索引，但里面不是无符号整数")
    count = a.get("count")
    if not isinstance(count, int) or isinstance(count, bool) or count < 0:
        raise GlbError(f"accessor {index} has a count that is not a whole number", f"访问器 {index} 的 count 不是非负整数")
    if count * n > MAX_INDICES:
        raise GlbError(f"accessor {index} holds {count:,} entries: more than the add-on takes in one model "
                       f"({MAX_VERTICES:,} vertices, {MAX_INDICES:,} indices)",
                       f"访问器 {index} 有 {count:,} 项：超过附加组件每个模型的上限（{MAX_VERTICES:,} 个顶点、{MAX_INDICES:,} 个索引）")
    if "bufferView" not in a:
        # (glTF: all zeros, or filled in by an extension: how Draco-compressed meshes are stored)
        raise GlbError(f"accessor {index} has no data in the file (compressed meshes are stored so): export without compression "
                       "(Blender's glTF export: untick Compression under Data)",
                       f"访问器 {index} 在文件里没有数据（压缩过的网格就是这样存的）：请不压缩重新导出（Blender 的 glTF 导出选项：取消勾选 Data 下的 Compression）")
    views = doc.get("bufferViews")
    if not isinstance(views, list) or not _index(a["bufferView"], len(views)) or not isinstance(views[a["bufferView"]], dict):
        raise GlbError(f"accessor {index} names a bufferView that does not exist", f"访问器 {index} 引用的 bufferView 不存在")
    bv = views[a["bufferView"]]
    for name in COMPRESSION:
        if isinstance(bv.get("extensions"), dict) and name in bv["extensions"]:
            raise _compressed(name)
    if not _index(bv.get("buffer", 0), len(buffers)):
        raise GlbError(f"accessor {index} names a buffer that does not exist", f"访问器 {index} 引用的缓冲区不存在")
    buf = buffers[bv.get("buffer", 0)]
    elem = size * n
    stride = bv.get("byteStride") or elem
    offsets = (bv.get("byteOffset", 0), a.get("byteOffset", 0), stride)
    if not all(isinstance(v, int) and not isinstance(v, bool) and v >= 0 for v in offsets) or stride < elem:
        raise GlbError(f"accessor {index} has an offset or a stride that cannot be", f"访问器 {index} 的偏移或步长不合法")
    start = offsets[0] + offsets[1]
    if count and start + stride * (count - 1) + elem > len(buf):
        raise GlbError(f"accessor {index} reaches past the end of its buffer", f"访问器 {index} 超出了缓冲区末尾")
    arr = array(fmt)
    if stride == elem:
        arr.frombytes(buf[start:start + count * elem])
    else:
        arr.frombytes(b"".join(buf[start + k * stride:start + k * stride + elem] for k in range(count)))
    if sys.byteorder != "little":
        arr.byteswap()
    if fmt == "f" and not math.isfinite(sum(arr)):
        raise GlbError(f"accessor {index} holds a number that is not finite (NaN or infinity)", f"访问器 {index} 里有非有限的数（NaN 或无穷大）")
    if a.get("normalized") and fmt in NORM_DIV:
        d = NORM_DIV[fmt]
        return [max(v / d, -1.0) for v in arr], n
    return arr, n


# ---------------------------------------------------------------- transforms (3x3 row-major + translation)

IDENTITY = ((1.0, 0.0, 0.0), (0.0, 1.0, 0.0), (0.0, 0.0, 1.0))


def _is_identity(L):
    return all(L[r][c] == (1.0 if r == c else 0.0) for r in range(3) for c in range(3))


def _mul(A, B):
    return tuple(tuple(total(A[r][k] * B[k][c] for k in range(3)) for c in range(3)) for r in range(3))


def _apply(L, v):
    return (L[0][0] * v[0] + L[0][1] * v[1] + L[0][2] * v[2],
            L[1][0] * v[0] + L[1][1] * v[1] + L[1][2] * v[2],
            L[2][0] * v[0] + L[2][1] * v[1] + L[2][2] * v[2])


def _local(node, index=0):
    """(L, t, translation as given or None) of a node."""
    if "matrix" in node:
        m = node["matrix"]
        if not _reals(m, 16):
            raise GlbError(f"node {index} has a matrix that is not 16 numbers", f"节点 {index} 的 matrix 不是 16 个数")
        L = tuple(tuple(float(m[c * 4 + r]) for c in range(3)) for r in range(3))
        return L, (m[12], m[13], m[14]), None
    t = node.get("translation") or [0, 0, 0]
    rotation = node.get("rotation") or [0, 0, 0, 1]
    s = node.get("scale") or [1, 1, 1]
    if not (_reals(t, 3) and _reals(rotation, 4) and _reals(s, 3)):
        raise GlbError(f"node {index} has a translation, rotation or scale that is not numbers", f"节点 {index} 的平移、旋转或缩放不是数字")
    x, y, z, w = rotation
    if (x, y, z, w) == (0, 0, 0, 1):
        R = IDENTITY
    else:
        R = ((1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)),
             (2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)),
             (2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)))
    if list(s) == [1, 1, 1]:
        L = R
    else:
        L = tuple(tuple(R[r][c] * s[c] for c in range(3)) for r in range(3))
    return L, tuple(t), (list(t) if "translation" in node else [0, 0, 0])


def _inverse_transpose(L):
    a, b, c = L
    det = a[0] * (b[1] * c[2] - b[2] * c[1]) - a[1] * (b[0] * c[2] - b[2] * c[0]) + a[2] * (b[0] * c[1] - b[1] * c[0])
    if abs(det) < 1e-12:
        return None
    inv = [[(b[1] * c[2] - b[2] * c[1]) / det, (a[2] * c[1] - a[1] * c[2]) / det, (a[1] * b[2] - a[2] * b[1]) / det],
           [(b[2] * c[0] - b[0] * c[2]) / det, (a[0] * c[2] - a[2] * c[0]) / det, (a[2] * b[0] - a[0] * b[2]) / det],
           [(b[0] * c[1] - b[1] * c[0]) / det, (a[1] * c[0] - a[0] * c[1]) / det, (a[0] * b[1] - a[1] * b[0]) / det]]
    return tuple(tuple(inv[c][r] for c in range(3)) for r in range(3))


# ---------------------------------------------------------------- names and roles

def _clean_name(name: str) -> str:
    """Blender adds .001, .002 to duplicate names."""
    return re.sub(r"\.\d{3,}$", "", name or "")


def material_key(name: str, used: set) -> str:
    k = re.sub(r"[^a-z0-9_]", "_", (name or "").lower()).strip("_")
    k = re.sub(r"_+", "_", k)
    if not k or not k[0].isalpha():
        k = "m_" + k if k else "material"
    k = k[:40]
    base, n = k, 2
    while k in used:
        k = f"{base[:36]}_{n}"
        n += 1
    used.add(k)
    return k


def role_of(name: str, extras: dict):
    """(role, side, extras for the part) from custom properties, else the name."""
    ex = {k: v for k, v in extras.items() if k in RIG_KEYS} if isinstance(extras, dict) else {}
    nm = _clean_name(name).lower()
    role = _text(ex["role"], 64) if isinstance(ex.get("role"), str) else None
    side = ex.get("side")
    if not isinstance(role, str):
        if nm.startswith("door_left"):
            role, side = "door_leaf", "left"
        elif nm.startswith("door_right"):
            role, side = "door_leaf", "right"
        elif nm.startswith("bogie"):
            role = "bogie"
        elif nm.startswith(("wheelset", "wheels", "axle")):
            role = "wheelset"
        elif nm.startswith("interior"):
            role = "interior"
        elif nm.startswith("coupler"):
            role = "coupler"
        else:
            role = "static"
    if role == "door_leaf" and side not in ("left", "right"):
        side = "left" if "left" in nm else "right" if "right" in nm else None
    return role, side, ex


# ---------------------------------------------------------------- the conversion

class Imported:
    """A GLB converted: parts (as Model parts, origins and bindings), materials (GLB order), and what
    was noticed (warnings), before LOD reduction and material overrides."""

    def __init__(self):
        self.parts = []          # {"name","translation","parent","extras","primitives":{mat:{"vertices","indices"}}, "node": i, "size": diag}
        self.materials = []      # {"key","name","rgba","metallic","roughness","emissive","blend","double_sided","texture","uv"}
        self.pictures = []       # the pictures its materials' textures are: {"data": the file's bytes, "label", "made": {side: Texture or ImageProblem}}
        self.painted = {}        # by the largest side a texture may have: what _painted made of the materials' textures
        self.areas = None        # how much surface each material covers (worked out when it is first asked for)
        self.warnings = []
        self.textures = 0
        self.lighter = {}        # the levels made from this one, by their settings (made once: _lighter)
        self.lock = threading.RLock()


def convert(data: bytes, unit_id: str, scale=1.0, turn=False, offset=(0, 0, 0)) -> Imported:
    """The file as parts and materials, or GlbError saying what is wrong with it (never another exception)."""
    try:
        return _convert(data, unit_id, scale, turn, offset)
    except GlbError:
        raise
    except MemoryError:
        raise GlbError("the file is too large to read here (out of memory)", "文件太大，内存不够") from None
    except (ArithmeticError, AttributeError, LookupError, RecursionError, TypeError, ValueError, struct.error) as ex:
        # (every case known is named above; this is for the ones not thought of)
        raise GlbError(f"the file is not built as glTF 2.0 says ({type(ex).__name__}: {ex})",
                       f"文件不符合 glTF 2.0 的结构（{type(ex).__name__}: {ex}）") from None


def _wanted(nodes, children):
    """Per node: whether it or anything below it has a mesh or a role (each node looked at once,
    whatever the file's links are: a node met again, even its own ancestor, adds nothing)."""
    want = [("mesh" in nd) or (isinstance(nd.get("extras"), dict) and isinstance(nd["extras"].get("role"), str)) for nd in nodes]
    state = [0] * len(nodes)    # 0 not seen, 1 being walked, 2 done
    for first in range(len(nodes)):
        if state[first]:
            continue
        state[first] = 1
        stack = [(first, 0)]
        while stack:
            i, k = stack[-1]
            if k < len(children[i]):
                stack[-1] = (i, k + 1)
                c = children[i][k]
                if state[c] == 0:
                    state[c] = 1
                    stack.append((c, 0))
                elif state[c] == 2 and want[c]:
                    want[i] = True
            else:
                state[i] = 2
                stack.pop()
                if stack and want[i]:
                    want[stack[-1][0]] = True
    return want


def _listed(doc, key) -> list:
    """A list of the document that textures are found by, or none if it is not one: what is wrong with a texture
    never stands in the way of the model, the material is its plain colour then."""
    v = doc.get(key)
    return v if isinstance(v, list) else []


def _picture(doc, buffers, out: Imported, seen: dict, source: int) -> int:
    """The document's picture `source` as an entry of out.pictures (its number there), its bytes read once.
    An entry without bytes has the reason instead ("problem": {"en", "zh"})."""
    if source in seen:
        return seen[source]
    im = _listed(doc, "images")[source]
    data = problem = None
    if "bufferView" in im:
        views = _listed(doc, "bufferViews")
        bv = views[im["bufferView"]] if _index(im["bufferView"], len(views)) and isinstance(views[im["bufferView"]], dict) else None
        buf = buffers[bv.get("buffer", 0)] if bv is not None and _index(bv.get("buffer", 0), len(buffers)) else None
        start, length = (bv.get("byteOffset", 0), bv.get("byteLength")) if bv is not None else (0, None)
        if buf is None or not _index(start, len(buf) + 1) or not _index(length, len(buf) - start + 1):
            problem = _msg("its picture is not where the file says it is", "图片不在文件所说的位置")
        elif length > MAX_PICTURE:
            problem = _msg("its picture's file is larger than {n} MB", "图片文件超过 {n} MB", n=MAX_PICTURE >> 20)
        else:
            data = bytes(buf[start:start + length])
    elif isinstance(im.get("uri"), str) and im["uri"].startswith("data:"):
        try:
            data = base64.b64decode(im["uri"].split(",", 1)[1])
        except (IndexError, ValueError):
            problem = _msg("its picture's data URI cannot be read", "图片的 data URI 读不了")
    elif isinstance(im.get("uri"), str):
        problem = _msg("its picture is in another file ({uri}): export as glTF Binary (.glb), which keeps the pictures in the one file",
                       "图片在另一个文件里（{uri}）：请导出为 glTF Binary（.glb），图片都在同一个文件里", uri=_text(im["uri"], 80) or "?")
    else:
        problem = _msg("its picture has no data in the file", "图片在文件里没有数据")
    if data is not None:
        bad = images.refusal(data)
        if bad is not None:
            data, problem = None, {"en": bad.en, "zh": bad.zh}
    out.pictures.append({"data": data, "label": _text(im.get("name"), 80) or f"image {source}", "problem": problem, "made": {}})
    seen[source] = len(out.pictures) - 1
    return seen[source]


def _base_texture(doc, buffers, out: Imported, seen: dict, pbr: dict, name: str) -> tuple:
    """A material's base colour texture: ({"picture": its number in out.pictures, "wrap_s", "wrap_t"}, how its
    texture coordinates are to be changed for it (a, b, c, d, e, f: u' = a u + b v + e, v' = c u + d v + f; None: not
    at all)), or (None, None) with a warning when the material has none that can be used."""
    info = pbr.get("baseColorTexture")

    def plain(en, zh):
        out.warnings.append(_msg("{name}: {why}; the material keeps its plain colour", "{name}：{why_zh}；该材质保持纯色", name=name, why=en, why_zh=zh))
        return None, None
    textures = _listed(doc, "textures")
    if not isinstance(info, dict) or not _index(info.get("index"), len(textures)) or not isinstance(textures[info["index"]], dict):
        return plain("its texture is not one the file has", "它引用的贴图在文件里不存在")
    t = textures[info["index"]]
    ext = info.get("extensions") if isinstance(info.get("extensions"), dict) else {}
    tr = ext.get("KHR_texture_transform") if isinstance(ext.get("KHR_texture_transform"), dict) else {}
    if tr.get("texCoord", info.get("texCoord", 0)) != 0:
        return plain("its texture is laid out by a second set of texture coordinates (TEXCOORD_1), which is not read",
                     "它的贴图用的是第二套贴图坐标（TEXCOORD_1），这里不读取")
    # (the picture: the PNG or JPEG the texture names; if it names none, the one an extension brings, to say what it is)
    pictures = _listed(doc, "images")
    source = t.get("source")
    if source is None:
        text = t.get("extensions") if isinstance(t.get("extensions"), dict) else {}
        source = next((text[k].get("source") for k in OTHER_SOURCES if isinstance(text.get(k), dict)), None)
    if not _index(source, len(pictures)) or not isinstance(pictures[source], dict):
        return plain("its texture names no picture of the file", "它的贴图没有引用文件里的图片")
    k = _picture(doc, buffers, out, seen, source)
    if out.pictures[k]["data"] is None:
        out.pictures[k].setdefault("names", []).append(name)    # (said once for the picture, with all its materials)
        return None, None
    samplers = _listed(doc, "samplers")
    sampler = samplers[t["sampler"]] if _index(t.get("sampler"), len(samplers)) and isinstance(samplers[t["sampler"]], dict) else {}
    wraps = [sampler.get(key, 10497) for key in ("wrapS", "wrapT")]
    wraps = [WRAP_WORDS.get(v if isinstance(v, int) and not isinstance(v, bool) else 10497, "repeat") for v in wraps]
    # KHR_texture_transform: the coordinates scaled, then turned, then moved
    move = tr.get("offset") if _reals(tr.get("offset"), 2) else [0, 0]
    size = tr.get("scale") if _reals(tr.get("scale"), 2) else [1, 1]
    turn = tr.get("rotation") if _real(tr.get("rotation")) else 0
    change = None
    if (move, size, turn) != ([0, 0], [1, 1], 0):
        if max(abs(v) for v in (*move, *size, turn)) > 1e6:
            out.warnings.append(_msg("{name}: its texture transform has numbers too large to be meant: the texture is laid out without it",
                                     "{name}：贴图变换里的数字大得不合常理：贴图按没有变换来铺", name=name))
        else:
            co, si = math.cos(turn), math.sin(turn)
            change = (co * size[0], si * size[1], -si * size[0], co * size[1], float(move[0]), float(move[1]))
    return {"picture": k, "wrap_s": wraps[0], "wrap_t": wraps[1]}, change


def _convert(data, unit_id, scale, turn, offset) -> Imported:
    doc, buffers = parse(data)
    out = Imported()
    # materials
    used = set()
    pictures_seen = {}      # the document's picture -> its number in out.pictures
    other_maps = 0
    cut_out = []
    listed = _objects(doc, "materials")
    if len(listed) > MAX_MATERIALS:
        raise GlbError(f"the file has {len(listed)} materials: the add-on takes at most {MAX_MATERIALS} in one model (join materials in Blender)",
                       f"文件有 {len(listed)} 个材质：附加组件每个模型最多 {MAX_MATERIALS} 个（请在 Blender 里合并材质）")
    for i, m in enumerate(listed):
        pbr = m.get("pbrMetallicRoughness") if isinstance(m.get("pbrMetallicRoughness"), dict) else {}
        rgba = pbr.get("baseColorFactor", [1, 1, 1, 1])
        rgba = list(rgba) if isinstance(rgba, list) and len(rgba) == 4 else [1, 1, 1, 1]
        rgba = [min(1, max(0, v)) if _real(v) else 1 for v in rgba]
        em = m.get("emissiveFactor", [0, 0, 0])
        em = list(em) if _reals(em, 3) else [0, 0, 0]
        ext = m.get("extensions") if isinstance(m.get("extensions"), dict) else {}
        strength = ext.get("KHR_materials_emissive_strength")
        strength = strength.get("emissiveStrength") if isinstance(strength, dict) else None
        if _real(strength) and strength != 1:
            em = [v * strength for v in em]
        em = tuple(min(1, max(0, v)) for v in em) if any(em) else tuple(em)
        name = _text(m.get("name")) or f"material_{i}"
        texture = change = None
        if pbr.get("baseColorTexture") is not None:
            out.textures += 1
            texture, change = _base_texture(doc, buffers, out, pictures_seen, pbr, name)
        if any(m.get(k) is not None for k in ("normalTexture", "occlusionTexture", "emissiveTexture")) or pbr.get("metallicRoughnessTexture") is not None:
            other_maps += 1
        alpha_mode = m.get("alphaMode", "OPAQUE")
        if alpha_mode == "MASK" and texture is not None:
            cut_out.append(name)
        glassy = re.search(r"glass|window|glas|玻璃", name, re.I) is not None
        blend = alpha_mode == "BLEND" or (glassy and rgba[3] < 1)
        metallic, roughness = pbr.get("metallicFactor", 1), pbr.get("roughnessFactor", 1)
        out.materials.append({"key": material_key(name, used), "name": name, "rgba": rgba,
                              "metallic": min(1, max(0, metallic)) if _real(metallic) else 1, "roughness": min(1, max(0, roughness)) if _real(roughness) else 1,
                              "emissive": em, "blend": blend, "double_sided": bool(m.get("doubleSided", False)) or blend,
                              "texture": texture, "uv": change})
    default_mat = None
    # the scene's nodes
    nodes = _objects(doc, "nodes")
    if len(nodes) > MAX_NODES:
        raise GlbError(f"the file has {len(nodes):,} nodes: more than this importer reads ({MAX_NODES:,})", f"文件有 {len(nodes):,} 个节点：超过本导入器的上限（{MAX_NODES:,}）")
    children = []
    links = 0
    for i, nd in enumerate(nodes):
        ch = nd.get("children") or []
        if not isinstance(ch, list) or not all(_index(c, len(nodes)) for c in ch):
            raise GlbError(f"node {i} lists a child that does not exist", f"节点 {i} 的子节点不存在")
        ch = list(dict.fromkeys(ch))    # (a child listed twice is one child)
        links += len(ch)
        children.append(ch)
    if links > 4 * len(nodes) + 64:
        # (glTF: every node has one parent at most, so there are fewer links than nodes)
        raise GlbError(f"the file's {len(nodes):,} nodes list {links:,} children between them: glTF allows each node one parent",
                       f"文件的 {len(nodes):,} 个节点一共列出了 {links:,} 个子节点：glTF 规定每个节点最多只有一个父节点")
    scenes = _objects(doc, "scenes")
    if scenes:
        roots = (scenes[doc["scene"]] if _index(doc.get("scene", 0), len(scenes)) and "scene" in doc else scenes[0]).get("nodes") or []
        if not isinstance(roots, list) or not all(_index(r, len(nodes)) for r in roots):
            raise GlbError("the scene lists a node that does not exist", "场景里列出的节点不存在")
        roots = list(dict.fromkeys(roots))
    else:
        below = {c for ch in children for c in ch}
        roots = [i for i in range(len(nodes)) if i not in below]
    meshes = _objects(doc, "meshes")
    want = _wanted(nodes, children)
    s = float(scale)
    A = IDENTITY if s == 1 and not turn else tuple(tuple((-s if (turn and r != 1 and r == c) else s if r == c else 0.0) for c in range(3)) for r in range(3))
    A_t = tuple(float(v) for v in offset)
    adjust = not (_is_identity(A) and A_t == (0.0, 0.0, 0.0))
    # one root part: the scene's own when it is a single vehicle_root node, else one made here
    root_given = len(roots) == 1 and isinstance(nodes[roots[0]].get("extras"), dict) and nodes[roots[0]]["extras"].get("role") == "vehicle_root"
    if not root_given:
        out.parts.append({"name": unit_id, "translation": [0, 0, 0], "parent": None, "extras": {"role": "vehicle_root"}, "primitives": {}, "node": None,
                          "size": 0, "_world": (0.0, 0.0, 0.0), "_name": ""})
    names = {unit_id} if not root_given else set()
    counters = {}       # a name already taken -> the next number to try after it
    seen = set()        # nodes turned into parts: one part per node, whatever the file's links say
    again = 0
    cut_names = 0
    total_v = total_i = total_p = 0
    not_triangles = 0
    # (the nodes in the file's order, a parent before its children: a list of what is still to visit
    # rather than a function calling itself, so no depth of nesting is too much)
    todo = [(r, 0 if not root_given else None, A, A_t) for r in reversed(roots)]
    while todo:
        i, parent_part, parent_L, parent_t = todo.pop()
        if not want[i]:
            continue
        if i in seen:
            again += 1
            continue
        seen.add(i)
        if len(out.parts) >= MAX_PARTS:
            raise GlbError(f"the model has more than {MAX_PARTS} parts (objects): the add-on takes at most {MAX_PARTS} in one model (join objects in Blender)",
                           f"模型的零件（物体）超过 {MAX_PARTS} 个：附加组件每个模型最多 {MAX_PARTS} 个（请在 Blender 里合并物体）")
        n = nodes[i]
        L_l, t_l, t_given = _local(n, i)
        L_w = _mul(parent_L, L_l)
        t_w = tuple(a + b for a, b in zip(_apply(parent_L, t_l), parent_t)) if not (_is_identity(parent_L) and parent_t == (0.0, 0.0, 0.0)) else tuple(float(v) for v in t_l)
        given = n.get("name") if isinstance(n.get("name"), str) else ""
        role, side, ex = role_of(given, n.get("extras") or {})
        name = _text(given) or f"node_{i}"
        cut_names += name != (given or name)
        if name in names:
            base, k = name, counters.get(name, 2)
            while name in names:
                name = f"{base}_{k}"
                k += 1
            counters[base] = k
        names.add(name)
        # the part's origin relative to its parent part (no rotation in GOV2: a world-space difference;
        # as the file gives it when nothing above it turns or scales, so nothing is rounded on the way)
        if not adjust and _is_identity(parent_L) and t_given is not None:
            translation = list(t_given)
        else:
            pt = out.parts[parent_part]["_world"] if parent_part is not None else (0.0, 0.0, 0.0)
            translation = [t_w[k2] - pt[k2] for k2 in range(3)]
        extras = {"role": role}
        for key, v in ex.items():
            if key == "detail":
                if isinstance(v, str):
                    extras[key] = _text(v)
                elif isinstance(v, bool) or _real(v):
                    extras[key] = v
            elif key in ROLE_KEYS.get(role, ()):
                extras[key] = v
        if role == "door_leaf":
            extras["side"] = side
        part = {"name": name, "translation": translation, "parent": parent_part, "extras": extras, "primitives": {}, "node": i,
                "_world": t_w, "_name": _clean_name(given).lower()}
        out.parts.append(part)
        me = len(out.parts) - 1
        if "mesh" in n:
            if not _index(n["mesh"], len(meshes)):
                raise GlbError(f"{name}: its mesh does not exist in the file", f"{name}：它的网格在文件里不存在")
            prims = meshes[n["mesh"]].get("primitives") or []
            if not isinstance(prims, list) or not all(isinstance(pr, dict) for pr in prims):
                raise GlbError(f"{name}: its mesh's primitives are not a list of objects", f"{name}：网格的 primitives 不是对象列表")
            ident = _is_identity(L_w)
            NL = None if ident else _inverse_transpose(L_w)
            a_, b_, c_ = L_w
            mirrored = (a_[0] * (b_[1] * c_[2] - b_[2] * c_[1]) - a_[1] * (b_[0] * c_[2] - b_[2] * c_[0]) + a_[2] * (b_[0] * c_[1] - b_[1] * c_[0])) < 0
            total_p += len(prims)
            if total_p > MAX_PRIMITIVES:
                raise GlbError(f"the file's meshes are made of more than {MAX_PRIMITIVES:,} pieces (primitives): more than this importer reads",
                               f"文件的网格由超过 {MAX_PRIMITIVES:,} 个图元组成：超过本导入器的上限")
            for prim in prims:
                mode = prim.get("mode", 4)
                if mode != 4:
                    not_triangles += 1
                    if not_triangles <= 20:
                        out.warnings.append(_msg("{name}: a primitive that is not triangles (mode {mode}) was left out",
                                                 "{name}：一个不是三角形的图元（mode {mode}）被略过了", name=name, mode=_text(str(mode), 20)))
                    continue
                attrs = prim.get("attributes") if isinstance(prim.get("attributes"), dict) else {}
                if "POSITION" not in attrs:
                    continue
                if isinstance(prim.get("extensions"), dict):
                    for ext_name in COMPRESSION:
                        if ext_name in prim["extensions"]:
                            raise _compressed(ext_name)
                pos, width = accessor(doc, buffers, attrs["POSITION"])
                if width != 3:
                    raise GlbError(f"{name}: its POSITION is not three numbers a vertex", f"{name}：POSITION 不是每个顶点三个数")
                nv = len(pos) // 3
                total_v += nv
                if total_v > MAX_VERTICES:
                    raise GlbError(f"the model has more than {MAX_VERTICES:,} vertices: the add-on takes at most {MAX_VERTICES:,} in one model (decimate it in Blender)",
                                   f"模型的顶点超过 {MAX_VERTICES:,} 个：附加组件每个模型最多 {MAX_VERTICES:,} 个（请在 Blender 里减面）")
                nrm = uv = None
                if "NORMAL" in attrs:
                    nrm, width = accessor(doc, buffers, attrs["NORMAL"])
                    if width != 3 or len(nrm) != 3 * nv:
                        raise GlbError(f"{name}: its NORMAL does not hold one direction for each vertex", f"{name}：NORMAL 不是每个顶点一个方向")
                if "TEXCOORD_0" in attrs:
                    uv, width = accessor(doc, buffers, attrs["TEXCOORD_0"])
                    if width != 2 or len(uv) != 2 * nv:
                        raise GlbError(f"{name}: its TEXCOORD_0 does not hold one pair for each vertex", f"{name}：TEXCOORD_0 不是每个顶点一对数")
                idx = list(accessor(doc, buffers, prim["indices"], indices=True)[0]) if "indices" in prim else list(range(nv))
                total_i += len(idx)
                if total_i > MAX_INDICES:
                    raise GlbError(f"the model has more than {MAX_INDICES // 3:,} triangles: the add-on takes at most {MAX_INDICES // 3:,} in one model (decimate it in Blender)",
                                   f"模型的三角形超过 {MAX_INDICES // 3:,} 个：附加组件每个模型最多 {MAX_INDICES // 3:,} 个（请在 Blender 里减面）")
                if len(idx) % 3:
                    idx = idx[:len(idx) - len(idx) % 3]
                if idx and max(idx) >= nv:
                    raise GlbError(f"{name}: an index past its vertices", f"{name}：有索引超出了顶点数")
                mi = prim.get("material")
                if mi is not None and (not isinstance(mi, int) or isinstance(mi, bool)):
                    raise GlbError(f"{name}: a primitive's material is not a number", f"{name}：图元的 material 不是数字")
                if mi is None or not 0 <= mi < len(out.materials):
                    if default_mat is None:
                        if len(out.materials) >= MAX_MATERIALS:
                            raise GlbError(f"the file has {MAX_MATERIALS} materials and a part without one: the add-on takes at most {MAX_MATERIALS} in one model",
                                           f"文件已有 {MAX_MATERIALS} 个材质，还有零件没有材质：附加组件每个模型最多 {MAX_MATERIALS} 个")
                        out.materials.append({"key": material_key("default", used), "name": "default", "rgba": [0.6, 0.6, 0.6, 1], "metallic": 0,
                                              "roughness": 0.6, "emissive": (0, 0, 0), "blend": False, "double_sided": False})
                        default_mat = len(out.materials) - 1
                    mi = default_mat
                verts = []
                need_flat = nrm is None
                change = out.materials[mi].get("uv") if uv is not None else None
                for v in range(nv):
                    p = (pos[3 * v], pos[3 * v + 1], pos[3 * v + 2])
                    if not ident:
                        p = _apply(L_w, p)
                    if nrm is not None:
                        q = (nrm[3 * v], nrm[3 * v + 1], nrm[3 * v + 2])
                        if NL is not None:
                            q = _apply(NL, q)
                        ll = q[0] * q[0] + q[1] * q[1] + q[2] * q[2]
                        if abs(ll - 1) > 1e-5:
                            if ll < 1e-12:
                                need_flat = True
                                q = (0.0, 1.0, 0.0)
                            else:
                                d = math.sqrt(ll)
                                q = (q[0] / d, q[1] / d, q[2] / d)
                    else:
                        q = (0.0, 1.0, 0.0)
                    t = (uv[2 * v], uv[2 * v + 1]) if uv is not None else (0.0, 0.0)
                    if change is not None:
                        # (the material's texture transform; kept within what a float of the model's file holds)
                        t = (min(1e30, max(-1e30, change[0] * t[0] + change[1] * t[1] + change[4])),
                             min(1e30, max(-1e30, change[2] * t[0] + change[3] * t[1] + change[5])))
                    verts.append((*p, *q, *t))
                if mirrored:
                    # a mirroring transform turns faces inside out: keep them facing out
                    for k2 in range(0, len(idx), 3):
                        idx[k2 + 1], idx[k2 + 2] = idx[k2 + 2], idx[k2 + 1]
                if need_flat:
                    # (no normals: every triangle gets vertices of its own, which count too)
                    total_v += max(0, len(idx) - nv)
                    if total_v > MAX_VERTICES:
                        raise GlbError(f"the model has more than {MAX_VERTICES:,} vertices once its meshes without normals are given flat ones: the add-on takes at most "
                                       f"{MAX_VERTICES:,} in one model (decimate it in Blender, or export with normals)",
                                       f"没有法线的网格按面生成法线后，模型的顶点超过 {MAX_VERTICES:,} 个：附加组件每个模型最多 {MAX_VERTICES:,} 个（请在 Blender 里减面，或导出时带上法线）")
                    verts, idx = _flat(verts, idx)
                if not idx:
                    continue
                bucket = part["primitives"].setdefault(mi, {"vertices": [], "indices": []})
                at = len(bucket["vertices"])
                bucket["vertices"].extend(verts)
                bucket["indices"].extend(k2 + at for k2 in idx)
        for c in reversed(children[i]):
            todo.append((c, me, L_w, t_w))
    for p in out.parts:
        vs = [v for pr in p["primitives"].values() for v in pr["vertices"]]
        if vs:
            lo = [min(v[k] for v in vs) for k in range(3)]
            hi = [max(v[k] for v in vs) for k in range(3)]
            p["size"] = math.sqrt(total((hi[k] - lo[k]) ** 2 for k in range(3)))
            p["_box"] = (lo, hi)
        else:
            p["size"] = 0
            p["_box"] = None
    _bind(out)
    if not_triangles > 20:
        out.warnings.append(_msg("{n} more primitives that are not triangles were left out", "还有 {n} 个不是三角形的图元被略过了", n=not_triangles - 20))
    if again:
        out.warnings.append(_msg("{n} node(s) are linked from more than one place (glTF allows one): each was read once, where it came first",
                                 "有 {n} 个节点被多处引用（glTF 只允许一处）：每个只按最先出现的位置读了一次", n=again))
    if cut_names:
        out.warnings.append(_msg("{n} name(s) longer than {limit} bytes were cut short", "有 {n} 个名字超过 {limit} 字节，已截短", n=cut_names, limit=MAX_NAME))
    for pic in out.pictures:
        if pic["data"] is None and pic.get("names"):
            names_ = pic["names"]
            out.warnings.append(_msg("{names}: the texture cannot be used ({why}); {n} material(s) keep their plain colour",
                                     "{names}：贴图用不了（{why_zh}）；{n} 个材质保持纯色", n=len(names_),
                                     names=", ".join(names_[:4]) + (" ..." if len(names_) > 4 else ""), why=pic["problem"]["en"], why_zh=pic["problem"]["zh"]))
    if cut_out:
        out.warnings.append(_msg("{names}: cut-out transparency (alpha mode Mask) is not drawn: where the texture is see-through the material is drawn solid "
                                 "(set the material's blend mode to Alpha Blend in Blender for see-through parts)",
                                 "{names}：镂空透明（alpha 模式 Mask）不会画出来：贴图透明的地方会画成实心（需要透明的部分请在 Blender 里把材质的混合模式设为 Alpha Blend）",
                                 names=", ".join(cut_out[:4]) + (" ..." if len(cut_out) > 4 else "")))
    if other_maps:
        out.warnings.append(_msg("{n} material(s) have other maps (normal, metal and roughness, occlusion or glow): only the base colour texture is drawn",
                                 "{n} 个材质带有其它贴图（法线、金属度与粗糙度、遮蔽或自发光）：只画基础颜色贴图", n=other_maps))
    if doc.get("skins"):
        out.warnings.append(_msg("skins (armatures) are ignored: apply them before exporting", "骨骼蒙皮被忽略：导出前先应用", ))
    if len(out.warnings) > MAX_WARNINGS:
        more = len(out.warnings) - MAX_WARNINGS
        del out.warnings[MAX_WARNINGS:]
        out.warnings.append(_msg("... and {n} more notes like these", "……还有 {n} 条类似的提示", n=more))
    return out


def _flat(verts, idx):
    """Per-face normals (vertices split), for meshes without normals."""
    out, oi = [], []
    for k in range(0, len(idx), 3):
        a, b, c = verts[idx[k]], verts[idx[k + 1]], verts[idx[k + 2]]
        e1 = (b[0] - a[0], b[1] - a[1], b[2] - a[2])
        e2 = (c[0] - a[0], c[1] - a[1], c[2] - a[2])
        n = (e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0])
        d = math.sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2])
        if d < 1e-12:
            continue
        n = (n[0] / d, n[1] / d, n[2] / d)
        base = len(out)
        for v in (a, b, c):
            out.append((v[0], v[1], v[2], *n, v[6], v[7]))
        oi.extend((base, base + 1, base + 2))
    return out, oi


def _direction(v):
    """v as a direction of length 1 (v itself when it is one already), or None when it is not three
    numbers with a length."""
    if not _reals(v, 3) or max(abs(x) for x in v) > 1e6:
        return None
    ll = math.sqrt(total(float(x) ** 2 for x in v))
    if ll < 1e-6:
        return None
    return v if abs(ll - 1) <= 1e-6 else [float(x) / ll for x in v]


def _bind(out: Imported):
    """Fill in the bindings a role needs that the file did not give, and put right the ones it gave
    that the add-on would refuse the whole model for (src/vehicle_models.h, gov_decode: a door's travel
    0..2 m and its times above 0, directions of length 1, a wheel's radius 0..3 m): what was changed is
    said in a warning."""
    leaves = [p for p in out.parts if p["extras"]["role"] == "door_leaf"]
    if len(leaves) > MAX_DOOR_LEAVES:
        raise GlbError(f"the model has {len(leaves)} door leaves: more than this importer reads ({MAX_DOOR_LEAVES})",
                       f"模型有 {len(leaves)} 扇门：超过本导入器的上限（{MAX_DOOR_LEAVES}）")

    def ignored(p, key, value, en, zh):
        shown = _text(json.dumps(value, ensure_ascii=False, default=str), 60)
        out.warnings.append(_msg("{name}: {key} = {value} is not {what}: {then}", "{name}：{key} = {value} 不是{what_zh}：{then_zh}",
                                 name=p["name"], key=key, value=shown, what=en[0], then=en[1], what_zh=zh[0], then_zh=zh[1]))
    for p in out.parts:
        ex = p["extras"]
        role = ex["role"]
        box = p.get("_box")
        if role == "door_leaf":
            if ex.get("side") not in ("left", "right"):
                ex["side"] = "right" if p["_world"][2] >= 0 else "left"
            if "slide_axis" in ex and _direction(ex["slide_axis"]) is None:
                ignored(p, "slide_axis", ex.pop("slide_axis"), ("a direction [x, y, z]", "the direction is worked out as if none were given"), ("方向 [x, y, z]", "按没有给出方向处理"))
            if "slide_axis" not in ex:
                nm = p.get("_name", "")
                if re.search(r"(_fwd|_front|_px|_\+x)$", nm):
                    ex["slide_axis"] = [1, 0, 0]
                elif re.search(r"(_back|_rear|_nx|_-x)$", nm):
                    ex["slide_axis"] = [-1, 0, 0]
                else:
                    # away from the nearest leaf of the same side
                    others = [q for q in leaves if q is not p and q["extras"].get("side") == ex["side"]]
                    near = min(others, key=lambda q: abs(q["_world"][0] - p["_world"][0]), default=None)
                    if near is not None and abs(near["_world"][0] - p["_world"][0]) < 2.0:
                        ex["slide_axis"] = [1, 0, 0] if p["_world"][0] > near["_world"][0] else [-1, 0, 0]
                    else:
                        ex["slide_axis"] = [1, 0, 0]
                        out.warnings.append(_msg("{name}: no slide direction (custom property slide_axis, or _fwd / _back in the name): it slides to +X",
                                                 "{name}：没有滑动方向（自定义属性 slide_axis，或名字结尾 _fwd / _back）：按 +X 滑动", name=p["name"]))
            if "travel_m" in ex and not _real(ex["travel_m"]):
                ignored(p, "travel_m", ex.pop("travel_m"), ("a number of metres", "the leaf's own length is used"), ("以米计的数", "改用门扇自身的长度"))
            if "travel_m" not in ex:
                ex["travel_m"] = round(min(2.0, max(0.2, (box[1][0] - box[0][0]) if box else 0.6)), 3)
            if not isinstance(ex.get("animation_ready", True), bool):
                ex["animation_ready"] = bool(ex["animation_ready"]) if _real(ex["animation_ready"]) else True
            ex.setdefault("animation_ready", True)
            ex.setdefault("open_seconds", 1.6)
            ex.setdefault("close_seconds", 0.7)
            tv = ex["travel_m"]
            if not 0 < tv <= 2:
                ex["travel_m"] = min(2.0, max(0.01, float(tv)))
                ignored(p, "travel_m", tv, ("between 0 and 2 m (what the add-on takes)", f"{ex['travel_m']} m is used"), ("0 到 2 米之间的值（附加组件的范围）", f"改用 {ex['travel_m']} 米"))
            for key in ("open_seconds", "close_seconds"):
                if not _real(ex[key]) or ex[key] <= 0:
                    ex[key] = 1.6 if key == "open_seconds" else 0.7
                elif ex[key] > 600:
                    ex[key] = 600.0
            ex["slide_axis"] = _direction(ex["slide_axis"])
        elif role in ("bogie", "wheelset"):
            usual = [0, 1, 0] if role == "bogie" else [0, 0, 1]
            if "rotation_axis" in ex and _direction(ex["rotation_axis"]) is None:
                ignored(p, "rotation_axis", ex.pop("rotation_axis"), ("a direction [x, y, z]", f"{usual} is used"), ("方向 [x, y, z]", f"改用 {usual}"))
            ex["rotation_axis"] = _direction(ex.get("rotation_axis", usual))
            if role == "wheelset":
                if "radius_m" in ex and not (_real(ex["radius_m"]) and 0 < ex["radius_m"] <= 3):
                    ignored(p, "radius_m", ex.pop("radius_m"), ("a wheel's radius (above 0, at most 3 m)", "half the height of its mesh is used"), ("车轮半径（大于 0，不超过 3 米）", "改用网格高度的一半"))
                if "radius_m" not in ex:
                    r = (box[1][1] - box[0][1]) / 2 if box else 0.45
                    ex["radius_m"] = round(min(3.0, max(0.05, r)), 4)
                    if not box:
                        out.warnings.append(_msg("{name}: a wheelset without a mesh: radius 0.45 m assumed", "{name}：轮对没有网格，按半径 0.45 米", name=p["name"]))


def check(out: Imported, length=None, width=None) -> list:
    """Where the model breaks the conventions (metres, +X front, +Y up, origin on the rail head in the middle)."""
    w = []
    vs_lo = [math.inf] * 3
    vs_hi = [-math.inf] * 3
    world = {}
    for i, p in enumerate(out.parts):
        t = p["translation"] if p["parent"] is None else [a + b for a, b in zip(p["translation"], world[p["parent"]])]
        world[i] = t
        if p.get("_box"):
            lo, hi = p["_box"]
            for k in range(3):
                vs_lo[k] = min(vs_lo[k], lo[k] + t[k])
                vs_hi[k] = max(vs_hi[k], hi[k] + t[k])
    if vs_lo[0] == math.inf:
        return [_msg("the model has no triangles", "模型里没有三角形")]
    ext = [vs_hi[k] - vs_lo[k] for k in range(3)]
    cx, cz = (vs_hi[0] + vs_lo[0]) / 2, (vs_hi[2] + vs_lo[2]) / 2
    if ext[0] > 150:
        w.append(_msg("it is {l:.0f} units long: probably centimetres or millimetres (set the scale, e.g. 0.01)",
                      "长 {l:.0f} 个单位：大概是厘米或毫米（设缩放，比如 0.01）", l=ext[0]))
    if ext[2] > ext[0] * 1.2 or ext[1] > ext[0] * 1.2:
        w.append(_msg("its long side is not along X: in Blender point the train along +X (top +Z) and export with +Y Up",
                      "长边不在 X 方向：在 Blender 里让列车朝 +X（上为 +Z），导出时选 +Y Up"))
    if length and abs(ext[0] - length) > max(0.6, length * 0.04) and ext[0] <= 150:
        w.append(_msg("it is {l:.2f} m long, the unit {u:.2f} m (the add-on stretches it to the unit's length; model it to size)",
                      "模型长 {l:.2f} 米，车辆是 {u:.2f} 米（附加组件会按车辆长度拉伸；最好按尺寸建模）", l=ext[0], u=length))
    if width and ext[2] > width + 0.6 and ext[0] <= 150:
        w.append(_msg("it is {w:.2f} m wide, the unit {u:.2f} m", "模型宽 {w:.2f} 米，车辆是 {u:.2f} 米", w=ext[2], u=width))
    if abs(cx) > 0.25:
        w.append(_msg("its middle is at x = {c:.2f} m, not 0: the origin must be the middle of the vehicle", "中心在 x = {c:.2f} 米而不是 0：原点必须在车辆中间", c=cx))
    if abs(cz) > 0.15:
        w.append(_msg("its middle is at z = {c:.2f} m, not 0", "中心在 z = {c:.2f} 米而不是 0", c=cz))
    if vs_lo[1] < -0.05:
        w.append(_msg("it reaches {d:.2f} m below the rail head (y = 0 is the top of the rail)", "低于轨面 {d:.2f} 米（y = 0 是轨面）", d=-vs_lo[1]))
    elif vs_lo[1] > 0.25:
        w.append(_msg("its lowest point is {d:.2f} m above the rail head: the wheels should stand on y = 0", "最低点高出轨面 {d:.2f} 米：车轮应该站在 y = 0 上", d=vs_lo[1]))
    return w


def report(out: Imported, triangles=None) -> dict:
    lo = [math.inf] * 3
    hi = [-math.inf] * 3
    world = {}
    roles = {}
    for i, p in enumerate(out.parts):
        t = p["translation"] if p["parent"] is None else [a + b for a, b in zip(p["translation"], world[p["parent"]])]
        world[i] = t
        roles[p["extras"]["role"]] = roles.get(p["extras"]["role"], 0) + 1
        if p.get("_box"):
            for k in range(3):
                lo[k] = min(lo[k], p["_box"][0][k] + t[k])
                hi[k] = max(hi[k], p["_box"][1][k] + t[k])
    box = {"min": lo, "max": hi} if lo[0] != math.inf else None
    return {"parts": len(out.parts), "roles": roles, "materials": len(out.materials), "box": box, "triangles": triangles}


# ---------------------------------------------------------------- per level of detail

_CACHE = {}
_CACHE_LOCK = threading.Lock()


def load(path: str, unit_id: str, scale, turn, offset) -> Imported:
    if is_network_path(path):
        raise GlbError(f"{path} is on another computer (a network path): copy the file to this computer first",
                       f"{path} 是网络路径（在另一台电脑上）：请先把文件复制到本机")
    p = Path(path)
    try:
        st = p.stat()
    except (OSError, ValueError):
        raise GlbError(f"{path} cannot be found", f"找不到 {path}") from None
    key = (os.path.normcase(str(p.resolve())), st.st_size, st.st_mtime_ns, unit_id, float(scale), bool(turn), tuple(offset))
    with _CACHE_LOCK:
        hit = _CACHE.get(key)
    if hit is not None:
        return hit
    if st.st_size > MAX_GLB:
        raise GlbError(f"{p.name} is larger than 300 MB", f"{p.name} 超过 300 MB")
    try:
        data = p.read_bytes()
    except OSError as ex:
        raise GlbError(f"{path} cannot be read: {ex.strerror or ex}", f"读不了 {path}：{ex.strerror or ex}") from None
    out = convert(data, unit_id, scale, turn, offset)
    with _CACHE_LOCK:
        if len(_CACHE) > 12:
            _CACHE.clear()
        _CACHE[key] = out
    return out


class ImportCtx:
    """What the exporters and the preview use of a built model (as parts.Ctx): spec, lod, m, materials."""

    def __init__(self, spec, lod, m, materials, report_, warnings, made=None, textures=None):
        self.spec, self.lod, self.m, self.materials = spec, lod, m, materials
        self.report = report_
        self.warnings = warnings
        self.made = made        # how a level made from LOD0 came out (_lighter's second value); None: a file's own
        # The materials of this level that are drawn with a texture, by their number: {"texture": images.Texture,
        # "wrap_s", "wrap_t" ("repeat", "clamp", "mirror"), "factor": [r, g, b, a] the texture is multiplied with}.
        # Their colour in `materials` is the texture's mean colour times the factor.
        self.textures = textures or {}


def _areas(out: Imported) -> dict:
    """How much surface (m2) each material of the file covers, worked out once."""
    with out.lock:
        if out.areas is None:
            areas = {}
            for p in out.parts:
                for mi, prim in p["primitives"].items():
                    vs, ix = prim["vertices"], prim["indices"]
                    a = 0.0
                    for k in range(0, len(ix), 3):
                        p0, p1, p2 = vs[ix[k]], vs[ix[k + 1]], vs[ix[k + 2]]
                        ux, uy, uz = p1[0] - p0[0], p1[1] - p0[1], p1[2] - p0[2]
                        vx, vy, vz = p2[0] - p0[0], p2[1] - p0[1], p2[2] - p0[2]
                        cx, cy, cz = uy * vz - uz * vy, uz * vx - ux * vz, ux * vy - uy * vx
                        a += math.sqrt(cx * cx + cy * cy + cz * cz)
                    areas[mi] = areas.get(mi, 0.0) + a / 2
            out.areas = areas
        return out.areas


def _painted(out: Imported, side: int) -> tuple:
    """The textures of the file's materials, none larger than `side` pixels a side: ({material's number: {"texture":
    images.Texture, "wrap_s", "wrap_t", "drawn": whether it is among those the add-on draws the model with}}, what
    there is to say [{"en", "zh"}], the list for the report). A picture is read and made into its texture file once
    for a file and a size: every later look at the model, with other colours or another level, finds it done. A
    picture that cannot be read leaves its materials their plain colour."""
    with out.lock:
        hit = out.painted.get(side)
        if hit is not None:
            return hit
        painted, notes, bad = {}, [], {}
        for i, mt in enumerate(out.materials):
            t = mt.get("texture")
            if t is None:
                continue
            pic = out.pictures[t["picture"]]
            made = pic["made"].get(side)
            if made is None:
                try:
                    made = images.texture(pic["data"], side)
                except images.ImageProblem as ex:
                    made = ex
                if len(pic["made"]) >= 3:
                    pic["made"].clear()
                pic["made"][side] = made
            if isinstance(made, images.ImageProblem):
                bad.setdefault(t["picture"], (made, []))[1].append(mt["name"])
            else:
                painted[i] = {"texture": made, "wrap_s": t["wrap_s"], "wrap_t": t["wrap_t"], "drawn": True}
        for why, names in bad.values():
            notes.append(_msg("{names}: the texture cannot be used ({why}); {n} material(s) keep their plain colour",
                              "{names}：贴图用不了（{why_zh}）；{n} 个材质保持纯色", n=len(names),
                              names=", ".join(names[:4]) + (" ..." if len(names) > 4 else ""), why=why.en, why_zh=why.zh))
        files = {}
        for i, t in painted.items():
            files.setdefault(t["texture"].sha256, []).append(i)
        if len(files) > MODEL_TEXTURES:
            # more than the add-on draws a model with: those that cover the most surface stay (of two that cover
            # as much, the one that comes first in the file)
            areas = _areas(out)
            order = sorted(files, key=lambda f: (-total(areas.get(i, 0.0) for i in files[f]), files[f][0]))
            gone = [i for f in order[MODEL_TEXTURES:] for i in files[f]]
            names = [out.materials[i]["name"] for i in sorted(gone)]
            for i in gone:
                painted[i]["drawn"] = False
            notes.append(_msg("the model has {n} textures and the add-on draws a model with {most} at most: those that cover the most surface are kept, and "
                              "{k} material(s) are drawn in one colour, their texture's on the whole ({names}). Join textures into one picture (an atlas) in "
                              "Blender to keep them all",
                              "模型有 {n} 张贴图，而附加组件每个模型最多用 {most} 张：保留覆盖面积最大的那些，{k} 个材质只画成一种颜色（各自贴图的平均色）（{names}）。"
                              "想全部保留，请在 Blender 里把贴图合并成一张（图集）", n=len(files), most=MODEL_TEXTURES, k=len(names),
                              names=", ".join(names[:4]) + (" ..." if len(names) > 4 else "")))
        listed = []
        seen = set()
        for i in sorted(painted):
            tex = painted[i]["texture"]
            if tex.sha256 in seen or not painted[i]["drawn"]:
                continue
            seen.add(tex.sha256)
            listed.append({"file": tex.name, "width": tex.width, "height": tex.height, "source": [tex.source_width, tex.source_height],
                           "kind": tex.source_kind, "bytes": len(tex.png), "alpha": tex.alpha,
                           "materials": [out.materials[k]["name"] for k in sorted(painted) if painted[k]["texture"].sha256 == tex.sha256]})
        if len(out.painted) >= 3:
            out.painted.clear()
        out.painted[side] = (painted, notes, listed)
        return out.painted[side]


def build(spec: dict, lod: int) -> ImportCtx:
    imp = spec["import"]
    lods = list(imp.get("lods") or [])
    lods += [None] * (3 - len(lods))
    scale, turn, offset = imp.get("scale", 1), bool(imp.get("turn", False)), tuple(imp.get("offset") or (0, 0, 0))
    own = lods[lod]
    src = own or lods[0]
    if not src:
        raise GlbError("no GLB file for LOD0", "LOD0 没有 GLB 文件")
    out = load(src, spec["unit_id"], scale, turn, offset)
    m = Model(spec["unit_id"], spec["length"], spec["width"], lod)
    m.parts = []
    # The file's textures. import.textures false: none is used, and each material that has one is the colour its
    # texture comes to on the whole. LOD2 has them as the other levels do: from where it is shown a car is a few
    # dozen pixels long, and a livery is then still its bands and its window line - as one mean colour the train
    # changes its look where LOD1 gives way to LOD2. The texture is on the card for the nearer levels anyway, and
    # its small copies cost nothing to draw.
    painted, texture_notes, texture_list = {}, [], []
    use = bool(imp.get("textures", True))
    if any(mt.get("texture") for mt in out.materials):
        side = imp.get("texture_size")
        painted, texture_notes, texture_list = _painted(out, images.DEFAULT_SIDE if side is None else int(side))
        if not use:
            texture_notes, texture_list = [], []
    textured = tuple(sorted(i for i, t in painted.items() if use and t["drawn"]))
    drawn = {}
    # materials: the file's, with the spec's changes (by key); glass opaque at LOD2
    overrides = spec.get("materials") or {}
    table = []
    for i, mt in enumerate(out.materials):
        o = overrides.get(mt["key"]) or {}
        rgba = list(mats.parse_color(o["color"])) if o.get("color") is not None and mats.parse_color(o["color"]) else list(mt["rgba"][:3])
        rgba.append(o.get("alpha", mt["rgba"][3]))
        em = mats.parse_color(o["emissive"]) if o.get("emissive") is not None else None
        blend = bool(o.get("blend", mt["blend"]))
        entry = {"key": mt["key"], "name": str(o.get("name") or mt["name"]), "rgba": rgba, "metallic": o.get("metallic", mt["metallic"]),
                 "roughness": o.get("roughness", mt["roughness"]), "emissive": tuple(em) if em else (tuple(mt["emissive"]) if "emissive" not in o else (0, 0, 0)),
                 "blend": blend, "double_sided": bool(o.get("double_sided", mt["double_sided"]))}
        if entry["blend"] and lod == 2:
            entry["rgba"][3] = 1
            entry["blend"] = False
        if i in painted:
            # The colour so far is what the texture is multiplied with. The material's own colour becomes what it
            # looks like on the whole: the texture's mean colour times that (as see-through as both, if glass).
            factor = [float(v) for v in entry["rgba"]]
            light = painted[i]["texture"].light
            entry["rgba"] = [factor[0] * light[0], factor[1] * light[1], factor[2] * light[2], factor[3] * light[3] if entry["blend"] else factor[3]]
            if i in textured and (lod < 2 or LOD2_TEXTURES):
                drawn[i] = {"texture": painted[i]["texture"], "wrap_s": painted[i]["wrap_s"], "wrap_t": painted[i]["wrap_t"], "factor": factor}
        table.append(entry)
    m.materials = table
    made = None
    meshes = [p["primitives"] for p in out.parts]
    if own is None and lod > 0:
        # (LOD2 from the LOD1 made here: it is light already, and the two then differ less where one gives way to
        # the other. Beside a LOD1 with a file of its own LOD2 comes from LOD0, as that file may be another model.)
        lit = tuple(i for i, entry in enumerate(table) if any(entry["emissive"]))
        meshes, made = _lighter(out, imp, lod, spec["length"], lit, through=lod == 2 and lods[1] is None, textured=textured)
    for p, prims in zip(out.parts, meshes):
        m.parts.append({"name": p["name"], "translation": list(p["translation"]), "parent": p["parent"], "extras": dict(p["extras"]), "primitives": prims})
    m.root = 0
    warnings = list(out.warnings) if lod == 0 else []
    if lod == 0:
        warnings += texture_notes
        warnings += check(out, spec.get("length"), spec.get("width"))
    st = m.stats()
    rep = report(out, st["triangles"])
    if texture_list:
        rep["textures"] = texture_list
    # (a texture is named for a level only by the materials that level has triangles of)
    there = {mat for prims in meshes for mat, prim in prims.items() if prim["indices"]}
    return ImportCtx(spec, lod, m, table, rep, warnings, made, {i: t for i, t in drawn.items() if i in there})


# The add-on shows LOD1 from 10 car lengths away and LOD2 from 35, with a view 45 degrees high (src/addon.cpp). On a
# screen 1080 lines high a pixel is then 1/1300 of the distance wide, so half a pixel is the car's length times this
# (a whole pixel on a screen of 2160 lines):
HALF_PIXEL = (0, 10 / 2600, 35 / 2600)


def level_plan(imp: dict, lod: int, length: float, triangles: int) -> tuple:
    """What LOD1 or LOD2 made from a LOD0 of `triangles` triangles is brought down to: (triangles, how far the
    surface may move for it in metres; 0: the level is not simplified)."""
    target = imp.get("lod1_triangles" if lod == 1 else "lod2_triangles")
    if target is None:
        target = min(max(triangles // 2, 2000), 8000) if lod == 1 else min(max(triangles * 15 // 100, 600), 2500)
    limit = imp.get("lod1_cell" if lod == 1 else "lod2_cell")
    if limit is None:
        limit = length * HALF_PIXEL[lod]
    return int(target), float(limit)


def _count(meshes) -> int:
    n = 0
    for mesh in meshes:
        for prim in mesh.values():
            n += len(prim["indices"]) // 3
    return n


def _lighter(out: Imported, imp: dict, lod: int, length: float, lit=(), through: bool = False, textured=()) -> tuple:
    """LOD1 or LOD2 made from LOD0: (the meshes of out.parts, in that order; how it came out). lit: the materials
    (by index) that give light: what is made of them is never left out for being small. `through`: LOD2 by way
    of the LOD1 made the same way, where that has moved the surface by no more than half of what LOD2 may (LOD2 may
    then move it by the rest). textured: the materials (by index) drawn with a texture: the simplifier keeps their
    texture coordinates and the texture's seams. The work is done once for a file and these settings: whoever asks
    meanwhile waits for it, and a change of colours or of the other level's file finds it done.
    How it came out: {"target": triangles aimed at, "limit": how far the surface may move (m), "triangles": what the
    level has, "lod0": what LOD0 has, "kept": what the parts that stay had in LOD0, "moved": how far the surface of
    what is left moved (m), "coarse": the grid's cell if the model was merged on a grid first (else 0), "left_out":
    pieces left out whole by the simplifier}."""
    lod0 = _count(p["primitives"] for p in out.parts)
    plans = [level_plan(imp, lv, length, lod0) for lv in ((1, 2) if through else (lod,))]
    keeps = [imp.get("lod1_drop_below", 0.10)] if lod == 1 else [imp.get("lod1_drop_below", 0.10), imp.get("lod2_drop_below", 0.35), bool(imp.get("lod2_drop_interior", True))]
    key = (lod, through, tuple(plans), tuple(keeps), tuple(lit), tuple(textured))       # (all that _keep and the simplifier go by)
    with out.lock:
        hit = out.lighter.get(key)
        if hit is not None:
            return hit
        target, limit = plans[-1]
        stays = [_keep(p, lod, imp) for p in out.parts]
        meshes = [p["primitives"] if stay else {} for p, stay in zip(out.parts, stays)]
        kept = _count(meshes)
        info = {"target": target, "limit": limit, "lod0": lod0, "kept": kept, "moved": 0.0, "coarse": 0.0, "left_out": 0}
        if through:
            first, how = _lighter(out, imp, 1, length, lit, textured=textured)
            if 2 * how["moved"] <= limit:
                # (a part LOD2 keeps and LOD1 left out, with a smaller lod2_drop_below, comes as it is in LOD0)
                meshes = [(one if _keep(p, 1, imp) else mesh) if stay else {} for p, stay, one, mesh in zip(out.parts, stays, first, meshes)]
                info.update(moved=how["moved"], coarse=how["coarse"], left_out=how["left_out"])
        if limit > 0 and _count(meshes) > target:
            rig = [i for i, p in enumerate(out.parts) if p["extras"]["role"] in RIG_ROLES]
            meshes, how = decimate.reduce(meshes, target, limit, rig, lit, info["moved"], textured=textured)
            info.update(moved=how["moved"], coarse=max(info["coarse"], how["coarse"]), left_out=info["left_out"] + how["left_out"])
        info["triangles"] = _count(meshes)
        if len(out.lighter) >= 8:
            out.lighter.clear()
        out.lighter[key] = (meshes, info)
        return meshes, info


def _keep(p, lod, imp):
    role = p["extras"]["role"]
    if role in RIG_ROLES:
        return True
    name = p.get("_name", "")
    if name.startswith("detail"):
        return False
    if lod == 2 and role == "interior" and imp.get("lod2_drop_interior", True):
        return False
    limit = imp.get("lod1_drop_below", 0.10) if lod == 1 else imp.get("lod2_drop_below", 0.35)
    return p.get("size", 0) >= limit


def materials_of(path: str, unit_id="unit") -> dict:
    """The materials of a GLB as a spec's materials (key -> values), for the editor to change."""
    out = load(path, unit_id, 1, False, (0, 0, 0))
    res = {}
    for mt in out.materials:
        d = {"name": mt["name"], "color": list(mt["rgba"][:3]), "alpha": mt["rgba"][3], "metallic": mt["metallic"], "roughness": mt["roughness"]}
        if any(mt["emissive"]):
            d["emissive"] = list(mt["emissive"])
        if mt["blend"]:
            d["blend"] = True
        if mt["double_sided"]:
            d["double_sided"] = True
        res[mt["key"]] = d
    return res
