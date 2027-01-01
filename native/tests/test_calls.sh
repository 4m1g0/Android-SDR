#!/bin/sh
# Recording of the TETRA and DMR calls of every slot at the same time.  Usage: native/tests/test_calls.sh [path to web-sdr]
# TETRA needs the ETSI codec: python3 native/tetra_codec/fetch.py
set -e
cd "$(dirname "$0")/.."
WEB=${1:-../../Lizard-SDR}
OUT=../build/host
M=third_party/mbelib
mkdir -p "$OUT/mbe"
for f in ambe3600x2450 ecc mbelib; do gcc -O2 -w -Drand=mbe_noise -I$M -c $M/$f.c -o "$OUT/mbe/$f.o"; done
VOICE=
if [ -f tetra_codec/etsi/tetra_op.c ]; then
    gcc -fwrapv -fno-strict-aliasing -w -O2 -c tetra_codec/tetra_codec.c -o "$OUT/tetra_codec.o"
    VOICE="-DHAVE_TETRA_CODEC -Itetra_codec $OUT/tetra_codec.o"
fi
g++ -std=c++17 -Wall -Wextra -Icore -I$M -O2 -ffast-math -D_GLIBCXX_ASSERTIONS core/engine.cpp core/rds.cpp core/sweep.cpp core/scanner.cpp core/dsp.cpp \
    core/tetra*.cpp core/dmr*.cpp tests/calls_test.cpp "$OUT"/mbe/*.o $VOICE -o "$OUT/calls_test" -pthread
"$WEB/.venv/bin/python" tests/check_calls.py "$(cd "$WEB" && pwd)" "$(cd "$OUT" && pwd)"
