#!/bin/sh
# Builds the LoRa decoder on the PC and compares it with web-sdr.  Usage: native/tests/test_lora.sh [path to web-sdr [part ...]]
# The parts of compare_lora.py run three at a time, in one and a half to two and a half minutes.
set -e
cd "$(dirname "$0")/.."
WEB=${1:-../../Lizard-SDR}
[ $# -eq 0 ] || shift
OUT=../build/host
mkdir -p "$OUT"
SRC="core/dsp.cpp core/lora.cpp core/lora_crypto.cpp core/lora_debug.cpp core/lora_dsp.cpp core/lora_fhss.cpp core/lora_fhss_code.cpp core/lora_mesh.cpp core/lora_phy.cpp core/lora_wan.cpp tests/lora_cli.cpp"
F="-std=c++17 -Wall -Wextra -Icore -pthread"
g++ $F -O3 -ffast-math $SRC -o "$OUT/lora_cli"
g++ $F -O1 -D_GLIBCXX_ASSERTIONS $SRC -o "$OUT/lora_cli_checked"        # the same with checked indexes
if [ ! -x "$WEB/.venv/bin/python" ]; then
    echo "web-sdr not found in $WEB: comparison skipped"
    exit 0
fi
WEB=$(cd "$WEB" && pwd)
OUT=$(cd "$OUT" && pwd)
export PYTHONDONTWRITEBYTECODE=1 OPENBLAS_NUM_THREADS=1 WEB OUT
[ $# -gt 0 ] || set -- noise levels2 channels debug levels1 rates parsers coding fhss fhss_rates
# every part prints when it ends, so that the lines do not get mixed; xargs fails if one of them does
printf '%s\n' "$@" | xargs -P 3 -I{} sh -c 'r=0; t=$("$WEB/.venv/bin/python" tests/compare_lora.py "$WEB" "$OUT/lora_cli" {} 2>&1) || r=1; printf "== %s\n%s\n" {} "$t"; exit $r'
echo "all right"
