# Recompiler settings for binkw32.dll, an extra image (base in tools/regen_extra.sh); functions from Ghidra.
import os

ROOT = os.environ.get("RECOMP_ROOT", os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))))
IMAGE = os.path.join(os.environ.get("WITCHERRE_EXTRA_DIR", "~/witcher-re-data/extra"), "binkw32.dll")
FUNCTIONS_CSV = os.path.join(ROOT, "re", "binkw32", "functions.csv")
EXTRA_FUNCTIONS = os.path.join(ROOT, "re", "binkw32", "extra_functions.txt")
TABLE_SUFFIX = "_binkw32"
INLINE_HELPERS = {0x18002100: "chkstk"}  # preferred-base address
