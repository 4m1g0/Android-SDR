#!/bin/sh
# Builds the antennas application on the PC and compares it with web-sdr.  Usage: native/tests/test_antenna.sh [path to web-sdr] [random designs per type]
set -e
cd "$(dirname "$0")/.."
WEB=${1:-../../Lizard-SDR}
OUT=../build/host
mkdir -p "$OUT"
SRC="core/dsp.cpp core/antenna.cpp core/antenna_mom.cpp core/antenna_designs.cpp core/antenna_station.cpp core/antenna_level.cpp tests/antenna_cli.cpp"
F="-std=c++17 -Wall -Wextra -Icore"
g++ $F -O3 -ffast-math $SRC -o "$OUT/antenna_cli"
# the same with checked indexes
g++ $F -O1 -D_GLIBCXX_ASSERTIONS $SRC -o "$OUT/antenna_cli_checked"
if [ ! -x "$WEB/.venv/bin/python" ]; then
    echo "web-sdr not found in $WEB: comparison skipped"
    exit 0
fi
WEB=$(cd "$WEB" && pwd)
OUT=$(cd "$OUT" && pwd)
export PYTHONDONTWRITEBYTECODE=1 OPENBLAS_NUM_THREADS=1
"$WEB/.venv/bin/python" tests/compare_antenna.py "$WEB" "$OUT/antenna_cli" ${2:+"$2"}
