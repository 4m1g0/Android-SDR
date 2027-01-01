#!/bin/sh
# Builds the native core on the PC and tests it.  Usage: native/tests/run.sh [path to web-sdr]
# The rest have their own: test_adsb_ais.sh, test_dmr.sh, test_tetra.sh, test_antenna.sh, test_lora.sh, test_aprs_sonde.sh, test_sat.sh, test_ism.sh, test_hackrf.sh.
cd "$(dirname "$0")/.." || exit 1
WEB=${1:-../../Lizard-SDR}
OUT=../build/host
F="-std=c++17 -Wall -Wextra -Icore -O3 -ffast-math"
APPS="core/dsp.cpp core/rds.cpp core/engine.cpp core/demo_source.cpp core/sweep.cpp core/scanner.cpp"
mkdir -p "$OUT"
rm -rf "$OUT/scan" && mkdir "$OUT/scan"
g++ $F core/dsp.cpp tests/dsp_cli.cpp -o "$OUT/dsp_cli" & a=$!
g++ $F $APPS tests/engine_test.cpp -o "$OUT/engine_test" -pthread & b=$!
g++ $F $APPS tests/apps_cli.cpp -o "$OUT/apps_cli" -pthread & c=$!
g++ $F $APPS tests/scanner_test.cpp -o "$OUT/scanner_test" -pthread & d=$!
g++ $F core/dsp.cpp core/rds.cpp tests/rds_cli.cpp -o "$OUT/rds_cli" & e=$!
wait $a && wait $b && wait $c && wait $d && wait $e || exit 1
fail=0
PY=$WEB/.venv/bin/python
"$OUT/engine_test" > "$OUT/1.log" 2>&1 & a=$!
"$OUT/scanner_test" "$OUT/scan" > "$OUT/2.log" 2>&1 & b=$!
if [ -x "$PY" ]; then
    WEB=$(cd "$WEB" && pwd)
    PY=$WEB/.venv/bin/python
    "$PY" tests/compare.py "$WEB" "$OUT/dsp_cli" > "$OUT/3.log" 2>&1 & c=$!
    "$PY" tests/compare_apps.py "$WEB" "$OUT/apps_cli" > "$OUT/4.log" 2>&1 & d=$!
    "$PY" tests/compare_rds.py "$WEB" "$OUT/rds_cli" > "$OUT/5.log" 2>&1 & e=$!
    wait $c || fail=1
    wait $e || fail=1
    wait $d || fail=1
else
    echo "web-sdr not found in $WEB: comparison with Python skipped" | tee "$OUT/3.log" "$OUT/4.log" > "$OUT/5.log"
fi
wait $a || fail=1
wait $b || fail=1
cat "$OUT/1.log" "$OUT/2.log" "$OUT/3.log" "$OUT/4.log" "$OUT/5.log"
[ $fail = 0 ] && echo "ALL OK" || echo "THERE ARE FAILURES"
exit $fail
