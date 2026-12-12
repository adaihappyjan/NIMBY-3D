"""Tests of manager/trainmodel/images.py: the pictures of a .glb made into the texture files the add-on reads.

    python tests/test_textures.py          (plain Python 3.10+, standard library only; Windows, as the manager is)

What they cover: the PNG decoder of the module against PNG files written here in every colour type, bit depth,
filter and interlacing the format has; Windows' decoder giving the same pixels to the bit for the plain kinds, with
and without the chunks that say how a picture is "meant"; JPEG (made here by Windows itself: no decoder's bytes are
pinned); pictures made to fit a size; the PNG that is written (what the add-on reads, the same bytes under every
Python: hashes pinned); a picture as one colour; and files no .glb should hold - cut short, damaged, of sizes no
memory has, of kinds that are not read. Files are written under build\\fix_textures only (made afresh each run).
"""
from __future__ import annotations

import ctypes
import hashlib
import shutil
import struct
import sys
import time
import unittest
import zlib
from pathlib import Path

sys.dont_write_bytecode = True
PROJECT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(PROJECT / "manager"))

from trainmodel import images as I  # noqa: E402

FIX = PROJECT / "build" / "fix_textures"
SIGNATURE = b"\x89PNG\r\n\x1a\n"


def noise(n: int, seed: int) -> bytes:
    """Bytes that look like nothing, the same on every run and under every Python."""
    out, x = bytearray(n), seed
    for i in range(n):
        x = (x * 1103515245 + 12345) & 0x7FFFFFFF
        out[i] = (x >> 16) & 255
    return bytes(out)


def chunk(name: bytes, body: bytes, crc: int | None = None) -> bytes:
    return struct.pack(">I", len(body)) + name + body + struct.pack(">I", zlib.crc32(name + body) if crc is None else crc)


def paeth(a: int, b: int, c: int) -> int:
    p = a + b - c
    pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
    return a if pa <= pb and pa <= pc else (b if pb <= pc else c)


