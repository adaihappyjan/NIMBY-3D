r"""The train editor's API (the page calls it as trains.<method> with keyword arguments).

  api = TrainsApi(ctx)   ctx: game_dir() -> Path|None, state_dir -> Path, log(line),
                              workshop_dirs() -> [Path] (steamapps/workshop/content/1134710),
                              local_mods_dir() -> Path|None (%USERPROFILE%\Saved Games\Weird and Wry\NIMBY Rails\mods,
                              beside the saves; %APPDATA%\Weird and Wry\NIMBY Rails only holds the game's settings)

Every method returns JSON-able data or raises TrainsError: its message says what went wrong in
English, its .zh in Chinese. Every list of sentences for the player in a result (warnings, limits,
problems) is a list of {"en": ..., "zh": ...}.

Writing (export) only ever touches <mod folder>/nimby3d/: the files it generates, the manifest it
merges, and (when a unit's model is replaced) that model's old files of this exporter's own naming.
Nothing is written before every level of detail made has been read back by the port of the add-on's
own reader. Every file it replaces or removes is first copied to <state_dir>/train_backups/<time>_<mod>/
(the newest KEEP_BACKUPS of those folders are kept). Workshop items and the game's own folder are
refused unless the caller passes allow_protected=True (the page asks the player first: Steam may
replace or delete files added to a Workshop item's folder when the item updates).

Paths on another computer (\\server\share\...) are never opened, whoever names them; a spec that
came with a mod may only name plain files in that mod's nimby3d folder.

The model generator is manager/trainmodel (standard library only).
"""
from __future__ import annotations

import base64
import contextlib
import copy
import hashlib
import json
import os
import re
import shutil
import struct
import threading
import time
from pathlib import Path

from trainmodel import spec as S
from trainmodel import modcheck, preview as P
from trainmodel.export import (build_model, generate, gov_bytes, file_stem, plain_name, addon_refusals, level_refusal, GENERATOR,
                               GENERATOR_VERSION, MAX_UNIT_ID, TOO_FAR, NO_LENGTH, LONG_ID)

HERE = Path(__file__).resolve().parent
EXAMPLES = HERE / "examples"

# Whether the nimby3d add-on reads nimby3d/ folders of local mods (%USERPROFILE%\Saved Games\Weird and
# Wry\NIMBY Rails\mods\<mod>). src/addon.cpp read_rolling_stock() does: the game's own trains
# (resources\trains, source "builtin"), Workshop items (steamapps\workshop\content\1134710\<id>) and
# local mods (the folder's name is the mod's id and its manifest's source_workshop_id; folders that
# are junctions or links are skipped, so is any folder whose name starts with a dot, and so is one
# with the name of a folder of the Workshop: one name, one mod, and the Workshop's is read first); it
# logs "trains: N local mods read (M with models of their own)".
ADDON_SCANS_LOCAL_MODS = True
MAX_SPRITE = 8 << 20            # one picture
MAX_SPRITE_LAYERS = 24          # the pictures of one unit in one answer
MAX_SPRITE_TOTAL = 32 << 20     # and their bytes together

MAX_SPEC_FILE = 2 << 20
MAX_MOD_SPECS = 512             # the .train.json files read of one mod
MAX_MANIFEST_PEEK = 8 << 20     # the manifest read_mod_models hands the page (the check proper reads as the add-on does: 1 MB)
SPEC_SUFFIX = ".train.json"
KEEP_BACKUPS = 20
_BACKUP_NAME = re.compile(r"^\d{8}-\d{6}_")


class _TooLarge(Exception):
    pass


class TrainsError(Exception):
    """What went wrong, for the page to show: str() in English, .zh in Chinese (None: there is no translation)."""

    def __init__(self, message, zh=None):
        super().__init__(message)
        self.zh = zh or None


def _pair(en: str, zh: str) -> dict:
    return {"en": en, "zh": zh}


def _canon(p: Path) -> str:
    try:
        return os.path.normcase(str(Path(p).resolve()))
    except (OSError, ValueError):
        return os.path.normcase(os.path.abspath(str(p)))


def _inside(p: Path, root: Path) -> bool:
    a, b = _canon(p), _canon(root)
    return a == b or a.startswith(b.rstrip("\\/") + os.sep)


def _plain_folder(parent: Path, name: str) -> bool:
    """<parent>/<name> is a folder of its own: not a file, not a link or a junction, and, followed to
    where it really is, nowhere but directly inside `parent` (itself already resolved)."""
    t = parent / name
    if t.is_symlink() or not t.is_dir() or _is_reparse(t):
        return False
    return _canon(t) == os.path.normcase(os.path.join(str(parent), name))


def _local_path(path, what_en="the path", what_zh="路径", own_roots=()) -> str:
    """The path as text, refused when it is on another computer (before anything looks at it).
    own_roots: folders this program is set up with (the game's, the Workshop's, the local mods');
    should one of those be on a share, what lies in it is as much the player's own as the folder."""
    text = str(path)
    if S.is_network_path(text):
        low = os.path.normcase(text.replace("/", "\\"))
        for root in own_roots:
            r = os.path.normcase(str(root).replace("/", "\\")).rstrip("\\")
            if S.is_network_path(r) and len(r) > 4 and (low == r or low.startswith(r + "\\")):
                return text
        raise TrainsError(f"{what_en} {text} is on another computer (a network path): only files and folders of this computer are used "
                          "(copy it here, or give the share a drive letter)",
                          f"{what_zh} {text} 是网络路径（在另一台电脑上）：只使用本机上的文件和文件夹（请复制到本机，或给共享盘映射一个盘符）")
    return text


def _write_atomic(path: Path, data: bytes) -> None:
    tmp = path.with_name(f".{path.name}.n3d-{os.getpid()}-{threading.get_ident()}.tmp")
    try:
        with open(tmp, "wb") as f:
            f.write(data)
            f.flush()
            os.fsync(f.fileno())
        for attempt in range(10):
            try:
                os.replace(tmp, path)
                return
            except PermissionError:
                if attempt == 9:
                    raise
                time.sleep(0.1)
    finally:
        with contextlib.suppress(OSError):
            if tmp.exists():
                tmp.unlink()


def _sha(b: bytes) -> str:
    return hashlib.sha256(b).hexdigest()


def _spec_key(spec) -> str:
    return _sha(json.dumps(spec, sort_keys=True, separators=(",", ":")).encode("utf-8", errors="replace"))


def _messages(problems, limit=6, lang="en"):
    out = [f"{p['path']}: {p[lang]}" if p["path"] else p[lang] for p in problems[:limit]]
    if len(problems) > limit:
        out.append(f"... and {len(problems) - limit} more" if lang == "en" else f"……还有 {len(problems) - limit} 条")
    return ("; " if lang == "en" else "；").join(out)


# What the add-on's reader says of a model it refuses (trainmodel/gov.py decode, vehicle_models.h), in Chinese.
_READER_ZH = {
    "larger than 64 MB": "文件超过 64 MB",
    "truncated": "文件不完整",
    "a number that is not finite": "有非有限的数（NaN 或无穷大）",
    "a name too long": "有名字超过 4096 字节",
    "not GOV1 or GOV2": "不是 GOV1 或 GOV2 文件",
    "material or part count out of range": "材质须有 1 到 256 个，零件须有 1 到 4096 个",
    "a colour out of range": "有颜色不在 0 到 1 之间",
    "metallic or roughness out of range": "金属度或粗糙度不在 0 到 1 之间",
    "emission out of range": "自发光不在 0 到 1 之间",
    "material flags out of range": "材质标志无效",
    "a parent after its child": "有零件排在它的父零件之前",
    "rig values out of range": "绑定数值超出范围（门的行程须为 0 到 2 米，车轮半径须为 0 到 3 米）",
    "a door leaf without a valid binding": "有门扇缺少有效的绑定（左右侧、长度为 1 的滑动方向、行程和开关时间）",
    "a door side on a part that is not a door": "不是门的零件带了门的左右侧",
    "a bogie or wheelset without a valid axis": "有转向架或轮对缺少长度为 1 的旋转轴",
    "a wheelset without a radius": "有轮对没有半径",
    "too many primitives in a part": "一个零件里的图元超过 256 个",
    "a primitive out of range": "有图元的材质、顶点数或索引数无效",
    "buffer sizes out of range": "顶点或索引总数超过上限（1,000,000 个顶点、3,000,000 个索引）",
    "a normal that is not of unit length": "有法线的长度不是 1",
    "a part too far from the model's origin": "有零件离模型原点超过 500 米",
    "a vertex too far from the model's origin": "有顶点离它所在零件的原点超过 500 米",
    TOO_FAR: "模型沿车长方向离中心超过了 length_m 的 2 倍",
    NO_LENGTH: "length_m 不在 0.1 到 1000 米之间",
    LONG_ID: "车辆 id 超过 256 字节",
    "an index past its vertices": "有索引超出了顶点数",
    "bytes left over at the end": "文件末尾有多余的字节",
}


def _refusal(lod, reason: str) -> dict:
    """One level the add-on would refuse (lod None: the model whatever its levels), as a sentence."""
    if lod is None:
        return _pair(f"the add-on would not use the model ({reason})", f"附加组件不会使用这个模型（{_READER_ZH.get(reason, reason)}）")
    if reason in ("a part too far from the model's origin", "a vertex too far from the model's origin"):
        return _pair(f"LOD{lod}: the add-on would refuse it ({reason}: nothing of a model may be more than 500 m from where its part is, "
                     "nor a part from the model's origin; for a model of your own that was not made in metres, set the scale, e.g. 0.01 for centimetres)",
                     f"LOD{lod}：附加组件会拒绝它（{_READER_ZH[reason]}：顶点离所在零件、零件离模型原点都不能超过 500 米；"
                     "导入的模型如果不是按米建的，请设置缩放，比如厘米用 0.01）")
    if reason == TOO_FAR:
        return _pair(f"LOD{lod}: the add-on would refuse it ({reason}: along its length a model may be no further from its origin than twice the "
                     "unit's length; give the unit the vehicle's length, or move the model so that its middle is at x = 0)",
                     f"LOD{lod}：附加组件会拒绝它（{_READER_ZH[reason]}：沿车长方向，模型离原点不能超过车辆长度的 2 倍；"
                     "请把长度设为车辆的实际长度，或把模型移到中心在 x = 0 的位置）")
    if reason == "a level of detail is missing":
        return _pair(f"LOD{lod} has nothing to draw (for a model of your own: every part is left out at this level, so let smaller parts stay, "
                     "do not name every part detail_*, or choose a GLB for this level)",
                     f"LOD{lod} 没有任何可画的东西（导入的模型：这一级把所有零件都略去了，请保留更小的零件、不要把所有零件都命名为 detail_*，或为这一级单独选一个 GLB）")
    return _pair(f"LOD{lod}: the add-on would refuse it ({reason})", f"LOD{lod}：附加组件会拒绝它（{_READER_ZH.get(reason, reason)}）")


