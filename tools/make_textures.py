"""Make nimby3d_textures.bin: the surfaces' textures and the rooms seen through windows.

Sources (CC0 1.0, listed in THIRD_PARTY_NOTICES.md):
  ambientCG 1K-JPG materials (colour, OpenGL normal, roughness, ambient occlusion, displacement;
  the facades also emission and metalness), Poly Haven 1K indoor HDRIs (equirectangular, Radiance RGBE).

Usage: python tools/make_textures.py [<source dir>] [<output>]
  default source assets/textures (or N3D_TEXTURE_SRC), output build/nimby3d_textures.bin

Layout (little endian):
  "N3DT" u32 version=1 u32 materials u32 size
  per material: char name[32], float tile_m (metres one repeat covers), float mean_rgb[3] (linear 0..1 of
    the colour map, for tinting), u32 flags (1: has the facade map), then maps, each u32 bytes + zlib data:
    colour  RGBA8: rgb the colour (sRGB), a the height (displacement, 0 low .. 255 high)
    normal  RGBA8: rg the normal's x, y (OpenGL convention, 128 = 0), b roughness, a ambient occlusion
    facade  RGBA8 (flag 1 only, the Facade* materials): r emission, g metalness, b glass (dark and smooth), a 0
  u32 rooms u32 face
  per room: char name[32], u32 bytes + zlib of 6 faces RGBA8 face x face, in Direct3D's cube order
    (+X, -X, +Y, -Y, +Z, -Z; +Y up, +Z the panorama's middle), sRGB, tone-mapped; a = 255
"""
import os
import struct
import sys
import zlib
from pathlib import Path

import numpy as np
from PIL import Image

HERE = Path(__file__).resolve().parents[1]
SIZE = 512
FACE = 128

# (name, ambientCG id, metres a repeat covers)
MATERIALS = [
    ("grass", "Grass004", 2.5),
    ("forest_floor", "Ground037", 3.0),
    ("sand", "Ground093C", 3.0),
    ("snow", "Snow010A", 3.0),
    ("rock", "Rock058", 4.0),
    ("soil", "Ground048", 2.5),
    ("gravel", "Gravel043", 1.5),
    ("asphalt", "Asphalt033", 3.0),
    ("paving", "PavingStones128", 2.0),
    ("concrete_light", "Concrete034", 3.0),
    ("brick_red", "Bricks101", 1.6),
    ("stone_irregular", "Bricks075A", 2.0),
    ("brick_old", "Bricks097", 1.6),
    ("stone_rubble", "Bricks102", 2.0),
    ("plaster", "Plaster001", 3.0),
    ("concrete_dark", "Concrete036", 3.0),
    ("siding", "WoodSiding009", 2.0),
    ("metal", "CorrugatedSteel005", 2.0),
    ("curtain_wall", "Facade001", 36.0),  # 16 x 10 panes: 2.25 m by a 3.6 m storey
    ("tower_brick", "Facade018A", 20.0),
    ("tower_office", "Facade020A", 20.0),
    ("roof_clay", "RoofingTiles013A", 2.0),
    ("roof_grey", "RoofingTiles015A", 2.0),
]
ROOMS = ["hotel_room", "old_room", "lythwood_room", "combination_room", "anniversary_lounge", "small_empty_room_3", "unfinished_office",
         "unfinished_office_night", "phone_shop", "decor_shop", "comfy_cafe", "reading_room", "hospital_room", "empty_warehouse_01"]


def load(path, mode="L"):
    if not path.exists():
        return None
    im = Image.open(path).convert(mode)
    if im.size != (SIZE, SIZE):
        im = im.resize((SIZE, SIZE), Image.LANCZOS)
    return np.asarray(im)


def srgb_to_linear(c):
    c = c / 255.0
    return np.where(c <= 0.04045, c / 12.92, ((c + 0.055) / 1.055) ** 2.4)


def material(src, name, aid, tile):
    d = src / "ambientcg" / aid
    p = lambda kind: d / f"{aid}_1K-JPG_{kind}.jpg"
    col = load(p("Color"), "RGB")
    if col is None:
        raise SystemExit(f"{aid}: no colour map in {d}")
    disp = load(p("Displacement"))
    nrm = load(p("NormalGL"), "RGB")
    rough = load(p("Roughness"))
    ao = load(p("AmbientOcclusion"))
    emit = load(p("Emission"), "RGB")
    metal = load(p("Metalness"))
    h = disp if disp is not None else np.full((SIZE, SIZE), 128, np.uint8)
    colour = np.dstack([col, h]).astype(np.uint8)
    nx = nrm[..., 0] if nrm is not None else np.full((SIZE, SIZE), 128, np.uint8)
    ny = nrm[..., 1] if nrm is not None else np.full((SIZE, SIZE), 128, np.uint8)
    rb = rough if rough is not None else np.full((SIZE, SIZE), 200, np.uint8)
    oa = ao if ao is not None else np.full((SIZE, SIZE), 255, np.uint8)
    normal = np.dstack([nx, ny, rb, oa]).astype(np.uint8)
    flags = 0
    extra = None
    if aid.startswith("Facade"):  # (the facade maps: the shaders know them as 0, 1, 2 in this order)
        flags |= 1
        e = emit.max(axis=2) if emit is not None else np.zeros((SIZE, SIZE), np.uint8)
        m = metal if metal is not None else np.zeros((SIZE, SIZE), np.uint8)
        # glass: dark and smooth (the windows of a facade texture)
        lum = col.astype(np.float32) @ np.array([0.3, 0.5, 0.2], np.float32)
        glass = np.clip((150.0 - rb.astype(np.float32)) / 90.0, 0, 1) * np.clip((170.0 - lum) / 100.0, 0, 1)
        extra = np.dstack([e, m, (glass * 255).astype(np.uint8), np.zeros((SIZE, SIZE), np.uint8)]).astype(np.uint8)
    mean = srgb_to_linear(col.reshape(-1, 3).astype(np.float64)).mean(axis=0)
    out = struct.pack("<32sf3fI", name.encode()[:31], tile, *[float(x) for x in mean], flags)
    for m in (colour, normal) + ((extra,) if extra is not None else ()):
        z = zlib.compress(m.tobytes(), 9)
        out += struct.pack("<I", len(z)) + z
    return out


