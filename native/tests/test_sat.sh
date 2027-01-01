#!/bin/sh
# Builds the satellite decoder on the PC and compares it with web-sdr.  Usage: native/tests/test_sat.sh [path to web-sdr] [folder of a build]
# With a folder, tests the sat_cli, sat_cli_checked and sat_orbit_cli that are there (e.g. made with clang).
set -e
cd "$(dirname "$0")/.."
WEB=${1:-../../Lizard-SDR}
OUT=../build/host
mkdir -p "$OUT"
OUT=$(cd "$OUT" && pwd)
BIN=${2:-$OUT}
if [ -z "$2" ]; then
    F="-std=c++17 -Wall -Wextra -Icore"
    SAT="core/dsp.cpp core/sat.cpp core/sat_orbit.cpp core/sat_apt.cpp core/sat_sstv.cpp core/sat_lrpt.cpp core/sat_lrpt_code.cpp tests/sat_cli.cpp"
    g++ $F -O3 -ffast-math $SAT -o "$OUT/sat_cli" & a=$!
    g++ $F -O1 -D_GLIBCXX_ASSERTIONS $SAT -o "$OUT/sat_cli_checked" & b=$!        # with checked indexes
    g++ $F -O3 -ffast-math core/sat_orbit.cpp tests/sat_orbit_cli.cpp -o "$OUT/sat_orbit_cli" & c=$!
    wait $a && wait $b && wait $c
fi
if [ ! -x "$WEB/.venv/bin/python" ]; then
    echo "web-sdr not found in $WEB: comparison skipped"
    exit 0
fi
WEB=$(cd "$WEB" && pwd)
export PYTHONDONTWRITEBYTECODE=1 OPENBLAS_NUM_THREADS=1
part() {                                            # one after another; each one leaves its output in a file
    r=0
    for p in "$@"; do "$WEB/.venv/bin/python" tests/compare_sat.py "$WEB" "$BIN" "$p" > "$OUT/sat_$p.log" 2>&1 || r=1; done
    return $r
}
fail=0
part orbit sstv lrpt2 & a=$!
part modes lrpt & b=$!
part apt robust & c=$!
wait $a || fail=1
wait $b || fail=1
wait $c || fail=1
for p in orbit sstv modes apt lrpt lrpt2 robust; do cat "$OUT/sat_$p.log"; done
[ $fail = 0 ] && echo "ALL OK" || echo "THERE ARE FAILURES"
exit $fail
