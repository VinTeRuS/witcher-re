# Recompiler settings for d3dx9_35.dll, an extra image (base in tools/regen_extra.sh); functions from Ghidra.
import os

ROOT = os.environ.get("RECOMP_ROOT", os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))))
IMAGE = os.path.join(os.environ.get("WITCHERRE_EXTRA_DIR", "~/witcher-re-data/extra"), "d3dx9_35.dll")
FUNCTIONS_CSV = os.path.join(ROOT, "re", "d3dx9_35", "functions.csv")
EXTRA_FUNCTIONS = os.path.join(ROOT, "re", "d3dx9_35", "extra_functions.txt")
TABLE_SUFFIX = "_d3dx9_35"
