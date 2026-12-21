#!/bin/sh
# Builds guest.cpp into a PE32 with MSVC EH data, recompiles it with recompkit, links it with the host's objects and
# runs it headless. From the repo root: tests/eh/run.sh   (needs the NDK's clang/lld-link and the desktop DXVK)
# RECOMPKIT=<dir> uses another recompiler; run_seh3 needs the EH3 landing support.
set -e
cd "$(dirname "$(readlink -f "$0")")/../.."
ROOT=$PWD
T=$ROOT/tests/eh
B=$ROOT/build/eh_test
NDK=${NDK:-$HOME/Android/Sdk/ndk/28.2.13676358}
LLVM=$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin
DXVK=${DXVK:-$HOME/witcher-re-data/deps/dxvk}
RK=${RECOMPKIT:-third_party/recompkit}
rm -rf "$B"; mkdir -p "$B/re" "$B/gen" "$B/obj"
for l in msvcr80 kernel32 testhost; do $LLVM/llvm-dlltool -m i386 -k -d $T/$l.def -l $B/$l.lib; done
CL="$LLVM/clang --target=i686-pc-windows-msvc"
for s in guest; do
    $CL -S -O1 -fexceptions -fcxx-exceptions -fms-extensions -fms-compatibility -fno-stack-protector -fno-builtin \
        -mno-sse -w -o $B/$s.s $T/$s.cpp
    python3 -I $T/reorder.py $B/$s.s
    $CL -c -w -o $B/$s.obj $B/$s.s
done
$CL -c -w -o $B/seh.obj $T/seh.s
$LLVM/lld-link /nologo /nodefaultlib /noentry /dll /base:0x400000 /dynamicbase:no /safeseh:no /map:$B/test.map \
    /export:run /export:run_uncaught /export:run_seh3 /export:run_seh4 /out:$B/test.dll $B/guest.obj $B/seh.obj \
    $B/msvcr80.lib $B/kernel32.lib $B/testhost.lib
python3 -I $T/build.py $B/test.dll $B/test.map $B/re/functions.csv $B/re/cont.txt
printf 'IMAGE = "%s"\nFUNCTIONS_CSV = "%s"\nEXTRA_FUNCTIONS = "%s"\n' $B/test.dll $B/re/functions.csv $B/re/extra.txt > $B/game.py
RECOMP_ROOT=$B RECOMP_CONFIG=$B/game.py python3 $RK/recomp/data_entries.py > $B/entries.log
cat $B/re/cont.txt >> $B/re/extra.txt
RECOMP_ROOT=$B RECOMP_CONFIG=$B/game.py python3 -I $RK/recomp/recomp.py --config $B/game.py \
    --functions all --split 400 --out $B/gen > $B/recomp.log
FLAGS="-DRECOMP_FLAT_MEMORY -DRECOMP_GUEST_BASE=0x1000000000ull -fsigned-char -Ithird_party/recompkit/runtime"
for f in $B/gen/*.c; do
    gcc -std=c11 -O1 -fno-strict-aliasing -fwrapv -w $FLAGS -c -o $B/obj/$(basename $f .c).o $f
done
make -s -C src/native -j2 $(cd src/native && ls *.cpp | grep -v turnip_probe | sed 's|\(.*\)\.cpp|../../build/native/\1.o|') > /dev/null
INC="-Isrc/native -I$DXVK/include/native/directx -I$DXVK/include/native/windows -I$DXVK/include/native/wsi"
g++ -std=c++17 -O1 $FLAGS $INC -c -o $B/obj/harness.o $T/harness.cpp
g++ -std=c++17 -O2 $FLAGS $INC -Dmain=witcher_main -c -o $B/obj/main.o src/native/main.cpp
g++ -o $B/eh_test $B/obj/*.o $(ls build/native/*.o | grep -v '/main\.o$') -pthread \
    -L$DXVK/build-native/src/d3d9 -Wl,-rpath,$DXVK/build-native/src/d3d9 -ldxvk_d3d9 -lSDL2
cd $B
./eh_test test.dll run
echo "--- uncaught (must abort with the type, what() and a stack)"
./eh_test test.dll run_uncaught && { echo "FAIL: returned"; exit 1; } || echo "aborted as expected ($?)"
echo "--- SEH"
./eh_test test.dll run_seh4
./eh_test test.dll run_seh3
