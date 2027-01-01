#!/bin/sh
# Builds the APRS and radiosonde decoders on the PC and compares them with web-sdr.  Usage: native/tests/test_aprs_sonde.sh [path to web-sdr]
# Three parts run at the same time; about two minutes.
cd "$(dirname "$0")/.." || exit 1
WEB=${1:-../../Lizard-SDR}
OUT=../build/host
mkdir -p "$OUT"
F="-std=c++17 -Wall -Wextra -Icore"
APRS="core/dsp.cpp core/aprs.cpp core/aprs_modem.cpp core/aprs_parser.cpp tests/aprs_cli.cpp"
SONDE="core/dsp.cpp core/sonde.cpp core/sonde_dsp.cpp core/sonde_fec.cpp core/sonde_formats.cpp core/sonde_receiver.cpp core/sonde_tracker.cpp tests/sonde_cli.cpp"
# the second build of each has checked indexes and stops at undefined behaviour
C="-O1 -D_GLIBCXX_ASSERTIONS -fsanitize=undefined -fsanitize-trap=undefined"
{ g++ $F -O3 -ffast-math $APRS -o "$OUT/aprs_cli" && g++ $F $C $APRS -o "$OUT/aprs_cli_checked"; } & a=$!
g++ $F -O3 -ffast-math $SONDE -o "$OUT/sonde_cli" & b=$!
g++ $F $C $SONDE -o "$OUT/sonde_cli_checked" & c=$!
wait $a && wait $b && wait $c || exit 1
if [ ! -x "$WEB/.venv/bin/python" ]; then
    echo "web-sdr not found in $WEB: comparison skipped"
    exit 0
fi
WEB=$(cd "$WEB" && pwd)
OUT=$(cd "$OUT" && pwd)
export WEB OUT PYTHONDONTWRITEBYTECODE=1 OPENBLAS_NUM_THREADS=1
PARTS="aprs-modem sonde-noise sonde-band sonde-weak aprs-noise aprs-demo sonde-formats aprs-parser"
printf '%s\n' $PARTS | xargs -P 3 -I{} sh -c '
    p={}
    "$WEB/.venv/bin/python" tests/compare_${p%-*}.py "$WEB" "$OUT/${p%-*}_cli" ${p#*-} > "$OUT/$p.log" 2>&1'
fail=$?
for p in $PARTS; do
    echo "== $p"
    cat "$OUT/$p.log"
done
[ $fail = 0 ] && echo "ALL OK" || echo "THERE ARE FAILURES"
exit $fail
