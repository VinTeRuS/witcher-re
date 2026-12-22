#!/usr/bin/env python3
"""Inclusive profile from cpu_stacks.bin (WITCHERRE_CPU_PROFILE=2): prof_stacks.py BINARY [stacks file] [ms per frame].
Prints the call tree of the main thread above 2 % and the functions by inclusive time."""
import bisect, collections, os, struct, subprocess, sys
exe = sys.argv[1]
path = sys.argv[2] if len(sys.argv) > 2 else os.path.expanduser("~/witcher-re-data/native_run/cpu_stacks.bin")
ms = float(sys.argv[3]) if len(sys.argv) > 3 else 100.0
raw = open(path, "rb").read()
base, depth = struct.unpack_from("<2Q", raw)
nm = sorted((int(a, 16), n) for a, t, n in (l.split(None, 2) for l in subprocess.run(["nm", "-C", exe], capture_output=True, text=True).stdout.splitlines() if len(l.split(None, 2)) == 3) if t in "tTwW")
adr = [a for a, _ in nm]
end = adr[-1] + 0x10000
def name(pc):
    off = pc - base
    if not 0 <= off < end:
        return "<outside>"
    return nm[max(bisect.bisect_right(adr, off - 1) - 1, 0)][1].split("(")[0]
root = lambda: [0, collections.defaultdict(root)]
tree, incl, self_, n = root(), collections.Counter(), collections.Counter(), 0
for i in range(16, len(raw) - depth * 8 + 1, depth * 8):
    pcs = [p for p in struct.unpack_from(f"<{depth}Q", raw, i) if p]
    names = [name(p) for p in pcs[2:]]  # (the handler and the signal frame)
    if not names:
        continue
    n += 1
    self_[names[0]] += 1
    for x in set(names):
        incl[x] += 1
    node = tree
    for x in reversed(names):
        node = node[1][x]
        node[0] += 1
def show(node, d):
    for k, c in sorted(node[1].items(), key=lambda kv: -kv[1][0]):
        if c[0] * 50 >= n:
            print(f"{c[0] * ms / n:6.2f} {'| ' * d}{k}")
            show(c, d + 1)
print(n, "samples")
show(tree, 0)
print("--- inclusive")
for k, c in incl.most_common(90):
    print(f"{c * ms / n:6.2f} self {self_[k] * ms / n:5.2f} {k}")