def _heavy(lod: int, how: dict) -> dict:
    """The warning for a LOD1 or LOD2 made from LOD0 that could not be brought down to its number of triangles:
    what stands in the way, and what the player can do about it. `how`: glbimport's account of that level."""
    n, target, limit = how["triangles"], how["target"], how["limit"]
    if limit <= 0:
        en = (f"LOD{lod} made from LOD0 has {n:,} triangles and is not simplified, because the distance its surface may move by (import.lod{lod}_cell) is 0: "
              "leave that field empty, or enter a distance in metres")
        zh = (f"由 LOD0 自动生成的 LOD{lod} 有 {n:,} 个三角形，没有做简化，因为表面允许移动的距离（import.lod{lod}_cell）为 0："
              "请把该项留空，或填一个以米计的距离")
    else:
        en = (f"LOD{lod} made from LOD0 still has {n:,} triangles (the aim was {target:,}): what is left cannot be merged further without moving the surface by more than "
              f"{limit:.3g} m, and its separate pieces are too large to leave out. Allow more (import.lod{lod}_cell, e.g. {limit * 2:.2g}), "
              f"leave out larger parts (import.lod{lod}_drop_below, or name small parts detail_*), "
              f"or export a simpler LOD{lod} from Blender (a Decimate modifier) and choose it as LOD{lod}'s file")
        zh = (f"由 LOD0 自动生成的 LOD{lod} 仍有 {n:,} 个三角形（目标是 {target:,}）：剩下的部分若再合并，表面移动就会超过 {limit:.3g} 米，"
              f"而其中独立的小块又大到不能略去。可以放宽允许的移动距离（import.lod{lod}_cell，比如 {limit * 2:.2g}），"
              f"略去更大的零件（import.lod{lod}_drop_below，或把小零件命名为 detail_*），"
              f"或者从 Blender 导出一个简化的 LOD{lod}（减面修改器）并把它选为 LOD{lod} 的文件")
    return {"path": f"import.lod{lod}_cell", "en": en, "zh": zh}


def _why(ex: BaseException) -> tuple:
    """(en, zh): what stopped a model from being built."""
    text = str(ex)
    zh = getattr(ex, "zh", None)
    if zh:
        return text, zh
    if isinstance(ex, S.SpecError):
        return text, _messages(ex.problems["errors"], lang="zh")
    if isinstance(ex, ZeroDivisionError):
        return "a size or a count of the spec is 0 where it cannot be", "规格里有不能为 0 的尺寸或数量是 0"
    if isinstance(ex, OverflowError):
        return "a number of the model is too large", "模型里有数字太大"
    if isinstance(ex, MemoryError):
        return "not enough memory", "内存不够"
    if text == "degenerate normal":
        return ("a surface of the model has no area (a size of the spec that is 0 or almost, or points that lie on one line)",
                "模型里有面积为 0 的面（规格里某个尺寸为 0 或接近 0，或几个点在一条直线上）")
    if text == "invalid box":
        return ("a box of the model has no size (a length, width or height of the spec that is 0 or less)",
                "模型里有尺寸为 0 的方块（规格里某个长、宽或高不大于 0）")
    if not isinstance(ex, (ValueError, OSError)):
        text = f"{type(ex).__name__}: {text}"
    return text, text


