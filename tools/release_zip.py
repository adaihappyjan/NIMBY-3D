"""Make the ZIP a player downloads, from a checkout of this repository.

    python tools/release_zip.py [--built build] [--out dist] [--tag v0.2.0]
    python tools/release_zip.py --try dist/Nimby3D-0.2.0-win64.zip

A checkout is the package plus what only the repository needs. `.nimby3d-package.json` in its root lists every
packaged file with its SHA-256 and, under "repo_only", the ones that stay out of the ZIP (the source, the README's
pictures, this script). This script

  1. checks that every listed file is there exactly as packaged (a changed line end would already break the launchers),
  2. with --built, takes the add-on and the two helper files that `python build.py` has just made from the source
     in place of the ones in the checkout, so that what the ZIP runs is what this repository's source gives when
     built in the open (the workflow .github/workflows/release.yml does that); the list's hashes follow,
  3. writes Nimby3D-<version>-win64.zip with one folder Nimby3D-<version> in it, files in name order with the
     package's own date, so the same input gives the same ZIP.

--tag fails unless it names the version in the package (a tag v0.2.0 on a tree that still says 0.1.1 is a mistake).

--try unpacks a ZIP into a temporary folder and starts what can be started without the game: every file is the one
the ZIP's own list names, the launcher script finds the ZIP's own Python, that Python loads the manager, and the
installer, given a made-up empty game folder, finds everything it would install inside the ZIP (nothing of the
machine it runs on). It opens no window.
Only the standard library is used.
"""
from __future__ import annotations

import argparse
import datetime
import hashlib
import json
import os
import subprocess
import sys
import tempfile
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
MARKER = ".nimby3d-package.json"
# what build.py makes from the source (in its output folder) -> where the package keeps it
BUILT = {
    "nimby3d.addon64": "manager/payload/nimby3d.addon64",
    "n3d_packinfo.exe": "manager/payload/tools/n3d_packinfo.exe",
    "settings_schema.json": "manager/payload/settings_schema.json",
}


