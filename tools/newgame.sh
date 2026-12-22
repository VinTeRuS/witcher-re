#!/bin/sh
# Headless: skips the intro and starts a new campaign (keyboard + mouse, easy). GPU=, SCALE= as in dbg.sh.
D="$(dirname "$(readlink -f "$0")")/dbg.sh"
SCALE=${SCALE:-1} "$D" start "$@"
for i in 1 2 3 4 5 6; do "$D" key Escape; sleep 2; done
for p in "640 326" "460 512" "370 512" "820 512"; do "$D" click $p; sleep 3; done