class TrainsApi:
    def __init__(self, ctx):
        self.ctx = ctx
        self._lock = threading.Lock()
        self._cache: dict = {}   # (spec key, lod) -> preview payload; spec key -> stats
        self._textures: dict = {}   # a texture's hash -> the texture, for the page to ask for the picture of one a preview names
        self._export_lock = threading.Lock()

    # ------------------------------------------------------------ helpers
    def _log(self, line: str) -> None:
        with contextlib.suppress(Exception):
            self.ctx.log(line)

    def _workshop_dirs(self) -> list:
        with contextlib.suppress(Exception):
            return [Path(p) for p in (self.ctx.workshop_dirs() or [])]
        return []

    def _local_dir(self):
        with contextlib.suppress(Exception):
            d = self.ctx.local_mods_dir()
            return Path(d) if d else None
        return None

    def _game_dir(self):
        with contextlib.suppress(Exception):
            d = self.ctx.game_dir()
            return Path(d) if d else None
        return None

    def _state_dir(self) -> Path:
        d = self.ctx.state_dir
        return Path(d() if callable(d) else d)

    def _path(self, path, what_en="the path", what_zh="路径") -> str:
        """A path the page gave, as text: refused when it is on another computer (see _local_path)."""
        roots = [r for r in (self._local_dir(), self._game_dir(), *self._workshop_dirs()) if r]
        return _local_path(path, what_en, what_zh, roots)

    def _classify(self, folder: Path) -> dict:
        """Where a mod folder is, and so: its id as the add-on sees it, whether the add-on reads it
        (why_not: None, or "dot" a name starting with a dot, "link" a junction or link, "named" a
        local folder with the name of a folder of the Workshop, "nested" a folder inside a Workshop
        item, "unread" local mods not read at all, "elsewhere"), whether writing there is fragile."""
        folder = Path(folder)
        dot = folder.name.startswith(".")

        def at(location, mod_id, source, why_not, protected):
            return {"location": location, "mod_id": mod_id, "expected_source": source, "scanned": why_not is None, "protected": protected, "why_not": why_not}
        for w in self._workshop_dirs():
            if _inside(folder, w):
                if _canon(folder.parent) == _canon(w):
                    return at("workshop", folder.name, folder.name, "dot" if dot else None, True)
                # further inside an item (or the folder of all items): Steam's to replace all the same,
                # and not where the add-on looks (it reads <item>\nimby3d only)
                return at("workshop", folder.name, folder.name, "nested", True)
        g = self._game_dir()
        if g and _canon(folder) == _canon(g / "resources" / "trains"):
            return at("game", "", "builtin", None, True)
        if g and _inside(folder, g):
            return at("game_other", folder.name, folder.name, "elsewhere", True)
        loc = self._local_dir()
        if loc and _inside(folder, loc) and _canon(folder.parent) == _canon(loc):
            why_not = ("unread" if not ADDON_SCANS_LOCAL_MODS else "dot" if dot else "link" if _is_reparse(folder)
                       else "named" if self._named_as_a_workshop_folder(folder, loc) else None)
            return at("local", folder.name, folder.name, why_not, False)
        return at("other", folder.name, folder.name, "elsewhere", False)

    def _named_as_a_workshop_folder(self, folder: Path, loc: Path) -> bool:
        """Whether a local mod folder has the name of a folder of the Workshop. The add-on knows a mod
        by its folder's name and reads the Workshop's folders first (with or without a mod.txt in
        them): a local folder of a name it has is not read at all (addon.cpp, read_rolling_stock:
        "one name, one mod"). The names as they are on the disk, compared exactly, as it compares them."""
        def on_disk(parent: Path, name: str):
            low = os.path.normcase(name)
            with contextlib.suppress(OSError):
                return next((n for n in os.listdir(parent) if os.path.normcase(n) == low), None)
            return None
        for w in self._workshop_dirs():
            with contextlib.suppress(OSError, ValueError):
                if (w / folder.name).is_dir():
                    mine = on_disk(loc, folder.name)
                    if mine is not None and not mine.startswith(".") and mine == on_disk(w, folder.name):
                        return True
        return False

    def _mod_info(self, folder: Path, source_hint=None) -> dict | None:
        """A mod folder for the list: None when there is no mod.txt in it. (A mod.txt that cannot be
        read raises OSError; a manifest that cannot be read is said in "problem".)"""
        mt = folder / "mod.txt"
        if not mt.is_file():
            return None
        parsed = modcheck.read_mod_txt(mt)
        where = self._classify(folder)
        models, man_source, problem = [], None, None
        if parsed["too_large"]:
            problem = _pair("mod.txt is larger than 4 MB: the add-on does not read it, so it knows no unit of this mod",
                            "mod.txt 超过 4 MB：附加组件不会读它，所以不认识这个模组的任何车辆")
        man = folder / "nimby3d" / "manifest.json"
        if man.is_file():
            try:
                if man.stat().st_size > modcheck.MAX_MANIFEST:
                    raise _TooLarge()
                doc = json.loads(man.read_text("utf-8-sig"))
                if not isinstance(doc, dict):
                    raise ValueError("it does not hold a JSON object { ... }")
                if isinstance(doc.get("source_workshop_id"), str):
                    man_source = doc["source_workshop_id"]
                listed = doc.get("models")
                # (as many as the add-on reads of one manifest, and no id longer than it keeps)
                models = [m["unit_id"] for m in (listed if isinstance(listed, list) else [])[:modcheck.MAX_MANIFEST_MODELS]
                          if isinstance(m, dict) and isinstance(m.get("unit_id"), str) and m["unit_id"]
                          and len(m["unit_id"].encode("utf-8", errors="replace")) <= MAX_UNIT_ID]
            except _TooLarge:
                problem = _pair("nimby3d\\manifest.json is larger than 1 MB: the add-on does not read it",
                                "nimby3d\\manifest.json 超过 1 MB：附加组件不会读它")
            except RecursionError:
                problem = _pair("nimby3d\\manifest.json cannot be read: it is nested too deeply", "读不了 nimby3d\\manifest.json：嵌套太深")
            except (OSError, ValueError) as ex:
                why = (ex.strerror or str(ex)) if isinstance(ex, OSError) else str(ex)
                problem = _pair(f"nimby3d\\manifest.json cannot be read: {why}", f"读不了 nimby3d\\manifest.json：{why}")
        units = [{"id": u["id"], "name": u.get("name") or u["id"], "length": u["length"], "width": u["width"], "tags": u["tags"],
                  "has_model": u["id"] in models, "sprite": bool(u.get("tex_base") or u.get("tex_top"))} for u in parsed["units"]]
        meta = parsed["meta"]
        return {"id": where["mod_id"] or "builtin", "name": meta.get("name") or folder.name, "author": meta.get("author", ""),
                "version": meta.get("version", ""), "folder": str(folder), "source": where["location"],
                "units": units, "nimby3d": (folder / "nimby3d").is_dir(), "models": models, "manifest_source": man_source,
                "expected_source": where["expected_source"], "scanned_by_addon": where["scanned"], "protected": where["protected"],
                "unreadable": False, "problem": problem}

    def _unreadable(self, folder: Path, ex: BaseException) -> dict:
        """A mod folder that could not be read, for the list: shaped as any other, with no units."""
        where = {"location": "other", "mod_id": folder.name, "expected_source": folder.name, "scanned": False, "protected": True}
        with contextlib.suppress(Exception):
            where = self._classify(folder)
        why = (ex.strerror or str(ex)) if isinstance(ex, OSError) else f"{type(ex).__name__}: {ex}"
        return {"id": where["mod_id"] or "builtin", "name": folder.name, "author": "", "version": "", "folder": str(folder), "source": where["location"],
                "units": [], "nimby3d": False, "models": [], "manifest_source": None, "expected_source": where["expected_source"],
                "scanned_by_addon": where["scanned"], "protected": where["protected"], "unreadable": True,
                "problem": _pair(f"this mod could not be read ({why})", f"读不了这个模组（{why}）")}

    def _cached_build(self, spec: dict, lod: int):
        stamps = ()
        if spec.get("body", {}).get("style") == "import":
            # an imported model follows its files: a new export from Blender is a new model
            for f in (spec.get("import") or {}).get("lods") or []:
                if not isinstance(f, str) or S.is_network_path(f):
                    continue
                with contextlib.suppress(OSError, ValueError):
                    st_ = os.stat(f)
                    stamps += ((f, st_.st_size, st_.st_mtime_ns),)
        key = (_spec_key(spec), lod, stamps)
        with self._lock:
            hit = self._cache.get(key)
        if hit is not None:
            return hit
        c = build_model(spec, lod)
        payload = P.encode(c)
        st = c.m.stats()
        data = gov_bytes(c)
        st["bytes"] = len(data)
        painted = {t["texture"].sha256: t["texture"] for t in (getattr(c, "textures", None) or {}).values()}
        if painted:
            st["textures"] = len(painted)
            st["texture_bytes"] = sum(len(t.png) for t in painted.values())
        # as the add-on would take this level of a model as long as the spec says (None: it would)
        refusal = level_refusal(data, spec["length"])
        extra = {"report": getattr(c, "report", None), "warnings": getattr(c, "warnings", None), "refusal": refusal, "made": getattr(c, "made", None)}
        with self._lock:
            # (the textures the previews kept name stay to be asked for: they go when the previews go)
            if len(self._cache) > 48 or len(self._textures) > 256:
                self._cache.clear()
                self._textures.clear()
            self._cache[key] = (payload, st, extra)
            self._textures.update(painted)
        return payload, st, extra

    # ------------------------------------------------------------ examples and specs
    def examples(self) -> dict:
        out = []
        for d in sorted(EXAMPLES.iterdir()) if EXAMPLES.is_dir() else []:
            idx = d / "example.json"
            if not idx.is_file():
                continue
            try:
                info = json.loads(idx.read_text("utf-8"))
            except (OSError, ValueError):
                continue
            info["name"] = d.name
            out.append(info)
        return {"examples": out, "addon_scans_local_mods": ADDON_SCANS_LOCAL_MODS, "kinds": list(S.KINDS),
                "generator": f"{GENERATOR} {GENERATOR_VERSION}"}

    def load_example(self, name) -> dict:
        name = str(name)
        d = EXAMPLES / name
        if not name or "/" in name or "\\" in name or name.startswith(".") or not (d / "example.json").is_file():
            raise TrainsError(f"there is no example named {name!r}", f"没有名为 {name!r} 的示例")
        info = json.loads((d / "example.json").read_text("utf-8"))
        specs = []
        for u in info.get("units", []):
            specs.append(json.loads((d / u["file"]).read_text("utf-8")))
        mod_txt = manifest = None
        me = d / "mod_example"
        with contextlib.suppress(OSError):
            mod_txt = (me / "mod.txt").read_text("utf-8")
        with contextlib.suppress(OSError, ValueError):
            manifest = json.loads((me / "nimby3d" / "manifest.json").read_text("utf-8"))
        info["name"] = name
        return {"name": name, "info": info, "specs": specs, "mod_txt": mod_txt, "manifest": manifest}

    def new_spec(self, kind="emu", style=None) -> dict:
        try:
            return S.new_spec(str(kind), style or None)
        except ValueError as ex:
            raise TrainsError(str(ex), f"不能新建这种车辆：{ex}") from None

    def validate(self, spec) -> dict:
        pr = S.validate(spec)
        return {"valid": not pr["errors"], "errors": pr["errors"], "warnings": pr["warnings"]}

    def fit(self, spec, length=None, width=None, height=None) -> dict:
        try:
            return S.fit(spec, length, width, height)
        except (ValueError, ArithmeticError, LookupError, TypeError, AttributeError) as ex:
            raise TrainsError(f"the spec could not be resized: {ex}", f"无法调整规格的尺寸：{ex}") from None

    def arrange(self, spec, doors_per_side=None, window_width=None, pillar=None) -> dict:
        s = copy.deepcopy(spec)
        try:
            return S.arrange(s, doors_per_side, window_width, pillar)
        except (ValueError, ArithmeticError, LookupError, TypeError, AttributeError) as ex:
            raise TrainsError(f"doors and windows could not be arranged: {ex}", f"无法排布门窗：{ex}") from None

    def preview(self, spec, lod=0) -> dict:
        """The mesh of one level of detail for the viewer, and the counts of all three. "limits": what
        stands in the way of an export ([{"en", "zh"}]; empty: every level would load in the game)."""
        try:
            lod = int(lod)
        except (TypeError, ValueError):
            lod = -1
        if lod not in (0, 1, 2):
            raise TrainsError("lod must be 0, 1 or 2", "lod 须为 0、1 或 2")
        pr = S.validate(spec)
        if pr["errors"]:
            raise TrainsError("the spec has errors: " + _messages(pr["errors"]), "规格有错误：" + _messages(pr["errors"], lang="zh"))
        s = S.normalized(spec)
        try:
            payload, _, _ = self._cached_build(s, lod)
            stats = []
            refusals = []
            made = []
            report = None
            warnings = list(pr["warnings"])
            for lv in range(3):
                _, st, extra = self._cached_build(s, lv)
                stats.append({"lod": lv, **st})
                refusals.append(extra.get("refusal"))
                made.append(extra.get("made"))
                if lv == 0 and extra.get("report") is not None:
                    report = extra["report"]
                    warnings += [{"path": "import", **w} for w in extra.get("warnings") or []]
        except Exception as ex:  # noqa: BLE001 - whatever stops a build is said to the player
            en, zh = _why(ex)
            raise TrainsError(f"the model could not be built: {en}", f"无法生成模型：{zh}") from None
        limits = []
        for st, refusal in zip(stats, refusals):
            over = False
            if st["vertices"] > 1000000 or st["triangles"] * 3 > 3000000:
                limits.append(_pair(f"LOD{st['lod']} is over the add-on's limit of 1,000,000 vertices / 3,000,000 indices per model",
                                    f"LOD{st['lod']} 超过了附加组件每个模型 1,000,000 个顶点 / 3,000,000 个索引的上限"))
                over = True
            if st["parts"] > 4096:
                limits.append(_pair(f"LOD{st['lod']} has more than 4096 parts", f"LOD{st['lod']} 的零件超过 4096 个"))
                over = True
            if refusal and not over:
                limits.append(_refusal(st["lod"], refusal))
        for lv, how in enumerate(made):
            # A level made from LOD0 that is still well above what it was to come down to: the model does not give.
            if how and how["triangles"] > how["target"] * 1.25:
                warnings.append(_heavy(lv, how))
        budget = (15000, 8000, 2500)
        for st in stats:
            if st["triangles"] > budget[st["lod"]] * 2:
                warnings.append({"path": "", "en": f"LOD{st['lod']} has {st['triangles']:,} triangles; about {budget[st['lod']]:,} or fewer keeps hundreds of cars smooth",
                                 "zh": f"LOD{st['lod']} 有 {st['triangles']:,} 个三角形；控制在约 {budget[st['lod']]:,} 以内，几百节车同屏才流畅"})
        return {"mesh": payload, "stats": stats, "warnings": warnings, "limits": limits, "report": report,
                "length": s["length"], "width": s["width"], "height": s.get("height")}

    def texture(self, id=None) -> dict:
        """The picture of a texture a preview names ("textures"[k]["id"]), as the file an export writes: the page
        asks for each once and keeps it, so a preview made again for another colour brings no picture with it."""
        with self._lock:
            t = self._textures.get(id) if isinstance(id, str) else None
        if t is None:
            raise TrainsError("this texture is not kept any more: make the preview again", "这张贴图已经不在缓存里：请重新生成预览")
        return {"id": t.sha256, "mime": "image/png", "width": t.width, "height": t.height, "data": base64.b64encode(t.png).decode("ascii")}

    # ------------------------------------------------------------ the mod's sprite, and imports
    def unit_sprite(self, folder=None, unit_id=None) -> dict:
        """The pictures the game draws a unit with (mod.txt tex_base, tex_top, tex_decors): top views,
        the car's front at the left, tex_m_width metres across the whole picture (the car spans
        length / tex_m_width of it from the left), tex_m_height metres down it. Each picture once for
        each kind, at most MAX_SPRITE_LAYERS of them and MAX_SPRITE_TOTAL bytes: the rest are named
        in "skipped"; a name that leads to no picture (no such file inside the mod, one that cannot be
        read, not a PNG or JPEG, larger than MAX_SPRITE) is in "missing". Whatever goes wrong is a
        TrainsError (both languages): the page always has a sentence to show."""
        try:
            return self._unit_sprite(folder, unit_id)
        except TrainsError:
            raise
        except Exception as ex:  # noqa: BLE001 - a mod folder is data from anywhere
            en, zh = _why(ex)
            raise TrainsError(f"the unit's pictures could not be read: {en}", f"读不了该车辆的贴图：{zh}") from None

    def _unit_sprite(self, folder, unit_id) -> dict:
        if isinstance(folder, os.PathLike):
            folder = os.fspath(folder)
        if not isinstance(folder, str) or not folder.strip():
            raise TrainsError("no mod folder was given", "没有给出模组文件夹")
        if isinstance(unit_id, int) and not isinstance(unit_id, bool):
            unit_id = str(unit_id)
        if not isinstance(unit_id, str) or not unit_id:
            raise TrainsError("no unit id was given", "没有给出车辆 id")
        f = Path(self._path(folder, "the folder", "文件夹"))
        mt = f / "mod.txt"
        if not mt.is_file():
            raise TrainsError(f"{f} is not a mod folder (there is no mod.txt in it)", f"{f} 不是模组文件夹（里面没有 mod.txt）")
        try:
            listed = modcheck.read_mod_txt(mt)
        except OSError as ex:
            raise TrainsError(f"mod.txt cannot be read: {ex.strerror or ex}", f"读不了 mod.txt：{ex.strerror or ex}") from None
        if listed["too_large"]:
            raise TrainsError("mod.txt is larger than 4 MB: the add-on does not read it, so its units are not known here either",
                              "mod.txt 超过 4 MB：附加组件不会读它，所以这里也不知道其中的车辆")
        u = next((x for x in listed["units"] if x["id"] == unit_id), None)
        if u is None:
            shown = unit_id if len(unit_id) <= 80 else unit_id[:80] + "..."
            raise TrainsError(f"mod.txt has no [TrainUnit] with id={shown}", f"mod.txt 里没有 id={shown} 的 [TrainUnit]")
        layers, missing, skipped = [], [], []
        seen = set()
        total = looked = 0
        for kind, names in (("base", u["tex_base"]), ("top", u["tex_top"]), ("decor", u["tex_decors"])):
            for name in dict.fromkeys(names):   # (each name once)
                looked += 1
                if looked > 4 * MAX_SPRITE_LAYERS:
                    skipped.append(name)   # (a mod.txt naming hundreds: the rest are not even looked for)
                    if len(skipped) >= 4 * MAX_SPRITE_LAYERS:
                        break
                    continue
                path = _find_inside(f, name)
                if path is None:
                    if name not in missing:
                        missing.append(name)
                    continue
                key = (kind, _canon(path))
                if key in seen:
                    continue  # the same picture again draws nothing new
                seen.add(key)
                try:
                    size = path.stat().st_size
                    if size > MAX_SPRITE:
                        missing.append(name)
                        continue
                    if len(layers) >= MAX_SPRITE_LAYERS or total + size > MAX_SPRITE_TOTAL:
                        skipped.append(name)
                        continue
                    data = path.read_bytes()
                except OSError:
                    missing.append(name)
                    continue
                mime, w, h = _image_info(data)
                if not mime:
                    missing.append(name)
                    continue
                total += len(data)
                layers.append({"kind": kind, "name": name, "mime": mime, "w": w, "h": h, "data": base64.b64encode(data).decode("ascii")})
        return {"unit_id": u["id"], "length": u["length"], "width": u["width"], "tex_m_width": u["tex_m_width"], "tex_m_height": u["tex_m_height"],
                "layers": layers, "missing": missing, "skipped": skipped}

    def import_glb(self, path, unit_id=None, label=None, kind=None, length=None, width=None) -> dict:
        """A new spec whose model is the GLB at `path` (its materials ready to change), and what the
        importer noticed. Lower LODs are made from it until GLBs of their own are chosen."""
        from trainmodel import glbimport
        p = Path(self._path(path, "the file", "文件"))
        if not p.is_file():
            raise TrainsError(f"{p} cannot be found", f"找不到 {p}")
        uid = str(unit_id or re.sub(r"[^A-Za-z0-9_]", "_", p.stem.replace("_lod0", "")) or "my_model")
        try:
            out = glbimport.load(str(p), uid, 1, False, (0, 0, 0))
            mats_ = glbimport.materials_of(str(p), uid)
        except glbimport.GlbError as ex:
            raise TrainsError(f"{p.name}: {ex}", f"{p.name}：{ex.zh or ex}") from None
        rep = glbimport.report(out)
        if rep["box"] is None:
            raise TrainsError(f"{p.name}: there is nothing to draw in it (no mesh with triangles in its scene)",
                              f"{p.name}：里面没有可画的东西（场景里没有带三角形的网格）")
        box = rep["box"]

        def size(given, measured, lo, hi):
            try:
                v = float(given) if given not in (None, "") else 0.0
            except (TypeError, ValueError):
                v = 0.0
            # (measured from the file when not given: within what a spec may have, so the spec is a valid one)
            return v if v > 0 and v == v and v != float("inf") else round(min(hi, max(lo, measured)), 3)
        L = size(length, box["max"][0] - box["min"][0], 0.1, 60.0)
        W = size(width, box["max"][2] - box["min"][2], 0.1, 4.5)
        spec = {"format": "nimby3d-train", "version": 1, "unit_id": uid, "label": label or p.stem,
                "kind": kind if kind in S.KINDS else "coach", "length": L, "width": W, "height": round(min(100.0, max(0.01, box["max"][1])), 3),
                "body": {"style": "import"},
                "import": {"lods": [str(p), None, None], "scale": 1, "turn": False, "offset": [0, 0, 0],
                           "lod1_drop_below": 0.10, "lod2_drop_below": 0.35, "lod2_drop_interior": True},
                "interior": {"level": "detailed", "layout": "none"},
                "materials": mats_,
                "meta": {"generator": "Nimby3D train editor (imported)", "asset_version": "1.0.0", "dimension_source": "mod.txt length and width; geometry from " + p.name}}
        warnings = out.warnings + glbimport.check(out, L if length else None, W if width else None)
        return {"spec": spec, "report": rep, "warnings": warnings}

    def save_spec(self, spec, path) -> dict:
        if not isinstance(spec, dict):
            raise TrainsError("a spec must be a JSON object", "规格须为 JSON 对象")
        p = Path(self._path(path, "the file", "文件"))
        if p.suffix.lower() != ".json":
            p = p.with_name(p.name + SPEC_SUFFIX)
        if not p.parent.is_dir():
            raise TrainsError(f"the folder {p.parent} does not exist", f"文件夹 {p.parent} 不存在")
        try:
            data = (json.dumps(_relative_imports(spec, p.parent), indent=1, ensure_ascii=False) + "\n").encode("utf-8")
            _write_atomic(p, data)
        except OSError as ex:
            raise TrainsError(f"{p} cannot be written: {ex.strerror or ex}", f"写不了 {p}：{ex.strerror or ex}") from None
        except ValueError as ex:
            raise TrainsError(f"the spec cannot be saved as JSON: {ex}", f"规格无法存为 JSON：{ex}") from None
        self._log(f"train editor: saved the spec of {spec.get('unit_id')} to {p}")
        return {"path": str(p), "bytes": len(data)}

    def load_spec(self, path) -> dict:
        p = Path(self._path(path, "the file", "文件"))
        try:
            if p.stat().st_size > MAX_SPEC_FILE:
                raise TrainsError(f"{p.name} is larger than 2 MB: not a train spec", f"{p.name} 超过 2 MB：不是列车规格文件")
            spec = json.loads(p.read_text("utf-8-sig"))
        except OSError as ex:
            raise TrainsError(f"{p} cannot be read: {ex.strerror or ex}", f"读不了 {p}：{ex.strerror or ex}") from None
        except RecursionError:
            raise TrainsError(f"{p.name} is not a train spec (it is nested too deeply)", f"{p.name} 不是列车规格文件（嵌套太深）") from None
        except ValueError as ex:
            raise TrainsError(f"{p.name} is not JSON: {ex}", f"{p.name} 不是 JSON：{ex}") from None
        if not isinstance(spec, dict) or spec.get("format", "nimby3d-train") != "nimby3d-train" or "unit_id" not in spec:
            raise TrainsError(f"{p.name} is not a train spec (it needs \"format\": \"nimby3d-train\" and a unit_id)",
                              f"{p.name} 不是列车规格文件（需要 \"format\": \"nimby3d-train\" 和 unit_id）")
        notes = []
        if p.parent.name.lower() == "nimby3d" and (p.parent.parent / "mod.txt").is_file():
            spec, notes = _mod_imports(spec, p.parent)   # it came with a mod
        else:
            spec = _absolute_imports(spec, p.parent)
        v = self.validate(spec)
        v["warnings"] = v["warnings"] + [{"path": "import.lods", **n} for n in notes]
        return {"path": str(p), "spec": spec, **v}

    # ------------------------------------------------------------ mods
    def list_mods(self) -> dict:
        """Every mod with train units or a nimby3d folder. A mod that cannot be read is listed all the
        same ("unreadable": true, "problem": {"en", "zh"}, no units): one bad folder never hides the others."""
        mods = []
        seen = set()

        def add(folder: Path):
            key = _canon(folder)
            if key in seen:
                return
            seen.add(key)
            try:
                info = self._mod_info(folder)
            except Exception as ex:  # noqa: BLE001 - whatever is wrong with one mod, the list still comes back
                self._log(f"train editor: {folder} could not be read ({type(ex).__name__}: {ex})")
                mods.append(self._unreadable(folder, ex))
                return
            if info and (info["units"] or info["nimby3d"]):
                mods.append(info)

        def folders(root: Path) -> list:
            try:
                return [d for d in sorted(root.iterdir()) if d.is_dir()]
            except OSError:
                return []
        local = self._local_dir()
        if local and local.is_dir():
            for d in folders(local):
                add(d)
        for w in self._workshop_dirs():
            if w.is_dir():
                for d in folders(w):
                    add(d)
        g = self._game_dir()
        if g and (g / "resources" / "trains" / "mod.txt").is_file():
            add(g / "resources" / "trains")
        order = {"local": 0, "other": 1, "workshop": 2, "game": 3, "game_other": 4}
        mods.sort(key=lambda m: (order.get(m["source"], 9), m["name"].lower()))
        return {"mods": mods, "local_dir": str(local) if local else None, "workshop_dirs": [str(w) for w in self._workshop_dirs()],
                "game_dir": str(g) if g else None, "addon_scans_local_mods": ADDON_SCANS_LOCAL_MODS}

    def mod_info(self, folder) -> dict:
        f = Path(self._path(folder, "the folder", "文件夹"))
        try:
            info = self._mod_info(f) if f.is_dir() else None
        except OSError as ex:
            raise TrainsError(f"{f}\\mod.txt cannot be read: {ex.strerror or ex}", f"读不了 {f}\\mod.txt：{ex.strerror or ex}") from None
        if info is None:
            raise TrainsError(f"{f} is not a mod folder (there is no mod.txt in it)", f"{f} 不是模组文件夹（里面没有 mod.txt）")
        return info

    def read_mod_models(self, folder) -> dict:
        """The mod, its manifest, the check, and the specs stored in it. A stored spec's GLBs are the
        plain files of the mod's nimby3d folder it names and nothing else (what it named otherwise is
        taken out and said in that spec's "warnings": [{"en", "zh"}])."""
        f = Path(self._path(folder, "the folder", "文件夹"))
        info = self.mod_info(f)
        v = self.validate_mod(f)
        specs = []
        nd = f / "nimby3d"
        if nd.is_dir():
            for sp in sorted(nd.glob("*" + SPEC_SUFFIX))[:MAX_MOD_SPECS]:
                try:
                    if sp.stat().st_size > MAX_SPEC_FILE:
                        continue
                    doc = json.loads(sp.read_text("utf-8"))
                except (OSError, ValueError, RecursionError):
                    continue
                if isinstance(doc, dict) and doc.get("format") == "nimby3d-train":
                    spec, notes = _mod_imports(doc, nd)
                    specs.append({"file": sp.name, "unit_id": doc.get("unit_id"), "spec": spec, "warnings": notes})
        manifest = None
        with contextlib.suppress(OSError, ValueError, RecursionError):
            if (nd / "manifest.json").stat().st_size <= MAX_MANIFEST_PEEK:
                manifest = json.loads((nd / "manifest.json").read_text("utf-8-sig"))
        return {"mod": info, "manifest": manifest, "check": v, "specs": specs}

    def validate_mod(self, folder) -> dict:
        """The mod folder checked as the add-on would read it, and what else stands in the way.
        "valid": the add-on would use at least one model of this manifest; "loads": and it looks here."""
        return self._validate_mod(Path(self._path(folder, "the folder", "文件夹")))

    def _validate_mod(self, f: Path) -> dict:
        if not f.is_dir():
            raise TrainsError(f"{f} is not a folder", f"{f} 不是文件夹")
        where = self._classify(f)
        problems, warnings = [], []
        units = []
        if (f / "mod.txt").is_file():
            try:
                parsed = modcheck.read_mod_txt(f / "mod.txt")
            except OSError as ex:
                problems.append(_pair(f"mod.txt cannot be read: {ex.strerror or ex}", f"读不了 mod.txt：{ex.strerror or ex}"))
            else:
                units = parsed["units"]
                if parsed["too_large"]:
                    problems.append(_pair("mod.txt is larger than 4 MB: the add-on does not read it, so it knows no unit of this mod",
                                          "mod.txt 超过 4 MB：附加组件不会读它，所以不认识这个模组的任何车辆"))
                left = parsed["left_out"]
                if left["units"]:
                    warnings.append(_pair(f"mod.txt: the add-on leaves out {left['units']} [TrainUnit]s (an id longer than {MAX_UNIT_ID} bytes, or more than "
                                          f"{modcheck.MAX_LIST_UNITS} units in one mod.txt): no model is drawn for them",
                                          f"mod.txt：附加组件会略过 {left['units']} 个 [TrainUnit]（id 超过 {MAX_UNIT_ID} 字节，或一个 mod.txt 里的车辆超过 "
                                          f"{modcheck.MAX_LIST_UNITS} 个）：它们不会用上模型"))
                if left["compositions"]:
                    warnings.append(_pair(f"mod.txt: the add-on leaves out {left['compositions']} composition(s) (more than {modcheck.MAX_COMPOSITION_ENTRIES} "
                                          f"units in order, or more than {modcheck.MAX_COMPOSITION_COUNT} of one unit): the cars of those trains are told apart "
                                          "by their units alone",
                                          f"mod.txt：附加组件会略过 {left['compositions']} 个编组（依次排列的车辆超过 {modcheck.MAX_COMPOSITION_ENTRIES} 个，"
                                          f"或同一种车辆超过 {modcheck.MAX_COMPOSITION_COUNT} 节）：这些列车的车厢只能按车辆本身来辨认"))
        else:
            problems.append({"en": "there is no mod.txt in this folder: it is not a mod", "zh": "此文件夹里没有 mod.txt：不是模组"})
        check = modcheck.check_manifest(f, where["mod_id"])
        if not check["found"]:
            problems.append({"en": "there is no nimby3d\\manifest.json in this mod", "zh": "此模组没有 nimby3d\\manifest.json"})
        for p in check["problems"]:
            problems.append({"en": p, "zh": _zh_problem(p)})
        for p in check["warnings"]:
            # (entries the add-on passes over while it uses the others)
            warnings.append({"en": p, "zh": _zh_problem(p)})
        ids = {u["id"] for u in units}
        for mdl in check["models"]:
            if mdl["unit_id"] and mdl["unit_id"] not in ids and units:
                warnings.append({"en": f"{mdl['unit_id']}: mod.txt has no [TrainUnit] with this id, so no vehicle uses this model "
                                       "(ids must match exactly, upper and lower case too)",
                                 "zh": f"{mdl['unit_id']}：mod.txt 里没有这个 id 的 [TrainUnit]，没有车辆会用这个模型（id 须完全一致，包括大小写）"})
            if mdl["used"] and mdl["unit_id"] in ids:
                u = next(u for u in units if u["id"] == mdl["unit_id"])
                if mdl["length_m"] and u["length"] and abs(mdl["length_m"] - u["length"]) > .05:
                    warnings.append({"en": f"{mdl['unit_id']}: the model is {mdl['length_m']} m long but mod.txt says {u['length']} m",
                                     "zh": f"{mdl['unit_id']}：模型长 {mdl['length_m']} 米，但 mod.txt 写的是 {u['length']} 米"})
        why_not = where["why_not"]
        if _is_reparse(f):
            warnings.append({"en": "this mod folder is a junction or link: the add-on skips such local mod folders; make it a real folder",
                             "zh": "这个本地模组文件夹是链接（junction）：附加组件会跳过这种文件夹；请改成真正的文件夹"})
        if why_not == "dot":
            warnings.append({"en": "this folder's name starts with a dot: the add-on passes over such folders; rename it",
                             "zh": "这个文件夹的名字以点开头：附加组件会跳过这种文件夹；请改名"})
        elif why_not == "named":
            warnings.append({"en": "a folder of the Steam Workshop has this folder's name: the add-on knows a mod by its folder's name and reads the "
                                   "Workshop's first, so it does not read this local mod at all (give the folder a name of its own, and export again "
                                   "so that the manifest names it)",
                             "zh": "创意工坊里有同名的文件夹：附加组件按文件夹名识别模组，并且先读创意工坊的，所以完全不会读这个本地模组"
                                   "（请给文件夹起一个自己的名字，然后重新导出，让 manifest 写上新名字）"})
        elif why_not == "nested":
            warnings.append({"en": "this folder lies inside a Workshop item but is not the item's own folder: the add-on only reads "
                                   "<item>\\nimby3d\\manifest.json, so it does not look here",
                             "zh": "这个文件夹在某个创意工坊物品里面，但不是物品自己的文件夹：附加组件只读 <物品>\\nimby3d\\manifest.json，不会在这里找模型"})
        elif why_not == "unread":
            warnings.append({"en": "this is a local mod: the current nimby3d add-on reads models only from Workshop items and the game's "
                                   "own trains, so it does not load these yet",
                             "zh": "这是本地模组：当前的 nimby3d 附加组件只从创意工坊物品和游戏自带列车读取模型，暂时不会加载这些"})
        elif why_not == "elsewhere":
            warnings.append({"en": "this folder is neither a Workshop item nor in the local mods folder: the add-on does not look here",
                             "zh": "此文件夹既不是创意工坊物品，也不在本地模组文件夹里：附加组件不会在这里找模型"})
        used = [m for m in check["models"] if m["used"]]
        valid = bool(used) and not problems and check["used"]
        return {"folder": str(f), "location": where["location"], "mod_id": where["mod_id"], "expected_source": where["expected_source"],
                "scanned_by_addon": where["scanned"], "valid": valid, "loads": valid and where["scanned"],
                "problems": problems, "warnings": warnings, "log_lines": check["notes"], "models": check["models"],
                "source_workshop_id": check["source_workshop_id"], "units": [u["id"] for u in units]}

    # ------------------------------------------------------------ export
    def export(self, spec_or_specs, mod_folder, source_workshop_id=None, glb=False, allow_protected=False, include_spec=True,
               include_sources=False) -> dict:
        """Write the models of one spec (or a list) into <mod_folder>/nimby3d/ and merge the manifest.
        include_spec: each spec goes along as <unit>.train.json. include_sources: an imported model's
        GLB files go along (as <unit>_source_lod<n>.glb). Either way a GLB that already lies in the
        mod's nimby3d folder stays there and the stored spec goes on naming it, and a copy made by an
        earlier export is kept in step with the file the model is made from (it is only taken away,
        into the backup, when nothing names it any more: the level is no longer made from a file
        outside the mod).
        Refused, with nothing written, when a level of detail made would not load in the game."""
        specs = spec_or_specs if isinstance(spec_or_specs, list) else [spec_or_specs]
        if not specs:
            raise TrainsError("nothing to export: no spec given", "没有可导出的内容：没有给出规格")
        if not mod_folder:
            raise TrainsError("choose the mod folder to export into", "请选择要导出到的模组文件夹")
        self._path(mod_folder, "the mod folder", "模组文件夹")
        try:
            mod = Path(str(mod_folder)).resolve(strict=True)
        except (OSError, ValueError):
            raise TrainsError(f"the mod folder {mod_folder} does not exist", f"模组文件夹 {mod_folder} 不存在") from None
        if not mod.is_dir() or not (mod / "mod.txt").is_file():
            raise TrainsError(f"{mod} is not a mod folder: there is no mod.txt in it", f"{mod} 不是模组文件夹：里面没有 mod.txt")
        where = self._classify(mod)
        if where["protected"] and not allow_protected:
            en, zh = {"workshop": ("a Steam Workshop item's folder", "Steam 创意工坊物品的文件夹"),
                      "game": ("the game's own folder", "游戏自己的文件夹"),
                      "game_other": ("the game's own folder", "游戏自己的文件夹")}[where["location"]]
            if where["why_not"] == "nested":
                en, zh = "a folder inside a Steam Workshop item", "Steam 创意工坊物品里面的文件夹"
            raise TrainsError(f"{mod} is {en}: files added there can be deleted or replaced by Steam when it updates. "
                              "Export into your own mod instead, or confirm that you want to write here.",
                              f"{mod} 是{zh}：Steam 更新时可能删掉或覆盖加进去的文件。请导出到你自己的模组，或确认要写到这里。")
        target = mod / "nimby3d"
        if (target.exists() or target.is_symlink()) and not _plain_folder(mod, "nimby3d"):
            raise TrainsError(f"{target} is not a plain folder (a link or a file): nothing was written",
                              f"{target} 不是普通文件夹（是链接或文件）：什么都没有写入")
        checked = []
        unit_ids = set()
        for sp in specs:
            pr = S.validate(sp)
            if pr["errors"]:
                uid = sp.get("unit_id") if isinstance(sp, dict) else "?"
                raise TrainsError(f"the spec of {uid} has errors: " + _messages(pr["errors"]), f"{uid} 的规格有错误：" + _messages(pr["errors"], lang="zh"))
            if sp["unit_id"] in unit_ids:
                raise TrainsError(f"two specs are for the same unit {sp['unit_id']}", f"有两份规格是同一个车辆 {sp['unit_id']} 的")
            unit_ids.add(sp["unit_id"])
            checked.append((sp, S.normalized(sp)))
        source = str(source_workshop_id).strip() if source_workshop_id not in (None, "") else where["expected_source"]
        # one export at a time: the manifest read, merged and written back belongs to one of them
        with self._export_lock:
            return self._export(mod, target, where, checked, unit_ids, source, bool(glb), bool(include_spec), bool(include_sources))

    def _export(self, mod, target, where, checked, unit_ids, source, glb, include_spec, include_sources) -> dict:
        warnings = []
        if source != where["expected_source"]:
            warnings.append(_pair(f"source_workshop_id is {source!r} but the add-on expects {where['expected_source']!r} for this folder: "
                                  "it will not use these models",
                                  f"source_workshop_id 是 {source!r}，但附加组件对这个文件夹要求的是 {where['expected_source']!r}：它不会使用这些模型"))
        try:
            listed_units = modcheck.read_mod_txt(mod / "mod.txt")
        except OSError as ex:
            raise TrainsError(f"{mod}\\mod.txt cannot be read: {ex.strerror or ex}", f"读不了 {mod}\\mod.txt：{ex.strerror or ex}") from None
        mod_units = {u["id"] for u in listed_units["units"]}
        if listed_units["too_large"]:
            warnings.append(_pair("mod.txt is larger than 4 MB: the add-on does not read it, so no vehicle will use these models",
                                  "mod.txt 超过 4 MB：附加组件不会读它，所以没有车辆会用这些模型"))
        for sp, _ in checked:
            if sp["unit_id"] not in mod_units and not listed_units["too_large"]:
                warnings.append(_pair(f"{sp['unit_id']}: mod.txt has no [TrainUnit] with this id: no vehicle will use this model",
                                      f"{sp['unit_id']}：mod.txt 里没有这个 id 的 [TrainUnit]：没有车辆会用这个模型"))
        # the manifest that is there, and whose models stay
        old_doc, old_raw = None, None
        man_path = target / "manifest.json"
        if man_path.is_file():
            try:
                old_raw = man_path.read_bytes()
            except OSError as ex:
                raise TrainsError(f"{man_path} cannot be read: {ex.strerror or ex}", f"读不了 {man_path}：{ex.strerror or ex}") from None
            with contextlib.suppress(ValueError, RecursionError):
                old_doc = json.loads(old_raw.decode("utf-8-sig"))
            if not isinstance(old_doc, dict):
                warnings.append(_pair("the old manifest.json could not be read as JSON: it was replaced (a copy is in the backup)",
                                      "旧的 manifest.json 无法按 JSON 读取：已被替换（备份里有一份）"))
                old_doc = None
        doc = dict(old_doc) if old_doc else {}
        listed = doc.get("models")
        old_models = [m for m in (listed if isinstance(listed, list) else []) if isinstance(m, dict)]
        replaced = [m for m in old_models if _unit_of(m) in unit_ids]
        kept = [m for m in old_models if _unit_of(m) not in unit_ids]
        taken = {n.lower() for m in kept for n in _named(m)}   # files of the models that stay
        # what to write
        stems = set()
        files: dict[str, bytes] = {}
        entries = []
        keep = set()   # (lower case) files of the folder that the specs exported name: they stay
        for sp, norm in checked:
            uid = sp["unit_id"]
            stem = file_stem(uid)
            # (Windows takes Car_lod0.gov and car_lod0.gov for one file: never the name of another unit's)
            while stem.lower() in stems or taken & _own_names(stem):
                stem += "_"
            stems.add(stem.lower())
            try:
                out = generate(norm, glb=glb, stem=stem)
            except Exception as ex:  # noqa: BLE001 - whatever stops a build is said to the player
                en, zh = _why(ex)
                raise TrainsError(f"the model of {uid} could not be built: {en}", f"无法生成 {uid} 的模型：{zh}") from None
            for st in out["stats"]:
                if st["vertices"] > 1000000 or st["triangles"] * 3 > 3000000 or st["parts"] > 4096:
                    raise TrainsError(f"{uid} LOD{st['lod']} is over the add-on's limits (1,000,000 vertices, 3,000,000 indices, 4096 parts)",
                                      f"{uid} 的 LOD{st['lod']} 超过了附加组件的上限（1,000,000 个顶点、3,000,000 个索引、4096 个零件）")
            # read back what was made as the add-on will: a model it would refuse never replaces one that works
            refused = [_refusal(lod, reason) for lod, reason in addon_refusals(out)]
            if refused:
                raise TrainsError(f"the model of {uid} would not load in the game, so nothing was written: " + "; ".join(r["en"] for r in refused),
                                  f"{uid} 的模型在游戏里加载不了，所以什么都没有写入：" + "；".join(r["zh"] for r in refused))
            for en, zh in out.get("texture_notes") or ():
                warnings.append(_pair(f"{uid}: {en}", f"{uid}：{zh}"))
            for name in out.get("textures") or ():
                # (a texture file is named by what it holds: one that is there already is the same picture, and is
                # neither written again nor put into the backup)
                data = out["files"][name]
                with contextlib.suppress(OSError):
                    there = target / name
                    if there.is_file() and there.stat().st_size == len(data) and there.read_bytes() == data:
                        del out["files"][name]
                        keep.add(name.lower())
            files.update(out["files"])
            entry = out["entry"]
            imp = _import_paths(sp)
            names = {}       # lod -> what the stored spec calls that level's GLB
            sources = []     # the unit's GLB files that are (or will be) in the folder
            elsewhere = []
            for i, f in enumerate(imp["lods"] if imp is not None else []):
                if not isinstance(f, str) or not f:
                    continue
                src = Path(f)
                copy_name = f"{stem}_source_lod{i}.glb"
                had_copy = (target / copy_name).is_file()
                if _canon(src.parent) == _canon(target) and plain_name(src.name):
                    name = src.name   # it lies in the mod's nimby3d folder already: it stays, under its own name
                elif include_sources or had_copy:
                    # The mod carries this unit's GLBs (or is to): its copy is kept in step with the file
                    # the model was made from, ticked or not. A copy the stored spec names is never taken
                    # away while the model is still made from that file, nor left to differ from it.
                    try:
                        data = src.read_bytes()
                        same = had_copy and (target / copy_name).stat().st_size == len(data) and (target / copy_name).read_bytes() == data
                    except OSError as ex:
                        raise TrainsError(f"{f} cannot be read: {ex.strerror or ex}", f"读不了 {f}：{ex.strerror or ex}") from None
                    if not same:
                        files[copy_name] = data
                        if len(data) > 50 << 20:
                            warnings.append(_pair(f"{copy_name} is {len(data) >> 20} MB: the mod gets that much bigger",
                                                  f"{copy_name} 有 {len(data) >> 20} MB：模组会大这么多"))
                    name = copy_name
                else:
                    name = src.name   # never a path of this computer in a mod: the GLB's own name
                names[i] = name
                if name in files or (plain_name(name) and (target / name).is_file()):
                    sources.append(name)
                else:
                    elsewhere.append(name)
            if sources:
                entry["sources"] = list(dict.fromkeys(sources))
            # (what the stored spec names stays, and so does what the manifest lists for the unit)
            keep |= {n.lower() for n in names.values()}
            if include_spec:
                name = stem + SPEC_SUFFIX
                stored = _relative_imports(sp, target, names) if imp is not None else sp
                files[name] = (json.dumps(stored, indent=1, ensure_ascii=False) + "\n").encode("utf-8")
                entry["spec"] = name
                if elsewhere:
                    listed_ = ", ".join(dict.fromkeys(elsewhere))
                    warnings.append(_pair(f"{uid}: the spec stored in the mod names {listed_}, which is not in the mod: export with the source "
                                          "files included to be able to open this model from the mod later",
                                          f"{uid}：存进模组的规格引用了 {listed_}，但它不在模组里：导出时勾选“包含源文件”，以后才能从模组里打开这个模型"))
            entry["generator"] = f"{GENERATOR} {GENERATOR_VERSION}"
            entries.append(entry)
        for name in files:
            if not plain_name(name) or name.lower() == "manifest.json":
                raise TrainsError(f"refusing to write {name!r}: not a plain file name", f"拒绝写入 {name!r}：不是普通文件名")
        # the manifest, merged
        if old_doc and old_doc.get("source_workshop_id") not in (None, source) and kept:
            warnings.append(_pair(f"the manifest named source_workshop_id {old_doc.get('source_workshop_id')!r}; it now names {source!r} "
                                  f"for all {len(kept) + len(entries)} models in it",
                                  f"manifest 原来的 source_workshop_id 是 {old_doc.get('source_workshop_id')!r}；现在其中全部 "
                                  f"{len(kept) + len(entries)} 个模型都改为 {source!r}"))
        new_models = []
        placed = set()
        for m in old_models:
            u = _unit_of(m)
            if u in unit_ids:
                if u not in placed:
                    new_models.append(next(e for e in entries if e["unit_id"] == u))
                    placed.add(u)
            else:
                new_models.append(m)
        new_models += [e for e in entries if e["unit_id"] not in placed]
        merged = {"schema": 2, "native_format": "GOV2", "source_workshop_id": source}
        for k, v in doc.items():
            if k not in ("schema", "native_format", "source_workshop_id", "models"):
                merged[k] = v
        merged.setdefault("units", "metres")
        merged.setdefault("axes", {"front": "+X", "up": "+Y", "right": "+Z"})
        merged.setdefault("origin", "vehicle centre X/Z, rail head Y=0")
        merged["editor"] = {"generator": f"{GENERATOR} {GENERATOR_VERSION}", "updated": time.strftime("%Y-%m-%dT%H:%M:%S")}
        merged["models"] = new_models
        try:
            manifest_bytes = json.dumps(merged, indent=2, ensure_ascii=False).encode("utf-8")
            modcheck.addon_json(manifest_bytes)   # (what the old manifest brought along must be readable by the add-on too)
        except (ValueError, RecursionError) as ex:
            raise TrainsError(f"the manifest.json merged from the old one would not be read by the add-on ({ex}): nothing was written. "
                              "Put the old nimby3d\\manifest.json right, or move it away, and export again.",
                              f"与旧文件合并后的 manifest.json 附加组件读不了（{ex}）：什么都没有写入。请修好或移走旧的 nimby3d\\manifest.json 再导出。") from None
        # the add-on reads the first 512 models of a manifest, and no manifest larger than 1 MB
        most = modcheck.MAX_MANIFEST_MODELS
        late = [e["unit_id"] for k, e in enumerate(new_models) if k >= most and any(e is x for x in entries)]
        if late:
            names_ = ", ".join(late[:5]) + (" ..." if len(late) > 5 else "")
            raise TrainsError(f"the manifest would name {len(new_models)} models: the add-on reads the first {most} of a manifest only, and {names_} "
                              "would come after them. Nothing was written. Put these models into a mod with fewer models.",
                              f"manifest 里会有 {len(new_models)} 个模型：附加组件只读一个 manifest 的前 {most} 个，而 {names_} 会排在它们之后。"
                              "什么都没有写入。请把这些模型放进模型较少的模组。")
        if len(manifest_bytes) > modcheck.MAX_MANIFEST:
            raise TrainsError(f"the manifest.json of this mod would be {len(manifest_bytes):,} bytes with its {len(new_models)} models: the add-on reads "
                              "no manifest larger than 1 MB (1,048,576 bytes) and would use no model of the mod. Nothing was written. "
                              "Put fewer models into one mod.",
                              f"这个模组的 manifest.json 会有 {len(manifest_bytes):,} 字节（{len(new_models)} 个模型）：附加组件不读超过 1 MB"
                              "（1,048,576 字节）的 manifest，那样模组里的模型一个都不会用。什么都没有写入。请减少一个模组里的模型数量。")
        # Old files of the replaced models that nothing names any more. Only names of this exporter's
        # own making for that unit are ever removed, whatever the old manifest lists: never the
        # manifest, never a file written now, never one a kept model, the specs exported or a spec
        # that stays in the folder name (all compared as Windows compares file names).
        written = {n.lower() for n in files}
        still = taken | keep | written | {"manifest.json"} | {n.lower() for e in entries for n in _named(e)}

        def going():
            out, seen = [], set(still)
            for m in replaced:
                own = _own_pattern(m["unit_id"])
                for n in _named(m):
                    # (a texture file belongs to whichever models name it: it goes when the last of them does)
                    if plain_name(n) and (own.match(n) or _OWN_TEXTURE.match(n)) and n.lower() not in seen:
                        out.append(n)
                        seen.add(n.lower())
            return out
        candidates = going()
        if any(n.lower().endswith(".glb") for n in candidates):
            # (a GLB may be what a spec file left in the folder is made from, listed in the manifest or not)
            leaving = {n.lower() for n in candidates}
            with contextlib.suppress(OSError):
                for spec_file in sorted(target.glob("*" + SPEC_SUFFIX))[:MAX_MOD_SPECS]:
                    if spec_file.name.lower() not in written and spec_file.name.lower() not in leaving:
                        still |= _spec_glbs(spec_file)
            candidates = going()
        stale = [n for n in candidates if (target / n).is_file()]
        return self._commit(mod, target, files, manifest_bytes, stale, old_raw, source, where, warnings, entries)

    def _commit(self, mod, target, files, manifest_bytes, stale, old_raw, source, where, warnings, entries) -> dict:
        overwritten = [n for n in files if (target / n).is_file()]
        backup_dir = None
        try:
            if overwritten or stale or old_raw is not None:
                stamp = time.strftime("%Y%m%d-%H%M%S")
                safe = "".join(ch if ch.isalnum() or ch in "-_." else "_" for ch in mod.name)[:60]
                backup_dir = self._state_dir() / "train_backups" / f"{stamp}_{safe}"
                k = 1
                while backup_dir.exists():
                    k += 1
                    backup_dir = self._state_dir() / "train_backups" / f"{stamp}_{safe}_{k}"
                (backup_dir / "nimby3d").mkdir(parents=True)
                record = {"mod_folder": str(mod), "time": stamp, "files": {}}
                for n in sorted(set(overwritten) | set(stale) | ({"manifest.json"} if old_raw is not None else set())):
                    src = target / n
                    if src.is_file():
                        shutil.copy2(src, backup_dir / "nimby3d" / n)
                        record["files"][n] = _sha((backup_dir / "nimby3d" / n).read_bytes())
                (backup_dir / "backup.json").write_text(json.dumps(record, indent=1, ensure_ascii=False), "utf-8")
            created_dir = not target.exists()
            target.mkdir(exist_ok=True)
        except OSError as ex:
            raise TrainsError(f"the backup could not be made, so nothing was written: {ex.strerror or ex}",
                              f"无法备份，所以什么都没有写入：{ex.strerror or ex}") from None
        if not _plain_folder(mod, "nimby3d"):
            raise TrainsError(f"{target} is not a plain folder: nothing was written", f"{target} 不是普通文件夹：什么都没有写入")
        written, created = [], []
        try:
            for n, data in files.items():
                path = target / n
                if _canon(path.parent) != _canon(target):
                    raise TrainsError(f"refusing to write outside {target}: {n}", f"拒绝写到 {target} 之外：{n}")
                existed = path.exists()
                _write_atomic(path, data)
                if not existed:
                    created.append(n)
                if _sha(path.read_bytes()) != _sha(data):
                    raise TrainsError(f"{n} did not read back as written", f"{n} 写入后读回的内容不一致")
                written.append({"name": n, "bytes": len(data), "sha256": _sha(data)})
            existed = (target / "manifest.json").exists()
            _write_atomic(target / "manifest.json", manifest_bytes)
            if not existed:
                created.append("manifest.json")
            written.append({"name": "manifest.json", "bytes": len(manifest_bytes), "sha256": _sha(manifest_bytes)})
        except Exception as ex:
            # put back what was there, take away what this export added (only names it wrote)
            for n in created:
                with contextlib.suppress(OSError):
                    (target / n).unlink()
            if backup_dir is not None:
                for f in (backup_dir / "nimby3d").iterdir():
                    with contextlib.suppress(OSError):
                        shutil.copy2(f, target / f.name)
            if created_dir:
                with contextlib.suppress(OSError):
                    target.rmdir()
            if isinstance(ex, OSError):
                raise TrainsError(f"writing into {target} failed ({ex.strerror or ex}): the folder was put back as it was",
                                  f"写入 {target} 失败（{ex.strerror or ex}）：文件夹已恢复原状") from None
            raise
        removed = []
        names_written = {w["name"].lower() for w in written}
        for n in stale:
            if n.lower() in names_written:
                continue
            with contextlib.suppress(OSError):
                (target / n).unlink()
                removed.append(n)
        try:
            check = self._validate_mod(mod)
        except Exception as ex:  # noqa: BLE001 - the files are written: say so, and that the check could not be made
            en, zh = f"the check after writing could not be made ({type(ex).__name__}: {ex})", f"写入后的检查没能完成（{type(ex).__name__}: {ex}）"
            check = {"folder": str(mod), "location": where["location"], "mod_id": where["mod_id"], "expected_source": where["expected_source"],
                     "scanned_by_addon": where["scanned"], "valid": False, "loads": False, "problems": [_pair(en, zh)], "warnings": [],
                     "log_lines": [], "models": [], "source_workshop_id": source, "units": []}
        with contextlib.suppress(Exception):
            self._prune_backups()
        self._log(f"train editor: exported {', '.join(e['unit_id'] for e in entries)} into {target} "
                  f"({len(written)} files{', backup in ' + str(backup_dir) if backup_dir else ''})")
        return {"folder": str(mod), "nimby3d": str(target), "source_workshop_id": source, "location": where["location"],
                "written": written, "removed": removed, "backup": str(backup_dir) if backup_dir else None,
                "models": [{"unit_id": e["unit_id"], "triangles": [v["triangles"] for v in e["variants"]],
                            "textures": len({t["file"] for v in e["variants"] for t in v.get("textures") or ()})} for e in entries],
                "warnings": warnings, "check": check}

    def _prune_backups(self, keep: int = KEEP_BACKUPS) -> list:
        """Only the newest `keep` backup folders stay (their names begin with the time they were made).
        Only folders this exporter made are ever taken away: <state>/train_backups/<time>_<mod> with
        a backup.json in it. -> the names removed."""
        root = self._state_dir() / "train_backups"
        try:
            mine = sorted(d.name for d in root.iterdir()
                          if _BACKUP_NAME.match(d.name) and d.is_dir() and not _is_reparse(d) and (d / "backup.json").is_file())
        except OSError:
            return []
        gone = []
        for name in mine[:-keep] if keep > 0 else []:
            shutil.rmtree(root / name, ignore_errors=True)
            if not (root / name).exists():
                gone.append(name)
        return gone


