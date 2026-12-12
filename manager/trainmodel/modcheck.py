"""A mod folder as the nimby3d add-on sees it.

read_mod_txt(): the [TrainUnit]s of a mod.txt, read as src/rollingstock.h reads them (a unit counts
only with an id and a length above 0; keys and values trimmed; ; and # start comment lines), with
its limits: a list larger than 4 MB is not read at all, an id longer than 256 bytes or a unit past
the 4096th of a list is left out, and so is a composition of more than 128 units in order or one
that asks for more than 1000 of a unit ("left_out" counts them).

check_manifest(): nimby3d/manifest.json judged by the rules of src/vehicle_models.h
(VehicleLibrary::read_mod), with the same outcome for every model: used, or "not used" and why. The
manifest is parsed by a port of the add-on's own JSON reader (addon_json), which is stricter than
Python's in places (no byte order mark, no NaN, at most 64 levels of nesting) and looser in others
(control characters in strings, numbers such as 02); a manifest counts here exactly when it counts
there. The limits are the add-on's: a manifest of at most 1 MB that names at most 512 models, each
with a length_m of 0.1 to 1000, one file for a level of detail, reaching no further than twice its
length_m from its middle. What the add-on counts over all packs together (2 GB of files read, 1 GB
kept, 20000 models, 512 MB of texture files) is counted here for this mod alone: the least the
add-on would refuse.

A level's textures (its "textures" list, src/vehicle_models.h read_paint and pack_texture, the PNG
reader of src/model_textures.h) are judged the same way, entry by entry: what cannot be used leaves
a material its plain colour, is said in the add-on's words, and never turns the model down.
"""
from __future__ import annotations

import hashlib
import math
import re
import struct
import zlib
from pathlib import Path

from .export import plain_name, MAX_UNIT_ID, LENGTH_LEAST, LENGTH_MOST, REACH_LENGTHS, TOO_FAR, NO_LENGTH
from .gov import decode, bake_stats, GovError, as_f32

MAX_MODEL_FILE = 64 << 20
MAX_MODTXT = 4 << 20            # a mod.txt (addon.cpp, read_one): a larger one is not read at all
MAX_MANIFEST = 1 << 20          # a manifest.json (kManifestBytes)
MAX_MANIFEST_MODELS = 512       # the models one manifest names (kManifestModels)
MAX_LIST_UNITS = 4096           # the units of one mod.txt (rollingstock.h, kListUnits)
MAX_COMPOSITION_ENTRIES = 128   # units in order in one composition (kCompositionEntries)
MAX_COMPOSITION_COUNT = 1000    # how many of one unit an entry may ask for (kCompositionCount)
LIBRARY_READ = 2 << 30          # files read, all packs together (kLibraryReadBytes): here, this mod's alone
LIBRARY_KEPT = 1 << 30          # what is kept of them for the card (kLibraryKeptBytes): the same
VERTEX_BYTES = 52               # one vertex as the add-on keeps it (ModelVertex)
TEX_VERTEX_BYTES = 12           # ... and what it keeps beside it in a level with textures (ModelTexVertex)
RANGE_BYTES = 8                 # one run of such a level's triangles (ModelRange)
TEXTURE_SIDE = 2048             # pixels a side of a texture (model_textures.h, kTextureSide)
TEXTURE_FILE = 24 << 20         # a texture's file (kTextureFileBytes)
MODEL_TEXTURES = 16             # the texture files one model may name (kModelTextures)
VARIANT_TEXTURES = 256          # the entries of one level's list (kVariantTextures)
LIBRARY_TEXTURES = 512 << 20    # the texture files kept, all packs together (kLibraryTextureBytes): here, this mod's alone
WRAPS = ("repeat", "clamp", "mirror")


# ---------------------------------------------------------------- mod.txt

def _trim(s: str) -> str:
    return s.strip(" \t\r\n\v\f")


def _composition_sound(value: str) -> bool:
    """Whether the add-on keeps this composition ("id,name,unit [least usual most],..."): no more than
    128 units in order, and of none more than 1000 (rollingstock.h, flush)."""
    parts = [t for t in (_trim(x) for x in value.split(",")) if t]
    if len(parts) > MAX_COMPOSITION_ENTRIES + 2:
        return False
    for part in parts[2:]:
        sp = part.find(" ")
        lo, counted = 1, False
        for w in (part[sp:].split(" ") if sp >= 0 else ()):
            if w and w[0] in "0123456789" and not counted:
                lo = min(int(re.match(r"[0-9]+", w).group()), 2 ** 31 - 1)   # its least: the first number after its name
                counted = True
        if lo > MAX_COMPOSITION_COUNT:
            return False
    return True


