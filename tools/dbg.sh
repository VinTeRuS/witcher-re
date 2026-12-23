#!/bin/sh
# Persistent debug session. Usage:
#   dbg.sh start [ENV=VAL ...]   start the game headless in the background (time_scale 4 by default)
#                                SHIM=noput.so (tools/noput.c) leaves out the copying to the virtual screen
#   dbg.sh stop
#   dbg.sh <command ...>         send one command (u32 A [N] | mem A N | str A | key NAME | click X Y | shot | ping)
#   dbg.sh png                   screenshot -> $PNG (default /tmp/witcher-shot.png)
SELF=$(readlink -f "$0")
D=${RUN:-$HOME/witcher-re-data/native_run}
P=$D/dbg
case "$1" in
start)
    shift
    "$SELF" stop >/dev/null 2>&1
    cd $D || exit 1
    rm -f $P.out $P.cmd
    env ${SHIM:+LD_PRELOAD=$SHIM} DXVK_FILTER_DEVICE_NAME=${GPU:-Intel} WITCHERRE_CREDIT="The Witcher Android port by VinTeRuS" WITCHERRE_AUDIO=${AUDIO:-0} WITCHERRE_WINDOWED=1 WITCHERRE_IGNORE_FOCUS=1 \
        WITCHERRE_TIME_SCALE=${SCALE:-4} WITCHERRE_DBG=$P SDL_VIDEODRIVER=x11 MESA_VK_WSI_DEBUG=sw SDL_AUDIODRIVER=dummy "$@" \
        nohup nice -n 5 ${PIN:+taskset -c $PIN} xvfb-run -a -s "-screen 0 ${RES:-1280x720}x24" ${BIN:-$HOME/witcher-re/build/native/witcher-native} ${GAME:-$HOME/witcher-re-data/game} > run.out 2>&1 &
    for i in $(seq 1 240); do [ -p $P.cmd ] && break; sleep 0.5; done
    "$SELF" ping
    ;;
stop)
    for p in $(pgrep -x witcher-native); do [ "$(readlink /proc/$p/cwd)" = "$(readlink -f "$D")" ] && kill -KILL $p; done; rm -f $P.cmd $P.out; echo stopped
    ;;
png)
    "$SELF" shot >/dev/null
    python3 -W ignore -c "
from PIL import Image
Image.open('$D/shot_now.ppm').save('${PNG:-/tmp/witcher-shot.png}')"
    echo ${PNG:-/tmp/witcher-shot.png}
    ;;
*)
    : > $P.out
    echo "$*" > $P.cmd
    for i in $(seq 1 100); do grep -q '<<done>>' $P.out 2>/dev/null && break; sleep 0.1; done
    grep -v '<<done>>' $P.out
    ;;
esac