def _unit_of(model: dict):
    """A manifest entry's unit id (None when it has none that is text)."""
    u = model.get("unit_id")
    return u if isinstance(u, str) else None


def _named(model: dict) -> list:
    """Every file name a manifest entry lists (its levels' meshes, GLBs, rigs and textures, its spec, its sources)."""
    out = []
    variants = model.get("variants")
    for v in variants if isinstance(variants, list) else []:
        if isinstance(v, dict):
            out += [v[k] for k in ("native_mesh", "glb", "rig") if isinstance(v.get(k), str)]
            textures = v.get("textures")
            out += [t["file"] for t in (textures if isinstance(textures, list) else []) if isinstance(t, dict) and isinstance(t.get("file"), str)]
    if isinstance(model.get("spec"), str):
        out.append(model["spec"])
    sources = model.get("sources")
    out += [n for n in (sources if isinstance(sources, list) else []) if isinstance(n, str)]
    return out


_OWN_TAILS = [f"_lod{n}{ext}" for n in range(3) for ext in (".gov", ".glb", ".rig.json")] + [SPEC_SUFFIX] + [f"_source_lod{n}.glb" for n in range(3)]
# a texture file of this exporter's making (trainmodel/images.py, file_name): named by what it holds, for no unit in particular
_OWN_TEXTURE = re.compile(r"tex_[0-9a-f]{24}\.png\Z", re.I)


