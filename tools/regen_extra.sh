#!/bin/sh
# Regenerates the extra image images (DLLs next to the exe and MSVC/DirectX runtimes; bases as in kernel32.cpp g_extra). Unchanged files keep their mtime.
cd "$(dirname "$(readlink -f "$0")")/.." || exit 1
one() {
  i=${1%:*}; b=${1#*:}
  mkdir -p build/recomp/$i
  T=${TMPDIR:-/tmp}/witcher_${i}_old; rm -rf "$T"; cp -a build/recomp/$i "$T"; rm -f build/recomp/$i/*.c
  case $i in d3dx9_35|msvcp80|commonlibs) o="--volatile-fp --abi-calls";; *) o=;; esac  # Miles and Bink have hand-written assembly
  python3 -I third_party/recompkit/recomp/recomp.py $o --guard-disp --no-ret-target --config tools/recomp/$i.py --functions all --split 400 --base $b --out build/recomp/$i > build/recomp_$i.log 2>&1 || echo "FAILED $i"
  n=0; for f in build/recomp/$i/*.c; do x=$(basename $f); if cmp -s $f $T/$x; then touch -r $T/$x $f; else n=$((n+1)); fi; done
  echo "$i: changed $n of $(ls build/recomp/$i/*.c | wc -l)"; rm -rf "$T"
}
for x in ${*:-d3dx9_35:0x10000000 msvcp80:0x10400000 commonlibs:0x10500000 mss32:0x10600000 binkw32:0x10700000 mssmp3:0x10780000 mssogg:0x107b0000 mssdsp:0x107d0000}; do one $x; done
echo extras-done