def sha256(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def try_zip(zip_path: Path) -> int:
    with tempfile.TemporaryDirectory(prefix="n3d_try_") as tmp:
        work = Path(tmp)
        with zipfile.ZipFile(zip_path) as z:
            tops = {n.split("/")[0] for n in z.namelist()}
            if len(tops) != 1:
                print(f"release_zip: one folder is expected in the ZIP, found {sorted(tops)[:5]}", file=sys.stderr)
                return 1
            z.extractall(work / "zip")
        pkg = work / "zip" / tops.pop()
        marker = json.loads((pkg / MARKER).read_text("utf-8"))
        repo_only = set(marker.get("repo_only", []))
        wrong = [n for n, h in marker["files"].items() if n not in repo_only and (not (pkg / n).is_file() or sha256((pkg / n).read_bytes()) != h)]
        extra = [n for n in repo_only if (pkg / n).exists()]
        if wrong or extra:
            print(f"release_zip: the ZIP is not what its list says: wrong or missing {wrong[:10]}, repository-only files in it {extra[:10]}", file=sys.stderr)
            return 1
        avatars = [p for p in pkg.rglob("*") if p.suffix.lower() == ".vrm"]
        if avatars != [pkg / "manager/payload/nimby3d_avatar.vrm"] or sha256(avatars[0].read_bytes()) != "4783bb1de2dcb8e43369f8b1501398887851815ff2a748cb2b303f408b9dfe53":
            print("release_zip: expected only the reviewed Nimby3D-chan v2 figure", file=sys.stderr)
            return 1
        game = work / "game"
        game.mkdir()
        (game / "NimbyRails.exe").write_bytes(b"MZ")
        env = {k: v for k, v in os.environ.items() if not k.upper().startswith(("N3D_", "PYTHON"))}
        env.update(N3D_GAME_DIR=str(game), N3D_STATE_DIR=str(work / "state"), N3D_NO_SHELL="1")
        chk = subprocess.run(["cmd", "/c", str(pkg / "Nimby3D.cmd"), "--check"], capture_output=True, env=env, timeout=120)
        if chk.returncode != 0 or str(pkg / "runtime" / "pythonw.exe").encode() not in chk.stdout:
            print(f"release_zip: Nimby3D.cmd --check does not find the ZIP's own Python: {chk.stdout!r} {chk.stderr!r}", file=sys.stderr)
            return 1
        py = str(pkg / "runtime" / "python.exe")
        imp = subprocess.run([py, "-B", "-c", "import sys, webview; sys.path.insert(0, 'manager'); import app; print(sys.version.split()[0], app.Api.__name__)"],
                             capture_output=True, text=True, cwd=str(pkg), env=env, timeout=120)
        if imp.returncode != 0:
            print("release_zip: the ZIP's Python does not load the manager:" + chr(10) + imp.stdout + imp.stderr, file=sys.stderr)
            return 1
        st = subprocess.run([py, "-B", "tools/install.py", "status"], capture_output=True, text=True, cwd=str(pkg), env=env, encoding="utf-8", timeout=120)
        try:
            status = json.loads(st.stdout)
            how = {k: status["sources"][k]["how"] for k in ("addon", "reshade", "shader_cache", "textures", "ambient", "avatar")}
        except (ValueError, KeyError, TypeError) as ex:
            print(f"release_zip: tools/install.py status gave no status ({type(ex).__name__}: {ex}):" + chr(10) + st.stdout[-2000:] + st.stderr[-2000:], file=sys.stderr)
            return 1
        if status.get("dev") or status.get("state") != "not_installed" or set(how.values()) != {"payload"}:
            print(f"release_zip: the installer does not see a plain package: dev={status.get('dev')} state={status.get('state')} sources={how}", file=sys.stderr)
            return 1
        print(f"{zip_path.name}: {len(marker['files']) - len(repo_only)} files as listed; Python {imp.stdout.split()[0]} loads the manager; "
              f"the installer finds its add-on {marker.get('addon_sha256', '')[:8]} and the rest in the ZIP")
    return 0


def main() -> int:
    if len(sys.argv) == 3 and sys.argv[1] == "--try":
        return try_zip(Path(sys.argv[2]))
    ap = argparse.ArgumentParser(description="Make the release ZIP from this checkout.")
    ap.add_argument("--built", help="build.py's output folder: its add-on and helper files replace the checkout's")
    ap.add_argument("--out", default="dist", help="where the ZIP goes (default: dist)")
    ap.add_argument("--tag", help="the tag being released, like v0.2.0: must name the package's version")
    args = ap.parse_args()

    try:
        marker = json.loads((ROOT / MARKER).read_text("utf-8"))
        version, listed, repo_only = marker["version"], marker["files"], set(marker["repo_only"])
    except (OSError, ValueError, KeyError) as ex:
        print(f"release_zip: {MARKER} is missing or does not list the package ({type(ex).__name__}: {ex})", file=sys.stderr)
        return 1
    on_disk = (ROOT / "VERSION").read_text("utf-8").strip()
    if on_disk != version or (args.tag and args.tag != "v" + version):
        print(f"release_zip: the package says {version}, VERSION says {on_disk}" + (f", the tag is {args.tag}" if args.tag else ""), file=sys.stderr)
        return 1

    content: dict[str, bytes] = {}
    wrong = []
    for name in sorted(listed):
        if name in repo_only:
            continue
        try:
            data = (ROOT / name).read_bytes()
        except OSError:
            wrong.append(f"{name}: missing")
            continue
        if sha256(data) != listed[name]:
            wrong.append(f"{name}: not as packaged")
        content[name] = data
    if wrong:
        print("release_zip: this checkout is not the package it lists:\n  " + "\n  ".join(wrong[:40]), file=sys.stderr)
        return 1

    if args.built:
        built = Path(args.built)
        for made, name in BUILT.items():
            if name not in content:
                print(f"release_zip: the package has no {name} to replace", file=sys.stderr)
                return 1
            try:
                content[name] = (built / made).read_bytes()
            except OSError as ex:
                print(f"release_zip: {built / made} was not built ({ex})", file=sys.stderr)
                return 1
            listed[name] = sha256(content[name])
        marker["addon_sha256"] = listed[BUILT["nimby3d.addon64"]]
        marker["built"] = {"from": "this repository's source, by tools/release_zip.py --built",
                           "commit": os.environ.get("GITHUB_SHA", ""), "run": os.environ.get("GITHUB_RUN_ID", "")}
    content[MARKER] = json.dumps(marker, indent=1).encode("utf-8")

    try:
        made = datetime.datetime.fromisoformat(marker["made"])
        stamp = (max(made.year, 1980), made.month, made.day, made.hour, made.minute, made.second - made.second % 2)
    except (KeyError, ValueError):
        stamp = (1980, 1, 1, 0, 0, 0)
    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    zip_path = out / f"Nimby3D-{version}-win64.zip"
    top = f"Nimby3D-{version}"
    with zipfile.ZipFile(zip_path, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
        for name in sorted(content):
            info = zipfile.ZipInfo(f"{top}/{name}", date_time=stamp)
            info.compress_type = zipfile.ZIP_DEFLATED
            info.external_attr = 0o644 << 16
            z.writestr(info, content[name], compresslevel=9)
    digest = sha256(zip_path.read_bytes())
    print(f"{zip_path}: {len(content)} files, {zip_path.stat().st_size:,} bytes, sha256 {digest}")
    if os.environ.get("GITHUB_OUTPUT"):
        with open(os.environ["GITHUB_OUTPUT"], "a", encoding="utf-8") as f:
            f.write(f"zip={zip_path.as_posix()}\nversion={version}\nsha256={digest}\n")
    return 0


if __name__ == "__main__":
    sys.exit(main())