def read_hdr(path):
    """Radiance RGBE (new-style run-length scanlines, or flat): float32 H x W x 3"""
    data = path.read_bytes()
    end = data.index(b"\n\n") + 2
    line_end = data.index(b"\n", end)
    res = data[end:line_end].decode().split()
    h, w = int(res[1]), int(res[3])
    flip_y = res[0] == "+Y"
    pos = line_end + 1
    img = np.zeros((h, w, 4), np.uint8)
    for y in range(h):
        if data[pos] == 2 and data[pos + 1] == 2 and (data[pos + 2] << 8 | data[pos + 3]) == w:
            pos += 4
            for c in range(4):
                x = 0
                row = img[y, :, c]
                while x < w:
                    n = data[pos]
                    pos += 1
                    if n > 128:
                        n -= 128
                        row[x:x + n] = data[pos]
                        pos += 1
                    else:
                        row[x:x + n] = np.frombuffer(data, np.uint8, n, pos)
                        pos += n
                    x += n
        else:
            img[y] = np.frombuffer(data, np.uint8, w * 4, pos).reshape(w, 4)
            pos += w * 4
    if flip_y:
        img = img[::-1]
    e = img[..., 3].astype(np.int32)
    scale = np.where(e > 0, np.ldexp(1.0, e - 136), 0.0)
    return img[..., :3].astype(np.float64) * scale[..., None]


def cube_faces(eq):
    """six faces of FACE x FACE from an equirectangular panorama, Direct3D order and convention"""
    h, w, _ = eq.shape
    a = (np.arange(FACE) + 0.5) / FACE * 2 - 1
    u, v = np.meshgrid(a, -a)  # u right, v up (row 0 at the top)
    one = np.ones_like(u)
    dirs = [
        (one, v, -u),   # +X: right is -Z
        (-one, v, u),   # -X: right is +Z
        (u, one, -v),   # +Y: up is -Z
        (u, -one, v),   # -Y: up is +Z
        (u, v, one),    # +Z: right is +X
        (-u, v, -one),  # -Z: right is -X
    ]
    faces = []
    for x, y, z in dirs:
        l = np.sqrt(x * x + y * y + z * z)
        x, y, z = x / l, y / l, z / l
        lon = np.arctan2(x, z)            # 0 at the panorama's middle
        lat = np.arcsin(np.clip(y, -1, 1))
        fx = (lon / (2 * np.pi) + 0.5) * w - 0.5
        fy = (0.5 - lat / np.pi) * h - 0.5
        x0 = np.floor(fx).astype(int)
        y0 = np.floor(fy).astype(int)
        tx, ty = (fx - x0)[..., None], (fy - y0)[..., None]
        x1 = (x0 + 1) % w
        x0 %= w
        y0c, y1c = np.clip(y0, 0, h - 1), np.clip(y0 + 1, 0, h - 1)
        c = (eq[y0c, x0] * (1 - tx) + eq[y0c, x1] * tx) * (1 - ty) + (eq[y1c, x0] * (1 - tx) + eq[y1c, x1] * tx) * ty
        faces.append(c)
    return faces


def room(src, name):
    eq = read_hdr(src / "polyhaven" / f"{name}_1k.hdr")
    faces = cube_faces(eq)
    allpx = np.concatenate([f.reshape(-1, 3) for f in faces])
    lum = allpx @ np.array([0.2126, 0.7152, 0.0722])
    k = 0.30 / max(np.median(lum), 1e-6)  # the room's middle tone at 0.3
    out = b""
    for f in faces:
        c = f * k
        c = c / (1.0 + c / 2.5)  # a soft shoulder: lamps and windows stay bright, not white blotches
        c = np.clip(c, 0, 1)
        s = np.where(c <= 0.0031308, c * 12.92, 1.055 * c ** (1 / 2.4) - 0.055)
        rgba = np.dstack([np.round(s * 255).astype(np.uint8), np.full(s.shape[:2], 255, np.uint8)])
        out += rgba.tobytes()
    z = zlib.compress(out, 9)
    return struct.pack("<32sI", name.encode()[:31], len(z)) + z


def main():
    src = Path(sys.argv[1] if len(sys.argv) > 1 else os.environ.get("N3D_TEXTURE_SRC", HERE / "assets/textures"))
    out = Path(sys.argv[2]) if len(sys.argv) > 2 else HERE / "build" / "nimby3d_textures.bin"
    blob = b"N3DT" + struct.pack("<III", 1, len(MATERIALS), SIZE)
    for name, aid, tile in MATERIALS:
        blob += material(src, name, aid, tile)
        print("material", name, aid, flush=True)
    blob += struct.pack("<II", len(ROOMS), FACE)
    for r in ROOMS:
        blob += room(src, r)
        print("room", r, flush=True)
    out.parent.mkdir(exist_ok=True)
    out.write_bytes(blob)
    print(out, len(blob) / 1e6, "MB")


if __name__ == "__main__":
    main()