def _own_names(stem: str) -> set:
    """(lower case) every file name this exporter makes from a stem."""
    return {(stem + tail).lower() for tail in _OWN_TAILS}


def _own_pattern(unit_id: str):
    """Matches the file names this exporter makes for a unit, whatever their case: its stem (with the
    underscores added when two units' names met), then _lod<n>.gov / .glb / .rig.json, .train.json or
    _source_lod<n>.glb. Nothing else is ever removed for that unit."""
    return re.compile(re.escape(file_stem(unit_id)) + r"_*(?:_lod[0-2]\.(?:gov|glb|rig\.json)|\.train\.json|_source_lod[0-2]\.glb)\Z", re.I)


def _spec_glbs(path: Path) -> set:
    """(lower case) the plain file names a spec file in a mod names as its GLBs."""
    out = set()
    with contextlib.suppress(OSError, ValueError, RecursionError):
        if path.stat().st_size <= MAX_SPEC_FILE:
            imp = _import_paths(json.loads(path.read_text("utf-8-sig")))
            for f in imp["lods"] if imp is not None else []:
                if isinstance(f, str) and plain_name(f):
                    out.add(f.lower())
    return out


def _import_paths(spec):
    imp = spec.get("import") if isinstance(spec, dict) and isinstance(spec.get("body"), dict) and spec["body"].get("style") == "import" else None
    return imp if isinstance(imp, dict) and isinstance(imp.get("lods"), list) else None


