#!/usr/bin/env python3
# syms.py 0xOFF ... : host offsets from "crash: #NN ... witcher-native+0xOFF" -> f_<guest va> (+ Ghidra name)
import subprocess, sys, bisect, csv, os
exe = os.path.expanduser("~/witcher-re/build/native/witcher-native")
syms = []
for l in subprocess.run(["nm", "-n", exe], capture_output=True, text=True).stdout.splitlines():
    p = l.split()
    if len(p) == 3 and p[1] in "tT": syms.append((int(p[0], 16), p[2]))
addrs = [a for a, _ in syms]
names = {}
for f in ("functions.csv", "d3dx9_35/functions.csv", "msvcp80/functions.csv", "commonlibs/functions.csv", "mss32/functions.csv", "binkw32/functions.csv",
          "mssmp3/functions.csv", "mssogg/functions.csv", "mssdsp/functions.csv"):
    for r in csv.reader(open(os.path.expanduser("~/witcher-re/re/" + f))):
        names[r[0]] = r[4]
for a in sys.argv[1:]:
    v = int(a, 16); i = bisect.bisect_right(addrs, v) - 1
    n = syms[i][1]
    g = n[2:] if n.startswith("f_") else ""
    print(a, n, names.get(g, ""))
