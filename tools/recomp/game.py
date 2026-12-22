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
# The game's operator new puts a one-byte tag in front of blocks over 256 bytes and returns dlmalloc's block + 1, so
# every such object is misaligned: each integer access to it costs a fence (or a fault) on arm64. The tag moves to the
# byte before an 8-aligned block + 8; only operator new and delete (its two users) know the offset.
BYTE_PATCHES = {
    0x007e9477: bytes.fromhex("83c608"),    # new: add esi, 1 -> 8 (size + tag)
    0x007e9480: bytes.fromhex("8d7007"      # mov esi, eax -> lea esi, [eax + 7]
                              "c606fe"      # mov byte ptr [esi], 0xfe
                              "59"          # add esp, 4 -> pop ecx
                              "8b0d8c97ef00" "51" "ff153cf2b300" "90"),  # LeaveCriticalSection as before; returns esi + 1
    0x007e94c7: bytes.fromhex("8d46f8"),    # delete: lea eax, [esi - 1] -> [esi - 8]
}
