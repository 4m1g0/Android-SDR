#!/bin/sh
# Builds the TETRA decoder on the PC and compares it with the Python original.  Usage: native/tests/test_tetra.sh [path to web-sdr]
# The voice needs the ETSI codec: python3 native/tetra_codec/fetch.py
set -e
cd "$(dirname "$0")/.."
WEB=${1:-../../web-sdr}
OUT=../build/host
mkdir -p "$OUT"
SRC="core/tetra.cpp core/tetra_coding.cpp core/tetra_charsets.cpp core/tetra_mac.cpp core/tetra_phy.cpp core/dsp.cpp tests/tetra_cli.cpp"
F="-std=c++17 -Wall -Wextra -Icore"
g++ $F -O3 -ffast-math $SRC -o "$OUT/tetra_cli_novoice"
VOICE=
if [ -f tetra_codec/etsi/tetra_op.c ]; then
    C="gcc -fwrapv -fno-strict-aliasing -w"
    $C -O2 -c tetra_codec/tetra_codec.c -o "$OUT/tetra_codec.o"
    $C -O2 -shared -fPIC tetra_codec/tetra_codec.c -o "$OUT/libtetra_codec.so"
    VOICE="-DHAVE_TETRA_CODEC -Itetra_codec $OUT/tetra_codec.o"
fi
g++ $F -O3 -ffast-math $SRC $VOICE -o "$OUT/tetra_cli"
# Undefined behaviour and bad indices stop this one (the traps need no sanitizer library).
g++ $F -O1 -D_GLIBCXX_ASSERTIONS -fsanitize=undefined -fsanitize-trap=all $SRC $VOICE -o "$OUT/tetra_cli_checked"
if [ -x "$WEB/.venv/bin/python" ]; then
    "$WEB/.venv/bin/python" tests/compare_tetra.py "$(cd "$WEB" && pwd)" "$(cd "$OUT" && pwd)"
else
    echo "web-sdr not found in $WEB: comparison with the Python decoder skipped"
fi
