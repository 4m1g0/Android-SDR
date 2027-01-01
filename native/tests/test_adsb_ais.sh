#!/bin/sh
# Builds the ADS-B and AIS decoders on the PC and compares them with web-sdr.  Usage: native/tests/test_adsb_ais.sh [path to web-sdr]
set -e
cd "$(dirname "$0")/.."
WEB=${1:-../../Lizard-SDR}
OUT=../build/host
mkdir -p "$OUT"
F="-std=c++17 -Wall -Wextra -Icore"
ADSB="core/dsp.cpp core/adsb.cpp core/adsb_modes.cpp tests/adsb_cli.cpp"
AIS="core/dsp.cpp core/ais.cpp core/ais_modem.cpp core/ais_parser.cpp tests/ais_cli.cpp"
g++ $F -O3 -ffast-math $ADSB -o "$OUT/adsb_cli"
g++ $F -O3 -ffast-math $AIS -o "$OUT/ais_cli"
# the same with checked indexes
g++ $F -O1 -D_GLIBCXX_ASSERTIONS $ADSB -o "$OUT/adsb_cli_checked"
g++ $F -O1 -D_GLIBCXX_ASSERTIONS $AIS -o "$OUT/ais_cli_checked"
if [ ! -x "$WEB/.venv/bin/python" ]; then
    echo "web-sdr not found in $WEB: comparison skipped"
    exit 0
fi
WEB=$(cd "$WEB" && pwd)
OUT=$(cd "$OUT" && pwd)
export PYTHONDONTWRITEBYTECODE=1 OPENBLAS_NUM_THREADS=2
"$WEB/.venv/bin/python" tests/compare_adsb.py "$WEB" "$OUT/adsb_cli"
"$WEB/.venv/bin/python" tests/compare_ais.py "$WEB" "$OUT/ais_cli"
