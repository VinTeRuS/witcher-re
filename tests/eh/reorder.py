# clang installs the frame as `lea eax; ...; mov ecx, fs:0; mov [..], ecx; mov fs:0, eax`; MSVC 8 (the game) has the
# `lea` right before the store, which is what the recompiler looks for. Moves it there.
import re, sys

lines = open(sys.argv[1]).read().split("\n")
lea = None  # (index in out, line, register)
out = []
for line in lines:
    m = re.match(r"\s*leal\s+-?\d*\(%e[bs]p\), (%e\w\w)$", line)
    if m:
        lea = (len(out), line, m.group(1))
    elif lea and re.match(r"\s*movl\s+" + lea[2] + r", %fs:0$", line):
        del out[lea[0]]
        out.append(lea[1])
        lea = None
    elif lea and (re.search(r"\b(call|push)l?\b", line) or line.endswith(", " + lea[2])):
        lea = None  # used or overwritten: not the frame's lea
    out.append(line)
open(sys.argv[1], "w").write("\n".join(out))
