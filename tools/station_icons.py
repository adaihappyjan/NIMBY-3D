"""Read station and service badges from 1.20 saves into an optional N3DT section."""
from collections import defaultdict
from functools import lru_cache
import math
import os
from pathlib import Path
import re
import struct
import sys

from toolkit_binary import uvarint
from toolkit_coordedit import StationRecord, mercator_to_lonlat, _try_uvarint, _read_name

MAX_IMAGES = 512
MAX_BADGES = 9
SIDE = 64


def _number(raw, at, limit=(1 << 64) - 1):
    pair = _try_uvarint(raw, at)
    if not pair or pair[0] > limit or pair[1] != at + len(uvarint(pair[0])):
        raise ValueError("invalid number")
    return pair


def _registry(raw, kind):
    """Locate slot zero (possibly deleted), then prove each slot, count and first live ID."""
    candidates = []
    for suffix in (b'\x80' * 4 + bytes([kind]), b'\xff\xff\xff\x7f'):
        p = raw.find(suffix, 4)
        while p >= 0:
            slot = p - 3
            p = raw.find(suffix, p + 1)
            if raw[slot] < 128 or raw[slot + 1] < 128:
                continue
            for width in (1, 2, 3):
                start = slot - width
                if start < 0:
                    continue
                try:
                    n, pos = _number(raw, start, 300000)
                    if not n or pos != slot:
                        continue
                    ids = []
                    for i in range(n):
                        value, pos = _number(raw, pos)
                        ident = ((value >> 1) ^ -(value & 1)) & ((1 << 64) - 1)
                        if (ident >> 16) & 0xffffffff != i or not ident & 0xffff:
                            break
                        if ident >> 48 != (0xffff if value & 1 else kind):
                            break
                        if not value & 1:
                            ids.append(ident)
                    else:
                        count, pos = _number(raw, pos)
                        if ids and count == len(ids) and raw.startswith(uvarint(ids[0] * 2), pos):
                            candidates.append((start, pos, ids))
                except ValueError:
                    continue
    if len(candidates) != 1:
        raise ValueError("ambiguous object registry")
    return candidates[0]


def _text(raw, pos):
    result = _read_name(raw, pos, min_len=0, max_len=2048)
    if not result:
        raise ValueError("invalid string")
    return result