def parse_mod_txt(text: str, id_bytes=None) -> dict:
    """{"meta": {...ModMeta...}, "units": [{id, length, width, tags, name}], "left_out": {"units", "compositions"}}
    id_bytes(id): how many bytes the id takes in the file (UTF-8 when not given)."""
    id_bytes = id_bytes or (lambda t: len(t.encode("utf-8", errors="replace")))
    sections = []
    cur = None
    for raw in text.split("\n"):
        line = _trim(raw)
        if not line or line[0] in ";#":
            continue
        if line[0] == "[":
            e = line.find("]")
            cur = {"name": line[1:e if e >= 0 else None], "kv": []}
            sections.append(cur)
            continue
        if cur is None:
            cur = {"name": "", "kv": []}
            sections.append(cur)
        eq = line.find("=")
        if eq >= 0:
            cur["kv"].append((_trim(line[:eq]), _trim(line[eq + 1:])))
    meta = {}
    units = []
    left_out = {"units": 0, "compositions": 0}
    for sec in sections:
        if sec["name"].lstrip("﻿") == "ModMeta":
            for k, v in sec["kv"]:
                meta[k] = v
        if sec["name"] in ("TrainMultipleUnit", "Train"):
            left_out["compositions"] += sum(1 for k, v in sec["kv"] if k.startswith("composition") and not _composition_sound(v))
        if sec["name"] != "TrainUnit":
            continue
        u = {"id": "", "length": 0.0, "width": 0.0, "tags": [], "name": "",
             "tex_base": [], "tex_top": [], "tex_decors": [], "tex_m_width": 30.0, "tex_m_height": 3.75}
        for k, v in sec["kv"]:
            if k == "id":
                u["id"] = v
            elif k == "tags":
                u["tags"] = [t for t in re.split(r"[\s,]+", v) if t]
            elif k in ("length", "width"):
                u[k] = _number(v)
            elif k == "name_en" or (k == "name" and not u["name"]):
                u["name"] = v
            elif k == "max_pax":
                u["max_pax"] = _number(v)
            elif k in ("tex_base", "tex_top", "tex_decors"):
                # the sprite's pictures, paths inside the mod folder (comma separated; the key may repeat)
                u[k] += [p.strip() for p in v.split(",") if p.strip()]
            elif k in ("tex_m_width", "tex_m_height"):
                n = _number(v)
                if n > 0:
                    u[k] = n
        if u["id"] and as_f32(u["length"]) > 0:    # (the add-on keeps the length in a float)
            # an id too long, or a unit past as many as a list may hold, is left out (and counted)
            if id_bytes(u["id"]) <= MAX_UNIT_ID and len(units) < MAX_LIST_UNITS:
                units.append(u)
            else:
                left_out["units"] += 1
    return {"meta": meta, "units": units, "left_out": left_out}


def _number(s: str) -> float:
    """A number of a mod.txt as the add-on reads one (rollingstock.h, number): blanks, one +, then as
    far as it makes a number; 0 where there is none, or one not finite or past a float's."""
    s = s.lstrip(" \t")
    if s[:1] == "+":
        s = s[1:]
    m = re.match(r"-?([0-9]+\.?[0-9]*|\.[0-9]+)([eE][+-]?[0-9]+)?", s)
    try:
        v = float(m.group(0)) if m else 0.0
    except ValueError:
        v = 0.0
    return v if v == v and abs(v) <= 3.0e38 else 0.0


def read_mod_txt(path: Path) -> dict:
    """The mod.txt at `path` (parse_mod_txt), with "too_large": the add-on does not read a list of
    more than 4 MB at all, so such a one has no units here either (its [ModMeta] is still told)."""
    with open(path, "rb") as f:
        data = f.read(MAX_MODTXT + 1)
    too_large = len(data) > MAX_MODTXT
    data = data[:MAX_MODTXT]
    count = None
    try:
        text = data.decode("utf-8", errors="replace" if too_large else "strict")
    except UnicodeDecodeError:
        text = data.decode("cp1252", errors="replace")
        count = len     # (a byte a character)
    out = parse_mod_txt(text, count)
    out["too_large"] = too_large
    if too_large:
        out["units"] = []
    return out


