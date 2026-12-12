"""The pictures of an imported model's materials, made into the texture files the add-on reads.

A .glb carries its textures as PNG or JPEG files inside it. The add-on reads one kind of file only (src/
model_textures.h): a PNG of 8 bits a channel, RGB or RGBA, not interlaced, 2048 pixels a side at most. This module
turns the one into the other:

    tex = texture(data, max_side=1024)   # data: the bytes of a PNG or JPEG as the .glb holds them
    tex.png, tex.name, tex.sha256        # the file to write, its name (by its content), the hash for the manifest
    tex.width, tex.height, tex.alpha     # what it is
    tex.light                            # the picture as one colour: its light (red, green, blue, 0..1) and how opaque it is
    tex.mean                             # ... the same as the screen shows it (0..255 each)

How the pixels are read, and why so:

  * PNG, 8 bits a channel, RGB or RGBA, not interlaced (what nearly every model has): by Windows' own decoder (GDI+),
    which takes a twentieth of a second where Python takes many seconds. It is given the file's picture alone - the
    chunks that say how a picture is "meant" (gamma, colour profile) are left out first, as glTF says they are to be
    ignored - and its first rows are compared with what this module's own decoder makes of them: if they differ in
    one bit, or Windows will not read the file, the whole picture is read by the decoder here instead.
  * every other PNG (palette, grey, 16 bits, interlaced, with a transparent colour): by the decoder here, to the
    letter of the PNG specification. Slow for a large picture, and exact.
  * JPEG: by GDI+. Python has no JPEG decoder and none is shipped. JPEG decoders differ in the last bit, so the pixels
    of a JPEG are those of this machine's Windows: nothing that must be the same everywhere may depend on them.
  * anything else (WebP, KTX2/Basis, AVIF, ...): refused with ImageProblem, which says what it was.

A picture larger than `max_side` is made smaller by GDI+ (high-quality bicubic, which filters before it shrinks; the
transparent parts weighed by how opaque they are); one that fits is never touched: its pixels are written as they
were read. The PNG is written here with zlib alone, the same bytes whichever Python runs it.

Windows only (as the manager is), standard library only.
"""
from __future__ import annotations

import ctypes
import hashlib
import struct
import threading
import zlib
from array import array
from collections import Counter
from itertools import accumulate

DEFAULT_SIDE = 1024          # what a texture is made to fit unless the player says otherwise
MAX_SIDE = 2048              # what the add-on reads at most (src/model_textures.h, kTextureSide)
MAX_FILE_BYTES = 24 << 20    # ... and the largest file it opens (kTextureFileBytes): none written here comes near
SOURCE_SIDE = 16384          # a picture in a .glb past these is not read
SOURCE_PIXELS = 8192 * 8192
SOURCE_BYTES = 256 << 20

_PNG = b"\x89PNG\r\n\x1a\n"


class ImageProblem(ValueError):
    """A picture that cannot be used. `code`: unsupported (a kind of file that is not read), broken, too_large,
    windows (Windows' decoder could not be had); `en`, `zh`: the reason, a sentence in each language."""

    def __init__(self, code: str, en: str, zh: str):
        super().__init__(en)
        self.code, self.en, self.zh = code, en, zh


class Image:
    """A picture read: rows from the top, four bytes a pixel (red, green, blue as the screen shows them, opacity)."""
    __slots__ = ("width", "height", "rgba", "alpha", "kind")

    def __init__(self, width: int, height: int, rgba: bytes, kind: str):
        self.width, self.height, self.rgba, self.kind = width, height, bytes(rgba), kind
        self.alpha = min(self.rgba[3::4]) < 255   # whether any pixel is less than opaque


class Texture:
    """A texture file as the add-on reads it, made from a picture of a .glb."""
    __slots__ = ("png", "name", "sha256", "width", "height", "alpha", "mean", "light", "source_kind", "source_width", "source_height")

    def __init__(self, image: Image, source_kind: str, source_width: int, source_height: int):
        self.png = encode_png(image)
        self.sha256 = hashlib.sha256(self.png).hexdigest()
        self.name = file_name(self.sha256)
        self.width, self.height, self.alpha = image.width, image.height, image.alpha
        self.light = mean_light(image)
        self.mean = _to_screen4(self.light)
        self.source_kind, self.source_width, self.source_height = source_kind, source_width, source_height

    @property
    def scaled(self) -> bool:
        return (self.width, self.height) != (self.source_width, self.source_height)


def file_name(sha256: str) -> str:
    """The name of a texture file: by what it holds, so that the same picture is one file whichever models, levels
    or materials use it, and a picture that changed is another file (the add-on then reads it anew)."""
    return f"tex_{sha256[:24]}.png"


