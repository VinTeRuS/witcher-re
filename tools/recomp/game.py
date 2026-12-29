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
# Native replacements (src/native/scene_gate.cpp).
GATE_HOOKS = {0x0059c880: "GateRelight", 0x0059d560: "GateAddParts", 0x0059d6a0: "GateRemoveParts", 0x009e0f90: "GateFindString",
              0x007af480: "GateTreeWalk", 0x005bd680: "GateArrayRemove",
              0x005c0cf0: "GateVisibleNode",
              0x00763550: "GateQuatRotate", 0x005970b0: "GateBoxDistance", 0x007b02c0: "GateDeepestNode",
              0x00765cf0: "GateTriangle", 0x008492e0: "GateUtf8",
              0x00455490: "GateFinishAnimations", 0x0054ff90: "GateSphere",
              0x00531394: "GateFindByName", 0x0044f750: "GateHasName", 0x0054b150: "GateFindNode",
              0x00770f80: "GateCorridor", 0x00454290: "GateAnimTags",
              0x007aac40: "GateBoxQuery", 0x005540f0: "GateParticlePush",
              0x0090dd30: "GateWalkObjects", 0x007a3dd0: "GateOriginTrack"}
# The game's operator new puts a one-byte tag in front of blocks over 256 bytes and returns dlmalloc's block + 1, so
# every such object is misaligned: each integer access to it costs a fence (or a fault) on arm64. The tag moves to the
# byte before an 8-aligned block + 8; only operator new and delete (its two users) know the offset.
BYTE_PATCHES = {
    # Name search loops of f_00530ec0 and f_005310a0 -> call stub; jmp past the loop (GateFindByName).
    0x00530ef4: bytes.fromhex("e89b040000" "eb45") + b"\x90" * (0x530f40 - 0x530ef4 - 7),
    0x005310e8: bytes.fromhex("e8a7020000" "eb3e") + b"\x90" * (0x53112d - 0x5310e8 - 7),
    0x00531394: bytes.fromhex("c3"),
    0x007e9477: bytes.fromhex("83c608"),    # new: add esi, 1 -> 8 (size + tag)
    0x007e9480: bytes.fromhex("8d7007"      # mov esi, eax -> lea esi, [eax + 7]
                              "c606fe"      # mov byte ptr [esi], 0xfe
                              "59"          # add esp, 4 -> pop ecx
                              "8b0d8c97ef00" "51" "ff153cf2b300" "90"),  # LeaveCriticalSection as before; returns esi + 1
    0x007e94c7: bytes.fromhex("8d46f8"),    # delete: lea eax, [esi - 1] -> [esi - 8]
}
# Functions that met unaligned data (packed file formats, Lua strings) at least 100 times (new game to the yard,
# a loaded save, the main menu): they keep the alignment test on arm64. The log's "unaligned access" lines name others.
UNALIGNED = {
    0x004858b0, 0x00485cb0, 0x004b32c0, 0x004d04f0, 0x004de330, 0x0050f0c0, 0x00528630, 0x0052a400, 0x0052a5d0,
    0x0052a980, 0x0052a9d0, 0x0052b250, 0x0052c240, 0x00530930, 0x005384d0, 0x00538b00, 0x0053f910, 0x005480a0,
    0x005486e0, 0x00548710, 0x005487b0, 0x00549210, 0x00549250, 0x0054aec0, 0x0054afd0, 0x0054b300, 0x0054b6f0,
    0x0054d8d0, 0x0054dcf0, 0x00552b70, 0x005556f0, 0x00556730, 0x005567e0, 0x005591f0, 0x0055ea20, 0x00561560, 0x00561600,
    0x00566030, 0x00567270, 0x00568980, 0x00568cb0, 0x00568ea0, 0x00570140, 0x005752a0, 0x00575f80, 0x00577da0,
    0x00577ee0, 0x0057b330, 0x0057bd10, 0x0057c620, 0x0057ceb0, 0x0057e4c0, 0x0057e690, 0x00581900, 0x0058fa90,
    0x0058faf0, 0x00590610, 0x00592360, 0x00595e30, 0x00597840, 0x00598290, 0x00599aa0, 0x0059b6d0, 0x0059e6f0,
    0x0059fd70, 0x005a1d10, 0x005a2cf0, 0x005a30e0, 0x005a97e0, 0x005ac040, 0x005c2720, 0x00680120, 0x006aa250,
    0x006bf100, 0x006bf280, 0x006bf310, 0x006c1e40, 0x006c21f0, 0x006c25f0, 0x006c2690, 0x006c2cd0, 0x006c2e50,
    0x006c2eb0, 0x006c31b0, 0x006c3550, 0x006c3b50, 0x006c41a0, 0x006c4410, 0x006c4990, 0x006c4a30, 0x006c5030,
    0x006c56d0, 0x006c7350, 0x006c7660, 0x006cb0f0, 0x006cc050, 0x006cf8e0, 0x006d0e90, 0x006d1930, 0x006dc3d0,
    0x006dc700, 0x00701a00, 0x00701e90, 0x007020e0, 0x00702710, 0x00702780, 0x00704080, 0x007042a0, 0x00705750,
    0x00707280, 0x00707b20, 0x0070ac90, 0x0070da00, 0x0070fac0, 0x0070fd50, 0x00710010, 0x007110f0, 0x00730080,
    0x00756cf0, 0x00756d30, 0x00756fd0, 0x00757020, 0x00757100, 0x00757880, 0x00757900, 0x00757c50, 0x00757e70,
    0x00757fa0, 0x007581b0, 0x00758380, 0x00769d50, 0x0076c550, 0x007982d0, 0x0079ef50, 0x007bc2e0, 0x007fc820,
    0x00814da0, 0x00815160, 0x008152c0, 0x0081efa0, 0x0081f010, 0x0081ffe0, 0x00820030, 0x00820580, 0x00820690,
    0x00820e80, 0x00820f20, 0x00821820, 0x00821a40, 0x008226e0, 0x008229f0, 0x00844f10, 0x00849f00, 0x0084bf70, 0x008cc6d0, 0x008f0380, 0x008f4b00,
    0x008fdbd0, 0x00913b40, 0x00928ec0, 0x0094c450, 0x009eb1f0, 0x00a18e00, 0x00a5d130, 0x00a5d420, 0x00a5d540,
    0x00a5d590, 0x00a5d620, 0x00a5d720, 0x00a5d770, 0x00a5d7c0, 0x00a61540, 0x00a651e0, 0x00a65b20, 0x00a65d80,
    0x00a664c0, 0x00a66530, 0x00a665c0, 0x00a66730, 0x00a667d0, 0x00a66980, 0x00a66a00, 0x00a66a70, 0x00a66bc0,
    0x00a66f40, 0x00a66fd0, 0x00a671d0, 0x00a67250, 0x00a67340, 0x00a673b0, 0x00a67c70, 0x00a67ce0, 0x00a68ef0,
    0x00a69470, 0x00a69510, 0x00a69590, 0x00a69820, 0x00a69880, 0x00a69a00, 0x00a69b40, 0x00a69c90, 0x00a69cf0,
    0x00a69d90, 0x00a69e50, 0x00a69ea0, 0x00a69f40, 0x00a69f90, 0x00a69ff0, 0x00a6a060, 0x00a6a0f0, 0x00a6a1d0,
    0x00a6a460, 0x00a6b0a0, 0x00a6b0e0, 0x00a6b110, 0x00a6b4d0, 0x00a6d3a0, 0x00a6d690, 0x00a6d9e0, 0x00a6ffc0,
    0x00a70020, 0x00a70110, 0x00a70170, 0x00a70210, 0x00a703c0, 0x00a70970, 0x00a70b80, 0x00a70d80, 0x00a710c0,
    0x00a8d540, 0x00a8d5a0, 0x00ab3630, 0x00ae0b00, 0x00b28c50,
    0x00aad6d0,
    0x005180f0, 0x0054ae90, 0x005c0520, 0x006c17b0, 0x00706030, 0x007826d0, 0x00785500, 0x00a76ce0,
    # from players' logs, over 1000 times each: loading levels (0054f590, the collision trees: 2 million signals, 12 s)
    0x00513d30, 0x0052d650, 0x00547580, 0x00547c40, 0x0054e750, 0x0054f590, 0x0054f740, 0x00562620, 0x00562cb0,
    0x00567060, 0x0056af90, 0x0056c300, 0x005c3500, 0x006bc4e0, 0x006dd060, 0x006e8bd0, 0x006e9c10, 0x006ee7c0,
    0x006f1a40, 0x006f5270, 0x006f6f30, 0x0070c020, 0x00726150, 0x0076c780, 0x00884e70, 0x00927060, 0x00a66b20,
    0x00adb680,
}