# ---------------------------------------------------------------- the add-on's JSON

_WS = re.compile(rb"[ \t\n\r]*")
_NUMBER_CHARS = re.compile(rb"[+\-0-9.eE]+")
_NUMBER = re.compile(rb"-?(?:[0-9]+\.?[0-9]*|\.[0-9]+)(?:[eE][+-]?[0-9]+)?")
_NONZERO = re.compile(rb"[1-9]")
_STRING_RUN = re.compile(rb'[^"\\]*')
_ESCAPES = {ord("n"): 10, ord("t"): 9, ord("r"): 13, ord("b"): 8, ord("f"): 12}
_HEX = {**{ord(c): i for i, c in enumerate("0123456789")}, **{ord(c): 10 + i for i, c in enumerate("abcdef")},
        **{ord(c): 10 + i for i, c in enumerate("ABCDEF")}}
JSON_DEPTH = 64


def addon_json(raw: bytes):
    """Parse as the add-on's little JSON reader does (src/vehicle_models.h, JsonParser), rule for
    rule: only space, tab and line ends between values; at most 64 levels of nesting; a string ends
    at the next unescaped quote, whatever bytes it holds; a number is the run of + - digits . e E,
    read as far as it makes one (0 when it makes none, infinite when too large); true, false, null;
    the first of duplicate keys wins; nothing may follow the value. Numbers come back as floats: one
    out of a double's range is 0 when its exponent is negative and infinite otherwise (so the add-on
    has it, also for a number written small without an exponent).
    Raises ValueError with the reason."""
    if raw.startswith(b"\xef\xbb\xbf"):
        raise ValueError("it starts with a UTF-8 byte order mark (BOM), which the add-on's reader does not accept")
    n = len(raw)
    pos = 0

    def space():
        nonlocal pos
        pos = _WS.match(raw, pos).end()

    def string():
        nonlocal pos
        out = bytearray()
        pos += 1
        while True:
            run = _STRING_RUN.match(raw, pos)
            out += run.group()
            pos = run.end()
            if pos >= n:
                raise ValueError("a string without its closing quote")
            if raw[pos] == 0x22:
                pos += 1
                return out.decode("utf-8", errors="replace")
            pos += 1
            if pos >= n:
                raise ValueError("a string without its closing quote")
            x = raw[pos]
            pos += 1
            if x == 0x75:  # \uXXXX, as UTF-8 (a digit that is not hexadecimal counts as 0)
                if n - pos < 4:
                    raise ValueError("a string without its closing quote")
                cp = 0
                for h in raw[pos:pos + 4]:
                    cp = cp * 16 + _HEX.get(h, 0)
                pos += 4
                if cp < 0x80:
                    out.append(cp)
                elif cp < 0x800:
                    out += bytes((0xC0 | (cp >> 6), 0x80 | (cp & 63)))
                else:
                    out += bytes((0xE0 | (cp >> 12), 0x80 | ((cp >> 6) & 63), 0x80 | (cp & 63)))
            else:
                out.append(_ESCAPES.get(x, x))

    def value(depth):
        nonlocal pos
        if depth > JSON_DEPTH:
            raise ValueError(f"it is nested more than {JSON_DEPTH} levels deep, which the add-on's reader does not accept")
        space()
        if pos >= n:
            raise ValueError("it ends where a value should be")
        c = raw[pos]
        if c == 0x7B:  # {
            pos += 1
            out = {}
            space()
            if pos < n and raw[pos] == 0x7D:
                pos += 1
                return out
            while True:
                space()
                if pos >= n or raw[pos] != 0x22:
                    raise ValueError(f"a name in quotes is expected at byte {pos}")
                key = string()
                space()
                if pos >= n or raw[pos] != 0x3A:
                    raise ValueError(f"a colon is expected at byte {pos}")
                pos += 1
                item = value(depth + 1)
                if key not in out:
                    out[key] = item
                space()
                if pos < n and raw[pos] == 0x2C:
                    pos += 1
                    continue
                if pos < n and raw[pos] == 0x7D:
                    pos += 1
                    return out
                raise ValueError(f"a comma or }} is expected at byte {pos}")
        if c == 0x5B:  # [
            pos += 1
            out = []
            space()
            if pos < n and raw[pos] == 0x5D:
                pos += 1
                return out
            while True:
                out.append(value(depth + 1))
                space()
                if pos < n and raw[pos] == 0x2C:
                    pos += 1
                    continue
                if pos < n and raw[pos] == 0x5D:
                    pos += 1
                    return out
                raise ValueError(f"a comma or ] is expected at byte {pos}")
        if c == 0x22:
            return string()
        for word, v in ((b"true", True), (b"false", False), (b"null", None)):
            if raw.startswith(word, pos):
                pos += len(word)
                return v
        run = _NUMBER_CHARS.match(raw, pos)
        if run is None:
            raise ValueError(f"a value is expected at byte {pos}")
        pos = run.end()
        token = run.group()
        if token[:1] == b"+":
            token = token[1:]
        num = _NUMBER.match(token)
        if not num:
            return 0.0
        v = float(num.group())
        if math.isinf(v) or (v == 0.0 and _NONZERO.search(re.split(rb"[eE]", num.group())[0])):
            # (too large or too small for a double: which, the add-on tells by the exponent's sign)
            e = re.search(rb"[eE]", token)
            tiny = e is not None and token[e.end():e.end() + 1] == b"-"
            return 0.0 if tiny else (-math.inf if token[:1] == b"-" else math.inf)
        return v

    root = value(0)
    space()
    if pos != n:
        raise ValueError(f"something follows the JSON value at byte {pos}")
    return root


