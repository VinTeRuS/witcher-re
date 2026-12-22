#!/bin/sh
# Rebuilds the extra function entries of all images (after a Ghidra export, before regen.sh / regen_extra.sh):
# recompkit data_entries (code pointers in data, EH/SEH), junk filter, then jump targets inside unrolled copy runs.
# entries.sh [game d3dx9_35 ...]   default: all, side by side
cd "$(dirname "$(readlink -f "$0")")/.." || exit 1
one() {
  if [ "$1" = game ]; then
    img="${WITCHERRE_EXE:-$HOME/.wine/drive_c/GOG Games/The Witcher Enhanced Edition/System/witcher.exe}"; out=re/extra_functions.txt
  else
    case $1 in mssmp3|mssogg) x=asi;; mssdsp) x=flt;; *) x=dll;; esac
    img="${WITCHERRE_EXTRA_DIR:-$HOME/witcher-re-data/extra}/$1.$x"; out=re/$1/extra_functions.txt
  fi
  touch "$out"
  RECOMP_CONFIG=tools/recomp/$1.py python3 -I third_party/recompkit/recomp/data_entries.py | tail -1
  python3 -I tools/filter_entries.py "$img" "$out"
  python3 -I tools/run_entries.py "$img" >> "$out"
}
for i in ${*:-game d3dx9_35 msvcp80 commonlibs mss32 binkw32 mssmp3 mssogg mssdsp}; do one $i & done
wait
