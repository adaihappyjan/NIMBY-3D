"""Build the Windows x64 add-on and manager helpers from source."""
import argparse
from pathlib import Path
import subprocess
import sys

ROOT = Path(__file__).resolve().parent
OUT = ROOT / "build"
CLIPPER = ROOT / "third_party" / "clipper2"


def compile_cpp(output, *inputs):
    subprocess.run([
        sys.executable, "-m", "ziglang", "c++", "-target", "x86_64-windows-gnu",
        "-O2", "-std=c++20", "-Wno-nullability-completeness",
        "-I", CLIPPER / "include", "-I", ROOT / "third_party/reshade/include",
        "-I", OUT, "-o", OUT / output, *inputs,
    ], cwd=ROOT, check=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--test", action="store_true", help="run offline native checks")
    args = parser.parse_args()
    OUT.mkdir(exist_ok=True)
    atlas = (ROOT / "assets/foliage/leaf_atlas.png").read_bytes()
    with (OUT / "foliage_asset.h").open("w", encoding="ascii") as header:
        header.write("#pragma once\nnamespace n3d { inline constexpr unsigned char kLeafAtlasPng[] = {\n")
        for start in range(0, len(atlas), 32):
            header.write(", ".join(map(str, atlas[start:start + 32])) + ",\n")
        header.write("}; }\n")

    objects = []
    for name in ("clipper.engine", "clipper.offset", "clipper.rectclip"):
        obj = name + ".o"
        compile_cpp(obj, "-c", CLIPPER / "src" / (name + ".cpp"))
        objects.append(OUT / obj)
    # the add-on says which version it is (its log's first lines, the manager's check-up): the one in VERSION
    version = (ROOT / "VERSION").read_text("utf-8").strip()
    compile_cpp("nimby3d.addon64", "-shared", f'-DN3D_VERSION="{version}"', "src/addon.cpp", *objects,
                "-luser32", "-lgdi32", "-lwinmm")
    for name in ("dump_settings", "n3d_packinfo"):
        compile_cpp(name + ".exe", f"tools/{name}.cpp", "-lshell32")
    subprocess.run([OUT / "dump_settings.exe", OUT / "settings_schema.json"], check=True)

    if args.test:
        compile_cpp("test_avatar.exe", "tests/test_avatar.cpp")
        subprocess.run([OUT / "test_avatar.exe", ROOT / "manager/payload/nimby3d_avatar.vrm"], cwd=OUT, check=True)
        for name in ("test_identity", "test_rollingstock", "test_reload", "test_model_textures", "test_station_board", "test_ambient_models", "test_candidate_shaders"):
            # (the station boards are drawn with the system's text drawing)
            compile_cpp(name + ".exe", f"tests/{name}.cpp", *objects, *(["-lgdi32", "-luser32"] if name == "test_station_board" else []))
            inputs = [ROOT / "manager/payload/ambient_vehicles"] if name == "test_ambient_models" else []
            if name == "test_reload":  # (mods made up in a folder of its own, read again as they change)
                inputs = [OUT / "reload_test"]
            if name == "test_station_board":  # (track files made up in a folder of its own)
                inputs = [OUT / "station_board_test"]
            subprocess.run([OUT / (name + ".exe"), *inputs], cwd=OUT, check=True)


if __name__ == "__main__":
    main()