def _num(d, key, fallback):
    v = d.get(key) if isinstance(d, dict) else None
    return float(v) if isinstance(v, float) else fallback


def _f32(x: float) -> float:
    """A double as the add-on keeps it in a float."""
    try:
        return struct.unpack("<f", struct.pack("<f", x))[0]
    except OverflowError:
        return math.copysign(math.inf, x)


def _finite(x):
    return x if isinstance(x, (int, float)) and math.isfinite(x) else None


def _text(d, key):
    v = d.get(key) if isinstance(d, dict) else None
    return v if isinstance(v, str) else ""


# ---------------------------------------------------------------- textures

def _inflate(packed: bytes, limit: int):
    """tiles.h's inflate_any: zlib, gzip or raw DEFLATE, told apart by how they begin; None for what cannot be
    unpacked, ends early or comes to more than `limit` bytes. (The checksum at the end is not looked at.)"""
    n = len(packed)
    at = 0
    if n >= 18 and packed[0] == 0x1f and packed[1] == 0x8b and packed[2] == 8:
        flags, at = packed[3], 10
        if flags & 4:
            if at + 2 > n:
                return None
            at += 2 + (packed[at] | (packed[at + 1] << 8))
        for bit in (8, 16):
            if flags & bit:
                while at < n and packed[at] != 0:
                    at += 1
                at += 1
        if flags & 2:
            at += 2
        if at >= n:
            return None
    elif n >= 2 and (packed[0] & 0x0f) == 8 and ((packed[0] << 8) | packed[1]) % 31 == 0 and (packed[1] & 0x20) == 0:
        at = 2
    try:
        d = zlib.decompressobj(-15)
        raw = d.decompress(packed[at:], limit + 1)
    except zlib.error:
        return None
    return raw if d.eof and len(raw) <= limit else None