def kind_of(data: bytes) -> str:
    """What kind of picture file the bytes are, by how they begin: "png", "jpeg", or a name for what is not read
    ("webp", "ktx2", "gif", "bmp", "dds", "avif", "tiff", "" for none known)."""
    head = bytes(data[:16])
    if head.startswith(_PNG):
        return "png"
    if head.startswith(b"\xff\xd8\xff"):
        return "jpeg"
    if head[:4] == b"RIFF" and head[8:12] == b"WEBP":
        return "webp"
    if head.startswith(b"\xabKTX 20\xbb\r\n\x1a\n") or head.startswith(b"\xabKTX 11\xbb\r\n\x1a\n"):
        return "ktx2"
    if head.startswith((b"GIF87a", b"GIF89a")):
        return "gif"
    if head.startswith(b"BM"):
        return "bmp"
    if head.startswith(b"DDS "):
        return "dds"
    if head[4:12] in (b"ftypavif", b"ftypavis"):
        return "avif"
    if head.startswith((b"II*\x00", b"MM\x00*")):
        return "tiff"
    return ""


_KIND_NAMES = {"webp": "WebP", "ktx2": "KTX2 (Basis)", "gif": "GIF", "bmp": "BMP", "dds": "DDS", "avif": "AVIF", "tiff": "TIFF"}


def _unsupported(kind: str) -> ImageProblem:
    name = _KIND_NAMES.get(kind)
    if name:
        return ImageProblem("unsupported", f"it is a {name} picture; only PNG and JPEG are read", f"它是 {name} 图片；只能读取 PNG 和 JPEG")
    return ImageProblem("unsupported", "it is neither a PNG nor a JPEG picture", "它既不是 PNG 也不是 JPEG 图片")


def refusal(data: bytes) -> ImageProblem | None:
    """Why a picture file is not read, told by how it begins alone (nothing is decoded): None for a PNG or a JPEG."""
    kind = kind_of(data)
    return None if kind in ("png", "jpeg") else _unsupported(kind)


def _broken(en: str, zh: str) -> ImageProblem:
    return ImageProblem("broken", en, zh)


def _too_large(width: int, height: int) -> ImageProblem:
    return ImageProblem("too_large", f"it is {width} x {height} pixels, more than is read ({SOURCE_SIDE} a side, {SOURCE_PIXELS // 1000000} million in all)",
                        f"它有 {width} x {height} 像素，超过了可读取的上限（每边 {SOURCE_SIDE}，总共 {SOURCE_PIXELS // 1000000} 百万像素）")


def _size_ok(width: int, height: int) -> None:
    if width < 1 or height < 1:
        raise _broken("it is a picture of no size", "图片的尺寸为零")
    if width > SOURCE_SIDE or height > SOURCE_SIDE or width * height > SOURCE_PIXELS:
        raise _too_large(width, height)


# ------------------------------------------------------------------ PNG, read here

# (colour type -> samples a pixel, the bit depths it may have)
_PNG_TYPES = {0: (1, (1, 2, 4, 8, 16)), 2: (3, (8, 16)), 3: (1, (1, 2, 4, 8)), 4: (2, (8, 16)), 6: (4, (8, 16))}
_ADAM7 = ((0, 0, 8, 8), (4, 0, 8, 8), (0, 4, 4, 8), (2, 0, 4, 4), (0, 2, 2, 4), (1, 0, 2, 2), (0, 1, 1, 2))   # x0, y0, dx, dy


