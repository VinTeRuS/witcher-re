#!/usr/bin/env python3
"""lld --symbol-ordering-file for libmain.so from a PC gameplay profile, so the code a frame runs lies together.

  tools/symbol_order.py PC_BINARY ARM_LIB cpu_stacks.bin... > src/native/android.order

The stacks come from a PC run with WITCHERRE_CPU_PROFILE=2 (the guest functions have the same names on both). Callers
and callees are clustered (C3) and clusters ordered by samples per byte; every other function follows in ARM_LIB's
order, which keeps lld's own call graph order for them (an ordering file turns that sort off)."""
import bisect, collections, os, struct, subprocess, sys

NM = os.path.expanduser("~/Android/Sdk/ndk/28.2.13676358/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-nm")
CLUSTER = 32 * 1024  # bytes; larger clusters stop merging

def functions(nm, path):
    out = subprocess.run([nm, "-S", "-n", "--defined-only", path], capture_output=True, text=True, check=True).stdout
    return [(int(p[0], 16), int(p[1], 16), p[3]) for p in (l.split() for l in out.splitlines())
            if len(p) == 4 and p[2] in "tTwW"]

def main():
    pc, arm, *stacks = sys.argv[1:]
    syms = functions("nm", pc)
    adr = [s[0] for s in syms]
    size = {}
    order = functions(NM, arm)
    for _, s, n in order:
        size.setdefault(n, s)
    self_, incl, edges = collections.Counter(), collections.Counter(), collections.Counter()
    for path in stacks:
        raw = open(path, "rb").read()
        base, depth = struct.unpack_from("<2Q", raw)
        for i in range(16, len(raw) - depth * 8 + 1, depth * 8):
            names = []
            for k, p in enumerate(q for q in struct.unpack_from(f"<{depth}Q", raw, i) if q):
                if k < 2:  # the handler and the signal frame
                    continue
                off = p - base - (k > 2)  # return addresses point after the call
                j = bisect.bisect_right(adr, off) - 1
                ok = j >= 0 and off < adr[j] + syms[j][1]
                names.append(syms[j][2] if ok else None)
            if names and names[0] in size:
                self_[names[0]] += 1
            for n in {n for n in names if n in size}:
                incl[n] += 1
            for callee, caller in {(a, b) for a, b in zip(names, names[1:]) if a in size and b in size and a != b}:
                edges[caller, callee] += 1
    weight = {n: self_[n] + incl[n] * 1e-3 for n in incl}
    caller = {}
    for (a, b), w in sorted(edges.items()):
        if w > caller.get(b, (0, ""))[0]:
            caller[b] = (w, a)
    cluster = {n: [n] for n in weight}
    of = {n: n for n in weight}
    bytes_ = {n: size[n] for n in weight}
    for n in sorted(weight, key=lambda n: (-weight[n], n)):
        if n not in caller:
            continue
        a, b = of[caller[n][1]], of[n]
        if a == b or bytes_[a] + bytes_[b] > CLUSTER:
            continue
        for m in cluster[b]:
            of[m] = a
        cluster[a] += cluster.pop(b)
        bytes_[a] += bytes_.pop(b)
    listed = [n for c in sorted(cluster, key=lambda c: (-sum(weight[m] for m in cluster[c]) / bytes_[c], c))
              for n in cluster[c]]
    seen = set(listed)
    for _, _, n in order:
        if n not in seen and not n.startswith("$"):
            seen.add(n)
            listed.append(n)
    print("\n".join(listed))
    print(f"{sum(self_.values())} leaf samples, {len(weight)} functions seen, {sum(size[n] for n in weight)} bytes",
          file=sys.stderr)

main()
