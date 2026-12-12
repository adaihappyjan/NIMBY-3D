"""Offline tests with small synthetic 1.20 object tables and local PNGs."""
import contextlib
import io
from pathlib import Path
import struct
import sys
import tempfile
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT / "tools"), str(ROOT / "tools/vendor"), str(ROOT / "manager")]
import station_icons as si
from toolkit_binary import uvarint as uv
from trainmodel import images

HEADER = b"NMBY\x02\0\x01\0\x14\0\x04\0"


def ident(kind, index):
    return uv(((kind << 48) | (index << 16) | 1) * 2)


def table(kind, records):
    ids = [ident(kind, i) for i in range(len(records))]
    return uv(len(ids)) + b"".join(ids) + uv(len(ids)) + b"".join(i + r for i, r in zip(ids, records))


def text(value):
    body = value.encode()
    return uv(len(body)) + body


def ref(path, local=False):
    prefix = b"\x02" + text("local") if local else b"\x04" + text("123")
    return prefix + text(path)


def station(badge=b""):
    # Identical station names must be distinguished by ID.
    return b"\0\1" + struct.pack("<dd", 0, 0) + text("Central") + b"\0" + badge + b"\1"


def line(stops, path="icons/line.png", colour=0xff112233):
    body = b"\0\0\0\0" + ident(6, 0) + text("Route") + text("") * 2 + uv(colour) + b"\1\0\1"
    body += b"".join(ident(2, i) + b"\1\1\0\0" for i in stops)
    body += ident(2, 2) + b"\0"  # stats, not a stop
    return body + ref(path) + b"\0\1"


def save(stations, lines):
    return table(2, stations) + table(3, [b"\0"]) + table(4, lines) + table(5, [b"\0"])


class StationIcons(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = root = Path(temp.name)
        self.roots = {2: [root], 4: [root]}
        for mod, model, tint in (("local", "station", "false"), ("123", "line", "true")):
            base = root / mod
            (base / "icons").mkdir(parents=True)
            (base / "mod.txt").write_text(f"[Icons]\nmodel = {model}\nfolder = icons\nrecolor = {tint}\n")
            picture = images.Image(64, 64, bytes((8, 16, 24, 180)) * 4096, "png")
            (base / "icons" / (model + ".png")).write_bytes(images.encode_png(picture))

    def export(self, raw):
        rows, direct = si.stations(raw, HEADER)
        self.assertIsNotNone(rows)
        return si.section(raw, self.root / "test", rows, direct, self.roots)

    def test_station_overrides_service_and_stops_are_not_statistics(self):
        raw = save([station(ref("icons/station.png", True)), station(), station()],
                   [line([0, 1, 1]), line([1]), line([1], colour=0xff123456)])
        data, n = self.export(raw)
        self.assertEqual((n, data[:8]), (2, b"SIC1" + struct.pack("<I", 3)))
        for i, rgba in enumerate(((8, 16, 24, 180), (51, 34, 17, 180), (86, 52, 18, 180))):
            self.assertEqual(data[8 + i * 16384:12 + i * 16384], bytes(rgba))
        self.assertEqual(data[8 + 3 * 16384:], struct.pack("<IIBHIBHH", 2, 0, 1, 0, 1, 2, 1, 2))

    def test_missing_and_broken_assets_do_not_drop_station_names(self):
        (self.root / "local/icons/station.png").write_bytes(b"broken")
        raw = save([station(ref("icons/station.png", True)), station()], [line([0, 1])])
        data, n = self.export(raw)
        self.assertEqual((n, data[4:8]), (2, struct.pack("<I", 1)))
        (self.root / "123/icons/line.png").unlink()
        self.assertEqual(self.export(raw), (b"", 0))

    def test_limit_and_dedup(self):
        data, n = self.export(save([station()], [line([0], colour=i) for i in range(12)]))
        self.assertEqual((n, data[4:8]), (1, struct.pack("<I", 9)))
        self.assertEqual(data[-19:], struct.pack("<B9H", 9, *range(9)))

    def test_different_branch_flag_and_no_signals_or_trains(self):
        branch = line([0, 1], colour=0xff004488)[:-1] + b"\0"
        raw = (table(2, [station(), station()]) + b"\0\0" +
               table(4, [line([0]), branch]) + b"\0\0" + table(6, [b"\0"]))
        data, n = self.export(raw)
        self.assertEqual((n, data[4:8]), (2, struct.pack("<I", 2)))
        self.assertEqual(data[8 + 2 * 16384:], struct.pack("<IIBHHIBH", 2, 0, 2, 0, 1, 1, 1, 1))

    def test_reject_paths_and_wrong_pack_type(self):
        for path in ("../bad.png", "icons/../bad.png", "C:/bad.png", "icons/name.png:stream.png", "/bad.png"):
            value = ref(path)
            self.assertIsNone(si._reference(value, 0, len(value), b""))
        raw = save([station(ref("icons/line.png"))], [line([0], "icons/missing.png")])
        self.assertEqual(self.export(raw), (b"", 0))

    def test_legacy_truncated_and_ambiguous_tables(self):
        raw = save([station()], [line([0])])
        for data, header in ((raw, HEADER[:8] + b"\x13\0"), (raw[:20], HEADER), (raw + raw, HEADER)):
            self.assertEqual(si.stations(data, header), (None, {}))
        self.assertEqual(self.export(raw[:-10]), (b"", 0))


class Fallback(unittest.TestCase):
    """The icons are an extra: whatever the table reader does, the save's stations are still read."""

    def test_export_reads_the_older_way_when_the_table_reader_cannot(self):
        import export_data
        raw = save([station()], [line([0])])
        asked = []

        def older(data):
            asked.append(data)
            return ["older"]

        with mock.patch.object(export_data.sr, "read_stations_from_raw", older):
            said = io.StringIO()
            with mock.patch.object(si, "stations", side_effect=IndexError("past the end")), contextlib.redirect_stderr(said):
                self.assertEqual(export_data.read_stations(raw, HEADER), (["older"], None))
            self.assertIn("IndexError", said.getvalue())
            # a save of an older game, and a table that does not hold together
            self.assertEqual(export_data.read_stations(raw, HEADER[:8] + b"\x13\0"), (["older"], None))
            self.assertEqual(export_data.read_stations(raw[:20], HEADER), (["older"], None))
            # a 1.20 save: its own table, and icons to look for even when no station has one of its own
            rows, direct = export_data.read_stations(raw, HEADER)
            self.assertEqual((len(rows), direct), (1, {}))
        self.assertEqual(len(asked), 3)


if __name__ == "__main__":
    unittest.main()
