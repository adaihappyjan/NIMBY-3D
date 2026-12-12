"""Nimby3D: double-click to open the manager of the nimby3d add-on (manager/app.py) with pythonw."""
import os
import runpy
import sys
from pathlib import Path

app = Path(__file__).resolve().with_name("manager") / "app.py"
sys.argv[0] = str(app)
try:
    runpy.run_path(str(app), run_name="__main__")
except Exception as ex:
    # manager/app.py reports its own failures (a message box and manager.log) once it runs. When it did not get that
    # far (the file is missing, or this Python cannot read it) pythonw would show nothing at all: say it here.
    if sys.excepthook is sys.__excepthook__ and not os.environ.get("N3D_NO_SHELL"):
        try:
            import ctypes
            ctypes.windll.user32.MessageBoxW(None, f"Nimby3D could not start / Nimby3D 无法启动：\n\n{type(ex).__name__}: {ex}\n\n"
                                                   "Please download the ZIP again and extract all of it into a new folder.\n"
                                                   "请重新下载 ZIP，并完整解压到一个新文件夹。", "Nimby3D", 0x10 | 0x10000)
        except Exception:  # noqa: BLE001
            pass
    raise
