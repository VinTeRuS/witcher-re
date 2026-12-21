# Recompiler settings for The Witcher Enhanced Edition (GOG, System/witcher.exe, sha256 in re/target.sha256); read by recompkit.
import os

ROOT = os.environ.get("RECOMP_ROOT", os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))))
IMAGE = os.environ.get("WITCHERRE_EXE", "~/.wine/drive_c/GOG Games/The Witcher Enhanced Edition/System/witcher.exe")
FUNCTIONS_CSV = os.path.join(ROOT, "re", "functions.csv")
EXTRA_FUNCTIONS = os.path.join(ROOT, "re", "extra_functions.txt")
