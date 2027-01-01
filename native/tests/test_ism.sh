#!/bin/sh
# Builds the ISM decoder (rtl_433) on the PC and compares it with web-sdr.  Usage: native/tests/test_ism.sh [path to web-sdr]
# If the NDK is installed it also builds the library for arm64 with native/ism/CMakeLists.txt.
set -e
cd "$(dirname "$0")/.."
WEB=${1:-../../Lizard-SDR}
mkdir -p ../build/host
OUT=$(cd ../build/host && pwd)
RTL=$(pwd)/third_party/rtl_433
SRC=$(ls "$RTL"/src/*.c "$RTL"/src/devices/*.c "$(pwd)"/ism/rtl433_glue.c | grep -vE '/(ikea_sparsnas|secplus_v1)\.c$')
INC="-Icore -Iism -I$RTL/include -DNDEBUG"

# build <directory of objects> <program> <flags>: compiles only what changed
build() {
    mkdir -p "$1"
    for s in $SRC; do
        o=$1/$(basename "$s" .c).o
        [ "$o" -nt "$s" ] && [ "$o" -nt ism/rtl433_compat.h ] && [ "$o" -nt tests/test_ism.sh ] || echo "$s"
    done | xargs -r -P 3 -n 1 sh -c 'gcc '"$3"' -DNDEBUG -fwrapv -w -I'"$RTL"'/include -include ism/rtl433_compat.h -c "$1" -o '"$1"'/$(basename "$1" .c).o' sh
    g++ -std=c++17 -Wall -Wextra $3 $4 $INC ism/ism.cpp tests/ism_cli.cpp -c && mv ism.o ism_cli.o "$1"/
    g++ -std=c++17 -O3 -ffast-math -Icore core/dsp.cpp "$1"/*.o -o "$2" $5 -pthread
}
build "$OUT/ism_o" "$OUT/ism_cli" "-O2"
# the same, but a wrong index, a null pointer or a smashed stack stops it
build "$OUT/ism_checked_o" "$OUT/ism_cli_checked" \
    "-O1 -fstack-protector-all -fsanitize=bounds,integer-divide-by-zero,null,vla-bound -fsanitize-trap=all" "-D_GLIBCXX_ASSERTIONS"

SDK=${ANDROID_HOME:-$HOME/Android/Sdk}
NDK=$SDK/ndk/29.0.14206865
CMAKE=$SDK/cmake/4.1.2/bin
if [ -d "$NDK" ] && [ -x "$CMAKE/cmake" ]; then
    mkdir -p "$OUT/ism_arm64"
    printf 'cmake_minimum_required(VERSION 3.22)\nproject(t C CXX)\nadd_subdirectory(%s ism)\nadd_library(t SHARED %s)\ntarget_link_libraries(t PRIVATE ism)\ntarget_link_options(t PRIVATE -Wl,--no-undefined -Wl,--gc-sections -u _ZN3sdr14makeIsmDecoderEv)\n' \
        "$(pwd)/ism" "$(pwd)/core/dsp.cpp" > "$OUT/ism_arm64/CMakeLists.txt"
    "$CMAKE/cmake" -S "$OUT/ism_arm64" -B "$OUT/ism_arm64/b" -G Ninja -DCMAKE_MAKE_PROGRAM="$CMAKE/ninja" -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-29 > /dev/null
    "$CMAKE/ninja" -C "$OUT/ism_arm64/b" -j 3 > "$OUT/ism_arm64/log" || { tail -30 "$OUT/ism_arm64/log"; exit 1; }
    "$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-strip" -o "$OUT/ism_arm64/libt.so" "$OUT/ism_arm64/b/libt.so"
    echo "arm64 build: ok, $(($(stat -c %s "$OUT/ism_arm64/libt.so") / 1024)) kB as a stripped shared library"
else
    echo "NDK not found: arm64 build skipped"
fi
if [ ! -x "$WEB/.venv/bin/python" ]; then
    echo "web-sdr not found in $WEB: comparison skipped"
    exit 0
fi
WEB=$(cd "$WEB" && pwd)
export PYTHONDONTWRITEBYTECODE=1 OPENBLAS_NUM_THREADS=2
"$WEB/.venv/bin/python" tests/compare_ism.py "$WEB" "$OUT/ism_cli"
