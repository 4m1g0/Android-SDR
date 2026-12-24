#!/bin/sh
# The past of the radio (rewind.cpp).
cd "$(dirname "$0")/.." || exit 1
OUT=../build/host
F="-std=c++17 -Wall -Wextra -Icore -O3 -ffast-math"
mkdir -p "$OUT/rewind"
g++ $F core/dsp.cpp core/rds.cpp core/engine.cpp core/demo_source.cpp core/rewind.cpp core/sweep.cpp core/scanner.cpp tests/rewind_test.cpp -o "$OUT/rewind_test" -pthread && "$OUT/rewind_test" "$OUT/rewind"
