# Recompiler settings for mss32.dll, an extra image (base in tools/regen_extra.sh); functions from Ghidra.
import os

ROOT = os.environ.get("RECOMP_ROOT", os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))))
IMAGE = os.path.join(os.environ.get("WITCHERRE_EXTRA_DIR", "~/witcher-re-data/extra"), "mss32.dll")
FUNCTIONS_CSV = os.path.join(ROOT, "re", "mss32", "functions.csv")
EXTRA_FUNCTIONS = os.path.join(ROOT, "re", "mss32", "extra_functions.txt")
TABLE_SUFFIX = "_mss32"
# Statically linked CRT (preferred-base addresses).
INLINE_HELPERS = {0x2113cae0: "allmul", 0x21145060: "aullshr", 0x21142150: "chkstk", 0x21141730: "chkstk16",
                  0x21141746: "chkstk8"}
SETJMP_TARGETS = {0x2114283c}   # __setjmp3
LONGJMP_TARGETS = {0x21136008}  # longjmp