def _relative_imports(spec, folder: Path, names=None):
    """A copy whose GLB paths are relative to `folder` where they lie in it (or are replaced by
    `names`, lod -> file name); paths elsewhere stay as they are."""
    imp = _import_paths(spec)
    if imp is None:
        return spec
    out = copy.deepcopy(spec)
    lods = out["import"]["lods"]
    for i, f in enumerate(lods):
        if not isinstance(f, str):
            continue
        if names and i in names:
            lods[i] = names[i]
            continue
        if S.is_network_path(f):
            continue
        with contextlib.suppress(ValueError, OSError):
            rel = Path(f).resolve().relative_to(Path(folder).resolve())
            lods[i] = str(rel)
    return out


def _absolute_imports(spec, folder: Path):
    """A copy whose relative GLB paths are made absolute from `folder` (where the spec file is)."""
    imp = _import_paths(spec)
    if imp is None:
        return spec
    out = copy.deepcopy(spec)
    lods = out["import"]["lods"]
    for i, f in enumerate(lods):
        if isinstance(f, str) and f and not S.is_network_path(f) and not Path(f).is_absolute():
            lods[i] = str(Path(folder) / f)
    return out


def _mod_imports(spec, folder: Path):
    """A spec that came with a mod, its GLB names made paths: only plain file names, of files in the
    mod's nimby3d folder itself (`folder`). Whatever else it names (a path, a drive, another
    computer, a link) is taken out, and said: a mod must not make this program look anywhere else.
    -> (the spec, [{"en", "zh"}])"""
    imp = _import_paths(spec)
    if imp is None:
        return spec, []
    out = copy.deepcopy(spec)
    lods = out["import"]["lods"]
    notes = []
    for i, f in enumerate(lods):
        if not isinstance(f, str) or not f:
            continue
        if i < 3 and plain_name(f) and not _is_reparse(Path(folder) / f):
            lods[i] = str(Path(folder) / f)
        else:
            lods[i] = None
            if i >= 3:
                continue   # (a spec has three levels: the check says so; nothing past them is looked at)
            shown = f if len(f) <= 80 else f[:77] + "..."
            notes.append(_pair(f"import.lods[{i}] names {shown!r}, which is not a plain file of this mod's nimby3d folder: it was left out",
                               f"import.lods[{i}] 引用了 {shown!r}，它不是这个模组 nimby3d 文件夹里的普通文件：已略去"))
    return out, notes


