#!/usr/bin/env python3
"""Extra entries data_entries misses. Entries inside unrolled copy runs: hand-written memcpy code does `neg reg; add reg, END; jmp reg` to land k one-byte
instructions (movsb/movsd) before END. Every such landing point is a jump target the recompiler must know.

Usage: run_entries.py <image>   (prints one address per line; regen.sh appends them to the extra entries)
"""
import sys

import capstone
import pefile

pe = pefile.PE(sys.argv[1])
base = pe.OPTIONAL_HEADER.ImageBase
md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
out = set()
for s in pe.sections:
    if not s.Characteristics & 0x20000000:
        continue
    data, va0 = s.get_data(), base + s.VirtualAddress
    for o in range(len(data) - 8):
        # add r32, imm32 (81 C0+r) followed by jmp r32 (FF E0+r), same register
        if data[o] != 0x81 or data[o + 1] & 0xF8 != 0xC0 or data[o + 6] != 0xFF or data[o + 7] != 0xE0 | (data[o + 1] & 7):
            continue
        end = int.from_bytes(data[o + 2:o + 6], "little")
        if not va0 <= end < va0 + len(data):
            continue
        out.add(end)
        k = end - va0 - 1
        while k >= 0 and data[k] in (0xA4, 0xA5):  # movsb / movsd run right before END
            out.add(va0 + k)
            k -= 1
# Static CRT math dispatch tables (_exp/_log/... descriptors behind __trandisp) are packed structs: their code pointers
# are not 4-aligned, so data_entries misses them. Three or more in a row at such an offset are a table.
lo = min(base + s.VirtualAddress for s in pe.sections if s.Characteristics & 0x20000000)
hi = max(base + s.VirtualAddress + s.Misc_VirtualSize for s in pe.sections if s.Characteristics & 0x20000000)
# only slots the loader relocates are pointers (constants such as 0x10001004 are not)
relocs = {base + e.rva for b in getattr(pe, "DIRECTORY_ENTRY_BASERELOC", []) for e in b.entries if e.type == 3}
for s in pe.sections:
    if s.Characteristics & 0x20000000 or s.Name.startswith(b".reloc"):
        continue
    data = s.get_data()
    at = lambda o: int.from_bytes(data[o:o + 4], "little")
    for o in range(len(data) - 11):
        va = base + s.VirtualAddress + o
        if o % 4 and all(va + k in relocs and lo <= at(o + k) < hi for k in (0, 4, 8)):
            out.update(at(o + k) for k in (0, 4, 8))
for v in sorted(out):
    print(f"{v:08x}")
