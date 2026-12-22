# Recompiler settings for mssmp3.asi (Miles plugin), an extra image (base in tools/regen_extra.sh); functions from Ghidra.
import os

ROOT = os.environ.get("RECOMP_ROOT", os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))))
IMAGE = os.path.join(os.environ.get("WITCHERRE_EXTRA_DIR", "~/witcher-re-data/extra"), "mssmp3.asi")
FUNCTIONS_CSV = os.path.join(ROOT, "re", "mssmp3", "functions.csv")
EXTRA_FUNCTIONS = os.path.join(ROOT, "re", "mssmp3", "extra_functions.txt")
TABLE_SUFFIX = "_mssmp3"
INLINE_HELPERS = {0x26f0d260: "chkstk"}  # preferred-base address
