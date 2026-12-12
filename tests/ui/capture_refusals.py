"""What the manager's backend really answers for its refusal codes, taken against fake folders only and written to
<work folder>/refusals.json: the page's tests then show these replies (not hand-written ones).

usage: python tests/ui/capture_refusals.py <work folder>     (a folder of its own, emptied first; see fake_backend.py)
"""
from __future__ import annotations

import json
import os
import shutil
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from fake_backend import PROJECT, prepare  # noqa: E402


def main() -> int:
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    d = prepare(Path(sys.argv[1]))
    root, game = d["root"], d["game"]
    reader = os.environ["N3D_PACKINFO"]
    os.environ.update(N3D_TEST_PICK_FILE="", N3D_TEST_PICK_DIR="")
    import install as inst  # tools/install.py
    import shaderpacks as packs  # manager/shaderpacks.py
    import app as mgr  # manager/app.py

    inst.game_running = lambda game=None: False
    packs.recycle = lambda path: (_ for _ in ()).throw(AssertionError(f"would have recycled {path}"))
    api = mgr.Api(mgr.Settings(d["state"] / "settings.json"), "headless", dry_shell=True)
    out = {}

    def keep(name, reply):
        out[name] = mgr._jsonable(reply)
        print(name, json.dumps(out[name], ensure_ascii=True)[:400])

    try:
        # the install record there, but not one that can be read
        (game / inst.MANIFEST_NAME).write_text("{ this is not an install record", "utf-8")
        keep("record_unreadable", api.remove_plan())
        keep("record_unreadable (auto-sync)", api.watch_start())
        st = api.status()
        out["status.manifest"] = mgr._jsonable(st["status"].get("manifest"))
        out["status.state"] = st["status"].get("state")
        (game / inst.MANIFEST_NAME).unlink()

        # a pack that holds the shader packs folder itself
        outer = root / "outer_pack"
        shutil.copytree(PROJECT / "tests" / "iris_packs" / "m1_pack", outer)
        (outer / "inner_packs").mkdir()
        try:
            packs.import_pack(outer, folder=outer / "inner_packs")
            keep("holds_packs_folder", {"ok": True, "unexpected": "it was imported"})
        except Exception as ex:  # noqa: BLE001
            keep("holds_packs_folder", mgr._err(ex))

        # a pack larger than a pack may be (the counter of an import, past its limit)
        try:
            packs._Limit("huge_pack.zip").add(packs.MAX_PACK_BYTES + 1)
            keep("pack_too_big", {"ok": True, "unexpected": "no limit"})
        except Exception as ex:  # noqa: BLE001
            keep("pack_too_big", mgr._err(ex))

        # names that are not a pack's
        for name in ("NUL", "abc.", "abc ", "..", "a/b"):
            keep(f"bad_pack {name!r}", api.packs_info(name))

        # a profile and an option the pack does not have (the pack reader at hand)
        keep("bad_profile (not a profile's name)", api.packs_save_options("m1_pack", "no such profile!", {}))
        keep("bad_profile (not one of the pack's)", api.packs_save_options("m1_pack", "NO_SUCH_PROFILE", {}))
        keep("bad_option (not one of the pack's)", api.packs_save_options("m1_pack", "", {"NO_SUCH_OPTION": "1", "ANOTHER": "x"}))
        keep("bad_option (not an option's name)", api.packs_save_options("m1_pack", "", {"bad name": "1"}))

        # without the pack reader a profile other than the one kept cannot be checked
        os.environ["N3D_PACKINFO"] = str(root / "no_such_packinfo.exe")
        keep("profile_unchecked", api.packs_save_options("m1_pack", "HIGH", {}))
        os.environ["N3D_PACKINFO"] = reader
    finally:
        api._shutdown()
    (root / "refusals.json").write_text(json.dumps(out, ensure_ascii=False, indent=1), "utf-8")
    print("WROTE", root / "refusals.json")
    return 0


if __name__ == "__main__":
    sys.exit(main())
