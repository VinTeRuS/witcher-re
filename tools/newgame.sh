#!/bin/sh
# STEP=seconds between the presses (a slow build needs more).
# Headless: skips the intro and starts a new campaign (keyboard + mouse, easy). GPU=, SCALE= as in dbg.sh.
D="$(dirname "$(readlink -f "$0")")/dbg.sh"
SCALE=${SCALE:-1} "$D" start "$@"
for i in 1 2 3 4 5 6; do "$D" key Escape; sleep ${STEP:-2}; done
W=${RES:-1280x720}; W=${W%x*}  # the menu is laid out for 1280x720 and scales with a 16:9 RES
for p in "640 326" "460 512" "370 512" "820 512"; do "$D" click $((${p% *} * W / 1280)) $((${p#* } * W / 1280)); sleep 3; done
