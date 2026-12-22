#!/bin/sh
# Headless benchmark scene: new campaign, the Kaer Morhen yard behind the pause menu (the one view that is the same in
# every run and in the original under Wine); prints the perf lines of T seconds.
# BIN= picks another binary (see dbg.sh), RES=1920x1080 another screen (the game's resolution is in userdata/registry.txt). Extra arguments are ENV=VAL settings.
D="$(dirname "$(readlink -f "$0")")"; export PNG=${PNG:-/tmp/witcher-scene.png}
"$D/newgame.sh" "$@" >/dev/null 2>&1
menu() { timeout 15 "$D/dbg.sh" png >/dev/null 2>&1; python3 -c "
import sys
from PIL import Image
im=Image.open('$PNG').convert('RGB'); k=im.width/1280
sys.exit(0 if all(abs(x-y)<25 for p,c in {(600,150):(107,66,47),(675,152):(173,52,24),(625,280):(204,218,193),(330,260):(57,67,41)}.items() for x,y in zip(im.getpixel((int(p[0]*k),int(p[1]*k))),c)) else 1)" 2>/dev/null; }
for i in $(seq 1 40); do menu && break; timeout 15 "$D/dbg.sh" key Escape >/dev/null 2>&1; sleep 2; done
L=${RUN:-$HOME/witcher-re-data/native_run}/witcher-native.log; n=$(wc -l < $L)
sleep ${T:-32}
tail -n +$n $L | grep '^perf: render' | tail -n +2
"$D/dbg.sh" png
