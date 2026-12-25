#!/bin/sh
# The codec that the application compiles by itself against the usual build, on a phone.  Usage: native/tests/test_codec_run.sh [frames]
# Needs native/tetra_codec/fetch.py, the NDK and a phone in adb.
set -e
cd "$(dirname "$0")/.."
SDK=${ANDROID_HOME:-$HOME/Android/Sdk}
CC=$(ls -d "$SDK"/ndk/*/toolchains/llvm/prebuilt/*/bin | tail -1)/aarch64-linux-android29-clang
ADB="$SDK/platform-tools/adb"
OUT=../build/codec_run
TO=/data/local/tmp/codec_run
rm -rf "$OUT"
mkdir -p "$OUT/c-code"
unzip -qoj "${XDG_CACHE_HOME:-$HOME/.cache}/tetra-sdr/etsi-codec/codec.zip" 'C-CODE/*' -d "$OUT/c-code"
REF="-Dtetra_codec_new=ref_new -Dtetra_codec_free=ref_free -Dtetra_codec_reset=ref_reset -Dtetra_codec_decode=ref_decode -Dtetra_codec_ready=ref_ready"
"$CC" -O2 -w -fwrapv -fno-strict-aliasing $REF -c tetra_codec/tetra_codec.c -o "$OUT/ref.o"
"$CC" -O2 -w -c third_party/tinycc/libtcc.c -o "$OUT/tcc.o"
"$CC++" -std=c++17 -O2 -Wall -Wextra -static-libstdc++ -Itetra_codec -Ithird_party/tinycc -DTETRA_CODEC_DIR="\"$PWD/tetra_codec\"" \
    tests/codec_run_test.cpp tetra_codec/codec_run.cpp "$OUT/ref.o" "$OUT/tcc.o" -lm -ldl -o "$OUT/codec_run_test"
[ -z "$1" ] || cp "$1" "$OUT/frames.bin"
"$ADB" shell rm -rf $TO
"$ADB" push -q "$OUT" $TO
"$ADB" shell "cd $TO && chmod 755 codec_run_test && ./codec_run_test c-code $([ -z "$1" ] || echo frames.bin); r=\$?; rm -rf $TO; exit \$r"