def _find_inside(folder: Path, name: str):
    """A file a mod.txt names, inside the mod folder only (letter case as Windows ignores it)."""
    rel = str(name).replace("\\", "/").strip("/")
    if not rel or any(part in ("..", "") for part in rel.split("/")) or ":" in rel:
        return None
    cur = Path(folder)
    try:
        for part in rel.split("/"):
            nxt = cur / part
            if not nxt.exists():
                try:
                    hit = next((c for c in cur.iterdir() if c.name.lower() == part.lower()), None)
                except OSError:
                    hit = None
                if hit is None:
                    return None
                nxt = hit
            cur = nxt
        if not cur.is_file() or not _inside(cur, folder):
            return None
    except (OSError, ValueError):
        return None
    return cur


def _image_info(data: bytes):
    """(mime, width, height) of a PNG or JPEG, or (None, 0, 0)."""
    if data[:8] == b"\x89PNG\r\n\x1a\n" and len(data) >= 24:
        w, h = struct.unpack(">II", data[16:24])
        return "image/png", w, h
    if data[:3] == b"\xff\xd8\xff":
        i = 2
        for _ in range(1000):   # (a picture's size comes within its first few segments)
            if i + 9 >= len(data) or data[i] != 0xFF:
                break
            marker, size = data[i + 1], struct.unpack(">H", data[i + 2:i + 4])[0]
            if marker in (0xC0, 0xC1, 0xC2):
                h, w = struct.unpack(">HH", data[i + 5:i + 9])
                return "image/jpeg", w, h
            i += 2 + size
        return "image/jpeg", 0, 0
    return None, 0, 0


