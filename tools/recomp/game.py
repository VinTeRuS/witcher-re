# Recompiler settings for The Witcher Enhanced Edition (GOG, System/witcher.exe, sha256 in re/target.sha256); read by recompkit.
import os

ROOT = os.environ.get("RECOMP_ROOT", os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))))
IMAGE = os.environ.get("WITCHERRE_EXE", "~/.wine/drive_c/GOG Games/The Witcher Enhanced Edition/System/witcher.exe")
FUNCTIONS_CSV = os.path.join(ROOT, "re", "functions.csv")
EXTRA_FUNCTIONS = os.path.join(ROOT, "re", "extra_functions.txt")
# CRT helpers linked into the exe (recompkit find_helpers, SWBF2/Outlast as reference); the rest of the CRT is MSVCR80.
INLINE_HELPERS = {0x009edcf0: "chkstk", 0x009edd66: "ftol2", 0x009edea0: "allshl", 0x009edec0: "aullshr",
                  0x009ee140: "allmul", 0x00ae3aa0: "chkstk16", 0x00ae3ab6: "chkstk8"}
SETJMP_IAT = {0x00b3f6d0}
LONGJMP_IAT = {0x00b3f6cc}
# The exe calls _setjmp3 through its `jmp [iat]` thunk (3 sites); without this every Lua/libpng error was fatal.
SETJMP_TARGETS = {0x00ae3ad2}
ICACHE = True
