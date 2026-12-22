# Recompiler settings for mssogg.asi (Miles plugin), an extra image (base in tools/regen_extra.sh); functions from Ghidra.
import os

ROOT = os.environ.get("RECOMP_ROOT", os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))))
IMAGE = os.path.join(os.environ.get("WITCHERRE_EXTRA_DIR", "~/witcher-re-data/extra"), "mssogg.asi")
FUNCTIONS_CSV = os.path.join(ROOT, "re", "mssogg", "functions.csv")
EXTRA_FUNCTIONS = os.path.join(ROOT, "re", "mssogg", "extra_functions.txt")
TABLE_SUFFIX = "_mssogg"
INLINE_HELPERS = {0x26f090e0: "chkstk", 0x26f09120: "chkstk16"}  # preferred-base addresses
