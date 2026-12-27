#!/bin/sh
# Regenerates the main image (witcher.exe at its own base) into build/recomp/all; unchanged files keep their time stamp.
cd "$(dirname "$(readlink -f "$0")")/.." || exit 1
T=build/recomp/all.new; rm -rf $T; mkdir -p $T build/recomp/all
python3 -I third_party/recompkit/recomp/recomp.py -j 4 --volatile-fp --abi-calls --guard-disp --no-ret-target --abi-flags --report-unsupported build/unsupported.json --functions all --split 400 --out $T > build/recomp_all.log 2>&1 || { echo FAILED; exit 1; }
rsync -rc --delete -i $T/ build/recomp/all/ | wc -l; rm -rf $T
tail -3 build/recomp_all.log
