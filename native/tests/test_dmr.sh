#!/bin/sh
# Builds the DMR decoder on the PC and compares it with the Python original.  Usage: native/tests/test_dmr.sh [path to web-sdr [group ...]]
# All the groups of compare_dmr.py take about three minutes; calls, content, voice, demo, noise and limit can be run one by one.
set -e
cd "$(dirname "$0")/.."
WEB=${1:-../../Lizard-SDR}
[ $# -eq 0 ] || shift
OUT=../build/host
M=third_party/mbelib
mkdir -p "$OUT/mbe"
for f in ambe3600x2450 ecc mbelib; do gcc -O2 -w -Drand=mbe_noise -I$M -c $M/$f.c -o "$OUT/mbe/$f.o"; done     # no -ffast-math here
SRC="core/dmr.cpp core/dmr_coding.cpp core/dmr_dsp.cpp core/dmr_parser.cpp core/dmr_tracker.cpp core/dmr_voice.cpp core/dsp.cpp tests/dmr_cli.cpp"
F="-std=c++17 -Wall -Wextra -Icore -I$M"
g++ $F -O3 -ffast-math $SRC "$OUT"/mbe/*.o -o "$OUT/dmr_cli"
g++ $F -O1 -D_GLIBCXX_ASSERTIONS $SRC "$OUT"/mbe/*.o -o "$OUT/dmr_cli_checked"
if [ -x "$WEB/.venv/bin/python" ]; then
    "$WEB/.venv/bin/python" tests/compare_dmr.py "$(cd "$WEB" && pwd)" "$(cd "$OUT" && pwd)/dmr_cli" "$(cd "$OUT" && pwd)/dmr_cli_checked" "$@"
else
    echo "web-sdr not found in $WEB: comparison with the Python decoder skipped"
fi
