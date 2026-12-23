# Recompiler settings for msvcp80.dll, an extra image (base in tools/regen_extra.sh); functions from Ghidra.
import os

ROOT = os.environ.get("RECOMP_ROOT", os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))))
IMAGE = os.path.join(os.environ.get("WITCHERRE_EXTRA_DIR", "~/witcher-re-data/extra"), "msvcp80.dll")
FUNCTIONS_CSV = os.path.join(ROOT, "re", "msvcp80", "functions.csv")
EXTRA_FUNCTIONS = os.path.join(ROOT, "re", "msvcp80", "extra_functions.txt")
TABLE_SUFFIX = "_msvcp80"
ICACHE = True  # indirect calls remember their target per call site
INLINE_HELPERS = {0x7c450e46: "ftol2"}  # preferred-base address
