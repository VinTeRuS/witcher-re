#!/bin/sh
# pgo_hashes.sh IN.proftext OUT.profdata (run under the agent lock): an indexed profile whose function hashes are
# the NDK clang's (see pgo_hashes.py). Compiles the generated code's front end only, a few minutes.
set -e
D=$(dirname "$(readlink -f "$0")"); IN=$(readlink -f "$1"); OUT=$(readlink -f "$2")
export O="$OUT.d" R="$D/../third_party/recompkit/runtime" T="${NDK:-$HOME/Android/Sdk/ndk/28.2.13676358}/toolchains/llvm/prebuilt/linux-x86_64/bin"
rm -rf "$O"; mkdir "$O"  # one file each: parallel writers cut each other's long lines
ls "$D"/../build/recomp/*/*.c | xargs -P2 -I{} sh -c '
  f=$1; case $f in */all/*) x=-DRECOMP_TSO_FAULT;; *) x=;; esac
  "$T"/aarch64-linux-android26-clang -std=c11 -O0 -S -emit-llvm -o - -fsigned-char -march=armv8.2-a+rcpc -DRECOMP_TSO $x \
    -DRECOMP_FLAT_MEMORY -DRECOMP_GUEST_BASE=0x1000000000ull -I"$R" -fprofile-instr-generate -w "$f" |
    grep "^@\"\?__prof[cd]_" | awk -v f="${f##*/}" "{print f \" \" \$0}" > "$O/$(echo "$f" | tr / _)"' _ {}
cat "$O"/* > "$OUT.dump"
python3 -I "$D/pgo_hashes.py" "$IN" "$OUT.proftext" "$OUT.dump"
"$T"/llvm-profdata merge -o "$OUT" "$OUT.proftext"
rm -rf "$O" "$OUT.dump" "$OUT.proftext"