def _records(raw, kind):
    _, begin, ids = _registry(raw, kind)
    try:
        end = _registry(raw, kind + 1)[0]
    except ValueError:
        # On small networks the signal or train registry can have zero slots
        # and zero records. Only use that boundary if the next table validates.
        end = _registry(raw, kind + 2)[0] - 2
        if end <= begin or raw[end:end + 2] != b'\0\0':
            raise ValueError("unknown table boundary")
    starts = {}
    valid = set(ids)
    for hit in re.compile(rb'[\x80-\xff]{7}' + bytes([kind])).finditer(raw, begin, end):
        value, pos = _number(raw, hit.start())
        if value & 1 or value // 2 not in valid:
            continue
        try:
            _, pos = _number(raw, pos)  # metadata
            if kind == 2:
                if raw[pos:pos + 1] != b'\x01':
                    continue
                pos += 1
                x, y = struct.unpack_from('<dd', raw, pos)
                if not all(math.isfinite(v) and abs(v) <= 20100000 for v in (x, y)):
                    continue
                _text(raw, pos + 16)
            else:
                # Line header: parent, children, flags, schedule, name, code, suffix and colour.
                parent, pos = _number(raw, pos)
                if parent and (parent & 1 or parent >> 49 != 4):
                    continue
                children, pos = _number(raw, pos, 16384)
                pos += children * 8
                _, pos = _number(raw, pos)
                schedule, pos = _number(raw, pos)
                if schedule & 1 or schedule >> 49 != 6:
                    continue
                for _ in range(3):
                    _, pos = _text(raw, pos)
                colour, pos = _number(raw, pos, 0xffffffff)
                if raw[pos:pos+3] != b'\x01\x00\x01':
                    continue
        except (ValueError, struct.error):
            continue
        if value // 2 in starts:
            raise ValueError("duplicate record")
        starts[value // 2] = (hit.start(), pos, colour if kind == 4 else None)
    if list(starts) != ids or starts[ids[0]][0] != begin:
        raise ValueError("incomplete object table")
    ends = [record[0] for record in starts.values()][1:] + [end]
    for (ident, (_, pos, colour)), limit in zip(starts.items(), ends):
        yield ident, pos, limit, colour


def _reference(raw, start, end, flags):
    # Match only the resource ending at this record boundary. A station, line and
    # schedule can use the very same image with different trailing fields.
    end -= len(flags)
    if end <= start or raw[end:end + len(flags)] != flags:
        return None
    refs = []
    for match in re.compile(rb'[\x02\x04](?=[\x01-\x64])').finditer(raw, max(start, end - 2160), end):
        try:
            mod, p = _text(raw, match.start() + 1)
            path, p = _text(raw, p)
        except ValueError:
            continue
        source = raw[match.start()]
        if p != end or not re.fullmatch(r'[0-9]+' if source == 4 else r'[A-Za-z0-9_-]+', mod):
            continue
        path = path.replace('\\', '/')
        if not path.lower().endswith('.png') or ':' in path or any(
                part in ('', '.', '..') or part.endswith((' ', '.')) for part in path.split('/')):
            continue
        refs.append((source, mod, path))
    return refs[0] if len(refs) == 1 else None


def stations(raw, header):
    """Return the ordered station list and icon references together, or defer to the legacy reader."""
    if not header.startswith(b'NMBY\x02\x00\x01\x00\x14\x00'):
        return None, {}
    rows, direct = [], {}
    try:
        for ident, pos, end, _ in _records(raw, 2):
            lon, lat = mercator_to_lonlat(*struct.unpack_from('<dd', raw, pos))
            name, after = _text(raw, pos + 16)
            if after > end:
                raise ValueError("station outside its record")
            rows.append(StationRecord(hex(ident), name or f"车站 {hex(ident)}", lon, lat, pos))
            ref = _reference(raw, after, end, b'\x01')
            if ref:
                direct[ident] = ref
    except ValueError:
        return None, {}
    return rows, direct


def _services(raw, valid):
    # Stop records carry a full Station ID followed by these four fields.
    # A separate statistics table repeats station IDs after the stops.
    stop = re.compile(rb'[\x80-\xff]{7}\x02\x01\x01\x00\x00')
    routes = defaultdict(list)
    try:
        for _, pos, end, colour in _records(raw, 4):
            # The last line flag can differ on a branch even with a custom
            # image (e.g. a branch with a different badge from its parent).
            flags = raw[end - 2:end]
            if flags not in (b'\0\1', b'\0\0'):
                continue
            ref = _reference(raw, pos, end, flags)
            if not ref:
                continue
            for hit in stop.finditer(raw, pos, end):
                value, _ = _number(raw, hit.start())
                if not value & 1 and value // 2 in valid:
                    routes[value // 2].append((ref, colour))
    except ValueError:
        return {}
    return routes


def _folders(file):
    """Read only non-recursive [Icons] declarations."""
    if file.stat().st_size > 2_000_000:
        return {}
    groups = {}
    for part in re.split(r'(?m)^\s*\[', file.read_text('utf-8-sig')):
        section, _, body = part.partition(']')
        if section.strip().lower() != 'icons':
            continue
        fields = {}
        for line in body.splitlines():
            key, sep, value = line.partition('=')
            if sep:
                fields[key.strip().lower()] = value.strip()
        folder = fields.get('folder', '').replace('\\', '/').rstrip('/')
        for model in fields.get('model', '').lower().split(','):
            groups[folder, model.strip()] = fields.get('recolor', 'false').lower() == 'true'
    return groups


def _roots(save):
    import install
    if 'N3D_WORKSHOP_DIRS' in os.environ:
        workshop = [Path(p) for p in os.environ['N3D_WORKSHOP_DIRS'].split(os.pathsep) if p]
    else:
        workshop = [p / 'steamapps/workshop/content' / install.STEAM_APPID for p in install.steam_libraries()]
    local = [save.parent / 'mods']
    if os.environ.get('N3D_MODS_DIR'):
        local = [Path(os.environ['N3D_MODS_DIR'])]
    elif install.SAVES and install.SAVES != save.parent:
        local.append(install.SAVES / 'mods')
    return {2: local, 4: workshop}


def section(raw, save, rows, direct, roots=None):
    """SIC1: unique 64x64 RGBA images, then station ordinal -> up to nine image indices."""
    if roots is None:
        roots = _roots(save)
    manager = str(Path(__file__).resolve().parents[1] / 'manager')
    if manager not in sys.path:
        sys.path.insert(0, manager)
    from trainmodel import images

    @lru_cache(maxsize=256)
    def groups(base):
        manifest = (base / 'mod.txt').resolve(strict=True)
        return _folders(manifest) if manifest.parent == base else {}

    @lru_cache(maxsize=1024)
    def picture(ref, model):
        source, mod, rel = ref
        folder, _, _ = rel.rpartition('/')
        for root in roots[source]:
            try:
                base = (root / mod).resolve(strict=True)
                if base.parent != root.resolve() or base.name != mod:
                    continue
                tint = groups(base).get((folder, model))
                if tint is None:
                    continue
                file = (base / rel).resolve(strict=True)
                if not file.is_relative_to(base) or not file.is_file() or file.stat().st_size > 1024 * 1024:
                    continue
                data = file.read_bytes()
                if len(data) < 33 or images.kind_of(data) != 'png' or max(struct.unpack_from('>II', data, 16)) > 1024:
                    continue
                image = images.read(data, SIDE)
                result = bytearray(SIDE * SIDE * 4)
                for y in range(image.height):
                    start = 4 * ((y + (SIDE - image.height) // 2) * SIDE + (SIDE - image.width) // 2)
                    stride = 4 * image.width
                    result[start:start + stride] = image.rgba[y * stride:(y + 1) * stride]
                if any(result[3::4]):
                    return bytes(result), tint
            except (ValueError, OSError, RuntimeError, struct.error):
                continue
        return None

    services = _services(raw, {int(row.id, 16) for row in rows})
    tiles, links = {}, []
    for index, row in enumerate(rows):
        sid = int(row.id, 16)
        own = picture(direct[sid], 'station') if sid in direct else None
        badges = []
        if own:
            badges.append(own[0])
        else:
            for ref, colour in dict.fromkeys(services.get(sid, ())):
                icon = picture(ref, 'line')
                if not icon:
                    continue
                pixel, tint = icon
                if tint:
                    rgba = bytearray(pixel)
                    for channel in range(3):
                        rgba[channel::4] = bytes([(colour >> (channel * 8)) & 255]) * (SIDE * SIDE)
                    pixel = bytes(rgba)
                if pixel not in badges:
                    badges.append(pixel)
                if len(badges) == MAX_BADGES:
                    break
        ids = [tiles.setdefault(tile, len(tiles)) for tile in badges if tile in tiles or len(tiles) < MAX_IMAGES]
        if ids:
            links.append(struct.pack('<IB', index, len(ids)) + struct.pack(f'<{len(ids)}H', *ids))
    if not links:
        return b'', 0
    return (struct.pack('<4sI', b'SIC1', len(tiles)) + b''.join(tiles) +
            struct.pack('<I', len(links)) + b''.join(links)), len(links)