def _is_reparse(p: Path) -> bool:
    """A junction or symbolic link (Windows reparse point)."""
    try:
        st = os.lstat(p)
    except (OSError, ValueError):
        return False
    return bool(getattr(st, "st_file_attributes", 0) & 0x400) or os.path.islink(p)


_ZH = [
    ("manifest.json cannot be read as the add-on reads it", "附加组件读不了 manifest.json"),
    ("manifest.json is larger than 1 MB", "manifest.json 超过 1 MB（1,048,576 字节）：附加组件不会读"),
    ("the add-on reads the first", "manifest 里的模型太多：附加组件只读前 512 个"),
    ("manifest.json must hold a JSON object", "manifest.json 须为 JSON 对象"),
    ('the manifest must have "schema": 2', 'manifest 须有 "schema": 2（数字）和 "native_format": "GOV2"'),
    ('"source_workshop_id" is', '"source_workshop_id" 与模组文件夹名（创意工坊物品编号）不一致'),
    ('the manifest has no "models" list', 'manifest 里没有 "models" 列表'),
    ("another model for this unit comes first", "manifest 里同一车辆的另一个模型排在前面，这个永远不会被用到"),
    ("skipped without a word", "被附加组件直接跳过：需要 unit_id（不超过 256 字节）、大于 0 的 length_m 和 variants 列表"),
    # a level's textures (trainmodel/modcheck.py, _read_paint): none of these takes the model away
    ("'s textures is not a list", "这一级的贴图清单不是列表：它的材质都保持纯色"),
    ("list names more textures than a level may", "这一级列出的贴图超过 256 条：后面的不会读"),
    ("is skipped: it needs a material's number", "这一条贴图被跳过：需要材质编号、普通的文件名和哈希；铺法只能是 repeat、clamp 或 mirror，factor 须为 4 个 0 到 1 的数"),
    ("is skipped: it names material", "这一条贴图被跳过：它指的材质在这一级里不存在"),
    ("is given a texture a second time", "这一条贴图被跳过：同一个材质给了两次贴图，只用第一次的"),
    ("the model names more texture files than a model may", "这个模型用的贴图文件超过 16 个：其余的材质保持纯色"),
    ("it cannot be read; the material keeps", "这个贴图文件读不了：该材质保持纯色"),
    ("it is larger than a texture's file may be", "这个贴图文件超过 24 MB：该材质保持纯色"),
    ("its hash differs); the material keeps", "这个贴图文件和 manifest 里写的不是同一个（哈希不同）：该材质保持纯色"),
    ("it is not a PNG file", "这个贴图不是 PNG 文件：该材质保持纯色"),
    ("it is more than 2048 pixels a side", "这个贴图每边超过 2048 像素：该材质保持纯色"),
    ("it is not a PNG of 8 bits a channel", "这个贴图不是每通道 8 位、RGB 或 RGBA、非隔行的 PNG：该材质保持纯色"),
    ("it is a PNG file", "这个贴图文件是坏的：该材质保持纯色"),
    ("it is a texture of no size", "这个贴图文件是坏的：该材质保持纯色"),
    ("the textures kept before it fill the memory", "此前读到的贴图已经占满贴图可用的内存（512 MB）：该材质保持纯色"),
    ("as much as is read (2048 MB); the material keeps", "此前读入的文件已达上限（2048 MB）：这个贴图不会读，该材质保持纯色"),
]


def _zh_problem(en: str) -> str:
    for key, zh in _ZH:
        if key in en:
            return zh + "（" + en + "）"
    return en