class _Png:
    """A PNG file taken apart: its header, its palette and transparency, its picture data still packed."""
    __slots__ = ("width", "height", "depth", "ctype", "interlace", "palette", "trns", "idat", "plain")

    def __init__(self, data: bytes):
        data = bytes(data)
        if not data.startswith(_PNG):
            raise _broken("it does not begin as a PNG file does", "它的开头不是 PNG 文件")
        at, n = 8, len(data)
        self.palette = self.trns = None
        self.idat: list[bytes] = []
        head = None
        ended = False
        while at < n and not ended:
            if n - at < 12:
                raise _broken("it is a PNG file that ends too early", "PNG 文件不完整（提前结束）")
            length, name = struct.unpack_from(">I4s", data, at)
            if length > n - at - 12:
                raise _broken("it is a PNG file that ends too early", "PNG 文件不完整（提前结束）")
            body = data[at + 8:at + 8 + length]
            crc = struct.unpack_from(">I", data, at + 8 + length)[0]
            at += 12 + length
            if name in (b"IHDR", b"PLTE", b"IDAT", b"tRNS", b"IEND") and zlib.crc32(name + body) != crc:
                raise _broken("it is a PNG file with damaged data (a checksum does not match)", "PNG 文件的数据已损坏（校验和不符）")
            if head is None and name != b"IHDR":
                raise _broken("it is a PNG file that does not begin with its header", "PNG 文件没有以文件头开始")
            if name == b"IHDR":
                if head is not None or length != 13:
                    raise _broken("it is a PNG file with a header that is not one", "PNG 文件的文件头有误")
                head = struct.unpack(">IIBBBBB", body)
            elif name == b"PLTE":
                if length % 3 or not 3 <= length <= 768:
                    raise _broken("it is a PNG file with a palette that is not one", "PNG 文件的调色板有误")
                self.palette = body
            elif name == b"tRNS":
                self.trns = body
            elif name == b"IDAT":
                self.idat.append(body)
            elif name == b"IEND":
                ended = True
            elif not name[0] & 0x20:
                # (a chunk the picture cannot be read without, of a kind that is not PNG's own)
                raise _broken("it is a PNG file of a kind that is not read", "这种 PNG 文件无法读取")
        if not ended:
            raise _broken("it is a PNG file that ends too early", "PNG 文件不完整（提前结束）")
        if head is None or not self.idat:
            raise _broken("it is a PNG file without a picture in it", "PNG 文件里没有图片数据")
        self.width, self.height, self.depth, self.ctype, compression, flt, self.interlace = head
        _size_ok(self.width, self.height)
        if self.ctype not in _PNG_TYPES or self.depth not in _PNG_TYPES[self.ctype][1] or compression or flt or self.interlace > 1:
            raise _broken("it is a PNG file with a header that says nothing a PNG may be", "PNG 文件头描述的格式不存在")
        if self.ctype == 3 and self.palette is None:
            raise _broken("it is a PNG file that needs a palette and has none", "PNG 文件需要调色板却没有")
        # what Windows' decoder reads to the bit: the plain kinds (see the top of this file)
        self.plain = self.depth == 8 and self.ctype in (2, 6) and not self.interlace and self.trns is None

    @property
    def bits(self) -> int:   # a pixel's
        return _PNG_TYPES[self.ctype][0] * self.depth

    def picture_only(self) -> bytes:
        """The file with nothing in it but the picture: its header, its data, its end."""
        def chunk(name: bytes, body: bytes) -> bytes:
            return struct.pack(">I", len(body)) + name + body + struct.pack(">I", zlib.crc32(name + body))
        head = struct.pack(">IIBBBBB", self.width, self.height, self.depth, self.ctype, 0, 0, self.interlace)
        return _PNG + chunk(b"IHDR", head) + b"".join(chunk(b"IDAT", part) for part in self.idat) + chunk(b"IEND", b"")

    def rows(self, count: int | None = None) -> bytes:
        """The picture's first `count` rows (all of them if None) as RGBA, 8 bits a channel. (Of an interlaced
        picture only all of them can be asked for.)"""
        passes = []   # (x0, y0, dx, dy, width, height) of each sub-picture
        if self.interlace:
            for x0, y0, dx, dy in _ADAM7:
                pw, ph = (self.width - x0 + dx - 1) // dx, (self.height - y0 + dy - 1) // dy
                if pw > 0 and ph > 0:
                    passes.append((x0, y0, dx, dy, pw, ph))
            count = None
        else:
            passes.append((0, 0, 1, 1, self.width, self.height if count is None else min(count, self.height)))
        need = sum(ph * (1 + (pw * self.bits + 7) // 8) for _, _, _, _, pw, ph in passes)
        unpack = zlib.decompressobj()
        try:
            raw = unpack.decompress(b"".join(self.idat), need)
        except zlib.error:
            raise _broken("it is a PNG file whose picture cannot be unpacked", "PNG 文件的图片数据无法解压") from None
        if len(raw) != need:
            raise _broken("it is a PNG file with less of a picture than its size says", "PNG 文件的图片数据比它声明的尺寸少")
        bpp = max(1, self.bits // 8)
        at = 0
        if not self.interlace:
            w, h = passes[0][4], passes[0][5]
            return b"".join(self._rgba(row, w) for row in _unfiltered(raw, at, h, (w * self.bits + 7) // 8, bpp))
        out = bytearray(self.width * self.height * 4)
        for x0, y0, dx, dy, pw, ph in passes:
            stride = (pw * self.bits + 7) // 8
            for k, row in enumerate(_unfiltered(raw, at, ph, stride, bpp)):
                line = self._rgba(row, pw)
                base = ((y0 + k * dy) * self.width + x0) * 4
                for c in range(4):
                    out[base + c:base + c + (pw - 1) * dx * 4 + 1:dx * 4] = line[c::4]
            at += ph * (1 + stride)
        return bytes(out)

    def _rgba(self, row: bytes, w: int) -> bytes:
        """One unfiltered row of `w` pixels as RGBA, 8 bits a channel."""
        depth, ctype = self.depth, self.ctype
        out = bytearray(b"\xff") * (w * 4)
        if depth == 16:
            # sixteen bits to eight, rounded (not cut off): 0xFFFF is 255, 0x8000 is 128
            n = _PNG_TYPES[ctype][0]
            wide = array("H", row[:w * n * 2])
            wide.byteswap()   # (PNG's are big-endian; this is a little-endian machine, as every Windows is)
            small = bytes((v * 255 + 32767) // 65535 for v in wide)
            key = None
            if self.trns is not None and ctype in (0, 2) and len(self.trns) >= n * 2:
                key = struct.unpack(f">{n}H", self.trns[:n * 2])
            if ctype == 0:
                out[0::4] = out[1::4] = out[2::4] = small
                if key is not None:
                    out[3::4] = bytes(0 if v == key[0] else 255 for v in wide)
            elif ctype == 2:
                out[0::4], out[1::4], out[2::4] = small[0::3], small[1::3], small[2::3]
                if key is not None:
                    out[3::4] = bytes(0 if (wide[i], wide[i + 1], wide[i + 2]) == key else 255 for i in range(0, w * 3, 3))
            elif ctype == 4:
                out[0::4] = out[1::4] = out[2::4] = small[0::2]
                out[3::4] = small[1::2]
            else:
                out[:] = small
            return bytes(out)
        if ctype == 6:
            return bytes(row[:w * 4])
        if ctype == 2:
            out[0::4], out[1::4], out[2::4] = row[0:w * 3:3], row[1:w * 3:3], row[2:w * 3:3]
            if self.trns is not None and len(self.trns) >= 6:
                key = bytes((self.trns[1], self.trns[3], self.trns[5]))
                at = row.find(key)
                while 0 <= at < w * 3:
                    if at % 3 == 0:
                        out[at // 3 * 4 + 3] = 0
                    at = row.find(key, at + 1)
            return bytes(out)
        if ctype == 4:
            out[0::4] = out[1::4] = out[2::4] = row[0:w * 2:2]
            out[3::4] = row[1:w * 2:2]
            return bytes(out)
        # one sample a pixel, of 1, 2, 4 or 8 bits: a grey, or a place in the palette
        if depth < 8:
            per = 8 // depth
            wide = bytearray(len(row) * per)
            for k in range(per):
                wide[k::per] = row.translate(_BITS[depth][k])
            row = bytes(wide)
        row = row[:w]
        if ctype == 0:
            grey = row.translate(_GREY[depth])
            out[0::4] = out[1::4] = out[2::4] = grey
            if self.trns is not None and len(self.trns) >= 2:
                key = struct.unpack(">H", self.trns[:2])[0]
                if key < 256:
                    out[3::4] = row.translate(bytes(0 if v == key else 255 for v in range(256)))
            return bytes(out)
        pal = self.palette + b"\x00" * (768 - len(self.palette))   # (a place past the palette's end is black)
        out[0::4], out[1::4], out[2::4] = row.translate(pal[0::3]), row.translate(pal[1::3]), row.translate(pal[2::3])
        if self.trns:
            out[3::4] = row.translate((self.trns[:256] + b"\xff" * 256)[:256])
        return bytes(out)


# a byte of 1, 2 or 4 bits a sample -> the sample at each place in it, first the leftmost
_BITS = {d: [bytes((v >> (8 - d * (k + 1))) & ((1 << d) - 1) for v in range(256)) for k in range(8 // d)] for d in (1, 2, 4)}
# a grey of that many bits -> of eight (the whitest is white)
_GREY = {d: bytes(min(255, v * 255 // ((1 << d) - 1)) if v < (1 << d) else 255 for v in range(256)) for d in (1, 2, 4, 8)}


def _unfiltered(raw: bytes, at: int, rows: int, stride: int, bpp: int):
    """The rows of a (sub-)picture with their filters undone: `rows` of `stride` bytes, each with its filter's
    number in front, from raw[at]. The filters that need nothing but the row above or a running sum are done a
    row at a time; the two that need each byte before the next (average, Paeth) byte by byte."""
    high = int.from_bytes(b"\x80" * stride, "little")
    low = int.from_bytes(b"\x7f" * stride, "little")
    prev = bytes(stride)
    for _ in range(rows):
        kind = raw[at]
        line = raw[at + 1:at + 1 + stride]
        at += 1 + stride
        if kind == 0:
            row = line
        elif kind == 1:
            row = _running(line, bpp)
        elif kind == 2:
            # every byte its own sum with the one above it, all at once: the top bits are added apart, so that no
            # sum carries into the byte beside it
            a, b = int.from_bytes(line, "little"), int.from_bytes(prev, "little")
            row = (((a & low) + (b & low)) ^ ((a ^ b) & high)).to_bytes(stride, "little")
        elif kind == 3:
            out = bytearray(line)
            for i in range(min(bpp, stride)):
                out[i] = (line[i] + (prev[i] >> 1)) & 255
            for i in range(bpp, stride):
                out[i] = (line[i] + ((out[i - bpp] + prev[i]) >> 1)) & 255
            row = bytes(out)
        elif kind == 4:
            out = bytearray(line)
            for i in range(min(bpp, stride)):
                out[i] = (line[i] + prev[i]) & 255
            for i in range(bpp, stride):
                a, b, c = out[i - bpp], prev[i], prev[i - bpp]
                pa, pb = b - c, a - c
                pc = pa + pb
                if pa < 0:
                    pa = -pa
                if pb < 0:
                    pb = -pb
                if pc < 0:
                    pc = -pc
                if pa <= pb and pa <= pc:
                    out[i] = (line[i] + a) & 255
                elif pb <= pc:
                    out[i] = (line[i] + b) & 255
                else:
                    out[i] = (line[i] + c) & 255
            row = bytes(out)
        else:
            raise _broken("it is a PNG file with a row filtered in no known way", "PNG 文件里有一行使用了未知的滤波方式")
        prev = row
        yield row


def _running(line: bytes, bpp: int) -> bytes:
    """A row whose every byte is the sum of those before it in its channel (PNG's filter 1, undone)."""
    out = bytearray(len(line))
    for c in range(bpp):
        # (the sums as whole numbers of four bytes each, of which the lowest byte is the sum as a byte)
        sums = array("I", accumulate(line[c::bpp]))
        out[c::bpp] = sums.tobytes()[0::sums.itemsize]
    return bytes(out)


# ------------------------------------------------------------------ Windows' decoder (GDI+)

class _StartupInput(ctypes.Structure):
    _fields_ = [("version", ctypes.c_uint32), ("debug_callback", ctypes.c_void_p), ("no_thread", ctypes.c_int), ("no_external_codecs", ctypes.c_int)]


class _Rect(ctypes.Structure):
    _fields_ = [("x", ctypes.c_int), ("y", ctypes.c_int), ("width", ctypes.c_int), ("height", ctypes.c_int)]


class _BitmapData(ctypes.Structure):
    _fields_ = [("width", ctypes.c_uint), ("height", ctypes.c_uint), ("stride", ctypes.c_int), ("format", ctypes.c_int),
                ("scan0", ctypes.c_void_p), ("reserved", ctypes.c_size_t)]


_ARGB = 0x26200A   # PixelFormat32bppARGB: blue, green, red, opacity in memory; the colours not multiplied by the opacity
_gdip_lock = threading.Lock()
_gdip = None       # (gdiplus, shlwapi) once started


def _windows():
    """GDI+, started once for the process (and left running: it ends with it)."""
    global _gdip
    with _gdip_lock:
        if _gdip is not None:
            return _gdip
        try:
            # (from Windows' own folder, wherever the program was started)
            gdi = ctypes.WinDLL("gdiplus.dll", winmode=0x800)
            shl = ctypes.WinDLL("shlwapi.dll", winmode=0x800)
        except (OSError, AttributeError) as e:
            raise ImageProblem("windows", f"Windows' picture decoder could not be loaded ({e})", f"无法加载 Windows 的图片解码器（{e}）") from None
        p, i, u = ctypes.c_void_p, ctypes.c_int, ctypes.c_uint
        pp = ctypes.POINTER(ctypes.c_void_p)
        for name, args in (("GdiplusStartup", (ctypes.POINTER(ctypes.c_size_t), ctypes.POINTER(_StartupInput), p)),
                           ("GdipCreateBitmapFromStream", (p, pp)),
                           ("GdipCreateBitmapFromScan0", (i, i, i, i, p, pp)),
                           ("GdipGetImageWidth", (p, ctypes.POINTER(u))),
                           ("GdipGetImageHeight", (p, ctypes.POINTER(u))),
                           ("GdipBitmapLockBits", (p, ctypes.POINTER(_Rect), u, i, ctypes.POINTER(_BitmapData))),
                           ("GdipBitmapUnlockBits", (p, ctypes.POINTER(_BitmapData))),
                           ("GdipGetImageGraphicsContext", (p, pp)),
                           ("GdipSetInterpolationMode", (p, i)),
                           ("GdipSetPixelOffsetMode", (p, i)),
                           ("GdipSetCompositingMode", (p, i)),
                           ("GdipCreateImageAttributes", (pp,)),
                           ("GdipSetImageAttributesWrapMode", (p, i, u, i)),
                           ("GdipDisposeImageAttributes", (p,)),
                           ("GdipDrawImageRectRectI", (p, p, i, i, i, i, i, i, i, i, i, p, p, p)),
                           ("GdipDeleteGraphics", (p,)),
                           ("GdipDisposeImage", (p,))):
            f = getattr(gdi, name)
            f.argtypes, f.restype = args, ctypes.c_int
        shl.SHCreateMemStream.argtypes, shl.SHCreateMemStream.restype = (ctypes.c_char_p, u), p
        token = ctypes.c_size_t()
        # (no codecs but Windows' own: what another program installed is not asked to read a model's pictures)
        status = gdi.GdiplusStartup(ctypes.byref(token), ctypes.byref(_StartupInput(1, None, 0, 1)), None)
        if status != 0:
            raise ImageProblem("windows", f"Windows' picture decoder could not be started (GDI+ status {status})", f"无法启动 Windows 的图片解码器（GDI+ 状态 {status}）")
        _gdip = (gdi, shl)
        return _gdip


def _release(unknown: int) -> None:
    """IUnknown::Release of a COM object."""
    table = ctypes.cast(ctypes.cast(unknown, ctypes.POINTER(ctypes.c_void_p))[0], ctypes.POINTER(ctypes.c_void_p))
    ctypes.WINFUNCTYPE(ctypes.c_ulong, ctypes.c_void_p)(table[2])(unknown)


class _Bitmap:
    """A GDI+ bitmap, let go when done with (`with`)."""

    def __init__(self, handle: int, width: int, height: int, keep=None):
        self.handle, self.width, self.height, self._keep = handle, width, height, keep

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        if self.handle:
            _windows()[0].GdipDisposeImage(self.handle)
            self.handle = None
        self._keep = None

    @classmethod
    def of_file(cls, data: bytes) -> "_Bitmap":
        """A PNG or JPEG file's picture. (GDI+ reads from a stream: Windows makes one of a copy of the bytes.)"""
        gdi, shl = _windows()
        stream = shl.SHCreateMemStream(data, len(data))
        if not stream:
            raise ImageProblem("windows", "Windows gave no memory to read the picture from", "Windows 没有提供读取图片所需的内存")
        try:
            handle = ctypes.c_void_p()
            # (the plain call, not the ...ICM one: a colour profile in the file is not applied, as glTF asks)
            status = gdi.GdipCreateBitmapFromStream(stream, ctypes.byref(handle))
        finally:
            _release(stream)   # (GDI+ holds the stream for as long as the bitmap lives)
        if status != 0 or not handle.value:
            raise _broken("Windows cannot read it as a picture", "Windows 无法把它当作图片读取")
        w, h = ctypes.c_uint(), ctypes.c_uint()
        gdi.GdipGetImageWidth(handle, ctypes.byref(w))
        gdi.GdipGetImageHeight(handle, ctypes.byref(h))
        return cls(handle.value, w.value, h.value)

    @classmethod
    def of_rgba(cls, width: int, height: int, rgba: bytes) -> "_Bitmap":
        gdi, _ = _windows()
        bgra = ctypes.create_string_buffer(_swapped(rgba), width * height * 4)
        handle = ctypes.c_void_p()
        status = gdi.GdipCreateBitmapFromScan0(width, height, width * 4, _ARGB, bgra, ctypes.byref(handle))
        if status != 0 or not handle.value:
            raise ImageProblem("windows", f"Windows could not take the picture to make it smaller (GDI+ status {status})", f"Windows 无法接收图片以便缩小（GDI+ 状态 {status}）")
        return cls(handle.value, width, height, keep=bgra)   # (the bitmap is that memory: it lives as long)

    def rows(self, count: int | None = None) -> bytes:
        """Its first `count` rows (all if None) as RGBA."""
        gdi, _ = _windows()
        h = self.height if count is None else min(count, self.height)
        data = _BitmapData()
        status = gdi.GdipBitmapLockBits(self.handle, ctypes.byref(_Rect(0, 0, self.width, h)), 1, _ARGB, ctypes.byref(data))
        if status != 0:
            raise _broken("Windows cannot read the picture's pixels", "Windows 无法读取图片的像素")
        try:
            line = self.width * 4
            if data.stride == line:
                bgra = ctypes.string_at(data.scan0, line * h)
            else:
                bgra = b"".join(ctypes.string_at(data.scan0 + y * data.stride, line) for y in range(h))
        finally:
            gdi.GdipBitmapUnlockBits(self.handle, ctypes.byref(data))
        return _swapped(bgra)

    def smaller(self, width: int, height: int) -> "_Bitmap":
        """The picture at another size: high-quality bicubic, which filters before it shrinks. Past its edges the
        picture is taken as mirrored (else the rim would be mixed with nothing, and come out dark and see-through)."""
        gdi, _ = _windows()
        handle, graphics, attributes = ctypes.c_void_p(), ctypes.c_void_p(), ctypes.c_void_p()
        status = gdi.GdipCreateBitmapFromScan0(width, height, 0, _ARGB, None, ctypes.byref(handle))
        if status != 0 or not handle.value:
            raise ImageProblem("windows", f"Windows could not make room for the smaller picture (GDI+ status {status})", f"Windows 无法为缩小后的图片分配空间（GDI+ 状态 {status}）")
        out = _Bitmap(handle.value, width, height)
        try:
            status = gdi.GdipGetImageGraphicsContext(out.handle, ctypes.byref(graphics))
            if status == 0:
                gdi.GdipSetInterpolationMode(graphics, 7)    # high-quality bicubic
                gdi.GdipSetPixelOffsetMode(graphics, 4)      # a pixel is a square about its middle: nothing shifts by half a pixel
                gdi.GdipSetCompositingMode(graphics, 1)      # the picture replaces what is there (nothing is: it is not mixed with it)
                gdi.GdipCreateImageAttributes(ctypes.byref(attributes))
                if attributes.value:
                    gdi.GdipSetImageAttributesWrapMode(attributes, 3, 0, 0)   # mirrored both ways
                status = gdi.GdipDrawImageRectRectI(graphics, self.handle, 0, 0, width, height, 0, 0, self.width, self.height, 2, attributes, None, None)
        finally:
            if attributes.value:
                gdi.GdipDisposeImageAttributes(attributes)
            if graphics.value:
                gdi.GdipDeleteGraphics(graphics)
        if status != 0:
            out.__exit__()
            raise _broken("Windows cannot draw the picture smaller", "Windows 无法把图片缩小")
        return out


def _swapped(pixels: bytes) -> bytes:
    """RGBA to BGRA and back: the first and the third byte of every four change places."""
    out = bytearray(pixels)
    out[0::4], out[2::4] = pixels[2::4], pixels[0::4]
    return bytes(out)


def _jpeg_size(data: bytes) -> tuple[int, int]:
    """A JPEG file's width and height, from its header (so that one too large is not handed to the decoder)."""
    at, n = 2, len(data)
    while at + 4 <= n:
        if data[at] != 0xFF:
            break
        marker = data[at + 1]
        if marker == 0xFF:           # (padding)
            at += 1
            continue
        if marker in (0x01,) or 0xD0 <= marker <= 0xD8:   # (markers that stand alone)
            at += 2
            continue
        length = struct.unpack_from(">H", data, at + 2)[0]
        if 0xC0 <= marker <= 0xCF and marker not in (0xC4, 0xC8, 0xCC):
            if length < 7 or at + 9 > n:
                break
            height, width = struct.unpack_from(">HH", data, at + 5)
            return width, height
        if marker in (0xD9, 0xDA) or length < 2:   # (the picture's data begins, or the file ends, before its size was said)
            break
        at += 2 + length
    raise _broken("it is a JPEG file that does not say its size", "JPEG 文件里没有尺寸信息")


# ------------------------------------------------------------------ a picture read, and made to fit

def fitted(width: int, height: int, max_side: int) -> tuple[int, int]:
    """The size a picture is made to: its own if neither side is past `max_side`, else as large as fits, its
    proportions kept (a side is never less than one pixel)."""
    side = max(width, height)
    if side <= max_side:
        return width, height
    return max(1, (width * max_side + side // 2) // side), max(1, (height * max_side + side // 2) // side)


def read(data: bytes, max_side: int = DEFAULT_SIDE) -> Image:
    """A PNG's or JPEG's picture, no larger than `max_side` a side (see the top of this file for how). Raises
    ImageProblem for what cannot be read."""
    image, _, _ = _read(data, max_side)
    return image


def _read(data: bytes, max_side: int) -> tuple[Image, int, int]:
    data = bytes(data)
    max_side = max(1, min(int(max_side), MAX_SIDE))
    if len(data) > SOURCE_BYTES:
        raise ImageProblem("too_large", f"its file is larger than is read ({SOURCE_BYTES >> 20} MB)", f"它的文件超过了可读取的上限（{SOURCE_BYTES >> 20} MB）")
    kind = kind_of(data)
    if kind == "png":
        png = _Png(data)
        width, height = png.width, png.height
        size = fitted(width, height, max_side)
        if png.plain:
            # Windows' decoder, checked against the one here by the picture's first rows
            try:
                with _Bitmap.of_file(png.picture_only()) as bitmap:
                    probe = min(height, 2)
                    if (bitmap.width, bitmap.height) == (width, height) and bitmap.rows(probe) == png.rows(probe):
                        if size == (width, height):
                            return Image(width, height, bitmap.rows(), kind), width, height
                        with bitmap.smaller(*size) as small:
                            return Image(size[0], size[1], small.rows(), kind), width, height
            except ImageProblem as e:
                if e.code != "broken" and e.code != "windows":
                    raise
        rgba = png.rows()
        if size != (width, height):
            with _Bitmap.of_rgba(width, height, rgba) as bitmap, bitmap.smaller(*size) as small:
                rgba = small.rows()
        return Image(size[0], size[1], rgba, kind), width, height
    if kind == "jpeg":
        _size_ok(*_jpeg_size(data))
        with _Bitmap.of_file(data) as bitmap:
            width, height = bitmap.width, bitmap.height
            _size_ok(width, height)
            size = fitted(width, height, max_side)
            if size == (width, height):
                rgba = bitmap.rows()
            else:
                with bitmap.smaller(*size) as small:
                    rgba = small.rows()
        # (a JPEG has no transparency: whatever the decoder left in the fourth byte, it is opaque)
        opaque = bytearray(rgba)
        opaque[3::4] = b"\xff" * (len(rgba) // 4)
        return Image(size[0], size[1], bytes(opaque), kind), width, height
    raise _unsupported(kind)


def texture(data: bytes, max_side: int = DEFAULT_SIDE) -> Texture:
    """The texture file made of a picture of a .glb (a PNG or JPEG file's bytes): see the top of this file."""
    image, width, height = _read(data, max_side)
    return Texture(image, image.kind, width, height)


# ------------------------------------------------------------------ PNG, written here

def encode_png(image: Image, level: int = 6) -> bytes:
    """The picture as the PNG the add-on reads: 8 bits a channel, RGB if every pixel is opaque and RGBA if not, not
    interlaced. Each row is written as it is, as its difference from the pixel before or from the row above,
    whichever leaves the smallest numbers (the three of PNG's five filters that can be worked out a row at a time),
    and the whole is packed by zlib. The same picture gives the same bytes, whichever Python runs this.
    `level`: how hard zlib tries. 6 is what a texture file is written with (a file of 2048 pixels a side in a few
    seconds; at 9 it takes three times as long for a twentieth less); 1 is for a picture that is only looked at."""
    w, h = image.width, image.height
    if image.alpha:
        bpp, pixels = 4, image.rgba
    else:
        bpp = 3
        rgb = bytearray(w * h * 3)
        rgb[0::3], rgb[1::3], rgb[2::3] = image.rgba[0::4], image.rgba[1::4], image.rgba[2::4]
        pixels = bytes(rgb)
    stride = w * bpp
    high = int.from_bytes(b"\x80" * stride, "little")
    low = int.from_bytes(b"\x7f" * stride, "little")
    whole = (1 << (8 * stride)) - 1
    out = bytearray()
    above = 0
    for y in range(h):
        row = pixels[y * stride:(y + 1) * stride]
        a = int.from_bytes(row, "little")
        # every byte less the byte one pixel before it, and less the byte above it (each difference a byte of its
        # own: the top bits are taken apart, so that nothing is borrowed from the byte beside)
        before = (a << (8 * bpp)) & whole
        sub = (((a | high) - (before & low)) ^ ((a ^ before ^ high) & high)).to_bytes(stride, "little")
        up = (((a | high) - (above & low)) ^ ((a ^ above ^ high) & high)).to_bytes(stride, "little")
        best, kind = row, 0
        cost = sum(row.translate(_SMALL))
        for k, cand in ((1, sub), (2, up)):
            c = sum(cand.translate(_SMALL))
            if c < cost:
                best, kind, cost = cand, k, c
        out.append(kind)
        out += best
        above = a

    def chunk(name: bytes, body: bytes) -> bytes:
        return struct.pack(">I", len(body)) + name + body + struct.pack(">I", zlib.crc32(name + body))
    head = struct.pack(">IIBBBBB", w, h, 8, 6 if image.alpha else 2, 0, 0, 0)
    return _PNG + chunk(b"IHDR", head) + chunk(b"IDAT", zlib.compress(bytes(out), level)) + chunk(b"IEND", b"")


# how far a byte is from nothing, taken as a difference that may be below zero (255 is one below)
_SMALL = bytes(min(v, 256 - v) for v in range(256))


# ------------------------------------------------------------------ a picture as one colour

def _light_tables():
    light = [round((c / 12.92 if c <= 0.04045 else ((c + 0.055) / 1.055) ** 2.4) * 65535.0) for c in (v / 255.0 for v in range(256))]
    return light


_LIGHT = _light_tables()   # a colour as the screen shows it (0..255) -> its light, in 16 bits (as src/model_textures.h has it)


def to_screen(light: float) -> int:
    """A light of 0..1 as the colour the screen shows for it, 0..255 (the add-on's to_screen)."""
    c = min(1.0, max(0.0, light))
    return min(255, max(0, int((c * 12.92 if c <= 0.0031308 else 1.055 * c ** (1.0 / 2.4) - 0.055) * 255.0 + 0.5)))


def mean_light(image: Image) -> tuple[float, float, float, float]:
    """The picture as one colour: the light of all its pixels together (0..1, as a GOV2 file has its colours),
    each pixel counting for as much as it is opaque (what a see-through pixel has for a colour is whatever the
    painter left there), and how opaque they are on the whole (0..1). What a material painted with the picture looks
    like from far away, and what it is given where its texture cannot be used. Worked out in whole numbers: the same
    on every machine."""
    n = image.width * image.height
    alpha = image.rgba[3::4]
    weight = sum(alpha)
    out = []
    for c in range(3):
        channel = image.rgba[c::4]
        if not image.alpha or weight == 0:
            counts = Counter(channel)
            light, by = sum(_LIGHT[v] * k for v, k in sorted(counts.items())), n
        else:
            # (a colour and its opacity as one number of 16 bits, counted together)
            pairs = bytearray(n * 2)
            pairs[0::2], pairs[1::2] = channel, alpha
            counts = Counter(array("H", bytes(pairs)))
            light, by = sum(_LIGHT[v & 255] * (v >> 8) * k for v, k in sorted(counts.items())), weight
        out.append(((light + by // 2) // by) / 65535.0)
    out.append(((weight * 2 + n) // (2 * n)) / 255.0)
    return out[0], out[1], out[2], out[3]


def _to_screen4(light: tuple[float, float, float, float]) -> tuple[int, int, int, int]:
    return to_screen(light[0]), to_screen(light[1]), to_screen(light[2]), int(light[3] * 255.0 + 0.5)


def mean_colour(image: Image) -> tuple[int, int, int, int]:
    """mean_light as the screen shows it: red, green, blue and the opacity, each 0..255."""
    return _to_screen4(mean_light(image))
