#!/bin/sh
# Headless run (no window on the user's screen, no sound): run-headless.sh [seconds]
T=${1:-120}
R="$(dirname "$(readlink -f "$0")")/.."; cd ~/witcher-re-data/native_run || exit 1
DXVK_FILTER_DEVICE_NAME=${GPU:-Intel} DXVK_CONFIG="d3d9.presentInterval = 0" WITCHERRE_CREDIT="The Witcher Android port by VinTeRuS" WITCHERRE_AUDIO=${AUDIO:-0} WITCHERRE_WINDOWED=1 SDL_VIDEODRIVER=x11 \
MESA_VK_WSI_DEBUG=sw SDL_AUDIODRIVER=dummy timeout -s KILL "$T" nice -n 19 xvfb-run -a -s "-screen 0 1280x720x24" \
"$R/build/native/witcher-native" ~/witcher-re-data/game > run.out 2>&1
echo rc=$?; tail -${LINES_TAIL:-25} witcher-native.log
