#!/usr/bin/env python3
# pgo_hashes.py IN.proftext OUT.proftext DUMP: a newer host clang hashes some functions' control flow differently from
# the NDK's, which then drops their counters ("mismatched data"). DUMP holds the NDK's own __profd_/__profc_ lines
# ("file.c @..." per line, tools/pgo_hashes.sh); records whose counter number agrees get the NDK's hash.
import re
import sys

src, out, dump = sys.argv[1:]
hashes, counts = {}, {}
for line in open(dump):
    m = re.match(r'(\S+) @"?__prof([cd])_([^"\s]+?)"? = ', line)
    if not m:
        continue
    f, kind, name = m.groups()
    if name.startswith((f + "_", f + ":")):  # static function
        name = f + ":" + name[len(f) + 1:]
    if kind == "c":
        counts[name] = int(re.search(r"\[(\d+) x i64\]", line).group(1))
    else:
        hashes[name] = int(re.search(r"\} \{ i64 -?\d+, i64 (-?\d+),", line).group(1)) % 2**64
assert hashes, "no __profd_ lines in the dump"
changed = other = 0
records = open(src).read().split("\n\n")
for i, rec in enumerate(records):
    lines = rec.split("\n")
    data = [n for n, x in enumerate(lines) if x and not x.startswith(("#", ":"))]
    if len(data) < 3 or lines[data[0]] not in hashes:
        continue
    name, old, num = lines[data[0]], int(lines[data[1]], 0), int(lines[data[2]])
    if old != hashes[name]:
        if num == counts.get(name):
            lines[data[1]] = str(hashes[name])
            records[i] = "\n".join(lines)
            changed += 1
        else:
            other += 1
open(out, "w").write("\n\n".join(records))
print(f"{len(hashes)} functions hashed, {changed} records rewritten, {other} left (counter numbers differ)")