def filtered(rows: list[bytes], bpp: int, kinds) -> bytes:
    """Rows with PNG's filters applied, straight from the specification (kinds: the filter of each row, in turn)."""
    out = bytearray()
    prev = bytes(len(rows[0])) if rows else b""
    for y, row in enumerate(rows):
        kind = kinds[y % len(kinds)]
        out.append(kind)
        for i, v in enumerate(row):
            a = row[i - bpp] if i >= bpp else 0
            b = prev[i]
            c = prev[i - bpp] if i >= bpp else 0
            out.append((v - (0, a, b, (a + b) // 2, paeth(a, b, c))[kind]) & 255)
        prev = row
    return bytes(out)


CHANNELS = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}
ADAM7 = ((0, 0, 8, 8), (4, 0, 8, 8), (0, 4, 4, 8), (2, 0, 4, 4), (0, 2, 2, 4), (1, 0, 2, 2), (0, 1, 1, 2))


def packed(samples: list[int], depth: int) -> bytes:
    """One row's samples as PNG packs them: the first in the highest bits, sixteen bits high byte first."""
    if depth == 16:
        return b"".join(struct.pack(">H", v) for v in samples)
    if depth == 8:
        return bytes(samples)
    out = bytearray((len(samples) * depth + 7) // 8)
    for i, v in enumerate(samples):
        out[i * depth // 8] |= v << (8 - depth - (i * depth) % 8)
    return bytes(out)


def png_of(w: int, h: int, ctype: int, depth: int, samples: list[list[int]], *, interlace: bool = False, kinds=(0, 1, 2, 3, 4),
           extra: list[bytes] = (), palette: bytes | None = None, trns: bytes | None = None, split: int = 0, level: int = 6) -> bytes:
    """A PNG file of the pixels given (samples[y]: the row's samples, pixel after pixel), as the specification has it."""
    n = CHANNELS[ctype]
    bpp = max(1, n * depth // 8)
    raw = bytearray()
    if interlace:
        for x0, y0, dx, dy in ADAM7:
            rows = [packed([s for x in range(x0, w, dx) for s in samples[y][x * n:(x + 1) * n]], depth) for y in range(y0, h, dy)]
            if rows and rows[0]:
                raw += filtered(rows, bpp, kinds)
    else:
        raw += filtered([packed(samples[y], depth) for y in range(h)], bpp, kinds)
    data = zlib.compress(bytes(raw), level)
    parts = [data] if not split else [data[i:i + split] for i in range(0, len(data), split)]
    out = SIGNATURE + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, depth, ctype, 0, 0, 1 if interlace else 0))
    out += b"".join(extra)
    if palette is not None:
        out += chunk(b"PLTE", palette)
    if trns is not None:
        out += chunk(b"tRNS", trns)
    return out + b"".join(chunk(b"IDAT", p) for p in parts) + chunk(b"IEND", b"")


def rgba_png(w: int, h: int, rgba: bytes, alpha: bool = True, **more) -> bytes:
    n = 4 if alpha else 3
    rows = [[v for x in range(w) for v in rgba[(y * w + x) * 4:(y * w + x) * 4 + n]] for y in range(h)]
    return png_of(w, h, 6 if alpha else 2, 8, rows, **more)


def gradient(w: int, h: int, alpha: bool = False) -> bytes:
    out = bytearray(w * h * 4)
    for y in range(h):
        for x in range(w):
            a = 255 if not alpha else (0 if (x // 8 + y // 8) % 4 == 0 else (x * 5 + y * 3) & 255)
            out[(y * w + x) * 4:(y * w + x) * 4 + 4] = bytes(((x * 255) // max(1, w - 1), (y * 255) // max(1, h - 1), ((x + y) * 3) & 255, a))
    return bytes(out)


def parts_of(png: bytes) -> list[tuple[bytes, bytes]]:
    out, at = [], 8
    while at < len(png):
        length, name = struct.unpack_from(">I4s", png, at)
        out.append((name, png[at + 8:at + 8 + length]))
        at += 12 + length
    return out


class ReadHere(unittest.TestCase):
    """The module's own PNG decoder, against files written here to the specification."""

    def expect(self, ctype: int, depth: int, samples: list[list[int]], w: int, palette=None, trns=None) -> bytes:
        """What the pixels are as RGBA of 8 bits, worked out the long way."""
        n, top = CHANNELS[ctype], (1 << depth) - 1
        to8 = (lambda v: (v * 255 + top // 2) // top)
        out = bytearray()
        for row in samples:
            for x in range(w):
                s = row[x * n:(x + 1) * n]
                if ctype == 0:
                    key = struct.unpack(">H", trns[:2])[0] if trns else None
                    out += bytes((to8(s[0]),) * 3 + (0 if s[0] == key else 255,))
                elif ctype == 2:
                    key = struct.unpack(">3H", trns[:6]) if trns else None
                    out += bytes((to8(s[0]), to8(s[1]), to8(s[2]), 0 if tuple(s) == key else 255))
                elif ctype == 3:
                    p = palette[s[0] * 3:s[0] * 3 + 3] if s[0] * 3 + 3 <= len(palette) else b"\x00\x00\x00"
                    out += p + bytes((trns[s[0]] if trns and s[0] < len(trns) else 255,))
                elif ctype == 4:
                    out += bytes((to8(s[0]),) * 3 + (to8(s[1]),))
                else:
                    out += bytes(to8(v) for v in s)
        return bytes(out)

    def test_every_kind_of_png(self):
        """every colour type and bit depth, plain and interlaced, every filter, at sizes that leave Adam7's passes empty"""
        seen = 0
        for ctype, depths in ((0, (1, 2, 4, 8, 16)), (2, (8, 16)), (3, (1, 2, 4, 8)), (4, (8, 16)), (6, (8, 16))):
            for depth in depths:
                for (w, h) in ((1, 1), (2, 3), (5, 4), (9, 9), (33, 17)):
                    top = (1 << depth) - 1
                    stream = noise(w * h * CHANNELS[ctype] * 2, 1000 + ctype * 37 + depth * 5 + w)
                    k = iter(range(len(stream) // 2))
                    samples = [[(stream[2 * i] << 8 | stream[2 * i + 1]) & top for i in (next(k) for _ in range(w * CHANNELS[ctype]))] for _ in range(h)]
                    palette = noise(3 * min(256, 1 << depth), 77) if ctype == 3 else None
                    for trns in ((None, noise(min(256, 1 << depth) - 1, 5)) if ctype == 3 else (None,)):
                        for interlace in (False, True):
                            data = png_of(w, h, ctype, depth, samples, interlace=interlace, palette=palette, trns=trns, split=7)
                            png = I._Png(data)
                            self.assertEqual(png.rows(), self.expect(ctype, depth, samples, w, palette, trns), (ctype, depth, w, h, interlace))
                            image = I.read(data, 2048)
                            self.assertEqual((image.width, image.height, image.rgba), (w, h, png.rows()))
                            seen += 1
        self.assertEqual(seen, 190)

    def test_a_transparent_colour(self):
        """tRNS of a grey and of an RGB picture: that one colour is see-through, and only that one"""
        for ctype, depth in ((0, 1), (0, 4), (0, 8), (0, 16), (2, 8), (2, 16)):
            n, top, w, h = CHANNELS[ctype], (1 << depth) - 1, 12, 5
            key = [top // 3 + k for k in range(n)]
            samples = [[(key[i % n] if (x := i // n) % 3 == 0 else (key[i % n] + (1 if i % n == y % n else 0)) % (top + 1)) for i in range(w * n)] for y in range(h)]
            trns = b"".join(struct.pack(">H", v) for v in key)
            data = png_of(w, h, ctype, depth, samples, trns=trns)
            got = I._Png(data).rows()
            self.assertEqual(got, self.expect(ctype, depth, samples, w, None, trns), (ctype, depth))
            self.assertEqual(got[3::4].count(0), h * (w // 3), (ctype, depth))
            self.assertTrue(I.read(data).alpha)

    def test_filters_one_by_one(self):
        """each filter on every row, on pictures where it matters (the row above, the pixel before)"""
        w, h = 40, 23
        rgba = noise(w * h * 4, 99)
        for kind in range(5):
            for alpha in (True, False):
                data = rgba_png(w, h, rgba, alpha, kinds=(kind,))
                want = rgba if alpha else b"".join(rgba[i:i + 3] + b"\xff" for i in range(0, len(rgba), 4))
                self.assertEqual(I._Png(data).rows(), want, (kind, alpha))
                self.assertEqual(I._Png(data).rows(2), want[:w * 8], (kind, alpha))

    def test_what_is_wrong_with_a_png(self):
        w, h = 6, 4
        good = rgba_png(w, h, noise(w * h * 4, 3))
        head = struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0)
        body = zlib.compress(filtered([bytes(w * 4)] * h, 4, (0,)))
        cases = {
            "a checksum does not match": good[:45] + bytes((good[45] ^ 1,)) + good[46:],   # (a byte of the picture's data)
            "ends too early": good[:-5],
            "does not begin with its header": SIGNATURE + chunk(b"IDAT", body) + chunk(b"IEND", b""),
            "a header that is not one": SIGNATURE + chunk(b"IHDR", head + b"\x00") + chunk(b"IDAT", body) + chunk(b"IEND", b""),
            "without a picture": SIGNATURE + chunk(b"IHDR", head) + chunk(b"IEND", b""),
            "nothing a PNG may be": SIGNATURE + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 4, 6, 0, 0, 0)) + chunk(b"IDAT", body) + chunk(b"IEND", b""),
            "needs a palette": SIGNATURE + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 3, 0, 0, 0)) + chunk(b"IDAT", body) + chunk(b"IEND", b""),
            "of a kind that is not read": SIGNATURE + chunk(b"IHDR", head) + chunk(b"CgBI", b"1234") + chunk(b"IDAT", body) + chunk(b"IEND", b""),
            "cannot be unpacked": SIGNATURE + chunk(b"IHDR", head) + chunk(b"IDAT", b"\x00" * 20) + chunk(b"IEND", b""),
            "less of a picture": SIGNATURE + chunk(b"IHDR", head) + chunk(b"IDAT", zlib.compress(bytes(30))) + chunk(b"IEND", b""),
            "filtered in no known way": SIGNATURE + chunk(b"IHDR", head) + chunk(b"IDAT", zlib.compress((b"\x05" + bytes(w * 4)) * h)) + chunk(b"IEND", b""),
            "a picture of no size": SIGNATURE + chunk(b"IHDR", struct.pack(">IIBBBBB", 0, h, 8, 6, 0, 0, 0)) + chunk(b"IDAT", body) + chunk(b"IEND", b""),
        }
        for words, data in cases.items():
            with self.assertRaises(I.ImageProblem, msg=words) as caught:
                I.read(data)
            self.assertIn(words, caught.exception.en)
            self.assertEqual(caught.exception.code, "broken", words)
            self.assertTrue(caught.exception.zh and caught.exception.zh != caught.exception.en, words)


class Windows(unittest.TestCase):
    """Windows' own decoder: the same pixels to the bit for the plain kinds of PNG; JPEG."""

    def test_plain_png_is_read_to_the_bit(self):
        """RGB and RGBA of 8 bits: what Windows reads is what the decoder here reads - see-through pixels keep their colour"""
        for w, h in ((1, 1), (3, 2), (64, 64), (257, 131)):
            for alpha in (False, True):
                rgba = bytearray(noise(w * h * 4, w * 7 + h))
                if alpha:
                    rgba[3::16] = bytes(len(rgba[3::16]))          # every fourth pixel fully see-through, its colour whatever it is
                else:
                    rgba[3::4] = b"\xff" * (w * h)
                data = rgba_png(w, h, bytes(rgba), alpha)
                self.assertTrue(I._Png(data).plain)
                with I._Bitmap.of_file(I._Png(data).picture_only()) as bitmap:
                    self.assertEqual((bitmap.width, bitmap.height), (w, h))
                    self.assertEqual(bitmap.rows(), bytes(rgba), (w, h, alpha))
                image = I.read(data, 2048)
                self.assertEqual((image.rgba, image.alpha), (bytes(rgba), alpha))

    def test_what_a_picture_is_meant_as_is_ignored(self):
        """gamma, chromaticities, an sRGB intent, a colour profile, a physical size: the pixels are the file's own"""
        w, h = 48, 20
        rgba = gradient(w, h, alpha=True)
        profile = b"made up\x00\x00" + zlib.compress(noise(300, 4))
        extra = [chunk(b"gAMA", struct.pack(">I", 100000)), chunk(b"cHRM", struct.pack(">8I", 31270, 32900, 70000, 30000, 30000, 60000, 15000, 6000)),
                 chunk(b"sRGB", b"\x01"), chunk(b"iCCP", profile), chunk(b"pHYs", struct.pack(">IIB", 1000, 4000, 1)), chunk(b"tEXt", b"Software\x00nothing")]
        for k in range(len(extra) + 1):
            data = rgba_png(w, h, rgba, extra=extra[:k] if k < len(extra) else [extra[0]])
            self.assertEqual(I.read(data, 2048).rgba, rgba, k)
            self.assertEqual({name for name, _ in parts_of(I._Png(data).picture_only())}, {b"IHDR", b"IDAT", b"IEND"})

    def test_a_png_windows_reads_otherwise_is_read_here(self):
        """the check of the first rows: if Windows' pixels were other than the file's, the decoder here is used"""
        w, h = 16, 8
        rgba = noise(w * h * 4, 11)
        data = rgba_png(w, h, rgba)
        real = I._Bitmap.rows
        calls = []

        def off_by_one(self, count=None):
            calls.append(count)
            got = bytearray(real(self, count))
            got[0] ^= 1
            return bytes(got)
        I._Bitmap.rows = off_by_one
        try:
            image = I.read(data, 2048)
        finally:
            I._Bitmap.rows = real
        self.assertEqual(image.rgba, rgba)
        self.assertEqual(calls, [2])   # (asked for the two rows of the check, and for nothing after it)

    def jpeg(self, w: int, h: int, rgba: bytes, name: str) -> bytes:
        """A JPEG file of the pixels, written by Windows (there is no other encoder here)."""
        gdi, _ = I._windows()
        path = FIX / name
        clsid = (ctypes.c_ubyte * 16)(*struct.pack("<IHH8B", 0x557CF401, 0x1A04, 0x11D3, 0x9A, 0x73, 0x00, 0x00, 0xF8, 0x1E, 0xF3, 0x2E))
        gdi.GdipSaveImageToFile.argtypes = (ctypes.c_void_p, ctypes.c_wchar_p, ctypes.c_void_p, ctypes.c_void_p)
        gdi.GdipSaveImageToFile.restype = ctypes.c_int
        with I._Bitmap.of_rgba(w, h, rgba) as bitmap:
            self.assertEqual(gdi.GdipSaveImageToFile(bitmap.handle, str(path), clsid, None), 0)
        return path.read_bytes()

    def test_jpeg(self):
        """a JPEG is read by Windows: the right size, opaque, its pixels close to what was written (no decoder's bytes are pinned)"""
        w, h = 160, 96
        rgba = gradient(w, h)
        data = self.jpeg(w, h, rgba, "gradient.jpg")
        self.assertEqual(I.kind_of(data), "jpeg")
        self.assertEqual(I._jpeg_size(data), (w, h))
        image = I.read(data, 2048)
        self.assertEqual((image.width, image.height, image.alpha, image.kind), (w, h, False, "jpeg"))
        off = sum(abs(a - b) for a, b in zip(image.rgba, rgba)) / (w * h * 3)
        self.assertLess(off, 6.0)
        # the corners are where they were written (nothing is turned or mirrored)
        for x, y in ((2, 2), (w - 3, 2), (2, h - 3), (w - 3, h - 3)):
            got, want = image.rgba[(y * w + x) * 4:(y * w + x) * 4 + 3], rgba[(y * w + x) * 4:(y * w + x) * 4 + 3]
            self.assertLess(max(abs(a - b) for a, b in zip(got, want)), 40, (x, y))
        tex = I.texture(data, 64)
        self.assertEqual((tex.width, tex.height, tex.alpha, tex.source_kind, tex.source_width, tex.source_height, tex.scaled), (64, 38, False, "jpeg", w, h, True))
        back = I._Png(tex.png)
        self.assertEqual((back.width, back.height, back.depth, back.ctype, back.interlace), (64, 38, 8, 2, 0))
        # the same file read twice gives the same texture
        self.assertEqual(I.texture(data, 64).sha256, tex.sha256)

    def test_a_jpeg_that_is_none(self):
        data = self.jpeg(40, 30, gradient(40, 30), "small.jpg")
        for bad in (data[:20], b"\xff\xd8\xff\xe0" + noise(400, 1), data[:len(data) // 2], b"\xff\xd8\xff\xdb\x00\x02\xff\xda\x00\x02"):
            try:
                image = I.read(bad, 2048)
            except I.ImageProblem as e:
                self.assertIn(e.code, ("broken",))
                self.assertTrue(e.en and e.zh)
            else:
                # (Windows reads what there is of a JPEG that was cut short: a picture of the right size all the same)
                self.assertEqual((image.width, image.height, image.alpha), (40, 30, False))
        # one that says a size no memory has is turned down before Windows is asked
        huge = b"\xff\xd8\xff\xc0\x00\x11\x08" + struct.pack(">HH", 65535, 65535) + b"\x03" + bytes(9) + noise(100, 2)
        with self.assertRaises(I.ImageProblem) as caught:
            I.read(huge)
        self.assertEqual(caught.exception.code, "too_large")


class Fitted(unittest.TestCase):
    """A picture larger than asked for is made smaller; one that fits is not touched."""

    def test_sizes(self):
        for size, side, want in (((4096, 4096), 1024, (1024, 1024)), ((3000, 1000), 1024, (1024, 341)), ((1, 5000), 1024, (1, 1024)), ((1024, 1024), 1024, (1024, 1024)),
                                 ((1025, 7), 1024, (1024, 7)), ((2048, 1024), 2048, (2048, 1024)), ((300, 200), 100, (100, 67)), ((5, 5), 1, (1, 1)), ((16384, 2), 2048, (2048, 1))):
            self.assertEqual(I.fitted(*size, side), want)

    def test_fits_untouched_and_never_larger_than_the_addon_reads(self):
        w, h = 90, 60
        rgba = noise(w * h * 4, 21)
        data = rgba_png(w, h, rgba)
        self.assertEqual(I.read(data, 90).rgba, rgba)
        self.assertEqual(I.read(data, 100000).rgba, rgba)
        small = I.read(data, 45)
        self.assertEqual((small.width, small.height, len(small.rgba)), (45, 30, 45 * 30 * 4))
        # (a side asked for past what the add-on reads is what the add-on reads)
        wide = I.read(rgba_png(2100, 2, bytes((9, 8, 7, 255)) * 4200, False, kinds=(0,)), 100000)
        self.assertEqual((wide.width, wide.height), (I.MAX_SIDE, 2))

    def test_one_colour_stays_that_colour(self):
        """made smaller, an opaque picture of one colour is that colour in every pixel, rim and all"""
        for colour in ((255, 255, 255), (0, 0, 0), (200, 100, 50), (1, 2, 3), (128, 128, 128)):
            for (w, h), side in (((64, 64), 16), ((100, 37), 50), ((31, 200), 64)):
                data = rgba_png(w, h, bytes(colour + (255,)) * (w * h), False, kinds=(0,))
                image = I.read(data, side)
                self.assertEqual(set(image.rgba[i:i + 4] for i in range(0, len(image.rgba), 4)), {bytes(colour + (255,))}, (colour, w, h))
                self.assertFalse(image.alpha)

    def test_see_through_made_smaller(self):
        """a see-through picture of one colour: the opacity kept, the colour within a step of what it was"""
        w, h = 64, 64
        for colour in ((200, 100, 50, 128), (255, 255, 255, 40), (10, 240, 30, 250)):
            image = I.read(rgba_png(w, h, bytes(colour) * (w * h), kinds=(0,)), 16)
            for i in range(0, len(image.rgba), 4):
                self.assertTrue(all(abs(image.rgba[i + c] - colour[c]) <= (4 if colour[3] < 64 else 2) for c in range(3)) and image.rgba[i + 3] == colour[3], (colour, tuple(image.rgba[i:i + 4])))
        # the colour of what is opaque does not darken towards what is see-through (and black there)
        px = bytearray(w * h * 4)
        for y in range(h):
            for x in range(w):
                px[(y * w + x) * 4:(y * w + x) * 4 + 4] = bytes((250, 20, 20, 255)) if x < w // 2 else bytes(4)
        image = I.read(rgba_png(w, h, bytes(px), kinds=(0,)), 16)
        for y in range(16):
            for x in range(16):
                r, g, b, a = image.rgba[(y * 16 + x) * 4:(y * 16 + x) * 4 + 4]
                if a >= 32:
                    self.assertGreaterEqual(r, 235, (x, y, r, g, b, a))
            self.assertEqual(image.rgba[(y * 16 + 2) * 4 + 3], 255)
            self.assertEqual(image.rgba[(y * 16 + 13) * 4 + 3], 0)

    def test_nothing_shifts_or_turns(self):
        """a picture black on the left and white on the right, made smaller: the halves where they were, the same from both rims"""
        w, h = 128, 32
        px = b"".join((bytes((0, 0, 0, 255)) * (w // 2) + bytes((255, 255, 255, 255)) * (w // 2)) for _ in range(h))
        image = I.read(rgba_png(w, h, px, False, kinds=(0,)), 32)
        self.assertEqual((image.width, image.height), (32, 8))
        row = [image.rgba[x * 4] for x in range(32)]
        self.assertEqual(row[:14], [0] * 14)
        self.assertEqual(row[18:], [255] * 14)
        self.assertTrue(all(abs(row[x] + row[31 - x] - 255) <= 2 for x in range(32)), row)
        # top to bottom: red above, blue below
        px = bytes((255, 0, 0, 255)) * (w * h // 2) + bytes((0, 0, 255, 255)) * (w * h // 2)
        image = I.read(rgba_png(w, h, px, False, kinds=(0,)), 32)
        self.assertEqual((image.rgba[0:3], image.rgba[-4:-1]), (bytes((255, 0, 0)), bytes((0, 0, 255))))

    def test_a_png_read_here_is_made_smaller_too(self):
        """a kind Windows is not asked to read (16 bits, interlaced), larger than asked for"""
        w, h = 40, 40
        samples = [[60000, 30000, 10000] * w for _ in range(h)]
        image = I.read(png_of(w, h, 2, 16, samples, interlace=True), 10)
        self.assertEqual((image.width, image.height), (10, 10))
        self.assertEqual(set(image.rgba[i:i + 4] for i in range(0, len(image.rgba), 4)), {bytes(((60000 * 255 + 32767) // 65535, (30000 * 255 + 32767) // 65535, (10000 * 255 + 32767) // 65535, 255))})


class Written(unittest.TestCase):
    """The PNG that is written: what the add-on reads (src/model_textures.h), and the same bytes under every Python."""

    def test_what_the_addon_reads(self):
        for w, h in ((1, 1), (1, 9), (9, 1), (33, 17), (128, 128)):
            for alpha in (False, True):
                rgba = bytearray(noise(w * h * 4, w + h * 3))
                if not alpha:
                    rgba[3::4] = b"\xff" * (w * h)
                else:
                    rgba[3] = 0
                png = I.encode_png(I.Image(w, h, bytes(rgba), "raw"))
                parts = parts_of(png)
                self.assertEqual([name for name, _ in parts], [b"IHDR", b"IDAT", b"IEND"])
                self.assertEqual(struct.unpack(">IIBBBBB", parts[0][1]), (w, h, 8, 6 if alpha else 2, 0, 0, 0))
                raw = zlib.decompress(parts[1][1])
                stride = w * (4 if alpha else 3)
                self.assertEqual(len(raw), h * (1 + stride))
                self.assertLessEqual(set(raw[0::1 + stride]), {0, 1, 2})
                self.assertEqual(I._Png(png).rows(), bytes(rgba))
                self.assertLess(len(png), I.MAX_FILE_BYTES)

    def test_filters_are_chosen(self):
        """a row is written by what leaves it smallest: a ramp as its steps, rows alike as nothing"""
        w, h = 64, 16
        ramp = b"".join(bytes((x * 4 & 255, x * 3 & 255, x * 2 & 255, 255)) for x in range(w)) * h
        raw = zlib.decompress(parts_of(I.encode_png(I.Image(w, h, ramp, "raw")))[1][1])
        self.assertEqual(raw[0], 1)
        self.assertEqual(set(raw[(1 + w * 3)::(1 + w * 3)]), {2})
        flat = bytes((7, 7, 7, 255)) * (w * h)
        self.assertLess(len(I.encode_png(I.Image(w, h, flat, "raw"))), 120)

    def test_the_same_bytes_under_every_python(self):
        """pictures made here, written: their hashes as they were when this test was written (Python 3.10, zlib 1.2.13)"""
        w, h = 257, 131
        soft = gradient(w, h, alpha=True)
        opaque = gradient(w, h)
        got = {
            "noise": hashlib.sha256(I.encode_png(I.Image(w, h, noise(w * h * 4, 7), "raw"))).hexdigest(),
            "see-through": hashlib.sha256(I.encode_png(I.Image(w, h, soft, "raw"))).hexdigest(),
            "opaque": hashlib.sha256(I.encode_png(I.Image(w, h, opaque, "raw"))).hexdigest(),
            "one colour": hashlib.sha256(I.encode_png(I.Image(w, h, bytes((10, 200, 30, 255)) * (w * h), "raw"))).hexdigest(),
        }
        # a PNG of a .glb, as it fits: read (by Windows, checked here) and written - no step of it differs between machines
        tex = I.texture(rgba_png(w, h, soft), 1024)
        got["texture"] = tex.sha256
        got["texture, 16 bits interlaced"] = I.texture(png_of(9, 9, 6, 16, [[(x * 7919 + y * 104729 + c * 31) & 65535 for x in range(9) for c in range(4)] for y in range(9)], interlace=True)).sha256
        self.assertEqual(tex.sha256, got["see-through"])
        self.assertEqual(tex.name, f"tex_{tex.sha256[:24]}.png")
        self.assertEqual((tex.width, tex.height, tex.alpha, tex.scaled, tex.source_kind), (w, h, True, False, "png"))
        self.assertEqual(got, PINNED, "\n" + "\n".join(f'    "{k}": "{v}",' for k, v in got.items()))

    def test_a_name_by_what_it_holds(self):
        a = I.texture(rgba_png(8, 8, noise(256, 1)))
        b = I.texture(rgba_png(8, 8, noise(256, 1), kinds=(4,), level=1, extra=[chunk(b"tEXt", b"Comment\x00another file of the same picture")]))
        c = I.texture(rgba_png(8, 8, noise(256, 2)))
        self.assertEqual((a.name, a.png), (b.name, b.png))
        self.assertNotEqual(a.name, c.name)
        for t in (a, c):
            self.assertRegex(t.name, r"^tex_[0-9a-f]{24}\.png$")
            self.assertEqual(hashlib.sha256(t.png).hexdigest(), t.sha256)


PINNED = {
    "noise": "3bb12736164ede288aa88867b756b0483591bcb638fd01baedce21b92557b54b",
    "see-through": "835482a2cae763889c635246ae330d0992fed86a24cf474ca1a82e89dbc8817d",
    "opaque": "1e0f640531335697ed5ec66e3aaac1ed08d18fb9e6d127c8a9af5b08929de9c1",
    "one colour": "366eca5053e2944c39671fe35c6fe6ea3d39fc26867e990477dd492658b16ba9",
    "texture": "835482a2cae763889c635246ae330d0992fed86a24cf474ca1a82e89dbc8817d",
    "texture, 16 bits interlaced": "1b7afd471bedf5ce6c4edf4f76792594034ba2de4d70f3f26bfc9c2807554de6",
}


class OneColour(unittest.TestCase):
    """A picture as one colour: what its material is given where the texture cannot be used."""

    def image(self, w: int, h: int, pixels) -> I.Image:
        return I.Image(w, h, b"".join(bytes(p) for p in pixels), "raw")

    def test_mean(self):
        for colour in ((0, 0, 0, 255), (255, 255, 255, 255), (200, 100, 50, 255), (17, 99, 240, 255)):
            image = self.image(4, 4, [colour] * 16)
            self.assertEqual(I.mean_colour(image), colour)
        # black and white in equal parts: half the light, which the screen shows as 188 (not as 128)
        image = self.image(4, 2, [(0, 0, 0, 255)] * 4 + [(255, 255, 255, 255)] * 4)
        self.assertEqual(I.mean_colour(image), (188, 188, 188, 255))
        self.assertAlmostEqual(I.mean_light(image)[0], 0.5, places=4)
        # what is see-through does not count for its colour: black that is not there leaves the red red
        image = self.image(4, 1, [(250, 10, 10, 255), (250, 10, 10, 255), (0, 0, 0, 0), (0, 0, 0, 0)])
        self.assertEqual(I.mean_colour(image), (250, 10, 10, 128))
        image = self.image(2, 1, [(255, 0, 0, 255), (0, 0, 255, 85)])
        r, g, b, a = I.mean_light(image)
        self.assertAlmostEqual(r, 0.75, places=3)
        self.assertAlmostEqual(b, 0.25, places=3)
        self.assertEqual(I.mean_colour(image)[3], 170)
        # nothing opaque at all: the colours as they are, and no opacity
        image = self.image(2, 1, [(100, 100, 100, 0), (100, 100, 100, 0)])
        self.assertEqual(I.mean_colour(image), (100, 100, 100, 0))

    def test_to_screen_is_the_addons(self):
        """light to the screen's colour and back: every colour comes back as itself"""
        for v in range(256):
            self.assertEqual(I.to_screen(I._LIGHT[v] / 65535.0), v)
        self.assertEqual((I.to_screen(-1.0), I.to_screen(0.0), I.to_screen(1.0), I.to_screen(7.0)), (0, 0, 255, 255))


class Refused(unittest.TestCase):
    """Files no .glb should hold: each is turned down with its reason, in both languages; none takes the program down."""

    def test_kinds_that_are_not_read(self):
        cases = {"webp": b"RIFF\x10\x00\x00\x00WEBPVP8 " + bytes(20), "ktx2": b"\xabKTX 20\xbb\r\n\x1a\n" + bytes(40), "gif": b"GIF89a" + bytes(20), "bmp": b"BM" + bytes(30),
                 "dds": b"DDS " + bytes(124), "avif": b"\x00\x00\x00\x1cftypavif" + bytes(20), "tiff": b"II*\x00" + bytes(20), "": b"just some text, not a picture at all"}
        for kind, data in cases.items():
            self.assertEqual(I.kind_of(data), kind)
            with self.assertRaises(I.ImageProblem) as caught:
                I.texture(data)
            e = caught.exception
            self.assertEqual(e.code, "unsupported")
            self.assertIn("PNG", e.en)
            self.assertIn("PNG", e.zh)
            if kind:
                self.assertIn(I._KIND_NAMES[kind], e.en)
        for data in (b"", b"\x89PNG", b"\xff\xd8"):
            with self.assertRaises(I.ImageProblem):
                I.texture(data)

    def test_cut_short_anywhere(self):
        """a PNG cut off after any number of bytes: turned down, whichever decoder would have read it"""
        w, h = 12, 9
        for data in (rgba_png(w, h, noise(w * h * 4, 5), split=40), png_of(w, h, 3, 4, [[(x + y) % 16 for x in range(w)] for y in range(h)], palette=noise(48, 1), interlace=True)):
            self.assertEqual(I.read(data).width, w)
            for n in range(len(data)):
                with self.assertRaises(I.ImageProblem, msg=n) as caught:
                    I.read(data[:n])
                self.assertIn(caught.exception.code, ("broken", "unsupported"), n)

    def test_damaged_anywhere(self):
        """a PNG with any one byte changed: turned down, or read as a picture of its size - never anything else"""
        w, h = 10, 7
        for data in (rgba_png(w, h, noise(w * h * 4, 6)), png_of(w, h, 0, 16, [[(x * 5000 + y * 300) & 65535 for x in range(w)] for y in range(h)])):
            for at in range(len(data)):
                for flip in (0x01, 0x80):
                    bad = data[:at] + bytes((data[at] ^ flip,)) + data[at + 1:]
                    try:
                        image = I.read(bad)
                    except I.ImageProblem as e:
                        self.assertIn(e.code, ("broken", "unsupported", "too_large"), at)
                    else:
                        self.assertEqual(len(image.rgba), image.width * image.height * 4, at)

    def test_sizes_no_memory_has(self):
        body = zlib.compress(bytes(100))
        for w, h in ((100000, 100000), (I.SOURCE_SIDE + 1, 1), (1, I.SOURCE_SIDE + 1), (8192, 8193), (2 ** 31 - 1, 2 ** 31 - 1)):
            data = SIGNATURE + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0)) + chunk(b"IDAT", body) + chunk(b"IEND", b"")
            t = time.time()
            with self.assertRaises(I.ImageProblem) as caught:
                I.read(data)
            self.assertEqual(caught.exception.code, "too_large", (w, h))
            self.assertIn(str(w), caught.exception.en)
            self.assertLess(time.time() - t, 1.0)
        # a picture that says it is large and has little: turned down without the memory for it being taken
        data = SIGNATURE + chunk(b"IHDR", struct.pack(">IIBBBBB", 8000, 8000, 8, 6, 0, 0, 0)) + chunk(b"IDAT", body) + chunk(b"IEND", b"")
        with self.assertRaises(I.ImageProblem) as caught:
            I.read(data)
        self.assertEqual(caught.exception.code, "broken")

    def test_a_small_file_that_unpacks_to_a_mountain(self):
        """packed data that would unpack to a hundred megabytes for a picture of 4 x 4: only what the picture needs is unpacked"""
        bomb = zlib.compress(bytes(100 << 20), 9)
        self.assertLess(len(bomb), 200000)
        data = SIGNATURE + chunk(b"IHDR", struct.pack(">IIBBBBB", 4, 4, 8, 6, 0, 0, 0)) + chunk(b"IDAT", bomb) + chunk(b"IEND", b"")
        t = time.time()
        image = I.read(data)
        self.assertEqual((image.width, image.height, image.rgba), (4, 4, bytes(64)))
        self.assertLess(time.time() - t, 1.0)


if __name__ == "__main__":
    if FIX.exists():
        shutil.rmtree(FIX)
    FIX.mkdir(parents=True)
    unittest.main(verbosity=2)
