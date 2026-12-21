# functions.csv for the recompiler from lld-link's map, plus clang's catch continuations (its funclet epilogues are
# not the `mov eax, imm; ret` of MSVC that data_entries.py looks for).
import re, struct, sys
import capstone, pefile

pe = pefile.PE(sys.argv[1])
base = pe.OPTIONAL_HEADER.ImageBase
text = pe.sections[0]
lo, hi = base + text.VirtualAddress, base + text.VirtualAddress + text.Misc_VirtualSize
syms = {}
for line in open(sys.argv[2]):
    m = re.match(r"\s*0001:[0-9a-f]{8}\s+(\S+)\s+([0-9a-f]{8,16})\s", line)
    if m and lo <= int(m.group(2), 16) < hi:
        syms.setdefault(int(m.group(2), 16), m.group(1))
starts = sorted(syms) + [hi]
with open(sys.argv[3], "w") as out:
    out.write("entry,size,is_thunk,namespace,name,source_files\n")
    for a, b in zip(starts, starts[1:]):
        if "$" not in syms[a]:  # funclets are left for data_entries.py to find, as in the game
            out.write(f"{a:08x},{b - a},false,Global,{syms[a].replace(',', '_')},\n")
cs = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
cont = set()
data = text.get_data()
for a, b in zip(starts, starts[1:]):
    if "$" in syms[a] or syms[a].startswith("?catch"):
        for i in cs.disasm(data[a - lo:b - lo], a):
            m = re.fullmatch(r"eax, (0x[0-9a-f]+)", i.op_str)
            if i.mnemonic == "mov" and m and lo <= int(m.group(1), 16) < hi:
                cont.add(int(m.group(1), 16))
open(sys.argv[4], "w").write("".join(f"{c:x}\n" for c in sorted(cont)))
