# Recompiler settings for commonlibs.dll, an extra image (base in tools/regen_extra.sh); functions from Ghidra.
import os

ROOT = os.environ.get("RECOMP_ROOT", os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))))
IMAGE = os.path.join(os.environ.get("WITCHERRE_EXTRA_DIR", "~/witcher-re-data/extra"), "commonlibs.dll")
FUNCTIONS_CSV = os.path.join(ROOT, "re", "commonlibs", "functions.csv")
EXTRA_FUNCTIONS = os.path.join(ROOT, "re", "commonlibs", "extra_functions.txt")
TABLE_SUFFIX = "_commonlibs"
ICACHE = True  # indirect calls remember their target per call site
# Preferred-base addresses.
INLINE_HELPERS = {0x1005ff30: "chkstk"}
SETJMP_IAT = {0x10061060}       # _setjmp3 import slot
LONGJMP_IAT = {0x10061048}
SETJMP_TARGETS = {0x10060452}   # jmp thunk of the _setjmp3 slot