def texture_refusal(data: bytes):
    """Why the add-on would not use a texture file - (its issue code, what the file is in its words) - or None for
    one it reads: model_textures.h's texture_decode, check for check and word for word."""
    n = len(data)
    if n > TEXTURE_FILE:
        return "texture_too_large", "larger than a texture's file may be (24 MB)"
    if n < 8 or data[:8] != b"\x89PNG\r\n\x1a\n":
        return "texture_not_png", "not a PNG file"
    at = 8
    w = h = channels = 0
    header = end = False
    packed = []
    while not end:
        if n - at < 12:
            return "texture_broken", "a PNG file that ends too early"
        size = struct.unpack_from(">I", data, at)[0]
        if size > n - at - 12:
            return "texture_broken", "a PNG file that ends too early"
        name = data[at + 4:at + 8]
        if not header:
            if name != b"IHDR" or size != 13:
                return "texture_broken", "a PNG file that does not begin with its header"
            w, h, depth, colour, packing, filtering, interlace = struct.unpack_from(">IIBBBBB", data, at + 8)
            if w == 0 or h == 0:
                return "texture_broken", "a texture of no size"
            if w > TEXTURE_SIDE or h > TEXTURE_SIDE:
                return "texture_size", "more than 2048 pixels a side"
            if depth != 8 or colour not in (2, 6) or packing != 0 or filtering != 0 or interlace != 0:
                return "texture_format", "not a PNG of 8 bits a channel, RGB or RGBA, without interlacing"
            channels = 4 if colour == 6 else 3
            header = True
        elif name == b"IDAT":
            packed.append(data[at + 8:at + 8 + size])
        elif name == b"IEND":
            end = True
        at += 12 + size
    row = w * channels
    need = (row + 1) * h
    packed = b"".join(packed)
    raw = _inflate(packed, need) if packed else None
    if raw is None or len(raw) != need:
        return "texture_broken", "a PNG file whose pixels cannot be unpacked, or are not as many as its size says"
    if max(raw[0::row + 1]) > 4:
        return "texture_broken", "a PNG file with a row filtered in no known way"
    return None


class _Paint:
    """What check_manifest keeps of a pack's textures as it goes: VehicleLibrary's PackTextures and its counts."""

    def __init__(self, nd: Path):
        self.nd = nd
        self.by_file = {}       # file -> {"sha", "size", "good", "code", "why"}
        self.by_hash = {}       # hash -> size, of those found good
        self.texture_bytes = 0
        self.read_bytes = 0     # (set by check_manifest before each model, read back after it)

    def texture(self, file: str, digest: str) -> dict:
        """pack_texture: a texture file of the pack, read, hashed and checked once."""
        seen = self.by_file.get(file)
        if seen is not None:
            return seen
        t = {"sha": "", "size": 0, "good": False, "code": "", "why": ""}
        data = None
        if self.read_bytes >= LIBRARY_READ:
            t.update(code="limit_textures_read", why=f"the packs read before it are as much as is read ({LIBRARY_READ >> 20} MB)")
        else:
            try:
                with open(self.nd / file, "rb") as f:
                    data = f.read(MAX_MODEL_FILE + 1)
                if len(data) > MAX_MODEL_FILE:
                    raise OSError("larger than 64 MB")
            except (OSError, ValueError):
                data = None
                t.update(code="texture_unreadable", why="it cannot be read")
        if data is not None:
            self.read_bytes += len(data)
            if len(data) > TEXTURE_FILE:
                t.update(code="texture_too_large", why=f"it is larger than a texture's file may be ({TEXTURE_FILE >> 20} MB)")
            else:
                t["sha"] = hashlib.sha256(data).hexdigest()
                t["size"] = len(data)
                if t["sha"] != digest:
                    t.update(code="texture_hash_mismatch", why="it is not the file the manifest names (its hash differs)")
                elif t["sha"] in self.by_hash:
                    t["good"] = True
                else:
                    bad = texture_refusal(data)
                    if bad is not None:
                        t.update(code=bad[0], why="it is " + bad[1])
                    elif self.texture_bytes + len(data) > LIBRARY_TEXTURES:
                        t.update(code="limit_textures_total", why=f"the textures kept before it fill the memory textures may take ({LIBRARY_TEXTURES >> 20} MB)")
                    else:
                        t["good"] = True
                        self.texture_bytes += len(data)
                        self.by_hash[t["sha"]] = len(data)
        self.by_file[file] = t
        return t


