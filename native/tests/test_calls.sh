#!/bin/sh
# Recording of the DMR calls of every slot at the same time.  Usage: native/tests/test_calls.sh [path to web-sdr]
set -e
cd "$(dirname "$0")/.."
WEB=${1:-../../Lizard-SDR}
OUT=../build/host
M=third_party/mbelib
mkdir -p "$OUT/mbe"
for f in ambe3600x2450 ecc mbelib; do gcc -O2 -w -Drand=mbe_noise -I$M -c $M/$f.c -o "$OUT/mbe/$f.o"; done
g++ -std=c++17 -Wall -Wextra -Icore -I$M -O2 -ffast-math -D_GLIBCXX_ASSERTIONS core/engine.cpp core/rds.cpp core/sweep.cpp core/scanner.cpp core/dsp.cpp \
    core/dmr*.cpp tests/calls_test.cpp "$OUT"/mbe/*.o -o "$OUT/calls_test" -pthread
"$WEB/.venv/bin/python" tests/check_calls.py "$(cd "$WEB" && pwd)" "$(cd "$OUT" && pwd)"
