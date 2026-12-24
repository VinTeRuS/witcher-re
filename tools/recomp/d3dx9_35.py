# Recompiler settings for d3dx9_35.dll, an extra image (base in tools/regen_extra.sh); functions from Ghidra.
import os

ROOT = os.environ.get("RECOMP_ROOT", os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))))
IMAGE = os.path.join(os.environ.get("WITCHERRE_EXTRA_DIR", "~/witcher-re-data/extra"), "d3dx9_35.dll")
FUNCTIONS_CSV = os.path.join(ROOT, "re", "d3dx9_35", "functions.csv")
EXTRA_FUNCTIONS = os.path.join(ROOT, "re", "d3dx9_35", "extra_functions.txt")
TABLE_SUFFIX = "_d3dx9_35"
ICACHE = True  # indirect calls remember their target per call site
# CRT helpers and setjmp/longjmp (preferred-base addresses; the recompiler shifts them).
INLINE_HELPERS = {0x0074f79f: "ftol2", 0x0074f9f0: "aullshr", 0x0074fb80: "allmul", 0x00754420: "allshl",
                  0x0074f240: "chkstk", 0x0074f950: "chkstk16", 0x0074f966: "chkstk8"}
SETJMP_IAT = {0x00401290}
LONGJMP_IAT = {0x00401294}
SETJMP_TARGETS = {0x0074fa38}   # jmp thunks of the slots above
LONGJMP_TARGETS = {0x0074fa2c}
# Run natively by the host (src/native/scene_gate.cpp): D3DXMatrixMultiply and GetParameterByName.
GATE_HOOKS = {0x0074aa7c: "GateMatrixMultiply", 0x006316b1: "GateParameterByName"}