def _read_paint(listed, lod: int, gm: dict, label: str, unit: str, paint: _Paint, so_far: dict, out: dict):
    """read_paint: one level's list of textures. -> what each material of the level is drawn with (None, or
    (hash, wrap_s, wrap_t)), None when the list is none. The add-on's log lines go to out["notes"], the same as
    sentences about the unit to out["warnings"]; so_far: {"files": [...], "said": set(), "used": {hash: size}}."""
    level = f"level {lod}"

    def skip(code, file, what):
        if (code, file) in so_far["said"]:
            return
        so_far["said"].add((code, file))
        out["notes"].append(f"{label}: " + (f"{file}: " if file else "") + what)
        out["warnings"].append(f"{unit}: " + (f"{file}: " if file else "") + what)
        so_far["codes"].append(code)
    if not isinstance(listed, list):
        skip("texture_list", "", level + "'s textures is not a list; its materials keep their plain colours")
        return None
    count = len(gm["materials"])
    drawn = [None] * count
    named = [False] * count
    for k, e in enumerate(listed, 1):
        if k > VARIANT_TEXTURES:
            skip("limit_variant_textures", "", f"{level}'s list names more textures than a level may ({VARIANT_TEXTURES}); the rest are not read")
            break
        entry = f"entry {k} of {level}'s textures"
        number = _num(e, "material", -1)
        file = _text(e, "file")
        digest = _lower(_text(e, "sha256"))
        wraps = []
        for key in ("wrap_s", "wrap_t"):
            w = e.get(key) if isinstance(e, dict) else None
            wraps.append(0 if w is None and not (isinstance(e, dict) and key in e) else (WRAPS.index(w) if isinstance(w, str) and w in WRAPS else -1))
        factor = e.get("factor") if isinstance(e, dict) else None
        factor_given = isinstance(e, dict) and "factor" in e
        factor_good = not factor_given or (isinstance(factor, list) and len(factor) == 4 and
                                          all(isinstance(f, (int, float)) and not isinstance(f, bool) and 0 <= f <= 1 for f in factor))
        if (not (0 <= number < 256 and number == math.floor(number)) or not plain_name(file) or len(digest.encode("utf-8", errors="replace")) != 64
                or wraps[0] < 0 or wraps[1] < 0 or not factor_good):
            skip("texture_entry_incomplete", file if plain_name(file) else "",
                 entry + " is skipped: it needs a material's number, a plain file name and a hash; a wrap mode must be repeat, clamp or mirror, "
                 "a factor four numbers from 0 to 1")
            continue
        mat = int(number)
        if mat >= count:
            skip("texture_material", file, f"{entry} is skipped: it names material {mat}, and the level has {count}")
            continue
        if named[mat]:
            skip("texture_material", file, f"{entry} is skipped: material {mat} is given a texture a second time, and the first is kept")
            continue
        named[mat] = True
        if file not in so_far["files"]:
            if len(so_far["files"]) >= MODEL_TEXTURES:
                skip("limit_model_textures", "", f"the model names more texture files than a model may ({MODEL_TEXTURES}); the materials of the rest keep their plain colours")
                continue
            so_far["files"].append(file)
        found = paint.texture(file, digest)
        if not found["good"]:
            skip(found["code"], file, found["why"] + "; the material keeps its plain colour")
            continue
        if found["sha"] != digest:
            skip("texture_hash_mismatch", file, "it is not the file the manifest names (its hash differs); the material keeps its plain colour")
            continue
        so_far["used"][found["sha"]] = found["size"]
        drawn[mat] = (found["sha"], wraps[0], wraps[1])
    return drawn


def _lower(s: str) -> str:
    """As the add-on makes a hash lower case: the letters A to Z only."""
    return "".join(chr(ord(ch) + 32) if "A" <= ch <= "Z" else ch for ch in s)


def _paint_bytes(gm: dict, drawn) -> int:
    """What a level with textures takes beside its vertices and triangles (bake_model): twelve bytes a vertex, and
    eight for each run of triangles that are drawn alike (glass or not, the texture, how it is laid on)."""
    if not drawn or not any(drawn):
        return 0
    verts = 0
    runs = set()
    for p in gm["parts"]:
        for pr in p["prims"]:
            verts += len(pr["verts"]) // 8
            if len(pr["idx"]):
                runs.add((gm["materials"][pr["material"]]["blend"], drawn[pr["material"]]))
    return verts * TEX_VERTEX_BYTES + len(runs) * RANGE_BYTES


# ---------------------------------------------------------------- nimby3d/manifest.json

def one_line(text: str) -> str:
    """A note as the add-on's log holds it: one line, whatever a manifest put into the names it is made of. A
    unit's name may hold a line break, and what followed it would stand in the log as a line of its own - so the
    add-on writes every character below a blank, and DEL, as a blank (src/health.h, one_line)."""
    return "".join(" " if c < " " or c == chr(127) else c for c in text)


