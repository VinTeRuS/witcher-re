#!/bin/sh
# PGO training run (headless, run it under the agent lock): BIN = a clang PGO=gen desktop build. New game to the yard,
# menu, walking; a loaded save; the first fight. Merges the counters into $W/witcher.profdata for the NDK's clang (through
# the text form, with the NDK's function hashes: pgo_hashes.sh). $W/saves/load and $W/saves/fight (with a
# sword) hold one save each; $W/game is a copy of a game tree with the F5 Lua hook (System/qa_hook.txt).
set -e
D=$(dirname "$(readlink -f "$0")")
export W=${W:-$HOME/witcher-re-data/pgo} BIN=${BIN:?} SCALE=1
export RUN=$W/run GAME=$W/game
NDK=${NDK:-$HOME/Android/Sdk/ndk/28.2.13676358}
S="$W/native_c/Users/Player/Documents/The Witcher/saves"
mkdir -p "$RUN" "$S"; rm -f "$RUN"/*.profraw
d() { timeout 30 "$D/dbg.sh" "$@" >/dev/null 2>&1 || true; }
shot() { PNG=$W/train_$1.png d png; }
walk() { for k in W W A W D W S A W; do d key $k; sleep 1; d key $k; sleep 2; done; }
# the counters are written every 60 s from Present: wait for the next write, then stop
flush() {
    n=$(grep -c 'pgo: profile written' "$RUN/witcher-native.log" || true)
    for i in $(seq 1 90); do
        [ "$(grep -c 'pgo: profile written' "$RUN/witcher-native.log" || true)" -gt "$n" ] && break; sleep 1
    done
    if [ "$(grep -c 'pgo: profile written' "$RUN/witcher-native.log" || true)" -le "$n" ]; then
        d stop; echo "no frames (GPU hang? see $RUN/run.out): run again" >&2; exit 1
    fi
    grep 'pgo: profile written' "$RUN/witcher-native.log" | tail -1
    grep -E 'FATAL|trap' "$RUN/run.out" | head -3 || true
    d stop
}
load() {  # $1 = directory with the one save to load (under its own file name)
    rm -f "$S"/*.TheWitcherSave; cp "$1"/*.TheWitcherSave "$S/"
    d start "LLVM_PROFILE_FILE=$RUN/$2-%p.profraw"
    for i in 1 2 3 4 5 6; do d key Escape; sleep 3; done
    d click 642 373; sleep 5; d click 642 117; sleep 2; d click 516 553; sleep 60
}
lua() {
    { echo 'local f = io.open("qa_out.txt","a")'; echo "$1"; echo 'f:close()'; } > "$GAME/System/Scripts/qa_cmd.lua"
    d key F5; sleep "${2:-3}"
}

# 1: menu, new game, the yard, walking
LLVM_PROFILE_FILE=$RUN/new-%p.profraw STEP=6 T=20 PNG=$W/train_yard.png "$D/scene.sh" >/dev/null 2>&1
d key Escape; sleep 3; walk; shot walk; d key Escape; sleep 5; shot menu
flush
# 2: a loaded save
load "$W/saves/load" load
shot loaded; walk; shot loadwalk
flush
# 3: first fight (god mode, sword, a drowner and a bandit; a caught Lua error = longjmp through recompiled code)
rm -f "$GAME/System/qa_out.txt"
load "$W/saves/fight" fight
d key F1; sleep 3; d click 640 610; sleep 4
lua 'f:write("err ", tostring(pcall(error, "x")), "\n") pcall(console,"dm_god 1") pcall(console,"dm_spawnitem it_stlswd_001")' 5
d click 640 640; sleep 5
lua 'f:write("spawn ", tostring(pcall(console,"dm_spawncreature cr_drown1")), tostring(pcall(console,"dm_spawncreature q0001_band03")), "\n")' 8
for i in $(seq 1 12); do
    d click 750 340; sleep 1.2; d click 640 300; sleep 0.8; d click 560 380; sleep 1.2
    [ "$i" = 4 ] && shot fight
done
shot fight2; cat "$GAME/System/qa_out.txt" || true
flush

llvm-profdata merge --text -o "$W/witcher.proftext" "$RUN"/*.profraw
llvm-profdata merge -o "$W/x86.profdata" "$W/witcher.proftext"  # for a desktop PGO=use build with the host clang
"$D/pgo_hashes.sh" "$W/witcher.proftext" "$W/witcher.profdata"
rm -f "$W/witcher.proftext" "$RUN"/*.profraw
ls -l "$W/witcher.profdata"