def check_manifest(folder: Path, mod: str) -> dict:
    """Judge <folder>/nimby3d/manifest.json for the mod named `mod` (its Workshop item: the folder's
    name; "" for the game's own trains, whose source must be "builtin"), as the add-on would.

    {"found": bool, "used": bool, "notes": [add-on log lines], "problems": [str] (why the add-on uses
     nothing of this manifest), "warnings": [str] (entries it passes over while using the others),
     "models": [{"unit_id", "used", "why", "lods": [{lod, file, triangles, ok, why}], "length_m", "width_m",
     "textures": how many texture files it is drawn with, "texture_issues": [the add-on's issue codes for
     those it is not]}] (those the add-on reads: the first 512 of the manifest), "source_workshop_id": str}"""
    out = _check_manifest(folder, mod)
    out["notes"] = [one_line(note) for note in out["notes"]]
    return out


def _check_manifest(folder: Path, mod: str) -> dict:
    nd = Path(folder) / "nimby3d"
    out = {"found": False, "used": False, "notes": [], "problems": [], "warnings": [], "models": [], "source_workshop_id": None}
    man = nd / "manifest.json"
    if not man.is_file():
        return out
    out["found"] = True
    who = mod or "game"
    try:
        with open(man, "rb") as f:
            raw = f.read(MAX_MANIFEST + 1)
    except OSError as ex:
        # (a manifest that cannot be opened is no pack to the add-on: it says nothing of it)
        out["problems"].append(f"manifest.json cannot be read as the add-on reads it: {ex.strerror or ex}")
        return out
    if len(raw) > MAX_MANIFEST:
        out["notes"].append(f"{mod}: manifest.json is larger than a manifest is (1 MB); not used")
        out["problems"].append("manifest.json is larger than 1 MB (1,048,576 bytes): the add-on does not read it")
        return out
    read_bytes = len(raw)   # files read so far (the add-on counts them over all packs: LIBRARY_READ)
    try:
        root = addon_json(raw)
    except ValueError as ex:
        out["notes"].append(f"{mod}: manifest.json is not JSON; not used")
        out["problems"].append(f"manifest.json cannot be read as the add-on reads it: {ex}")
        return out
    if not isinstance(root, dict):
        out["notes"].append(f"{mod}: manifest.json is not JSON; not used")
        out["problems"].append("manifest.json must hold a JSON object { ... }")
        return out
    if _num(root, "schema", 0) != 2 or _text(root, "native_format") != "GOV2":
        out["notes"].append(f"{mod}: a manifest of another schema or format; not used")
        out["problems"].append('the manifest must have "schema": 2 (a number) and "native_format": "GOV2"')
        return out
    source = _text(root, "source_workshop_id")
    out["source_workshop_id"] = source
    if (source != "builtin") if not mod else (source != mod):
        said = source.encode("utf-8", errors="replace")[:80].decode("utf-8", errors="replace") or "nothing named"
        whose = mod or "the game's own trains"
        out["notes"].append(f"{whose}: the manifest is for {said}, not this; not used")
        out["problems"].append(f'"source_workshop_id" is {source!r} but must be {"builtin" if not mod else mod!r}'
                               + ("" if not mod else " (the mod folder's name: its Workshop item number)"))
        return out
    models = root.get("models")
    if not isinstance(models, list):
        out["problems"].append('the manifest has no "models" list')
        return out
    kept = set()        # the units whose model is kept: one named again keeps the first
    kept_bytes = 0      # what the models kept take on the card (LIBRARY_KEPT)
    paint = _Paint(nd)  # the pack's texture files, as they are found
    for i, mv in enumerate(models):
        if i >= MAX_MANIFEST_MODELS:
            out["notes"].append(f"{who}: more models than a manifest may name ({MAX_MANIFEST_MODELS}); the rest are not read")
            out["warnings"].append(f"the manifest names {len(models)} models: the add-on reads the first {MAX_MANIFEST_MODELS} only")
            break
        unit = _text(mv, "unit_id")
        # (the numbers as the manifest has them, as the add-on judges them)
        length = _num(mv, "length_m", 0)
        vars_ = mv.get("variants") if isinstance(mv, dict) else None
        rec = {"unit_id": unit, "used": False, "why": "", "lods": [], "length_m": _finite(length), "width_m": _finite(_num(mv, "width_m", 0))}
        out["models"].append(rec)
        if not unit or len(unit.encode("utf-8", errors="replace")) > MAX_UNIT_ID or not length > 0 or not isinstance(vars_, list):
            rec["why"] = "skipped without a word in the log: it needs unit_id (of at most 256 bytes), length_m above 0 and a variants list"
            out["warnings"].append(f"models[{i}] ({unit[:80] or 'no unit_id'}): {rec['why']}")
            continue
        label = f"{who}/{unit}"
        if unit in kept:
            out["notes"].append(f"{label}: named again; the model read first is kept")
            rec["why"] = "another model for this unit comes first in the manifest; this one is never drawn"
            out["warnings"].append(f"{unit}: {rec['why']}")
            continue
        good, why = True, ""
        if length < LENGTH_LEAST or length > LENGTH_MOST:
            good, why = False, NO_LENGTH
        elif read_bytes >= LIBRARY_READ:
            good, why = False, f"the packs read before it are as much as is read ({LIBRARY_READ >> 20} MB)"
        lods = {}
        given = set()
        takes = 0
        so_far = {"files": [], "said": set(), "used": {}, "codes": []}
        for var in (vars_ if good else ()):
            level = _num(var, "lod", -1)
            lod = int(level) if -1.0 < level < 3.0 else -1
            file = _text(var, "native_mesh")
            digest = _text(var, "native_sha256")
            entry = {"lod": lod, "file": file, "ok": False, "why": "", "triangles": None}
            rec["lods"].append(entry)
            if lod < 0 or lod > 2 or not plain_name(file) or len(digest.encode("utf-8", errors="replace")) != 64:
                good, why = False, "a variant without a level, a plain file name or a hash"
                entry["why"] = why
                break
            if lod in given:    # (one file a level)
                good, why = False, "a level of detail given twice"
                entry["why"] = why
                break
            given.add(lod)
            path = nd / file
            try:
                with open(path, "rb") as f:
                    data = f.read(MAX_MODEL_FILE + 1)
                if len(data) > MAX_MODEL_FILE:
                    raise OSError("larger than 64 MB")
            except (OSError, ValueError):
                good, why = False, f"{file} cannot be read"
                entry["why"] = why
                break
            read_bytes += len(data)
            if hashlib.sha256(data).hexdigest() != digest.lower():
                good, why = False, f"{file} is not the file the manifest names (its hash differs)"
                entry["why"] = why
                break
            try:
                gm = decode(data)
                if gm["version"] != 2:
                    raise GovError("not GOV2")
            except GovError as ex:
                good, why = False, f"{file}: {ex}"
                entry["why"] = why
                break
            st = bake_stats(gm)
            # the textures its materials are painted with, if it names any
            drawn = None
            if isinstance(var, dict) and "textures" in var:
                paint.read_bytes = read_bytes
                drawn = _read_paint(var["textures"], lod, gm, label, unit, paint, so_far, out)
                read_bytes = paint.read_bytes
            takes += st["vertices"] * VERTEX_BYTES + st["triangles"] * 12 + _paint_bytes(gm, drawn)
            del gm, data
            if st["reach_x"] > REACH_LENGTHS * length:
                good, why = False, f"{file}: {TOO_FAR}"
                entry["why"] = why
                break
            entry.update(ok=True, triangles=st["triangles"], vertices=st["vertices"], door_vertices=st["door_vertices"], extent=st["extent"])
            lods[lod] = st
        count = (max(lods) + 1) if lods else 0
        if good:
            for lv in range(count):
                if lv not in lods or lods[lv]["vertices"] == 0:
                    good, why = False, "a level of detail is missing"
        if good and count > 0 and kept_bytes + takes > LIBRARY_KEPT:
            good, why = False, f"the models read before it fill the memory the models may take ({LIBRARY_KEPT >> 20} MB)"
        if not good or count == 0:
            rec["why"] = why or "no level of detail"
            out["notes"].append(f"{label}: not used ({why})")  # (the add-on's words, empty when no variant)
            continue
        tri = [lods[lv]["triangles"] if lv in lods else 0 for lv in range(3)]
        n = len(so_far["used"])
        out["notes"].append(f"{label}: {count} levels, {tri[0]} / {tri[1] if count > 1 else 0} / {tri[2] if count > 2 else 0} triangles"
                            + (f", {n} texture{'' if n == 1 else 's'}" if n else ""))
        kept.add(unit)
        kept_bytes += takes
        rec["used"] = True
        rec["textures"] = n
        rec["texture_issues"] = so_far["codes"]
        out["used"] = True
    return out
